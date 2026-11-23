#pragma once
#include "framegenerationmethod.h"
#include "videoframe.h"
#include <vector>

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
        FrameGenerationMethod method = FrameGenerationMethod::Motion, double budgetSeconds = 0,
        const GeneratedFrameReady& ready = {});
    const char* interpolator() const { return nullptr; }

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
