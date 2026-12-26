#include "framescheduler.h"
#include "cadence.h"
#include <chiaki/time.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace {
char comparisonTag;
// Spare time kept before a frame's slot for the timer and the GUI thread.
constexpr qint64 marginUs = 3000;

void freeComparisonFrame(void *, uint8_t *data)
{
    auto *frame = reinterpret_cast<AVFrame *>(data);
    av_frame_free(&frame);
}

void attachComparisonFrame(AVFrame *generated, const AVFrame *original)
{
    auto *copy = av_frame_clone(original);
    if (!copy) return;
    AVBufferRef *ref = av_buffer_create(reinterpret_cast<uint8_t *>(copy), sizeof(*copy),
                                        freeComparisonFrame, &comparisonTag, AV_BUFFER_FLAG_READONLY);
    if (!ref) {
        av_frame_free(&copy);
        return;
    }
    av_buffer_unref(&generated->opaque_ref);
    generated->opaque_ref = ref;
}

// Where a generated frame lies in its pair's interval, 1 being the newer source frame. A predicted
// frame lies beyond the newer source frame instead of before it.
double phaseOf(int step, int steps, FrameGenerationMethod method)
{
    return double(step) / steps + (method == FrameGenerationMethod::Predict ? 1 : 0);
}
}

FrameScheduler::FrameScheduler(Present present)
    : present(std::move(present))
{
    worker.setMaxThreadCount(1);
    clock.start();
    timer.setTimerType(Qt::PreciseTimer);
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, this, &FrameScheduler::deliver);
}

const AVFrame *FrameScheduler::comparisonSource(const AVFrame *image)
{
    if (!image || !image->opaque_ref || av_buffer_get_opaque(image->opaque_ref) != &comparisonTag)
        return nullptr;
    return reinterpret_cast<const AVFrame *>(image->opaque_ref->data);
}

FrameScheduler::~FrameScheduler()
{
    reset();
    worker.waitForDone();
}

void FrameScheduler::setStatus(const QString& value)
{
    if (message == value)
        return;
    message = value;
    if (statusChanged)
        statusChanged();
}

void FrameScheduler::reset()
{
    ++generation;
    jobUs = 0;
    timer.stop();
    pending.clear();
    waiting.reset();
    previous.reset();
    interpolatorName = nullptr;
    retryAfterUs = 0;
    lastPts = -1;
    setStatus({});
}

void FrameScheduler::setRate(int value, FrameGenerationMethod newMethod)
{
    if (fps == value && method == newMethod)
        return;
    fps = value;
    method = newMethod;
    reset();
    lookaheadUs = longestLookaheadUs();
    neededUs.fill(0);
    learningSinceUs = clock.nsecsElapsed() / 1000;
    if (fps && !warmed)
        warmUp();
}

bool FrameScheduler::keepsFramesOnGpu() const
{
#ifdef __APPLE__
    return false;
#else
    return engine.keepsFramesOnGpu(method);
#endif
}

qint64 FrameScheduler::longestLookaheadUs() const
{
    // Predicted frames follow their source frame, so the wait only covers late arrivals.
    if (method == FrameGenerationMethod::Predict)
        return 20000;
#ifdef CHIAKI_RIFE
    // Lets the larger RIFE model finish a 60 fps midpoint, and the smaller one two frames at 90.
    if (method == FrameGenerationMethod::Motion)
        return 45000;
#endif
    return 39500;
}

int FrameScheduler::delayMs() const
{
    return int((lookaheadUs + 500) / 1000);
}

// Records the look-ahead a frame would have needed to be ready a margin before its slot.
void FrameScheduler::needLookahead(qint64 us)
{
    const qint64 second = clock.elapsed() / 1000;
    if (second != neededSecond) {
        for (qint64 s = std::max(neededSecond + 1, second - qint64(neededUs.size()) + 1); s <= second; ++s)
            neededUs[s % neededUs.size()] = 0;
        neededSecond = second;
    }
    qint64& needed = neededUs[second % neededUs.size()];
    needed = std::max(needed, us + marginUs);
    // A wait that the target now covers applies from the next source frame on, not half a minute later.
    lookaheadUs = std::max(lookaheadUs, targetLookaheadUs());
}

// The longest wait any second of the last half minute needed, leaving out its worst one in fifteen:
// an isolated Wi-Fi burst would otherwise hold every frame of the next half minute longer, while its
// own frames, mostly later than any look-ahead, are shown late anyway.
qint64 FrameScheduler::targetLookaheadUs() const
{
    const qint64 learned = (clock.nsecsElapsed() / 1000 - learningSinceUs) / 1000000;
    const size_t ignored = size_t(std::min<qint64>(learned, qint64(neededUs.size()))) / 15;
    auto seconds = neededUs;
    std::nth_element(seconds.begin(), seconds.begin() + ignored, seconds.end(), std::greater<>());
    return std::clamp(seconds[ignored], marginUs, longestLookaheadUs());
}

void FrameScheduler::adaptLookahead(qint64 sinceArrivalUs)
{
    const qint64 now = clock.nsecsElapsed() / 1000;
    if (now - learningSinceUs < 1000000)
        return;
    const qint64 target = targetLookaheadUs();
    // Shortening plays the stream under 1 % fast, which is not seen.
    if (target < lookaheadUs)
        lookaheadUs = std::max(target, lookaheadUs - std::min<qint64>(sinceArrivalUs, 50000) / 128);
    const bool settled = std::abs(lookaheadUs - loggedLookaheadUs) >= 2000 && lookaheadUs == target;
    if (settled || now - loggedAtUs >= 60000000) {
        qInfo("Frame generation look-ahead %.1f ms: generated frames needed up to %.1f ms (interpolation %.1f ms), "
              "source frames came up to %.1f ms late, %d over 20 ms, waited up to %.1f ms for this thread, %d frames missed their slot, "
              "decoding took up to %.1f ms, %s",
            lookaheadUs / 1000.0, longestGeneratedUs / 1000.0, jobUs / 1000.0, latestArrivalUs / 1000.0, lateArrivals,
            longestHandoffUs / 1000.0, missedSlots, longestDecodeUs / 1000.0,
            interpolatorName ? interpolatorName : frameGenerationMethodName(method));
        loggedAtUs = now;
        latestArrivalUs = longestGeneratedUs = longestHandoffUs = longestDecodeUs = 0;
        lateArrivals = missedSlots = 0;
    }
    if (settled) {
        loggedLookaheadUs = lookaheadUs;
        // The menu shows the delay.
        if (statusChanged)
            statusChanged();
    }
}

// The first interpolation compiles the GPU kernels, which can take most of a second.
// Compiling them on small blank frames lets a stream start with frame generation running.
void FrameScheduler::warmUp()
{
    warmed = true;
    busy = true;
    worker.start([this, steps = fps >= 90 ? 3 : 2] {
        for (AVPixelFormat format : { AV_PIX_FMT_NV12, AV_PIX_FMT_P010LE }) {
            auto blank = ownVideoFrame(av_frame_alloc());
            blank->format = format;
            blank->width = 128;
            blank->height = 72;
            if (av_frame_get_buffer(blank.get(), 64) < 0)
                continue;
            for (int i = 0; i < 2; ++i)
                memset(blank->data[i], 0, size_t(blank->linesize[i]) * (i ? 36 : 72));
            for (int m = 0; validFrameGenerationMethod(m); ++m)
                engine.interpolate(blank, blank, m == int(FrameGenerationMethod::Motion) ? steps : 2, FrameGenerationMethod(m));
        }
        QMetaObject::invokeMethod(this, [this] { busy = false; startWaiting(); }, Qt::QueuedConnection);
    });
}

void FrameScheduler::queue(Output output)
{
    if (output.pts <= lastPts)
        return;
    auto pos = std::lower_bound(pending.begin(), pending.end(), output.due,
        [](const Output& item, qint64 due) { return item.due < due; });
    pending.insert(pos, std::move(output));
}

void FrameScheduler::deliver()
{
    const qint64 now = clock.nsecsElapsed() / 1000;
    auto end = std::upper_bound(
        pending.begin(), pending.end(), now, [](qint64 time, const Output& item) { return time < item.due; });
    if (end != pending.begin()) {
        // After a GUI stall, prefer the newest real frame and avoid a burst of overdue images.
        auto best = std::prev(end);
        for (auto it = pending.begin(); it != end; ++it)
            if (it->original)
                best = it;
        const double pts = best->pts + best->lookahead / 1.e6;
        int lost = 0;
        for (auto it = pending.begin(); it != end; ++it)
            lost += it->lost;
        AVFrame* image = av_frame_clone(best->image.get());
        if (image && !best->original) ++generated_frames;
        lastPts = std::prev(end)->pts;
        pending.erase(pending.begin(), end);
        if (image)
            present({ image, pts, 1.0 / fps, false }, lost, 0);
    }
    if (!pending.empty()) {
        const qint64 waitUs = pending.front().due - clock.nsecsElapsed() / 1000;
        timer.start(int(std::max<qint64>(0, (waitUs + 999) / 1000)));
    }
}

void FrameScheduler::submit(ChiakiFfmpegFrame frame, int lost, qint64 delivery)
{
    const qint64 now = clock.nsecsElapsed() / 1000;
    holdUs = 0;
    if (!fps || !FrameEngine::accepts(frame.frame) || !std::isfinite(frame.pts)) {
        if (previous || !pending.empty())
            reset();
        if (fps && frame.frame && !FrameEngine::accepts(frame.frame))
            setStatus(QStringLiteral("Using source frames for this video format"));
        present(frame, lost, delivery);
        return;
    }

    if (now < retryAfterUs) {
        present(frame, lost, delivery);
        return;
    }
    auto current = ownVideoFrame(frame.frame);
    const double delta = frame.pts - previousPts;
    const qint64 offset = std::llround((frame.pts - originPts) * 1.e6);
    qint64 arrivalError = now - originUs - offset;
    if (previous && (delta <= 0 || delta > .25 || !samePictureLayout(previous.get(), current.get())))
        reset();
    const qint64 sinceArrivalUs = now - lastArrivalUs;
    lastArrivalUs = now;
    if (!previous) {
        originPts = previousPts = frame.pts;
        originUs = now;
        previous = current;
        holdUs = lookaheadUs;
        queue({ current, frame.pts, now + lookaheadUs, lookaheadUs, true, lost });
        deliver();
        return;
    }
    // Follow the late edge of arrival jitter, so generated frames rarely miss their slot. Frames a
    // network stall held back arrive together; the clock moves with the time between arrivals, so
    // they are shown late once and the frames after them are back on schedule.
    if (arrivalError > 0)
        originUs += std::min({ arrivalError / 4, qint64(2000), sinceArrivalUs / 8 });
    else
        originUs += std::max(arrivalError / 16, qint64(-500));
    // No frame waits longer than the longest look-ahead: timestamps that run ahead of the arrivals
    // would otherwise add their difference to every frame, a little more each time.
    originUs = std::min(originUs, now - offset + longestLookaheadUs() - lookaheadUs);

    // Only the second copy of a 30 fps game's frame is dropped: slow real motion can pass for a repeat,
    // and dropping longer runs would show it at a fraction of the game's rate.
    const bool damaged = frame.recovered || lost;
    if (!damaged && delta < .025 && repeatsFrame(previous.get(), current.get()))
        return;
    // Nothing is generated towards a damaged picture or across a long gap. A shorter gap, such as
    // lost frames, gets the work of one 30 fps interval, with each image held longer.
    const int steps = damaged || delta > .1 ? 1 : std::min(outputSteps(delta, fps), outputSteps(1 / 30.0, fps));
    needLookahead(now - originUs - offset);
    latestArrivalUs = std::max(latestArrivalUs, now - originUs - offset);
    lateArrivals += now - originUs - offset > 20000;
    if (delivery > 0)
        longestHandoffUs = std::max(longestHandoffUs, qint64(chiaki_time_now_monotonic_us()) - delivery);
    if (delivery > 0 && frame.received_us)
        longestDecodeUs = std::max(longestDecodeUs, delivery - qint64(frame.received_us));
    adaptLookahead(sinceArrivalUs);
    const qint64 due = originUs + offset + lookaheadUs;
    holdUs = std::max<qint64>(0, due - now);
    missedSlots += due < now;
    queue({ current, frame.pts, due, lookaheadUs, true, lost });
    // A real picture due now supersedes every interpolation leading up to it.
    // Predictions follow that picture, so they can still have time left.
    const qint64 end = method == FrameGenerationMethod::Predict ? due + std::llround(delta * 1.e6) : due;
    if (steps > 1 && now >= end)
        missedSlots += steps - 1;
    else if (steps > 1) {
        Pair pair { previous, current, previousPts, delta, due, lookaheadUs, steps };
        if (busy)
            waiting = std::move(pair);
        else
            generate(std::move(pair));
    }
    previous = current;
    previousPts = frame.pts;
    deliver();
}

// A pair that arrived while the worker was busy runs next, unless its frames would all be late.
void FrameScheduler::startWaiting()
{
    if (busy || !waiting)
        return;
    Pair pair = std::move(*waiting);
    waiting.reset();
    const double lastPhase = phaseOf(pair.steps - 1, pair.steps, method);
    const qint64 lastDeadline = pair.due - std::llround((1 - lastPhase) * pair.delta * 1.e6);
    if (clock.nsecsElapsed() / 1000 + jobUs <= lastDeadline)
        generate(std::move(pair));
}

void FrameScheduler::generate(Pair pair)
{
    busy = true;
    // A bridged gap starts late whatever the interpolator, so speed is judged as for a normal pair.
    // The model is chosen for the longest look-ahead; the look-ahead then follows the time it takes.
    const double budget = frameBudget(std::min(pair.delta, 1 / 30.0), pair.steps, longestLookaheadUs() / 1.e6);
    worker.start([this, pair = std::move(pair), gen = generation, method = method, budget] {
        const auto enqueue = [this, pair, method](int step, const VideoFrameRef& image) {
            const double phase = phaseOf(step, pair.steps, method);
            const qint64 deadline = pair.due - std::llround((1 - phase) * pair.delta * 1.e6);
            const qint64 late = clock.nsecsElapsed() / 1000 - deadline;
            needLookahead(pair.lookahead + late);
            longestGeneratedUs = std::max(longestGeneratedUs, pair.lookahead + late);
            missedSlots += late > 0;
            if (image == pair.first || image == pair.current)
                return;
            // Old jobs may complete after their source frame has already been shown.
            if (late < 1000000 / fps) {
                if (compare) attachComparisonFrame(image.get(), pair.first.get());
                queue({ image, pair.start + phase * pair.delta, deadline, pair.lookahead, false });
            }
        };
        int published = 0;
        const qint64 started = clock.nsecsElapsed() / 1000;
        auto images = engine.interpolate(pair.first, pair.current, pair.steps, method, budget,
            [this, gen, enqueue, &published](int step, const VideoFrameRef& image) {
                published = step;
                QMetaObject::invokeMethod(this, [this, gen, enqueue, step, image, used = engine.interpolator()] {
                    if (gen != generation)
                        return;
                    interpolatorName = used;
                    enqueue(step, image);
                    deliver();
                }, Qt::QueuedConnection);
            });
        const qint64 elapsed = clock.nsecsElapsed() / 1000 - started;
        const char* used = engine.interpolator();
        QMetaObject::invokeMethod(
            this,
            [this, gen, enqueue, published, used, elapsed, images = std::move(images)] {
                busy = false;
                if (gen != generation)
                    return startWaiting();
                jobUs = jobUs ? (3 * jobUs + elapsed) / 4 : elapsed;
                interpolatorName = used;
                if (images.empty()) {
                    auto latest = previous;
                    const double pts = previousPts;
                    reset();
                    retryAfterUs = clock.nsecsElapsed() / 1000 + 1000000;
                    if (latest) {
                        if (auto* copy = av_frame_clone(latest.get()))
                            present({ copy, pts, 1.0 / 30.0, false }, 0, 0);
                    }
                    setStatus(QStringLiteral("Interpolation unavailable · using source frames"));
                    return;
                }
                if (!message.isEmpty())
                    setStatus({});
                for (size_t i = published; i < images.size(); ++i)
                    enqueue(int(i + 1), images[i]);
                deliver();
                startWaiting();
            },
            Qt::QueuedConnection);
    });
}
