#pragma once

// O5 (14/12, owner 13/12): trong Edit, markup o Continuous duoc thu bang toa do trang
// (contentEditPosition) khi Continuous DANG HIEN. Ham thuan, khong phu thuoc Qt.
namespace MarkupHitRoute {
constexpr bool usesContinuousPageSpace(bool continuousVisible) {
    return continuousVisible;
}
}
