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

class WinIdWatcher final : public QObject {
public:
    explicit WinIdWatcher(std::function<void()> changed)
        : changed(std::move(changed))
    {
    }
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::WinIdChange)
            changed();
        return false;
    }

private:
    std::function<void()> changed;
};

class QtTvView final : public TvView {
    QmlMainWindow* window;
    QWebEngineProfile profile;
    QWebEngineView view;
    QPushButton corner;
    MenuPage* page;
    // On Windows the view's native window is recreated as a top-level window when the page
    // first renders, which detaches it from the main window.
    WinIdWatcher reattach { [this] { attach(view); } };

    void attach(QWidget& widget)
    {
        widget.setWindowFlag(Qt::FramelessWindowHint);
        widget.setAttribute(Qt::WA_NativeWindow);
        widget.winId();
        widget.windowHandle()->setParent(window);
    }

public:
    QtTvView(QmlMainWindow* window, TvMenu* owner)
        : window(window)
    {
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
        view.installEventFilter(&reattach);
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
    void layout(const QRect& panel, const QRect& cornerRect) override
    {
        view.setGeometry(panel);
        if (panel.x() > 0 && panel.y() > 0) {
            QPainterPath shape;
            shape.addRoundedRect(QRectF(view.rect()), 16, 16);
            view.setMask(QRegion(shape.toFillPolygon().toPolygon()));
        } else if (!view.mask().isEmpty()) {
            view.clearMask();
        }
        corner.setGeometry(cornerRect);
    }
    void show(bool visible, bool playing) override
    {
        view.setVisible(visible);
        corner.setVisible(playing && !visible);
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
