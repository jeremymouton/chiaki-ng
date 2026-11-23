#pragma once
#include "framegenerationmethod.h"
#include "videoframe.h"
#include <vector>

class QScreen;

// The Metal interpolation ported to Vulkan compute through libplacebo, for platforms without Metal.
class VulkanFrames {
public:
    explicit VulkanFrames(bool allowNeural = true);
    ~VulkanFrames();
    static bool supported();
    static bool accepts(const AVFrame* frame);
    static int displayHz(QScreen* screen, void* windowView);
    std::vector<VideoFrameRef> interpolate(
        const VideoFrameRef& previous, const VideoFrameRef& current, int multiplier,
        FrameGenerationMethod method = FrameGenerationMethod::Motion, double budgetSeconds = 0,
        const GeneratedFrameReady& ready = {});
    // Which technique produced the last Local motion frames; null for the other methods.
    const char* interpolator() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
