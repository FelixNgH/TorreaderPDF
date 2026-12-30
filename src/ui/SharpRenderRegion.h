#pragma once

#include <QRect>
#include <QSize>

namespace tr::ui {
inline QRect sharpRenderRegion(const QRect& visible, const QSize& pagePixels) {
    const auto clipped=visible.intersected(QRect(QPoint(0,0),pagePixels));
    if(clipped.isEmpty())return {};
    // PDFium rounds transformed path coordinates relative to the bitmap origin.
    // Use the same grid in both views so changing views keeps overlap pixels exact.
    constexpr int grid=256;
    const int left=(clipped.x()/grid)*grid;
    const int top=(clipped.y()/grid)*grid;
    const int right=qMin(((clipped.x()+clipped.width()+grid-1)/grid)*grid,pagePixels.width());
    const int bottom=qMin(((clipped.y()+clipped.height()+grid-1)/grid)*grid,pagePixels.height());
    return QRect(left,top,right-left,bottom-top);
}
}
