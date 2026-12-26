#include "cadence.h"
#include "framescheduler.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <algorithm>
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

// Both pictures arrive before the GUI can process the worker's completion event.
// Keeping the first picture alive here would queue interpolation for an expired pair.
bool releasesExpiredPair()
{
    int shown = 0;
    const uint8_t* latest = nullptr;
    FrameScheduler scheduler([&](ChiakiFfmpegFrame frame, int, qint64) {
        ++shown;
        latest = frame.frame->data[0];
        av_frame_free(&frame.frame);
    });
    scheduler.setRate(90);
    AVFrame* first = picture(0);
    AVBufferRef* probe = av_buffer_ref(first->buf[0]);
    scheduler.submit({ first, 0, 1 / 30.0, false }, 0, 0);
    QThread::msleep(160);
    AVFrame* second = picture(4);
    scheduler.submit({ second, 1 / 30.0, 1 / 30.0, false }, 0, 0);
    const int retained = av_buffer_get_ref_count(probe) - 1;
    av_buffer_unref(&probe);
    std::printf("160 ms stall: %d stale references, %d source pictures shown\n", retained, shown);
    return !retained && shown == 1 && latest == second->data[0];
}

struct Counts {
    int originals = 0;
    quint64 generated = 0;
    double longestGapMs = 0;
    // How much later than the look-ahead after its timestamp the last picture was shown.
    double lastLagMs = 0;
    int lookaheadMs = 0;
};

// One transport frame of the 60 Hz stream: the game's pan, how late it arrives, frames the decoder
// reports lost before it, and whether it never arrives at all.
struct Arrival {
    int pan;
    int lateMs = 0;
    int lost = 0;
    bool missing = false;
    int noise = 0;
};

// Submits 60 transport frames at their real 60 Hz times, as the decoder would.
Counts play(int fps, const std::function<Arrival(int)>& at, int frames = 60,
    FrameGenerationMethod method = FrameGenerationMethod::Motion)
{
    Counts counts;
    QElapsedTimer clock;
    qint64 lastShownUs = -1;
    FrameScheduler scheduler([&](ChiakiFfmpegFrame frame, int, qint64) {
        av_frame_free(&frame.frame);
        ++counts.originals;
        const qint64 shown = clock.nsecsElapsed() / 1000;
        // The first source interval only primes the pair.
        if (lastShownUs >= 0 && shown > 150000)
            counts.longestGapMs = std::max(counts.longestGapMs, (shown - lastShownUs) / 1000.0);
        lastShownUs = shown;
        counts.lastLagMs = shown / 1000.0 - frame.pts * 1000;
    });
    scheduler.setRate(fps, method);
    clock.start();
    for (int i = 0; i < frames; ++i) {
        const Arrival arrival = at(i);
        if (arrival.missing)
            continue;
        const double pts = i / 60.0;
        while (clock.nsecsElapsed() < qint64(pts * 1e9) + arrival.lateMs * 1000000LL)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        scheduler.submit({ picture(arrival.pan, arrival.noise), pts, 1 / 60.0, false }, arrival.lost, 0);
    }
    while (clock.nsecsElapsed() < frames * 1000000000LL / 60 + 300000000LL)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    counts.generated = scheduler.generatedFrames();
    counts.lookaheadMs = scheduler.delayMs();
    counts.originals -= int(counts.generated);
    return counts;
}

Arrival steady(int pan) { return { pan }; }

bool expectSmooth(const char* name, Counts counts, int minGenerated, double maxGapMs)
{
    std::printf("%s: %d source + %llu generated, longest gap %.1f ms\n", name, counts.originals, counts.generated,
        counts.longestGapMs);
    return int(counts.generated) >= minGenerated && counts.longestGapMs <= maxGapMs;
}

bool expectCaughtUp(const char* name, Counts counts, double maxLagMs)
{
    std::printf("%s: %d source + %llu generated, last picture %.1f ms late\n", name, counts.originals, counts.generated,
        counts.lastLagMs);
    return counts.lastLagMs <= maxLagMs;
}

// After a few seconds the look-ahead has come down to what the frames needed, and stays smooth.
// One stall of this machine keeps the look-ahead long for half a minute, so a run may be repeated.
bool expectShortLookahead(const char* name, const std::function<Counts()>& run, int minGenerated, double maxGapMs,
    int maxLookaheadMs)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        const Counts counts = run();
        std::printf("%s: %d source + %llu generated, longest gap %.1f ms, look-ahead %d ms\n", name, counts.originals,
            counts.generated, counts.longestGapMs, counts.lookaheadMs);
        if (int(counts.generated) >= minGenerated && counts.longestGapMs <= maxGapMs && counts.lookaheadMs <= maxLookaheadMs)
            return true;
    }
    return false;
}

bool expect(const char* name, Counts counts, int minOriginals, int maxOriginals, int minGenerated, int maxGenerated)
{
    std::printf("%s: %d source + %llu generated, longest gap %.1f ms\n", name, counts.originals, counts.generated,
        counts.longestGapMs);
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
    struct { double interval; int steps; double lookahead, budget; } budgets[] = {
        { 1 / 30.0, 2, .045, .045 - 1 / 60.0 }, { 1 / 30.0, 3, .045, .9 / 60 }, { 1 / 30.0, 2, .0395, .0395 - 1 / 60.0 },
        { 1 / 60.0, 2, .045, .9 / 60 }, { 1 / 30.0, 4, .045, .3 / 30 },
    };
    for (const auto& b : budgets) {
        if (std::abs(frameBudget(b.interval, b.steps, b.lookahead) - b.budget) > 1e-9) {
            std::fprintf(stderr, "frameBudget(%.4f, %d, %.4f) = %.5f, expected %.5f\n", b.interval, b.steps, b.lookahead,
                frameBudget(b.interval, b.steps, b.lookahead), b.budget);
            return 1;
        }
    }
    if (!FrameEngine::supported())
        return 77;
    // Compile the GPU kernels once, as the app does before a stream needs them.
    FrameEngine().interpolate(ownVideoFrame(picture(0)), ownVideoFrame(picture(2)), 2);
    if (!releasesExpiredPair())
        return 1;
    const auto thirty = [](int i) { return 4 * (i / 2); };
    // Game frame 15 is never drawn, so frame 14 fills four transport frames and the pan jumps.
    const auto skipped = [](int i) { return i == 30 || i == 31 ? 56 : 4 * (i / 2); };
    const bool ok = expect("60 fps game at 60", play(60, [](int i) { return steady(2 * i); }), 57, 60, 0, 0)
        & expect("30 fps game in a 60 Hz stream at 60", play(60, [&](int i) { return steady(thirty(i)); }), 29, 30, 25, 29)
        & expect("60 fps game at 120", play(120, [](int i) { return steady(2 * i); }), 57, 60, 45, 59)
        // Only the pair ending at the damaged picture goes without generated frames: one 33 ms hold.
        & expectSmooth("lost frame in a 30 fps game at 60",
            play(60, [&](int i) { return Arrival { thirty(i), 0, i == 30, i == 29 }; }), 24, 40)
        // The held picture is shown again, as the game showed it, and generation carries on.
        & expectSmooth("skipped game frame at 90", play(90, [&](int i) { return steady(skipped(i)); }), 50, 35)
        // Game frames that differ only slightly, like a near-still scene, are all shown.
        & expect("near-still 30 fps game at 60",
            play(60, [](int i) { return Arrival { 0, 0, 0, false, (i / 2) % 2 ? 8 : 0 }; }), 29, 30, 0, 29)
        // The late frame holds the picture for its lateness plus the look-ahead, once.
        & expectSmooth("frame 50 ms late at 60",
            play(60, [&](int i) { return Arrival { thirty(i), i >= 30 && i <= 32 ? 50 - (i - 30) * 17 : 0 }; }), 24, 75)
        // A Wi-Fi stall holds frames 20 to 39 for 333 ms and delivers them together; the frames after it
        // must be shown on their normal schedule again, not 333 ms behind.
        & expectCaughtUp("333 ms stall at 90",
            play(90, [&](int i) { return Arrival { thirty(i), i >= 20 && i < 40 ? (40 - i) * 50 / 3 : 0 }; }, 90), 10)
        // Timestamps running 11 % ahead of the arrivals, as when the decoder misjudges the frame rate,
        // must not hold each picture longer than the last: at most the longest look-ahead after it arrives.
        & expectCaughtUp("timestamps 11 % fast at 90",
            play(90, [&](int i) { return Arrival { thirty(i), -i * 5 / 3 }; }, 300), -299 * 5 / 3 + 50)
        // A midpoint needs half a source interval plus the time to make it, not the full 39.5 ms.
        & expectShortLookahead("30 fps game at 60 for 5 s", [&] { return play(60, [&](int i) { return steady(thirty(i)); }, 300); }, 135, 30, 30)
        // With nothing to generate there is nothing to wait for.
        & expectShortLookahead("60 fps game at 60 for 5 s", [&] { return play(60, [](int i) { return steady(2 * i); }, 300); }, 0, 30, 10)
        // Arrivals up to 8 ms late keep their slots: the look-ahead covers them.
        & expectShortLookahead("uneven arrivals at 60 for 5 s",
            [&] { return play(60, [&](int i) { return Arrival { thirty(i), (i * 7) % 9 }; }, 300); }, 135, 35, 37)
        // A Wi-Fi burst once the look-ahead has settled holds back its own frames, not the next half minute's.
        & expectShortLookahead("one 83 ms burst at 90 after 17 s",
            [&] { return play(90, [&](int i) { return Arrival { thirty(i), i >= 1020 && i < 1025 ? (1025 - i) * 50 / 3 : 0 }; }, 1200); },
            1000, 120, 33)
        // A 60 fps game that drops to 30 holds one picture for the look-ahead it now needs (at most a
        // source interval plus the longest look-ahead), then has generated frames on time.
        & expectShortLookahead("60 fps game dropping to 30 at 60",
            [&] { return play(60, [](int i) { return steady(i < 240 ? 2 * i : 480 + 4 * ((i - 240) / 2)); }, 360); },
            50, 80, 40)
        // Low lag shows each source frame as it arrives: the look-ahead only covers the margin.
        & expectShortLookahead("Low lag: 30 fps game at 60 for 5 s",
            [&] { return play(60, [&](int i) { return steady(thirty(i)); }, 300, FrameGenerationMethod::Predict); }, 135, 30, 8)
        & expectShortLookahead("Low lag: 30 fps game at 90 for 5 s",
            [&] { return play(90, [&](int i) { return steady(thirty(i)); }, 300, FrameGenerationMethod::Predict); }, 270, 20, 8);
    return ok ? 0 : 1;
}
