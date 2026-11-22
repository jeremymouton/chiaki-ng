#include "cadence.h"
#include "framescheduler.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <cmath>
#include <cstdio>
#include <functional>

namespace {
constexpr int width = 319, height = 179;

// Textured P010 luma panned horizontally, with optional per-pixel offsets in 10-bit units.
AVFrame* picture(int pan, int noise = 0)
{
    AVFrame* image = av_frame_alloc();
    image->format = AV_PIX_FMT_P010LE;
    image->width = width;
    image->height = height;
    if (av_frame_get_buffer(image, 64) < 0)
        return nullptr;
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<uint16_t*>(image->data[0] + y * image->linesize[0]);
        for (int x = 0; x < width; ++x) {
            const double u = x - pan;
            int luma = int(450 + 160 * std::sin(.057 * u + .021 * y) + 140 * std::cos(.028 * u - .069 * y)
                + 90 * std::sin(.9 * u + .4 * y));
            if (noise)
                luma += ((x * 7 + y * 13) % 3 - 1) * noise;
            row[x] = uint16_t(luma << 6);
        }
    }
    for (int y = 0; y < (height + 1) / 2; ++y) {
        auto* row = reinterpret_cast<uint16_t*>(image->data[1] + y * image->linesize[1]);
        std::fill_n(row, ((width + 1) / 2) * 2, uint16_t(507 << 6));
    }
    return image;
}

bool repeats(AVFrame* a, AVFrame* b)
{
    const bool result = repeatsFrame(a, b);
    av_frame_free(&a);
    av_frame_free(&b);
    return result;
}

struct Counts {
    int originals = 0;
    quint64 generated = 0;
};

// Submits 60 transport frames at their real 60 Hz times, as the decoder would.
Counts play(int fps, const std::function<int(int)>& panAt)
{
    Counts counts;
    FrameScheduler scheduler([&](ChiakiFfmpegFrame frame, int, qint64) { av_frame_free(&frame.frame); ++counts.originals; });
    scheduler.setRate(fps);
    QElapsedTimer clock;
    clock.start();
    for (int i = 0; i < 60; ++i) {
        const double pts = i / 60.0;
        while (clock.nsecsElapsed() < qint64(pts * 1e9))
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        scheduler.submit({ picture(panAt(i)), pts, 1 / 60.0, false }, 0, 0);
    }
    while (clock.nsecsElapsed() < 1300000000LL)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    counts.generated = scheduler.generatedFrames();
    counts.originals -= int(counts.generated);
    return counts;
}

bool expect(const char* name, Counts counts, int minOriginals, int maxOriginals, int minGenerated, int maxGenerated)
{
    std::printf("%s: %d source + %llu generated\n", name, counts.originals, counts.generated);
    return counts.originals >= minOriginals && counts.originals <= maxOriginals && int(counts.generated) >= minGenerated
        && int(counts.generated) <= maxGenerated;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (!repeats(picture(0), picture(0)) || !repeats(picture(0), picture(0, 8)) || repeats(picture(0), picture(1))
        || repeats(picture(0), picture(3))) {
        std::fprintf(stderr, "Repeat detection misclassified a frame\n");
        return 1;
    }
    struct { double interval; int fps, steps; } cases[] = {
        { 1 / 30.0, 60, 2 }, { 1 / 60.0, 60, 1 }, { 1 / 60.0, 120, 2 }, { 1 / 60.0, 90, 1 }, { 1 / 30.0, 90, 3 },
        { 1 / 30.0, 240, 8 }, { .0329, 60, 2 }, { .0225, 120, 2 }, { .1, 240, 8 },
    };
    for (const auto& c : cases) {
        if (outputSteps(c.interval, c.fps) != c.steps) {
            std::fprintf(stderr, "outputSteps(%.4f, %d) = %d, expected %d\n", c.interval, c.fps,
                outputSteps(c.interval, c.fps), c.steps);
            return 1;
        }
    }
    if (!FrameEngine::supported())
        return 77;
    // Compile the GPU kernels once, as the app does before a stream needs them.
    FrameEngine().interpolate(ownVideoFrame(picture(0)), ownVideoFrame(picture(2)), 2);
    const bool ok = expect("60 fps game at 60", play(60, [](int i) { return 2 * i; }), 57, 60, 0, 0)
        & expect("30 fps game in a 60 Hz stream at 60", play(60, [](int i) { return 4 * (i / 2); }), 29, 30, 25, 29)
        & expect("60 fps game at 120", play(120, [](int i) { return 2 * i; }), 57, 60, 50, 59);
    return ok ? 0 : 1;
}
