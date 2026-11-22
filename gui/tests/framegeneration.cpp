#include "metalframes.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
constexpr int width = 319, height = 179;
VideoFrameRef picture(int pan, int flatLuma = -1)
{
    auto image = ownVideoFrame(av_frame_alloc());
    if (!image)
        return {};
    image->format = AV_PIX_FMT_P010LE;
    image->width = width;
    image->height = height;
    image->color_trc = AVCOL_TRC_SMPTE2084;
    if (av_frame_get_buffer(image.get(), 64) < 0)
        return {};
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<uint16_t*>(image->data[0] + y * image->linesize[0]);
        for (int x = 0; x < width; ++x) {
            const double u = x - pan;
            const int luma = flatLuma >= 0
                ? flatLuma
                : int(450 + 160 * std::sin(.057 * u + .021 * y) + 140 * std::cos(.028 * u - .069 * y)
                      + 100 * std::sin(.11 * u + .034 * y));
            row[x] = uint16_t(luma << 6);
        }
    }
    for (int y = 0; y < (height + 1) / 2; ++y) {
        auto* row = reinterpret_cast<uint16_t*>(image->data[1] + y * image->linesize[1]);
        std::fill_n(row, ((width + 1) / 2) * 2, uint16_t(507 << 6));
    }
    return image;
}

double lumaError(const VideoFrameRef& image, const VideoFrameRef& reference)
{
    double error = 0;
    for (int y = 16; y < height - 16; ++y) {
        const auto* a = reinterpret_cast<const uint16_t*>(image->data[0] + y * image->linesize[0]);
        const auto* b = reinterpret_cast<const uint16_t*>(reference->data[0] + y * reference->linesize[0]);
        for (int x = 16; x < width - 16; ++x)
            error += std::abs(int(a[x]) - b[x]);
    }
    return error;
}
}

int main()
{
    if (!MetalFrames::supported())
        return 77;
    MetalFrames engine;
    auto left = picture(0), right = picture(12);
    const int rates[] = { 2, 3, 4 };
    for (int multiplier : rates) {
        auto phases = engine.interpolate(left, right, multiplier);
        if (int(phases.size()) != multiplier - 1)
            return 1;
        for (int i = 1; i < multiplier; ++i) {
            auto& image = phases[i - 1];
            auto actual = picture(12 * i / multiplier);
            if (!actual || image->color_trc != AVCOL_TRC_SMPTE2084
                || lumaError(image, actual) >= std::min(lumaError(left, actual), lumaError(right, actual))) {
                std::fprintf(stderr, "Incorrect motion at phase %d/%d\n", i, multiplier);
                return 1;
            }
            if (*reinterpret_cast<uint16_t*>(image->data[1]) != (507 << 6))
                return 1;
            const auto* row = reinterpret_cast<const uint16_t*>(image->data[0] + 75 * image->linesize[0]);
            for (int x = 0; x < width; ++x)
                if (row[x] & 63)
                    return 1;
        }
    }
    left = picture(0, 90);
    right = picture(0, 900);
    auto cut = engine.interpolate(left, right, 4);
    return cut.size() == 3 && lumaError(cut[0], left) == 0 && lumaError(cut[1], right) == 0
            && lumaError(cut[2], right) == 0
        ? 0
        : 1;
}
