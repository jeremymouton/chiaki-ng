#include "rtxvideo.h"
#include <nvsdk_ngx_helpers_vsr_vk.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_vk.h>
#include <QDebug>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <type_traits>

namespace {
constexpr int ringSize = 3;
constexpr const char* binaryImport = "VK_NVX_binary_import";
constexpr const char* imageViewHandle = "VK_NVX_image_view_handle";

struct Functions {
    PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
    PFN_vkGetDeviceQueue getDeviceQueue = nullptr;
    PFN_vkCreateCommandPool createCommandPool = nullptr;
    PFN_vkDestroyCommandPool destroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer beginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer endCommandBuffer = nullptr;
    PFN_vkResetCommandBuffer resetCommandBuffer = nullptr;
    PFN_vkQueueSubmit queueSubmit = nullptr;
    PFN_vkCreateImageView createImageView = nullptr;
    PFN_vkDestroyImageView destroyImageView = nullptr;
    PFN_vkWaitSemaphores waitSemaphores = nullptr;

    bool load(pl_vulkan vk)
    {
        getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk->get_proc_addr(vk->instance, "vkGetDeviceProcAddr"));
        if (!getDeviceProcAddr)
            return false;
        auto get = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(getDeviceProcAddr(vk->device, name));
            return fn != nullptr;
        };
        return get(getDeviceQueue, "vkGetDeviceQueue") && get(createCommandPool, "vkCreateCommandPool")
            && get(destroyCommandPool, "vkDestroyCommandPool") && get(allocateCommandBuffers, "vkAllocateCommandBuffers")
            && get(beginCommandBuffer, "vkBeginCommandBuffer") && get(endCommandBuffer, "vkEndCommandBuffer")
            && get(resetCommandBuffer, "vkResetCommandBuffer") && get(queueSubmit, "vkQueueSubmit")
            && get(createImageView, "vkCreateImageView") && get(destroyImageView, "vkDestroyImageView")
            && get(waitSemaphores, "vkWaitSemaphores");
    }
};

bool hasExtension(pl_vulkan vk, const char* name)
{
    for (int i = 0; i < vk->num_extensions; ++i)
        if (!std::strcmp(vk->extensions[i], name))
            return true;
    return false;
}
}

struct RtxVideo::Impl {
    pl_vulkan vk;
    Functions fn;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, ringSize> commands {};
    std::array<uint64_t, ringSize> finished {};
    std::array<std::vector<VkImageView>, ringSize> views {};
    VkSemaphore ready = VK_NULL_HANDLE, done = VK_NULL_HANDLE;
    uint64_t readyValue = 0, doneValue = 0;
    int next = 0;
    NVSDK_NGX_Parameter* parameters = nullptr;
    NVSDK_NGX_Handle* feature = nullptr;

    explicit Impl(pl_vulkan vk)
        : vk(vk)
    {
    }

    VkSemaphore timeline()
    {
        pl_vulkan_sem_params params {};
        params.type = VK_SEMAPHORE_TYPE_TIMELINE;
        return pl_vulkan_sem_create(vk->gpu, &params);
    }

    // Submits one command buffer that waits for `waitValues` on `ready` and signals `done`.
    bool submit(VkCommandBuffer cmd, const std::vector<uint64_t>& waitValues, uint64_t signalValue)
    {
        std::vector<VkSemaphore> waits(waitValues.size(), ready);
        std::vector<VkPipelineStageFlags> stages(waitValues.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkTimelineSemaphoreSubmitInfo timelineInfo {};
        timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        timelineInfo.waitSemaphoreValueCount = uint32_t(waitValues.size());
        timelineInfo.pWaitSemaphoreValues = waitValues.data();
        timelineInfo.signalSemaphoreValueCount = 1;
        timelineInfo.pSignalSemaphoreValues = &signalValue;
        VkSubmitInfo info {};
        info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info.pNext = &timelineInfo;
        info.waitSemaphoreCount = uint32_t(waits.size());
        info.pWaitSemaphores = waits.data();
        info.pWaitDstStageMask = stages.data();
        info.commandBufferCount = 1;
        info.pCommandBuffers = &cmd;
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &done;
        const uint32_t family = vk->queue_graphics.index;
        vk->lock_queue(vk, family, 0);
        const VkResult result = fn.queueSubmit(queue, 1, &info, VK_NULL_HANDLE);
        vk->unlock_queue(vk, family, 0);
        return result == VK_SUCCESS;
    }

    // Waits until the GPU finished the previous use of this slot, then starts recording.
    VkCommandBuffer begin(int slot)
    {
        if (finished[slot]) {
            VkSemaphoreWaitInfo wait {};
            wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
            wait.semaphoreCount = 1;
            wait.pSemaphores = &done;
            wait.pValues = &finished[slot];
            if (fn.waitSemaphores(vk->device, &wait, UINT64_MAX) != VK_SUCCESS)
                return VK_NULL_HANDLE;
        }
        for (VkImageView view : views[slot])
            fn.destroyImageView(vk->device, view, nullptr);
        views[slot].clear();
        VkCommandBuffer cmd = commands[slot];
        fn.resetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo info {};
        info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        return fn.beginCommandBuffer(cmd, &info) == VK_SUCCESS ? cmd : VK_NULL_HANDLE;
    }

    bool init()
    {
        if (!hasExtension(vk, binaryImport) || !hasExtension(vk, imageViewHandle) || !fn.load(vk))
            return false;
        const uint32_t family = vk->queue_graphics.index;
        fn.getDeviceQueue(vk->device, family, 0, &queue);
        VkCommandPoolCreateInfo poolInfo {};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = family;
        if (fn.createCommandPool(vk->device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
            return false;
        VkCommandBufferAllocateInfo allocate {};
        allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate.commandPool = pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = ringSize;
        if (fn.allocateCommandBuffers(vk->device, &allocate, commands.data()) != VK_SUCCESS)
            return false;
        ready = timeline();
        done = timeline();
        if (!ready || !done)
            return false;

        // NGX keeps its logs in this folder; the install folder may not be writable.
        std::error_code ignored;
        const auto logs = std::filesystem::temp_directory_path(ignored) / "chiaki-ngx";
        std::filesystem::create_directories(logs, ignored);
        if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_Init(0, logs.wstring().c_str(), vk->instance, vk->phys_device, vk->device,
                vk->get_proc_addr, fn.getDeviceProcAddr)))
            return false;
        int vsr = 0;
        size_t scratch = 0;
        if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetCapabilityParameters(&parameters))
            || NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_VSR_Available, &vsr)) || !vsr
            || NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetScratchBufferSize(NVSDK_NGX_Feature_VSR, parameters, &scratch))
            || scratch)
            return false;

        VkCommandBuffer cmd = begin(next);
        NVSDK_NGX_Feature_Create_Params create {};
        if (!cmd || NVSDK_NGX_FAILED(NGX_VULKAN_CREATE_VSR_EXT1(vk->device, cmd, 1, 1, &feature, parameters, &create))
            || fn.endCommandBuffer(cmd) != VK_SUCCESS || !submit(cmd, {}, ++doneValue))
            return false;
        finished[next] = doneValue;
        next = (next + 1) % ringSize;
        return feature;
    }

    VkImageView view(pl_tex tex, VkImage image, VkFormat format, int slot)
    {
        VkImageViewCreateInfo info {};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        info.image = image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = format;
        info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageView view = VK_NULL_HANDLE;
        if (fn.createImageView(vk->device, &info, nullptr, &view) == VK_SUCCESS)
            views[slot].push_back(view);
        (void)tex;
        return view;
    }

    ~Impl()
    {
        if (doneValue && fn.waitSemaphores) {
            VkSemaphoreWaitInfo wait {};
            wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
            wait.semaphoreCount = 1;
            wait.pSemaphores = &done;
            wait.pValues = &doneValue;
            fn.waitSemaphores(vk->device, &wait, 5000000000ull);
        }
        if (feature)
            NVSDK_NGX_VULKAN_ReleaseFeature(feature);
        if (parameters)
            NVSDK_NGX_VULKAN_DestroyParameters(parameters);
        // NVSDK_NGX_VULKAN_Shutdown1 never returns with driver 621 when VSR was used, and
        // vkDeviceWaitIdle can block on NGX's own work. Process exit releases NGX.
        for (auto& slot : views)
            for (VkImageView view : slot)
                fn.destroyImageView(vk->device, view, nullptr);
        if (pool)
            fn.destroyCommandPool(vk->device, pool, nullptr);
        pl_vulkan_sem_destroy(vk->gpu, &ready);
        pl_vulkan_sem_destroy(vk->gpu, &done);
    }
};

std::vector<const char*> RtxVideo::deviceExtensions()
{
    return { binaryImport, imageViewHandle, "VK_KHR_push_descriptor" };
}

bool RtxVideo::supports(pl_vulkan vk)
{
    return vk && hasExtension(vk, binaryImport) && hasExtension(vk, imageViewHandle);
}

RtxVideo::RtxVideo(pl_vulkan vk)
    : d(std::make_unique<Impl>(vk))
{
    if (!d->init()) {
        qInfo() << "RTX Video Super Resolution is unavailable on this GPU or driver";
        d.reset();
    }
}

RtxVideo::~RtxVideo() = default;

bool RtxVideo::available() const
{
    return d != nullptr;
}

bool RtxVideo::upscale(pl_tex input, pl_tex output, int quality)
{
    if (!d)
        return false;
    const int slot = d->next;
    VkCommandBuffer cmd = d->begin(slot);
    if (!cmd)
        return false;
    pl_gpu gpu = d->vk->gpu;
    const uint32_t family = d->vk->queue_graphics.index;
    VkFormat inFormat = VK_FORMAT_UNDEFINED, outFormat = VK_FORMAT_UNDEFINED;
    VkImage inImage = pl_vulkan_unwrap(gpu, input, &inFormat, nullptr);
    VkImage outImage = pl_vulkan_unwrap(gpu, output, &outFormat, nullptr);
    VkImageView inView = d->view(input, inImage, inFormat, slot), outView = d->view(output, outImage, outFormat, slot);
    if (!inImage || !outImage || !inView || !outView)
        return false;

    const uint64_t inputReady = ++d->readyValue, outputReady = ++d->readyValue;
    pl_vulkan_hold_params holdInput {};
    holdInput.tex = input;
    holdInput.layout = VK_IMAGE_LAYOUT_GENERAL;
    holdInput.qf = family;
    holdInput.semaphore = { d->ready, inputReady };
    pl_vulkan_hold_params holdOutput = holdInput;
    holdOutput.tex = output;
    holdOutput.semaphore = { d->ready, outputReady };
    if (!pl_vulkan_hold_ex(gpu, &holdInput))
        return false;
    if (!pl_vulkan_hold_ex(gpu, &holdOutput)) {
        pl_vulkan_release_params release {};
        release.tex = input;
        release.layout = VK_IMAGE_LAYOUT_GENERAL;
        release.qf = family;
        pl_vulkan_release_ex(gpu, &release);
        return false;
    }

    const VkImageSubresourceRange range { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    NVSDK_NGX_Resource_VK in = NVSDK_NGX_Create_ImageView_Resource_VK(inView, inImage, range, inFormat,
        input->params.w, input->params.h, false);
    NVSDK_NGX_Resource_VK out = NVSDK_NGX_Create_ImageView_Resource_VK(outView, outImage, range, outFormat,
        output->params.w, output->params.h, true);
    NVSDK_NGX_VK_VSR_Eval_Params eval {};
    eval.pInput = &in;
    eval.pOutput = &out;
    eval.InputSubrectSize = { unsigned(input->params.w), unsigned(input->params.h) };
    eval.OutputSubrectSize = { unsigned(output->params.w), unsigned(output->params.h) };
    eval.QualityLevel = NVSDK_NGX_VSR_QualityLevel(std::clamp(quality, 1, 4));
    const bool recorded = NVSDK_NGX_SUCCEED(NGX_VULKAN_EVALUATE_VSR_EXT(cmd, d->feature, d->parameters, &eval))
        && d->fn.endCommandBuffer(cmd) == VK_SUCCESS;
    const uint64_t signal = ++d->doneValue;
    const bool submitted = recorded && d->submit(cmd, { inputReady, outputReady }, signal);

    // On failure the images are released without a semaphore so libplacebo can keep using them.
    pl_vulkan_release_params release {};
    release.layout = VK_IMAGE_LAYOUT_GENERAL;
    release.qf = family;
    if (submitted)
        release.semaphore = { d->done, signal };
    release.tex = input;
    pl_vulkan_release_ex(gpu, &release);
    release.tex = output;
    pl_vulkan_release_ex(gpu, &release);
    if (!submitted)
        return false;
    d->finished[slot] = signal;
    d->next = (slot + 1) % ringSize;
    return true;
}
