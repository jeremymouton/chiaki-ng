#pragma once
extern "C" {
#include <libavutil/frame.h>
}
#include <memory>

using VideoFrameRef = std::shared_ptr<AVFrame>;
inline VideoFrameRef ownVideoFrame(AVFrame* frame)
{
    return VideoFrameRef(frame, [](AVFrame* f) { av_frame_free(&f); });
}
