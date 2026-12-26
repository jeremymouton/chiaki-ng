#include "cadence.h"
extern "C" {
#include <libavutil/hwcontext.h>
}
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace {
using namespace cadence;

const uint8_t* samples(const AVFrame* f)
{
    const auto* ref = f->opaque_ref;
    return ref && ref->size == columns * rows && av_buffer_get_opaque(ref) == &samplesTag ? ref->data : nullptr;
}

// Luma as 8-bit levels; P010 keeps its ten bits at the top of each word.
int luma(const AVFrame* f, int x, int y)
{
    const uint8_t* row = f->data[0] + y * f->linesize[0];
    switch (f->format) {
    case AV_PIX_FMT_P010LE:
        return reinterpret_cast<const uint16_t*>(row)[x] >> 8;
    case AV_PIX_FMT_YUV420P10LE:
        return reinterpret_cast<const uint16_t*>(row)[x] >> 2;
    default:
        return row[x];
    }
}
}

bool samePictureLayout(const AVFrame* previous, const AVFrame* current)
{
    if (!previous || !current || previous->format != current->format
        || previous->width != current->width || previous->height != current->height)
        return false;
    if (!previous->hw_frames_ctx || !current->hw_frames_ctx)
        return previous->hw_frames_ctx == current->hw_frames_ctx;
    const auto* a = reinterpret_cast<const AVHWFramesContext*>(previous->hw_frames_ctx->data);
    const auto* b = reinterpret_cast<const AVHWFramesContext*>(current->hw_frames_ctx->data);
    return a->sw_format == b->sw_format && a->device_ctx == b->device_ctx;
}

bool repeatsFrame(const AVFrame* previous, const AVFrame* current)
{
    if (!samePictureLayout(previous, current) || previous->width < columns || previous->height < rows)
        return false;
    constexpr int limit = columns * rows / 500;
    int changed = 0;
    if (previous->hw_frames_ctx || current->hw_frames_ctx) {
        const auto* a = samples(previous);
        const auto* b = samples(current);
        if (!a || !b)
            return false;
        for (int i = 0; i < columns * rows; ++i)
            if (std::abs(a[i] - b[i]) > 6 && ++changed > limit)
                return false;
        return true;
    }
    for (int j = 0; j < rows; ++j) {
        const int y = (2 * j + 1) * current->height / (2 * rows);
        for (int i = 0; i < columns; ++i) {
            const int x = (2 * i + 1) * current->width / (2 * columns);
            if (std::abs(luma(previous, x, y) - luma(current, x, y)) > 6 && ++changed > limit)
                return false;
        }
    }
    return true;
}

int outputSteps(double sourceInterval, int fps)
{
    // A quarter-step allowance absorbs timestamp jitter without exceeding the display rate.
    return std::clamp(int(std::floor(sourceInterval * fps + 0.25)), 1, 8);
}

double frameBudget(double sourceInterval, int steps, double lookahead)
{
    double budget = 0.9 * sourceInterval / (steps - 1);
    for (int k = 1; k < steps; ++k)
        budget = std::min(budget, (lookahead - (1 - double(k) / steps) * sourceInterval) / k);
    return budget;
}
