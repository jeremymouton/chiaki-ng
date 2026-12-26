#include "cadence.h"
#include "vulkanframes.h"
#include "vulkandevice.h"
#include <QScopeGuard>
#include <cstdio>
#include <cstring>

namespace {
bool checkFormat(pl_vulkan vk, AVBufferRef* device, AVPixelFormat format)
{
    auto* pool = av_hwframe_ctx_alloc(device);
    if (!pool)
        return false;
    auto cleanup = qScopeGuard([&] { av_buffer_unref(&pool); });
    auto* frames = reinterpret_cast<AVHWFramesContext*>(pool->data);
    frames->format = AV_PIX_FMT_VULKAN;
    frames->sw_format = format;
    frames->width = 1920;
    frames->height = 1080;
    reinterpret_cast<AVVulkanFramesContext*>(frames->hwctx)->flags = AV_VK_FRAME_FLAG_DISABLE_MULTIPLANE;
    if (av_hwframe_ctx_init(pool) < 0)
        return false;
    VulkanFrames sampler(false);
    sampler.useDevice(vk);
    const bool deep = format == AV_PIX_FMT_P010LE;
    VideoFrameRef first, initial;
    for (int changes : {0, 10, 11}) {
        auto sw = ownVideoFrame(av_frame_alloc());
        auto gpu = ownVideoFrame(av_frame_alloc());
        sw->format = format;
        sw->width = frames->width;
        sw->height = frames->height;
        if (av_frame_get_buffer(sw.get(), 64) < 0 || av_hwframe_get_buffer(pool, gpu.get(), 0) < 0)
            return false;
        std::memset(sw->data[0], 0, sw->linesize[0] * sw->height);
        std::memset(sw->data[1], 0, sw->linesize[1] * sw->height / 2);
        uint8_t expected[cadence::rows * cadence::columns];
        for (int i = 0; i < int(sizeof(expected)); ++i) {
            const int x = (2 * (i % cadence::columns) + 1) * sw->width / (2 * cadence::columns);
            const int y = (2 * (i / cadence::columns) + 1) * sw->height / (2 * cadence::rows);
            auto* row = sw->data[0] + y * sw->linesize[0];
            expected[i] = (i / 4) % 256;
            if (changes && i < 40)
                expected[i] += i < changes ? 7 : 6;
            if (deep)
                reinterpret_cast<uint16_t*>(row)[x] = (expected[i] << 8) | ((i % 4) << 6);
            else
                row[x] = expected[i];
        }
        sw->color_trc = deep ? AVCOL_TRC_SMPTE2084 : AVCOL_TRC_BT709;
        if (av_frame_copy_props(gpu.get(), sw.get()) < 0 || av_hwframe_transfer_data(gpu.get(), sw.get(), 0) < 0 || !sampler.sampleCadence(gpu.get())
            || !gpu->opaque_ref || gpu->opaque_ref->size != sizeof(expected)
            || std::memcmp(gpu->opaque_ref->data, expected, sizeof(expected)) != 0)
            return false;
        if (!first) {
            first = gpu;
            initial = sw;
        }
        if (repeatsFrame(first.get(), gpu.get()) != (changes <= 10)
            || repeatsFrame(first.get(), gpu.get()) != repeatsFrame(initial.get(), sw.get()))
            return false;
        if (changes == 11) {
            VulkanFrames generation(false);
            generation.useDevice(vk);
            for (int steps : {2, 3}) {
                auto host = generation.interpolate(initial, sw, steps, FrameGenerationMethod::Blend);
                int callbacks = 0;
                VideoFrameRef early;
                auto direct = generation.interpolate(first, gpu, steps, FrameGenerationMethod::Blend, 0,
                    [&](int step, const VideoFrameRef& image) {
                        if (step == 1)
                            early = image;
                        ++callbacks;
                    });
                if (int(host.size()) != steps - 1 || direct.size() != host.size() || callbacks != steps - 2)
                    return false;
                // The last frame travels with the return value. Check that rendering
                // the second image has not overwritten the one already published.
                if (steps == 3 && (early != direct[0] || direct[0] == direct[1]))
                    return false;
                for (size_t k = 0; k < direct.size(); ++k) {
                    auto result = ownVideoFrame(av_frame_alloc());
                    if (direct[k]->format != AV_PIX_FMT_VULKAN || direct[k]->color_trc != sw->color_trc
                        || av_hwframe_transfer_data(result.get(), direct[k].get(), 0) < 0 || result->format != format)
                        return false;
                    for (int plane = 0; plane < 2; ++plane) {
                        for (int y = 0; y < (sw->height >> plane); ++y)
                            if (std::memcmp(result->data[plane] + y * result->linesize[plane],
                                    host[k]->data[plane] + y * host[k]->linesize[plane], sw->width * (deep ? 2 : 1)))
                                return false;
                    }
                }
            }
        }
        // An occupied application reference must be left alone.
        if (sampler.sampleCadence(gpu.get()))
            return false;
    }
    return true;
}
}

bool checkVulkanCadence()
{
    auto instance = pl_vk_inst_create(nullptr, &pl_vk_inst_default_params);
    if (!instance)
        return false;
    auto params = pl_vulkan_default_params;
    params.instance = instance->instance;
    params.get_proc_addr = instance->get_proc_addr;
    auto vk = pl_vulkan_create(nullptr, &params);
    auto* device = vk ? wrapVulkanDevice(instance, vk, -1) : nullptr;
    const bool ok = device && checkFormat(vk, device, AV_PIX_FMT_NV12) && checkFormat(vk, device, AV_PIX_FMT_P010LE);
    av_buffer_unref(&device);
    pl_vulkan_destroy(&vk);
    pl_vk_inst_destroy(&instance);
    return ok;
}
