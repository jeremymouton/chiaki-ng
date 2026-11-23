#pragma once
extern "C" {
#include <libavutil/frame.h>
}
#include <functional>
#include <memory>

using VideoFrameRef = std::shared_ptr<AVFrame>;
using GeneratedFrameReady = std::function<void(int phase, const VideoFrameRef&)>;
inline VideoFrameRef ownVideoFrame(AVFrame* frame)
{
    return VideoFrameRef(frame, [](AVFrame* f) { av_frame_free(&f); });
}
