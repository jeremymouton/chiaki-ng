#pragma once
#include <QQuickItem>

// Check the entire window, including popups outside the stream view. Keep
// drawing even at the last fraction of a fade, and for custom painted items.
inline bool quickOverlayHasContent(const QQuickItem* item)
{
    if (!item->isVisible() || item->opacity() == 0)
        return false;
    if (item->flags().testFlag(QQuickItem::ItemHasContents))
        return true;
    for (auto* child : item->childItems())
        if (quickOverlayHasContent(child))
            return true;
    return false;
}
