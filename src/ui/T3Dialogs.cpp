#include "T3Dialogs.h"
#include "ToolCatalog.h"
#include "BrandTheme.h"

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {

QString dimColor() { return BrandTheme::qssColor(BrandTheme::tokens().fgDim); }

QString positionLabel(int i) {
    static const char* names[] = {"Top left", "Top center", "Top right",
                                  "Middle left", "Middle center", "Middle right",
                                  "Bottom left", "Bottom center", "Bottom right"};
    return QString::fromLatin1(names[qBound(0, i, 8)]);
}

QString positionKey(int i) {
    static const char* keys[] = {"top-left", "top-center", "top-right",
                                 "middle-left", "middle-center", "middle-right",
                                 "bottom-left", "bottom-center", "bottom-right"};
    return QString::fromLatin1(keys[qBound(0, i, 8)]);
}

}  // namespace

// ══════════════════════════════════════════════════════════════════════════════
// T3ToolDialog
// ══════════════════════════════════════════════════════════════════════════════

T3ToolDialog::T3ToolDialog(const QString& opId, const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_opId(opId), m_src(srcPath) {
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setModal(true);
    m_pages = trt3::pageDimensions(srcPath).size();

    const toolcat::Entry* e = toolcat::find(opId);
    const QString title = e ? e->label : opId;
    setWindowTitle(title);
    setMinimumWidth(520);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    auto* head = new QLabel(title, this);
    head->setStyleSheet(QStringLiteral("font-size:15px; font-weight:600;"));
    root->addWidget(head);

    auto* sub = new QLabel(QStringLiteral("%1 · %2 pages")
                               .arg(QFileInfo(srcPath).fileName()).arg(m_pages), this);
    sub->setStyleSheet(QStringLiteral("color:%1; font-size:12px;").arg(dimColor()));
    root->addWidget(sub);

    auto* form = new QWidget(this);
    m_form = new QVBoxLayout(form);
    m_form->setContentsMargins(0, 4, 0, 2);
    m_form->setSpacing(8);
    root->addWidget(form);
    buildForm();

    m_report = new QPlainTextEdit(this);
    m_report->setReadOnly(true);
    m_report->setMaximumHeight(170);
    m_report->setVisible(false);
    m_report->setStyleSheet(QStringLiteral(
        "font-family:Consolas,'Courier New',monospace; font-size:11px;"));
    root->addWidget(m_report);

    auto* note = new QLabel(QStringLiteral(
        "The original file is never modified — a new copy is written next to it."), this);
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(dimColor()));
    root->addWidget(note);

    m_status = new QLabel(QString(), this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(QStringLiteral("font-size:12px;"));
    root->addWidget(m_status);

    auto* row = new QHBoxLayout;
    row->addStretch(1);
    m_closeBtn = new QPushButton(QStringLiteral("Cancel"), this);
    m_runBtn   = new QPushButton(QStringLiteral("Run"), this);
    m_openBtn  = new QPushButton(QStringLiteral("Open result"), this);
    m_runBtn->setDefault(true);
    m_openBtn->setVisible(false);
    row->addWidget(m_openBtn);
    row->addWidget(m_closeBtn);
    row->addWidget(m_runBtn);
    root->addLayout(row);

    connect(m_closeBtn, &QPushButton::clicked, this, [this] {
        if (m_running) { onCancel(); return; }
        reject();
    });
    connect(m_runBtn, &QPushButton::clicked, this, &T3ToolDialog::run);
    connect(m_openBtn, &QPushButton::clicked, this, [this] {
        m_openRequested = true;
        accept();
    });
}

T3ToolDialog::~T3ToolDialog() {
    // Không để task nền chạm vào hộp thoại đã bị huỷ (bài học TR-T1 §4.10).
    if (m_watcher) {
        m_cancel.storeRelaxed(1);
        auto* w = static_cast<QFutureWatcher<trt3::Result>*>(m_watcher);
        if (w->isRunning()) w->waitForFinished();
    }
}

void T3ToolDialog::addNote(QVBoxLayout* box, const QString& text) {
    auto* l = new QLabel(text, this);
    l->setWordWrap(true);
    l->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(dimColor()));
    box->addWidget(l);
}

QWidget* T3ToolDialog::addInt(QVBoxLayout* box, const QString& key, const QString& label,
                              int def, int lo, int hi, const QString& suffix) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* sp = new QSpinBox(w);
    sp->setRange(lo, hi);
    sp->setValue(def);
    if (!suffix.isEmpty()) sp->setSuffix(suffix);
    h->addWidget(l);
    h->addWidget(sp);
    h->addStretch(1);
    box->addWidget(w);
    m_w.insert(key, sp);
    return w;
}

QWidget* T3ToolDialog::addDouble(QVBoxLayout* box, const QString& key, const QString& label,
                                 double def, double lo, double hi, const QString& suffix) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* sp = new QDoubleSpinBox(w);
    sp->setRange(lo, hi);
    sp->setDecimals(2);
    sp->setSingleStep(0.5);
    sp->setValue(def);
    if (!suffix.isEmpty()) sp->setSuffix(suffix);
    h->addWidget(l);
    h->addWidget(sp);
    h->addStretch(1);
    box->addWidget(w);
    m_w.insert(key, sp);
    return w;
}

QWidget* T3ToolDialog::addText(QVBoxLayout* box, const QString& key, const QString& label,
                               const QString& def, const QString& placeholder) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* ed = new QLineEdit(w);
    ed->setText(def);
    if (!placeholder.isEmpty()) ed->setPlaceholderText(placeholder);
    h->addWidget(l);
    h->addWidget(ed, 1);
    box->addWidget(w);
    m_w.insert(key, ed);
    return w;
}

QWidget* T3ToolDialog::addCheck(QVBoxLayout* box, const QString& key, const QString& label, bool def) {
    auto* cb = new QCheckBox(label, this);
    cb->setChecked(def);
    box->addWidget(cb);
    m_w.insert(key, cb);
    return cb;
}

QWidget* T3ToolDialog::addCombo(QVBoxLayout* box, const QString& key, const QString& label,
                                const QVector<QPair<QString, QVariant>>& items, int defIndex) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* cb = new QComboBox(w);
    for (const auto& it : items) cb->addItem(it.first, it.second);
    if (defIndex >= 0 && defIndex < items.size()) cb->setCurrentIndex(defIndex);
    h->addWidget(l);
    h->addWidget(cb, 1);
    box->addWidget(w);
    m_w.insert(key, cb);
    return w;
}

QWidget* T3ToolDialog::addFileRow(QVBoxLayout* box, const QString& key, const QString& label) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* ed = new QLineEdit(w);
    ed->setPlaceholderText(QStringLiteral("PNG or JPG"));
    auto* btn = new QPushButton(QStringLiteral("Choose…"), w);
    h->addWidget(l);
    h->addWidget(ed, 1);
    h->addWidget(btn);
    box->addWidget(w);
    m_w.insert(key, ed);
    connect(btn, &QPushButton::clicked, this, [this, ed] {
        const QString f = QFileDialog::getOpenFileName(
            this, QStringLiteral("Choose an image"), QString(),
            QStringLiteral("Images (*.png *.jpg *.jpeg *.bmp *.tif *.tiff)"));
        if (!f.isEmpty()) ed->setText(f);
    });
    return w;
}

void T3ToolDialog::buildForm() {
    QVBoxLayout* b = m_form;
    if (!b) return;
    const QString op = m_opId;

    if (op == QLatin1String(trt3::op::Poster)) {
        addInt(b, "cols", QStringLiteral("Columns"), 2, 1, 8);
        addInt(b, "rows", QStringLiteral("Rows"), 2, 1, 8);
        addInt(b, "scale", QStringLiteral("Scale"), 100, 10, 800, QStringLiteral(" %"));
        addInt(b, "overlap", QStringLiteral("Overlap"), 0, 0, 72, QStringLiteral(" pt"));
        addCheck(b, "marks", QStringLiteral("Add cut marks"), true);
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"),
                QStringLiteral("all, 2-5, 1,4,9"));
        addNote(b, QStringLiteral("Each page is cut into a grid of tiles at the chosen scale. "
                                  "Print the result and trim on the marks."));
    } else if (op == QLatin1String(trt3::op::Divide)) {
        addInt(b, "cols", QStringLiteral("Columns"), 2, 1, 6);
        addInt(b, "rows", QStringLiteral("Rows"), 1, 1, 6);
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Each page becomes N pages, one per slice. "
                                  "2 × 1 turns A3 landscape into two A4 portrait pages."));
    } else if (op == QLatin1String(trt3::op::Combine)) {
        addCombo(b, "layout", QStringLiteral("Arrange"),
                 {{QStringLiteral("Grid"), QStringLiteral("grid")},
                  {QStringLiteral("Vertical stack"), QStringLiteral("vertical")},
                  {QStringLiteral("Horizontal row"), QStringLiteral("horizontal")}}, 0);
        addInt(b, "columns", QStringLiteral("Grid columns"), 0, 0, 50);
        addInt(b, "gap", QStringLiteral("Gap"), 8, 0, 72, QStringLiteral(" pt"));
        addNote(b, QStringLiteral("All pages are placed on ONE sheet. 0 columns = automatic. "
                                  "The sheet is shrunk if it would exceed 200 inch."));
    } else if (op == QLatin1String(trt3::op::FixSize)) {
        addCombo(b, "paper", QStringLiteral("Paper"),
                 {{QStringLiteral("A4"), QStringLiteral("A4")},
                  {QStringLiteral("A3"), QStringLiteral("A3")},
                  {QStringLiteral("A5"), QStringLiteral("A5")},
                  {QStringLiteral("Letter"), QStringLiteral("Letter")},
                  {QStringLiteral("Legal"), QStringLiteral("Legal")},
                  {QStringLiteral("A1"), QStringLiteral("A1")},
                  {QStringLiteral("A0"), QStringLiteral("A0")}}, 0);
        addCombo(b, "orientation", QStringLiteral("Orientation"),
                 {{QStringLiteral("Automatic"), QStringLiteral("auto")},
                  {QStringLiteral("Portrait"), QStringLiteral("portrait")},
                  {QStringLiteral("Landscape"), QStringLiteral("landscape")}}, 0);
        addCombo(b, "mode", QStringLiteral("Scaling"),
                 {{QStringLiteral("Fit (keep proportions)"), QStringLiteral("fit")},
                  {QStringLiteral("Stretch to fill"), QStringLiteral("stretch")}}, 0);
        addInt(b, "margin", QStringLiteral("Margin"), 0, 0, 144, QStringLiteral(" pt"));
        addNote(b, QStringLiteral("Every page is rebuilt on the chosen paper size; content is "
                                  "centred. 72 pt = 1 inch."));
    } else if (op == QLatin1String(trt3::op::Dimensions)) {
        addCombo(b, "unit", QStringLiteral("Unit"),
                 {{QStringLiteral("Millimetres"), QStringLiteral("mm")},
                  {QStringLiteral("Inches"), QStringLiteral("in")},
                  {QStringLiteral("Points"), QStringLiteral("pt")}}, 0);
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Writes a CSV report and shows the sizes here. "
                                  "Rotation is included (the size you actually see)."));
    } else if (op == QLatin1String(trt3::op::Stamp)) {
        addCombo(b, "style", QStringLiteral("Stamp"),
                 {{QStringLiteral("APPROVED"), QStringLiteral("APPROVED")},
                  {QStringLiteral("DRAFT"), QStringLiteral("DRAFT")},
                  {QStringLiteral("CONFIDENTIAL"), QStringLiteral("CONFIDENTIAL")},
                  {QStringLiteral("VOID"), QStringLiteral("VOID")},
                  {QStringLiteral("PAID"), QStringLiteral("PAID")}}, 0);
        addText(b, "text", QStringLiteral("Text (overrides)"));
        addCombo(b, "color", QStringLiteral("Colour"),
                 {{QStringLiteral("Red"), QStringLiteral("red")},
                  {QStringLiteral("Blue"), QStringLiteral("blue")},
                  {QStringLiteral("Green"), QStringLiteral("green")},
                  {QStringLiteral("Black"), QStringLiteral("black")}}, 0);
        addInt(b, "size", QStringLiteral("Font size"), 22, 8, 96, QStringLiteral(" pt"));
        {
            QVector<QPair<QString, QVariant>> pos;
            for (int i = 0; i < 9; ++i) pos.append({positionLabel(i), positionKey(i)});
            addCombo(b, "position", QStringLiteral("Position"), pos, 8);
        }
        addInt(b, "margin", QStringLiteral("Margin"), 36, 0, 200, QStringLiteral(" pt"));
        addCheck(b, "date", QStringLiteral("Include today's date"), true);
        addCheck(b, "border", QStringLiteral("Draw a border"), true);
        addFileRow(b, "image", QStringLiteral("Image stamp (optional)"));
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
    } else if (op == QLatin1String(trt3::op::Toc)) {
        addCombo(b, "source", QStringLiteral("Headings from"),
                 {{QStringLiteral("Existing bookmarks"), QStringLiteral("bookmarks")},
                  {QStringLiteral("First line of each page"), QStringLiteral("firstline")}}, 0);
        addText(b, "title", QStringLiteral("Title"), QStringLiteral("Contents"));
        addInt(b, "size", QStringLiteral("Font size"), 11, 7, 24, QStringLiteral(" pt"));
        addInt(b, "maxEntries", QStringLiteral("Max entries"), 250, 1, 2000);
        addCheck(b, "links", QStringLiteral("Make entries clickable"), true);
        addNote(b, QStringLiteral("A Contents page is inserted before page 1. "
                                  "Links jump to the matching page."));
    } else if (op == QLatin1String(trt3::op::Sanitize)) {
        addCheck(b, "removeJs", QStringLiteral("Remove JavaScript and actions"), true);
        addCheck(b, "removeEmbedded", QStringLiteral("Remove embedded files and attachments"), true);
        addCheck(b, "removeXmp", QStringLiteral("Remove XMP metadata and XFA forms"), true);
        addCheck(b, "clearInfo", QStringLiteral("Also clear the document information"), false);
        addCheck(b, "removeAnnotActions", QStringLiteral("Remove annotations that run actions"), true);
        addNote(b, QStringLiteral("Sanitising writes a clean copy: scripts, launch actions, "
                                  "embedded files and hidden metadata are dropped for good."));
    } else if (op == QLatin1String(trt3::op::SignImage)) {
        addFileRow(b, "image", QStringLiteral("Signature image"));
        addInt(b, "width", QStringLiteral("Width"), 28, 5, 90, QStringLiteral(" % of page"));
        {
            QVector<QPair<QString, QVariant>> pos;
            for (int i = 0; i < 9; ++i) pos.append({positionLabel(i), positionKey(i)});
            addCombo(b, "position", QStringLiteral("Position"), pos, 8);
        }
        addInt(b, "margin", QStringLiteral("Margin"), 48, 0, 200, QStringLiteral(" pt"));
        addText(b, "name", QStringLiteral("Name (optional)"));
        addCheck(b, "date", QStringLiteral("Add date and time"), true);
        addCombo(b, "pages", QStringLiteral("Pages"),
                 {{QStringLiteral("Last page"), QStringLiteral("last")},
                  {QStringLiteral("All pages"), QStringLiteral("all")},
                  {QStringLiteral("First page"), QStringLiteral("1")}}, 0);
        addNote(b, QStringLiteral("Places a picture of a handwritten signature. For a "
                                  "certificate-based signature use Protect && Sign ▸ Digital signature."));
    } else if (op == QLatin1String(trt3::op::Deskew)) {
        addInt(b, "dpi", QStringLiteral("Render at"), 200, 100, 400, QStringLiteral(" dpi"));
        addInt(b, "maxAngle", QStringLiteral("Max correction"), 15, 1, 45, QStringLiteral("°"));
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Estimates the skew with Leptonica and rotates the page back. "
                                  "Pages become images (the text layer is replaced)."));
    } else if (op == QLatin1String(trt3::op::Denoise)) {
        addCombo(b, "mode", QStringLiteral("Method"),
                 {{QStringLiteral("Binarise — Sauvola (recommended)"), QStringLiteral("sauvola")},
                  {QStringLiteral("Binarise — Otsu"), QStringLiteral("otsu")},
                  {QStringLiteral("Denoise + binarise"), QStringLiteral("denoise")}}, 0);
        addInt(b, "dpi", QStringLiteral("Render at"), 200, 100, 400, QStringLiteral(" dpi"));
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
    } else if (op == QLatin1String(trt3::op::ScanEffect)) {
        addInt(b, "dpi", QStringLiteral("Render at"), 200, 100, 400, QStringLiteral(" dpi"));
        addInt(b, "strength", QStringLiteral("Contrast"), 55, 0, 100);
        addInt(b, "noise", QStringLiteral("Grain"), 6, 0, 40);
        addDouble(b, "tilt", QStringLiteral("Tilt"), 0.25, -3.0, 3.0, QStringLiteral("°"));
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Makes a clean PDF look like a scanned sheet: grey, slight "
                                  "tilt, grain and a soft vignette."));
    } else if (op == QLatin1String(trt3::op::VerifyOcr)) {
        addCombo(b, "langs", QStringLiteral("Languages"),
                 {{QStringLiteral("Vietnamese + English"), QStringLiteral("vie+eng")},
                  {QStringLiteral("English"), QStringLiteral("eng")},
                  {QStringLiteral("Vietnamese"), QStringLiteral("vie")}}, 0);
        addInt(b, "dpi", QStringLiteral("OCR at"), 300, 150, 400, QStringLiteral(" dpi"));
        addInt(b, "minConf", QStringLiteral("Accept from"), 70, 0, 100, QStringLiteral(" %"));
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Every recognised word is listed with its confidence. "
                                  "Words below the threshold are boxed in the PNG evidence."));
    } else if (op == QLatin1String(trt3::op::Greyscale)) {
        addInt(b, "dpi", QStringLiteral("Render at"), 150, 72, 400, QStringLiteral(" dpi"));
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Converts every page to greyscale (raster). "
                                  "Colour images and tinted backgrounds become grey."));
    } else if (op == QLatin1String(trt3::op::Json)) {
        addCheck(b, "includeText", QStringLiteral("Include the text of each page"), true);
        addCheck(b, "includeWords", QStringLiteral("Include line boxes"), false);
        addText(b, "pages", QStringLiteral("Pages"), QStringLiteral("all"));
        addNote(b, QStringLiteral("Structured JSON: metadata, page sizes, text, bookmarks and "
                                  "signatures. Handy for indexing or downstream tools."));
    }
}

QVariantMap T3ToolDialog::collect() const {
    QVariantMap p;
    for (auto it = m_w.constBegin(); it != m_w.constEnd(); ++it) {
        QWidget* w = it.value();
        if (!w) continue;
        if (auto* sp = qobject_cast<QSpinBox*>(w))            p.insert(it.key(), sp->value());
        else if (auto* dp = qobject_cast<QDoubleSpinBox*>(w)) p.insert(it.key(), dp->value());
        else if (auto* ed = qobject_cast<QLineEdit*>(w))      p.insert(it.key(), ed->text());
        else if (auto* cb = qobject_cast<QCheckBox*>(w))      p.insert(it.key(), cb->isChecked());
        else if (auto* co = qobject_cast<QComboBox*>(w))      p.insert(it.key(), co->currentData());
    }
    return p;
}

void T3ToolDialog::run() {
    if (m_running) return;
    m_running = true;
    m_cancel.storeRelaxed(0);
    m_runBtn->setEnabled(false);
    m_closeBtn->setText(QStringLiteral("Cancel"));
    m_status->setText(QStringLiteral("Working…"));
    m_status->setStyleSheet(QStringLiteral("font-size:12px;"));
    m_report->setVisible(false);
    const QVariantMap p = collect();
    const QString src = m_src;
    const QString op = m_opId;
    QAtomicInt* flag = &m_cancel;

    auto* watcher = new QFutureWatcher<trt3::Result>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcher<trt3::Result>::finished, this, &T3ToolDialog::onDone);
    watcher->setFuture(QtConcurrent::run([src, op, p, flag] {
        return trt3::run(src, op, p, QString(),
                         [flag] { return flag->loadRelaxed() != 0; });
    }));
}

void T3ToolDialog::onCancel() {
    if (!m_running) return;
    m_cancel.storeRelaxed(1);
    m_closeBtn->setEnabled(false);
    m_closeBtn->setText(QStringLiteral("Cancelling…"));
    m_status->setText(QStringLiteral("Stopping after the current page…"));
}

void T3ToolDialog::onDone() {
    m_running = false;
    auto* watcher = static_cast<QFutureWatcher<trt3::Result>*>(m_watcher);
    if (watcher) {
        m_result = watcher->result();
        watcher->deleteLater();
        m_watcher = nullptr;
    }
    m_runBtn->setEnabled(true);
    m_closeBtn->setEnabled(true);
    m_closeBtn->setText(QStringLiteral("Close"));

    if (m_result.ok && !m_result.outputs.isEmpty()) {
        m_firstOutput = m_result.outputs.first();
        m_status->setText(QStringLiteral("✓ %1").arg(m_result.message));
        m_status->setStyleSheet(QStringLiteral("font-size:12px; color:%1;")
                                    .arg(BrandTheme::qssColor(BrandTheme::tokens().accent)));
        QString rep = m_result.info.value(QStringLiteral("report")).toString();
        if (rep.isEmpty()) {
            QStringList outs;
            for (const QString& f : m_result.outputs) outs << QFileInfo(f).fileName();
            rep = outs.join(QLatin1Char('\n'));
        }
        m_report->setPlainText(rep);
        m_report->setVisible(!rep.isEmpty());
        m_openBtn->setVisible(true);
        m_runBtn->setText(QStringLiteral("Run again"));
        emit finished(true, m_firstOutput);
    } else {
        const bool wasCancelled = m_cancel.loadRelaxed() != 0;
        m_status->setText(QStringLiteral("✗ %1").arg(m_result.message));
        m_status->setStyleSheet(QStringLiteral("font-size:12px; color:#c0392b;"));
        if (wasCancelled) {
            // Huỷ xong thì đóng luôn — người dùng đã bấm Huỷ.
            QTimer::singleShot(150, this, [this] { reject(); });
        }
        emit finished(false, QString());
    }
}

// ══════════════════════════════════════════════════════════════════════════════
// BookmarksDialog
// ══════════════════════════════════════════════════════════════════════════════

BookmarksDialog::BookmarksDialog(const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_src(srcPath) {
    setWindowTitle(QStringLiteral("Edit bookmarks"));
    setMinimumSize(620, 480);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    auto* head = new QLabel(QStringLiteral("Bookmarks"), this);
    head->setStyleSheet(QStringLiteral("font-size:15px; font-weight:600;"));
    root->addWidget(head);

    auto* sub = new QLabel(QStringLiteral("%1 · edit the title, page or level, then save a copy.")
                               .arg(QFileInfo(srcPath).fileName()), this);
    sub->setStyleSheet(QStringLiteral("color:%1; font-size:12px;").arg(dimColor()));
    root->addWidget(sub);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(3);
    m_table->setHorizontalHeaderLabels({QStringLiteral("Title"), QStringLiteral("Page"),
                                        QStringLiteral("Level")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    root->addWidget(m_table, 1);

    m_hint = new QLabel(this);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(dimColor()));
    root->addWidget(m_hint);

    auto* row = new QHBoxLayout;
    auto* addBtn = new QPushButton(QStringLiteral("Add"), this);
    auto* allBtn = new QPushButton(QStringLiteral("Add all pages"), this);
    auto* delBtn = new QPushButton(QStringLiteral("Remove"), this);
    auto* upBtn  = new QPushButton(QStringLiteral("Up"), this);
    auto* dnBtn  = new QPushButton(QStringLiteral("Down"), this);
    auto* saveBtn = new QPushButton(QStringLiteral("Save copy…"), this);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    saveBtn->setDefault(true);
    row->addWidget(addBtn);
    row->addWidget(allBtn);
    row->addWidget(delBtn);
    row->addWidget(upBtn);
    row->addWidget(dnBtn);
    row->addStretch(1);
    row->addWidget(saveBtn);
    row->addWidget(closeBtn);
    root->addLayout(row);

    connect(addBtn, &QPushButton::clicked, this, &BookmarksDialog::addBlank);
    connect(allBtn, &QPushButton::clicked, this, &BookmarksDialog::addAllPages);
    connect(delBtn, &QPushButton::clicked, this, &BookmarksDialog::removeCurrent);
    connect(upBtn, &QPushButton::clicked, this, [this] { moveRow(-1); });
    connect(dnBtn, &QPushButton::clicked, this, [this] { moveRow(1); });
    connect(saveBtn, &QPushButton::clicked, this, &BookmarksDialog::saveCopy);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);

    reload();
}

void BookmarksDialog::reload() {
    m_table->setRowCount(0);
    const QVector<trt3::Bookmark> bms = trt3::readBookmarks(m_src);
    for (const trt3::Bookmark& b : bms) addRow(b.title, b.page, b.level);
    if (bms.isEmpty())
        m_hint->setText(QStringLiteral("This file has no bookmarks yet. Use “Add” or "
                                       "“Add all pages”, then save a copy."));
    else
        m_hint->setText(QStringLiteral("%1 bookmark(s). Level 0 is a top-level entry; "
                                       "level 1 nests under the entry above.").arg(bms.size()));
}

void BookmarksDialog::addRow(const QString& title, int page, int level) {
    const int r = m_table->rowCount();
    m_table->insertRow(r);
    m_table->setItem(r, 0, new QTableWidgetItem(title));
    m_table->setItem(r, 1, new QTableWidgetItem(QString::number(page)));
    m_table->setItem(r, 2, new QTableWidgetItem(QString::number(level)));
    m_table->setCurrentCell(r, 0);
}

void BookmarksDialog::addBlank() {
    addRow(QStringLiteral("New bookmark"), 1, 0);
}

void BookmarksDialog::addAllPages() {
    const int pages = trt3::pageDimensions(m_src).size();
    const int start = m_table->rowCount();
    for (int i = 1; i <= pages; ++i)
        addRow(QStringLiteral("Page %1").arg(i), i, 0);
    if (pages > 0) m_table->setCurrentCell(start, 0);
}

void BookmarksDialog::removeCurrent() {
    const int r = m_table->currentRow();
    if (r >= 0) m_table->removeRow(r);
}

void BookmarksDialog::moveRow(int delta) {
    const int r = m_table->currentRow();
    const int to = r + delta;
    if (r < 0 || to < 0 || to >= m_table->rowCount()) return;
    QStringList vals;
    for (int c = 0; c < 3; ++c) {
        auto* it = m_table->takeItem(r, c);
        vals << (it ? it->text() : QString());
    }
    m_table->removeRow(r);
    m_table->insertRow(to);
    for (int c = 0; c < 3; ++c) m_table->setItem(to, c, new QTableWidgetItem(vals[c]));
    m_table->setCurrentCell(to, 0);
}

QVector<trt3::Bookmark> BookmarksDialog::items() const {
    QVector<trt3::Bookmark> out;
    const int pages = qMax(1, trt3::pageDimensions(m_src).size());
    for (int r = 0; r < m_table->rowCount(); ++r) {
        auto* t = m_table->item(r, 0);
        auto* p = m_table->item(r, 1);
        auto* l = m_table->item(r, 2);
        if (!t || t->text().trimmed().isEmpty()) continue;
        trt3::Bookmark b;
        b.title = t->text().trimmed();
        b.page = qBound(1, p ? p->text().toInt() : 1, pages);
        b.level = qBound(0, l ? l->text().toInt() : 0, 8);
        out.append(b);
    }
    return out;
}

void BookmarksDialog::saveCopy() {
    const QFileInfo fi(m_src);
    const QString suggest = QDir(fi.absolutePath())
                                .filePath(fi.completeBaseName() + QStringLiteral(" (bookmarks).pdf"));
    QString out = QFileDialog::getSaveFileName(this, QStringLiteral("Save bookmarks as"),
                                               suggest, QStringLiteral("PDF (*.pdf)"));
    if (out.isEmpty()) return;
    if (!out.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) out += QLatin1String(".pdf");
    QString err;
    if (!trt3::writeBookmarks(m_src, items(), out, &err)) {
        QMessageBox::warning(this, QStringLiteral("Edit bookmarks"),
                             QStringLiteral("Could not save: %1").arg(err));
        return;
    }
    m_out = out;
    emit fileChanged(out);
    QMessageBox::information(this, QStringLiteral("Edit bookmarks"),
                             QStringLiteral("Saved %1 bookmark(s) to\n%2")
                                 .arg(items().size()).arg(QFileInfo(out).fileName()));
    accept();
}

// ══════════════════════════════════════════════════════════════════════════════
// ValidateSignDialog
// ══════════════════════════════════════════════════════════════════════════════

ValidateSignDialog::ValidateSignDialog(const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_path(srcPath) {
    setWindowTitle(QStringLiteral("Validate signatures"));
    setMinimumSize(720, 380);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    auto* head = new QLabel(QStringLiteral("Digital signatures"), this);
    head->setStyleSheet(QStringLiteral("font-size:15px; font-weight:600;"));
    root->addWidget(head);

    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    m_summary->setStyleSheet(QStringLiteral("font-size:12px;"));
    root->addWidget(m_summary);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels({QStringLiteral("#"), QStringLiteral("Signer"),
                                        QStringLiteral("Signed at"), QStringLiteral("Page"),
                                        QStringLiteral("Signature"), QStringLiteral("Note")});
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(m_table, 1);

    auto* note = new QLabel(QStringLiteral(
        "Verification uses OpenSSL CMS_verify on the byte range stored in the signature. "
        "The certificate chain is not checked against the Windows trust store, so "
        "“Signature” means the bytes match the certificate — not that the signer is trusted."), this);
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(dimColor()));
    root->addWidget(note);

    auto* row = new QHBoxLayout;
    row->addStretch(1);
    auto* chooseBtn = new QPushButton(QStringLiteral("Choose PDF…"), this);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    row->addWidget(chooseBtn);
    row->addWidget(closeBtn);
    root->addLayout(row);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    connect(chooseBtn, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Choose a PDF"),
                                                       QFileInfo(m_path).absolutePath(),
                                                       QStringLiteral("PDF (*.pdf)"));
        if (!f.isEmpty()) load(f);
    });

    load(m_path);
}

void ValidateSignDialog::load(const QString& path) {
    m_path = path;
    m_table->setRowCount(0);
    QString err;
    const QVector<trt3::SignatureInfo3> sigs = trt3::validateSignatures(path, &err);
    int valid = 0;
    for (int i = 0; i < sigs.size(); ++i) {
        const trt3::SignatureInfo3& s = sigs[i];
        if (s.cryptoValid) ++valid;
        const int r = m_table->rowCount();
        m_table->insertRow(r);
        m_table->setItem(r, 0, new QTableWidgetItem(QString::number(i + 1)));
        m_table->setItem(r, 1, new QTableWidgetItem(
            s.signer.isEmpty() ? QStringLiteral("(certificate has no common name)") : s.signer));
        QString when = s.time;
        if (when.startsWith(QLatin1String("D:")) && when.size() >= 16) {
            when = QStringLiteral("%1-%2-%3 %4:%5")
                       .arg(when.mid(2, 4), when.mid(6, 2), when.mid(8, 2),
                            when.mid(10, 2), when.mid(12, 2));
        }
        m_table->setItem(r, 2, new QTableWidgetItem(when));
        m_table->setItem(r, 3, new QTableWidgetItem(
            s.page > 0 ? QString::number(s.page) : QStringLiteral("—")));
        m_table->setItem(r, 4, new QTableWidgetItem(
            s.cryptoValid ? QStringLiteral("Valid") : QStringLiteral("NOT valid")));
        m_table->item(r, 4)->setForeground(s.cryptoValid ? QColor(20, 120, 60) : QColor(190, 30, 30));
        QString note = s.reason;
        if (!s.error.isEmpty()) note = s.error;
        m_table->setItem(r, 5, new QTableWidgetItem(note));
    }
    if (sigs.isEmpty()) {
        m_summary->setText(QStringLiteral("%1 — no digital signature found.")
                               .arg(QFileInfo(path).fileName()));
        m_summary->setStyleSheet(QStringLiteral("font-size:12px; color:%1;").arg(dimColor()));
    } else {
        m_summary->setText(QStringLiteral("%1 — %2 signature(s), %3 cryptographically valid.")
                               .arg(QFileInfo(path).fileName()).arg(sigs.size()).arg(valid));
        m_summary->setStyleSheet(QStringLiteral("font-size:12px; color:%1;")
                                     .arg(valid == sigs.size() ? QStringLiteral("#1c7a45")
                                                               : QStringLiteral("#c0392b")));
    }
    if (!err.isEmpty())
        m_summary->setText(m_summary->text() + QStringLiteral("  (%1)").arg(err));
}
