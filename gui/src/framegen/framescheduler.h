#pragma once

#ifdef __APPLE__
#include "metalframes.h"
using FrameEngine = MetalFrames;
#else
#include "vulkanframes.h"
using FrameEngine = VulkanFrames;
#endif
#include <chiaki/ffmpegdecoder.h>
#include <QElapsedTimer>
#include <QThreadPool>
#include <QTimer>
#include <array>
#include <deque>
#include <functional>
#include <optional>

class FrameScheduler : public QObject {
public:
    using Present = std::function<void(ChiakiFfmpegFrame, int, qint64)>;
    explicit FrameScheduler(Present present);
    ~FrameScheduler() override;

    void setRate(int fps, FrameGenerationMethod method = FrameGenerationMethod::Motion);
#ifndef __APPLE__
    // Call before the first setRate(); the engine then shares the decoder's and renderer's device.
    void useDevice(pl_vulkan vk) { engine.useDevice(vk); }
#endif
    // Whether Vulkan-decoded frames can come in as they are, without a copy to system memory.
    bool keepsFramesOnGpu() const;
    void retainComparisonSource(bool enabled) { compare = enabled; }
    static const AVFrame *comparisonSource(const AVFrame *image);
    quint64 generatedFrames() const { return generated_frames; }
    int rate() const { return fps; }
    int delayMs() const;
    // How long the last submitted source frame waits before it is shown.
    qint64 lastHoldUs() const { return holdUs; }
    void reset();
    void submit(ChiakiFfmpegFrame frame, int lost, qint64 delivery);
    QString status() const { return message; }
    // The technique behind the latest generated frames, when the engine distinguishes them.
    const char* interpolator() const { return interpolatorName; }
    std::function<void()> statusChanged;

private:
    struct Output {
        VideoFrameRef image;
        double pts;
        qint64 due;
        qint64 lookahead;
        bool original;
        int lost = 0;
    };
    struct Pair {
        VideoFrameRef first, current;
        double start, delta;
        qint64 due;
        qint64 lookahead;
        int steps;
    };
    void queue(Output output);
    void generate(Pair pair);
    void startWaiting();
    void warmUp();
    void deliver();
    void setStatus(const QString& value);
    qint64 longestLookaheadUs() const;
    qint64 targetLookaheadUs() const;
    void needLookahead(qint64 us);
    void adaptLookahead(qint64 sinceArrivalUs);
    Present present;
    FrameEngine engine;
    QThreadPool worker;
    QElapsedTimer clock;
    QTimer timer;
    std::deque<Output> pending;
    VideoFrameRef previous;
    std::optional<Pair> waiting;
    double previousPts = 0, originPts = 0, lastPts = -1;
    qint64 jobUs = 0;
    qint64 originUs = 0;
    qint64 lastArrivalUs = 0;
    qint64 holdUs = 0;
    qint64 retryAfterUs = 0;
    // How long a source frame waits before it is shown, so that the frames generated towards it are
    // ready for their earlier slots. It follows the longest wait any second of the last half minute needed.
    qint64 lookaheadUs = 0;
    std::array<qint64, 30> neededUs {};
    qint64 neededSecond = 0;
    qint64 learningSinceUs = 0;
    // The look-ahead last written to the log and shown in the menu.
    qint64 loggedLookaheadUs = 0;
    // What the look-ahead had to cover since the last log line.
    qint64 loggedAtUs = 0;
    qint64 latestArrivalUs = 0;
    qint64 longestGeneratedUs = 0;
    // Frames that came over 20 ms late, the longest time from a sample's arrival to its decoded
    // frame, and the longest wait between the decoder handing a frame over and this thread taking
    // it: a network stall shows in the first only, a slow decoder in the first two, a busy thread
    // in the first and last.
    int lateArrivals = 0;
    int missedSlots = 0;
    qint64 longestDecodeUs = 0;
    qint64 longestHandoffUs = 0;
    FrameGenerationMethod method = FrameGenerationMethod::Motion;
    int fps = 0;
    quint64 generation = 0;
    quint64 generated_frames = 0;
    bool busy = false;
    const char* interpolatorName = nullptr;
    bool warmed = false;
    bool compare = false;
    QString message;
};
