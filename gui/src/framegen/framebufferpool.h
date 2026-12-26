#pragma once
#include "videoframe.h"
extern "C" {
#include <libavutil/imgutils.h>
}

// The interpolation worker borrows storage. FFmpeg returns it only after all
// pending frames, renderer references and comparison snapshots have let go.
class FrameBufferPool {
public:
    FrameBufferPool() = default;
    FrameBufferPool(const FrameBufferPool&) = delete;
    FrameBufferPool& operator=(const FrameBufferPool&) = delete;
    ~FrameBufferPool() { av_buffer_pool_uninit(&pool); }

    AVBufferRef* get(size_t size, void* context = nullptr, AVBufferRef* (*allocate)(void*, size_t) = nullptr)
    {
        if (!pool || size != capacity) {
            av_buffer_pool_uninit(&pool);
            capacity = size;
            pool = allocate ? av_buffer_pool_init2(size, context, allocate, nullptr) : av_buffer_pool_init(size, nullptr);
        }
        return pool ? av_buffer_pool_get(pool) : nullptr;
    }

    VideoFrameRef image(const AVFrame* source)
    {
        constexpr int alignment = 64;
        const auto format = static_cast<AVPixelFormat>(source->format);
        const int bytes = av_image_get_buffer_size(format, source->width, source->height, alignment);
        auto frame = ownVideoFrame(av_frame_alloc());
        if (bytes <= 0 || !frame || av_frame_copy_props(frame.get(), source) < 0)
            return {};
        frame->width = source->width;
        frame->height = source->height;
        frame->format = format;
        frame->buf[0] = get(size_t(bytes) + alignment);
        if (!frame->buf[0] || av_image_fill_arrays(frame->data, frame->linesize, frame->buf[0]->data,
                format, frame->width, frame->height, alignment) < 0)
            return {};
        return frame;
    }

private:
    AVBufferPool* pool = nullptr;
    size_t capacity = 0;
};
