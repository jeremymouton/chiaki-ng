#pragma once

#include <QJsonObject>
#include <QMutex>
#include <QObject>
#include <QTimer>

#include <cstdint>
#include <deque>
#include <vector>

// Times a button press from being sent to the console until the picture it changes is ready to be
// shown: it presses Right and Left in a still console menu and waits for the first large video frame.
class InputLagMeter : public QObject
{
    Q_OBJECT

public:
    explicit InputLagMeter(QObject* parent = nullptr);
    void start();
    // The network thread reports every video frame with its encoded size.
    void videoArrived(size_t bytes, bool damaged);
    // A decoded frame reaches the screen path; frame generation then holds it for holdUs.
    void frameDecoded(qint64 deliveryUs, qint64 holdUs);
    uint32_t buttons() const { return pressed; }
    QJsonObject state() const;

signals:
    void buttonsChanged();
    void changed();

private:
    enum class Phase { Idle, Settle, Pressed, Decoding };
    struct Sample {
        qint64 networkUs, decodeUs, holdUs;
        size_t bytes;
    };

    void tick();
    void press(uint32_t button);
    void finish(const QString& failure = {});

    QTimer timer;
    Phase phase = Phase::Idle;
    uint32_t pressed = 0;
    bool right = true;
    bool missed = false;
    qint64 phaseSinceUs = 0, pressUs = 0;
    std::vector<Sample> samples;
    size_t stillBytes = 0;
    QString error;
    QJsonObject result;

    // Shared with the network thread.
    mutable QMutex mutex;
    std::deque<std::pair<qint64, size_t>> recent;
    size_t changeBytes = 0;
    qint64 arrivedUs = 0;
    size_t arrivedBytes = 0;
    bool damaged = false;
};
