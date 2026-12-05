#include "rifeframes.h"
#include "rife_ops.h"
#ifdef CHIAKI_RIFE_TENSORRT
#include "rifetensorrt.h"
#endif
#include "rife_v4_timestep.comp.hex.h"

#include <QCoreApplication>
#include <algorithm>
#include <array>
#include <QDebug>
#include <QScopeGuard>
#include <chrono>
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
// RIFE v4 pads its input to multiples of 32.
constexpr int padding = 32;

// Limited-range Y'CbCr in 8-bit NV12 or 10-bit P010 words. The network works on the stream's
// non-linear R'G'B', so PQ and HLG pictures keep their transfer through the round trip.
// Chroma is taken from the nearest sample: the network only needs plausible colour, and the
// output chroma is recomputed from its RGB.
const char samples[] = R"(
uint part(uint word, int j) { return p.deep != 0 ? (word >> (16 * j + 6)) & 1023u : (word >> (8 * j)) & 255u; }
uint pack(uint value, int j) { return p.deep != 0 ? value << (16 * j + 6) : value << (8 * j); }
int perWord() { return p.deep != 0 ? 2 : 4; }
float levels() { return p.deep != 0 ? 4.0 : 1.0; }
)";

const char nv12ToRgbHead[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer luma_blob { uint luma[]; };
layout (binding = 1) readonly buffer chroma_blob { uint chroma[]; };
layout (binding = 2) writeonly buffer top_blob { sfp top_blob_data[]; };
layout (push_constant) uniform parameter { int w; int h; int outw; int outh; int outcstep; int deep; float kr; float kb; int sx; int sy; } p;
)";
const char nv12ToRgbBody[] = R"(
uint at(int i, bool c) { int n = perWord(); return part(c ? chroma[i / n] : luma[i / n], i % n); }
void main()
{
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    if (gx >= p.outw || gy >= p.outh)
        return;
    vec3 rgb = vec3(0.0);
    if (gx < p.w && gy < p.h) {
        float s = levels();
        int x = clamp(gx - p.sx, 0, p.w - 1), yy = clamp(gy - p.sy, 0, p.h - 1);
        float y = (float(at(yy * p.w + x, false)) - 16.0 * s) / (219.0 * s);
        int c = (yy / 2) * p.w + (x / 2) * 2;
        float u = (float(at(c, true)) - 128.0 * s) / (224.0 * s);
        float v = (float(at(c + 1, true)) - 128.0 * s) / (224.0 * s);
        float r = y + 2.0 * (1.0 - p.kr) * v, b = y + 2.0 * (1.0 - p.kb) * u;
        rgb = clamp(vec3(r, (y - p.kr * r - p.kb * b) / (1.0 - p.kr - p.kb), b), 0.0, 1.0);
    }
    int o = gy * p.outw + gx;
    top_blob_data[o] = sfp(rgb.r);
    top_blob_data[p.outcstep + o] = sfp(rgb.g);
    top_blob_data[2 * p.outcstep + o] = sfp(rgb.b);
}
)";

// Pixels that match in both source frames keep the source value, so HUD text and other
// static overlays stay sharp while the scene behind them moves.
const char rgbToLumaHead[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer rgb_blob { sfp rgb[]; };
layout (binding = 1) readonly buffer luma_a { uint lumaA[]; };
layout (binding = 2) readonly buffer luma_b { uint lumaB[]; };
layout (binding = 3) writeonly buffer luma_out { uint lumaOut[]; };
layout (push_constant) uniform parameter { int w; int h; int rgbw; int rgbcstep; int deep; float kr; float kb; int ox; int oy; } p;
)";
const char rgbToLumaBody[] = R"(
uint sampleA(int i) { return part(lumaA[i / perWord()], i % perWord()); }
uint sampleB(int i) { return part(lumaB[i / perWord()], i % perWord()); }
bool still(int x, int y)
{
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            int i = clamp(y + dy, 0, p.h - 1) * p.w + clamp(x + dx, 0, p.w - 1);
            if (abs(int(sampleA(i)) - int(sampleB(i))) > int(2.0 * levels()))
                return false;
        }
    return true;
}
void main()
{
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    int n = perWord();
    if (gx * n >= p.w || gy >= p.h)
        return;
    float s = levels();
    uint word = 0u;
    for (int k = 0; k < n; ++k) {
        int x = gx * n + k;
        uint value;
        if (still(x, gy)) {
            value = sampleA(gy * p.w + x);
        } else {
            int o = clamp(gy - p.oy, 0, p.h - 1) * p.rgbw + clamp(x - p.ox, 0, p.w - 1);
            float y = p.kr * float(rgb[o]) + (1.0 - p.kr - p.kb) * float(rgb[p.rgbcstep + o]) + p.kb * float(rgb[2 * p.rgbcstep + o]);
            value = uint(clamp(round(s * (16.0 + 219.0 * y)), 0.0, 255.0 * s));
        }
        word |= pack(value, k);
    }
    lumaOut[gy * (p.w / n) + gx] = word;
}
)";

const char rgbToChromaHead[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer rgb_blob { sfp rgb[]; };
layout (binding = 1) readonly buffer luma_a { uint lumaA[]; };
layout (binding = 2) readonly buffer luma_b { uint lumaB[]; };
layout (binding = 3) readonly buffer chroma_a { uint chromaA[]; };
layout (binding = 4) readonly buffer chroma_b { uint chromaB[]; };
layout (binding = 5) writeonly buffer chroma_out { uint chromaOut[]; };
layout (push_constant) uniform parameter { int w; int h; int rgbw; int rgbcstep; int deep; float kr; float kb; int ox; int oy; } p;
)";
const char rgbToChromaBody[] = R"(
bool stillLuma(int x, int y)
{
    int i = y * p.w + x, n = perWord();
    return abs(int(part(lumaA[i / n], i % n)) - int(part(lumaB[i / n], i % n))) <= int(2.0 * levels());
}
void main()
{
    // One word holds U and V for two horizontally adjacent 8-bit chroma samples, or one 10-bit sample.
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    int n = perWord(), pairs = n / 2, words = p.w / n;
    if (gx >= words || gy >= p.h / 2)
        return;
    int index = gy * words + gx;
    uint sourceA = chromaA[index], sourceB = chromaB[index];
    float s = levels();
    int tolerance = int(2.0 * s);
    uint word = 0u;
    for (int q = 0; q < pairs; ++q) {
        int x = (gx * pairs + q) * 2, y = gy * 2;
        bool keep = stillLuma(x, y) && stillLuma(x + 1, y) && stillLuma(x, y + 1) && stillLuma(x + 1, y + 1)
            && abs(int(part(sourceA, 2 * q)) - int(part(sourceB, 2 * q))) <= tolerance
            && abs(int(part(sourceA, 2 * q + 1)) - int(part(sourceB, 2 * q + 1))) <= tolerance;
        uint u, v;
        if (keep) {
            u = part(sourceA, 2 * q);
            v = part(sourceA, 2 * q + 1);
        } else {
            vec3 sum = vec3(0.0);
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    int o = clamp(y + dy - p.oy, 0, p.h - 1) * p.rgbw + clamp(x + dx - p.ox, 0, p.w - 1);
                    sum += vec3(float(rgb[o]), float(rgb[p.rgbcstep + o]), float(rgb[2 * p.rgbcstep + o]));
                }
            vec3 c = sum * 0.25;
            float luma = p.kr * c.r + (1.0 - p.kr - p.kb) * c.g + p.kb * c.b;
            u = uint(clamp(round(s * (128.0 + 224.0 * (c.b - luma) / (2.0 * (1.0 - p.kb)))), 0.0, 255.0 * s));
            v = uint(clamp(round(s * (128.0 + 224.0 * (c.r - luma) / (2.0 * (1.0 - p.kr)))), 0.0, 255.0 * s));
        }
        word |= pack(u, 2 * q) | pack(v, 2 * q + 1);
    }
    chromaOut[index] = word;
}
)";

// The network reads motion from slightly softened frames and warps the sharp ones: a 3x3 binomial
// blur keeps compression noise from reading as motion. On park_joy and crowd_run at 8 and 20 Mbps
// it lifted RIFE's worst generated frames by up to 0.2 dB. The bundled models take the sharp frames
// as in3 and in4 (sharp_final_warp.py).
const char soften[] = R"(#version 450
#if NCNN_fp16_storage
#extension GL_EXT_shader_16bit_storage: require
#endif
layout (binding = 0) readonly buffer src_blob { sfp src[]; };
layout (binding = 1) writeonly buffer dst_blob { sfp dst[]; };
layout (push_constant) uniform parameter { int w; int h; int cstep; } p;
void main()
{
    int gx = int(gl_GlobalInvocationID.x);
    int gy = int(gl_GlobalInvocationID.y);
    if (gx >= p.w || gy >= p.h)
        return;
    for (int c = 0; c < 3; ++c) {
        float sum = 0.0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                int x = clamp(gx + dx, 0, p.w - 1), y = clamp(gy + dy, 0, p.h - 1);
                sum += float((2 - abs(dx)) * (2 - abs(dy))) * float(src[c * p.cstep + y * p.w + x]);
            }
        dst[c * p.cstep + gy * p.w + gx] = sfp(sum / 16.0);
    }
}
)";

bool deep(const AVFrame* f) { return f->format == AV_PIX_FMT_P010LE; }

// Kr and Kb of the frame's matrix.
std::pair<float, float> coefficients(const AVFrame* f)
{
    if (f->colorspace == AVCOL_SPC_BT2020_NCL)
        return { 0.2627f, 0.0593f };
    return { 0.2126f, 0.0722f };
}

// CHIAKI_RIFE_MODEL puts one model directory in place of every bundled one, for measurements.
std::string modelDirectory(const std::string& model)
{
    const auto overridden = qEnvironmentVariable("CHIAKI_RIFE_MODEL");
    if (!overridden.isEmpty())
        return overridden.toStdString();
    if (!QCoreApplication::instance())
        return {};
    return QCoreApplication::applicationDirPath().toStdString() + "/rife/" + model;
}

// The plane itself when its rows are contiguous, which saves a copy of every frame.
ncnn::Mat packedPlane(uint8_t* data, int linesize, int width, int height)
{
    if (linesize == width)
        return ncnn::Mat(width, height, data, (size_t)1u);
    ncnn::Mat plane(width, height, (size_t)1u, 1);
    if (plane.empty())
        return plane;
    for (int y = 0; y < height; ++y)
        std::memcpy(static_cast<uint8_t*>(plane.data) + size_t(y) * width, data + size_t(y) * linesize, width);
    return plane;
}

int luma8(const AVFrame* f, int x, int y)
{
    const uint8_t* row = f->data[0] + y * f->linesize[0];
    return deep(f) ? reinterpret_cast<const uint16_t*>(row)[x] >> 8 : row[x];
}

// Gradients of the column and row means of a picture's luma, at half resolution. A camera pan shifts
// them as a whole, while independent motion and parallax blur the match.
struct Profile {
    std::vector<float> columns, rows;
};

Profile profile(const AVFrame* f)
{
    std::vector<float> columns(f->width / 2), rows(f->height / 2);
    for (int y = 0; y < int(rows.size()); ++y)
        for (int x = 0; x < int(columns.size()); ++x) {
            const int v = luma8(f, 2 * x, 2 * y);
            columns[x] += v;
            rows[y] += v;
        }
    const auto gradient = [](std::vector<float>& values, float count) {
        for (int i = int(values.size()) - 1; i > 0; --i)
            values[i] = (values[i] - values[i - 1]) / count;
        values[0] = 0;
    };
    gradient(columns, float(rows.size()));
    gradient(rows, float(columns.size()));
    return { std::move(columns), std::move(rows) };
}

// The shift of q against p, in profile samples, when it matches clearly better than no shift.
int profileShift(const std::vector<float>& p, const std::vector<float>& q)
{
    const int n = int(p.size()), range = n / 4;
    const auto cost = [&](int shift) {
        double total = 0;
        for (int i = std::max(1, 1 - shift); i < std::min(n, n - shift); ++i)
            total += std::abs(p[i] - q[i + shift]);
        return total / (n - std::abs(shift) - 1);
    };
    int best = 0;
    double bestCost = cost(0);
    const double still = bestCost;
    for (int shift = -range; shift <= range; ++shift)
        if (const double c = cost(shift); c < bestCost)
            bestCost = c, best = shift;
    return bestCost < 0.6 * still ? best : 0;
}

// A scene cut has no in-between: interpolating across it smears two shots together. A camera pan
// by (dx, dy) is compared where the two pictures overlap. Two shots of similar brightness differ
// little pixel by pixel, but in how their luma is spread; a flare within one shot can pass for a cut,
// which only holds a frame. The thresholds keep all 33 cuts of the Sintel trailer and 150 s of
// Tears of Steel, and no other pair.
bool sceneCut(const AVFrame* a, const AVFrame* b, int dx = 0, int dy = 0)
{
    long total = 0, count = 0;
    std::array<long, 32> spread {};
    for (int y = std::max(4, 4 - dy); y < std::min(a->height, a->height - dy); y += 16)
        for (int x = std::max(4, 4 - dx); x < std::min(a->width, a->width - dx); x += 16, ++count) {
            const int before = luma8(a, x, y), after = luma8(b, x + dx, y + dy);
            total += std::abs(before - after);
            ++spread[before >> 3];
            --spread[after >> 3];
        }
    long moved = 0;
    for (long bin : spread)
        moved += std::abs(bin);
    return count && (total > 40 * count || (total >= 9 * count && moved >= 0.24 * count));
}

struct RifeRuntime {
    // Model initialization can release a partially constructed owner on failure.
    std::recursive_mutex mutex;
    std::map<std::string, std::weak_ptr<RifeFrames>> shared;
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
    ncnn::Pipeline* softener = nullptr;
    struct Uploaded {
        VideoFrameRef frame;
        ncnn::VkMat luma, chroma, rgb, soft;
        int sx = 0, sy = 0;
    };
    std::pair<VideoFrameRef, Profile> lastProfile;
    Uploaded cached;
    std::map<int, ncnn::VkMat> timesteps;
    std::mutex lock;
    bool profiling = false;
    Timing timing;
#ifdef CHIAKI_RIFE_TENSORRT
    // Takes the place of ncnn in builds with the TensorRT SDK, when this PC can run it.
    std::unique_ptr<RifeTensorRt> tensorRt;
#endif

    ncnn::Option options() const
    {
        ncnn::Option opt = flownet.opt;
        opt.blob_vkallocator = blobs;
        opt.workspace_vkallocator = blobs;
        opt.staging_vkallocator = staging;
        return opt;
    }

    ncnn::Pipeline* pipeline(const char* head, const char* body, int lx, int ly, int lz)
    {
        const std::string source = std::string(head) + samples + body;
        return pipeline(source.data(), source.size(), lx, ly, lz);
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
        const int rowBytes = f->width * (deep(f) ? 2 : 1);
        const auto luma = packedPlane(f->data[0], f->linesize[0], rowBytes, f->height);
        const auto chroma = packedPlane(f->data[1], f->linesize[1], rowBytes, f->height / 2);
        if (luma.empty() || chroma.empty())
            return false;
        u.frame = image;
        cmd.record_clone(luma, u.luma, opt);
        cmd.record_clone(chroma, u.chroma, opt);
        return !u.luma.empty() && !u.chroma.empty() && convert(u, 0, 0, cmd);
    }

    bool convert(Uploaded& u, int sx, int sy, ncnn::VkCompute& cmd)
    {
        const AVFrame* f = u.frame.get();
        const auto opt = options();
        const int wp = (f->width + padding - 1) / padding * padding, hp = (f->height + padding - 1) / padding * padding;
        u.sx = sx;
        u.sy = sy;
        u.rgb.create(wp, hp, 3, opt.use_fp16_storage ? 2u : 4u, 1, blobs);
        if (u.rgb.empty())
            return false;
        const auto [kr, kb] = coefficients(f);
        std::vector<ncnn::vk_constant_type> constants(10);
        constants[0].i = f->width;
        constants[1].i = f->height;
        constants[2].i = u.rgb.w;
        constants[3].i = u.rgb.h;
        constants[4].i = int(u.rgb.cstep);
        constants[5].i = deep(f);
        constants[6].f = kr;
        constants[7].f = kb;
        constants[8].i = sx;
        constants[9].i = sy;
        cmd.record_pipeline(toRgb, { u.luma, u.chroma, u.rgb }, constants, dispatch(wp, hp, 1));
        if (softener) {
            u.soft.create(wp, hp, 3, opt.use_fp16_storage ? 2u : 4u, 1, blobs);
            if (u.soft.empty())
                return false;
            std::vector<ncnn::vk_constant_type> c(3);
            c[0].i = u.rgb.w;
            c[1].i = u.rgb.h;
            c[2].i = int(u.rgb.cstep);
            cmd.record_pipeline(softener, { u.rgb, u.soft }, c, dispatch(wp, hp, 1));
        }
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

std::shared_ptr<RifeFrames> RifeFrames::shared(const std::string& model)
{
    // Keep the GPU resources owned by the active frame engines. ncnn's Vulkan
    // loader may already be shutting down when process-wide statics are destroyed.
    auto& gpu = runtime();
    const std::lock_guard guard(gpu.mutex);
    if (auto existing = gpu.shared[model].lock())
        return existing;

    const std::string dir = modelDirectory(model);
    if (dir.empty())
        return {};
#ifdef CHIAKI_RIFE_TENSORRT
    if (auto tensorRt = RifeTensorRt::load(model, dir)) {
        std::shared_ptr<RifeFrames> candidate(new RifeFrames);
        candidate->d->tensorRt = std::move(tensorRt);
        gpu.shared[model] = candidate;
        return candidate;
    }
#endif
    if (!gpu.owners && ncnn::create_gpu_instance() != 0)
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
    // fp16 storage already runs the convolutions on cooperative matrices. On the RTX 5070, fp16
    // arithmetic was no faster on top of that and cost 0.37 dB on park_joy.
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
    d.toRgb = d.pipeline(nv12ToRgbHead, nv12ToRgbBody, 8, 8, 1);
    d.toLuma = d.pipeline(rgbToLumaHead, rgbToLumaBody, 8, 8, 1);
    d.toChroma = d.pipeline(rgbToChromaHead, rgbToChromaBody, 8, 8, 1);
    d.timestep = d.pipeline(rife_v4_timestep_comp_data, sizeof(rife_v4_timestep_comp_data), 8, 8, 1);
    if (!d.toRgb || !d.toLuma || !d.toChroma || !d.timestep)
        return {};
    const auto& names = d.flownet.input_names();
    if (std::find_if(names.begin(), names.end(), [](const char* name) { return !std::strcmp(name, "in3"); }) != names.end()
        && !(d.softener = d.pipeline(soften, sizeof(soften) - 1, 8, 8, 1)))
        return {};
    qInfo() << "RIFE" << model.c_str() << "using" << d.device->info.device_name();
    gpu.shared[model] = candidate;
    return candidate;
}

RifeFrames::RifeFrames()
    : d(new Impl)
{
}

RifeFrames::~RifeFrames()
{
#ifdef CHIAKI_RIFE_TENSORRT
    if (d->tensorRt)
        return;
#endif
    auto& gpu = runtime();
    const std::lock_guard guard(gpu.mutex);
    d->cached = {};
    d->timesteps.clear();
    d->flownet.clear();
    for (auto* p : { d->toRgb, d->toLuma, d->toChroma, d->timestep, d->softener })
        delete p;
    if (d->device) {
        if (d->blobs) d->device->reclaim_blob_allocator(d->blobs);
        if (d->staging) d->device->reclaim_staging_allocator(d->staging);
    }
    d.reset();
    if (--gpu.owners == 0)
        ncnn::destroy_gpu_instance();
}

void RifeFrames::setProfiling(bool enabled)
{
    const std::lock_guard guard(d->lock);
    d->profiling = enabled;
    d->timing = {};
}

RifeFrames::Timing RifeFrames::timing() const
{
    const std::lock_guard guard(d->lock);
    return d->timing;
}

bool RifeFrames::accepts(const AVFrame* f)
{
    return f && (f->format == AV_PIX_FMT_NV12 || f->format == AV_PIX_FMT_P010LE) && f->data[0] && f->data[1]
        && f->width > 0 && f->height > 0 && f->width % 4 == 0 && f->height % 2 == 0 && f->width <= 1920
        && f->height <= 1080 && (f->color_range == AVCOL_RANGE_MPEG || f->color_range == AVCOL_RANGE_UNSPECIFIED)
        && (f->colorspace == AVCOL_SPC_BT709 || f->colorspace == AVCOL_SPC_UNSPECIFIED
            || f->colorspace == AVCOL_SPC_BT2020_NCL);
}

bool RifeFrames::interpolate(const VideoFrameRef& a, const VideoFrameRef& b, int multiplier,
                            std::vector<VideoFrameRef>& out, const GeneratedFrameReady& ready)
{
    out.clear();
    if (!accepts(a.get()) || !accepts(b.get()) || a->width != b->width || a->height != b->height
        || a->format != b->format || a->colorspace != b->colorspace || multiplier < 2)
        return false;
    const std::lock_guard guard(d->lock);
    // A fast camera pan moves everything further than the network can follow. Both pictures are moved
    // halfway towards each other first, so it only sees what is left: parallax and moving objects.
    const Profile before = d->lastProfile.first == a ? std::move(d->lastProfile.second) : profile(a.get());
    d->lastProfile = { b, profile(b.get()) };
    int shiftX = 2 * profileShift(before.columns, d->lastProfile.second.columns);
    int shiftY = 2 * profileShift(before.rows, d->lastProfile.second.rows);
    if (std::abs(shiftX) + std::abs(shiftY) < 16)
        shiftX = shiftY = 0;
    if (sceneCut(a.get(), b.get(), shiftX, shiftY)) {
        for (int k = 1; k < multiplier; ++k)
            out.push_back(2 * k < multiplier ? a : b);
        return true;
    }
    const auto [kr, kb] = coefficients(b.get());
#ifdef CHIAKI_RIFE_TENSORRT
    if (d->tensorRt) {
        const bool ok = d->tensorRt->interpolate(a, b, multiplier, shiftX, shiftY, kr, kb, out, ready,
            d->profiling ? &d->timing : nullptr);
        d->timing.pairs += ok && d->profiling;
        return ok;
    }
#endif
    const int w = a->width, h = a->height, rowBytes = w * (deep(b.get()) ? 2 : 1), perWord = deep(b.get()) ? 2 : 4;
    auto discardUnsubmitted = qScopeGuard([this] { d->timesteps.clear(); });
    const auto opt = d->options();
    Impl::Uploaded first;
    Impl::Uploaded second;
    auto mark = std::chrono::steady_clock::now();
    const auto lap = [&](double& total) {
        const auto now = std::chrono::steady_clock::now();
        total += std::chrono::duration<double, std::milli>(now - mark).count();
        mark = now;
    };
    for (int k = 1; k < multiplier; ++k) {
        ncnn::VkCompute cmd(d->device);
        const auto stage = [&](double& total) {
            if (!d->profiling)
                return true;
            if (cmd.submit_and_wait() != 0 || cmd.reset() != 0)
                return false;
            lap(total);
            return true;
        };
        if (k == 1) {
            if (d->cached.frame == a)
                first = d->cached;
            else if (!d->upload(a, first, cmd))
                return false;
            if (!d->upload(b, second, cmd))
                return false;
            if (shiftX || shiftY) {
                if (!d->convert(first, shiftX / 2, shiftY / 2, cmd)
                    || !d->convert(second, shiftX / 2 - shiftX, shiftY / 2 - shiftY, cmd))
                    return false;
            } else if ((first.sx || first.sy) && !d->convert(first, 0, 0, cmd)) {
                return false;
            }
        }
        if (!stage(d->timing.upload))
            return false;
        ncnn::Extractor ex = d->flownet.create_extractor();
        ex.set_blob_vkallocator(d->blobs);
        ex.set_workspace_vkallocator(d->blobs);
        ex.set_staging_vkallocator(d->staging);
        ex.input("in0", d->softener ? first.soft : first.rgb);
        ex.input("in1", d->softener ? second.soft : second.rgb);
        if (d->softener) {
            ex.input("in3", first.rgb);
            ex.input("in4", second.rgb);
        }
        ex.input("in2", d->phase(k, multiplier, first.rgb.w, first.rgb.h, cmd));
        ncnn::VkMat rgb;
        if (ex.extract("out0", rgb, cmd) != 0 || rgb.elempack != 1 || !stage(d->timing.inference))
            return false;
        ncnn::VkMat lumaOut, chromaOut;
        lumaOut.create(rowBytes, h, (size_t)1u, 1, d->blobs);
        chromaOut.create(rowBytes, h / 2, (size_t)1u, 1, d->blobs);
        if (lumaOut.empty() || chromaOut.empty())
            return false;
        std::vector<ncnn::vk_constant_type> constants(9);
        constants[0].i = w;
        constants[1].i = h;
        constants[2].i = rgb.w;
        constants[3].i = int(rgb.cstep);
        constants[4].i = deep(b.get());
        constants[5].f = kr;
        constants[6].f = kb;
        // The aligned pictures meet halfway; frame k of multiplier sits (k / multiplier - 1/2) of the way on.
        constants[7].i = int(std::lround((double(k) / multiplier - 0.5) * shiftX));
        constants[8].i = int(std::lround((double(k) / multiplier - 0.5) * shiftY));
        cmd.record_pipeline(d->toLuma, { rgb, first.luma, second.luma, lumaOut }, constants, Impl::dispatch(w / perWord, h, 1));
        cmd.record_pipeline(d->toChroma, { rgb, first.luma, second.luma, first.chroma, second.chroma, chromaOut }, constants,
            Impl::dispatch(w / perWord, h / 2, 1));
        auto frame = ownVideoFrame(av_frame_alloc());
        if (!frame || av_frame_copy_props(frame.get(), b.get()) < 0)
            return false;
        frame->format = b->format;
        frame->width = w;
        frame->height = h;
        if (av_frame_get_buffer(frame.get(), 64) < 0)
            return false;
        // The readback lands in the frame itself when its rows are contiguous.
        ncnn::Mat luma, chroma;
        if (frame->linesize[0] == rowBytes)
            luma = ncnn::Mat(rowBytes, h, frame->data[0], (size_t)1u);
        if (frame->linesize[1] == rowBytes)
            chroma = ncnn::Mat(rowBytes, h / 2, frame->data[1], (size_t)1u);
        cmd.record_clone(lumaOut, luma, opt);
        cmd.record_clone(chromaOut, chroma, opt);
        if (cmd.submit_and_wait() != 0 || luma.empty() || chroma.empty())
            return false;
        if (luma.data != frame->data[0])
            for (int y = 0; y < h; ++y)
                std::memcpy(frame->data[0] + y * frame->linesize[0], static_cast<const uint8_t*>(luma.data) + size_t(y) * rowBytes, rowBytes);
        if (chroma.data != frame->data[1])
            for (int y = 0; y < h / 2; ++y)
                std::memcpy(frame->data[1] + y * frame->linesize[1], static_cast<const uint8_t*>(chroma.data) + size_t(y) * rowBytes, rowBytes);
        if (d->profiling)
            lap(d->timing.readback);
        if (ready && multiplier > 2)
            ready(k, frame);
        out.push_back(std::move(frame));
    }
    d->timing.pairs += d->profiling;
    discardUnsubmitted.dismiss();
    d->cached = second;
    return true;
}
