#include "metalframes.h"
#include "framebufferpool.h"
#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <Vision/Vision.h>
#include <QFile>
#include <QScreen>
#include <QDebug>
#include <array>
#include <cmath>
#include <mutex>

namespace {
struct Plane {
    MTLPixelFormat format;
    int width, height, stride;
};

struct Layout {
    std::array<Plane, 3> planes {};
    int count;
    float lumaScale;
    float quantum;
    explicit Layout(const AVFrame* f)
    {
        bool p010 = f->format == AV_PIX_FMT_P010LE, planar10 = f->format == AV_PIX_FMT_YUV420P10LE;
        bool wide = p010 || planar10;
        bool packed = p010 || f->format == AV_PIX_FMT_NV12;
        count = packed ? 2 : 3;
        lumaScale = planar10 ? 65535.f / 1023.f : 1.f;
        quantum = p010 ? 64.f / 65535.f : 0.f;
        for (int i = 0; i < count; ++i) {
            int w = i ? (f->width + 1) / 2 : f->width, h = i ? (f->height + 1) / 2 : f->height;
            bool rg = packed && i;
            auto fmt = wide ? (rg ? MTLPixelFormatRG16Unorm : MTLPixelFormatR16Unorm)
                            : (rg ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm);
            planes[i] = { fmt, w, h, w * (wide ? 2 : 1) * (rg ? 2 : 1) };
        }
    }
};
using Textures = std::array<id<MTLTexture>, 3>;
void releaseMetalBuffer(void* handle, uint8_t*) { CFRelease(handle); }

AVBufferRef* allocateMetalBuffer(void* context, size_t length)
{
    id<MTLDevice> device = (__bridge id<MTLDevice>)context;
    auto buffer = [device newBufferWithLength:length options:MTLResourceStorageModeShared];
    if (!buffer)
        return nullptr;
    void* handle = (__bridge_retained void*)buffer;
    auto* ref = av_buffer_create(static_cast<uint8_t*>(buffer.contents), length, releaseMetalBuffer, handle, 0);
    if (!ref)
        CFRelease(handle);
    return ref;
}

// Vision's flow is estimated on a luma copy about 480 pixels wide: on an M1 Pro one A-to-B flow
// takes about 10 ms there, and tracks game motion better than full-size block matching.
constexpr int flowWidth = 480;

CVPixelBufferRef shrinkLuma(const AVFrame* f)
{
    const int factor = std::max(1, f->width / flowWidth), w = f->width / factor, h = f->height / factor;
    const bool wide = f->format == AV_PIX_FMT_P010LE || f->format == AV_PIX_FMT_YUV420P10LE;
    // P010 keeps its 10 bits at the top of each word, planar 10-bit at the bottom.
    const int shift = f->format == AV_PIX_FMT_P010LE ? 8 : f->format == AV_PIX_FMT_YUV420P10LE ? 2 : 0;
    CVPixelBufferRef out = nullptr;
    NSDictionary* attributes = @{ (id)kCVPixelBufferIOSurfacePropertiesKey: @{} };
    if (CVPixelBufferCreate(nullptr, w, h, kCVPixelFormatType_OneComponent8, (__bridge CFDictionaryRef)attributes, &out)
        != kCVReturnSuccess)
        return nullptr;
    CVPixelBufferLockBaseAddress(out, 0);
    auto* dst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(out));
    const size_t dstride = CVPixelBufferGetBytesPerRow(out);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            unsigned sum = 0;
            for (int j = 0; j < factor; ++j) {
                const uint8_t* row = f->data[0] + size_t(y * factor + j) * f->linesize[0];
                for (int i = 0; i < factor; ++i)
                    sum += wide ? reinterpret_cast<const uint16_t*>(row)[x * factor + i] >> shift : row[x * factor + i];
            }
            dst[y * dstride + x] = uint8_t(std::min(255u, sum / unsigned(factor * factor)));
        }
    CVPixelBufferUnlockBaseAddress(out, 0);
    return out;
}

void run(id<MTLComputeCommandEncoder> encoder, id<MTLComputePipelineState> kernel, int w, int h)
{
    [encoder setComputePipelineState:kernel];
    [encoder dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [encoder endEncoding];
}
}

struct MetalFrames::Impl {
    FrameBufferPool outputPools[3];
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> estimate = nil, propagate = nil, assess = nil, refine = nil, synthesize = nil;
    id<MTLComputePipelineState> camera = nil, wholeFrame = nil, flowSynthesize = nil, assessFlow = nil, followFlow = nil;
    id<MTLComputePipelineState> extrapolate = nil;
    bool attempted = false;
    // Vision runs on its own queue so it adds no delay: each pair uses the flow of the pair
    // before, and the block vectors take over wherever that no longer fits.
    dispatch_queue_t visionQueue = dispatch_queue_create("chiaki.vision-flow", DISPATCH_QUEUE_SERIAL);
    std::mutex visionLock;
    bool visionBusy = false;
    // Pairs to go without the flow after one arrived while Vision was still busy: alternating
    // flow and block-only pairs would flicker.
    int visionLag = 0;
    CVPixelBufferRef finishedFlow = nullptr;
    std::weak_ptr<AVFrame> finishedTo;
    // Used on visionQueue only. The luma of a pair's current frame is the next pair's previous.
    VNSequenceRequestHandler* flowHandler = nil;
    CVPixelBufferRef shrunk = nullptr;
    std::weak_ptr<AVFrame> shrunkFrame;
    id<MTLTexture> flow = nil;

    ~Impl()
    {
        dispatch_sync(visionQueue, ^{});
        if (shrunk)
            CVPixelBufferRelease(shrunk);
        if (finishedFlow)
            CVPixelBufferRelease(finishedFlow);
    }
    // The command buffer completes before interpolate() returns, so working textures can be
    // reused by the next pair of the same size.
    Textures inputs[2] {};
    std::weak_ptr<AVFrame> lastCurrent;
    std::array<id<MTLTexture>, 8> fields {};

    id<MTLTexture> reuse(id<MTLTexture> __strong& slot, MTLTextureDescriptor* desc)
    {
        if (!slot || slot.width != desc.width || slot.height != desc.height || slot.pixelFormat != desc.pixelFormat
            || slot.mipmapLevelCount != desc.mipmapLevelCount)
            slot = [device newTextureWithDescriptor:desc];
        return slot;
    }

    bool prepare()
    {
        if (attempted)
            return synthesize && refine && assess && propagate && estimate && queue;
        attempted = true;
        device = MTLCreateSystemDefaultDevice();
        QFile file(":/framegen/motion.metal");
        if (!device || !file.open(QIODevice::ReadOnly))
            return false;
        NSError* error = nil;
        NSString* code = [[NSString alloc] initWithData:file.readAll().toNSData() encoding:NSUTF8StringEncoding];
        id<MTLLibrary> library = [device newLibraryWithSource:code options:nil error:&error];
        if (library) {
            estimate = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"estimate"]
                                                             error:&error];
            refine = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"refine"]
                                                           error:&error];
            propagate = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"propagate"]
                                                              error:&error];
            assess = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"assessMotion"] error:&error];
            synthesize = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"synthesize"]
                                                               error:&error];
            camera = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"cameraMotion"] error:&error];
            wholeFrame = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"synthesizeWholeFrame"] error:&error];
            flowSynthesize = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"synthesizeFlow"] error:&error];
            assessFlow = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"assessFlow"] error:&error];
            followFlow = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"followFlow"] error:&error];
            extrapolate = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"extrapolate"] error:&error];
            queue = [device newCommandQueue];
        }
        if (error)
            qWarning() << "Frame interpolation:" << QString::fromNSString(error.localizedDescription);
        return estimate && propagate && assess && refine && synthesize && queue;
    }
    bool upload(const AVFrame* f, const Layout& layout, int which, id<MTLCommandBuffer> cmd)
    {
        Textures& out = inputs[which];
        for (int i = 0; i < layout.count; ++i) {
            const auto& p = layout.planes[i];
            if (!f->data[i] || f->linesize[i] < p.stride)
                return false;
            auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:p.format
                                                                           width:p.width
                                                                          height:p.height
                                                                       mipmapped:i == 0];
            desc.storageMode = MTLStorageModeShared;
            desc.usage = MTLTextureUsageShaderRead;
            if (!reuse(out[i], desc))
                return false;
            [out[i] replaceRegion:MTLRegionMake2D(0, 0, p.width, p.height)
                      mipmapLevel:0
                        withBytes:f->data[i]
                      bytesPerRow:f->linesize[i]];
        }
        auto blit = [cmd blitCommandEncoder];
        [blit generateMipmapsForTexture:out[0]];
        [blit endEncoding];
        return true;
    }
    bool motionFields(id<MTLCommandBuffer> cmd, const Layout &layout, int width, int height,
                      const Textures &a, const Textures &b, id<MTLTexture> lastFlow,
                      std::array<id<MTLTexture>, 2> &motion)
    {
        int cols = (width + 15) / 16, rows = (height + 15) / 16;
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                       width:cols
                                                                      height:rows
                                                                   mipmapped:NO];
        desc.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModePrivate;
        for (int n = 0; n < 2; n++) {
            motion[n] = reuse(fields[n], desc);
            if (!motion[n])
                return false;
            auto enc = [cmd computeCommandEncoder];
            [enc setTexture:n ? b[0] : a[0] atIndex:0];
            [enc setTexture:n ? a[0] : b[0] atIndex:1];
            [enc setTexture:motion[n] atIndex:2];
            [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:0];
            run(enc, estimate, cols, rows);
            if (lastFlow && followFlow) {
                auto followed = reuse(fields[6 + n], desc);
                if (!followed) return false;
                const float direction = n ? -1 : 1;
                enc = [cmd computeCommandEncoder];
                [enc setTexture:n ? b[0] : a[0] atIndex:0];
                [enc setTexture:n ? a[0] : b[0] atIndex:1];
                [enc setTexture:motion[n] atIndex:2];
                [enc setTexture:followed atIndex:3];
                [enc setTexture:lastFlow atIndex:4];
                [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:0];
                [enc setBytes:&direction length:sizeof(float) atIndex:1];
                run(enc, followFlow, cols, rows);
                motion[n] = followed;
            }
            auto coherent = reuse(fields[2 + n], desc);
            if (!coherent) return false;
            enc = [cmd computeCommandEncoder];
            [enc setTexture:n ? b[0] : a[0] atIndex:0];
            [enc setTexture:n ? a[0] : b[0] atIndex:1];
            [enc setTexture:motion[n] atIndex:2];
            [enc setTexture:coherent atIndex:3];
            [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:0];
            run(enc, propagate, cols, rows);
            motion[n] = coherent;
        }
        const int fineCols = (width + 3) / 4, fineRows = (height + 3) / 4;
        desc.width = fineCols;
        desc.height = fineRows;
        for (int n = 0; n < 2; ++n) {
            auto refined = reuse(fields[4 + n], desc);
            if (!refined)
                return false;
            auto enc = [cmd computeCommandEncoder];
            [enc setTexture:n ? b[0] : a[0] atIndex:0];
            [enc setTexture:n ? a[0] : b[0] atIndex:1];
            [enc setTexture:motion[n] atIndex:2];
            [enc setTexture:refined atIndex:3];
            [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:0];
            run(enc, refine, fineCols, fineRows);
            motion[n] = refined;
        }
        return true;
    }

    // Returns Vision's flow from previous to current, retained, or null.
    CVPixelBufferRef computeFlow(const VideoFrameRef& previous, const VideoFrameRef& current)
    {
        CVPixelBufferRef from = shrunkFrame.lock() == previous ? shrunk : shrinkLuma(previous.get());
        if (from != shrunk && shrunk)
            CVPixelBufferRelease(shrunk);
        shrunk = nullptr;
        shrunkFrame.reset();
        CVPixelBufferRef to = shrinkLuma(current.get());
        if (!from || !to) {
            if (from) CVPixelBufferRelease(from);
            if (to) CVPixelBufferRelease(to);
            return nullptr;
        }
        if (!flowHandler)
            flowHandler = [VNSequenceRequestHandler new];
        auto* request = [[VNGenerateOpticalFlowRequest alloc] initWithTargetedCVPixelBuffer:to options:@{}];
        request.computationAccuracy = VNGenerateOpticalFlowRequestComputationAccuracyLow;
        request.outputPixelFormat = kCVPixelFormatType_TwoComponent16Half;
        // Revision 2 measured 31-48 ms a frame on an M1 Pro even at 480x270.
        request.revision = VNGenerateOpticalFlowRequestRevision1;
        NSError* error = nil;
        const bool ok = [flowHandler performRequests:@[ request ] onCVPixelBuffer:from error:&error];
        CVPixelBufferRelease(from);
        shrunk = to;
        shrunkFrame = current;
        auto* result = static_cast<VNPixelBufferObservation*>(request.results.firstObject);
        if (!ok || !result) {
            static bool reported = false;
            if (!reported)
                qWarning() << "Vision optical flow failed, using block matching:" << QString::fromNSString(error.localizedDescription);
            reported = true;
            return nullptr;
        }
        return CVPixelBufferRetain(result.pixelBuffer);
    }

    // Starts Vision on this pair unless the last pair's run is still going.
    void startFlow(VideoFrameRef previous, VideoFrameRef current)
    {
        {
            std::lock_guard lock(visionLock);
            if (visionBusy) {
                visionLag = 8;
                return;
            }
            visionBusy = true;
            if (visionLag)
                --visionLag;
        }
        dispatch_async(visionQueue, ^{
            @autoreleasepool {
                CVPixelBufferRef field = computeFlow(previous, current);
                std::lock_guard lock(visionLock);
                if (field) {
                    if (finishedFlow)
                        CVPixelBufferRelease(finishedFlow);
                    finishedFlow = field;
                    finishedTo = current;
                }
                visionBusy = false;
            }
        });
    }

    // Uploads the last finished flow into `flow` when it ends on `previous`.
    bool takeFlow(const VideoFrameRef& previous)
    {
        if (!flowSynthesize || !assessFlow)
            return false;
        CVPixelBufferRef field = nullptr;
        {
            std::lock_guard lock(visionLock);
            if (finishedFlow && !visionLag && finishedTo.lock() == previous)
                field = CVPixelBufferRetain(finishedFlow);
        }
        if (!field)
            return false;
        CVPixelBufferLockBaseAddress(field, kCVPixelBufferLock_ReadOnly);
        auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG16Float
                                                                        width:CVPixelBufferGetWidth(field)
                                                                       height:CVPixelBufferGetHeight(field)
                                                                    mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.usage = MTLTextureUsageShaderRead;
        if (reuse(flow, desc))
            [flow replaceRegion:MTLRegionMake2D(0, 0, desc.width, desc.height)
                    mipmapLevel:0
                      withBytes:CVPixelBufferGetBaseAddress(field)
                    bytesPerRow:CVPixelBufferGetBytesPerRow(field)];
        CVPixelBufferUnlockBaseAddress(field, kCVPixelBufferLock_ReadOnly);
        CVPixelBufferRelease(field);
        return flow != nil;
    }

    VideoFrameRef output(const AVFrame* source, const Layout& layout, Textures& textures)
    {
        auto frame = ownVideoFrame(av_frame_alloc());
        if (!frame || av_frame_copy_props(frame.get(), source) < 0)
            return {};
        frame->format = source->format;
        frame->width = source->width;
        frame->height = source->height;
        for (int i = 0; i < layout.count; ++i) {
            auto& p = layout.planes[i];
            size_t align = [device minimumLinearTextureAlignmentForPixelFormat:p.format];
            if (!align)
                return {};
            size_t stride = (p.stride + align - 1) / align * align, length = stride * p.height;
            frame->buf[i] = outputPools[i].get(length, (__bridge void*)device, allocateMetalBuffer);
            if (!frame->buf[i])
                return {};
            auto buf = (__bridge id<MTLBuffer>)av_buffer_pool_buffer_get_opaque(frame->buf[i]);
            auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:p.format
                                                                           width:p.width
                                                                          height:p.height
                                                                       mipmapped:NO];
            desc.storageMode = MTLStorageModeShared;
            desc.usage = MTLTextureUsageShaderWrite;
            textures[i] = [buf newTextureWithDescriptor:desc offset:0 bytesPerRow:stride];
            if (!textures[i])
                return {};
            frame->linesize[i] = static_cast<int>(stride);
            frame->data[i] = frame->buf[i]->data;
        }
        return frame;
    }
};

MetalFrames::MetalFrames()
    : d(std::make_unique<Impl>())
{
}
MetalFrames::~MetalFrames() = default;
bool MetalFrames::supported()
{
    static const bool ok = [MTLCreateSystemDefaultDevice() supportsFamily:MTLGPUFamilyApple1];
    return ok;
}
bool MetalFrames::accepts(const AVFrame* f)
{
    return f && f->width > 0 && f->width <= 1920 && f->height > 0 && f->height <= 1080
        && (f->format == AV_PIX_FMT_NV12 || f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P
            || f->format == AV_PIX_FMT_P010LE || f->format == AV_PIX_FMT_YUV420P10LE);
}
int MetalFrames::displayHz(QScreen* qtScreen, void* windowView)
{
    NSView* view = (__bridge NSView*)windowView;
    NSScreen* screen = view.window.screen ?: NSScreen.mainScreen;
#if QT_VERSION >= QT_VERSION_CHECK(6, 11, 0)
    if (qtScreen) {
        auto* native = qtScreen->nativeInterface<QNativeInterface::QCocoaScreen>();
        if (native && native->nativeScreen())
            screen = native->nativeScreen();
    }
#else
    Q_UNUSED(qtScreen);
#endif
    auto screenId = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(screenId);
    double fixedHz = mode ? CGDisplayModeGetRefreshRate(mode) : 0;
    if (mode)
        CGDisplayModeRelease(mode);
    if (fixedHz > 1)
        return int(std::lround(fixedHz));
    if (@available(macOS 12.0, *))
        return int(screen.maximumFramesPerSecond);
    return 60;
}
std::vector<VideoFrameRef> MetalFrames::interpolate(
    const VideoFrameRef& previous, const VideoFrameRef& current, int multiplier, FrameGenerationMethod method, double,
    const GeneratedFrameReady&)
{
    @autoreleasepool {
        std::vector<VideoFrameRef> result;
        if (!accepts(previous.get()) || !accepts(current.get()) || previous->width != current->width
            || previous->height != current->height || previous->format != current->format || multiplier < 2
            || multiplier > 8 || !validFrameGenerationMethod(int(method)) || !d->prepare())
            return {};
        Layout layout(current.get());
        auto cmd = [d->queue commandBuffer];
        if (!cmd)
            return {};
        // Only a completed pair has valid mipmaps. Invalidate before changing either slot.
        const bool consecutive = d->lastCurrent.lock() == previous;
        d->lastCurrent.reset();
        if (consecutive)
            std::swap(d->inputs[0], d->inputs[1]);
        else if (!d->upload(previous.get(), layout, 0, cmd))
            return {};
        if (!d->upload(current.get(), layout, 1, cmd))
            return {};
        const Textures& a = d->inputs[0];
        const Textures& b = d->inputs[1];
        std::array<id<MTLTexture>, 2> motion {};
        id<MTLBuffer> cameraMotion = nil;
        id<MTLBuffer> holdLocal = nil;
        const bool predict = method == FrameGenerationMethod::Predict;
        const bool local = method == FrameGenerationMethod::Motion || predict;
        if (predict && !d->extrapolate)
            return {};
        const bool vision = method == FrameGenerationMethod::Motion && d->takeFlow(previous);
        interpolatorName = vision ? "Vision flow" : method == FrameGenerationMethod::Motion ? "block matching" : nullptr;
        if (local) {
            if (!d->motionFields(cmd, layout, current->width, current->height, a, b, vision ? d->flow : nil, motion))
                return {};
            holdLocal = [d->device newBufferWithLength:sizeof(uint32_t) options:MTLResourceStorageModeShared];
            if (!holdLocal) return {};
            auto enc = [cmd computeCommandEncoder];
            [enc setTexture:a[0] atIndex:0];
            [enc setTexture:b[0] atIndex:1];
            [enc setTexture:motion[0] atIndex:2];
            [enc setTexture:motion[1] atIndex:3];
            [enc setBuffer:holdLocal offset:0 atIndex:0];
            [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:1];
            run(enc, d->assess, 8, 8);
        } else {
            if (!d->camera || !d->wholeFrame) return {};
            cameraMotion = [d->device newBufferWithLength:4 * sizeof(float) options:MTLResourceStorageModeShared];
            if (!cameraMotion) return {};
            uint32_t blend = method == FrameGenerationMethod::Blend;
            auto enc = [cmd computeCommandEncoder];
            [enc setTexture:a[0] atIndex:0];
            [enc setTexture:b[0] atIndex:1];
            [enc setBuffer:cameraMotion offset:0 atIndex:0];
            [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:1];
            [enc setBytes:&blend length:sizeof(blend) atIndex:2];
            run(enc, d->camera, 8, 8);
        }
        if (vision) {
            auto enc = [cmd computeCommandEncoder];
            [enc setTexture:a[0] atIndex:0];
            [enc setTexture:b[0] atIndex:1];
            [enc setTexture:d->flow atIndex:2];
            [enc setBuffer:holdLocal offset:0 atIndex:0];
            [enc setBytes:&layout.lumaScale length:sizeof(float) atIndex:1];
            run(enc, d->assessFlow, 8, 8);
        }
        float size[] = { float(current->width), float(current->height) };
        for (int k = 1; k < multiplier; ++k) {
            Textures out {};
            auto frame = d->output(current.get(), layout, out);
            if (!frame)
                return {};
            float phase[] = { float(k) / multiplier, layout.quantum, layout.lumaScale };
            for (int i = 0; i < layout.count; ++i) {
                auto enc = [cmd computeCommandEncoder];
                [enc setTexture:a[i] atIndex:0];
                [enc setTexture:b[i] atIndex:1];
                if (local) {
                    [enc setTexture:motion[0] atIndex:2];
                    [enc setTexture:motion[1] atIndex:3];
                    [enc setTexture:a[0] atIndex:5];
                    [enc setTexture:b[0] atIndex:6];
                    [enc setTexture:d->flow atIndex:7];
                    [enc setBuffer:holdLocal offset:0 atIndex:2];
                } else {
                    [enc setBuffer:cameraMotion offset:0 atIndex:2];
                }
                [enc setTexture:out[i] atIndex:4];
                [enc setBytes:phase length:sizeof(phase) atIndex:0];
                [enc setBytes:size length:sizeof(size) atIndex:1];
                run(enc, predict ? d->extrapolate : vision ? d->flowSynthesize : local ? d->synthesize : d->wholeFrame,
                    layout.planes[i].width, layout.planes[i].height);
            }
            result.push_back(std::move(frame));
        }
        [cmd commit];
        // Vision starts behind this pair's GPU work and has until the next pair arrives.
        if (method == FrameGenerationMethod::Motion)
            d->startFlow(previous, current);
        [cmd waitUntilCompleted];
        if (cmd.status != MTLCommandBufferStatusCompleted) {
            qWarning() << "Metal interpolation failed:" << QString::fromNSString(cmd.error.localizedDescription);
            return {};
        }
        d->lastCurrent = current;
        bool hold = holdLocal && *static_cast<const uint32_t *>(holdLocal.contents);
        if (cameraMotion) {
            const auto *decision = static_cast<const float *>(cameraMotion.contents);
            hold = decision[0] == 0 && decision[1] == 0 && decision[2] == 0;
        }
        // Returning the original references lets the scheduler keep native cadence on a hold.
        if (hold) {
            for (int k = 1; k < multiplier; ++k)
                result[k - 1] = 2 * k < multiplier && !predict ? previous : current;
        }
        return result;
    }
}
