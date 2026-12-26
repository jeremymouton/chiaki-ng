#ifdef FRAME_ENGINE_VULKAN
#include "vulkanframes.h"
using Engine = VulkanFrames;
bool checkVulkanCadence();
#else
#include "metalframes.h"
using Engine = MetalFrames;
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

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
double silhouetteDistance(double x, double y, double phase)
{
    return std::hypot((x - 150 - 16 * phase) / 32, (y - 95) / 56) - 1;
}

double foregroundCoverage(double x, double y, double phase)
{
    return std::clamp(0.5 - 32 * silhouetteDistance(x, y, phase), 0., 1.);
}

VideoFrameRef texturedScene(double phase)
{
    auto image = ownVideoFrame(av_frame_alloc());
    if (!image)
        return {};
    image->format = AV_PIX_FMT_NV12;
    image->width = width;
    image->height = height;
    if (av_frame_get_buffer(image.get(), 64) < 0)
        return {};

    for (int y = 0; y < height; ++y) {
        auto *row = image->data[0] + y * image->linesize[0];
        for (int x = 0; x < width; ++x) {
            double u = x + 5 * phase, v = x - 16 * phase;
            double ground = 87 + 24 * std::sin(.115 * u + .034 * y) + 13 * std::sin(1.08 * u + .45 * y)
                + 11 * std::cos(1.52 * u - .77 * y) + 7 * std::sin(2.01 * u + .41 * y);
            double subject = 175 + 17 * std::sin(.24 * v - .21 * y) + 9 * std::cos(.61 * v + .27 * y);
            row[x] = std::lround(ground + foregroundCoverage(x, y, phase) * (subject - ground));
            if (x >= 32 && x < 80 && y >= 16 && y < 40)
                row[x] = 150 + (x % 5) * 10;
        }
    }
    for (int y = 0; y < (height + 1) / 2; ++y) {
        auto *row = image->data[1] + y * image->linesize[1];
        for (int x = 0; x < (width + 1) / 2; ++x) {
            auto delta = std::lround(70 * foregroundCoverage(2 * x + .5, 2 * y + .5, phase));
            row[2 * x] = 95 + delta;
            row[2 * x + 1] = 160 - delta;
        }
    }
    return image;
}

// A fixed HUD over dense scenery moving beyond the block search range during a turn.
VideoFrameRef turningScene(double turn)
{
    auto frame = picture(0);
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<uint16_t *>(frame->data[0] + y * frame->linesize[0]);
        for (int x = 0; x < width; ++x) {
            double offset = x - width / 2.;
            double angle = std::atan(offset / width) + turn;
            unsigned u = unsigned(1000 + width * std::tan(angle));
            unsigned v = unsigned(1000 + (y - height / 2.) * std::cos(std::atan(offset / width)) / std::cos(angle));
            uint32_t hash = (u / 3 * 73856093u) ^ (v / 3 * 19349663u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            int luma = 100 + ((hash >> 20) % 800);
            if (y < 20 && x > width - 60)
                luma = x % 8 < 2 ? 980 : 60;
            row[x] = uint16_t(luma << 6);
        }
    }
    return frame;
}

VideoFrameRef layeredPan(double phase)
{
    auto frame = picture(0);
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<uint16_t *>(frame->data[0] + y * frame->linesize[0]);
        for (int x = 0; x < width; ++x) {
            double speed = 32. + 12. * y / height;
            double u = x - phase * speed;
            double value = 460 + 120 * std::sin(u * .055 + y * .042) + 70 * std::cos(u * .128 - y * .06)
                + 170 * std::sin(u * .018 + y * .003 + .4 * std::cos(u * .08 + y * .052));
            row[x] = uint16_t(std::lround(value) << 6);
        }
    }
    return frame;
}

bool checkWholeFrameMethods(Engine &engine)
{
    const auto a = picture(0), b = picture(12), middle = picture(6);
    const auto pan = engine.interpolate(a, b, 2, FrameGenerationMethod::CameraPan);
    if (pan.size() != 1 || lumaError(pan.front(), middle) >= .2 * lumaError(a, middle))
        return false;

    // Depth-dependent pan speeds spread good local votes across multiple displacements.
    // Demand a genuine, useful intermediate on each pair of the continuous turn.
    for (int i = 0; i < 6; ++i) {
        const auto first = layeredPan(i), last = layeredPan(i + 1), truth = layeredPan(i + .5);
        const auto frames = engine.interpolate(first, last, 2, FrameGenerationMethod::CameraPan);
        if (frames.size() != 1 || frames.front() == first || frames.front() == last
            || lumaError(frames.front(), truth) > .6 * lumaError(first, truth)) {
            std::fprintf(stderr, "Camera pan missed the moving background on pair %d\n", i);
            return false;
        }
    }

    // A small moving sign on a static, detailed background. Its thin upright
    // strokes and the adjacent sloping edge must stay attached to the sign.
    auto sign = [](int dx) {
        auto frame = picture(0);
        for (int y = 62; y < 104; ++y) {
            auto *row = reinterpret_cast<uint16_t *>(frame->data[0] + y * frame->linesize[0]);
            int x0 = 100 + dx + (y - 62) / 4;
            for (int x = x0; x < x0 + 66; ++x) {
                int u = x - x0;
                bool letter = u > 8 && u < 58 && y > 73 && y < 91 &&
                    (u % 10 < 2 || y == 74 || (y == 83 && u % 10 < 6));
                row[x] = (letter ? 900 : 85) << 6;
            }
        }
        return frame;
    };
    const auto first = sign(0), last = sign(19);
    const auto protectedSign = engine.interpolate(first, last, 4, FrameGenerationMethod::CameraPan);
    if (protectedSign.size() != 3) return false;
    for (int k = 0; k < 3; ++k) {
        if (protectedSign[k] != (k == 0 ? first : last))
            return false;
    }

    // A step under 9 of 255 levels is a fade, not a new shot.
    const auto dark = picture(0, 400), light = picture(0, 432), cut = picture(0, 900);
    const auto blend = engine.interpolate(dark, light, 4, FrameGenerationMethod::Blend);
    if (blend.size() != 3) return false;
    for (int k = 1; k <= 3; ++k) {
        const auto *pixel = reinterpret_cast<const uint16_t *>(blend[k-1]->data[0]);
        if (std::abs(int(pixel[0]) - ((400 + 8*k) << 6)) > 64 || (pixel[0] & 63))
            return false;
    }
    // A textured shot cutting to a plain one of the same average brightness is a cut too.
    const auto textured = picture(0), plain = picture(0, 450);
    for (auto method : {FrameGenerationMethod::CameraPan, FrameGenerationMethod::Blend}) {
        for (const auto& [before, after] : {std::pair { dark, cut }, std::pair { textured, plain }}) {
            const auto frames = engine.interpolate(before, after, 4, method);
            if (frames.size() != 3 || lumaError(frames[0], before) != 0 || lumaError(frames[1], after) != 0
                || lumaError(frames[2], after) != 0)
                return false;
        }
    }
    return true;
}

// Low lag carries the newer frame on along its motion: a steady pan continues past it, and a cut
// or an unreliable turn shows the newer frame unchanged.
bool checkPrediction(Engine &engine)
{
    const auto a = picture(0), b = picture(12);
    for (int multiplier : { 2, 3, 4 }) {
        const auto frames = engine.interpolate(a, b, multiplier, FrameGenerationMethod::Predict);
        if (int(frames.size()) != multiplier - 1)
            return false;
        for (int k = 1; k < multiplier; ++k) {
            const auto ahead = picture(12 + 12 * k / multiplier);
            if (frames[k - 1] == b || lumaError(frames[k - 1], ahead) >= .3 * lumaError(b, ahead)) {
                std::fprintf(stderr, "Low lag did not continue the pan at phase %d/%d\n", k, multiplier);
                return false;
            }
        }
    }
    for (const auto& [before, after] : { std::pair { picture(0, 90), picture(0, 900) },
                                          std::pair { turningScene(0), turningScene(.39) } }) {
        for (const auto& frame : engine.interpolate(before, after, 3, FrameGenerationMethod::Predict))
            if (frame != after) {
                std::fprintf(stderr, "Low lag moved a frame across a cut or an unreliable turn\n");
                return false;
            }
    }
    return true;
}

bool checkReuse()
{
    Engine engine;
    const auto blend = FrameGenerationMethod::Blend;
    auto a = picture(0), b = picture(6), c = picture(12);
    auto first = engine.interpolate(a, b, 2, blend);
    if (first.size() != 1 || first[0] == a || first[0] == b)
        return false;
    auto held = ownVideoFrame(av_frame_clone(first[0].get()));
    first.clear();
    auto next = engine.interpolate(b, c, 2, blend);
    if (!held || next.size() != 1 || next[0]->data[0] == held->data[0])
        return false;
    // A nonconsecutive pair must replace the cached input and reuse only the released output.
    auto* released = next[0]->data[0];
    next.clear();
    auto again = engine.interpolate(a, b, 2, blend);
    if (again.size() != 1 || again[0]->data[0] != released)
        return false;
    for (int plane = 0; plane < 2; ++plane) {
        for (int y = 0; y < (plane ? (height + 1) / 2 : height); ++y)
            if (std::memcmp(held->data[plane] + y * held->linesize[plane],
                    again[0]->data[plane] + y * again[0]->linesize[plane], plane ? 4 * ((width + 1) / 2) : 2 * width))
                return false;
    }
    // The old pool may be retired while a renderer still owns a 10-bit image.
    auto resized = engine.interpolate(texturedScene(0), texturedScene(0.1), 2, blend);
    return resized.size() == 1 && resized[0]->format == AV_PIX_FMT_NV12
        && held->color_trc == AVCOL_TRC_SMPTE2084 && lumaError(held, again[0]) == 0;
}

bool checkMovingDetail(Engine &engine)
{
    auto first = texturedScene(0), last = texturedScene(1);
    auto frames = engine.interpolate(first, last, 4);
    if (frames.size() != 3)
        return false;
    for (int k = 1; k < 4; ++k) {
        double phase = k / 4.;
        auto truth = texturedScene(phase);
        if (!truth)
            return false;
        const auto &frame = frames[k - 1];
        double edgeError = 0, heldEdgeError = 0, chromaError = 0, contrast = 0, referenceContrast = 0;
        const auto &nearest = phase < 0.5 ? first : last;
        int edgePixels = 0, chromaSamples = 0;
        for (int y = 8; y < height - 8; ++y) {
            const auto *row = frame->data[0] + y * frame->linesize[0];
            const auto *ref = truth->data[0] + y * truth->linesize[0];
            for (int x = 16; x < width - 16; ++x) {
                if (std::abs(silhouetteDistance(x, y, phase)) < .12) {
                    edgeError += std::abs(row[x] - ref[x]);
                    heldEdgeError += std::abs(nearest->data[0][y * nearest->linesize[0] + x] - ref[x]);
                    ++edgePixels;
                    if (x % 2 == 0 && y % 2 == 0) {
                        const auto *uv = frame->data[1] + (y / 2) * frame->linesize[1] + x;
                        const auto *uvRef = truth->data[1] + (y / 2) * truth->linesize[1] + x;
                        chromaError += std::abs(uv[0] - uvRef[0]) + std::abs(uv[1] - uvRef[1]);
                        chromaSamples += 2;
                    }
                }
                if (x > 210) {
                    contrast += std::abs(row[x] - row[x - 1]);
                    referenceContrast += std::abs(ref[x] - ref[x - 1]);
                }
                if (x >= 48 && x < 64 && y >= 24 && y < 32 && row[x] != ref[x])
                    return false;
            }
        }
        double retention = contrast / referenceContrast;
        if (edgeError > .7 * heldEdgeError || chromaError / chromaSamples > 18 || retention < .83
            || retention > 1.05) {
            std::fprintf(stderr, "Phase %.2f, outline error %.2f, chroma error %.2f, texture contrast %.3f\n",
                phase, edgeError / edgePixels, chromaError / chromaSamples, retention);
            return false;
        }
    }
    return true;
}

}

int main()
{
    if (!Engine::supported())
        return 77;
#ifdef FRAME_ENGINE_VULKAN
    if (!checkVulkanCadence()) {
        std::fprintf(stderr, "Vulkan repeat sampling failed\n");
        return 1;
    }
#endif
    if (!checkReuse()) {
        std::fprintf(stderr, "Generated frame reuse or lifetime failure\n");
        return 1;
    }
    Engine engine;
    auto left = picture(0), right = picture(12);
    const int rates[] = { 2, 3, 4 };
    for (int multiplier : rates) {
        auto phases = engine.interpolate(left, right, multiplier);
        if (int(phases.size()) != multiplier - 1)
            return 1;
        for (int i = 1; i < multiplier; ++i) {
            auto &image = phases[i - 1];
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
    if (!checkWholeFrameMethods(engine)) {
        std::fprintf(stderr, "Incorrect camera pan, lettering or blend reconstruction\n");
        return 1;
    }
    if (!checkMovingDetail(engine) || !checkPrediction(engine))
        return 1;
    const auto beforeTurn = turningScene(0), afterTurn = turningScene(.39);
    for (int rate : rates) {
        auto turn = engine.interpolate(beforeTurn, afterTurn, rate);
        if (int(turn.size()) != rate - 1)
            return 1;
        for (int k = 1; k < rate; ++k) {
            if (turn[k - 1] != (2 * k < rate ? beforeTurn : afterTurn)) {
                std::fprintf(stderr, "Unreliable camera turn presented a warped frame\n");
                return 1;
            }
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
