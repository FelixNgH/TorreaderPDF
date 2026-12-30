#pragma once

// O2 (14/12, owner 13/12): Delete tren markup. CEO 14/12 18h15: Continuous cung cho xoa
// (truoc day chan khi khong bat Edit, nen comment them duoc ma khong xoa duoc).
// Chinh sach nay chi con la diem mo cho moi duong xoa (phim, menu Markup, menu chuot phai).
namespace AnnotDeletePolicy {
constexpr bool allowed(bool continuousVisible, bool editActive) {
    (void)continuousVisible; (void)editActive;
    return true;
}
// O5 (14/12): thao tac tren markup dang chon (menu Markup, Delete) = chinh sach + co chon.
constexpr bool actionAllowed(bool continuousVisible, bool editActive, bool hasSelection) {
    return hasSelection && allowed(continuousVisible, editActive);
}
}
