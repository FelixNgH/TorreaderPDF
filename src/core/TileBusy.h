#pragma once
// DE 26/12 11h20 (1): kenh BAN. Ham ve 1 o (renderTilePdfium, renderEdited) qua 20 ms khong xin duoc
// khoa PDFium thi bat co nay va tra rong. Luong chia o (TileView::run) doc co sau khi RenderFn tra ve,
// cung luong goi, nen dung thread_local. Khac "huy" (cancelled) va "loi" (khong co trang).
namespace tr::core {

inline bool& tileBusyFlag() {
    thread_local bool f = false;
    return f;
}
inline void setTileBusy(bool b) { tileBusyFlag() = b; }
inline bool tileBusy() { return tileBusyFlag(); }

} // namespace tr::core
