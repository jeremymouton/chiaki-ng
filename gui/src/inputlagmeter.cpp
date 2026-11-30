#include "inputlagmeter.h"

#include <chiaki/controller.h>
#include <chiaki/time.h>

#include <QJsonArray>
#include <QMutexLocker>

#include <algorithm>

namespace {
constexpr int presses = 10;
constexpr size_t stillFrames = 8;
constexpr qint64 releaseAfterUs = 60000;
// Console menus animate a selection for a few hundred milliseconds.
constexpr qint64 settlePauseUs = 300000;
constexpr qint64 settleTimeoutUs = 3000000;
constexpr qint64 changeTimeoutUs = 1500000;
constexpr qint64 decodeTimeoutUs = 500000;

qint64 nowUs()
{
    return qint64(chiaki_time_now_monotonic_us());
}

template <typename T> T median(std::vector<T> values)
{
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

// The console answers on its own frame clock, so presses fall one frame apart; the highest and
// lowest are left out so one Wi-Fi spike doesn't move the result.
qint64 average(std::vector<qint64> values)
{
    std::sort(values.begin(), values.end());
    qint64 sum = 0;
    for (size_t i = 1; i + 1 < values.size(); ++i)
        sum += values[i];
    return sum / qint64(values.size() - 2);
}

int ms(qint64 us)
{
    return int((us + 500) / 1000);
}
}

InputLagMeter::InputLagMeter(QObject* parent)
    : QObject(parent)
{
    timer.setTimerType(Qt::PreciseTimer);
    connect(&timer, &QTimer::timeout, this, &InputLagMeter::tick);
}

void InputLagMeter::start()
{
    if (phase != Phase::Idle)
        return;
    samples.clear();
    missed = false;
    error.clear();
    result = {};
    right = true;
    phase = Phase::Settle;
    phaseSinceUs = nowUs();
    timer.start(5);
    emit changed();
}

void InputLagMeter::videoArrived(size_t bytes, bool damagedFrame)
{
    const qint64 now = nowUs();
    QMutexLocker locker(&mutex);
    recent.emplace_back(now, bytes);
    if (recent.size() > 2 * stillFrames)
        recent.pop_front();
    if (!changeBytes || arrivedUs)
        return;
    if (damagedFrame)
        damaged = true;
    else if (bytes >= changeBytes) {
        arrivedUs = now;
        arrivedBytes = bytes;
    }
}

void InputLagMeter::frameDecoded(qint64 deliveryUs, qint64 holdUs)
{
    // The changed frame can be decoded before the next tick has seen it arrive.
    if (phase != Phase::Pressed && phase != Phase::Decoding)
        return;
    qint64 arrived;
    size_t bytes;
    {
        QMutexLocker locker(&mutex);
        arrived = arrivedUs;
        bytes = arrivedBytes;
    }
    if (!arrived || deliveryUs < arrived)
        return;
    samples.push_back({ arrived - pressUs, deliveryUs - arrived, std::max<qint64>(holdUs, 0), bytes });
    missed = false;
    right = !right;
    if (int(samples.size()) == presses) {
        finish();
        return;
    }
    phase = Phase::Settle;
    phaseSinceUs = nowUs() + settlePauseUs;
    emit changed();
}

void InputLagMeter::press(uint32_t button)
{
    pressed = button;
    pressUs = nowUs();
    phase = Phase::Pressed;
    emit buttonsChanged();
}

void InputLagMeter::tick()
{
    const qint64 now = nowUs();
    if (pressed && now - pressUs >= releaseAfterUs) {
        pressed = 0;
        emit buttonsChanged();
    }
    switch (phase) {
    case Phase::Idle:
        return;
    case Phase::Settle: {
        if (now < phaseSinceUs)
            return;
        bool still = false;
        {
            QMutexLocker locker(&mutex);
            std::vector<size_t> sizes;
            for (const auto& [time, bytes] : recent)
                if (time >= phaseSinceUs)
                    sizes.push_back(bytes);
            if (sizes.size() >= stillFrames) {
                sizes.erase(sizes.begin(), sizes.end() - stillFrames);
                const auto [low, high] = std::minmax_element(sizes.begin(), sizes.end());
                still = *high <= 2 * *low + 1000;
                if (still) {
                    stillBytes = median(sizes);
                    // A moved selection is 2-3 KB against 0.1-1 KB for a still PS5 menu at 1080p.
                    changeBytes = std::max(2 * *high, *high + 1000);
                    arrivedUs = 0;
                    damaged = false;
                }
            }
        }
        if (still)
            press(right ? CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT : CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT);
        else if (now - phaseSinceUs > settleTimeoutUs)
            finish(tr("The picture is not still. Open a PS5 menu, then measure again."));
        return;
    }
    case Phase::Pressed: {
        bool lost;
        qint64 arrived;
        {
            QMutexLocker locker(&mutex);
            lost = damaged;
            arrived = arrivedUs;
        }
        if (lost) {
            // A lost frame or a keyframe would pass for the change; the selection moved all the same.
            right = !right;
            phase = Phase::Settle;
            phaseSinceUs = now + settlePauseUs;
        } else if (arrived) {
            phase = Phase::Decoding;
            phaseSinceUs = now;
        } else if (now - pressUs > changeTimeoutUs) {
            // The selection may already be at that end of the menu.
            if (!missed) {
                missed = true;
                right = !right;
                phase = Phase::Settle;
                phaseSinceUs = now;
            } else
                finish(tr("Nothing changed after pressing Right or Left. Open a PS5 menu where they move the selection."));
        }
        return;
    }
    case Phase::Decoding:
        if (now - phaseSinceUs > decodeTimeoutUs) {
            right = !right;
            phase = Phase::Settle;
            phaseSinceUs = now + settlePauseUs;
        }
        return;
    }
}

void InputLagMeter::finish(const QString& failure)
{
    timer.stop();
    if (pressed) {
        pressed = 0;
        emit buttonsChanged();
    }
    {
        QMutexLocker locker(&mutex);
        changeBytes = 0;
    }
    phase = Phase::Idle;
    error = failure;
    if (failure.isEmpty()) {
        std::vector<qint64> total, network, decode, hold;
        std::vector<size_t> bytes;
        for (const auto& s : samples) {
            total.push_back(s.networkUs + s.decodeUs + s.holdUs);
            network.push_back(s.networkUs);
            decode.push_back(s.decodeUs);
            hold.push_back(s.holdUs);
            bytes.push_back(s.bytes);
        }
        const auto [low, high] = std::minmax_element(total.begin(), total.end());
        result = { { "ms", ms(average(total)) }, { "low", ms(*low) }, { "high", ms(*high) },
            { "network", ms(average(network)) }, { "decode", ms(average(decode)) }, { "hold", ms(average(hold)) } };
        qInfo("Input lag %d ms (average of %d presses without the highest and lowest, %d-%d ms): console and network %d ms, "
              "decoding %d ms, frame generation %d ms, then the screen's next refresh; still frames %zu bytes, changed frames %zu-%zu bytes",
            ms(average(total)), presses, ms(*low), ms(*high), ms(average(network)), ms(average(decode)), ms(average(hold)),
            stillBytes, *std::min_element(bytes.begin(), bytes.end()), *std::max_element(bytes.begin(), bytes.end()));
    } else
        qInfo("Input lag not measured: %s", qPrintable(failure));
    emit changed();
}

QJsonObject InputLagMeter::state() const
{
    QJsonObject state = result;
    state.insert("running", phase != Phase::Idle);
    state.insert("done", int(samples.size()));
    state.insert("presses", presses);
    if (!error.isEmpty())
        state.insert("error", error);
    return state;
}
