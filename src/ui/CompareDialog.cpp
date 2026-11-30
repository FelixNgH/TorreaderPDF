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
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>

// ══════════════════════════════════════════════════════════════════════════════
// Khung xem: cạnh nhau hoặc chồng lớp, có khoanh "mây" đỏ/xanh.
// ══════════════════════════════════════════════════════════════════════════════
class DiffView : public QWidget {
public:
    enum Mode { Side, Overlay };

    explicit DiffView(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(360, 260);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::OpenHandCursor);
    }

    void setImages(const QImage& a, const QImage& b, const QVector<QRectF>& regions) {
        m_a = a;
        m_b = b;
        m_regions = regions;
        m_zoom = 1.0;
        m_pan = QPointF();
        m_hi = -1;
        update();
    }
    void clear() {
        m_a = QImage();
        m_b = QImage();
        m_regions.clear();
        m_hi = -1;
        m_zoom = 1.0;
        m_pan = QPointF();
        update();
    }
    void setMode(Mode m) { m_mode = m; update(); }
    void setOpacity(int percent) { m_opacity = std::clamp(percent / 100.0, 0.0, 1.0); update(); }
    void setHighlight(int idx) { m_hi = idx; update(); }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QColor bg = palette().color(QPalette::Window);
        p.fillRect(rect(), bg.darker(115));

        if (m_a.isNull() && m_b.isNull()) {
            p.setPen(palette().color(QPalette::Mid));
            p.drawText(rect(), Qt::AlignCenter,
                       QStringLiteral("Pick two files and press Compare"));
            return;
        }

        const QRectF area = QRectF(rect()).adjusted(10, 10, -10, -26);
        const double gap = 14;
        const QColor red(214, 48, 48), blue(40, 104, 214);

        // m_zoom = 1 nghĩa là "vừa khung"; > 1 là phóng to do người dùng lăn chuột.
        auto fitScale = [&](const QSize& sz, const QRectF& box) {
            if (sz.isEmpty()) return 0.0;
            return std::min(box.width() / sz.width(), box.height() / sz.height()) * m_zoom;
        };
        auto place = [&](const QSize& sz, const QRectF& box, double s) {
            if (sz.isEmpty() || s <= 0) return QRectF();
            const double w = sz.width() * s, h = sz.height() * s;
            return QRectF(box.x() + (box.width() - w) / 2 + m_pan.x(),
                          box.y() + (box.height() - h) / 2 + m_pan.y(), w, h);
        };

        auto drawPage = [&](const QImage& img, const QRectF& r, const QColor& cloud,
                            bool withClouds = true) {
            if (r.isEmpty()) return;
            p.fillRect(r, Qt::white);
            p.drawImage(r, img);
            p.setPen(QPen(QColor(0, 0, 0, 40), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(r);
            if (!withClouds) return;
            for (int i = 0; i < m_regions.size(); ++i) {
                const QRectF& n = m_regions.at(i);
                QRectF t(r.x() + n.x() * r.width(), r.y() + n.y() * r.height(),
                         n.width() * r.width(), n.height() * r.height());
                t = t.adjusted(-3, -3, 3, 3);
                if (i == m_hi) {
                    QColor fill = cloud;
                    fill.setAlpha(38);
                    p.fillRect(t, fill);
                }
                pdfcmp::drawCloud(p, t, cloud, i == m_hi ? 2.6 : 1.5);
            }
        };

        if (m_mode == Side) {
            const double colW = (area.width() - gap) / 2.0;
            const QRectF boxA(area.x(), area.y(), colW, area.height());
            const QRectF boxB(area.x() + colW + gap, area.y(), colW, area.height());
            // Cùng một tỉ lệ cho hai bên để so trực tiếp được (kể cả khi khổ giấy khác).
            const double sA = fitScale(m_a.size(), boxA);
            const double sB = fitScale(m_b.size(), boxB);
            double s = 0.0;
            if (sA > 0 && sB > 0) s = std::min(sA, sB);
            else s = std::max(sA, sB);
            const QRectF ra = place(m_a.size(), boxA, s);
            const QRectF rb = place(m_b.size(), boxB, s);
            drawPage(m_a, ra, red);
            drawPage(m_b, rb, blue);
            p.setPen(palette().color(QPalette::WindowText));
            p.drawText(QRectF(boxA.x(), area.bottom() + 4, colW, 16), Qt::AlignLeft,
                       QStringLiteral("A — before"));
            p.drawText(QRectF(boxB.x(), area.bottom() + 4, colW, 16), Qt::AlignLeft,
                       QStringLiteral("B — after"));
        } else {
            const QSize sa = m_a.isNull() ? m_b.size() : m_a.size();
            const QSize sb = m_b.isNull() ? sa : m_b.size();
            const QRectF box(area.x(), area.y(), area.width(), area.height());
            double s = std::min(fitScale(sa, box), fitScale(sb, box));
            if (s <= 0) s = std::max(fitScale(sa, box), fitScale(sb, box));
            const QRectF ra = place(sa, box, s);
            const QRectF rb = place(sb, box, s);
            if (!m_a.isNull()) drawPage(m_a, ra, red, false);
            if (!m_b.isNull()) {
                p.save();
                p.setOpacity(m_opacity);
                p.fillRect(rb, Qt::white);
                p.drawImage(rb, m_b);
                p.restore();
            }
            // Mây vẽ SAU khi chồng lớp, nếu không ảnh B (50 % trắng) sẽ nuốt mất
            // mây đỏ của A. Đỏ ở ngoài, xanh ở trong để thấy cả hai cùng một chỗ.
            const QRectF base = m_b.isNull() ? ra : rb;
            if (!base.isEmpty()) {
                for (int i = 0; i < m_regions.size(); ++i) {
                    const QRectF& n = m_regions.at(i);
                    QRectF t(base.x() + n.x() * base.width(), base.y() + n.y() * base.height(),
                             n.width() * base.width(), n.height() * base.height());
                    if (i == m_hi) {
                        QColor fill(200, 120, 0);
                        fill.setAlpha(40);
                        p.fillRect(t.adjusted(-6, -6, 6, 6), fill);
                    }
                    pdfcmp::drawCloud(p, t.adjusted(-6, -6, 6, 6), red,
                                      i == m_hi ? 2.8 : 1.7);
                    pdfcmp::drawCloud(p, t.adjusted(-1, -1, 1, 1), blue,
                                      i == m_hi ? 2.2 : 1.3);
                }
            }
            p.setPen(palette().color(QPalette::WindowText));
            p.drawText(QRectF(area.x(), area.bottom() + 4, area.width(), 16), Qt::AlignLeft,
                       QStringLiteral("A on top of B — use the opacity slider"));
        }
    }

    void wheelEvent(QWheelEvent* e) override {
        const double step = e->angleDelta().y() > 0 ? 1.15 : 1 / 1.15;
        m_zoom = std::clamp(m_zoom * step, 0.15, 12.0);
        update();
        e->accept();
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            m_drag = true;
            m_last = e->pos();
            setCursor(Qt::ClosedHandCursor);
        }
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (!m_drag) return;
        m_pan += QPointF(e->pos() - m_last);
        m_last = e->pos();
        update();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        Q_UNUSED(e);
        m_drag = false;
        setCursor(Qt::OpenHandCursor);
    }

private:
    QImage m_a, m_b;
    QVector<QRectF> m_regions;
    Mode    m_mode = Side;
    double  m_opacity = 0.5;
    double  m_zoom = 1.0;
    QPointF m_pan;
    int     m_hi = -1;
    bool    m_drag = false;
    QPoint  m_last;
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
    m_editB->setPlaceholderText(QStringLiteral("revised file"));
    auto* bb = new QPushButton(QStringLiteral("Browse…"), this);
    files2->addWidget(lb);
    files2->addWidget(m_editB, 1);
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
    m_summary->setWordWrap(true);
    m_summary->setStyleSheet(dimStyle());
    root->addWidget(m_summary);

    // ── kết quả ────────────────────────────────────────────────────────────
    auto* split = new QSplitter(Qt::Horizontal, this);
    m_tree = new QTreeWidget(split);
    m_tree->setHeaderLabels({QStringLiteral("Differences"), QStringLiteral("Items")});
    m_tree->setRootIsDecorated(true);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_tree->setColumnWidth(1, 64);
    m_tree->setAlternatingRowColors(true);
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
    m_sideBySide->setChecked(true);
    auto* opLab = new QLabel(QStringLiteral("B opacity"), right);
    m_opacity = new QSlider(Qt::Horizontal, right);
    m_opacity->setRange(0, 100);
    m_opacity->setValue(50);
    m_opacity->setFixedWidth(150);
    m_opacity->setEnabled(false);
    modes->addWidget(m_sideBySide);
    modes->addWidget(m_overlay);
    modes->addStretch(1);
    modes->addWidget(opLab);
    modes->addWidget(m_opacity);
    rl->addLayout(modes);

    m_view = new DiffView(right);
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
    connect(m_tree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem* it, QTreeWidgetItem*) {
                if (!it) return;
                const int idx = it->data(0, Qt::UserRole).toInt();
                const int region = it->data(0, Qt::UserRole + 1).toInt();
                if (idx >= 0) {
                    if (idx != m_current) selectPage(idx);
                    m_view->setHighlight(region >= 0 ? region : -1);
                }
            });
}

void CompareDialog::browse(QLineEdit* target) {
    const QString start = QFileInfo(target->text()).absolutePath();
    const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Choose a PDF"), start,
                                                   QStringLiteral("PDF files (*.pdf)"));
    if (f.isEmpty()) return;
    target->setText(QDir::toNativeSeparators(f));
    target->setToolTip(f);
}

void CompareDialog::startCompare() {
    const QString a = m_editA->text().trimmed();
    const QString b = m_editB->text().trimmed();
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
    m_pathA = a;
    m_pathB = b;

    pdfcmp::Options o;
    o.dpi = m_dpi->value();
    o.bySheet = m_bySheet->isChecked();
    o.compareText = m_doText->isChecked();
    o.compareImages = m_doImage->isChecked();

    m_run->setEnabled(false);
    m_export->setEnabled(false);
    m_progress->setVisible(true);
    m_summary->setText(QStringLiteral("Comparing…"));
    m_tree->clear();
    m_view->clear();

    auto* w = new QFutureWatcher<pdfcmp::Result>(this);
    track(w);
    connect(w, &QFutureWatcher<pdfcmp::Result>::finished, this, [this, w] {
        m_pending.removeAll(w);
        m_result = w->result();
        w->deleteLater();
        m_progress->setVisible(false);
        m_run->setEnabled(true);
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
    m_summary->setText(
        QStringLiteral("%1 page(s) compared · paired by %2 · %3 page(s) differ · "
                       "+%4 −%5 ~%6 text · %7 graphic region(s) · %8 ms")
            .arg(m_result.pages.size())
            .arg(m_result.matchedBySheet ? QStringLiteral("sheet number") : QStringLiteral("order"))
            .arg(diffs)
            .arg(m_result.totalAdded)
            .arg(m_result.totalRemoved)
            .arg(m_result.totalChanged)
            .arg(m_result.totalRegions)
            .arg(m_result.elapsedMs));

    m_export->setEnabled(true);
    fillResults();

    // Mở trang khác biệt đầu tiên cho người dùng thấy ngay.
    for (int i = 0; i < m_result.pages.size(); ++i) {
        if (!m_result.pages.at(i).identical()) {
            selectPage(i);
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
}

void CompareDialog::fillResults() {
    m_tree->clear();
    for (int i = 0; i < m_result.pages.size(); ++i) {
        const pdfcmp::PageDiff& pd = m_result.pages.at(i);
        if (pd.identical()) continue;
        const QString sheet = pd.sheet.isEmpty() ? QString() : QStringLiteral("%1 · ").arg(pd.sheet);
        auto* it = new QTreeWidgetItem(m_tree);
        it->setText(0, QStringLiteral("%1Page %2 — +%3 −%4 ~%5%6")
                           .arg(sheet)
                           .arg(pd.a + 1)
                           .arg(pd.added)
                           .arg(pd.removed)
                           .arg(pd.changed)
                           .arg(pd.regions.isEmpty()
                                    ? QString()
                                    : QStringLiteral("  ·  %1 region(s)").arg(pd.regions.size())));
        it->setText(1, QString::number(pd.added + pd.removed + pd.changed + pd.regions.size()));
        it->setData(0, Qt::UserRole, i);
        it->setData(0, Qt::UserRole + 1, -1);

        for (int k = 0; k < pd.changes.size(); ++k) {
            const pdfcmp::Change& c = pd.changes.at(k);
            QString text;
            QColor col;
            if (c.kind == pdfcmp::Change::Added) {
                text = QStringLiteral("+  %1").arg(c.b);
                col = QColor(40, 104, 214);
            } else if (c.kind == pdfcmp::Change::Removed) {
                text = QStringLiteral("−  %1").arg(c.a);
                col = QColor(214, 48, 48);
            } else {
                text = QStringLiteral("~  %1  →  %2").arg(c.a, c.b);
                col = QColor(176, 116, 0);
            }
            auto* ci = new QTreeWidgetItem(it);
            ci->setText(0, text);
            ci->setForeground(0, col);
            ci->setData(0, Qt::UserRole, i);
            ci->setData(0, Qt::UserRole + 1, -1);
        }
        for (int k = 0; k < pd.regions.size(); ++k) {
            auto* ri = new QTreeWidgetItem(it);
            ri->setText(0, QStringLiteral("Region %1 — graphic differs").arg(k + 1));
            ri->setForeground(0, QColor(150, 90, 160));
            ri->setData(0, Qt::UserRole, i);
            ri->setData(0, Qt::UserRole + 1, k);
        }
    }

    if (!m_result.onlyA.isEmpty()) {
        auto* it = new QTreeWidgetItem(m_tree);
        it->setText(0, QStringLiteral("Only in A: %1").arg(m_result.onlyA.join(QStringLiteral(", "))));
        it->setForeground(0, QColor(214, 48, 48));
        it->setData(0, Qt::UserRole, -1);
        it->setData(0, Qt::UserRole + 1, -1);
    }
    if (!m_result.onlyB.isEmpty()) {
        auto* it = new QTreeWidgetItem(m_tree);
        it->setText(0, QStringLiteral("Only in B: %1").arg(m_result.onlyB.join(QStringLiteral(", "))));
        it->setForeground(0, QColor(40, 104, 214));
        it->setData(0, Qt::UserRole, -1);
        it->setData(0, Qt::UserRole + 1, -1);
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
    loadPageImages(resultIndex);
}

void CompareDialog::loadPageImages(int resultIndex) {
    const pdfcmp::PageDiff& pd = m_result.pages.at(resultIndex);
    const int dpi = std::clamp(m_dpi->value(), 72, 200);
    const QString a = m_pathA, b = m_pathB;
    const int pa = pd.a, pb = pd.b;
    const QVector<QRectF> regions = pd.regions;
    const int token = ++m_request;

    auto* w = new QFutureWatcher<QPair<QImage, QImage>>(this);
    track(w);
    connect(w, &QFutureWatcher<QPair<QImage, QImage>>::finished, this, [this, w, token, regions] {
        m_pending.removeAll(w);
        const auto imgs = w->result();
        w->deleteLater();
        if (token != m_request) return;   // đã chọn trang khác
        m_view->setImages(imgs.first, imgs.second, regions);
    });
    w->setFuture(QtConcurrent::run([a, b, pa, pb, dpi] {
        QImage ia = pa >= 0 ? pdfcmp::renderPage(a, pa, dpi) : QImage();
        QImage ib = pb >= 0 ? pdfcmp::renderPage(b, pb, dpi) : QImage();
        return QPair<QImage, QImage>(ia, ib);
    }));
}

void CompareDialog::exportReport() {
    if (!m_result.ok) return;
    const QFileInfo fa(m_pathA);
    const QString suggested =
        QDir(fa.absolutePath())
            .filePath(QStringLiteral("%1 — comparison.pdf").arg(fa.completeBaseName()));
    const QString out = QFileDialog::getSaveFileName(this, QStringLiteral("Save comparison report"),
                                                     suggested, QStringLiteral("PDF files (*.pdf)"));
    if (out.isEmpty()) return;

    m_export->setEnabled(false);
    m_progress->setVisible(true);
    m_summary->setText(QStringLiteral("Writing the report…"));

    const pdfcmp::Result r = m_result;
    const QString a = m_pathA, b = m_pathB;
    auto* w = new QFutureWatcher<QString>(this);
    track(w);
    connect(w, &QFutureWatcher<QString>::finished, this, [this, w, out] {
        m_pending.removeAll(w);
        const QString err = w->result();
        w->deleteLater();
        m_progress->setVisible(false);
        m_export->setEnabled(true);
        if (err.isEmpty())
            m_summary->setText(QStringLiteral("Report saved: %1").arg(QDir::toNativeSeparators(out)));
        else
            m_summary->setText(QStringLiteral("Could not write the report: %1").arg(err));
    });
    w->setFuture(QtConcurrent::run([r, a, b, out] {
        QString err;
        return pdfcmp::exportReport(r, a, b, out, &err) ? QString() : err;
    }));
}
