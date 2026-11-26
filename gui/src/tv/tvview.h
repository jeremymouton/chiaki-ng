#pragma once

#include <QRect>
#include <QString>
#include <memory>

class QmlMainWindow;
class TvMenu;

// A native child surface. Video stays on the libplacebo swapchain.
class TvView {
public:
    virtual ~TvView() = default;
    static std::unique_ptr<TvView> create(QmlMainWindow* window, TvMenu* menu);
    virtual void load(const QString& html) = 0;
    virtual void evaluate(const QString& script) = 0;
    virtual void layout(const QRect& panel, const QRect& corner) = 0;
    virtual void show(bool visible, bool playing, bool corner) = 0;
    virtual bool cornerHovered() const = 0;
    virtual void focus(bool web) = 0;
};
