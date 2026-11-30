#pragma once
// Chon markup bang khung (lead 02/11): logic THUAN, khong phu thuoc UI — de test (--marquee-selftest).
#include <QList>
#include <QRectF>

namespace Marquee {
enum Mods { Add = 1, Inside = 2 };   // Ctrl = cong them, Shift = chi markup nam tron trong khung

// shortcut: giao theo HOP BAO (bbox) — duong cheo/ink thua mep khung van trung; doi sang giao theo net khi owner kho chiu.
inline bool hits(const QRectF& item, const QRectF& boxIn, bool fullyInside) {
    const QRectF r = item.normalized(), b = boxIn.normalized();
    if (fullyInside)
        return r.left() >= b.left() - 0.5 && r.right() <= b.right() + 0.5
            && r.top() >= b.top() - 0.5 && r.bottom() <= b.bottom() + 0.5;
    // So sanh khong dung QRectF::intersects(): duong ngang/doc co cao hoac rong = 0 thi no tra false.
    return r.left() <= b.right() && b.left() <= r.right() && r.top() <= b.bottom() && b.top() <= r.bottom();
}

// Tra ve chi so cac muc `eligible` thoa khung.
inline QList<int> pick(const QList<QRectF>& rects, const QList<bool>& eligible, const QRectF& box, int mods) {
    QList<int> out;
    for (int i = 0; i < rects.size(); ++i)
        if (i < eligible.size() && eligible[i] && hits(rects[i], box, mods & Inside)) out << i;
    return out;
}
}  // namespace Marquee
