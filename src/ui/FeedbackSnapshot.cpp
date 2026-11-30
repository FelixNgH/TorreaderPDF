#include "FeedbackSnapshot.h"

#include <QButtonGroup>
#include <QColor>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

namespace FeedbackUi {

// ---------------------------------------------------------------------------
Canvas::Canvas(const QImage& image, QWidget* parent)
    : QWidget(parent), m_original(image.copy()), m_image(image.copy())
{
    setMinimumSize(640, 400);
    setCursor(Qt::CrossCursor);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
}

QRect Canvas::displayRect() const
{
    if (m_image.isNull()) return rect();
    const QSize s = m_image.size().scaled(size(), Qt::KeepAspectRatio);
    return QRect((width() - s.width()) / 2, (height() - s.height()) / 2,
                 s.width(), s.height());
}

QPoint Canvas::toImage(const QPoint& widgetPos) const
{
    const QRect r = displayRect();
    if (r.width() <= 0 || r.height() <= 0 || m_image.isNull()) return QPoint(0, 0);
    const int x = (widgetPos.x() - r.x()) * m_image.width() / r.width();
    const int y = (widgetPos.y() - r.y()) * m_image.height() / r.height();
    return QPoint(qBound(0, x, m_image.width() - 1), qBound(0, y, m_image.height() - 1));
}

void Canvas::pushUndo()
{
    m_history.append(m_image.copy());
    if (m_history.size() > 12) m_history.removeFirst();
    emit changed(!m_history.isEmpty());
}

void Canvas::undo()
{
    if (m_history.isEmpty()) return;
    m_image = m_history.takeLast();
    update();
    emit changed(!m_history.isEmpty());
}

void Canvas::reset()
{
    if (m_history.isEmpty() && m_image == m_original) return;
    pushUndo();
    m_image = m_original.copy();
    update();
}

void Canvas::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(28, 33, 44));
    if (m_image.isNull()) return;
    const QRect r = displayRect();
    p.drawImage(r, m_image);
    p.setPen(QColor(90, 100, 120));
    p.drawRect(r.adjusted(0, 0, -1, -1));
    if (m_drawing && m_tool == Cover && !m_rubber.isNull()) {
        const double sx = double(r.width()) / m_image.width();
        const double sy = double(r.height()) / m_image.height();
        QRect dr(int(r.x() + m_rubber.x() * sx), int(r.y() + m_rubber.y() * sy),
                 int(m_rubber.width() * sx), int(m_rubber.height() * sy));
        p.fillRect(dr, QColor(0, 0, 0, 170));
        p.setPen(QColor(255, 255, 255, 190));
        p.drawRect(dr);
    }
}

void Canvas::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || m_image.isNull()) return;
    if (!displayRect().contains(e->pos())) return;
    pushUndo();
    m_drawing = true;
    m_last = toImage(e->pos());
    m_start = m_last;
    m_rubber = QRect();
    if (m_tool == Pen) {
        QPainter p(&m_image);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(220, 48, 48), qMax(2, m_image.width() / 350),
                      Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPoint(m_last);
        p.end();
        update();
    }
}

void Canvas::mouseMoveEvent(QMouseEvent* e)
{
    if (!m_drawing) return;
    const QPoint cur = toImage(e->pos());
    if (m_tool == Pen) {
        QPainter p(&m_image);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(220, 48, 48), qMax(2, m_image.width() / 350),
                      Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(m_last, cur);
        p.end();
        m_last = cur;
        update();
    } else {
        m_rubber = QRect(m_start, cur).normalized();
        update();
    }
}

void Canvas::mouseReleaseEvent(QMouseEvent* e)
{
    if (!m_drawing) return;
    const QPoint cur = toImage(e->pos());
    if (m_tool == Cover) {
        const QRect rr = QRect(m_start, cur).normalized();
        if (rr.width() > 2 && rr.height() > 2) {
            QPainter p(&m_image);
            p.fillRect(rr, Qt::black);
            p.end();
        }
    }
    m_drawing = false;
    m_rubber = QRect();
    update();
}

void Canvas::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    update();
}

// ---------------------------------------------------------------------------
SnapshotEditor::SnapshotEditor(const QImage& image, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Edit snapshot — mark or cover sensitive areas"));
    resize(940, 680);
    auto* lay = new QVBoxLayout(this);

    auto* hint = new QLabel(
        QStringLiteral("Draw with the pen to point something out, or drag a rectangle with "
                       "Cover to permanently hide a sensitive area. "
                       "Covered pixels are removed before the image is compressed and sent."), this);
    hint->setWordWrap(true);
    lay->addWidget(hint);

    auto* bar = new QHBoxLayout();
    auto* penBtn = new QPushButton(QStringLiteral("Pen"), this);
    auto* coverBtn = new QPushButton(QStringLiteral("Cover sensitive area"), this);
    auto* undoBtn = new QPushButton(QStringLiteral("Undo"), this);
    auto* resetBtn = new QPushButton(QStringLiteral("Reset"), this);
    penBtn->setCheckable(true);
    coverBtn->setCheckable(true);
    penBtn->setChecked(true);
    auto* grp = new QButtonGroup(this);
    grp->setExclusive(true);
    grp->addButton(penBtn, 0);
    grp->addButton(coverBtn, 1);
    bar->addWidget(penBtn);
    bar->addWidget(coverBtn);
    bar->addWidget(undoBtn);
    bar->addWidget(resetBtn);
    bar->addStretch();
    lay->addLayout(bar);

    m_canvas = new Canvas(image, this);
    lay->addWidget(m_canvas, 1);

    auto* row = new QHBoxLayout();
    row->addStretch();
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    auto* ok = new QPushButton(QStringLiteral("Use this snapshot"), this);
    ok->setDefault(true);
    row->addWidget(cancel);
    row->addWidget(ok);
    lay->addLayout(row);

    connect(penBtn, &QPushButton::toggled, this, [this](bool on) {
        if (on) m_canvas->setTool(Canvas::Pen);
    });
    connect(coverBtn, &QPushButton::toggled, this, [this](bool on) {
        if (on) m_canvas->setTool(Canvas::Cover);
    });
    connect(undoBtn, &QPushButton::clicked, m_canvas, &Canvas::undo);
    connect(resetBtn, &QPushButton::clicked, m_canvas, &Canvas::reset);
    connect(m_canvas, &Canvas::changed, undoBtn, &QPushButton::setEnabled);
    undoBtn->setEnabled(false);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(ok, &QPushButton::clicked, this, &QDialog::accept);
}

QImage SnapshotEditor::result() const { return m_canvas ? m_canvas->result() : QImage(); }

} // namespace FeedbackUi
