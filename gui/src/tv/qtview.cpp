#include "tvview.h"
#include "tvmenu.h"
#include "qmlmainwindow.h"

#include <QCursor>
#include <QFile>
#include <QJsonDocument>
#include <QKeySequence>
#include <QPainter>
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

QIcon tuneIcon()
{
    QPixmap pixmap(32, 32);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(246, 246, 252, 200), 1.6, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(2, 4), QPointF(9, 4));
    painter.drawLine(QPointF(13, 4), QPointF(14, 4));
    painter.drawLine(QPointF(2, 12), QPointF(3, 12));
    painter.drawLine(QPointF(7, 12), QPointF(14, 12));
    painter.drawEllipse(QPointF(11, 4), 1.8, 1.8);
    painter.drawEllipse(QPointF(5, 12), 1.8, 1.8);
    return QIcon(pixmap);
}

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
    // menu is an owned window that follows the main window instead. The corner button always is:
    // gamescope flips the video straight to the screen while no child window covers it, and draws
    // only override-redirect windows over it, like the stats overlay.
    const bool floating;
    // gamescope checks for covering child windows only when the video swapchain is created.
    const bool gamescope = qEnvironmentVariable("XDG_CURRENT_DESKTOP") == "gamescope";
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
        if (event->type() == QEvent::Close && floats(object) && event->spontaneous()) {
            event->ignore();
            QMetaObject::invokeMethod(window, &QWindow::close, Qt::QueuedConnection);
            return true;
        }
        return false;
    } };

    bool floats(const QObject* widget) const { return widget == &corner || floating; }
    void attach(QWidget& widget)
    {
        widget.setWindowFlag(Qt::FramelessWindowHint);
        widget.setAttribute(Qt::WA_NativeWindow);
        widget.winId();
        if (floats(&widget))
            widget.windowHandle()->setTransientParent(window);
        else
            widget.windowHandle()->setParent(window);
    }
    void place()
    {
        const QPoint origin = window->mapToGlobal(QPoint());
        view.setGeometry(floating ? panelRect.translated(origin) : panelRect);
        corner.setGeometry(cornerRect.translated(origin));
    }
    void applyVisibility()
    {
        // Showing the menu again after the main window closes cancels or vetoes Qt's quit.
        const bool host = window->isVisible();
        const bool viewWasVisible = view.isVisible();
        view.setVisible(menuShown && host);
        corner.setVisible(cornerShown && host);
        if (gamescope && view.isVisible() != viewWasVisible)
            window->recreateSwapchain();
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
            view.setAttribute(Qt::WA_ShowWithoutActivating);
        }
#ifdef Q_OS_WIN
        corner.setWindowFlags(Qt::Tool | Qt::WindowDoesNotAcceptFocus);
#else
        corner.setWindowFlags(Qt::ToolTip | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
#endif
        corner.setAttribute(Qt::WA_ShowWithoutActivating);
        corner.setAttribute(Qt::WA_TranslucentBackground);
        QObject::connect(window, &QWindow::xChanged, &view, [this] { place(); });
        QObject::connect(window, &QWindow::yChanged, &view, [this] { place(); });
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
        corner.setText(QObject::tr("Live picture"));
        corner.setIcon(tuneIcon());
        corner.setIconSize(QSize(13, 13));
        corner.setAccessibleName(QObject::tr("Open live picture settings"));
        corner.setToolTip(QObject::tr("Open live picture settings (%1)").arg(shortcut));
        corner.setStyleSheet("QPushButton { background: rgba(13, 14, 23, 128); color: rgba(246, 246, 252, 200); "
                             "border: 1px solid rgba(255, 255, 255, 31); border-radius: 13px; padding: 0 10px; "
                             "font-size: 12px; font-weight: 500; } "
                             "QPushButton:hover { background: rgba(26, 27, 41, 220); color: #f6f6fc; }");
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
    void show(bool visible, bool, bool cornerVisible) override
    {
        menuShown = visible;
        cornerShown = cornerVisible;
        applyVisibility();
    }
    bool cornerHovered() const override
    {
        return corner.isVisible() && corner.rect().contains(corner.mapFromGlobal(QCursor::pos()));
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
