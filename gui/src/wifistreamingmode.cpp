#include "wifistreamingmode.h"
#include "settings.h"

#include <QLoggingCategory>

#if defined(Q_OS_LINUX)
#include <QFutureWatcher>
#include <QHash>
#include <QProcess>
#include <QStandardPaths>
#include <QtConcurrent>
#include <optional>
#elif defined(Q_OS_WIN)
#include <windows.h>
#include <wlanapi.h>
#endif

Q_DECLARE_LOGGING_CATEGORY(chiakiGui)

#if defined(Q_OS_LINUX)
namespace {

std::optional<QString> nmcli(const QStringList &args)
{
    QProcess process;
    auto env = QProcessEnvironment::systemEnvironment();
    // The AppImage's libraries and Steam's overlay are not meant for system tools.
    env.remove(QStringLiteral("LD_LIBRARY_PATH"));
    env.remove(QStringLiteral("LD_PRELOAD"));
    process.setProcessEnvironment(env);
    process.start(QStringLiteral("nmcli"), args);
    if (!process.waitForFinished(40000) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        qCWarning(chiakiGui) << "nmcli" << args.join(' ') << "failed:" << process.readAllStandardError().trimmed();
        return std::nullopt;
    }
    return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
}

// Splits a line of nmcli's terse output, where ':' and '\' inside a value carry a backslash.
QStringList terseFields(const QString &line)
{
    QStringList fields(1);
    for (qsizetype i = 0; i < line.size(); i++) {
        if (line[i] == '\\' && i + 1 < line.size())
            fields.last() += line[++i];
        else if (line[i] == ':')
            fields.append(QString());
        else
            fields.last() += line[i];
    }
    return fields;
}

// Returns the UUID of the profile it locked, or an empty string when there was nothing to lock.
QString lockActiveProfile(bool reconnect)
{
    const auto active = nmcli({"-t", "-f", "TYPE,UUID,DEVICE", "connection", "show", "--active"});
    if (!active)
        return {};
    for (const auto &line : active->split('\n')) {
        const auto fields = terseFields(line);
        if (fields.size() != 3 || fields[0] != QLatin1String("802-11-wireless"))
            continue;
        const auto &uuid = fields[1];
        const auto locked = nmcli({"-g", "802-11-wireless.bssid", "connection", "show", uuid});
        if (!locked || !locked->isEmpty())
            return {};
        const auto access_points = nmcli({"-t", "-f", "IN-USE,BSSID", "device", "wifi", "list", "ifname", fields[2], "--rescan", "no"});
        if (!access_points)
            return {};
        for (const auto &row : access_points->split('\n')) {
            const auto ap = terseFields(row);
            if (ap.size() != 2 || ap[0] != QLatin1String("*"))
                continue;
            const auto &bssid = ap[1];
            if (!nmcli({"connection", "modify", uuid, "802-11-wireless.bssid", bssid}))
                return {};
            qCInfo(chiakiGui) << "Wi-Fi streaming mode locked the network to" << bssid;
            // NetworkManager decides on background scans when it connects.
            if (reconnect && nmcli({"--wait", "30", "connection", "up", uuid}))
                qCInfo(chiakiGui) << "Wi-Fi streaming mode reconnected the network";
            return uuid;
        }
    }
    return {};
}

void unlockProfiles(const QStringList &uuids)
{
    for (const auto &uuid : uuids)
        if (nmcli({"connection", "modify", uuid, "802-11-wireless.bssid", ""}))
            qCInfo(chiakiGui) << "Wi-Fi streaming mode unlocked a network";
}

// Returns the recorded profiles the app no longer holds a lock on: deleted ones (Steam's Wi-Fi menu
// replaces a profile when the network is picked again), unlocked ones, and ones whose router is gone
// while the network is in range. Those would never connect again, so they are unlocked here.
QStringList releaseStaleProfiles(const QStringList &uuids)
{
    const auto profiles = nmcli({"-g", "UUID", "connection", "show"});
    const auto visible = nmcli({"-t", "-f", "SSID,BSSID", "device", "wifi", "list", "--rescan", "no"});
    if (!profiles || !visible)
        return {};
    const auto existing = profiles->split('\n');
    QMultiHash<QString, QString> access_points;
    for (const auto &line : visible->split('\n')) {
        const auto ap = terseFields(line);
        if (ap.size() == 2)
            access_points.insert(ap[0], ap[1].toUpper());
    }
    QStringList released;
    for (const auto &uuid : uuids) {
        if (!existing.contains(uuid)) {
            released << uuid;
            continue;
        }
        const auto ssid = nmcli({"-g", "802-11-wireless.ssid", "connection", "show", uuid});
        const auto bssid = nmcli({"-g", "802-11-wireless.bssid", "connection", "show", uuid});
        if (!ssid || !bssid)
            continue;
        if (bssid->isEmpty()) {
            released << uuid;
            continue;
        }
        const auto network = terseFields(*ssid).first();
        if (!access_points.contains(network) || access_points.contains(network, terseFields(*bssid).first().toUpper()))
            continue;
        if (nmcli({"connection", "modify", uuid, "802-11-wireless.bssid", ""})) {
            qCInfo(chiakiGui) << "Wi-Fi streaming mode unlocked a network whose router has changed";
            released << uuid;
        }
    }
    return released;
}

}

WifiStreamingMode::WifiStreamingMode(Settings *settings, QObject *parent)
    : QObject(parent)
    , settings(settings)
{
    if (QStandardPaths::findExecutable(QStringLiteral("nmcli")).isEmpty())
        return;
    const auto types = nmcli({"-t", "-f", "TYPE", "device"});
    is_supported = types && types->split('\n').contains(QLatin1String("wifi"));
    if (is_supported && !settings->GetWifiLockedProfiles().isEmpty())
        releaseStaleLocks();
}

WifiStreamingMode::~WifiStreamingMode() = default;

QString WifiStreamingMode::help() const
{
    return tr("Keeps Wi-Fi on the router it is using so it doesn't search for other networks while you play. "
              "A search can drop half the stream for several seconds. Turning this on reconnects Wi-Fi once; "
              "leave it off if your home has several access points.");
}

void WifiStreamingMode::setEnabled(bool enabled)
{
    if (!is_supported)
        return;
    if (enabled) {
        lockActiveNetwork(true);
        return;
    }
    const auto uuids = settings->GetWifiLockedProfiles();
    settings->SetWifiLockedProfiles({});
    (void)QtConcurrent::run(unlockProfiles, uuids);
}

void WifiStreamingMode::streamStarted()
{
    if (is_supported && settings->GetWifiStreamingMode())
        lockActiveNetwork(false);
}

void WifiStreamingMode::streamEnded() {}

void WifiStreamingMode::releaseStaleLocks()
{
    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher] {
        watcher->deleteLater();
        auto uuids = settings->GetWifiLockedProfiles();
        for (const auto &uuid : watcher->result())
            uuids.removeAll(uuid);
        settings->SetWifiLockedProfiles(uuids);
    });
    watcher->setFuture(QtConcurrent::run(releaseStaleProfiles, settings->GetWifiLockedProfiles()));
}

void WifiStreamingMode::lockActiveNetwork(bool reconnect)
{
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
        watcher->deleteLater();
        const auto uuid = watcher->result();
        if (uuid.isEmpty())
            return;
        // Turned off while the lock was being set.
        if (!settings->GetWifiStreamingMode()) {
            (void)QtConcurrent::run(unlockProfiles, QStringList { uuid });
            return;
        }
        auto uuids = settings->GetWifiLockedProfiles();
        if (!uuids.contains(uuid))
            settings->SetWifiLockedProfiles(uuids << uuid);
    });
    watcher->setFuture(QtConcurrent::run(lockActiveProfile, reconnect));
}

#elif defined(Q_OS_WIN)
namespace {

int queryFlag(HANDLE wlan, const GUID &id, WLAN_INTF_OPCODE opcode)
{
    DWORD size = 0;
    PVOID data = nullptr;
    if (WlanQueryInterface(wlan, &id, opcode, nullptr, &size, &data, nullptr) != ERROR_SUCCESS)
        return -1;
    const int value = *static_cast<BOOL *>(data) ? 1 : 0;
    WlanFreeMemory(data);
    return value;
}

DWORD setFlag(HANDLE wlan, const GUID &id, WLAN_INTF_OPCODE opcode, bool value)
{
    BOOL flag = value ? TRUE : FALSE;
    return WlanSetInterface(wlan, &id, opcode, sizeof(flag), &flag, nullptr);
}

}

WifiStreamingMode::WifiStreamingMode(Settings *settings, QObject *parent)
    : QObject(parent)
    , settings(settings)
{
    DWORD version;
    HANDLE handle;
    if (WlanOpenHandle(2, nullptr, &version, &handle) != ERROR_SUCCESS)
        return;
    PWLAN_INTERFACE_INFO_LIST list;
    if (WlanEnumInterfaces(handle, nullptr, &list) == ERROR_SUCCESS) {
        is_supported = list->dwNumberOfItems > 0;
        WlanFreeMemory(list);
    }
    WlanCloseHandle(handle, nullptr);
}

WifiStreamingMode::~WifiStreamingMode()
{
    streamEnded();
}

QString WifiStreamingMode::help() const
{
    return {};
}

void WifiStreamingMode::setEnabled(bool) {}

void WifiStreamingMode::streamStarted()
{
    if (!is_supported || !settings->GetWifiStreamingMode() || wlan)
        return;
    DWORD version;
    HANDLE handle;
    if (WlanOpenHandle(2, nullptr, &version, &handle) != ERROR_SUCCESS)
        return;
    wlan = handle;
    PWLAN_INTERFACE_INFO_LIST list;
    if (WlanEnumInterfaces(handle, nullptr, &list) != ERROR_SUCCESS)
        return;
    for (DWORD i = 0; i < list->dwNumberOfItems; i++) {
        // Windows refuses both settings (ERROR_INVALID_STATE) on an adapter that is not connected.
        if (list->InterfaceInfo[i].isState != wlan_interface_state_connected)
            continue;
        const GUID id = list->InterfaceInfo[i].InterfaceGuid;
        saved.append(AdapterState { QUuid(id), queryFlag(handle, id, wlan_intf_opcode_background_scan_enabled),
                                    queryFlag(handle, id, wlan_intf_opcode_media_streaming_mode) });
        const DWORD scan = setFlag(handle, id, wlan_intf_opcode_background_scan_enabled, false);
        const DWORD streaming = setFlag(handle, id, wlan_intf_opcode_media_streaming_mode, true);
        qCInfo(chiakiGui) << "Wi-Fi streaming mode on" << QString::fromWCharArray(list->InterfaceInfo[i].strInterfaceDescription)
                          << "- background scan was" << saved.last().background_scan << "set off, result" << scan
                          << "- media streaming was" << saved.last().media_streaming << "set on, result" << streaming;
    }
    WlanFreeMemory(list);
}

void WifiStreamingMode::streamEnded()
{
    if (!wlan)
        return;
    for (const auto &state : saved) {
        const GUID id = state.id;
        if (state.background_scan >= 0)
            setFlag(wlan, id, wlan_intf_opcode_background_scan_enabled, state.background_scan);
        if (state.media_streaming >= 0)
            setFlag(wlan, id, wlan_intf_opcode_media_streaming_mode, state.media_streaming);
    }
    qCInfo(chiakiGui) << "Wi-Fi streaming mode restored" << saved.size() << "adapters";
    saved.clear();
    WlanCloseHandle(wlan, nullptr);
    wlan = nullptr;
}

#else
WifiStreamingMode::WifiStreamingMode(Settings *settings, QObject *parent)
    : QObject(parent)
    , settings(settings)
{
}

WifiStreamingMode::~WifiStreamingMode() = default;

QString WifiStreamingMode::help() const
{
    return {};
}

void WifiStreamingMode::setEnabled(bool) {}
void WifiStreamingMode::streamStarted() {}
void WifiStreamingMode::streamEnded() {}
#endif
