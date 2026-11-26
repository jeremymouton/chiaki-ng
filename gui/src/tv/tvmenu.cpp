#include "tvmenu.h"
#include "tvview.h"
#include "qmlbackend.h"
#include "qmlmainwindow.h"
#include "qmlsettings.h"
#include "qmlcontroller.h"
#include <QKeySequence>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace {
QByteArray resource(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}
QString routeId(const QVariantMap& host)
{
    QJsonArray identity { host.value("discovered").toBool(), host.value("manual").toBool(),
        host.value("mac").toString(), host.value("duid").toString(), host.value("address").toString() };
    return QString::fromLatin1(
        QCryptographicHash::hash(QJsonDocument(identity).toJson(), QCryptographicHash::Sha256).toHex());
}
QVariantMap currentForm(QObject* root)
{
    return root->property("tvForm").value<QJSValue>().toVariant().toMap();
}
}

struct TvMenu::Impl {
    QmlMainWindow* window;
    QObject* root;
    std::unique_ptr<TvView> view;
    QString html;
    bool visible = false;
    QJsonObject schema;
    QJsonObject devices;
    bool captureKey = false;
    bool ready = false;
    bool picture = false;
    bool suspended = false;
    int savedMotion = 0;
    int trialMotion = 0;
    int savedMethod = 0;
    int trialMethod = 0;
    bool suspendedOriginal = false;
    QString directionalHint;
    QString shortcutInput;
    int panelHeight = 200;
    int maxPanelHeight = 0;
    bool side = false;
    bool original = false;
    bool customEdited = false;
    float savedZoom = 0;
    float trialZoom = 0;
    int saved = 0;
    int trial = 0;
    int savedDetail = 0;
    int trialDetail = 0;
    int savedMode = 0;
    int trialMode = 0;
    QTimer cornerIdle;
    bool cornerAwake = false;
};

TvMenu::TvMenu(QmlMainWindow* window, QObject* root)
    : QObject(window)
    , d(new Impl())
{
    d->window = window;
    d->root = root;
    d->schema = QJsonDocument::fromJson(resource(":/tv/settings.json")).object();
    d->side = QSettings().value("tvMenu/sidePanel", false).toBool();
    d->view = TvView::create(window, this);
    d->cornerIdle.setSingleShot(true);
    d->cornerIdle.setInterval(3000);
    connect(&d->cornerIdle, &QTimer::timeout, this, [this] {
        if (d->view->cornerHovered()) {
            d->cornerIdle.start();
            return;
        }
        d->cornerAwake = false;
        showView();
    });
    window->installEventFilter(this);
    QByteArray html = resource(":/tv/index.html");
    html.replace("/* EMBED_STYLE */", resource(":/tv/build.css"));
    html.replace("/* EMBED_SCRIPT */", resource(":/tv/menu.js"));
    html.replace("/* EMBED_CATALOG */", QJsonDocument(d->schema).toJson(QJsonDocument::Compact));
    html.replace("asset:film", "data:image/webp;base64," + resource(":/tv/assets/film.webp").toBase64());
    html.replace("asset:dm-sans", "data:font/ttf;base64," + resource(":/tv/assets/dm-sans.ttf").toBase64());
    d->html = QString::fromUtf8(html);
    d->view->load(d->html);
    connect(root, SIGNAL(tvFormChanged()), this, SLOT(refresh()));
    connect(root, SIGNAL(tvHomeAvailableChanged()), this, SLOT(refresh()));
    connect(window, &QmlMainWindow::pictureSplitChanged, this, [this] {
        if (d->ready && pictureOpen() && d->visible)
            d->view->evaluate(QStringLiteral("window.tvDivider(%1)").arg(d->window->pictureSplit()));
    });
    connect(window, &QmlMainWindow::pictureLensModeChanged, this, [this] {
        if (d->ready && pictureOpen() && d->visible) refresh();
    });
    connect(window, &QmlMainWindow::frameGenerationChanged, this, &TvMenu::refresh);
    connect(window, &QmlMainWindow::rtxVideoChanged, this, &TvMenu::refresh);
    connect(window, &QWindow::widthChanged, this, &TvMenu::layout);
    connect(window, &QWindow::heightChanged, this, &TvMenu::layout);
    auto backend = window->getBackend();
    auto *prefs = backend->qmlSettings();
    d->devices.insert("decoder", QJsonArray::fromStringList(prefs->availableDecoders()));
    connect(prefs, &QmlSettings::audioDevicesChanged, this, [this, prefs] {
        d->devices.insert("audioInDevice", QJsonArray::fromStringList(prefs->availableAudioInDevices()));
        d->devices.insert("audioOutDevice", QJsonArray::fromStringList(prefs->availableAudioOutDevices()));
        refresh();
    });
    prefs->refreshAudioDevices();
    connect(backend, &QmlBackend::hostsChanged, this, &TvMenu::refresh);
    connect(backend, &QmlBackend::controllersChanged, this, &TvMenu::refresh);
    connect(backend, &QmlBackend::discoveryEnabledChanged, this, &TvMenu::refresh);
    connect(backend, &QmlBackend::sessionChanged, this, [this](StreamSession *session) {
        if (session) {
            connect(session, &StreamSession::ConnectedChanged, this, &TvMenu::refresh);
            connect(session, &StreamSession::MutedChanged, this, &TvMenu::refresh);
        }
        if (d->picture)
            closePicture();
        refresh();
    });
    for (auto signal : { &QmlBackend::sessionPinDialogRequested, &QmlBackend::sessionStopDialogRequested })
        connect(backend, signal, this, [this] {
            if (d->picture)
                closePicture();
        });
    connect(backend, &QmlBackend::sessionError, this, [this] {
        if (d->picture)
            closePicture();
    });
    connect(backend, &QmlBackend::error, this, [this](const QString& title, const QString& message) {
        if (d->ready && d->visible) {
            const QString json = QString::fromUtf8(
                QJsonDocument(QJsonArray { title, message }).toJson(QJsonDocument::Compact));
            d->view->evaluate("window.tvNotice(..." + json + ")");
        }
    });
}

TvMenu::~TvMenu()
{
    if (d->picture)
        closePicture();
}

void TvMenu::webProcessEnded()
{
    d->ready = false;
    d->maxPanelHeight = 0;
    if (d->picture)
        closePicture();
    d->visible = false;
    showView();
    d->view->load(d->html);
}

bool TvMenu::ready() const { return d->ready; }

bool TvMenu::pictureOpen() const { return d->picture && !d->suspended; }

bool TvMenu::toggle()
{
    if (!d->ready)
        return false;
    if (d->suspended) {
        d->suspended = false;
        emit d->window->picturePanelShown();
        d->window->grabInput();
        if (d->suspendedOriginal) applyPicture(true);
        refresh();
        d->view->evaluate("window.tvRestorePanel()");
    } else if (d->picture) {
        hidePicture(d->shortcutInput);
        d->shortcutInput.clear();
    } else {
        d->saved = d->trial = static_cast<int>(d->window->videoPreset());
        d->savedDetail = d->trialDetail = d->window->pictureDetail();
        d->savedMode = d->trialMode = static_cast<int>(d->window->videoMode());
        d->original = false;
        d->customEdited = false;
        d->savedZoom = d->trialZoom = d->window->zoomFactor();
        d->window->beginPictureTrial();
#ifdef CHIAKI_FRAME_GENERATION
        const auto motion = d->window->frameGenerationState();
        d->savedMotion = d->trialMotion = motion.value("target").toInt();
        d->savedMethod = d->trialMethod = motion.value("method").toInt();
#endif
        d->picture = true;
        d->window->grabInput();
        refresh();
    }
    return true;
}

void TvMenu::applyPicture(bool original)
{
    if (d->original != original)
        d->window->compareSavedPicture(original);
    d->original = original;
    d->window->setZoomFactor(original ? d->savedZoom : d->trialZoom);
    d->window->setVideoPreset(static_cast<QmlMainWindow::VideoPreset>(original ? d->saved : d->trial));
    d->window->setPictureDetail(original ? d->savedDetail : d->trialDetail);
    d->window->setVideoMode(static_cast<QmlMainWindow::VideoMode>(original ? d->savedMode : d->trialMode));
    d->window->requestOverlayUpdate();
}

void TvMenu::hidePicture(const QString &input)
{
    d->view->evaluate("window.tvRememberPanel()");
    d->suspendedOriginal = d->original;
    d->suspended = true;
    applyPicture(false);
    d->window->releaseInput();
    refresh();
    QString hint = tr("Open Picture… in the upper-right corner to return");
    if (input == "keyboard")
        hint = tr("Press %1 to return").arg(QKeySequence(Qt::CTRL | Qt::Key_O).toString(QKeySequence::NativeText));
    else if (input == "directional" && !d->directionalHint.isEmpty())
        hint = d->directionalHint;
    emit d->window->picturePanelHidden(hint);
}

void TvMenu::closePicture(bool keep)
{
    d->window->setPictureLensMode(0);
    d->window->setPictureLensPoint({0.5, 0.5});
    d->window->setPictureSplit(-1);
    if (keep)
        applyPicture(false);
    d->window->endPictureTrial(keep);
    d->customEdited = false;
    if (keep) {
        auto prefs = d->window->getBackend()->qmlSettings();
        prefs->setSZoomFactor(d->trialZoom);
        prefs->setVideoPreset(d->trial);
        prefs->setPictureDetail(d->trialDetail);
    } else {
        applyPicture(true);
    }
    d->picture = false;
    if (!d->suspended) d->window->releaseInput();
    else if (d->ready) d->view->evaluate("window.tvHidden()");
    d->suspended = false;
    refresh();
}

void TvMenu::layout()
{
    const QSize size = d->window->size();
    QRect panel(QPoint(), size);
    const auto form = currentForm(d->root);
    if (d->picture && (form.isEmpty() || form.value("id") == "audioSession")) {
        const int margin = std::min({16, size.width() / 32, size.height() / 32});
        const int width = std::min(d->side ? 386 : 820, size.width() - margin * 2);
        const int cap = std::min(size.height() - margin * 2, d->side ? 460 : std::max(265, size.height() * 2 / 5));
        if (d->maxPanelHeight != cap) {
            d->maxPanelHeight = cap;
            d->view->evaluate(QStringLiteral("document.documentElement.style.setProperty('--dock-height','%1px')").arg(cap));
        }
        const int height = std::min(cap, d->panelHeight);
        const int x = d->side ? size.width() - width - margin : (size.width() - width) / 2;
        panel = QRect(x, size.height() - margin - height, width, height);
    }
    d->view->layout(panel, QRect(size.width() - 128, 7, 116, 26));
}

void TvMenu::refresh()
{
    if (!d->ready)
        return;
    const auto form = currentForm(d->root);
    const bool hasForm = !form.isEmpty() && !(d->suspended && form.value("id") == "audioSession");
    const bool visible = hasForm || pictureOpen()
        || (!d->window->getBackend()->qmlSession() && d->root->property("tvHomeAvailable").toBool());
    const bool wasVisible = d->visible;
    d->visible = visible;
    layout();
    showView();
    if (visible) {
        sendState();
        const bool capture = currentForm(d->root).value("id") == "captureKey";
        if (capture || d->captureKey || !wasVisible)
            d->view->focus(!capture);
        d->captureKey = capture;
    } else if (wasVisible) {
        if (!d->suspended) d->view->evaluate("window.tvHidden()");
        d->view->focus(false);
    }
}

void TvMenu::showView()
{
    const bool playing = d->window->getBackend()->qmlSession() != nullptr;
    d->view->show(d->visible, playing, playing && d->ready && !d->visible && d->cornerAwake);
}

bool TvMenu::eventFilter(QObject* object, QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::TouchBegin:
        d->cornerIdle.start();
        if (!d->cornerAwake) {
            d->cornerAwake = true;
            showView();
        }
        break;
    default:
        break;
    }
    return QObject::eventFilter(object, event);
}

void TvMenu::sendState()
{
    const auto backend = d->window->getBackend();
    auto prefs = backend->qmlSettings();
    QJsonObject values;
    for (auto it = d->schema.begin(); it != d->schema.end(); ++it) {
        const auto value = prefs->property(it.key().toUtf8().constData());
        if (value.isValid())
            values.insert(it.key(), QJsonValue::fromVariant(value));

    }
    QJsonArray hosts;
    const bool privateMode = prefs->streamerMode();
    for (const auto& item : backend->hosts()) {
        const auto h = item.toMap();
        if (!h.value("display").toBool())
            continue;
        const QString id = routeId(h);
        const QString mac = h.value("mac").toString();
        const QString name = h.value("name").toString();
        hosts.append(QJsonObject { { "id", id },
            { "console",
                mac.isEmpty()
                    ? id
                    : QString::fromLatin1(
                          QCryptographicHash::hash(mac.toUtf8(), QCryptographicHash::Sha256).toHex()) },
            { "name", privateMode && name == h.value("address").toString() ? tr("Console") : name },
            { "ps5", QJsonValue::fromVariant(h.value("ps5")) }, { "registered", h.value("registered").toBool() },
            { "route",
                h.value("discovered").toBool()   ? "Local network"
                    : h.value("manual").toBool() ? "Manual connection"
                                                 : "PlayStation Network" },
            { "removable",
                h.value("manual").toBool()
                    || (h.value("discovered").toBool() && !h.value("registered").toBool()) },
            { "state", h.value("state").toString() } });
    }
    auto form = currentForm(d->root);
    if (d->picture && form.value("id") == "audioSession")
        form.clear();
    const auto session = backend->qmlSession();
    const auto source = d->window->sourceVideoSize(),
               output = d->window->size() * d->window->devicePixelRatio();
    QJsonObject state { { "source",
                            QJsonObject { { "width", source.width() }, { "height", source.height() } } },
        { "output", QJsonObject { { "width", output.width() }, { "height", output.height() } } },
        { "customEdited", d->customEdited }, { "trialZoom", d->trialZoom }, { "savedZoom", d->savedZoom },
        { "connected", session && session->GetConnected() },
        { "controller", !backend->qmlControllers().isEmpty() },
        { "pictureShortcut", QKeySequence(Qt::CTRL | Qt::Key_O).toString(QKeySequence::NativeText) },
        { "menuShortcut",
            prefs->streamMenuEnabled() && !backend->qmlControllers().isEmpty()
                ? prefs->stringForStreamMenuShortcut()
                : QString() },
        { "muted", !session || session->GetMuted() },
        { "screen",
            !form.isEmpty()  ? "form"
                : d->picture ? "picture"
                             : "home" },
        { "form", QJsonObject::fromVariantMap(form) }, { "side", d->side }, { "hosts", hosts },
        { "values", values }, { "devices", d->devices }, { "discovery", backend->discoveryEnabled() },
        { "saved", d->saved }, { "trial", d->trial }, { "savedDetail", d->savedDetail },
        { "trialDetail", d->trialDetail }, { "savedMode", d->savedMode }, { "trialMode", d->trialMode },
        { "motionEdited", d->trialMotion != d->savedMotion || d->trialMethod != d->savedMethod }, { "lens", d->window->pictureLensMode() },
        { "split", d->window->pictureSplit() }, { "original", d->original } };
#ifdef CHIAKI_FRAME_GENERATION
    const auto motion = d->window->frameGenerationState();
    if (!motion.isEmpty()) state.insert("motion", motion);
#endif
    const auto rtx = d->window->rtxVideoState();
    if (!rtx.isEmpty()) state.insert("rtxVideo", rtx);
    d->view->evaluate(
        "window.tvUpdate(" + QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)) + ")");
}

bool TvMenu::writeSetting(const QString& key, const QJsonValue& value)
{
    const auto rule = d->schema.value(key).toObject();
    auto prefs = d->window->getBackend()->qmlSettings();
    if (rule.isEmpty() || !prefs->property(key.toUtf8().constData()).isValid())
        return false;
    if (rule.contains("toggle")) {
        if (!value.isBool())
            return false;
    } else if (rule.contains("devices")) {
        const auto options = d->devices.value(key).toArray();
        if (!value.isString() || (!value.toString().isEmpty() && !options.contains(value)))
            return false;
    } else if (rule.contains("options")) {
        bool valid = false;
        for (auto option : rule.value("options").toArray())
            valid |= value == option.toObject().value("value");
        if (!valid || (key.startsWith("codec") && prefs->rendererBackend() == 1 && value.toInt() == 2))
            return false;
    } else {
        if (!value.isDouble() || value.toDouble() < rule["min"].toDouble()
            || value.toDouble() > rule["max"].toDouble())
            return false;
        double steps = (value.toDouble() - rule["min"].toDouble()) / rule["step"].toDouble();
        if (std::abs(steps - std::round(steps)) > 0.0001)
            return false;
    }
    if (!prefs->setProperty(key.toUtf8().constData(), value.toVariant()))
        return false;
    if (key == "pictureDetail")
        d->window->setPictureDetail(value.toInt());
    if (key == "videoPreset")
        d->window->setVideoPreset(static_cast<QmlMainWindow::VideoPreset>(value.toInt()));
    if (key.startsWith("resolution"))
        prefs->setProperty(("bitrate" + key.mid(10)).toUtf8().constData(), 0);
    return true;
}

void TvMenu::receive(const QJsonObject& m)
{
    const auto action = m["action"].toString();
    if (action == "ready") {
        d->ready = true;
        refresh();
        return;
    }
    if (!d->visible)
        return;
    const auto backend = d->window->getBackend();
    auto form = currentForm(d->root);
    if (d->picture && form.value("id") == "audioSession")
        form.clear();
    if (!form.isEmpty()) {
        const auto buttons = form.value("actions").toList();
        const bool allowed = std::any_of(buttons.cbegin(), buttons.cend(),
            [&](const QVariant& b) { return b.toMap().value("id").toString() == m["button"].toString(); });
        if (action == "form" && allowed && form.value("id").toString() == m["id"].toString())
            QMetaObject::invokeMethod(d->root, "tvSubmit", Q_ARG(QVariant, m["id"].toVariant()),
                Q_ARG(QVariant, m["button"].toVariant()),
                Q_ARG(QVariant, m["fields"].toObject().toVariantMap()));
        return;
    }
    if (action == "rtxVideo") {
        d->window->setRtxVideoQuality(m["value"].toInt());
        return;
    }
#ifdef CHIAKI_FRAME_GENERATION
    if (action == "frameGeneration" || action == "frameMethod") {
        if (d->picture) applyPicture(false);
        const int value = m["value"].toInt(-1);
        if (action == "frameMethod")
            d->window->setFrameGenerationMethod(value);
        else
            d->window->setFrameGenerationTarget(value);
        if (d->picture) {
            const auto motion = d->window->frameGenerationState();
            d->trialMotion = motion.value("target").toInt();
            d->trialMethod = motion.value("method").toInt();
            refresh();
        }
        return;
    }
#endif
    if (d->picture) {
        if (action == "split") {
            const int value = m["value"].toInt(-2);
            if (value < -1 || value > 100) return;
            if (value >= 0 && d->original) {
                applyPicture(false);
                refresh();
            }
            if (value < 0) d->window->setPictureLensMode(0);
            d->window->setPictureSplit(value);
            return;
        }
        if (action == "hide") {
            hidePicture(m["input"].toString());
            return;
        }
        if (action == "lens" && d->window->pictureSplit() >= 0) {
            d->window->setPictureLensMode(m["value"].toInt());
            return;
        }
        if (action == "moveLens" && d->window->pictureLensMode() && d->window->pictureSplit() >= 0) {
            auto delta = QPointF(qBound(-1, m["x"].toInt(), 1), qBound(-1, m["y"].toInt(), 1));
            d->window->setPictureLensPoint(d->window->pictureLensPoint() + delta * 0.025);
            return;
        }
        if (action == "height") {
            d->panelHeight = qBound(100, m["value"].toInt(240), 5000);
            layout();
            return;
        }
        if (action == "resume") {
            closePicture();
            return;
        }
        if (action == "trial" || action == "mode") {
            const int value = m["value"].toInt(-1);
            if (value < 0 || value > (action == "trial" ? 5 : 2))
                return;
            (action == "trial" ? d->trial : d->trialMode) = value;
            applyPicture(false);
        } else if (action == "detail") {
            const int value = m["value"].toInt(-1);
            if (value < 0 || value > 100)
                return;
            d->trialDetail = value;
            applyPicture(false);
        } else if (action == "zoom") {
            const double value = m["value"].toDouble(-2);
            if (value < -1 || value > 4)
                return;
            d->trialMode = int(QmlMainWindow::VideoMode::Zoom);
            d->trialZoom = value;
            applyPicture(false);
        } else if (action == "customSetting") {
            const auto key = m["key"].toString();
            if (d->schema.value(key).toObject().value("group") != "Advanced picture")
                return;
            applyPicture(false);
            if (!writeSetting(key, m["value"]))
                return;
            d->customEdited = true;
            if (key.startsWith("placebo"))
                d->trial = int(QmlMainWindow::VideoPreset::Custom);
            applyPicture(false);
        } else if (action == "playSetting") {
            const auto key = m["key"].toString();
            if (key == "audioVolume" || key == "showStreamStats")
                writeSetting(key, m["value"]);
        } else if (action == "mic") {
            if (backend->qmlSession() && backend->qmlSession()->GetConnected())
                backend->qmlSession()->ToggleMute();
        } else if (action == "consoleHome") {
            if (backend->qmlSession() && backend->qmlSession()->GetConnected())
                backend->sessionGoHome();
        } else if (action == "compare") {
            d->window->setPictureLensMode(0);
            d->window->setPictureSplit(-1);
            applyPicture(!d->original);
        } else if (action == "undo") {
            d->window->endPictureTrial(false);
            d->window->beginPictureTrial();
            d->customEdited = false;
            d->trialMotion = d->savedMotion;
            d->trialMethod = d->savedMethod;
            d->trialZoom = d->savedZoom;
            d->trialDetail = d->savedDetail;
            d->trial = d->saved;
            d->trialMode = d->savedMode;
            applyPicture(false);
        } else if (action == "keep") {
            closePicture(true);
            return;
        } else if (action == "disconnect") {
            closePicture();
            backend->closeRequested();
            return;
        }
    } else if (action == "sample" && !backend->qmlSession()) {
        // Load the animation on demand, outside WebEngine's setHtml URL size limit.
        const auto data = resource(":/tv/assets/sample.webp").toBase64();
        d->view->evaluate(QStringLiteral("window.tvSample('data:image/webp;base64,%1')").arg(QString::fromLatin1(data)));
        return;
    } else if (action == "setting")
        writeSetting(m["key"].toString(), m["value"]);
    else if (action == "discovery")
        backend->setDiscoveryEnabled(!backend->discoveryEnabled());
    else if (action == "quit")
        QMetaObject::invokeMethod(d->root, "confirmQuit");
    else if (action == "connect" || action == "wake" || action == "pin" || action == "remove") {
        const auto hosts = backend->hosts();
        for (int i = 0; i < hosts.size(); ++i) {
            const auto h = hosts[i].toMap();
            if (!h.value("display").toBool() || routeId(h) != m["id"].toString())
                continue;
            const QString name = h.value("discovered").toBool() ? h.value("name").toString() : QString();
            if (action == "connect")
                backend->connectToHost(i, name);
            else if (action == "wake")
                backend->wakeUpHost(i, name);
            else if (action == "pin")
                QMetaObject::invokeMethod(d->root, "showConsolePinDialog", Q_ARG(QVariant, i));
            else if (h.value("manual").toBool()
                || (h.value("discovered").toBool() && !h.value("registered").toBool()))
                QMetaObject::invokeMethod(d->root, "confirmRouteRemoval", Q_ARG(QVariant, routeId(h)),
                    Q_ARG(QVariant, h.value("manual")),
                    Q_ARG(QVariant,
                        backend->qmlSettings()->streamerMode() ? QString() : h.value("name").toString()));
            break;
        }
    } else if (action == "native") {
        const auto page = m["page"].toString();
        if (page == "add")
            QMetaObject::invokeMethod(d->root, "showManualHostDialog");
        else if (page == "profiles")
            QMetaObject::invokeMethod(d->root, "showProfileDialog");
        else if (page == "keys" || page == "controllers" || page == "consoles" || page == "config")
            QMetaObject::invokeMethod(d->root, "showSettingsDialog", Q_ARG(QVariant, page));
    }
    if (action == "layout") {
        d->side = !d->side;
        QSettings().setValue("tvMenu/sidePanel", d->side);
    }
    refresh();
}

void TvMenu::removeRoute(const QString& id)
{
    auto backend = d->window->getBackend();
    const auto hosts = backend->hosts();
    for (int i = 0; i < hosts.size(); ++i) {
        const auto host = hosts[i].toMap();
        if (routeId(host) != id)
            continue;
        if (host.value("manual").toBool())
            backend->deleteHost(i);
        else if (host.value("discovered").toBool() && !host.value("registered").toBool())
            backend->hideHost(host.value("mac").toString(), host.value("name").toString());
        return;
    }
}

bool TvMenu::handleKey(QKeyEvent* key)
{
    if (!d->ready || !d->visible)
        return false;
    if (d->captureKey) {
        if (key->type() == QEvent::KeyPress && !key->isAutoRepeat()) {
            const bool cancel = key->key() == Qt::Key_Escape || key->key() == Qt::Key_Back;
            QMetaObject::invokeMethod(d->root, "tvSubmit", Q_ARG(QVariant, QStringLiteral("captureKey")),
                Q_ARG(QVariant, cancel ? QStringLiteral("back") : QStringLiteral("assign")),
                Q_ARG(QVariant, (QVariantMap { { "qtKey", key->key() } })));
        }
        return true;
    }
    const bool controller = dynamic_cast<const ControllerKeyEvent *>(key);
    if (controller) {
        const auto *prefs = d->window->getBackend()->qmlSettings();
        d->directionalHint = prefs->streamMenuEnabled()
            ? tr("Press %1 to return").arg(prefs->stringForStreamMenuShortcut())
            : tr("Open Picture… to return");
    } else if (key->key() == Qt::Key_Select || key->key() == Qt::Key_Back) {
        d->directionalHint = tr("Press Back on your remote to return");
    } else if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
        d->directionalHint = tr("Press %1 to return").arg(QKeySequence(Qt::CTRL | Qt::Key_O).toString(QKeySequence::NativeText));
    }
    if (key->key() == Qt::Key_O && key->modifiers().testFlag(Qt::ControlModifier))
        d->shortcutInput = controller ? QStringLiteral("directional") : QStringLiteral("keyboard");
    QString name;
    switch (key->key()) {
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
        if (!controller || !d->window->livePictureMovement()) return false;
        name = key->key() == Qt::Key_PageUp ? "PreviousSetting" : "NextSetting";
        break;
    case Qt::Key_Left:
        name = "ArrowLeft";
        break;
    case Qt::Key_Right:
        name = "ArrowRight";
        break;
    case Qt::Key_Up:
        name = "ArrowUp";
        break;
    case Qt::Key_Down:
        name = "ArrowDown";
        break;
    case Qt::Key_Select:
    case Qt::Key_Enter:
    case Qt::Key_Return:
        name = "Enter";
        break;
    case Qt::Key_Back:
    case Qt::Key_Escape:
        name = "Escape";
        break;
    case Qt::Key_Menu:
        name = "Menu";
        break;
    default:
        return false;
    }
    if (key->modifiers() & ~Qt::KeypadModifier)
        return false;
    if (key->type() == QEvent::KeyPress && (!key->isAutoRepeat() || name.startsWith("Arrow")))
        d->view->evaluate("window.tvNavigate('" + name + "')");
    return true;
}
