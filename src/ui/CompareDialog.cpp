#include "CompareDialog.h"
#include "BrandTheme.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTreeWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>
#include <functional>

// ══════════════════════════════════════════════════════════════════════════════
// Khung xem: cạnh nhau hoặc chồng lớp, có khoanh "mây" đỏ/xanh.
// ══════════════════════════════════════════════════════════════════════════════
class DiffPane : public QWidget {
public:
    explicit DiffPane(QWidget* parent) : QWidget(parent) {
        setMinimumSize(170, 220);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::OpenHandCursor);
    }
    std::function<void(QPainter&, const QRectF&)> paint;
    std::function<void(QPointF, double)> zoomAt;
    std::function<void(QPointF)> panBy;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        if (paint) paint(p, rect());
    }
    void wheelEvent(QWheelEvent* e) override {
        if (e->angleDelta().y() && zoomAt)
            zoomAt(e->position(), std::pow(1.15, e->angleDelta().y() / 120.0));
        e->accept();
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton) return;
        m_drag = true;
        m_last = e->position();
        setCursor(Qt::ClosedHandCursor);
        e->accept();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (!m_drag) return;
        if (panBy) panBy(e->position() - m_last);
        m_last = e->position();
        e->accept();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton) return;
        m_drag = false;
        setCursor(Qt::OpenHandCursor);
        e->accept();
    }
private:
    bool m_drag = false;
    QPointF m_last;
};

class DiffView : public QWidget {
public:
    enum Mode { Side, Overlay };
    std::function<void()> viewChanged;

    explicit DiffView(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(360, 260);
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(12);
        const QStringList names{QStringLiteral("compare.beforePane"), QStringLiteral("compare.afterPane"),
                                QStringLiteral("compare.overlayPane")};
        for (int side = 0; side < 3; ++side) {
            auto* pane = new DiffPane(this);
            pane->setObjectName(names[side]);
            pane->paint = [this, pane, side](QPainter& p, const QRectF&) { paintPane(p, pane, side); };
            pane->zoomAt = [this, pane, side](QPointF pos, double factor) {
                const QRectF old = pageRect(pane, side);
                if (old.isEmpty()) return;
                const QPointF anchor((pos.x() - old.x()) / old.width(), (pos.y() - old.y()) / old.height());
                m_zoom = std::clamp(m_zoom * factor, 0.15, 64.0);
                const QRectF next = pageRect(pane, side);
                m_center += QPointF((next.x() + anchor.x() * next.width() - pos.x()) / next.width(),
                                    (next.y() + anchor.y() * next.height() - pos.y()) / next.height());
                updatePanes();
            };
            pane->panBy = [this, pane, side](QPointF delta) {
                const QRectF page = pageRect(pane, side);
                if (page.isEmpty()) return;
                m_center -= QPointF(delta.x() / page.width(), delta.y() / page.height());
                updatePanes();
            };
            m_panes.append(pane);
            layout->addWidget(pane, 1);
        }
        setMode(Overlay);
    }

    void setImages(const QImage& a, const QImage& b, const QVector<QRectF>& regions,
                   const QVector<pdfcmp::DiffRegion>& diffRegions = {}) {
        m_a = a;
        m_b = b;
        m_detailA = m_detailB = m_detailOverlay = QImage();
        m_detailRegion = QRectF();
        m_regions = regions;
        m_diffRegions = diffRegions;
        m_zoom = 1.0;
        m_center = QPointF(0.5, 0.5);
        m_focus = QRectF();
        m_hi = -1;
        rebuildOverlayCache();
        updatePanes();
    }
    void clear() {
        m_a = QImage();
        m_b = QImage();
        m_overlay = QImage();
        m_detailA = m_detailB = m_detailOverlay = QImage();
        m_detailRegion = QRectF();
        m_regions.clear();
        m_diffRegions.clear();
        m_hi = -1;
        m_zoom = 1.0;
        m_center = QPointF(0.5, 0.5);
        m_focus = QRectF();
        updatePanes();
    }
    void setMode(Mode m) {
        m_mode = m;
        m_detailA = m_detailB = m_detailOverlay = QImage();
        m_detailRegion = QRectF();
        for (int side = 0; side < m_panes.size(); ++side)
            m_panes[side]->setVisible(m == Overlay ? side == 2 : side < 2);
        layout()->activate();
        if (!m_focus.isEmpty()) focusOn(m_focus, m_focusKind);
        else updatePanes();
    }
    Mode mode() const { return m_mode; }
    double zoom() const { return m_zoom; }
    QPointF pan() const { return QPointF(0.5, 0.5) - m_center; }
    bool ready() const { return !m_a.isNull() || !m_b.isNull(); }
    bool detailReady() const { return !m_detailA.isNull() || !m_detailB.isNull(); }
    QRectF visibleRegion() const {
        const int side = m_mode == Overlay ? 2 : 0;
        const auto* pane = m_panes[side];
        const QRectF page = pageRect(pane, side), area = contentRect(pane);
        if (page.isEmpty()) return {};
        return QRectF((area.x() - page.x()) / page.width(), (area.y() - page.y()) / page.height(),
                       area.width() / page.width(), area.height() / page.height()).intersected(QRectF(0, 0, 1, 1));
    }
    double desiredDpi(const QSizeF& physicalPage) const {
        const int side = m_mode == Overlay ? 2 : 0;
        if (physicalPage.isEmpty()) return 72;
        return pageRect(m_panes[side], side).width() * 72.0 * devicePixelRatioF() / physicalPage.width();
    }
    void setDetail(const QImage& a, const QImage& b, const QRectF& region) {
        m_detailA = a;
        m_detailB = b;
        m_detailRegion = region;
        m_detailOverlay = pdfcmp::composeOverlay(a, b, m_opacity);
        for (auto* pane : m_panes) pane->update();
    }
    QRectF focusRect() const { return m_focus; }
    void setZoom(double z) { m_zoom = std::clamp(z, 0.15, 64.0); updatePanes(); }
    void focusOn(const QRectF& rect, int kind) {
        m_focus = rect.intersected(QRectF(0, 0, 1, 1));
        m_focusKind = static_cast<pdfcmp::Change::Kind>(kind);
        if (m_focus.isEmpty()) {
            m_zoom = 1.0;
            m_center = QPointF(0.5, 0.5);
        } else {
            m_zoom = 1.0;
            auto* pane = m_panes[m_mode == Overlay ? 2 : 0];
            const QRectF fitted = pageRect(pane, m_mode == Overlay ? 2 : 0);
            const QRectF area = contentRect(pane);
            if (!fitted.isEmpty())
                m_zoom = std::clamp(std::min(area.width() * 0.76 / (fitted.width() * m_focus.width()),
                                             area.height() * 0.76 / (fitted.height() * m_focus.height())), 1.0, 64.0);
            m_center = m_focus.center();
        }
        updatePanes();
    }
    void setOpacity(int percent) {
        m_opacity = std::clamp(percent / 100.0, 0.0, 1.0);
        rebuildOverlayCache();
        updatePanes();
    }
    void setHighlight(int idx) { m_hi = idx; updatePanes(); }

private:
    QRectF contentRect(const QWidget* pane) const { return QRectF(pane->rect()).adjusted(8, 8, -8, -26); }
    QSize imageSize(int side) const {
        if (side == 0 && !m_a.isNull()) return m_a.size();
        if (side == 1 && !m_b.isNull()) return m_b.size();
        return m_a.isNull() ? m_b.size() : m_a.size();
    }
    QRectF pageRect(const QWidget* pane, int side) const {
        const QSize size = imageSize(side);
        if (size.isEmpty()) return {};
        const QRectF area = contentRect(pane);
        const double scale = std::min(area.width() / size.width(), area.height() / size.height()) * m_zoom;
        const QSizeF drawn(size.width() * scale, size.height() * scale);
        return QRectF(area.center().x() - m_center.x() * drawn.width(),
                       area.center().y() - m_center.y() * drawn.height(), drawn.width(), drawn.height());
    }
    void updatePanes() {
        for (auto* pane : m_panes) {
            pane->setProperty("compare.zoom", m_zoom);
            pane->setProperty("compare.center", m_center);
            pane->update();
        }
        if (viewChanged) viewChanged();
    }
    void paintPane(QPainter& p, QWidget* pane, int side) {
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QColor bg = palette().color(QPalette::Window);
        p.fillRect(pane->rect(), bg.darker(115));

        if (m_a.isNull() && m_b.isNull()) {
            p.setPen(palette().color(QPalette::Mid));
            p.drawText(pane->rect(), Qt::AlignCenter,
                       QStringLiteral("Pick two files and press Compare"));
            return;
        }

        const QRectF area = contentRect(pane);
        const QRectF r = pageRect(pane, side);
        const QImage& img = side == 2 ? m_overlay : (side == 0 ? m_a : m_b);
        p.save();
        p.setClipRect(area);
        if (!r.isEmpty()) {
            p.fillRect(r, Qt::white);
            p.drawImage(r, img);
            const QImage& detail = side == 2 ? m_detailOverlay : (side == 0 ? m_detailA : m_detailB);
            if (!detail.isNull())
                p.drawImage(QRectF(r.x() + r.width() * m_detailRegion.x(), r.y() + r.height() * m_detailRegion.y(),
                                   r.width() * m_detailRegion.width(), r.height() * m_detailRegion.height()), detail);
            p.setPen(QPen(QColor(0, 0, 0, 40), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(r);
            for (int i = 0; i < m_regions.size(); ++i) {
                const auto kind = m_diffRegions.size() == m_regions.size()
                                      ? m_diffRegions.at(i).kind
                                      : pdfcmp::Change::Changed;
                if (side == 0 && kind == pdfcmp::Change::Added) continue;
                if (side == 1 && kind == pdfcmp::Change::Removed) continue;
                const QColor color = pdfcmp::kindColor(kind);
                const QRectF& n = m_regions.at(i);
                QRectF t(r.x() + n.x() * r.width(), r.y() + n.y() * r.height(),
                         n.width() * r.width(), n.height() * r.height());
                t = t.adjusted(-3, -3, 3, 3);
                if (i == m_hi) {
                    QColor fill = color;
                    fill.setAlpha(38);
                    p.fillRect(t, fill);
                }
                pdfcmp::drawCloud(p, t, color, i == m_hi ? 2.6 : 1.5);
            }
            if (!m_focus.isEmpty()) {
                const QRectF focus(r.x() + m_focus.x() * r.width(), r.y() + m_focus.y() * r.height(),
                                    m_focus.width() * r.width(), m_focus.height() * r.height());
                const QColor color = pdfcmp::kindColor(m_focusKind);
                QColor fill = color;
                fill.setAlpha(24);
                p.fillRect(focus.adjusted(-4, -4, 4, 4), fill);
                p.setPen(QPen(color, 2, Qt::DashLine));
                p.drawRect(focus.adjusted(-4, -4, 4, 4));
            }
        }
        p.restore();
        p.setPen(palette().color(QPalette::WindowText));
        const QString caption = side == 0 ? QStringLiteral("A — before") :
                                side == 1 ? QStringLiteral("B — after") :
                                QStringLiteral("Overlay · A red · B blue · shared gray");
        p.drawText(QRectF(area.x(), area.bottom() + 4, area.width(), 18), Qt::AlignLeft, caption);
    }

private:
    void rebuildOverlayCache() {
        m_overlay = pdfcmp::composeOverlay(m_a, m_b, m_opacity);
        m_detailOverlay = pdfcmp::composeOverlay(m_detailA, m_detailB, m_opacity);
    }

    QImage m_a, m_b;
    QImage m_overlay;
    QImage m_detailA, m_detailB, m_detailOverlay;
    QRectF m_detailRegion;
    QVector<QRectF> m_regions;
    QVector<pdfcmp::DiffRegion> m_diffRegions;
    Mode    m_mode = Overlay;
    double  m_opacity = 1.0;
    double  m_zoom = 1.0;
    QPointF m_center{0.5, 0.5};
    QRectF m_focus;
    pdfcmp::Change::Kind m_focusKind = pdfcmp::Change::Changed;
    QVector<DiffPane*> m_panes;
    int     m_hi = -1;
};

// ══════════════════════════════════════════════════════════════════════════════
namespace {

QString dimStyle() {
    return QStringLiteral("font-size:11px; color:%1;")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim));
}

}  // namespace

CompareDialog::CompareDialog(const QString& currentPath, QWidget* parent)
    : QDialog(parent), m_pathA(currentPath) {
    setWindowTitle(QStringLiteral("Compare documents"));
    setModal(true);
    resize(1180, 760);
    buildUi();
    if (!m_pathA.isEmpty()) {
        m_editA->setText(QDir::toNativeSeparators(m_pathA));
        m_editA->setToolTip(m_pathA);
    }
}

CompareDialog::~CompareDialog() {
    // Chờ mọi việc nền xong rồi mới cho huỷ hộp thoại. Task render mở
    // PdfDocument trên chính hai tệp đang so; nếu nó còn sống lúc app thoát thì
    // PdfDocument::close() của tài liệu khác có thể unmap bộ đệm dưới chân nó
    // ⇒ ACCESS_VIOLATION khi đóng (đã gặp: 1/3 lần chạy probe).
    for (QFutureWatcherBase* w : m_pending) w->waitForFinished();
    m_pending.clear();
}

void CompareDialog::track(QFutureWatcherBase* w) { m_pending.append(w); }

void CompareDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    auto* title = new QLabel(QStringLiteral("Compare documents"), this);
    title->setStyleSheet(QStringLiteral("font-size:16px; font-weight:600;"));
    root->addWidget(title);

    auto* sub = new QLabel(
        QStringLiteral("Compares the text layer and the rendered pages. Sheets are paired by the "
                       "sheet number in the title block, so inserted, removed or reordered sheets "
                       "still line up."), this);
    sub->setWordWrap(true);
    sub->setStyleSheet(dimStyle());
    root->addWidget(sub);

    // ── chọn tệp ───────────────────────────────────────────────────────────
    auto* files = new QHBoxLayout;
    auto* la = new QLabel(QStringLiteral("A"), this);
    la->setFixedWidth(14);
    la->setStyleSheet(QStringLiteral("font-weight:600;"));
    m_editA = new QLineEdit(this);
    m_editA->setObjectName(QStringLiteral("cmd.pdf.compare.before"));
    m_editA->setPlaceholderText(QStringLiteral("original file"));
    auto* ba = new QPushButton(QStringLiteral("Browse…"), this);
    files->addWidget(la);
    files->addWidget(m_editA, 1);
    files->addWidget(ba);
    root->addLayout(files);

    auto* files2 = new QHBoxLayout;
    auto* lb = new QLabel(QStringLiteral("B"), this);
    lb->setFixedWidth(14);
    lb->setStyleSheet(QStringLiteral("font-weight:600;"));
    m_editB = new QLineEdit(this);
    m_editB->setObjectName(QStringLiteral("cmd.pdf.compare.after"));
    m_editB->setPlaceholderText(QStringLiteral("revised file"));
    auto* bb = new QPushButton(QStringLiteral("Browse…"), this);
    m_swap = new QPushButton(QStringLiteral("Swap A↔B"), this);
    m_swap->setObjectName(QStringLiteral("swapButton"));
    m_swap->setToolTip(QStringLiteral("Swap Before (A) and After (B)"));
    files2->addWidget(lb);
    files2->addWidget(m_editB, 1);
    files2->addWidget(m_swap);
    files2->addWidget(bb);
    root->addLayout(files2);

    // ── tuỳ chọn + chạy ────────────────────────────────────────────────────
    auto* opts = new QHBoxLayout;
    opts->setSpacing(12);
    m_bySheet = new QCheckBox(QStringLiteral("Match pages by sheet number"), this);
    m_bySheet->setChecked(true);
    m_doText = new QCheckBox(QStringLiteral("Compare text"), this);
    m_doText->setChecked(true);
    m_doImage = new QCheckBox(QStringLiteral("Compare graphics"), this);
    m_doImage->setChecked(true);
    auto* dpiLab = new QLabel(QStringLiteral("Render at"), this);
    m_dpi = new QSpinBox(this);
    m_dpi->setRange(72, 300);
    m_dpi->setValue(100);
    m_dpi->setSuffix(QStringLiteral(" dpi"));
    opts->addWidget(m_bySheet);
    opts->addWidget(m_doText);
    opts->addWidget(m_doImage);
    opts->addSpacing(8);
    opts->addWidget(dpiLab);
    opts->addWidget(m_dpi);
    opts->addStretch(1);
    m_run = new QPushButton(QStringLiteral("Compare"), this);
    m_run->setDefault(true);
    m_export = new QPushButton(QStringLiteral("Export report…"), this);
    m_export->setObjectName(QStringLiteral("cmd.pdf.compare.export"));
    m_export->setToolTip(QStringLiteral("Save the revised PDF with colored comparison clouds"));
    m_export->setEnabled(false);
    opts->addWidget(m_export);
    opts->addWidget(m_run);
    root->addLayout(opts);

    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 0);
    m_progress->setVisible(false);
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(4);
    root->addWidget(m_progress);

    m_summary = new QLabel(QStringLiteral("Choose file B, then press Compare."), this);
    m_summary->setObjectName(QStringLiteral("compare.summary"));
    m_summary->setWordWrap(true);
    m_summary->setStyleSheet(dimStyle());
    root->addWidget(m_summary);

    // ── kết quả ────────────────────────────────────────────────────────────
    auto* split = new QSplitter(Qt::Horizontal, this);
    m_tree = new QTreeWidget(split);
    m_tree->setObjectName(QStringLiteral("cmd.pdf.compare.differences"));
    m_tree->setHeaderLabels({QStringLiteral("Differences"), QStringLiteral("Items")});
    m_tree->setRootIsDecorated(true);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_tree->setColumnWidth(1, 64);
    m_tree->setAlternatingRowColors(true);
    m_tree->setTextElideMode(Qt::ElideMiddle);
    m_tree->setUniformRowHeights(true);
    split->addWidget(m_tree);

    auto* right = new QWidget(split);
    auto* rl = new QVBoxLayout(right);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(8);

    auto* modes = new QHBoxLayout;
    m_sideBySide = new QPushButton(QStringLiteral("Side by side"), right);
    m_overlay = new QPushButton(QStringLiteral("Overlay"), right);
    m_sideBySide->setCheckable(true);
    m_overlay->setCheckable(true);
    m_overlay->setChecked(true);
    auto* opLab = new QLabel(QStringLiteral("B opacity"), right);
    m_opacity = new QSlider(Qt::Horizontal, right);
    m_opacity->setRange(0, 100);
    m_opacity->setValue(100);
    m_opacity->setFixedWidth(150);
    m_opacity->setEnabled(true);
    modes->addWidget(m_overlay);
    modes->addWidget(m_sideBySide);
    auto* fit = new QPushButton(QStringLiteral("Fit page"), right);
    fit->setObjectName(QStringLiteral("cmd.pdf.compare.fit"));
    fit->setToolTip(QStringLiteral("Show the full page in both views"));
    modes->addWidget(fit);
    modes->addStretch(1);
    modes->addWidget(opLab);
    modes->addWidget(m_opacity);
    rl->addLayout(modes);

    m_view = new DiffView(right);
    m_view->setObjectName(QStringLiteral("compare.views"));
    m_detailTimer = new QTimer(this);
    m_detailTimer->setSingleShot(true);
    m_detailTimer->setInterval(120);
    connect(m_detailTimer, &QTimer::timeout, this, &CompareDialog::loadPageDetail);
    m_view->viewChanged = [this] { ++m_detailRequest; m_detailTimer->start(); };
    rl->addWidget(m_view, 1);
    split->addWidget(right);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 3);
    split->setSizes({340, 820});
    m_tree->setMinimumWidth(300);
    root->addWidget(split, 1);

    auto* bottom = new QHBoxLayout;
    auto* hint = new QLabel(QStringLiteral("Wheel = zoom · drag = pan · click an item to jump to it"), this);
    hint->setStyleSheet(dimStyle());
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    bottom->addWidget(hint);
    bottom->addStretch(1);
    bottom->addWidget(close);
    root->addLayout(bottom);

    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(ba, &QPushButton::clicked, this, [this] { browse(m_editA); });
    connect(bb, &QPushButton::clicked, this, [this] { browse(m_editB); });
    connect(m_swap, &QPushButton::clicked, this, [this] {
        const QString a = m_editA->text();
        const QString b = m_editB->text();
        m_editA->setText(b);
        m_editA->setToolTip(b);
        m_editB->setText(a);
        m_editB->setToolTip(a);
        m_userSwapped = true;
        m_autoOrderNote.clear();
        if (!a.trimmed().isEmpty() && !b.trimmed().isEmpty()) startCompare();
    });
    connect(m_editA, &QLineEdit::textEdited, this, [this] { m_userSwapped = false; });
    connect(m_editB, &QLineEdit::textEdited, this, [this] { m_userSwapped = false; });
    connect(m_editA, &QLineEdit::textChanged, this, &CompareDialog::invalidateComparison);
    connect(m_editB, &QLineEdit::textChanged, this, &CompareDialog::invalidateComparison);
    connect(m_run, &QPushButton::clicked, this, &CompareDialog::startCompare);
    connect(m_export, &QPushButton::clicked, this, &CompareDialog::exportReport);
    connect(m_sideBySide, &QPushButton::clicked, this, [this] {
        m_sideBySide->setChecked(true);
        m_overlay->setChecked(false);
        m_opacity->setEnabled(false);
        m_view->setMode(DiffView::Side);
    });
    connect(m_overlay, &QPushButton::clicked, this, [this] {
        m_overlay->setChecked(true);
        m_sideBySide->setChecked(false);
        m_opacity->setEnabled(true);
        m_view->setMode(DiffView::Overlay);
    });
    connect(m_opacity, &QSlider::valueChanged, this, [this](int v) { m_view->setOpacity(v); });
    connect(fit, &QPushButton::clicked, this, [this] { focusViewOn(QRectF()); });
    connect(m_tree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem* it, QTreeWidgetItem*) { activateDifference(it); });
    connect(m_tree, &QTreeWidget::itemClicked, this,
            [this](QTreeWidgetItem* it, int) { activateDifference(it); });
    for (auto* button : findChildren<QPushButton*>()) {
        if (button != m_run) button->setAutoDefault(false);
    }
}

void CompareDialog::activateDifference(QTreeWidgetItem* item) {
    if (!item) return;
    const int index = item->data(0, Qt::UserRole).toInt();
    if (index < 0 || index >= m_result.pages.size()) return;
    if (index != m_current) selectPage(index);
    m_view->setHighlight(item->data(0, Qt::UserRole + 1).toInt());
    focusViewOn(item->data(0, Qt::UserRole + 2).toRectF(),
                item->data(0, Qt::UserRole + 3).isValid()
                    ? item->data(0, Qt::UserRole + 3).toInt() : pdfcmp::Change::Changed);
}

void CompareDialog::browse(QLineEdit* target) {
    const QString start = QFileInfo(target->text()).absolutePath();
    const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Choose a PDF"), start,
                                                   QStringLiteral("PDF files (*.pdf)"));
    if (f.isEmpty()) return;
    target->setText(QDir::toNativeSeparators(f));
    target->setToolTip(f);
    m_userSwapped = false;
}

void CompareDialog::invalidateComparison() {
    if (!m_result.ok && m_run->isEnabled()) return;
    ++m_request;
    m_result = pdfcmp::Result{};
    m_current = -1;
    m_focusTarget = QRectF();
    m_tree->clear();
    m_view->clear();
    m_detailTimer->stop();
    m_export->setEnabled(false);
    m_summary->setText(QStringLiteral("Files changed. Press Compare to update the results."));
}

void CompareDialog::startCompare() {
    if (!m_run->isEnabled()) return;
    QString a = m_editA->text().trimmed();
    QString b = m_editB->text().trimmed();
    if (a.isEmpty() || b.isEmpty()) {
        m_summary->setText(QStringLiteral("Choose both files first."));
        return;
    }
    if (!QFileInfo::exists(a) || !QFileInfo::exists(b)) {
        m_summary->setText(QStringLiteral("One of the files cannot be found."));
        return;
    }
    if (QFileInfo(a) == QFileInfo(b)) {
        m_summary->setText(QStringLiteral("A and B are the same file."));
        return;
    }

    m_autoOrderNote.clear();
    if (!m_userSwapped) {
        QString reason;
        if (pdfcmp::shouldSwapToChronological(a, b, QByteArray(), QByteArray(), &reason)) {
            std::swap(a, b);
            m_editA->setText(QDir::toNativeSeparators(a));
            m_editA->setToolTip(a);
            m_editB->setText(QDir::toNativeSeparators(b));
            m_editB->setToolTip(b);
            m_autoOrderNote = QStringLiteral("Auto-ordered A (older) → B (newer) [%1]").arg(reason);
        }
    }
    m_pathA = a;
    m_pathB = b;

    pdfcmp::Options o;
    o.dpi = m_dpi->value();
    o.bySheet = m_bySheet->isChecked();
    o.compareText = m_doText->isChecked();
    o.compareImages = m_doImage->isChecked();

    m_run->setEnabled(false);
    m_swap->setEnabled(false);
    m_export->setEnabled(false);
    m_progress->setVisible(true);
    m_summary->setText(QStringLiteral("Comparing…"));
    const int token = ++m_request;
    m_current = -1;
    m_focusTarget = QRectF();
    m_tree->clear();
    m_view->clear();

    auto* w = new QFutureWatcher<pdfcmp::Result>(this);
    track(w);
    connect(w, &QFutureWatcher<pdfcmp::Result>::finished, this, [this, w, token] {
        m_pending.removeAll(w);
        const auto result = w->result();
        w->deleteLater();
        m_progress->setVisible(false);
        m_run->setEnabled(true);
        m_swap->setEnabled(true);
        if (token != m_request) return;
        m_result = result;
        onCompared();
    });
    w->setFuture(QtConcurrent::run([a, b, o] { return pdfcmp::compare(a, b, o); }));
}

void CompareDialog::onCompared() {
    if (!m_result.ok) {
        m_summary->setText(QStringLiteral("Could not compare: %1").arg(m_result.message));
        return;
    }
    const int diffs = m_result.changedPages;
    QString summary =
        QStringLiteral("%1 page(s) compared · paired by %2 · %3 page(s) differ · "
                       "+%4 −%5 ~%6 text · %7 cloud region(s) · %8 ms")
            .arg(m_result.pages.size())
            .arg(m_result.matchedBySheet ? QStringLiteral("sheet number") : QStringLiteral("order"))
            .arg(diffs)
            .arg(m_result.totalAdded)
            .arg(m_result.totalRemoved)
            .arg(m_result.totalChanged)
            .arg(m_result.totalRegions)
            .arg(m_result.elapsedMs);
    if (!m_autoOrderNote.isEmpty()) summary += QStringLiteral(" · ") + m_autoOrderNote;
    m_summary->setText(summary);

    m_export->setEnabled(true);
    fillResults();

    // Mở trang khác biệt đầu tiên cho người dùng thấy ngay.
    bool selected = false;
    for (int i = 0; i < m_result.pages.size(); ++i) {
        if (!m_result.pages.at(i).identical()) {
            selectPage(i);
            selected = true;
            if (m_tree->topLevelItemCount() > 0) {
                for (int k = 0; k < m_tree->topLevelItemCount(); ++k) {
                    if (m_tree->topLevelItem(k)->data(0, Qt::UserRole).toInt() == i) {
                        m_tree->setCurrentItem(m_tree->topLevelItem(k));
                        break;
                    }
                }
            }
            break;
        }
    }
    if (!selected && !m_result.pages.isEmpty()) selectPage(0);
}

void CompareDialog::fillResults() {
    m_tree->clear();
    for (int i = 0; i < m_result.pages.size(); ++i) {
        const pdfcmp::PageDiff& pd = m_result.pages.at(i);
        if (pd.identical()) continue;
        const QString sheet = pd.sheet.isEmpty() ? QString() : QStringLiteral("%1 · ").arg(pd.sheet);
        auto* it = new QTreeWidgetItem(m_tree);
        const QString pageLabel = pd.a < 0 ? QStringLiteral("Added page B%1").arg(pd.b + 1) :
                                  pd.b < 0 ? QStringLiteral("Removed page A%1").arg(pd.a + 1) :
                                  QStringLiteral("Page A%1 / B%2").arg(pd.a + 1).arg(pd.b + 1);
        it->setText(0, sheet + pageLabel);
        it->setToolTip(0, QStringLiteral("%1 · +%2 −%3 ~%4 text · %5 cloud regions")
                             .arg(it->text(0)).arg(pd.added).arg(pd.removed).arg(pd.changed).arg(pd.regions.size()));
        it->setText(1, QString::number(pd.added + pd.removed + pd.changed + pd.regions.size()));
        it->setData(0, Qt::UserRole, i);
        it->setData(0, Qt::UserRole + 1, -1);

        for (int k = 0; k < pd.changes.size(); ++k) {
            const pdfcmp::Change& c = pd.changes.at(k);
            QString text;
            QColor col;
            if (c.kind == pdfcmp::Change::Added) {
                text = QStringLiteral("Added: %1").arg(c.b);
            } else if (c.kind == pdfcmp::Change::Removed) {
                text = QStringLiteral("Removed: %1").arg(c.a);
            } else {
                text = QStringLiteral("~  %1  →  %2").arg(c.a, c.b);
            }
            col = pdfcmp::kindColor(c.kind);
            auto* ci = new QTreeWidgetItem(it);
            ci->setText(0, text);
            ci->setToolTip(0, text);
            ci->setForeground(0, col);
            ci->setData(0, Qt::UserRole, i);
            ci->setData(0, Qt::UserRole + 1, -1);
            ci->setData(0, Qt::UserRole + 2, c.where);
            ci->setData(0, Qt::UserRole + 3, int(c.kind));
        }
        for (int k = 0; k < pd.regions.size(); ++k) {
            auto* ri = new QTreeWidgetItem(it);
            const auto kind = k < pd.diffRegions.size() ? pd.diffRegions[k].kind : pdfcmp::Change::Changed;
            const QString kindLabel = kind == pdfcmp::Change::Added ? QStringLiteral("Added") :
                                      kind == pdfcmp::Change::Removed ? QStringLiteral("Removed") : QStringLiteral("Changed");
            const QRectF box = pd.regions[k];
            ri->setText(0, QStringLiteral("%1 cloud region %2").arg(kindLabel).arg(k + 1));
            ri->setToolTip(0, QStringLiteral("%1 · x %2%, y %3% · %4% × %5% of page")
                                 .arg(ri->text(0)).arg(box.x() * 100, 0, 'f', 1).arg(box.y() * 100, 0, 'f', 1)
                                 .arg(box.width() * 100, 0, 'f', 1).arg(box.height() * 100, 0, 'f', 1));
            ri->setForeground(0, pdfcmp::kindColor(kind));
            ri->setData(0, Qt::UserRole, i);
            ri->setData(0, Qt::UserRole + 1, k);
            ri->setData(0, Qt::UserRole + 2, box);
            ri->setData(0, Qt::UserRole + 3, int(kind));
        }
        it->setExpanded(true);
    }
    if (m_tree->topLevelItemCount() == 0) {
        auto* it = new QTreeWidgetItem(m_tree);
        it->setText(0, QStringLiteral("No differences — the two files match."));
        it->setData(0, Qt::UserRole, -1);
        it->setData(0, Qt::UserRole + 1, -1);
    }
}

void CompareDialog::selectPage(int resultIndex) {
    if (resultIndex < 0 || resultIndex >= m_result.pages.size()) return;
    m_current = resultIndex;
    m_focusTarget = QRectF();
    m_view->clear();
    loadPageImages(resultIndex);
}

void CompareDialog::loadPageImages(int resultIndex) {
    const pdfcmp::PageDiff& pd = m_result.pages.at(resultIndex);
    const int dpi = std::clamp(m_dpi->value(), 72, 200);
    const QString a = m_pathA, b = m_pathB;
    const int pa = pd.a, pb = pd.b;
    const QVector<QRectF> regions = pd.regions;
    const QVector<pdfcmp::DiffRegion> diffRegions = pd.diffRegions;
    const int token = ++m_request;

    auto* w = new QFutureWatcher<QPair<QImage, QImage>>(this);
    track(w);
    connect(w, &QFutureWatcher<QPair<QImage, QImage>>::finished, this,
            [this, w, token, regions, diffRegions] {
        m_pending.removeAll(w);
        const auto imgs = w->result();
        w->deleteLater();
        if (token != m_request) return;   // đã chọn trang khác
        m_view->setImages(imgs.first, imgs.second, regions, diffRegions);
        m_view->focusOn(m_focusTarget, m_focusKind);
    });
    w->setFuture(QtConcurrent::run([a, b, pa, pb, dpi] {
        QImage ia = pa >= 0 ? pdfcmp::renderPage(a, pa, dpi) : QImage();
        QImage ib = pb >= 0 ? pdfcmp::renderPage(b, pb, dpi) : QImage();
        return QPair<QImage, QImage>(ia, ib);
    }));
}

void CompareDialog::loadPageDetail() {
    if (!m_view->ready() || m_current < 0 || m_current >= m_result.pages.size()) return;
    const auto& page = m_result.pages[m_current];
    const QSizeF physical = page.sizeA.isEmpty() ? page.sizeB : page.sizeA;
    const int dpi = std::clamp(int(std::ceil(m_view->desiredDpi(physical))), 72, 600);
    if (dpi <= std::clamp(m_dpi->value(), 72, 200) + 10) return;
    const QRectF region = m_view->visibleRegion();
    if (region.isEmpty()) return;
    const int request = m_detailRequest;
    const int pageRequest = m_request;
    const QString a = m_pathA, b = m_pathB;
    const int pa = page.a, pb = page.b;
    auto* watcher = new QFutureWatcher<QPair<QImage, QImage>>(this);
    track(watcher);
    connect(watcher, &QFutureWatcher<QPair<QImage, QImage>>::finished, this,
            [this, watcher, request, pageRequest, region] {
        m_pending.removeAll(watcher);
        const auto images = watcher->result();
        watcher->deleteLater();
        if (request != m_detailRequest || pageRequest != m_request) return;
        m_view->setDetail(images.first, images.second, region);
    });
    watcher->setFuture(QtConcurrent::run([a, b, pa, pb, dpi, region] {
        return qMakePair(pa < 0 ? QImage() : pdfcmp::renderRegion(a, pa, dpi, region),
                         pb < 0 ? QImage() : pdfcmp::renderRegion(b, pb, dpi, region));
    }));
}

void CompareDialog::exportReport() {
    if (!m_result.ok) return;
    const QFileInfo revised(m_pathB);
    const QString suggested =
        QDir(revised.absolutePath())
            .filePath(QStringLiteral("%1 — comparison.pdf").arg(revised.completeBaseName()));
    const QString out = QFileDialog::getSaveFileName(this, QStringLiteral("Save comparison report"),
                                                     suggested, QStringLiteral("PDF files (*.pdf)"));
    if (out.isEmpty()) return;

    m_export->setEnabled(false);
    m_run->setEnabled(false);
    m_swap->setEnabled(false);
    m_progress->setVisible(true);
    m_summary->setText(QStringLiteral("Writing the report…"));

    const pdfcmp::Result r = m_result;
    const QString a = m_pathA, b = m_pathB;
    auto* w = new QFutureWatcher<QPair<QString, bool>>(this);
    track(w);
    connect(w, &QFutureWatcher<QPair<QString, bool>>::finished, this, [this, w, out] {
        m_pending.removeAll(w);
        const auto outcome = w->result();
        const QString err = outcome.first;
        w->deleteLater();
        if (outcome.second) invalidateComparison();
        m_progress->setVisible(false);
        m_export->setEnabled(m_result.ok);
        m_run->setEnabled(true);
        m_swap->setEnabled(true);
        if (err.isEmpty())
            m_summary->setText(QStringLiteral("Report saved: %1").arg(QDir::toNativeSeparators(out)));
        else
            m_summary->setText(QStringLiteral("Could not write the report: %1").arg(err));
        if (!m_result.ok && !outcome.second)
            m_summary->setText(m_summary->text() + QStringLiteral(" · Files changed. Press Compare to update the results."));
    });
    w->setFuture(QtConcurrent::run([r, a, b, out] {
        QString err;
        bool changed = false;
        const bool saved = pdfcmp::exportReport(r, a, b, out, &err, &changed);
        return qMakePair(saved ? QString() : err, changed);
    }));
}

bool CompareDialog::isOverlayMode() const { return m_view && m_view->mode() == DiffView::Overlay; }
bool CompareDialog::isSideBySideMode() const { return m_view && m_view->mode() == DiffView::Side; }
int CompareDialog::opacityValue() const { return m_opacity ? m_opacity->value() : -1; }
void CompareDialog::setFilesForTest(const QString& a, const QString& b) {
    m_editA->setText(QDir::toNativeSeparators(a));
    m_editB->setText(QDir::toNativeSeparators(b));
    m_pathA = a;
    m_pathB = b;
    m_userSwapped = false;
}
void CompareDialog::runCompareNow() { startCompare(); }
QWidget* CompareDialog::diffViewWidget() const { return m_view; }
double CompareDialog::currentZoom() const { return m_view ? m_view->zoom() : 1.0; }
QPointF CompareDialog::currentPan() const { return m_view ? m_view->pan() : QPointF(); }
bool CompareDialog::pageImagesReady() const { return m_view && m_view->ready(); }
bool CompareDialog::pageDetailReady() const { return m_view && m_view->detailReady(); }
QRectF CompareDialog::currentFocusRect() const { return m_view ? m_view->focusRect() : QRectF(); }
void CompareDialog::setSideBySideMode() {
    if (m_sideBySide) m_sideBySide->click();
}
void CompareDialog::setOverlayMode() {
    if (m_overlay) m_overlay->click();
}
void CompareDialog::setZoomForTest(double z) {
    if (m_view) m_view->setZoom(z);
}
void CompareDialog::focusViewOn(const QRectF& rect, int kind) {
    m_focusTarget = rect;
    m_focusKind = kind;
    m_view->focusOn(rect, kind);
}
