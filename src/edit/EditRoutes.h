#pragma once

#include <vector>

namespace tr::edit {

// T1 (DE 18/12, CEO 20h00 (a)): quyet dinh nhanh luu, tach thanh ham thuan de kiem thu duoc.
// - Noi dung Edit con chua luu ⇒ nhanh noi dung (handler cua Edit).
// - Chi co chu thich/ghi chu dirty (Edit BAT nhung chua sua noi dung) ⇒ nhanh chu thich.
// Chu thich dirty KHONG bao gio bi bo qua khi khong co sua noi dung; khong xoa dirty o day.
enum class SaveRoute { None, Annotations, ContentEdit, Both };

inline SaveRoute decideSave(bool annotDirty, bool contentEditDirty) {
    if (contentEditDirty && annotDirty) return SaveRoute::Both;
    if (contentEditDirty) return SaveRoute::ContentEdit;
    if (annotDirty) return SaveRoute::Annotations;
    return SaveRoute::None;
}

// T1 (DE 18/12, gop): ghi chu thich can doc ban MOI nhat tren dia. docStaleAfterContentSave = noi dung Edit da
// ghi ra tep ma tab chua nap lai. Khi do RefuseStale: ghi se de noi dung (xem YEU_CAU_T1).
enum class AnnotSaveRoute { Write, RefuseStale };

inline AnnotSaveRoute decideAnnotSave(bool docStaleAfterContentSave) {
    return docStaleAfterContentSave ? AnnotSaveRoute::RefuseStale : AnnotSaveRoute::Write;
}

// T1 (CEO 20h00 (b)): mo ta luong saveFile. ContentHandlerOnly: handler noi dung nhan, chu thich dirty giu nguyen.
// T1b (CEO 19/12 03h20, lối 2): ca hai dirty ⇒ ghi noi dung, CHO saved, nap lai tep, roi ghi chu thich.
enum class SaveFlowStep { Done, ContentHandlerOnly, AnnotWrite, AnnotRefusedStale, ContentThenAnnotAfterSaved };

inline SaveFlowStep planSaveFlow(bool annotDirty, bool contentEditDirty, bool contentWrittenStale) {
    // T1b (lối 2): ca hai dirty ⇒ ghi noi dung truoc, cho saved, nap lai tep, roi moi ghi chu thich.
    if (contentEditDirty && annotDirty) return SaveFlowStep::ContentThenAnnotAfterSaved;
    if (contentEditDirty) return SaveFlowStep::ContentHandlerOnly;
    if (!annotDirty) return SaveFlowStep::Done;
    return decideAnnotSave(contentWrittenStale) == AnnotSaveRoute::RefuseStale
               ? SaveFlowStep::AnnotRefusedStale : SaveFlowStep::AnnotWrite;
}

// T12 (DE 18/12): Ctrl+Z/Ctrl+Y khi Edit BAT. Chi vao hoan tac NOI DUNG khi no co muc de hoan tac;
// khong co thi roi xuong hoan tac chu thich/ghi chu (truoc day return som ⇒ chu thich khong hoan tac duoc).
enum class UndoRoute { Content, Markup };

inline UndoRoute decideUndo(bool editOn, bool contentUndoEnabled) {
    return (editOn && contentUndoEnabled) ? UndoRoute::Content : UndoRoute::Markup;
}

// T12 (CEO 20h00 (a)): dong thoi gian chung. contentSeq/markupSeq = so thu tu cua thao tac gan nhat moi ben
// (0 = khong co). Ben co thao tac MOI HON duoc hoan tac truoc. Hoa/khong ro (ca hai 0) giu hanh vi cu: noi dung.
inline UndoRoute decideUndoTimeline(bool editOn, bool contentUndoEnabled,
                                    unsigned long long contentSeq, unsigned long long markupSeq) {
    if (!editOn) return UndoRoute::Markup;
    if (!contentUndoEnabled) return UndoRoute::Markup;
    if (markupSeq == 0) return UndoRoute::Content;
    return contentSeq >= markupSeq ? UndoRoute::Content : UndoRoute::Markup;
}

// T17 (GOP 18/12): tim trang chua toa do y (tops tang dan, khong chong nhau) bang nhi phan.
// Ket qua = vong quet tuyen tinh cu: trang chua y; neu khong, trang GAN NHAT (hoa ⇒ trang TREN).
// n = 0 ⇒ 0. top(i)/h(i) la ham truy cap (tranh cap phat mang).
template <class TopFn, class HFn>
inline int nearestPageAt(int n, TopFn top, HFn h, double y) {
    if (n <= 0) return 0;
    int lo = 0, hi = n;
    while (lo < hi) {                       // dau tien co day > y
        const int mid = lo + (hi - lo) / 2;
        if (top(mid) + h(mid) <= y) lo = mid + 1; else hi = mid;
    }
    if (lo < n && top(lo) <= y) return lo;  // y nam trong trang lo
    int best = -1;
    double bestDist = 1e300;
    if (lo - 1 >= 0) {                      // trang ngay truoc (o tren y)
        const double d = y - (top(lo - 1) + h(lo - 1));
        if (d < bestDist) { bestDist = d; best = lo - 1; }
    }
    if (lo < n) {                           // trang ngay sau (o duoi y)
        const double d = top(lo) - y;
        if (d < bestDist) { bestDist = d; best = lo; }
    }
    return best >= 0 ? best : 0;
}

// T15.2 (DE 18/12): chon trang de bo khoi cache thumbnail khi vuot tran — trang XA trang dang xem nhat.
// Tra -1 neu danh sach rong. Hoa: lay phan tu dau tien gap.
inline int farthestFromCenter(const std::vector<int>& pages, int center) {
    int best=-1, bestDist=-1;
    for (int p : pages) {
        const int d = p > center ? p - center : center - p;
        if (d > bestDist) { bestDist = d; best = p; }
    }
    return best;
}

// T12 (DE 18/12, CEO 20h00): redo ⇒ lam lai muc hoan tac SAU CUNG (seq nho hon, vi hoan tac theo thu tu nguoc).
// Hoa (ca hai 0) ⇒ noi dung. Chua noi vao doRedo: can seq noi dung khi hoan tac (xem docs/khung/YEU_CAU_T12.md).
inline UndoRoute decideRedoTimeline(bool editOn, bool contentRedoEnabled,
                                    unsigned long long contentSeq, unsigned long long markupSeq) {
    if (!editOn || !contentRedoEnabled) return UndoRoute::Markup;
    if (markupSeq == 0) return UndoRoute::Content;
    if (contentSeq == 0) return UndoRoute::Markup;
    return contentSeq <= markupSeq ? UndoRoute::Content : UndoRoute::Markup;
}

// T12 (DE 18/12, CEO 20h00): ngan seq noi dung theo dong thoi gian. Undo chuyen dinh undo sang redo; redo nguoc lai;
// thao tac moi xoa redo (nhu editor thong thuong). Hoan tac qua muc ⇒ dung o 0.
struct TimelineSeqs {
    std::vector<unsigned long long> undo, redo;
    void recordNew(unsigned long long seq) { undo.push_back(seq); redo.clear(); }
    void recordUndo() { if (!undo.empty()) { redo.push_back(undo.back()); undo.pop_back(); } }
    void recordRedo() { if (!redo.empty()) { undo.push_back(redo.back()); redo.pop_back(); } }
    void clear() { undo.clear(); redo.clear(); }
    unsigned long long undoTop() const { return undo.empty() ? 0ull : undo.back(); }
    unsigned long long redoTop() const { return redo.empty() ? 0ull : redo.back(); }
};

// T12 (DE 18/12): job noi dung dang chay ⇒ nut Undo/Redo noi dung bi tat tam thoi. Neu thao tac noi dung la thao tac
// MOI HON va co muc, KHONG duoc roi xuong hoan tac chu thich (sai thu tu). Tra true ⇒ bo qua phim.
inline bool contentBusyBlocks(bool editOn, bool contentActionEnabled, bool contentIsNext, bool contentHasEntry) {
    return editOn && !contentActionEnabled && contentIsNext && contentHasEntry;
}

// T1 (DE 18/12): thoat app. Sau khi hoi "Co luu" va da thu ghi, neu van con tab dirty (vd. chu thich bi tu choi
// vi noi dung da ghi) thi PHAI chan thoat, neu khong ban trong bo nho bi bo.
inline bool exitBlockedAfterSave(int dirtyAfterSave) {
    return dirtyAfterSave > 0;
}

// T12 (DE 18/12, CEO 20h00): seq cua muc chu thich gan nhat con de hoan tac (bo qua moc luot). Rong ⇒ 0.
// Template de khong phu thuoc MarkupUndo.h; entry phai co .seq va .kind (TurnBoundary bi bo qua).
template <class Entry, class List>
inline unsigned long long markupTopUndoSeq(const List& stack) {
    for (int i = static_cast<int>(stack.size()) - 1; i >= 0; --i) {
        const Entry& e = stack[i];
        if (e.kind == Entry::TurnBoundary) continue;
        return e.seq;
    }
    return 0;
}

} // namespace tr::edit
