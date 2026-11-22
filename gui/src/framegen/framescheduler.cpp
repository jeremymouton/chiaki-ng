#include "framescheduler.h"
#include <algorithm>
#include <cmath>

namespace {
// One source interval of look-ahead plus a small GPU and timer allowance.
constexpr qint64 presentationDelayUs = 39500;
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
    previous.reset();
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
        AVFrame* image = av_frame_clone(best->image.get());
        if (image && !best->original) ++generated_frames;
        lastPts = std::prev(end)->pts;
        pending.erase(pending.begin(), end);
        if (image)
            present({ image, pts + presentationDelayUs / 1.e6, 1.0 / fps, false }, 0, 0);
    }
    if (!pending.empty()) {
        const qint64 waitUs = pending.front().due - clock.nsecsElapsed() / 1000;
        timer.start(int(std::max<qint64>(0, (waitUs + 999) / 1000)));
    }
}

void FrameScheduler::submit(ChiakiFfmpegFrame frame, int lost, qint64 delivery)
{
    const qint64 now = clock.nsecsElapsed() / 1000;
    if (!fps || !MetalFrames::accepts(frame.frame) || !std::isfinite(frame.pts) || frame.recovered || lost) {
        if (previous || !pending.empty())
            reset();
        if (fps && frame.frame && !MetalFrames::accepts(frame.frame))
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
    if (previous
        && (delta <= 0 || delta > .050 || std::abs(now - originUs - offset) > 45000
            || previous->format != current->format || previous->width != current->width
            || previous->height != current->height))
        reset();
    if (!previous) {
        originPts = previousPts = frame.pts;
        originUs = now;
        previous = current;
        queue({ current, frame.pts, now + presentationDelayUs, true });
        deliver();
        return;
    }

    // Remote Play can carry each 30 fps game frame in two successive 60 Hz transport slots.
    if (delta < .025)
        return;
    const qint64 due = originUs + offset + presentationDelayUs;
    const int multiplier = fps / 30;
    queue({ current, frame.pts, due, true });
    if (!busy) {
        busy = true;
        const double start = previousPts;
        worker.start([this, first = previous, current, gen = generation, start, delta, due, multiplier, method = method] {
            auto images = engine.interpolate(first, current, multiplier, method);
            QMetaObject::invokeMethod(
                this,
                [this, first, current, gen, start, delta, due, multiplier, images = std::move(images)] {
                    busy = false;
                    if (gen != generation)
                        return;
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
                    for (size_t i = 0; i < images.size(); ++i) {
                        if (images[i] == first || images[i] == current) continue;
                        const double phase = double(i + 1) / multiplier;
                        const qint64 deadline = due - std::llround((1 - phase) * delta * 1.e6);
                        // Old jobs may complete after their source frame has already been shown.
                        if (clock.nsecsElapsed() / 1000 - deadline < 1000000 / fps) {
                            if (compare) attachComparisonFrame(images[i].get(), first.get());
                            queue({ images[i], start + phase * delta, deadline, false });
                        }
                    }
                    deliver();
                },
                Qt::QueuedConnection);
        });
    }
    previous = current;
    previousPts = frame.pts;
    deliver();
}
