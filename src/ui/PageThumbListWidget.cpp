#include "PageThumbListWidget.h"
#include "PageOrderUtil.h"

#include <QMimeData>
#include <QDataStream>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QApplication>
#include <QDebug>
#include <QTimer>
#include <QStringList>

#include <algorithm>
#include <limits>

static const char* kMime = "application/x-torreader-pages-v1";

QByteArray PageThumbListWidget::dragMimeType() { return QByteArray(kMime); }

void PageThumbListWidget::setRowsInMime(QMimeData* md, const QList<int>& rows) {
    if (!md) return;
    QByteArray payload;
    QDataStream ds(&payload, QIODevice::WriteOnly);
    ds << quint32(rows.size());
    for (int r : rows) ds << qint32(r);
    md->setData(kMime, payload);
}

QList<int> PageThumbListWidget::rowsFromMime(const QMimeData* md) {
    QList<int> rows;
    if (!md || !md->hasFormat(kMime)) return rows;
    QDataStream ds(md->data(kMime));
    quint32 n = 0;
    ds >> n;
    if (ds.status() != QDataStream::Ok || n > 100000u) return rows;
    for (quint32 i = 0; i < n; ++i) {
        qint32 r = -1;
        ds >> r;
        if (ds.status() != QDataStream::Ok) return {};
        rows.append(int(r));
    }
    return rows;
}

PageThumbListWidget::PageThumbListWidget(QWidget* parent)
    : QListWidget(parent) {
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    // IMPORTANT: DragDrop, NOT InternalMove. We do the model mutation ourselves
    // in performDrop(); letting QListWidget mutate the model behind our back is
    // exactly what produced "dropped at the wrong place / order did not change".
    setDragDropMode(QAbstractItemView::DragDrop);
    setDragEnabled(true);
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    setDefaultDropAction(Qt::MoveAction);
    setDropIndicatorShown(false);   // we paint our own, unambiguous line
}

void PageThumbListWidget::setPageIds(const QList<int>& ids) {
    clearIndicator();
    const bool old = blockSignals(true);
    clear();
    for (int i = 0; i < ids.size(); ++i) {
        auto* item = new QListWidgetItem(QString::number(i + 1), this);
        item->setData(Qt::UserRole, ids.at(i));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                       Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
    }
    blockSignals(old);
    viewport()->update();
}

QList<int> PageThumbListWidget::pageIds() const {
    QList<int> out;
    out.reserve(count());
    for (int i = 0; i < count(); ++i)
        out.append(item(i)->data(Qt::UserRole).toInt());
    return out;
}

int PageThumbListWidget::insertionRowAt(const QPoint& p) const {
    const int n = count();
    if (n <= 0) return 0;

    // Highest priority: the pointer is inside a cell. Left half -> insert
    // BEFORE that cell, right half -> AFTER it. This is the single rule that
    // makes begin/middle/end drops deterministic in IconMode.
    int maxBottom = -1;
    for (int r = 0; r < n; ++r) {
        const QRect rc = visualItemRect(item(r));
        if (rc.isValid()) maxBottom = qMax(maxBottom, rc.bottom());
        if (rc.contains(p, true))
            return (p.x() < rc.center().x()) ? r : r + 1;
    }

    // Pointer in empty space BELOW the grid (or right of the last row): append.
    if (p.y() > maxBottom) return n;

    // Pointer in the gutter: pick the nearest cell and decide by horizontal
    // position relative to its centre.
    int best = 0;
    qint64 bestDist = std::numeric_limits<qint64>::max();
    for (int r = 0; r < n; ++r) {
        const QRect rc = visualItemRect(item(r));
        if (!rc.isValid()) continue;
        const qint64 dx = qMax(0, qMax(rc.left() - p.x(), p.x() - rc.right()));
        const qint64 dy = qMax(0, qMax(rc.top() - p.y(), p.y() - rc.bottom()));
        const qint64 d = dx * dx + dy * dy;
        if (d < bestDist) { bestDist = d; best = r; }
    }
    const QRect rc = visualItemRect(item(best));
    if (!rc.isValid()) return n;
    return (p.x() < rc.center().x()) ? best : best + 1;
}

void PageThumbListWidget::setIndicatorRow(int row) {
    const int clamped = qBound(0, row, count());
    if (clamped == m_indicatorRow) return;
    m_indicatorRow = clamped;
    viewport()->update();
}

void PageThumbListWidget::clearIndicator() {
    if (m_indicatorRow < 0) return;
    m_indicatorRow = -1;
    viewport()->update();
}

QRect PageThumbListWidget::indicatorRect() const {
    if (m_indicatorRow < 0) return {};
    const int n = count();
    const QRect vp = viewport()->rect();
    if (n == 0)
        return QRect(vp.left() + 2, vp.top() + 4, 4, qMax(24, vp.height() - 8));

    const int halfGap = qMax(2, spacing() / 2);
    // Layout may not be ready yet (first paint, or an offscreen QTest). Never
    // leave the insertion line invisible — fall back to a viewport-edge marker.
    const QRect fallback(vp.left() + 2, vp.top() + 4, 4, qMax(24, vp.height() - 8));
    if (m_indicatorRow < n) {
        const QRect rc = visualItemRect(item(m_indicatorRow));
        if (!rc.isValid() || rc.isEmpty()) return fallback;
        const int x = rc.left() - halfGap - 2;
        return QRect(x, rc.top(), 4, qMax(8, rc.height()));
    }
    // End of document: line just after the LAST item.
    const QRect rc = visualItemRect(item(n - 1));
    if (!rc.isValid() || rc.isEmpty()) return fallback;
    return QRect(rc.right() + halfGap - 1, rc.top(), 4, qMax(8, rc.height()));
}

QList<int> PageThumbListWidget::selectedRowsSorted() const {
    QList<int> rows;
    for (auto* it : selectedItems()) {
        const int r = row(it);
        if (r >= 0) rows.append(r);
    }
    std::sort(rows.begin(), rows.end());
    QList<int> unique;
    for (int r : rows)
        if (unique.isEmpty() || unique.last() != r) unique.append(r);
    return unique;
}

bool PageThumbListWidget::performDrop(const QList<int>& selectedRows, int insertionRow) {
    const int n = count();
    if (n <= 0 || selectedRows.isEmpty()) return false;

    const QList<int> perm = PageOrderUtil::applyMove(selectedRows, insertionRow, n);
    if (!PageOrderUtil::isPermutation(perm, n)) return false;
    if (PageOrderUtil::isIdentity(perm, n)) {
        clearIndicator();
        return false;   // dropped back onto its own slot: no document write
    }

    // Keep the very same QListWidgetItem pointers (icons, size hints, draft
    // flags and cached thumbnails travel with the page instead of being
    // re-fetched for the wrong index).
    QList<QListWidgetItem*> items;
    items.reserve(n);
    for (int i = 0; i < n; ++i) items.append(takeItem(0));
    for (int j = 0; j < n; ++j) insertItem(j, items.at(perm.at(j)));

    // TR-TH1: Qt::UserRole IS the page index used by ThumbnailPanel's click /
    // context-menu handlers. Renumber it too, otherwise clicking a moved
    // thumbnail navigates to the page that USED to sit at this row — the
    // "nhảy trang" (page jumping) symptom reported since 2.4.3.
    for (int j = 0; j < n; ++j) {
        item(j)->setText(QString::number(j + 1));
        item(j)->setData(Qt::UserRole, j);
    }

    // Keep the moved pages selected so a second drag is possible immediately.
    clearSelection();
    for (int r : selectedRows)
        for (int j = 0; j < n; ++j)
            if (perm.at(j) == r) { item(j)->setSelected(true); break; }

    clearIndicator();
    viewport()->update();
    qDebug().noquote() << "[TR-TH1] drop rows=" << selectedRows
                       << "insert=" << insertionRow << "order=" << perm;
    // The model is already final: no QTimer race, exactly ONE emission.
    emit pagesReordered(perm);
    return true;
}

void PageThumbListWidget::startDrag(Qt::DropActions actions) {
    Q_UNUSED(actions);
    m_dragRows = selectedRowsSorted();
    if (m_dragRows.isEmpty()) return;

    auto* mime = new QMimeData;
    setRowsInMime(mime, m_dragRows);
    // A human-readable fallback is handy when the drag crosses to another widget.
    QStringList labels;
    for (int r : m_dragRows) labels.append(QString::number(r + 1));
    mime->setText(labels.join(QLatin1String(", ")));

    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(Qt::MoveAction, Qt::MoveAction);
    // If the drag was cancelled, dropEvent never ran — clean up the indicator.
    if (m_indicatorRow >= 0 && !m_dragRows.isEmpty())
        QTimer::singleShot(0, this, [this] { clearIndicator(); });
}

void PageThumbListWidget::dragEnterEvent(QDragEnterEvent* e) {
    if (!e || !e->mimeData() || !e->mimeData()->hasFormat(kMime)) {
        if (e) e->ignore();
        return;
    }
    e->setDropAction(Qt::MoveAction);
    e->accept();
}

void PageThumbListWidget::dragMoveEvent(QDragMoveEvent* e) {
    if (!e || !e->mimeData() || !e->mimeData()->hasFormat(kMime)) {
        if (e) e->ignore();
        return;
    }
    const int row = insertionRowAt(e->position().toPoint());
    setIndicatorRow(row);
    e->setDropAction(Qt::MoveAction);
    e->accept();
}

void PageThumbListWidget::dragLeaveEvent(QDragLeaveEvent* e) {
    clearIndicator();
    if (e) e->accept();
}

void PageThumbListWidget::dropEvent(QDropEvent* e) {
    if (!e) return;
    QList<int> rows = rowsFromMime(e->mimeData());
    if (rows.isEmpty()) rows = m_dragRows;
    const int insertion = insertionRowAt(e->position().toPoint());
    const bool ok = performDrop(rows, insertion);
    m_dragRows.clear();
    clearIndicator();
    e->setDropAction(Qt::MoveAction);
    e->accept();
    if (!ok) qDebug().noquote() << "[TR-TH1] drop was a no-op, insert=" << insertion;
}

void PageThumbListWidget::paintEvent(QPaintEvent* e) {
    QListWidget::paintEvent(e);
    if (m_indicatorRow < 0) return;
    const QRect r = indicatorRect();
    if (r.isEmpty()) return;
    QPainter p(viewport());
    QColor c = palette().color(QPalette::Highlight);
    if (!c.isValid()) c = QColor(0, 120, 215);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawRoundedRect(QRectF(r).adjusted(0, 0, 0, 0), 2, 2);
    // Two round caps make the insertion slot readable even on a narrow gutter.
    p.drawEllipse(QRectF(r.left() - 2, r.top() - 2, 8, 8));
    p.drawEllipse(QRectF(r.left() - 2, r.bottom() - 6, 8, 8));
}
