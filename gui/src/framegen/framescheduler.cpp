#include "framescheduler.h"
#include "cadence.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
char comparisonTag;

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

qint64 FrameScheduler::presentationDelayUs() const
{
#ifdef CHIAKI_RIFE
    // Lets the larger RIFE model finish a 60 fps midpoint, and the smaller one two frames at 90.
    if (method == FrameGenerationMethod::Motion)
        return 45000;
#endif
    return 39500;
}

int FrameScheduler::delayMs() const
{
    return int((presentationDelayUs() + 500) / 1000);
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
        const double pts = best->pts;
        int lost = 0;
        for (auto it = pending.begin(); it != end; ++it)
            lost += it->lost;
        AVFrame* image = av_frame_clone(best->image.get());
        if (image && !best->original) ++generated_frames;
        lastPts = std::prev(end)->pts;
        pending.erase(pending.begin(), end);
        if (image)
            present({ image, pts + presentationDelayUs() / 1.e6, 1.0 / fps, false }, lost, 0);
    }
    if (!pending.empty()) {
        const qint64 waitUs = pending.front().due - clock.nsecsElapsed() / 1000;
        timer.start(int(std::max<qint64>(0, (waitUs + 999) / 1000)));
    }
}

void FrameScheduler::submit(ChiakiFfmpegFrame frame, int lost, qint64 delivery)
{
    const qint64 now = clock.nsecsElapsed() / 1000;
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
    if (previous
        && (delta <= 0 || delta > .25 || previous->format != current->format
            || previous->width != current->width || previous->height != current->height))
        reset();
    const qint64 sinceArrivalUs = now - lastArrivalUs;
    lastArrivalUs = now;
    if (!previous) {
        originPts = previousPts = frame.pts;
        originUs = now;
        previous = current;
        queue({ current, frame.pts, now + presentationDelayUs(), true, lost });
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

    // Only the second copy of a 30 fps game's frame is dropped: slow real motion can pass for a repeat,
    // and dropping longer runs would show it at a fraction of the game's rate.
    const bool damaged = frame.recovered || lost;
    if (!damaged && delta < .025 && repeatsFrame(previous.get(), current.get()))
        return;
    const qint64 due = originUs + offset + presentationDelayUs();
    // Nothing is generated towards a damaged picture or across a long gap. A shorter gap, such as
    // lost frames, gets the work of one 30 fps interval, with each image held longer.
    const int steps = damaged || delta > .1 ? 1 : std::min(outputSteps(delta, fps), outputSteps(1 / 30.0, fps));
    queue({ current, frame.pts, due, true, lost });
    if (steps > 1) {
        Pair pair { previous, current, previousPts, delta, due, steps };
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
    const qint64 lastDeadline = pair.due - std::llround(pair.delta / pair.steps * 1.e6);
    if (clock.nsecsElapsed() / 1000 + jobUs <= lastDeadline)
        generate(std::move(pair));
}

void FrameScheduler::generate(Pair pair)
{
    busy = true;
    // A bridged gap starts late whatever the interpolator, so speed is judged as for a normal pair.
    const double budget = frameBudget(std::min(pair.delta, 1 / 30.0), pair.steps, presentationDelayUs() / 1.e6);
    worker.start([this, pair = std::move(pair), gen = generation, method = method, budget] {
        const auto enqueue = [this, pair](int step, const VideoFrameRef& image) {
            if (image == pair.first || image == pair.current)
                return;
            const double phase = double(step) / pair.steps;
            const qint64 deadline = pair.due - std::llround((1 - phase) * pair.delta * 1.e6);
            // Old jobs may complete after their source frame has already been shown.
            if (clock.nsecsElapsed() / 1000 - deadline < 1000000 / fps) {
                if (compare) attachComparisonFrame(image.get(), pair.first.get());
                queue({ image, pair.start + phase * pair.delta, deadline, false });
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
                jobUs = jobUs ? (3 * jobUs + elapsed) / 4 : elapsed;
                if (gen != generation)
                    return startWaiting();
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
