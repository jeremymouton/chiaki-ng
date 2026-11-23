#include "rifeframes.h"
#include "rife_ops.h"
#include "rife_v4_timestep.comp.hex.h"

#include <QCoreApplication>
#include <QDebug>
#include <QScopeGuard>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "gpu.h"
#include "net.h"

DEFINE_LAYER_CREATOR(Warp)

namespace {
// RIFE v4.6 pads its input to multiples of 32.
constexpr int padding = 32;

// BT.709 limited range, the PS5 stream's matrix. Chroma is taken from the nearest sample:
// the network only needs plausible colour, and the output chroma is recomputed from its RGB.
const char nv12ToRgb[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer luma_blob { uint luma[]; };
layout (binding = 1) readonly buffer chroma_blob { uint chroma[]; };
layout (binding = 2) writeonly buffer top_blob { sfp top_blob_data[]; };
layout (push_constant) uniform parameter { int w; int h; int outw; int outh; int outcstep; } p;
uint lumaAt(int i) { return (luma[i >> 2] >> ((i & 3) * 8)) & 255u; }
uint chromaAt(int i) { return (chroma[i >> 2] >> ((i & 3) * 8)) & 255u; }
void main()
{
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    if (gx >= p.outw || gy >= p.outh)
        return;
    vec3 rgb = vec3(0.0);
    if (gx < p.w && gy < p.h) {
        float y = (float(lumaAt(gy * p.w + gx)) - 16.0) / 219.0;
        int c = (gy / 2) * p.w + (gx / 2) * 2;
        float u = (float(chromaAt(c)) - 128.0) / 224.0;
        float v = (float(chromaAt(c + 1)) - 128.0) / 224.0;
        rgb = clamp(vec3(y + 1.5748 * v, y - 0.1873 * u - 0.4681 * v, y + 1.8556 * u), 0.0, 1.0);
    }
    int o = gy * p.outw + gx;
    top_blob_data[o] = sfp(rgb.r);
    top_blob_data[p.outcstep + o] = sfp(rgb.g);
    top_blob_data[2 * p.outcstep + o] = sfp(rgb.b);
}
)";

// Pixels that match in both source frames keep the source value, so HUD text and other
// static overlays stay sharp while the scene behind them moves.
const char rgbToLuma[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer rgb_blob { sfp rgb[]; };
layout (binding = 1) readonly buffer luma_a { uint lumaA[]; };
layout (binding = 2) readonly buffer luma_b { uint lumaB[]; };
layout (binding = 3) writeonly buffer luma_out { uint lumaOut[]; };
layout (push_constant) uniform parameter { int w; int h; int rgbw; int rgbcstep; } p;
uint byteA(int i) { return (lumaA[i >> 2] >> ((i & 3) * 8)) & 255u; }
uint byteB(int i) { return (lumaB[i >> 2] >> ((i & 3) * 8)) & 255u; }
bool still(int x, int y)
{
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            int i = clamp(y + dy, 0, p.h - 1) * p.w + clamp(x + dx, 0, p.w - 1);
            if (abs(int(byteA(i)) - int(byteB(i))) > 2)
                return false;
        }
    return true;
}
void main()
{
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    if (gx * 4 >= p.w || gy >= p.h)
        return;
    uint word = 0u;
    for (int k = 0; k < 4; ++k) {
        int x = gx * 4 + k;
        uint value;
        if (still(x, gy)) {
            value = byteA(gy * p.w + x);
        } else {
            int o = gy * p.rgbw + x;
            float y = 0.2126 * float(rgb[o]) + 0.7152 * float(rgb[p.rgbcstep + o]) + 0.0722 * float(rgb[2 * p.rgbcstep + o]);
            value = uint(clamp(round(16.0 + 219.0 * y), 0.0, 255.0));
        }
        word |= value << (8 * k);
    }
    lumaOut[(gy * p.w + gx * 4) >> 2] = word;
}
)";

const char rgbToChroma[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer rgb_blob { sfp rgb[]; };
layout (binding = 1) readonly buffer luma_a { uint lumaA[]; };
layout (binding = 2) readonly buffer luma_b { uint lumaB[]; };
layout (binding = 3) readonly buffer chroma_a { uint chromaA[]; };
layout (binding = 4) readonly buffer chroma_b { uint chromaB[]; };
layout (binding = 5) writeonly buffer chroma_out { uint chromaOut[]; };
layout (push_constant) uniform parameter { int w; int h; int rgbw; int rgbcstep; } p;
uint byteOf(uint word, int i) { return (word >> ((i & 3) * 8)) & 255u; }
bool stillLuma(int x, int y)
{
    int i = y * p.w + x;
    return abs(int(byteOf(lumaA[i >> 2], i)) - int(byteOf(lumaB[i >> 2], i))) <= 2;
}
void main()
{
    // One word holds U and V for two horizontally adjacent chroma samples.
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    int cw = p.w / 2, ch = p.h / 2;
    if (gx * 2 >= cw || gy >= ch)
        return;
    int index = (gy * p.w + gx * 4) >> 2;
    uint sourceA = chromaA[index], sourceB = chromaB[index];
    uint word = 0u;
    for (int s = 0; s < 2; ++s) {
        int x = (gx * 2 + s) * 2, y = gy * 2;
        bool keep = stillLuma(x, y) && stillLuma(x + 1, y) && stillLuma(x, y + 1) && stillLuma(x + 1, y + 1)
            && abs(int(byteOf(sourceA, 2 * s)) - int(byteOf(sourceB, 2 * s))) <= 2
            && abs(int(byteOf(sourceA, 2 * s + 1)) - int(byteOf(sourceB, 2 * s + 1))) <= 2;
        uint u, v;
        if (keep) {
            u = byteOf(sourceA, 2 * s);
            v = byteOf(sourceA, 2 * s + 1);
        } else {
            vec3 sum = vec3(0.0);
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    int o = (y + dy) * p.rgbw + x + dx;
                    sum += vec3(float(rgb[o]), float(rgb[p.rgbcstep + o]), float(rgb[2 * p.rgbcstep + o]));
                }
            vec3 c = sum * 0.25;
            float luma = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
            u = uint(clamp(round(128.0 + 224.0 * (c.b - luma) / 1.8556), 0.0, 255.0));
            v = uint(clamp(round(128.0 + 224.0 * (c.r - luma) / 1.5748), 0.0, 255.0));
        }
        word |= (u << (16 * s)) | (v << (16 * s + 8));
    }
    chromaOut[index] = word;
}
)";

std::string modelDirectory()
{
    const auto overridden = qEnvironmentVariable("CHIAKI_RIFE_MODEL");
    if (!overridden.isEmpty())
        return overridden.toStdString();
    if (!QCoreApplication::instance())
        return {};
    return QCoreApplication::applicationDirPath().toStdString() + "/rife-v4.6";
}

ncnn::Mat packedPlane(const uint8_t* data, int linesize, int width, int height)
{
    ncnn::Mat plane(width, height, (size_t)1u, 1);
    if (plane.empty())
        return plane;
    for (int y = 0; y < height; ++y)
        std::memcpy(static_cast<uint8_t*>(plane.data) + size_t(y) * width, data + size_t(y) * linesize, width);
    return plane;
}

// A scene cut has no in-between: interpolating across it smears two shots together.
bool sceneCut(const AVFrame* a, const AVFrame* b)
{
    long total = 0, count = 0;
    for (int y = 4; y < a->height; y += 16) {
        const uint8_t* p = a->data[0] + y * a->linesize[0];
        const uint8_t* q = b->data[0] + y * b->linesize[0];
        for (int x = 4; x < a->width; x += 16, ++count)
            total += std::abs(int(p[x]) - q[x]);
    }
    return count && total > 40 * count;
}

struct RifeRuntime {
    // Model initialization can release a partially constructed owner on failure.
    std::recursive_mutex mutex;
    std::weak_ptr<RifeFrames> shared;
    int owners = 0;
};

RifeRuntime& runtime()
{
    static RifeRuntime instance;
    return instance;
}
}

struct RifeFrames::Impl {
    ncnn::VulkanDevice* device = nullptr;
    ncnn::VkAllocator* blobs = nullptr;
    ncnn::VkAllocator* staging = nullptr;
    ncnn::Net flownet;
    ncnn::Pipeline* toRgb = nullptr;
    ncnn::Pipeline* toLuma = nullptr;
    ncnn::Pipeline* toChroma = nullptr;
    ncnn::Pipeline* timestep = nullptr;
    struct Uploaded {
        VideoFrameRef frame;
        ncnn::VkMat luma, chroma, rgb;
    };
    Uploaded cached;
    std::map<int, ncnn::VkMat> timesteps;
    std::mutex lock;

    ncnn::Option options() const
    {
        ncnn::Option opt = flownet.opt;
        opt.blob_vkallocator = blobs;
        opt.workspace_vkallocator = blobs;
        opt.staging_vkallocator = staging;
        return opt;
    }

    ncnn::Pipeline* pipeline(const char* source, size_t size, int lx, int ly, int lz)
    {
        std::vector<uint32_t> spirv;
        if (ncnn::compile_spirv_module(source, int(size), flownet.opt, spirv) != 0)
            return nullptr;
        auto* p = new ncnn::Pipeline(device);
        p->set_optimal_local_size_xyz(lx, ly, lz);
        if (p->create(spirv.data(), spirv.size() * 4, {}) != 0) {
            delete p;
            return nullptr;
        }
        return p;
    }

    static ncnn::VkMat dispatch(int w, int h, int c)
    {
        ncnn::VkMat d;
        d.w = w;
        d.h = h;
        d.c = c;
        return d;
    }

    bool upload(const VideoFrameRef& image, Uploaded& u, ncnn::VkCompute& cmd)
    {
        const AVFrame* f = image.get();
        const auto opt = options();
        const int wp = (f->width + padding - 1) / padding * padding, hp = (f->height + padding - 1) / padding * padding;
        const auto luma = packedPlane(f->data[0], f->linesize[0], f->width, f->height);
        const auto chroma = packedPlane(f->data[1], f->linesize[1], f->width, f->height / 2);
        if (luma.empty() || chroma.empty())
            return false;
        u.frame = image;
        cmd.record_clone(luma, u.luma, opt);
        cmd.record_clone(chroma, u.chroma, opt);
        u.rgb.create(wp, hp, 3, opt.use_fp16_storage ? 2u : 4u, 1, blobs);
        if (u.luma.empty() || u.chroma.empty() || u.rgb.empty())
            return false;
        std::vector<ncnn::vk_constant_type> constants(5);
        constants[0].i = f->width;
        constants[1].i = f->height;
        constants[2].i = u.rgb.w;
        constants[3].i = u.rgb.h;
        constants[4].i = int(u.rgb.cstep);
        cmd.record_pipeline(toRgb, { u.luma, u.chroma, u.rgb }, constants, dispatch(wp, hp, 1));
        return true;
    }

    ncnn::VkMat& phase(int numerator, int denominator, int wp, int hp, ncnn::VkCompute& cmd)
    {
        auto& blob = timesteps[numerator * 16 + denominator];
        if (blob.empty() || blob.w != wp || blob.h != hp) {
            blob.create(wp, hp, 1, flownet.opt.use_fp16_storage ? 2u : 4u, 1, blobs);
            std::vector<ncnn::vk_constant_type> constants(4);
            constants[0].i = blob.w;
            constants[1].i = blob.h;
            constants[2].i = int(blob.cstep);
            constants[3].f = float(numerator) / denominator;
            cmd.record_pipeline(timestep, { blob }, constants, blob);
        }
        return blob;
    }
};

std::shared_ptr<RifeFrames> RifeFrames::shared()
{
    // Keep the GPU resources owned by the active frame engines. ncnn's Vulkan
    // loader may already be shutting down when process-wide statics are destroyed.
    auto& gpu = runtime();
    const std::lock_guard guard(gpu.mutex);
    if (auto existing = gpu.shared.lock())
        return existing;

    const std::string dir = modelDirectory();
    if (dir.empty() || (!gpu.owners && ncnn::create_gpu_instance() != 0))
        return {};
    std::shared_ptr<RifeFrames> candidate(new RifeFrames);
    ++gpu.owners;
    auto& d = *candidate->d;
    if (ncnn::get_gpu_count() == 0)
        return {};
    d.device = ncnn::get_gpu_device(ncnn::get_default_gpu_index());
    if (!d.device || !d.device->info.support_fp16_storage())
        return {};
    ncnn::Option opt;
    opt.use_vulkan_compute = true;
    opt.use_fp16_packed = true;
    opt.use_fp16_storage = true;
    opt.use_fp16_arithmetic = false;
    opt.use_int8_storage = false;
    d.flownet.opt = opt;
    d.flownet.set_vulkan_device(d.device);
    d.flownet.register_custom_layer("rife.Warp", Warp_layer_creator);
    if (d.flownet.load_param((dir + "/flownet.param").c_str()) != 0
        || d.flownet.load_model((dir + "/flownet.bin").c_str()) != 0)
        return {};
    d.blobs = d.device->acquire_blob_allocator();
    d.staging = d.device->acquire_staging_allocator();
    if (!d.blobs || !d.staging)
        return {};
    d.toRgb = d.pipeline(nv12ToRgb, sizeof(nv12ToRgb) - 1, 8, 8, 1);
    d.toLuma = d.pipeline(rgbToLuma, sizeof(rgbToLuma) - 1, 8, 8, 1);
    d.toChroma = d.pipeline(rgbToChroma, sizeof(rgbToChroma) - 1, 8, 8, 1);
    d.timestep = d.pipeline(rife_v4_timestep_comp_data, sizeof(rife_v4_timestep_comp_data), 8, 8, 1);
    if (!d.toRgb || !d.toLuma || !d.toChroma || !d.timestep)
        return {};
    qInfo() << "RIFE v4.6 using" << d.device->info.device_name();
    gpu.shared = candidate;
    return candidate;
}

RifeFrames::RifeFrames()
    : d(new Impl)
{
}

RifeFrames::~RifeFrames()
{
    auto& gpu = runtime();
    const std::lock_guard guard(gpu.mutex);
    d->cached = {};
    d->timesteps.clear();
    d->flownet.clear();
    for (auto* p : { d->toRgb, d->toLuma, d->toChroma, d->timestep })
        delete p;
    if (d->device) {
        if (d->blobs) d->device->reclaim_blob_allocator(d->blobs);
        if (d->staging) d->device->reclaim_staging_allocator(d->staging);
    }
    d.reset();
    if (--gpu.owners == 0)
        ncnn::destroy_gpu_instance();
}

bool RifeFrames::accepts(const AVFrame* f)
{
    return f && f->format == AV_PIX_FMT_NV12 && f->data[0] && f->data[1] && f->width > 0 && f->height > 0
        && f->width % 4 == 0 && f->height % 2 == 0 && f->width <= 1920 && f->height <= 1080
        && (f->color_range == AVCOL_RANGE_MPEG || f->color_range == AVCOL_RANGE_UNSPECIFIED)
        && (f->colorspace == AVCOL_SPC_BT709 || f->colorspace == AVCOL_SPC_UNSPECIFIED)
        && f->color_trc != AVCOL_TRC_SMPTE2084 && f->color_trc != AVCOL_TRC_ARIB_STD_B67;
}

bool RifeFrames::interpolate(const VideoFrameRef& a, const VideoFrameRef& b, int multiplier,
                            std::vector<VideoFrameRef>& out, const GeneratedFrameReady& ready)
{
    out.clear();
    if (!accepts(a.get()) || !accepts(b.get()) || a->width != b->width || a->height != b->height || multiplier < 2)
        return false;
    if (sceneCut(a.get(), b.get())) {
        for (int k = 1; k < multiplier; ++k)
            out.push_back(2 * k < multiplier ? a : b);
        return true;
    }
    const int w = a->width, h = a->height;
    const std::lock_guard guard(d->lock);
    auto discardUnsubmitted = qScopeGuard([this] { d->timesteps.clear(); });
    const auto opt = d->options();
    Impl::Uploaded first;
    Impl::Uploaded second;
    for (int k = 1; k < multiplier; ++k) {
        ncnn::VkCompute cmd(d->device);
        if (k == 1) {
            if (d->cached.frame == a)
                first = d->cached;
            else if (!d->upload(a, first, cmd))
                return false;
            if (!d->upload(b, second, cmd))
                return false;
        }
        ncnn::Extractor ex = d->flownet.create_extractor();
        ex.set_blob_vkallocator(d->blobs);
        ex.set_workspace_vkallocator(d->blobs);
        ex.set_staging_vkallocator(d->staging);
        ex.input("in0", first.rgb);
        ex.input("in1", second.rgb);
        ex.input("in2", d->phase(k, multiplier, first.rgb.w, first.rgb.h, cmd));
        ncnn::VkMat rgb;
        if (ex.extract("out0", rgb, cmd) != 0 || rgb.elempack != 1)
            return false;
        ncnn::VkMat lumaOut, chromaOut;
        lumaOut.create(w, h, (size_t)1u, 1, d->blobs);
        chromaOut.create(w, h / 2, (size_t)1u, 1, d->blobs);
        if (lumaOut.empty() || chromaOut.empty())
            return false;
        std::vector<ncnn::vk_constant_type> constants(4);
        constants[0].i = w;
        constants[1].i = h;
        constants[2].i = rgb.w;
        constants[3].i = int(rgb.cstep);
        cmd.record_pipeline(d->toLuma, { rgb, first.luma, second.luma, lumaOut }, constants, Impl::dispatch(w / 4, h, 1));
        cmd.record_pipeline(d->toChroma, { rgb, first.luma, second.luma, first.chroma, second.chroma, chromaOut }, constants,
            Impl::dispatch(w / 4, h / 2, 1));
        ncnn::Mat luma, chroma;
        cmd.record_clone(lumaOut, luma, opt);
        cmd.record_clone(chromaOut, chroma, opt);
        if (cmd.submit_and_wait() != 0 || luma.empty() || chroma.empty())
            return false;
        auto frame = ownVideoFrame(av_frame_alloc());
        if (!frame || av_frame_copy_props(frame.get(), b.get()) < 0)
            return false;
        frame->format = AV_PIX_FMT_NV12;
        frame->width = w;
        frame->height = h;
        if (av_frame_get_buffer(frame.get(), 64) < 0)
            return false;
        for (int y = 0; y < h; ++y)
            std::memcpy(frame->data[0] + y * frame->linesize[0], static_cast<const uint8_t*>(luma.data) + size_t(y) * w, w);
        for (int y = 0; y < h / 2; ++y)
            std::memcpy(frame->data[1] + y * frame->linesize[1], static_cast<const uint8_t*>(chroma.data) + size_t(y) * w, w);
        if (ready && multiplier > 2)
            ready(k, frame);
        out.push_back(std::move(frame));
    }
    discardUnsubmitted.dismiss();
    d->cached = second;
    return true;
}
