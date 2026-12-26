#pragma once
#include "framegenerationmethod.h"
#include "videoframe.h"
#include <vector>

class QScreen;
typedef const struct pl_vulkan_t* pl_vulkan;

// The Metal interpolation ported to Vulkan compute through libplacebo, for platforms without Metal.
class VulkanFrames {
public:
    explicit VulkanFrames(bool allowNeural = true);
    ~VulkanFrames();
    static bool supported();
    static bool accepts(const AVFrame* frame);
    static int displayHz(QScreen* screen, void* windowView);
    // Work on this device instead of one of the engine's own, so that Vulkan-decoded frames come in and
    // generated frames go out without leaving the GPU. The device must outlive the engine.
    void useDevice(pl_vulkan vk);
    // Run on a dedicated instance on the decoder delivery thread, before
    // passing the frame to the scheduler. False requests the software path.
    bool sampleCadence(AVFrame* frame);
    bool keepsFramesOnGpu(FrameGenerationMethod method) const;
    std::vector<VideoFrameRef> interpolate(
        const VideoFrameRef& previous, const VideoFrameRef& current, int multiplier,
        FrameGenerationMethod method = FrameGenerationMethod::Motion, double frameBudget = 0,
        const GeneratedFrameReady& ready = {});
    // Which technique produced the last Local motion frames; null for the other methods.
    const char* interpolator() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
