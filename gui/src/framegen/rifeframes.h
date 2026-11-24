#pragma once
#include "videoframe.h"
#include <memory>
#include <string>
#include <vector>

// RIFE neural interpolation through ncnn's own Vulkan device. Takes 8-bit NV12 and 10-bit P010 frames.
class RifeFrames {
public:
    // One instance per bundled model directory, such as "rife-v4.15". Null when there is no
    // usable Vulkan GPU or the model is missing.
    static std::shared_ptr<RifeFrames> shared(const std::string& model);
    ~RifeFrames();
    static bool accepts(const AVFrame* frame);
    // Fills multiplier - 1 frames at even phases between a and b. False on any failure.
    bool interpolate(const VideoFrameRef& a, const VideoFrameRef& b, int multiplier, std::vector<VideoFrameRef>& out,
                     const GeneratedFrameReady& ready);

    // Milliseconds summed over interpolated pairs. Profiling waits for the GPU after each stage,
    // so it is for measurement only.
    struct Timing {
        double upload = 0, inference = 0, readback = 0;
        int pairs = 0;
    };
    void setProfiling(bool enabled);
    Timing timing() const;

private:
    RifeFrames();
    struct Impl;
    std::unique_ptr<Impl> d;
};
