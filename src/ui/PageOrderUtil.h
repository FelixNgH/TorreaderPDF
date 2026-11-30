#pragma once
// TR-TH1 — pure page-order algebra. No widget, no PDFium, no app dependency:
// the same functions are used by PageThumbListWidget (view layer), MainWindow
// (document/undo layer) and the offscreen QTest target.
#include <QList>
#include <algorithm>

namespace PageOrderUtil {

// [0,1,...,n-1]
inline QList<int> identity(int n) {
    QList<int> out;
    out.reserve(qMax(0, n));
    for (int i = 0; i < n; ++i) out.append(i);
    return out;
}

// A full permutation of 0..n-1: exact size, in range, no duplicates.
inline bool isPermutation(const QList<int>& order, int n) {
    if (n < 0 || order.size() != n) return false;
    QList<bool> seen(n, false);
    for (int v : order) {
        if (v < 0 || v >= n || seen[v]) return false;
        seen[v] = true;
    }
    return true;
}

inline bool isIdentity(const QList<int>& order, int n) {
    if (order.size() != n) return false;
    for (int i = 0; i < n; ++i)
        if (order[i] != i) return false;
    return true;
}

// Result of dragging `selectedRows` (visual rows in the CURRENT order) to the
// insertion slot `insertionRow` (also in the CURRENT order, 0..count).
// Returns a permutation P of current row indices: newRow[j] = P[j].
//
// insertionRow is the gap BEFORE item(insertionRow); insertionRow == count
// means "append to the end". Selected items keep their relative order.
inline QList<int> applyMove(const QList<int>& selectedRowsIn, int insertionRow, int count) {
    if (count < 0) return {};
    QList<int> selected;
    selected.reserve(selectedRowsIn.size());
    for (int r : selectedRowsIn)
        if (r >= 0 && r < count && !selected.contains(r)) selected.append(r);
    std::sort(selected.begin(), selected.end());
    if (selected.isEmpty()) return identity(count);

    // Number of dragged rows that sit BEFORE the requested gap. Removing them
    // first shifts the gap left by exactly that amount.
    int removedBefore = 0;
    const int gap = qBound(0, insertionRow, count);
    for (int r : selected)
        if (r < gap) ++removedBefore;

    QList<int> rest;
    rest.reserve(count - selected.size());
    for (int i = 0; i < count; ++i)
        if (!selected.contains(i)) rest.append(i);

    const int at = qBound(0, gap - removedBefore, rest.size());
    QList<int> out;
    out.reserve(count);
    for (int k = 0; k < at; ++k) out.append(rest[k]);
    out.append(selected);
    for (int k = at; k < rest.size(); ++k) out.append(rest[k]);
    return out;
}

// Stable page ids (ids assigned when the file was first opened) after applying
// a permutation of CURRENT file indices.
inline QList<int> compose(const QList<int>& currentStable, const QList<int>& permutation) {
    if (!isPermutation(permutation, currentStable.size())) return {};
    QList<int> out;
    out.reserve(currentStable.size());
    for (int idx : permutation) out.append(currentStable[idx]);
    return out;
}

// Permutation of CURRENT file indices which turns `currentStable` into
// `targetStable`. Used by Ctrl+Z / Ctrl+Y so undo works after several
// consecutive drags (each stored entry is a full stable order, not a delta).
inline QList<int> permutationToTarget(const QList<int>& currentStable,
                                      const QList<int>& targetStable) {
    if (currentStable.size() != targetStable.size()) return {};
    QList<int> out;
    out.reserve(targetStable.size());
    for (int id : targetStable) {
        const int at = currentStable.indexOf(id);
        if (at < 0) return {};
        out.append(at);
    }
    if (!isPermutation(out, currentStable.size())) return {};
    return out;
}

inline QList<int> invert(const QList<int>& permutation) {
    const int n = permutation.size();
    if (!isPermutation(permutation, n)) return {};
    QList<int> out(n, 0);
    for (int i = 0; i < n; ++i) out[permutation[i]] = i;
    return out;
}

} // namespace PageOrderUtil
