#pragma once
#include <QPoint>
#include <QRect>
#include <QSize>

namespace tr::ui {
// E6 (DE 16/12 muc 2 / UI): viewport rectangle covered by a page-pixel patch. Canvas = page origin + patch;
// viewport = canvas - scroll; grown by margin, clipped to the viewport. Empty when nothing is visible.
inline QRect viewportPatchRect(const QRect& pagePatch,const QPoint& pageOriginCanvas,const QPoint& scroll,
    const QSize& viewport,int margin) {
    if(pagePatch.isEmpty() || viewport.isEmpty())return {};
    const QRect onViewport=pagePatch.translated(pageOriginCanvas-scroll).adjusted(-margin,-margin,margin,margin);
    return onViewport.intersected(QRect(QPoint(0,0),viewport));
}
}
