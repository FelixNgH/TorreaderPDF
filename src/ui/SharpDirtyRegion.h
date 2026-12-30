#pragma once

#include <QImage>
#include <QPainter>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QtMath>

namespace tr::ui {
// BETA-84: dan dung mot mieng anh da ve lai (patch) vao anh net dang giu (sharp),
// ghi de dung cac pixel trong patchRect, khong dong vao pixel ngoai. Patch phai nam
// trong sharpRect va co kich thuoc dung patchRect. Tra false neu khong hop le (khong doi gi).
inline bool pasteSharpPatch(QImage& sharp, const QRect& sharpRect, const QImage& patch, const QRect& patchRect) {
    if (sharp.isNull() || patch.isNull() || patchRect.isEmpty()) return false;
    if (sharp.size() != sharpRect.size() || patch.size() != patchRect.size()) return false;
    if (!sharpRect.contains(patchRect)) return false;
    QPainter p(&sharp);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.drawImage(patchRect.topLeft() - sharpRect.topLeft(), patch);
    p.end();
    return true;
}

// DE 25/12 20h44 (C): dai LON NHAT cua vung `want` nam ngoai `have` (toi da 4 dai: tren, duoi, trai, phai).
// Tra rong neu `want` khong cat `have` hoac khong con phan nao thieu. Chi tra MOT dai de moi lan chi co mot
// yeu cau bay trong renderer (yeu cau moi cung trang/ti le se huy yeu cau cu neu khong nam trong nhau).
inline QRect largestMissingStrip(const QRect& have, const QRect& want) {
    if (have.isEmpty() || want.isEmpty() || !have.intersects(want)) return {};
    const QRect in = have.intersected(want);
    const QRect cands[4] = {
        QRect(want.left(), want.top(), want.width(), in.top() - want.top()),
        QRect(want.left(), in.bottom() + 1, want.width(), want.bottom() - in.bottom()),
        QRect(want.left(), in.top(), in.left() - want.left(), in.height()),
        QRect(in.right() + 1, in.top(), want.right() - in.right(), in.height()),
    };
    QRect best;
    for (const QRect& c : cands)
        if (!c.isEmpty() && (best.isEmpty() || c.width() * c.height() > best.width() * best.height())) best = c;
    return best;
}

// DE 25/12 20h44 (C): hop cua `have` va dai `strip` (disjoint) la mot hinh chu nhat khong khe ⇒ tra true.
// Chi khi do moi dan dai vao lop net cu duoc; neu khong thi phai ve lai ca vung (khong dan de khoang trong).
inline bool stripUnionExact(const QRect& have, const QRect& strip) {
    if (have.isEmpty() || strip.isEmpty() || have.intersects(strip)) return false;
    const QRect u = have.united(strip);
    return u.width() * u.height() == have.width() * have.height() + strip.width() * strip.height();
}

// BETA-87: doi bbox PDF (pt, goc duoi-trai, y huong len) sang pixel anh trang (goc tren-trai,
// y huong xuong) o do phan giai scale (px/pt). Ket qua da cat theo kich thuoc trang.
inline QRect pdfBoundsToPixels(const QRectF& boundsPt, double pageHeightPt, double scale, const QSize& pagePixels) {
    if (boundsPt.isEmpty() || !(scale > 0) || !(pageHeightPt > 0) || pagePixels.isEmpty()) return {};
    const double left = boundsPt.left() * scale;
    const double right = boundsPt.right() * scale;
    const double top = (pageHeightPt - boundsPt.top()) * scale;
    const double bottom = (pageHeightPt - boundsPt.bottom()) * scale;
    const int l = int(qFloor(qMin(left, right)));
    const int t = int(qFloor(qMin(top, bottom)));
    const int r = int(qCeil(qMax(left, right)));
    const int b = int(qCeil(qMax(top, bottom)));
    return QRect(l, t, r - l, b - t).intersected(QRect(QPoint(0, 0), pagePixels));
}

// DE 24/12 13h25 muc 4: bbox HIEN THI (pt, goc tren-trai, y xuong — sau pdfToDisplay) ⇒ pixel anh trang.
// Chi nhan ti le trang (pagePixels / pageSizePt), dung cung phep voi contentEditTransform; khong phu thuoc goc trang.
inline QRect displayBoundsToPixels(const QRectF& displayPt, const QSizeF& pageSizePt, const QSize& pagePixels) {
    if (displayPt.isEmpty() || !(pageSizePt.width() > 0) || !(pageSizePt.height() > 0) || pagePixels.isEmpty()) return {};
    const double sx = pagePixels.width() / pageSizePt.width();
    const double sy = pagePixels.height() / pageSizePt.height();
    const int l = int(qFloor(displayPt.left() * sx));
    const int t = int(qFloor(displayPt.top() * sy));
    const int r = int(qCeil(displayPt.right() * sx));
    const int b = int(qCeil(displayPt.bottom() * sy));
    return QRect(l, t, r - l, b - t).intersected(QRect(QPoint(0, 0), pagePixels));
}

// BETA-83: vung bam can ve lai sau mot lan sua = bbox doi tuong (pt) + le net,
// quy ve pixel o do phan giai dang xem, ep vao luoi pixel ngoai cung va cat theo trang.
inline QRect dirtyPixelRect(const QRectF& boundsPt, double scale, double marginPt, const QSize& pagePixels) {
    if (boundsPt.isEmpty() || !(scale > 0) || marginPt < 0 || pagePixels.isEmpty()) return {};
    const QRectF grown = boundsPt.adjusted(-marginPt, -marginPt, marginPt, marginPt);
    const int left = int(qFloor(grown.left() * scale));
    const int top = int(qFloor(grown.top() * scale));
    const int right = int(qCeil(grown.right() * scale));
    const int bottom = int(qCeil(grown.bottom() * scale));
    return QRect(left, top, right - left, bottom - top).intersected(QRect(QPoint(0, 0), pagePixels));
}
}
