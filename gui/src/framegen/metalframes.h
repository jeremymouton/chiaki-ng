#pragma once
#include "framegenerationmethod.h"
extern "C" {
#include <libavutil/frame.h>
}
#include <memory>
#include <vector>

using VideoFrameRef = std::shared_ptr<AVFrame>;
inline VideoFrameRef ownVideoFrame(AVFrame* frame)
{
    return VideoFrameRef(frame, [](AVFrame* f) { av_frame_free(&f); });
}

class QScreen;

class MetalFrames {
public:
    MetalFrames();
    ~MetalFrames();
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
