#include "quickoverlay.h"
#include <QGuiApplication>
#include <QQuickRenderControl>
#include <QQuickWindow>

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    QQuickRenderControl control;
    QQuickWindow window(&control);
    auto* root = window.contentItem();
    QQuickItem stream(root), group(&stream), indicator(&group), popup(root);
    indicator.setFlag(QQuickItem::ItemHasContents);
    popup.setFlag(QQuickItem::ItemHasContents);
    popup.setVisible(false);
    if (!quickOverlayHasContent(root))
        return 1;
    group.setOpacity(0);
    if (quickOverlayHasContent(root))
        return 2;
    group.setOpacity(0.001);
    if (!quickOverlayHasContent(root))
        return 3;
    stream.setVisible(false);
    if (quickOverlayHasContent(root))
        return 4;
    popup.setVisible(true);
    if (!quickOverlayHasContent(root))
        return 5;
    popup.setVisible(false);
    indicator.setVisible(false);
    stream.setVisible(true);
    return quickOverlayHasContent(root) ? 6 : 0;
}
