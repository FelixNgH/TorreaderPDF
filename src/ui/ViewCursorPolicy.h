#pragma once
#include <QtCore/Qt>

namespace ViewCursorPolicy {
// T16 (GOP 18/12 muc 4): khi Edit bat, con tro la mui ten, TRU khi dang re tren doi tuong (editHoverObject) ⇒ con tro di chuyen.
constexpr Qt::CursorShape shapeFor(bool editActive, bool overMarkup, bool dragging, bool editHoverObject = false) {
    if (editActive) return editHoverObject ? Qt::SizeAllCursor : Qt::ArrowCursor;
    if (dragging) return Qt::ClosedHandCursor;
    return overMarkup ? Qt::PointingHandCursor : Qt::OpenHandCursor;
}
}
