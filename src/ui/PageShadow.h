// E6 (DE 16/12 muc 1): drop-shadow ring of a page. Shared by the per-frame draw and the cached image so a parity test
// can compare both paths. The ring lies outside the page rect; the page itself stays transparent in the image.
#pragma once
#include <QColor>
#include <QImage>
#include <QPainter>
#include <QRegion>
#include <QSize>
#include <QVector>

namespace tr::ui {

// Ring rectangles for a page of cw x ch, relative to the page's top-left corner. Depends only on the size, so the
// last size is kept: pages of equal size (the usual case) reuse the list instead of rebuilding the QRegion subtractions.
inline const QVector<QRect>& pageShadowRingRects(int cw, int ch) {
    static QSize lastSize;
    static QVector<QRect> rects;
    if (lastSize != QSize(cw, ch) || rects.isEmpty()) {
        lastSize = QSize(cw, ch);
        rects.clear();
        const QRect pageRect(0, 0, cw, ch);
        for (int li = 1; li <= 8; ++li) {
            const QRect layer(-li + 1, -li + 5, cw + 2 * li - 2, ch + 2 * li - 2);
            const QRegion ring = QRegion(layer).subtracted(QRegion(pageRect));
            for (const QRect& rr : ring)
                rects.append(rr);
        }
    }
    return rects;
}

// Direct per-frame draw at viewport (vx,vy). Same rectangles and colour, in the same order, as the original loop.
inline void drawPageShadowDirect(QPainter& p, int vx, int vy, int cw, int ch, bool dark) {
    const QColor shadowCol = dark ? QColor(0, 0, 0, 34) : QColor(15, 30, 60, 12);  // bb-ok: mau du lieu/overlay/test
    for (const QRect& rr : pageShadowRingRects(cw, ch))
        p.fillRect(rr.translated(vx, vy), shadowCol);
}

// The same rings composed once into a transparent image. Image pixel (0,0) is viewport (vx-kPageShadowMargin, vy-kPageShadowMargin).
inline constexpr int kPageShadowMargin = 10;
inline QImage pageShadowImage(int cw, int ch, bool dark) {
    QImage img(cw + 2 * kPageShadowMargin + 4, ch + 2 * kPageShadowMargin + 4, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter sp(&img);
    drawPageShadowDirect(sp, kPageShadowMargin, kPageShadowMargin, cw, ch, dark);
    return img;
}

}  // namespace tr::ui
