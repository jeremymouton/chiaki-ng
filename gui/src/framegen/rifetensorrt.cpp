#include "rifetensorrt.h"

#include <NvInfer.h>
#include <NvOnnxParser.h>
#include <cuda_runtime_api.h>
#include <nvrtc.h>

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <chrono>
#include <cmath>
#include <string>
#include <type_traits>
#define NOMINMAX
#include <windows.h>

namespace {
// One engine size serves every accepted picture (up to 1920x1080), placed top left and padded to the
// multiple of 32 RIFE needs. A fixed shape lets TensorRT compile its kernels once, before the stream.
constexpr int engineWidth = 1920, engineHeight = 1088;
constexpr size_t plane = size_t(engineWidth) * engineHeight;

// The CUDA side of rifeframes.cpp's shaders, compiled with NVRTC for the GPU at hand. Pictures are
// limited-range 8-bit NV12 or 10-bit P010 (ten bits at the top of each word); the network takes and gives
// float planes of the stream's non-linear R'G'B' and runs in FP16 inside.
const char kernels[] = R"(
typedef unsigned char u8;
__device__ int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
__device__ float clampf(float v, float lo, float hi) { return fminf(fmaxf(v, lo), hi); }
__device__ int at(const u8* p, int pitch, int x, int y, int deep)
{
    const u8* row = p + (size_t)y * pitch;
    return deep ? ((const unsigned short*)row)[x] >> 6 : row[x];
}
__device__ void put(u8* p, int pitch, int x, int y, int deep, int value)
{
    u8* row = p + (size_t)y * pitch;
    if (deep) ((unsigned short*)row)[x] = (unsigned short)(value << 6); else row[x] = (u8)value;
}
#define PIXEL int gx = blockIdx.x * blockDim.x + threadIdx.x, gy = blockIdx.y * blockDim.y + threadIdx.y

// Reads the picture moved by (sx, sy). Chroma comes from the nearest sample: the network only needs
// plausible colour, and the output chroma is recomputed from its RGB.
extern "C" __global__ void toRgb(const u8* luma, const u8* chroma, int pitch, int w, int h, int deep, float kr,
                                 float kb, int sx, int sy, float* rgb, int outw, int outh)
{
    PIXEL;
    if (gx >= outw || gy >= outh) return;
    float r = 0.f, g = 0.f, b = 0.f;
    if (gx < w && gy < h) {
        float s = deep ? 4.f : 1.f;
        int x = clampi(gx - sx, 0, w - 1), yy = clampi(gy - sy, 0, h - 1);
        float y = (at(luma, pitch, x, yy, deep) - 16.f * s) / (219.f * s);
        float u = (at(chroma, pitch, x / 2 * 2, yy / 2, deep) - 128.f * s) / (224.f * s);
        float v = (at(chroma, pitch, x / 2 * 2 + 1, yy / 2, deep) - 128.f * s) / (224.f * s);
        r = y + 2.f * (1.f - kr) * v;
        b = y + 2.f * (1.f - kb) * u;
        g = (y - kr * r - kb * b) / (1.f - kr - kb);
    }
    size_t plane = (size_t)outw * outh, o = (size_t)gy * outw + gx;
    rgb[o] = clampf(r, 0.f, 1.f);
    rgb[plane + o] = clampf(g, 0.f, 1.f);
    rgb[2 * plane + o] = clampf(b, 0.f, 1.f);
}

extern "C" __global__ void soften(const float* src, float* dst, int w, int h, int channels)
{
    PIXEL;
    if (gx >= w || gy >= h) return;
    size_t plane = (size_t)w * h;
    for (int c = 0; c < channels; ++c) {
        float sum = 0.f;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                int x = clampi(gx + dx, 0, w - 1), y = clampi(gy + dy, 0, h - 1);
                sum += float((2 - abs(dx)) * (2 - abs(dy))) * src[c * plane + (size_t)y * w + x];
            }
        dst[c * plane + (size_t)gy * w + gx] = sum / 16.f;
    }
}

extern "C" __global__ void fill(float* dst, int w, int h, float value)
{
    PIXEL;
    if (gx < w && gy < h) dst[(size_t)gy * w + gx] = value;
}

// The sampling grid and its scale, which vs-mlrt's models take as input channels 7 to 10.
extern "C" __global__ void grid(float* dst, int w, int h)
{
    PIXEL;
    if (gx >= w || gy >= h) return;
    size_t plane = (size_t)w * h, o = (size_t)gy * w + gx;
    dst[o] = 2.f * gx / (w - 1) - 1.f;
    dst[plane + o] = 2.f * gy / (h - 1) - 1.f;
    dst[2 * plane + o] = 2.f / (w - 1);
    dst[3 * plane + o] = 2.f / (h - 1);
}

// Pixels that match in both source frames keep the source value, so HUD text and other static overlays
// stay sharp while the scene behind them moves. The network's picture is read moved back by (ox, oy).
extern "C" __global__ void toLuma(const float* rgb, int rgbw, int rgbh, const u8* lumaA, const u8* lumaB, u8* out,
                                  int pitch, int w, int h, int deep, float kr, float kb, int ox, int oy)
{
    PIXEL;
    if (gx >= w || gy >= h) return;
    int tolerance = deep ? 8 : 2;
    bool still = true;
    for (int dy = -1; dy <= 1 && still; ++dy)
        for (int dx = -1; dx <= 1 && still; ++dx) {
            int x = clampi(gx + dx, 0, w - 1), y = clampi(gy + dy, 0, h - 1);
            still = abs(at(lumaA, pitch, x, y, deep) - at(lumaB, pitch, x, y, deep)) <= tolerance;
        }
    int value;
    if (still) {
        value = at(lumaA, pitch, gx, gy, deep);
    } else {
        size_t plane = (size_t)rgbw * rgbh, o = (size_t)clampi(gy - oy, 0, h - 1) * rgbw + clampi(gx - ox, 0, w - 1);
        float y = kr * rgb[o] + (1.f - kr - kb) * rgb[plane + o] + kb * rgb[2 * plane + o];
        float s = deep ? 4.f : 1.f;
        value = (int)clampf(rintf(s * (16.f + 219.f * y)), 0.f, 255.f * s);
    }
    put(out, pitch, gx, gy, deep, value);
}

// One thread per U and V pair.
extern "C" __global__ void toChroma(const float* rgb, int rgbw, int rgbh, const u8* lumaA, const u8* lumaB,
                                    const u8* chromaA, const u8* chromaB, u8* out, int pitch, int w, int h, int deep,
                                    float kr, float kb, int ox, int oy)
{
    PIXEL;
    if (gx >= w / 2 || gy >= h / 2) return;
    int tolerance = deep ? 8 : 2, x = 2 * gx, y = 2 * gy;
    bool keep = abs(at(chromaA, pitch, x, gy, deep) - at(chromaB, pitch, x, gy, deep)) <= tolerance
        && abs(at(chromaA, pitch, x + 1, gy, deep) - at(chromaB, pitch, x + 1, gy, deep)) <= tolerance;
    for (int dy = 0; dy < 2 && keep; ++dy)
        for (int dx = 0; dx < 2 && keep; ++dx)
            keep = abs(at(lumaA, pitch, x + dx, y + dy, deep) - at(lumaB, pitch, x + dx, y + dy, deep)) <= tolerance;
    int u, v;
    if (keep) {
        u = at(chromaA, pitch, x, gy, deep);
        v = at(chromaA, pitch, x + 1, gy, deep);
    } else {
        size_t plane = (size_t)rgbw * rgbh;
        float r = 0.f, g = 0.f, b = 0.f;
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                size_t o = (size_t)clampi(y + dy - oy, 0, h - 1) * rgbw + clampi(x + dx - ox, 0, w - 1);
                r += rgb[o];
                g += rgb[plane + o];
                b += rgb[2 * plane + o];
            }
        r *= .25f, g *= .25f, b *= .25f;
        float luma = kr * r + (1.f - kr - kb) * g + kb * b, s = deep ? 4.f : 1.f;
        u = (int)clampf(rintf(s * (128.f + 224.f * (b - luma) / (2.f * (1.f - kb)))), 0.f, 255.f * s);
        v = (int)clampf(rintf(s * (128.f + 224.f * (r - luma) / (2.f * (1.f - kr)))), 0.f, 255.f * s);
    }
    put(out, pitch, x, gy, deep, u);
    put(out, pitch, x + 1, gy, deep, v);
}
)";

class Logger : public nvinfer1::ILogger {
    void log(Severity severity, const char* message) noexcept override
    {
        if (severity <= Severity::kWARNING)
            qWarning() << "TensorRT:" << message;
    }
};

Logger& logger()
{
    static Logger instance;
    return instance;
}

HMODULE loadBeside(const wchar_t* name)
{
    return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

// The SDK's DLLs are delay-loaded, so a build that has them still starts where they are missing.
bool runtimeLoaded()
{
    static const bool loaded = [] {
        for (const wchar_t* name : { L"cudart64_12.dll", L"tensorrt_rtx_1_7.dll", L"tensorrt_onnxparser_rtx_1_7.dll" })
            if (!loadBeside(name))
                return false;
        return true;
    }();
    return loaded;
}

// NVRTC has no import library in the SDK's wheels; its builtins DLL is found beside it.
std::string compileKernels(const cudaDeviceProp& gpu)
{
    HMODULE nvrtc = loadBeside(L"nvrtc64_120_0.dll");
    if (!nvrtc)
        return {};
    const auto resolve = [nvrtc](auto& function, const char* name) {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(GetProcAddress(nvrtc, name));
        return function != nullptr;
    };
    decltype(&nvrtcCreateProgram) create;
    decltype(&nvrtcCompileProgram) compile;
    decltype(&nvrtcGetCUBINSize) cubinSize;
    decltype(&nvrtcGetCUBIN) getCubin;
    decltype(&nvrtcGetProgramLogSize) logSize;
    decltype(&nvrtcGetProgramLog) getLog;
    decltype(&nvrtcDestroyProgram) destroy;
    if (!resolve(create, "nvrtcCreateProgram") || !resolve(compile, "nvrtcCompileProgram")
        || !resolve(cubinSize, "nvrtcGetCUBINSize") || !resolve(getCubin, "nvrtcGetCUBIN")
        || !resolve(logSize, "nvrtcGetProgramLogSize") || !resolve(getLog, "nvrtcGetProgramLog")
        || !resolve(destroy, "nvrtcDestroyProgram"))
        return {};
    nvrtcProgram program;
    if (create(&program, kernels, "rife.cu", 0, nullptr, nullptr) != NVRTC_SUCCESS)
        return {};
    const std::string arch = "--gpu-architecture=sm_" + std::to_string(gpu.major * 10 + gpu.minor);
    const char* options[] = { arch.c_str() };
    std::string cubin;
    size_t size = 0;
    if (compile(program, 1, options) == NVRTC_SUCCESS && cubinSize(program, &size) == NVRTC_SUCCESS) {
        cubin.resize(size);
        if (getCubin(program, cubin.data()) != NVRTC_SUCCESS)
            cubin.clear();
    } else if (logSize(program, &size) == NVRTC_SUCCESS) {
        std::string log(size, '\0');
        getLog(program, log.data());
        qWarning() << "RIFE TensorRT kernels did not compile:" << log.c_str();
    }
    destroy(&program);
    return cubin;
}

template <typename... Args>
bool launch(cudaKernel_t kernel, int width, int height, cudaStream_t stream, Args... args)
{
    void* parameters[] = { &args... };
    const dim3 block(16, 16), groups((width + 15) / 16, (height + 15) / 16);
    return cudaLaunchKernel(reinterpret_cast<const void*>(kernel), groups, block, parameters, 0, stream) == cudaSuccess;
}

bool deep(const AVFrame* f) { return f->format == AV_PIX_FMT_P010LE; }
}

struct RifeTensorRt::Impl {
    std::unique_ptr<nvinfer1::IRuntime> runtime;
    std::unique_ptr<nvinfer1::ICudaEngine> engine;
    std::unique_ptr<nvinfer1::IRuntimeConfig> config;
    std::unique_ptr<nvinfer1::IRuntimeCache> cache;
    std::unique_ptr<nvinfer1::IExecutionContext> context;
    cudaStream_t stream = nullptr;
    cudaLibrary_t library = nullptr;
    cudaKernel_t toRgb = nullptr, soften = nullptr, fill = nullptr, grid = nullptr, toLuma = nullptr, toChroma = nullptr;
    // The network's inputs: "input" holds the softened frames, the timestep and the grid, "sharp" the frames.
    float *input = nullptr, *sharp = nullptr, *output = nullptr;
    // Each source picture's planes on the GPU; the newer one of a pair is the older one of the next.
    struct Source {
        std::weak_ptr<AVFrame> frame;
        uint8_t* data = nullptr;
        size_t size = 0;
    } sources[2];
    uint8_t* result = nullptr;
    size_t resultSize = 0;

    ~Impl()
    {
        if (stream)
            cudaStreamSynchronize(stream);
        context.reset();
        config.reset();
        cache.reset();
        engine.reset();
        runtime.reset();
        for (void* buffer : { (void*)input, (void*)sharp, (void*)output, (void*)result, (void*)sources[0].data, (void*)sources[1].data })
            if (buffer)
                cudaFree(buffer);
        if (stream)
            cudaStreamDestroy(stream);
        if (library)
            cudaLibraryUnload(library);
    }

    // Room for a picture's luma and chroma, one plane after the other.
    static bool reserve(uint8_t*& buffer, size_t& capacity, size_t size)
    {
        if (capacity >= size)
            return true;
        if (buffer)
            cudaFree(buffer);
        buffer = nullptr;
        capacity = 0;
        if (cudaMalloc(reinterpret_cast<void**>(&buffer), size) != cudaSuccess)
            return false;
        capacity = size;
        return true;
    }

    const Source* upload(const VideoFrameRef& image, const Source* keep)
    {
        for (auto& source : sources)
            if (source.frame.lock() == image)
                return &source;
        Source& source = &sources[0] == keep ? sources[1] : sources[0];
        const AVFrame* f = image.get();
        const size_t row = size_t(f->width) * (deep(f) ? 2 : 1), lumaSize = row * f->height;
        source.frame.reset();
        if (!reserve(source.data, source.size, lumaSize * 3 / 2)
            || cudaMemcpy2DAsync(source.data, row, f->data[0], f->linesize[0], row, f->height, cudaMemcpyHostToDevice, stream)
                != cudaSuccess
            || cudaMemcpy2DAsync(source.data + lumaSize, row, f->data[1], f->linesize[1], row, f->height / 2,
                   cudaMemcpyHostToDevice, stream)
                != cudaSuccess)
            return nullptr;
        source.frame = image;
        return &source;
    }
};

RifeTensorRt::RifeTensorRt()
    : d(std::make_unique<Impl>())
{
}

RifeTensorRt::~RifeTensorRt() = default;

std::unique_ptr<RifeTensorRt> RifeTensorRt::load(const std::string& model, const std::string& directory)
{
    const std::string onnx = directory + "/rife.onnx";
    if (!QFile::exists(QString::fromStdString(onnx)) || !runtimeLoaded())
        return {};
    int device = 0;
    cudaDeviceProp gpu {};
    if (cudaGetDevice(&device) != cudaSuccess || cudaGetDeviceProperties(&gpu, device) != cudaSuccess)
        return {};
    const auto started = std::chrono::steady_clock::now();
    std::unique_ptr<RifeTensorRt> rife(new RifeTensorRt);
    auto& d = *rife->d;
    const std::string cubin = compileKernels(gpu);
    if (cubin.empty() || cudaLibraryLoadData(&d.library, cubin.data(), nullptr, nullptr, 0, nullptr, nullptr, 0) != cudaSuccess)
        return {};
    const std::pair<cudaKernel_t*, const char*> entries[] = { { &d.toRgb, "toRgb" }, { &d.soften, "soften" },
        { &d.fill, "fill" }, { &d.grid, "grid" }, { &d.toLuma, "toLuma" }, { &d.toChroma, "toChroma" } };
    for (auto [kernel, name] : entries)
        if (cudaLibraryGetKernel(kernel, d.library, name) != cudaSuccess)
            return {};

    std::unique_ptr<nvinfer1::IBuilder> builder(nvinfer1::createInferBuilder(logger()));
    std::unique_ptr<nvinfer1::INetworkDefinition> network(builder ? builder->createNetworkV2(0) : nullptr);
    std::unique_ptr<nvonnxparser::IParser> parser(network ? nvonnxparser::createParser(*network, logger()) : nullptr);
    if (!parser || !parser->parseFromFile(onnx.c_str(), int(nvinfer1::ILogger::Severity::kWARNING)))
        return {};
    std::unique_ptr<nvinfer1::IBuilderConfig> config(builder->createBuilderConfig());
    auto* profile = builder->createOptimizationProfile();
    for (auto [name, channels] : { std::pair { "input", 11 }, std::pair { "sharp", 6 } })
        for (auto selector : { nvinfer1::OptProfileSelector::kMIN, nvinfer1::OptProfileSelector::kOPT,
                 nvinfer1::OptProfileSelector::kMAX })
            profile->setDimensions(name, selector, nvinfer1::Dims4 { 1, channels, engineHeight, engineWidth });
    config->addOptimizationProfile(profile);
    std::unique_ptr<nvinfer1::IHostMemory> plan(builder->buildSerializedNetwork(*network, *config));
    if (!plan)
        return {};
    d.runtime.reset(nvinfer1::createInferRuntime(logger()));
    d.engine.reset(d.runtime ? d.runtime->deserializeCudaEngine(plan->data(), plan->size()) : nullptr);
    if (!d.engine)
        return {};
    d.config.reset(d.engine->createRuntimeConfig());
    d.cache.reset(d.config ? d.config->createRuntimeCache() : nullptr);
    if (!d.cache)
        return {};
    // TensorRT compiles its kernels for this GPU on first use; the cache keeps them for the next start.
    const QString cacheDirectory = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/rife-tensorrt";
    const QString cachePath
        = QStringLiteral("%1/%2-%3.cache").arg(cacheDirectory, QString::fromStdString(model), QString::fromLatin1(gpu.name));
    QFile cached(cachePath);
    if (cached.open(QIODevice::ReadOnly)) {
        const QByteArray blob = cached.readAll();
        d.cache->deserialize(blob.constData(), size_t(blob.size()));
    }
    d.config->setRuntimeCache(*d.cache);
    d.context.reset(d.engine->createExecutionContext(d.config.get()));
    if (!d.context || cudaStreamCreateWithFlags(&d.stream, cudaStreamNonBlocking) != cudaSuccess
        || cudaMalloc(reinterpret_cast<void**>(&d.input), 11 * plane * sizeof(float)) != cudaSuccess || cudaMalloc(reinterpret_cast<void**>(&d.sharp), 6 * plane * sizeof(float)) != cudaSuccess
        || cudaMalloc(reinterpret_cast<void**>(&d.output), 3 * plane * sizeof(float)) != cudaSuccess
        || cudaMemsetAsync(d.input, 0, 7 * plane * sizeof(float), d.stream) != cudaSuccess
        || cudaMemsetAsync(d.sharp, 0, 6 * plane * sizeof(float), d.stream) != cudaSuccess
        || !launch(d.grid, engineWidth, engineHeight, d.stream, d.input + 7 * plane, engineWidth, engineHeight)
        || !d.context->setInputShape("input", nvinfer1::Dims4 { 1, 11, engineHeight, engineWidth })
        || !d.context->setInputShape("sharp", nvinfer1::Dims4 { 1, 6, engineHeight, engineWidth })
        || !d.context->setTensorAddress("input", d.input) || !d.context->setTensorAddress("sharp", d.sharp)
        || !d.context->setTensorAddress("output", d.output) || !d.context->enqueueV3(d.stream)
        || cudaStreamSynchronize(d.stream) != cudaSuccess)
        return {};
    if (QDir().mkpath(cacheDirectory)) {
        std::unique_ptr<nvinfer1::IHostMemory> blob(d.cache->serialize());
        QFile out(cachePath);
        if (blob && out.open(QIODevice::WriteOnly))
            out.write(static_cast<const char*>(blob->data()), qint64(blob->size()));
    }
    qInfo() << "RIFE" << model.c_str() << "on TensorRT for RTX," << gpu.name << "ready in"
            << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() << "ms";
    return rife;
}

bool RifeTensorRt::interpolate(const VideoFrameRef& a, const VideoFrameRef& b, int multiplier, int shiftX, int shiftY,
    float kr, float kb, std::vector<VideoFrameRef>& out, const GeneratedFrameReady& ready, RifeFrames::Timing* timing)
{
    const int w = b->width, h = b->height, isDeep = deep(b.get());
    const int row = w * (isDeep ? 2 : 1);
    const size_t lumaSize = size_t(row) * h;
    if (w > engineWidth || h > engineHeight)
        return false;
    auto mark = std::chrono::steady_clock::now();
    const auto stage = [&](double RifeFrames::Timing::*total) {
        if (!timing)
            return true;
        if (cudaStreamSynchronize(d->stream) != cudaSuccess)
            return false;
        const auto now = std::chrono::steady_clock::now();
        timing->*total += std::chrono::duration<double, std::milli>(now - mark).count();
        mark = now;
        return true;
    };
    const auto* first = d->upload(a, nullptr);
    const auto* second = first ? d->upload(b, first) : nullptr;
    if (!second || !Impl::reserve(d->result, d->resultSize, lumaSize * 3 / 2))
        return false;
    // The aligned pictures meet halfway, as in RifeFrames.
    if (!launch(d->toRgb, engineWidth, engineHeight, d->stream, first->data, first->data + lumaSize, row, w, h, isDeep,
            kr, kb, shiftX / 2, shiftY / 2, d->sharp, engineWidth, engineHeight)
        || !launch(d->toRgb, engineWidth, engineHeight, d->stream, second->data, second->data + lumaSize, row, w, h,
            isDeep, kr, kb, shiftX / 2 - shiftX, shiftY / 2 - shiftY, d->sharp + 3 * plane, engineWidth, engineHeight)
        || !launch(d->soften, engineWidth, engineHeight, d->stream, d->sharp, d->input, engineWidth, engineHeight, 6)
        || !stage(&RifeFrames::Timing::upload))
        return false;
    for (int k = 1; k < multiplier; ++k) {
        if (!launch(d->fill, engineWidth, engineHeight, d->stream, d->input + 6 * plane, engineWidth, engineHeight,
                float(k) / multiplier)
            || !d->context->enqueueV3(d->stream) || !stage(&RifeFrames::Timing::inference))
            return false;
        const int ox = int(std::lround((double(k) / multiplier - 0.5) * shiftX));
        const int oy = int(std::lround((double(k) / multiplier - 0.5) * shiftY));
        if (!launch(d->toLuma, w, h, d->stream, d->output, engineWidth, engineHeight, first->data, second->data, d->result,
                row, w, h, isDeep, kr, kb, ox, oy)
            || !launch(d->toChroma, w / 2, h / 2, d->stream, d->output, engineWidth, engineHeight, first->data,
                second->data, first->data + lumaSize, second->data + lumaSize, d->result + lumaSize, row, w, h, isDeep,
                kr, kb, ox, oy))
            return false;
        auto frame = ownVideoFrame(av_frame_alloc());
        if (!frame || av_frame_copy_props(frame.get(), b.get()) < 0)
            return false;
        frame->format = b->format;
        frame->width = w;
        frame->height = h;
        if (av_frame_get_buffer(frame.get(), 64) < 0
            || cudaMemcpy2DAsync(frame->data[0], frame->linesize[0], d->result, row, row, h, cudaMemcpyDeviceToHost,
                   d->stream)
                != cudaSuccess
            || cudaMemcpy2DAsync(frame->data[1], frame->linesize[1], d->result + lumaSize, row, row, h / 2,
                   cudaMemcpyDeviceToHost, d->stream)
                != cudaSuccess
            || cudaStreamSynchronize(d->stream) != cudaSuccess)
            return false;
        stage(&RifeFrames::Timing::readback);
        if (ready && multiplier > 2)
            ready(k, frame);
        out.push_back(std::move(frame));
    }
    return true;
}
