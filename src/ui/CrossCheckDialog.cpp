#include "CrossCheckDialog.h"
#include "MainWindow.h"
#include "core/PdfDocument.h"
#include "core/PdfiumLock.h"
#include "core/ProcessPools.h"
#include "core/WorkerPriority.h"
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QThread>
#include <QThreadPool>
#include <QTreeWidget>
#include <QUndoCommand>
#include <QUndoStack>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent>
#include <fpdf_edit.h>
#include <fpdf_annot.h>
#include <algorithm>
#include <cmath>
#ifdef _WIN32
#include <psapi.h>
#endif

using namespace crosscheck;
namespace {
QThreadPool* xcPool() {
    // DE 22/12: pool song suot tien trinh (core/ProcessPools.h), khong static-destroy.
    static QThreadPool* const pool = [] {
        auto* p = new QThreadPool;
        p->setMaxThreadCount(1);
        p->setThreadPriority(tr::core::workerPriority());   // DE 30/12 12h35 muc 4: khong Low
        tr::core::registerProcessPool(p);
        return p;
    }();
    return pool;
}
QString now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
Pair makePair(const QVector<Pair>& pairs) {
    Pair p; p.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (const auto& pair : pairs) p.number = std::max(p.number, pair.number + 1);
    p.creator = qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER", "User"));
    p.created = p.modified = now(); return p;
}
class Change : public QUndoCommand {
public:
    Change(std::function<void(bool)> apply, const QString& label) : QUndoCommand(label), m_apply(std::move(apply)) {}
    void undo() override { m_apply(false); }
    void redo() override { m_apply(true); }
private:
    std::function<void(bool)> m_apply;
};
struct OpenResult { Project project; QVector<CrossCheckPage> pagesA, pagesB; QString error; };
struct ImageResult { QImage image; QString error; };
}
struct CrossCheckEngine {
    std::shared_ptr<QTemporaryDir> extracted;
    std::unique_ptr<PdfDocument> a, b;
    std::atomic<bool> cancelled{false};
    OpenResult open(const QString& pathA, const QString& pathB, const QString& projectPath) {
        OpenResult result;
        if (!projectPath.isEmpty()) {
            if (!crosscheck::load(projectPath, &result.project, &result.error)) return result;
        } else { result.project.pathA = pathA; result.project.pathB = pathB;
            result.project.nameA = QFileInfo(pathA).fileName(); result.project.nameB = QFileInfo(pathB).fileName(); }
        a = std::make_unique<PdfDocument>(); b = std::make_unique<PdfDocument>();
        extracted = result.project.extracted;
        if (!a->open(result.project.pathA) || !b->open(result.project.pathB)) {
            result.error = "Cannot open both PDFs. Encrypted files must be unlocked first."; return result;
        }
        auto metadata = [&](PdfDocument& doc, QVector<CrossCheckPage>& pages) {
            for (int i = 0; i < doc.pageCount(); ++i) {
                if (cancelled) { result.error = "Opening cancelled"; return; }
                // All PDFium calls stay on this worker. DeviceToPage also handles nonzero crop origins and /Rotate.
                QMutexLocker lock(&s_pdfiumMutex);
                TR_HOLDER_TAG();
                FPDF_PAGE page = FPDF_LoadPage(doc.raw(), i);
                if (!page) { result.error = QString("Cannot read page %1").arg(i + 1); return; }
                CrossCheckPage meta; meta.size = QSizeF(FPDF_GetPageWidth(page), FPDF_GetPageHeight(page));
                double x0, y0, x1, y1, x2, y2;
                const bool ok = FPDF_DeviceToPage(page, 0, 0, 1000000, 1000000, 0, 0, 0, &x0, &y0) &&
                    FPDF_DeviceToPage(page, 0, 0, 1000000, 1000000, 0, 1000000, 0, &x1, &y1) &&
                    FPDF_DeviceToPage(page, 0, 0, 1000000, 1000000, 0, 0, 1000000, &x2, &y2);
                FPDF_ClosePage(page);
                bool invertible = false;
                meta.pdfToNorm = QTransform(x1 - x0, y1 - y0, x2 - x0, y2 - y0, x0, y0).inverted(&invertible);
                if (!ok || !invertible || meta.size.isEmpty()) { result.error = "Invalid PDF page geometry"; return; }
                pages.append(meta);
            }
        };
        metadata(*a, result.pagesA);
        if (result.error.isEmpty()) metadata(*b, result.pagesB);
        for (const auto& pair : result.project.pairs) {
            auto valid = [](const Pin& pin, const QVector<CrossCheckPage>& pages) {
                if (!pin.present()) return true;
                if (pin.page >= pages.size()) return false;
                const QPointF norm = pages[pin.page].pdfToNorm.map(pin.point);
                return norm.x() >= -0.0001 && norm.x() <= 1.0001 && norm.y() >= -0.0001 && norm.y() <= 1.0001;
            };
            if (!valid(pair.a, result.pagesA) || !valid(pair.b, result.pagesB)) result.error = "Project contains a pin outside its PDF page";
        }
        if (result.project.viewA.page >= result.pagesA.size() || result.project.viewB.page >= result.pagesB.size()) result.error = "Project view page is outside its PDF";
        return result;
    }
    ImageResult image(bool sideB, int index) {
        ImageResult result;
        if (cancelled) return result;
        auto& doc = sideB ? b : a;
        if (!doc || !doc->isOpen()) { result.error = "No PDF is open"; return result; }
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        FPDF_PAGE page = FPDF_LoadPage(doc->raw(), index);
        if (!page) { result.error = "Cannot render PDF page"; return result; }
        const double w = FPDF_GetPageWidth(page), h = FPDF_GetPageHeight(page);
        const double scale = std::min(2.0, 1800.0 / std::max(w, h));
        const int iw = std::max(1, qRound(w * scale)), ih = std::max(1, qRound(h * scale));
        result.image = QImage(iw, ih, QImage::Format_ARGB32); result.image.fill(Qt::white);
        FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(iw, ih, FPDFBitmap_BGRA, result.image.bits(), int(result.image.bytesPerLine()));
        if (bitmap) { FPDF_RenderPageBitmap(bitmap, page, 0, 0, iw, ih, 0, FPDF_ANNOT); FPDFBitmap_Destroy(bitmap); }
        else { result.error = "Cannot allocate PDF bitmap"; result.image = {}; }
        FPDF_ClosePage(page); return result;
    }
};

CrossCheckPane::CrossCheckPane(bool sideB, QWidget* parent) : QAbstractScrollArea(parent), m_sideB(sideB) {
    setObjectName(sideB ? "crossCheckPaneB" : "crossCheckPaneA");
    setMinimumSize(180, 180); setFocusPolicy(Qt::StrongFocus); viewport()->setMouseTracking(true);
    // Stable viewport geometry is necessary for exact saved-center restoration;
    // AsNeeded changes the viewport again after a zoom/restore has positioned it.
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    m_images.setMaxCost(72 * 1024); // KiB, bounded separately for each side
    m_requestTimer.setSingleShot(true); m_requestTimer.setInterval(15);
    connect(&m_requestTimer, &QTimer::timeout, this, &CrossCheckPane::requestVisible);
    for (auto* bar : {horizontalScrollBar(), verticalScrollBar()}) connect(bar, &QScrollBar::valueChanged, this, [this] {
        viewport()->update(); m_requestTimer.start(); emit viewChanged();
    });
}
void CrossCheckPane::setPages(const QVector<CrossCheckPage>& pages) {
    m_pages = pages; m_images.clear(); m_failed.clear(); m_rendering = false;
    relayout(); fitWidth();
}
void CrossCheckPane::setPairs(const QVector<Pair>& pairs, const QString& selected) { m_pairs = pairs; m_selected = selected; viewport()->update(); }
QRectF CrossCheckPane::pageRect(int page) const {
    if (page < 0 || page >= m_pages.size()) return {};
    const auto size = m_pages[page].size * m_zoom;
    return QRectF(std::max(24.0, (m_width - size.width()) / 2) - horizontalScrollBar()->value(),
        m_tops[page] - verticalScrollBar()->value(), size.width(), size.height());
}
void CrossCheckPane::relayout() {
    m_tops.clear(); m_height = 24; m_width = viewport()->width();
    for (const auto& page : m_pages) { m_tops.append(m_height); m_height += page.size.height() * m_zoom + 24; m_width = std::max(m_width, page.size.width() * m_zoom + 48); }
    horizontalScrollBar()->setRange(0, std::max(0, int(std::ceil(m_width)) - viewport()->width()));
    verticalScrollBar()->setRange(0, std::max(0, int(std::ceil(m_height)) - viewport()->height()));
    horizontalScrollBar()->setPageStep(viewport()->width()); verticalScrollBar()->setPageStep(viewport()->height());
    viewport()->update(); m_requestTimer.start();
}
QPointF CrossCheckPane::pinViewport(const Pin& pin) const {
    if (!pin.present() || pin.page >= m_pages.size()) return QPointF(-1e6, -1e6);
    const auto rect = pageRect(pin.page); const auto norm = m_pages[pin.page].pdfToNorm.map(pin.point);
    return rect.topLeft() + QPointF(norm.x() * rect.width(), norm.y() * rect.height());
}
QPointF CrossCheckPane::pdfAt(int page, const QPointF& normalized) const { return m_pages[page].pdfToNorm.inverted().map(normalized); }
void CrossCheckPane::paintEvent(QPaintEvent*) {
    QPainter p(viewport()); p.fillRect(viewport()->rect(), palette().color(QPalette::Dark));
    p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    if (m_pages.isEmpty()) { p.setPen(palette().color(QPalette::BrightText)); p.drawText(viewport()->rect(), Qt::AlignCenter, "Choose two PDFs to begin"); return; }
    bool missing = false;
    for (int i = 0; i < m_pages.size(); ++i) {
        const auto r = pageRect(i); if (!r.intersects(viewport()->rect())) continue;
        p.fillRect(r, Qt::white);
        if (const auto* image = m_images.object(i)) p.drawImage(r, *image);
        else { p.setPen(Qt::darkGray); p.drawText(r, Qt::AlignCenter, m_failed.contains(i) ? "Page unavailable" : "Rendering page..."); missing = true; }
        p.setPen(QColor("#aeb4bf")); p.setBrush(Qt::NoBrush); p.drawRect(r);
    }
    for (const auto& pair : m_pairs) {
        const Pin& pin = m_sideB ? pair.b : pair.a;
        if (!pin.present()) continue;
        const auto point = pinViewport(pin);
        if (!viewport()->rect().adjusted(-20, -20, 20, 20).contains(point.toPoint())) continue;
        const bool selected = pair.id == m_selected;
        p.setPen(QPen(selected ? QColor("#fbbf24") : QColor(Qt::white), selected ? 4 : 2)); p.setBrush(pair.color());
        p.drawEllipse(point, 15, 15);
        QFont f = font(); f.setBold(true); f.setPixelSize(pair.number > 99 ? 10 : 12); p.setFont(f); p.setPen(Qt::white);
        p.drawText(QRectF(point.x() - 17, point.y() - 13, 34, 26), Qt::AlignCenter, QString::number(pair.number).rightJustified(2, '0'));
        if (!pair.a.present() || !pair.b.present()) {
            const QRectF label(point.x() + 18, point.y() - 10, 74, 21);
            p.fillRect(label, pair.color()); p.setPen(Qt::white); f.setPixelSize(10); p.setFont(f); p.drawText(label, Qt::AlignCenter, "Unpaired");
        }
    }
    if (missing && !m_rendering && !m_requestTimer.isActive()) m_requestTimer.start();
}
void CrossCheckPane::requestVisible() {
    if (m_rendering) return;
    int best = -1; double distance = 1e20;
    for (int i = 0; i < m_pages.size(); ++i) {
        const auto r = pageRect(i);
        if (!r.intersects(viewport()->rect()) || m_images.contains(i) || m_failed.contains(i)) continue;
        const auto d = std::abs(r.center().y() - viewport()->height() / 2.0);
        if (d < distance) { best = i; distance = d; }
    }
    if (best >= 0) { m_rendering = true; emit renderRequested(best); }
}
void CrossCheckPane::acceptImage(int page, const QImage& image, const QString& error) {
    m_rendering = false;
    if (!image.isNull()) m_images.insert(page, new QImage(image), int(image.sizeInBytes() / 1024 + 1));
    else if (!error.isEmpty()) m_failed.insert(page);
    viewport()->update(); m_requestTimer.start();
}
void CrossCheckPane::jump(const Pin& pin) {
    if (!pin.present() || pin.page >= m_pages.size()) return;
    const auto pt = pinViewport(pin);
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() + qRound(pt.x() - viewport()->width() / 2.0));
    verticalScrollBar()->setValue(verticalScrollBar()->value() + qRound(pt.y() - viewport()->height() / 2.0));
    viewport()->update(); m_requestTimer.start(); emit viewChanged();
}
ViewState CrossCheckPane::viewState() const {
    ViewState v; v.zoom = m_zoom; v.center = {0.5, 0.5};
    if (m_pages.isEmpty()) return v;
    const double cy = viewport()->height() / 2.0;
    double distance = 1e20;
    for (int i = 0; i < m_pages.size(); ++i) {
        const auto r = pageRect(i); const auto d = std::abs(std::clamp(cy, r.top(), r.bottom()) - cy);
        if (d < distance) { distance = d; v.page = i;
            v.center = QPointF(std::clamp((viewport()->width() / 2.0 - r.x()) / r.width(), 0.0, 1.0), std::clamp((cy - r.y()) / r.height(), 0.0, 1.0)); }
    }
    return v;
}
void CrossCheckPane::restore(const ViewState& v) {
    if (m_pages.isEmpty()) return;
    m_zoom = std::clamp(v.zoom, 0.1, 8.0); relayout();
    const int page = std::clamp(v.page, 0, int(m_pages.size()) - 1);
    jump({page, pdfAt(page, v.center)});
}
void CrossCheckPane::setZoom(double zoom) { auto state = viewState(); state.zoom = zoom; restore(state); }
void CrossCheckPane::fitWidth() {
    if (m_pages.isEmpty()) return;
    const auto state = viewState(); setZoom(std::clamp((viewport()->width() - 48.0) / m_pages[state.page].size.width(), 0.1, 8.0));
}
void CrossCheckPane::resizeEvent(QResizeEvent* e) { QAbstractScrollArea::resizeEvent(e); relayout(); }
void CrossCheckPane::mousePressEvent(QMouseEvent* e) {
    setFocus();
    if (e->button() == Qt::LeftButton) {
        if (!linkMode) for (auto it = m_pairs.crbegin(); it != m_pairs.crend(); ++it) {
            const auto& pin = m_sideB ? it->b : it->a;
            if (pin.present() && QLineF(pinViewport(pin), e->position()).length() <= 19) { emit pairClicked(it->id); return; }
        }
        if (linkMode) {
            for (int i = 0; i < m_pages.size(); ++i) {
                const auto r = pageRect(i);
                if (r.contains(e->position())) { const auto pt = e->position() - r.topLeft(); emit pinPlaced(i, pdfAt(i, {pt.x() / r.width(), pt.y() / r.height()})); return; }
            }
        }
    }
    if (e->button() == Qt::MiddleButton || (!linkMode && e->button() == Qt::LeftButton)) { m_dragging = true; m_last = e->position().toPoint(); viewport()->setCursor(Qt::ClosedHandCursor); }
}
void CrossCheckPane::mouseMoveEvent(QMouseEvent* e) {
    if (m_dragging) { const auto point = e->position().toPoint(); const auto delta = point - m_last; m_last = point;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x()); verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y()); }
    else viewport()->setCursor(linkMode ? Qt::CrossCursor : Qt::OpenHandCursor);
}
void CrossCheckPane::mouseReleaseEvent(QMouseEvent*) { m_dragging = false; viewport()->setCursor(linkMode ? Qt::CrossCursor : Qt::OpenHandCursor); }
void CrossCheckPane::wheelEvent(QWheelEvent* e) {
    if (e->modifiers() & Qt::ControlModifier) { setZoom(m_zoom * (e->angleDelta().y() > 0 ? 1.15 : 1 / 1.15)); e->accept(); }
    else QAbstractScrollArea::wheelEvent(e);
}

CrossCheckDialog::CrossCheckDialog(const QStringList& openPaths, QWidget* parent) : QDialog(parent) {
    setObjectName("crossCheckDialog"); setWindowTitle("Cross-Check — TorReader PDF"); resize(1560, 900);
    setWindowFlag(Qt::WindowMaximizeButtonHint); m_undo = new QUndoStack(this);
    auto* root = new QVBoxLayout(this);
    auto* tools = new QHBoxLayout;
    auto button = [this, tools](const QString& text, const QString& name, auto callback) {
        auto* b = new QPushButton(text, this); b->setObjectName(name); tools->addWidget(b); connect(b, &QPushButton::clicked, this, callback); return b;
    };
    button("Choose PDFs...", "xcChoosePdfs", [this] {
        if (m_busy || !confirmDiscard()) return;
        const auto files = QFileDialog::getOpenFileNames(this, "Choose two PDFs", {}, "PDF files (*.pdf)");
        if (files.size() == 2) openPdfs(files[0], files[1]); else if (!files.isEmpty()) reportError("Choose exactly two PDFs.");
    });
    if (openPaths.size() >= 2) button("Use open tabs", "xcUseTabs", [this, openPaths] {
        if (m_busy || !confirmDiscard()) return;
        bool ok = false;
        const auto a = QInputDialog::getItem(this, "Cross-Check", "PDF A (original file on disk)", openPaths, 0, false, &ok);
        if (!ok) return;
        QStringList others = openPaths; others.removeAll(a);
        const auto b = QInputDialog::getItem(this, "Cross-Check", "PDF B (original file on disk)", others, 0, false, &ok);
        if (ok && !b.isEmpty()) openPdfs(a, b);
    });
    button("Open .pdft...", "xcOpenProject", [this] {
        if (m_busy || !confirmDiscard()) return;
        const auto path = QFileDialog::getOpenFileName(this, "Open Cross-Check project", {}, "Cross-Check project (*.pdft)");
        if (!path.isEmpty()) openProject(path);
    });
    button("Save .pdft...", "xcSaveProject", [this] {
        if (m_busy || m_project.pathA.isEmpty()) return;
        auto path = QFileDialog::getSaveFileName(this, "Save Cross-Check project", m_projectPath, "Cross-Check project (*.pdft)");
        if (path.isEmpty()) return; if (!path.endsWith(".pdft", Qt::CaseInsensitive)) path += ".pdft"; saveProject(path);
    });
    m_link = button("Link Pin", "xcLinkPin", [this] {
        m_a->linkMode = m_b->linkMode = m_link->isChecked(); m_replaceSide = -1;
        if (!m_link->isChecked()) m_pending.clear();
        m_message->setText(m_link->isChecked() ? "Click PDF A or B, then the matching point on the other side. Click Link Pin again to finish." : "Click a pair or a pin to jump both sides. Scroll and zoom remain independent.");
    });
    m_link->setCheckable(true); m_link->setToolTip("Place a pin, then its linked pin on the other PDF. A single pin is kept as Unpaired.");
    auto* undo = button("Undo", "xcUndo", [this] { if (!m_busy) m_undo->undo(); });
    auto* redo = button("Redo", "xcRedo", [this] { if (!m_busy) m_undo->redo(); });
    undo->setEnabled(false); redo->setEnabled(false);
    connect(m_undo, &QUndoStack::canUndoChanged, undo, &QPushButton::setEnabled);
    connect(m_undo, &QUndoStack::canRedoChanged, redo, &QPushButton::setEnabled);
    button("Export table...", "xcExportTable", [this] {
        if (m_busy || m_project.pathA.isEmpty()) return;
        QString filter;
        auto path = QFileDialog::getSaveFileName(this, "Export all pin pairs", {}, "Excel workbook (*.xlsx);;CSV (*.csv)", &filter);
        if (path.isEmpty()) return;
        const bool xlsx = filter.contains("xlsx"); const QString suffix = xlsx ? ".xlsx" : ".csv";
        if (!path.endsWith(suffix, Qt::CaseInsensitive)) path += suffix; exportFiles(path, xlsx ? 1 : 0);
    });
    button("Export annotated PDFs...", "xcExportPdfs", [this] {
        if (m_busy || m_project.pathA.isEmpty()) return;
        const auto dir = QFileDialog::getExistingDirectory(this, "Choose a folder for A_annotated.pdf and B_annotated.pdf");
        if (dir.isEmpty()) return;
        if ((QFileInfo::exists(dir + "/A_annotated.pdf") || QFileInfo::exists(dir + "/B_annotated.pdf")) &&
            QMessageBox::question(this, "Replace exported copies?", "Replace the existing annotated PDF copies in this folder?") != QMessageBox::Yes) return;
        exportFiles(dir, 2);
    });
    tools->addStretch(); root->addLayout(tools);
    auto* split = new QSplitter(this); split->setObjectName("xcSplitter");
    auto addPane = [this, split](bool sideB) {
        auto* box = new QWidget(split); auto* v = new QVBoxLayout(box); v->setContentsMargins(0, 0, 0, 0);
        auto* caption = new QLabel(sideB ? "B — Choose a PDF" : "A — Choose a PDF", box); caption->setObjectName(sideB ? "xcNameB" : "xcNameA"); caption->setTextFormat(Qt::PlainText); v->addWidget(caption);
        auto* row = new QHBoxLayout; row->addWidget(new QLabel("Page", box));
        auto* page = new QSpinBox(box); page->setObjectName(sideB ? "xcPageB" : "xcPageA"); page->setRange(1, 1); row->addWidget(page);
        auto* zoom = new QDoubleSpinBox(box); zoom->setObjectName(sideB ? "xcZoomB" : "xcZoomA"); zoom->setRange(10, 800); zoom->setSuffix(" %"); zoom->setDecimals(1); zoom->setSingleStep(10); row->addWidget(zoom);
        auto* fit = new QPushButton("Fit width", box); row->addWidget(fit); row->addStretch(); v->addLayout(row);
        auto* pane = new CrossCheckPane(sideB, box); v->addWidget(pane);
        connect(pane, &CrossCheckPane::renderRequested, this, [this, sideB](int i) { render(sideB, i); });
        connect(pane, &CrossCheckPane::pairClicked, this, [this](const QString& id) { select(id); });
        connect(pane, &CrossCheckPane::pinPlaced, this, [this, sideB](int p, QPointF pt) { place(sideB, p, pt); });
        connect(fit, &QPushButton::clicked, pane, &CrossCheckPane::fitWidth);
        connect(zoom, &QDoubleSpinBox::valueChanged, pane, [pane](double z) { pane->setZoom(z / 100); });
        connect(page, &QSpinBox::valueChanged, pane, [pane](int i) { if (i <= pane->pageCount()) pane->jump({i - 1, pane->pdfAt(i - 1, {0.5, 0.5})}); });
        connect(pane, &CrossCheckPane::viewChanged, this, [this, pane, page, zoom] {
            const auto state = pane->viewState(); QSignalBlocker blockPage(page), blockZoom(zoom);
            page->setRange(1, std::max(1, pane->pageCount())); page->setValue(state.page + 1); zoom->setValue(state.zoom * 100);
            m_viewDirty = true; updateTitle();
        });
        return pane;
    };
    m_a = addPane(false); m_b = addPane(true);
    auto* panel = new QWidget(split); panel->setMinimumWidth(300); auto* pv = new QVBoxLayout(panel); pv->setContentsMargins(4, 0, 0, 0);
    auto* filters = new QHBoxLayout; filters->addWidget(new QLabel("Pin pairs", panel));
    m_filter = new QComboBox(panel); m_filter->setObjectName("xcFilter"); m_filter->addItems({"All", "Match", "Mismatch", "Needs review", "Unpaired"}); filters->addWidget(m_filter); pv->addLayout(filters);
    m_table = new QTreeWidget(panel); m_table->setObjectName("xcPairs"); m_table->setColumnCount(6);
    m_table->setHeaderLabels({"#", "Content", "Page A", "Page B", "Status", "Notes"}); m_table->setRootIsDecorated(false); m_table->setAlternatingRowColors(true);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection); m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    m_table->header()->setStretchLastSection(false); m_table->header()->setSectionResizeMode(QHeaderView::Interactive);
    const int widths[] = {42, 130, 54, 54, 105, 150}; for (int c = 0; c < 6; ++c) m_table->setColumnWidth(c, widths[c]);
    pv->addWidget(m_table);
    auto* statusRow = new QHBoxLayout; statusRow->addWidget(new QLabel("Status", panel)); m_status = new QComboBox(panel);
    m_status->setObjectName("xcStatus"); m_status->addItems({"Match", "Mismatch", "Needs review"}); m_status->setCurrentIndex(2); statusRow->addWidget(m_status); pv->addLayout(statusRow);
    auto* actions = new QHBoxLayout;
    auto pairButton = [this, panel, &actions](const QString& name, auto callback) { auto* b = new QPushButton(name, panel); actions->addWidget(b); connect(b, &QPushButton::clicked, this, callback); };
    pairButton("Relink A", [this] { if (selectedIndex() < 0 || m_busy) return; m_replaceSide = 0; m_link->setChecked(true); m_a->linkMode = m_b->linkMode = true; m_message->setText("Click the new position in PDF A."); });
    pairButton("Relink B", [this] { if (selectedIndex() < 0 || m_busy) return; m_replaceSide = 1; m_link->setChecked(true); m_a->linkMode = m_b->linkMode = true; m_message->setText("Click the new position in PDF B."); });
    pairButton("Delete", [this] { const int i = selectedIndex(); if (i < 0 || m_busy) return; auto pairs = m_project.pairs; pairs.removeAt(i); commit(pairs, "Delete pair"); });
    pv->addLayout(actions);
    auto* mergeRow = new QHBoxLayout; actions = mergeRow;
    pairButton("Unpair", [this] {
        const int i = selectedIndex(); if (i < 0 || m_busy) return;
        auto pairs = m_project.pairs; if (!pairs[i].a.present() || !pairs[i].b.present()) return;
        auto other = makePair(pairs); other.b = pairs[i].b; other.title = pairs[i].title; other.note = pairs[i].note; other.status = pairs[i].status;
        pairs[i].b = {}; pairs[i].modified = now(); pairs.append(other); commit(pairs, "Unpair pins");
    });
    pairButton("Merge unpaired...", [this] {
        const int i = selectedIndex(); if (i < 0 || m_busy) return;
        const auto& current = m_project.pairs[i]; if (current.a.present() && current.b.present()) return;
        QStringList choices; QVector<int> indices;
        for (int j = 0; j < m_project.pairs.size(); ++j) {
            const auto& p = m_project.pairs[j];
            if (j != i && p.a.present() != current.a.present() && p.b.present() != current.b.present()) { choices.append(QString("%1 — %2").arg(p.number).arg(p.title)); indices.append(j); }
        }
        if (choices.isEmpty()) { m_message->setText("No complementary unpaired pin is available."); return; }
        bool ok; const auto choice = QInputDialog::getItem(this, "Merge pins", "Pair with", choices, 0, false, &ok); if (!ok) return;
        const int j = indices[choices.indexOf(choice)]; auto pairs = m_project.pairs;
        if (!pairs[i].a.present()) pairs[i].a = pairs[j].a; else pairs[i].b = pairs[j].b;
        if (!pairs[j].note.isEmpty()) pairs[i].note += (pairs[i].note.isEmpty() ? QString() : "\n") + pairs[j].note;
        pairs[i].modified = now(); pairs.removeAt(j); commit(pairs, "Merge pins");
    });
    pv->addLayout(mergeRow);
    auto* hint = new QLabel("Double-click #, Content or Notes to edit.\nN / P: next / previous pair. Ctrl+wheel: zoom.\nDrag to pan; each PDF scrolls independently.", panel); hint->setWordWrap(true); pv->addWidget(hint);
    split->setSizes({500, 500, 550}); root->addWidget(split, 1);
    m_message = new QLabel("Choose two PDFs or use open tabs to begin.", this); m_message->setTextFormat(Qt::PlainText); m_message->setWordWrap(true); root->addWidget(m_message);
    connect(m_filter, &QComboBox::currentIndexChanged, this, [this] { rebuild(); });
    connect(m_status, &QComboBox::activated, this, [this](int status) { const int i = selectedIndex(); if (i < 0 || m_busy) return; auto pairs = m_project.pairs; pairs[i].status = Status(status); pairs[i].modified = now(); commit(pairs, "Change status"); });
    connect(m_table, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) { if (!m_rebuilding && item) select(item->data(0, Qt::UserRole).toString()); });
    connect(m_table, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) { if (!m_rebuilding && item) select(item->data(0, Qt::UserRole).toString()); });
    connect(m_table, &QTreeWidget::itemChanged, this, &CrossCheckDialog::editItem);
    connect(m_undo, &QUndoStack::cleanChanged, this, [this] { updateTitle(); });
    auto shortcut = [this](const QKeySequence& key, auto fn) { auto* s = new QShortcut(key, this); s->setContext(Qt::WidgetWithChildrenShortcut); connect(s, &QShortcut::activated, this, fn); };
    // Plain N/P belong to the reading/list widgets. A dialog-wide shortcut would
    // swallow those letters while users type Content or Notes in an editor.
    for (auto* target : {static_cast<QWidget*>(m_table), static_cast<QWidget*>(m_a), static_cast<QWidget*>(m_b)}) {
        auto* next = new QShortcut(QKeySequence("N"), target); next->setContext(Qt::WidgetShortcut);
        auto* previous = new QShortcut(QKeySequence("P"), target); previous->setContext(Qt::WidgetShortcut);
        connect(next, &QShortcut::activated, this, [this] { navigate(1); });
        connect(previous, &QShortcut::activated, this, [this] { navigate(-1); });
    }
    shortcut(QKeySequence::Undo, [this] { if (!m_busy) m_undo->undo(); }); shortcut(QKeySequence::Redo, [this] { if (!m_busy) m_undo->redo(); });
    shortcut(QKeySequence::Save, [this] { if (!m_busy) { if (!m_projectPath.isEmpty()) saveProject(m_projectPath); else findChild<QPushButton*>("xcSaveProject")->click(); } });
}
CrossCheckDialog::~CrossCheckDialog() {
    if (m_engine) { m_engine->cancelled = true; auto engine = std::move(m_engine); (void)QtConcurrent::run(xcPool(), [engine] {}); }
}
void CrossCheckDialog::openPdfs(const QString& a, const QString& b) { if (!m_busy) startOpen(a, b, {}); }
void CrossCheckDialog::openProject(const QString& path) { if (!m_busy) startOpen({}, {}, path); }
void CrossCheckDialog::startOpen(const QString& a, const QString& b, const QString& project) {
    setBusy(true, "Opening PDFs in the background...");
    auto engine = std::make_shared<CrossCheckEngine>();
    auto* watcher = new QFutureWatcher<OpenResult>(this);
    connect(watcher, &QFutureWatcher<OpenResult>::finished, this, [this, watcher, engine, project] {
        auto r = watcher->result(); watcher->deleteLater();
        if (!r.error.isEmpty()) { setBusy(false, "Open failed"); reportError(r.error); return; }
        if (m_engine) { m_engine->cancelled = true; auto old = std::move(m_engine); (void)QtConcurrent::run(xcPool(), [old] {}); }
        m_engine = engine; m_project = r.project; m_projectPath = project; m_selected.clear(); m_pending.clear(); m_replaceSide = -1;
        m_link->setChecked(false); m_a->linkMode = m_b->linkMode = false;
        m_a->setPages(r.pagesA); m_b->setPages(r.pagesB);
        if (!project.isEmpty()) { m_a->restore(m_project.viewA); m_b->restore(m_project.viewB); }
        findChild<QLabel*>("xcNameA")->setText("A — " + m_project.nameA); findChild<QLabel*>("xcNameB")->setText("B — " + m_project.nameB);
        m_undo->clear(); m_viewDirty = false; rebuild(); setBusy(false, "Ready. Link Pin to create pairs; click a pair to jump both PDFs."); updateTitle();
    });
    watcher->setFuture(QtConcurrent::run(xcPool(), [engine, a, b, project] { return engine->open(a, b, project); }));
}
void CrossCheckDialog::render(bool sideB, int page) {
    auto* pane = sideB ? m_b : m_a;
    if (!m_engine) { pane->acceptImage(page, {}, "No document"); return; }
    auto engine = m_engine; auto* watcher = new QFutureWatcher<ImageResult>(this);
    connect(watcher, &QFutureWatcher<ImageResult>::finished, this, [this, watcher, pane, engine, page] {
        const auto r = watcher->result(); watcher->deleteLater();
        if (m_engine == engine) { pane->acceptImage(page, r.image, r.error); if (!r.error.isEmpty()) reportError(r.error); }
    });
    watcher->setFuture(QtConcurrent::run(xcPool(), [engine, sideB, page] { return engine->image(sideB, page); }));
}
int CrossCheckDialog::selectedIndex() const { for (int i = 0; i < m_project.pairs.size(); ++i) if (m_project.pairs[i].id == m_selected) return i; return -1; }
void CrossCheckDialog::place(bool sideB, int page, const QPointF& point) {
    if (m_busy || !m_engine) return;
    auto pairs = m_project.pairs; int i = -1;
    if (m_replaceSide >= 0) { if (int(sideB) != m_replaceSide) return; i = selectedIndex(); }
    else for (int j = 0; j < pairs.size(); ++j) if (pairs[j].id == m_pending && !(sideB ? pairs[j].b : pairs[j].a).present()) { i = j; break; }
    if (i < 0) { pairs.append(makePair(pairs)); i = pairs.size() - 1; }
    (sideB ? pairs[i].b : pairs[i].a) = Pin{page, point}; pairs[i].modified = now();
    m_pending = m_selected = pairs[i].id;
    if (pairs[i].a.present() && pairs[i].b.present()) m_pending.clear();
    const bool replacing = m_replaceSide >= 0;
    m_replaceSide = -1; commit(pairs, replacing ? "Relink pin" : "Place linked pin");
    m_message->setText(m_pending.isEmpty() ? "Pair complete. Click to start the next pair." : "Unpaired pin saved. Click the matching point on the other PDF.");
    if (replacing) { m_link->setChecked(false); m_a->linkMode = m_b->linkMode = false; }
}
void CrossCheckDialog::commit(const QVector<Pair>& pairs, const QString& label) {
    const auto before = m_project.pairs;
    m_undo->push(new Change([this, before, pairs](bool redo) { m_project.pairs = redo ? pairs : before; rebuild(); }, label));
}
void CrossCheckDialog::rebuild() {
    m_rebuilding = true; QSignalBlocker block(m_table); m_table->clear();
    const int filter = m_filter->currentIndex();
    for (const auto& pair : m_project.pairs) {
        const bool unpaired = !pair.a.present() || !pair.b.present();
        if ((filter >= 1 && filter <= 3 && int(pair.status) != filter - 1) || (filter == 4 && !unpaired)) continue;
        auto* item = new QTreeWidgetItem(m_table, {QString::number(pair.number).rightJustified(2, '0'), pair.title,
            pair.a.present() ? QString::number(pair.a.page + 1) : "—", pair.b.present() ? QString::number(pair.b.page + 1) : "—",
            statusName(pair.status) + (unpaired ? " / Unpaired" : ""), pair.note});
        item->setData(0, Qt::UserRole, pair.id); item->setFlags(item->flags() | Qt::ItemIsEditable);
        item->setForeground(4, pair.color()); item->setToolTip(5, pair.note); item->setToolTip(1, pair.title);
        if (pair.id == m_selected) m_table->setCurrentItem(item);
    }
    m_a->setPairs(m_project.pairs, m_selected); m_b->setPairs(m_project.pairs, m_selected);
    const int i = selectedIndex(); if (i >= 0) { QSignalBlocker status(m_status); m_status->setCurrentIndex(int(m_project.pairs[i].status)); }
    m_rebuilding = false; updateTitle();
}
void CrossCheckDialog::select(const QString& id, bool navigate) {
    m_selected = id; const int i = selectedIndex(); if (i < 0) return;
    { QSignalBlocker block(m_table); for (int r = 0; r < m_table->topLevelItemCount(); ++r) { auto* item = m_table->topLevelItem(r); if (item->data(0, Qt::UserRole).toString() == id) m_table->setCurrentItem(item); } }
    { QSignalBlocker block(m_status); m_status->setCurrentIndex(int(m_project.pairs[i].status)); }
    m_a->setPairs(m_project.pairs, id); m_b->setPairs(m_project.pairs, id);
    if (navigate) { m_a->jump(m_project.pairs[i].a); m_b->jump(m_project.pairs[i].b); }
    m_message->setText(QString("Pair %1 — %2").arg(m_project.pairs[i].number).arg(m_project.pairs[i].note));
}
void CrossCheckDialog::navigate(int delta) {
    if (m_busy || qobject_cast<QLineEdit*>(QApplication::focusWidget())) return;
    const int n = m_table->topLevelItemCount(); if (!n) return;
    const int i = m_table->indexOfTopLevelItem(m_table->currentItem());
    const int next = i < 0 ? (delta > 0 ? 0 : n - 1) : std::clamp(i + delta, 0, n - 1);
    select(m_table->topLevelItem(next)->data(0, Qt::UserRole).toString());
}
void CrossCheckDialog::editItem(QTreeWidgetItem* item, int column) {
    if (m_rebuilding || m_busy) return;
    m_selected = item->data(0, Qt::UserRole).toString(); const int i = selectedIndex(); if (i < 0) return;
    auto pairs = m_project.pairs;
    if (column == 0) {
        bool ok; const int number = item->text(0).toInt(&ok);
        for (int j = 0; j < pairs.size(); ++j) if (j != i && pairs[j].number == number) ok = false;
        if (!ok || number < 1 || number > 999999) { rebuild(); reportError("Pair numbers must be unique integers from 1 to 999999."); return; }
        pairs[i].number = number;
    } else if (column == 1) pairs[i].title = item->text(1);
    else if (column == 5) pairs[i].note = item->text(5);
    else { rebuild(); return; }
    pairs[i].modified = now(); commit(pairs, "Edit pair");
}
void CrossCheckDialog::setBusy(bool busy, const QString& text) {
    m_busy = busy; m_message->setText(text);
    if (busy) m_error.clear();
    m_table->setEnabled(!busy); m_filter->setEnabled(!busy); m_status->setEnabled(!busy);
    for (auto* button : findChildren<QPushButton*>()) {
        bool enabled = !busy;
        if (button->objectName() == "xcUndo") enabled = enabled && m_undo->canUndo();
        if (button->objectName() == "xcRedo") enabled = enabled && m_undo->canRedo();
        button->setEnabled(enabled);
    }
}
void CrossCheckDialog::reportError(const QString& error) { m_error = error; m_message->setText(error); if (!m_probe) QMessageBox::warning(this, "Cross-Check", error); }
void CrossCheckDialog::updateTitle() {
    setWindowTitle(QString("%1Cross-Check — %2 — TorReader PDF").arg((!m_undo->isClean() || m_viewDirty) ? "*" : "").arg(m_projectPath.isEmpty() ? "Untitled" : QFileInfo(m_projectPath).fileName()));
}
void CrossCheckDialog::saveProject(const QString& path) {
    if (m_busy || m_project.pathA.isEmpty()) return;
    m_project.viewA = m_a->viewState(); m_project.viewB = m_b->viewState();
    const auto project = m_project; const auto signature = QJsonDocument(toJson(project)).toJson(QJsonDocument::Compact);
    setBusy(true, "Saving project in the background..."); auto* w = new QFutureWatcher<QString>(this);
    connect(w, &QFutureWatcher<QString>::finished, this, [this, w, path, signature] {
        const auto error = w->result(); w->deleteLater(); setBusy(false, error.isEmpty() ? "Project saved." : "Save failed.");
        if (!error.isEmpty()) { reportError(error); return; }
        m_projectPath = path; m_project.viewA = m_a->viewState(); m_project.viewB = m_b->viewState();
        m_undo->setClean(); m_viewDirty = QJsonDocument(toJson(m_project)).toJson(QJsonDocument::Compact) != signature; updateTitle();
    });
    w->setFuture(QtConcurrent::run(xcPool(), [project, path] { QString error; crosscheck::save(project, path, &error); return error; }));
}
void CrossCheckDialog::exportFiles(const QString& path, int kind) {
    if (m_busy) return;
    const auto project = m_project; setBusy(true, "Exporting in the background..."); auto* w = new QFutureWatcher<QString>(this);
    connect(w, &QFutureWatcher<QString>::finished, this, [this, w] {
        const auto error = w->result(); w->deleteLater(); setBusy(false, error.isEmpty() ? "Export complete." : "Export failed."); if (!error.isEmpty()) reportError(error);
    });
    w->setFuture(QtConcurrent::run(xcPool(), [project, path, kind] {
        QString error;
        if (kind == 2) { if (exportPdf(project, false, path + "/A_annotated.pdf", &error)) exportPdf(project, true, path + "/B_annotated.pdf", &error); }
        else exportTable(project, path, kind == 1, &error);
        return error;
    }));
}
bool CrossCheckDialog::confirmDiscard() {
    if (m_probe || (m_undo->isClean() && !m_viewDirty)) return true;
    return QMessageBox::question(this, "Unsaved Cross-Check project", "Discard unsaved changes? Use Save .pdft to keep this project.", QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard;
}
void CrossCheckDialog::closeEvent(QCloseEvent* e) { if (m_busy || !confirmDiscard()) e->ignore(); else e->accept(); }
void CrossCheckDialog::reject() { if (!m_busy && confirmDiscard()) QDialog::reject(); }

int CrossCheckDialog::entryProbe(const QStringList& args) {
    if (args.size() != 2 || qEnvironmentVariable("QT_QPA_PLATFORM") != "offscreen") return 2;
    const QString outDir = args[1]; QDir().mkpath(outDir);
    MainWindow window; window.resize(1280, 800); window.show(); QApplication::processEvents();
    bool pass = true; QJsonArray checks;
    auto check = [&](bool ok, const QString& name) { pass &= ok; checks.append(QJsonObject{{"name", name}, {"ok", ok}}); fprintf(stderr, "XC_ENTRY %s: %s\n", ok ? "PASS" : "FAIL", name.toUtf8().constData()); };
    auto wait = [&](auto predicate) { QElapsedTimer t; t.start(); while (!predicate() && t.elapsed() < 120000) { QApplication::processEvents(QEventLoop::AllEvents, 5); QThread::msleep(1); } return predicate(); };
    auto* action = window.findChild<QAction*>("cmd.tool.inspect.crosscheck");
    check(action && action->text() == "Cross-Check" && action->toolTip() == "Compare two PDFs side by side with linked pins", "menu action label and tooltip");
    if (action) action->trigger();
    auto* dialog = window.findChild<CrossCheckDialog*>("crossCheckDialog");
    check(dialog && dialog->isVisible(), "real menu action opens Cross-Check");
    if (dialog) { dialog->m_probe = true; dialog->close(); QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    window.openFile(args[0]);
    dialog = window.findChild<CrossCheckDialog*>("crossCheckDialog");
    check(dialog != nullptr, "MainWindow openFile dispatches .pdft to Cross-Check");
    if (dialog) {
        dialog->m_probe = true;
        check(wait([&] { return !dialog->m_busy; }) && dialog->m_error.isEmpty() && dialog->m_project.pairs.size() == 20, "real .pdft open route restores 20 pairs");
        dialog->m_probe = false; dialog->m_viewDirty = true;
        QTimer::singleShot(0, &window, [] { if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) box->button(QMessageBox::Cancel)->click(); });
        check(!window.close() && window.isVisible() && dialog->isVisible(), "Cancel unsaved Cross-Check prevents closing main app");
        QTimer::singleShot(0, &window, [] { if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) box->button(QMessageBox::Discard)->click(); });
        check(window.close(), "Discard allows main app to close");
    }
    QSaveFile out(outDir + "/entry.json"); if (out.open(QIODevice::WriteOnly)) { out.write(QJsonDocument(QJsonObject{{"pass", pass}, {"checks", checks}}).toJson()); out.commit(); }
    fprintf(stderr, "CROSSCHECK_ENTRY_%s\n", pass ? "PASS" : "FAIL"); return pass ? 0 : 1;
}

int CrossCheckDialog::probe(const QStringList& args) {
    // Run only with QT_QPA_PLATFORM=offscreen. No native desktop windows or external app automation.
    if (args.size() < 3 || qEnvironmentVariable("QT_QPA_PLATFORM") != "offscreen") { fprintf(stderr, "CROSSCHECK_PROBE_FAIL: use offscreen; create A B out | reopen project out | reject project out\n"); return 2; }
    const bool create = args[0] == "create", rejectProject = args[0] == "reject";
    if (create && args.size() != 4) return 2;
    const QString outDir = args.last(); QDir().mkpath(outDir);
    CrossCheckDialog dialog; dialog.m_probe = true; dialog.resize(1680, 960); dialog.show();
    QElapsedTimer elapsed, beat; elapsed.start(); beat.start(); qint64 maxGap = 0, peakPrivateBytes = 0; int beats = 0;
    QTimer heartbeat;
    QObject::connect(&heartbeat, &QTimer::timeout, &dialog, [&] {
        maxGap = std::max(maxGap, beat.restart()); ++beats;
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb = sizeof(memory);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) peakPrivateBytes = std::max(peakPrivateBytes, qint64(memory.PrivateUsage));
#endif
    }); heartbeat.start(10);
    auto wait = [&](auto predicate, int timeout = 120000) {
        QElapsedTimer timer; timer.start();
        while (!predicate() && timer.elapsed() < timeout) { QApplication::processEvents(QEventLoop::AllEvents, 5); QThread::msleep(1); }
        QApplication::processEvents(QEventLoop::AllEvents, 5); return predicate();
    };
    QJsonArray checks, navigation;
    bool pass = true;
    auto check = [&](bool ok, const QString& name) { checks.append(QJsonObject{{"name", name}, {"ok", ok}}); pass &= ok; fprintf(stderr, "XC %s: %s\n", ok ? "PASS" : "FAIL", name.toUtf8().constData()); };
    auto click = [](QWidget* widget, const QPointF& point) {
        QMouseEvent down(QEvent::MouseButtonPress, point, widget->mapToGlobal(point.toPoint()), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent up(QEvent::MouseButtonRelease, point, widget->mapToGlobal(point.toPoint()), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(widget, &down); QApplication::sendEvent(widget, &up);
    };
    if (create) dialog.openPdfs(args[1], args[2]); else dialog.openProject(args[1]);
    check(wait([&] { return !dialog.m_busy; }), "open completes");
    if (rejectProject) {
        check(!dialog.m_error.isEmpty() && dialog.m_project.pathA.isEmpty(), "invalid project rejected without replacing current document");
        if (args.size() >= 4) {
            dialog.openProject(args[2]);
            check(wait([&] { return !dialog.m_busy; }) && dialog.m_error.isEmpty() && !dialog.m_project.pairs.isEmpty(), "clean project opens after invalid project was rejected");
        }
    }
    else {
        check(dialog.m_error.isEmpty() && dialog.m_a->pageCount() && dialog.m_b->pageCount(), "both PDFs opened");
        if (pass && create) {
            dialog.m_a->setZoom(0.65); dialog.m_b->setZoom(1.15);
            dialog.m_link->click();
            for (int i = 0; i < 20; ++i) {
                for (int side = 0; side < 2; ++side) {
                    auto* pane = side ? dialog.m_b : dialog.m_a;
                    const int page = i % pane->pageCount();
                    const QPointF norm(0.28 + 0.11 * (i % 5), 0.3 + 0.1 * (i % 4));
                    const Pin pin{page, pane->pdfAt(page, norm)};
                    pane->jump(pin); QApplication::processEvents(QEventLoop::AllEvents, 5);
                    click(pane->viewport(), pane->pinViewport(pin));
                }
                check(dialog.m_project.pairs.size() == i + 1 && dialog.m_project.pairs.last().a.present() && dialog.m_project.pairs.last().b.present(), QString("click placement pair %1").arg(i + 1));
                if (!pass) break;
                auto* item = dialog.m_table->topLevelItem(i);
                item->setText(1, QString::fromUtf8("Đối chiếu BDSV %1").arg(i + 1));
                item = dialog.m_table->topLevelItem(i); item->setText(5, QString::fromUtf8("Ghi chú %1: TKKT ↔ văn bản thẩm duyệt; dấu Ể ề ộ, \"A,B\".").arg(i + 1));
                dialog.m_status->setCurrentIndex(i % 3); QMetaObject::invokeMethod(dialog.m_status, "activated", Q_ARG(int, i % 3));
            }
            dialog.m_link->click();
            // Exercise mutation commands through UI buttons and item editing.
            const int last = dialog.m_project.pairs.size() - 1;
            if (last >= 0) {
                auto* item = dialog.m_table->topLevelItem(last); item->setText(0, "42");
                check(dialog.m_project.pairs.last().number == 42, "renumber via editable table");
                const auto before = QJsonDocument(toJson(dialog.m_project)).toJson();
                dialog.findChild<QPushButton*>("xcUndo")->click(); dialog.findChild<QPushButton*>("xcRedo")->click();
                check(QJsonDocument(toJson(dialog.m_project)).toJson() == before, "undo redo preserves exact pair data");
                const auto id = dialog.m_project.pairs.last().id; dialog.select(id);
                for (auto* b : dialog.findChildren<QPushButton*>()) if (b->text() == "Unpair") b->click();
                check(dialog.m_project.pairs.size() == 21 && !dialog.m_project.pairs[last].b.present(), "unpair retains both endpoints");
                QTimer::singleShot(0, &dialog, [] {
                    if (auto* input = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) input->accept();
                });
                for (auto* b : dialog.findChildren<QPushButton*>()) if (b->text() == "Merge unpaired...") b->click();
                check(dialog.m_project.pairs.size() == 20 && dialog.m_project.pairs[last].a.present() && dialog.m_project.pairs[last].b.present(), "merge complementary unpaired pins through dialog");
                dialog.findChild<QPushButton*>("xcUndo")->click();
                check(dialog.m_project.pairs.size() == 21 && !dialog.m_project.pairs[last].b.present(), "undo merge retains both unpaired pins");
                dialog.findChild<QPushButton*>("xcUndo")->click();
                for (auto* b : dialog.findChildren<QPushButton*>()) if (b->text() == "Relink B") b->click();
                const auto old = dialog.m_project.pairs[last].b;
                const Pin replacement{old.page, dialog.m_b->pdfAt(old.page, {0.62, 0.55})};
                dialog.m_b->jump(replacement); click(dialog.m_b->viewport(), dialog.m_b->pinViewport(replacement));
                check(QLineF(dialog.m_project.pairs[last].b.point, replacement.point).length() < 1e-5, "relink through viewport click");
                dialog.findChild<QPushButton*>("xcUndo")->click();
                check(QLineF(dialog.m_project.pairs[last].b.point, old.point).length() < 1e-5, "undo relink restores PDF coordinates");
                for (auto* b : dialog.findChildren<QPushButton*>()) if (b->text() == "Delete") b->click();
                check(dialog.m_project.pairs.size() == 19, "delete pair"); dialog.findChild<QPushButton*>("xcUndo")->click();
                check(dialog.m_project.pairs.size() == 20, "undo delete");
            }
            for (int f = 1; f <= 4; ++f) {
                dialog.m_filter->setCurrentIndex(f); int expected = 0;
                for (const auto& pair : dialog.m_project.pairs) if (f == 4 ? (!pair.a.present() || !pair.b.present()) : int(pair.status) == f - 1) ++expected;
                check(dialog.m_table->topLevelItemCount() == expected, QString("status filter %1").arg(f));
            }
            dialog.m_filter->setCurrentIndex(0);
        }
        if (pass) {
            const auto savedA = dialog.m_a->viewState(), savedB = dialog.m_b->viewState();
            if (!create) {
                auto sameView = [](const ViewState& a, const ViewState& b) { return a.page == b.page && std::abs(a.zoom - b.zoom) < 1e-6 && QLineF(a.center, b.center).length() < 0.004; };
                check(sameView(savedA, dialog.m_project.viewA) && sameView(savedB, dialog.m_project.viewB),
                    QString("reopened view zoom/page/center restored A=(%1,%2) expected=(%3,%4), B=(%5,%6) expected=(%7,%8)")
                    .arg(savedA.center.x()).arg(savedA.center.y()).arg(dialog.m_project.viewA.center.x()).arg(dialog.m_project.viewA.center.y())
                    .arg(savedB.center.x()).arg(savedB.center.y()).arg(dialog.m_project.viewB.center.x()).arg(dialog.m_project.viewB.center.y()));
            }
            for (int i = 0; i < dialog.m_project.pairs.size(); ++i) {
                const auto pair = dialog.m_project.pairs[i];
                auto* item = dialog.m_table->topLevelItem(i); dialog.m_table->scrollToItem(item);
                QApplication::processEvents(QEventLoop::AllEvents, 5);
                click(dialog.m_table->viewport(), dialog.m_table->visualItemRect(item).center());
                const auto a = dialog.m_a->pinViewport(pair.a), b = dialog.m_b->pinViewport(pair.b);
                const bool inA = !pair.a.present() || dialog.m_a->viewport()->rect().contains(a.toPoint()), inB = !pair.b.present() || dialog.m_b->viewport()->rect().contains(b.toPoint());
                const bool zooms = std::abs(dialog.m_a->viewState().zoom - savedA.zoom) < 1e-6 && std::abs(dialog.m_b->viewState().zoom - savedB.zoom) < 1e-6;
                navigation.append(QJsonObject{{"number", pair.number}, {"aX", a.x()}, {"aY", a.y()}, {"bX", b.x()}, {"bY", b.y()}, {"insideA", inA}, {"insideB", inB}, {"zoomPreserved", zooms}});
                check(inA && inB && zooms && dialog.m_selected == pair.id, QString("row jump %1 contains both pins, keeps zoom").arg(pair.number));
                check(wait([&] { return (!pair.a.present() || dialog.m_a->hasImage(pair.a.page)) && (!pair.b.present() || dialog.m_b->hasImage(pair.b.page)); }, 90000), QString("pair %1 visible PDF pages rendered").arg(pair.number));
                if (i == 0 || i == 19) check(dialog.grab().save(outDir + QString("/jump_%1.png").arg(i + 1, 2, 10, QLatin1Char('0'))), "save real split UI screenshot");
            }
            const auto beforeB = dialog.m_b->viewState(); dialog.m_a->verticalScrollBar()->setValue(dialog.m_a->verticalScrollBar()->value() + 83); dialog.m_a->setZoom(0.85);
            const auto afterB = dialog.m_b->viewState();
            check(beforeB.page == afterB.page && beforeB.zoom == afterB.zoom && beforeB.center == afterB.center, "A scroll and zoom do not change B");
            dialog.m_a->restore(savedA);
            dialog.m_a->linkMode = dialog.m_b->linkMode = false;
            if (!dialog.m_project.pairs.isEmpty()) {
                const auto pair = dialog.m_project.pairs[0]; dialog.select(pair.id); click(dialog.m_b->viewport(), dialog.m_b->pinViewport(pair.b));
                check(dialog.m_selected == pair.id && dialog.m_a->viewport()->rect().contains(dialog.m_a->pinViewport(pair.a).toPoint()), "pin click navigates both PDFs");
                dialog.activateWindow(); dialog.m_table->setFocus(); QApplication::processEvents();
                check(QApplication::focusWidget() == dialog.m_table, "pair list receives keyboard focus");
                QKeyEvent n(QEvent::KeyPress, Qt::Key_N, Qt::NoModifier, "n"); QApplication::sendEvent(dialog.m_table, &n); QApplication::processEvents();
                check(dialog.m_project.pairs.size() < 2 || dialog.m_selected == dialog.m_project.pairs[1].id, "N advances pair");
                QKeyEvent p(QEvent::KeyPress, Qt::Key_P, Qt::NoModifier, "p"); QApplication::sendEvent(dialog.m_table, &p); QApplication::processEvents();
                check(dialog.m_selected == pair.id, "P selects previous pair");
                QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier); QApplication::sendEvent(dialog.m_table, &down);
                check(dialog.m_project.pairs.size() < 2 || dialog.m_selected == dialog.m_project.pairs[1].id, "Down arrow advances list and both views");
                QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier); QApplication::sendEvent(dialog.m_table, &up);
                check(dialog.m_selected == pair.id, "Up arrow selects previous pair");
                dialog.m_table->editItem(dialog.m_table->currentItem(), 1); QApplication::processEvents();
                auto* editor = qobject_cast<QLineEdit*>(QApplication::focusWidget());
                if (editor) {
                    editor->setText("");
                    QKeyEvent typeN(QEvent::KeyPress, Qt::Key_N, Qt::NoModifier, "n"), typeP(QEvent::KeyPress, Qt::Key_P, Qt::NoModifier, "p");
                    QApplication::sendEvent(editor, &typeN); QApplication::sendEvent(editor, &typeP);
                    check(editor->text() == "np", "N/P remain typeable in pair text editor");
                    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier); QApplication::sendEvent(editor, &escape);
                } else check(false, "pair text editor opened");
            }
            if (create) {
                auto* guard = new QFutureWatcher<bool>(&dialog); const auto sourceProject = dialog.m_project;
                guard->setFuture(QtConcurrent::run(xcPool(), [sourceProject] {
                    QTemporaryDir temp; if (!temp.isValid()) return false;
                    auto p = sourceProject; p.pathA = temp.filePath("original.pdf"); p.pathB = p.pathA;
                    if (!QFile::copy(sourceProject.pathA, p.pathA)) return false;
                    QFile beforeFile(p.pathA); if (!beforeFile.open(QIODevice::ReadOnly)) return false;
                    const auto before = beforeFile.readAll(); beforeFile.close();
                    auto rejects = [](auto operation) { QString error; return !operation(&error) && !error.isEmpty(); };
                    const bool rejected = rejects([&](QString* e) { return exportTable(p, p.pathA, false, e); }) &&
                        rejects([&](QString* e) { return exportTable(p, p.pathA, true, e); }) &&
                        rejects([&](QString* e) { return exportPdf(p, false, p.pathA, e); }) &&
                        rejects([&](QString* e) { return crosscheck::save(p, p.pathA, e); });
#ifdef _WIN32
                    const bool caseRejected = rejects([&](QString* e) { return exportTable(p, p.pathA.toUpper(), false, e); });
#else
                    const bool caseRejected = true;
#endif
                    QFile afterFile(p.pathA); return rejected && caseRejected && afterFile.open(QIODevice::ReadOnly) && afterFile.readAll() == before;
                }));
                const bool guardsFinished = wait([&] { return guard->isFinished(); });
                check(guardsFinished && guard->result(), "CSV XLSX PDF and project outputs reject replacing source PDF, including Windows path case"); guard->deleteLater();
                dialog.m_a->setZoom(0.8); dialog.m_b->setZoom(1.05);
                const auto& pair = dialog.m_project.pairs.last(); dialog.select(pair.id);
                dialog.saveProject(outDir + "/BDSV_crosscheck.pdft");
                check(wait([&] { return !dialog.m_busy; }) && dialog.m_error.isEmpty() && dialog.m_undo->isClean(), "async save project");
                dialog.exportFiles(outDir + "/pairs.csv", 0); check(wait([&] { return !dialog.m_busy; }) && dialog.m_error.isEmpty(), "export CSV");
                dialog.exportFiles(outDir + "/pairs.xlsx", 1); check(wait([&] { return !dialog.m_busy; }) && dialog.m_error.isEmpty(), "export XLSX");
                dialog.exportFiles(outDir, 2); check(wait([&] { return !dialog.m_busy; }) && dialog.m_error.isEmpty(), "export annotated PDFs");
                // Independent PDFium reopens both exported copies, preserving all existing annotations.
                auto* w = new QFutureWatcher<QJsonArray>(&dialog); const auto project = dialog.m_project;
                w->setFuture(QtConcurrent::run(xcPool(), [project, outDir] {
                    QJsonArray stats;
                    for (int side = 0; side < 2; ++side) {
                        PdfDocument original, annotated; bool ok = original.open(side ? project.pathB : project.pathA) && annotated.open(outDir + (side ? "/B_annotated.pdf" : "/A_annotated.pdf"));
                        int baseline = 0, actual = 0, pins = 0;
                        if (ok) { QMutexLocker lock(&s_pdfiumMutex);
                        TR_HOLDER_TAG();
                            for (int i = 0; i < original.pageCount(); ++i) {
                                auto a = FPDF_LoadPage(original.raw(), i), b = FPDF_LoadPage(annotated.raw(), i);
                                if (!a || !b) ok = false;
                                if (a) { baseline += FPDFPage_GetAnnotCount(a); FPDF_ClosePage(a); }
                                if (b) { actual += FPDFPage_GetAnnotCount(b); FPDF_ClosePage(b); }
                            }
                        }
                        for (const auto& pair : project.pairs) if ((side ? pair.b : pair.a).present()) ++pins;
                        stats.append(QJsonObject{{"ok", ok && actual == baseline + 2 * pins}, {"baseline", baseline}, {"actual", actual}, {"expectedAdded", 2 * pins}});
                    } return stats;
                }));
                check(wait([&] { return w->isFinished(); }), "PDFium annotation verification completes");
                if (w->isFinished()) { const auto stats = w->result(); for (int side = 0; side < stats.size(); ++side) check(stats[side].toObject()["ok"].toBool(), QString("PDFium annotation count side %1: %2").arg(side).arg(QString::fromUtf8(QJsonDocument(stats[side].toObject()).toJson(QJsonDocument::Compact)))); }
                w->deleteLater();
            }
            if (create) { // Layout evidence at fit width with visible numbered pins and the table.
                dialog.m_a->fitWidth(); dialog.m_b->fitWidth(); dialog.select(dialog.m_project.pairs.last().id);
                const auto& pair = dialog.m_project.pairs.last();
                check(wait([&] { return dialog.m_a->hasImage(pair.a.page) && dialog.m_b->hasImage(pair.b.page); }), "screenshot pages rendered");
                check(dialog.grab().save(outDir + "/crosscheck_split.png"), "save split overview");
            }
        }
    }
    wait([&] { return !dialog.m_busy && beats >= 3; }); QApplication::processEvents();
    qint64 privateBytes = 0;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb = sizeof(memory);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) privateBytes = qint64(memory.PrivateUsage);
#endif
    check(maxGap <= 200 && beats > 0, QString("heartbeat maximum gap %1 ms <= 200; %2 ticks").arg(maxGap).arg(beats));
    QJsonObject report{{"pass", pass}, {"mode", args[0]}, {"checks", checks}, {"navigation", navigation},
        {"heartbeatMaxGapMs", maxGap}, {"heartbeatTicks", beats}, {"elapsedMs", elapsed.elapsed()}, {"privateBytes", privateBytes}, {"peakPrivateBytes", peakPrivateBytes},
        {"project", toJson(dialog.m_project)}, {"error", dialog.m_error}};
    QSaveFile result(outDir + "/probe.json"); if (result.open(QIODevice::WriteOnly)) { result.write(QJsonDocument(report).toJson()); result.commit(); }
    dialog.m_probe = true;
    fprintf(stderr, "CROSSCHECK_PROBE_%s\n", pass ? "PASS" : "FAIL"); return pass ? 0 : 1;
}
