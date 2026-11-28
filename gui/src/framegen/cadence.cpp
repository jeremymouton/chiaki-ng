#include "cadence.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace {
constexpr int columns = 96, rows = 54;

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

bool repeatsFrame(const AVFrame* previous, const AVFrame* current)
{
    if (!previous || !current || previous->hw_frames_ctx || previous->format != current->format
        || previous->width != current->width || previous->height != current->height || previous->width < columns
        || previous->height < rows)
        return false;
    int changed = 0;
    for (int j = 0; j < rows; ++j) {
        const int y = (2 * j + 1) * current->height / (2 * rows);
        for (int i = 0; i < columns; ++i) {
            const int x = (2 * i + 1) * current->width / (2 * columns);
            changed += std::abs(luma(previous, x, y) - luma(current, x, y)) > 6;
        }
    }
    return changed <= columns * rows / 500;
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
