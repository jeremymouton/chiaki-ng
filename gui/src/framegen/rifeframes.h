#pragma once
#include "videoframe.h"
#include <memory>
#include <vector>

// RIFE neural interpolation through ncnn's own Vulkan device. Takes 8-bit NV12 frames.
class RifeFrames {
public:
    // Null when there is no usable Vulkan GPU or the model is missing.
    static std::shared_ptr<RifeFrames> shared();
    ~RifeFrames();
    static bool accepts(const AVFrame* frame);
    // Fills multiplier - 1 frames at even phases between a and b. False on any failure.
    bool interpolate(const VideoFrameRef& a, const VideoFrameRef& b, int multiplier, std::vector<VideoFrameRef>& out,
                     const GeneratedFrameReady& ready);

private:
    RifeFrames();
    struct Impl;
    std::unique_ptr<Impl> d;
};
