#pragma once

#include <QList>
#include <QObject>
#include <QUuid>

class Settings;

// Keeps Wi-Fi from searching for other networks during play: one search took a Steam Deck off its
// channel for 6 s and cost the stream about half its packets. Linux locks the NetworkManager
// profile to the access point in use (NetworkManager then sets no background scan); Windows puts
// each adapter in media streaming mode with background scans off while a stream runs.
class WifiStreamingMode : public QObject
{
    Q_OBJECT

public:
    explicit WifiStreamingMode(Settings *settings, QObject *parent = nullptr);
    ~WifiStreamingMode();

    bool supported() const { return is_supported; }
    // Empty where the menu's own help text describes this platform.
    QString help() const;

    void setEnabled(bool enabled);
    void streamStarted();
    void streamEnded();

private:
    Settings *settings;
    bool is_supported = false;

#if defined(Q_OS_LINUX)
    void releaseStaleLocks();
    void lockActiveNetwork(bool reconnect);
#elif defined(Q_OS_WIN)
    struct AdapterState
    {
        QUuid id;
        int background_scan;
        int media_streaming;
    };
    QList<AdapterState> saved;
    void *wlan = nullptr;
#endif
};
