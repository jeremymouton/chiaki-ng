#include "tvview.h"
#include "tvmenu.h"
#include "qmlmainwindow.h"

#include <QFile>
#include <QJsonDocument>
#include <QKeySequence>
#include <QPainterPath>
#include <QPushButton>
#include <QWebChannel>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineSettings>
#include <QWebEngineView>
#include <functional>

namespace {
class MenuChannel final : public QObject {
    Q_OBJECT
public:
    explicit MenuChannel(TvMenu* menu, QObject* parent)
        : QObject(parent)
        , menu(menu)
    {
    }
public slots:
    void post(const QString& json)
    {
        if (json.size() <= 16384)
            menu->receive(QJsonDocument::fromJson(json.toUtf8()).object());
    }

private:
    TvMenu* menu;
};

class MenuPage final : public QWebEnginePage {
public:
    using QWebEnginePage::QWebEnginePage;
    void loadMenu(const QString& html)
    {
        loadingMenu = true;
        setHtml(html);
    }

private:
    bool loadingMenu = false;

protected:
    bool acceptNavigationRequest(const QUrl& url, NavigationType, bool mainFrame) override
    {
        // setHtml() installs the bundled page using a data URL.
        if (!loadingMenu || !mainFrame || url.scheme() != QStringLiteral("data"))
            return false;
        loadingMenu = false;
        return true;
    }
    QWebEnginePage* createWindow(WebWindowType) override { return nullptr; }
};

class EventHook final : public QObject {
public:
    explicit EventHook(std::function<bool(QObject*, QEvent*)> hook)
        : hook(std::move(hook))
    {
    }
    bool eventFilter(QObject* object, QEvent* event) override { return hook(object, event); }

private:
    std::function<bool(QObject*, QEvent*)> hook;
};

class QtTvView final : public TvView {
    QmlMainWindow* window;
    // A Vulkan swapchain on Windows is drawn over the main window's child windows, so there the
    // menu and its corner button are owned windows that follow the main window instead.
    const bool floating;
    QWebEngineProfile profile;
    QWebEngineView view;
    QPushButton corner;
    MenuPage* page;
    QRect panelRect;
    QRect cornerRect;
    bool menuShown = false;
    bool cornerShown = false;
    EventHook hook { [this](QObject* object, QEvent* event) {
        // On Windows the view's native window is recreated as a top-level window when the page
        // first renders, which detaches it from the main window.
        if (event->type() == QEvent::WinIdChange)
            attach(*static_cast<QWidget*>(object));
        // Windows closing the menu window (End task, its window menu) closes the app instead;
        // Qt's own closes while quitting go through.
        if (event->type() == QEvent::Close && floating && event->spontaneous()) {
            event->ignore();
            QMetaObject::invokeMethod(window, &QWindow::close, Qt::QueuedConnection);
            return true;
        }
        return false;
    } };

    void attach(QWidget& widget)
    {
        widget.setWindowFlag(Qt::FramelessWindowHint);
        widget.setAttribute(Qt::WA_NativeWindow);
        widget.winId();
        if (floating)
            widget.windowHandle()->setTransientParent(window);
        else
            widget.windowHandle()->setParent(window);
    }
    void place()
    {
        const QPoint origin = floating ? window->mapToGlobal(QPoint()) : QPoint();
        view.setGeometry(panelRect.translated(origin));
        corner.setGeometry(cornerRect.translated(origin));
    }
    void applyVisibility()
    {
        // Showing the menu again after the main window closes cancels or vetoes Qt's quit.
        const bool host = window->isVisible();
        view.setVisible(menuShown && host);
        corner.setVisible(cornerShown && host);
    }

public:
    QtTvView(QmlMainWindow* window, TvMenu* owner)
        : window(window)
#ifdef Q_OS_WIN
        , floating(window->surfaceType() == QSurface::VulkanSurface)
#else
        , floating(false)
#endif
    {
        if (floating) {
            view.setWindowFlags(Qt::Tool);
            corner.setWindowFlags(Qt::Tool | Qt::WindowDoesNotAcceptFocus);
            view.setAttribute(Qt::WA_ShowWithoutActivating);
            corner.setAttribute(Qt::WA_ShowWithoutActivating);
            QObject::connect(window, &QWindow::xChanged, &view, [this] { place(); });
            QObject::connect(window, &QWindow::yChanged, &view, [this] { place(); });
        }
        QObject::connect(window, &QWindow::visibleChanged, &view, [this] { applyVisibility(); });
        page = new MenuPage(&profile, &view);
        view.setPage(page);
        view.setContextMenuPolicy(Qt::NoContextMenu);
        page->setBackgroundColor(QColor("#0d0e17"));
        page->settings()->setAttribute(QWebEngineSettings::LocalContentCanAccessFileUrls, false);
        page->settings()->setAttribute(QWebEngineSettings::LocalContentCanAccessRemoteUrls, false);
        page->settings()->setAttribute(QWebEngineSettings::JavascriptCanOpenWindows, false);
        auto channel = new QWebChannel(page);
        channel->registerObject("chiaki", new MenuChannel(owner, channel));
        page->setWebChannel(channel);
        QObject::connect(
            page, &QWebEnginePage::renderProcessTerminated, owner, [owner] { owner->webProcessEnded(); },
            Qt::QueuedConnection);
        QObject::connect(&corner, &QPushButton::clicked, window, &QmlMainWindow::togglePictureMenu);
        const QString shortcut = QKeySequence(Qt::CTRL | Qt::Key_O).toString(QKeySequence::NativeText);
        corner.setText(QObject::tr("Live picture  %1").arg(shortcut));
        corner.setAccessibleName(QObject::tr("Open live picture settings"));
        corner.setToolTip(QObject::tr("Open live picture settings (%1)").arg(shortcut));
        corner.setStyleSheet("QPushButton { background: #1a1b29; color: #f6f6fc; border: 1px solid #45475b; "
                             "border-radius: 5px; } "
                             "QPushButton:hover { background: #e9eaff; color: #151526; }");
        attach(view);
        attach(corner);
        view.installEventFilter(&hook);
        corner.installEventFilter(&hook);
    }
    void load(const QString& html) override
    {
        QFile channelScript(":/qtwebchannel/qwebchannel.js");
        if (!channelScript.open(QIODevice::ReadOnly)) {
            qWarning("Failed to load Qt WebChannel client");
            return;
        }
        QString local = html;
        local.replace("/* WEBCHANNEL */", QString::fromUtf8(channelScript.readAll()));
        page->loadMenu(local);
    }
    void evaluate(const QString& script) override { page->runJavaScript(script); }
    void layout(const QRect& panel, const QRect& cornerArea) override
    {
        panelRect = panel;
        cornerRect = cornerArea;
        place();
        if (panel.x() > 0 && panel.y() > 0) {
            QPainterPath shape;
            shape.addRoundedRect(QRectF(view.rect()), 16, 16);
            view.setMask(QRegion(shape.toFillPolygon().toPolygon()));
        } else if (!view.mask().isEmpty()) {
            view.clearMask();
        }
    }
    void show(bool visible, bool playing) override
    {
        menuShown = visible;
        cornerShown = playing && !visible;
        applyVisibility();
    }
    void focus(bool web) override
    {
        if (web) {
            view.setFocus(Qt::OtherFocusReason);
            view.windowHandle()->requestActivate();
        } else {
            view.clearFocus();
            window->requestActivate();
        }
    }
};
}

std::unique_ptr<TvView> TvView::create(QmlMainWindow* window, TvMenu* menu)
{
    return std::make_unique<QtTvView>(window, menu);
}

#include "qtview.moc"
