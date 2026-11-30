#pragma once
#include <QListWidget>
#include <QList>
#include <QRect>
#include <QByteArray>

class QMimeData;

// TR-TH1 — the Pages sidebar list.
//
// Why a custom widget instead of QListWidget + InternalMove:
//   * Qt6 QListWidget with InternalMove performs the move as
//     rowsRemoved + rowsInserted; rowsMoved is NOT reliably emitted. The old
//     code listened to rowsMoved, so a drop either never reached the document
//     or reached it several times with a half-updated order.
//   * In IconMode Qt's built-in drop indicator is ambiguous ("on item" vs
//     "between items"), so dropping at the beginning/end landed at the wrong
//     place and multi-selection drops were reordered unpredictably.
//
// This widget owns the whole drag transaction: it computes ONE deterministic
// insertion row, moves the items itself (never calls QListWidget::dropEvent),
// renumbers the visible page labels, paints its own insertion line, and emits
// exactly one full permutation of the CURRENT page indices per drop.
class PageThumbListWidget : public QListWidget {
    Q_OBJECT
public:
    explicit PageThumbListWidget(QWidget* parent = nullptr);

    static QByteArray dragMimeType();
    static void       setRowsInMime(QMimeData* md, const QList<int>& rows);
    static QList<int> rowsFromMime(const QMimeData* md);

    // Rebuild the model with `ids` (stable/current page indices). Item text is
    // ALWAYS the visual position (1-based) — after a drop labels are renumbered
    // so a thumbnail's number always matches its new page index.
    void setPageIds(const QList<int>& ids);
    QList<int> pageIds() const;

    // Deterministic insertion slot for a point in VIEWPORT coordinates.
    // 0 = before first item, count() = after last item.
    int insertionRowAt(const QPoint& viewportPos) const;

    int  indicatorRow() const { return m_indicatorRow; }
    void setIndicatorRow(int row);
    QRect indicatorRect() const;

    // The exact code path used by dropEvent(); public so the offscreen QTest can
    // drive a drag transaction without a nested QDrag event loop.
    bool performDrop(const QList<int>& selectedRows, int insertionRow);

signals:
    // newOrder[j] = CURRENT page index that must become new page j.
    void pagesReordered(QList<int> newOrder);

protected:
    void startDrag(Qt::DropActions actions) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void paintEvent(QPaintEvent* e) override;

private:
    QList<int> selectedRowsSorted() const;
    void clearIndicator();

    int       m_indicatorRow = -1;
    QList<int> m_dragRows;
};
