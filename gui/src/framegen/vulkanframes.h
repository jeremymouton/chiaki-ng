#pragma once
#include "framegenerationmethod.h"
#include "videoframe.h"
#include <vector>

class QScreen;

// The Metal interpolation ported to Vulkan compute through libplacebo, for platforms without Metal.
class VulkanFrames {
public:
    VulkanFrames();
    ~VulkanFrames();
    static bool supported();
    static bool accepts(const AVFrame* frame);
    static int displayHz(QScreen* screen, void* windowView);
    std::vector<VideoFrameRef> interpolate(
        const VideoFrameRef& previous, const VideoFrameRef& current, int multiplier,
        FrameGenerationMethod method = FrameGenerationMethod::Motion);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
