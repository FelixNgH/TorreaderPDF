// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 (2.5.0) — hộp thoại Convert / Redact / Forms / Edit metadata / Ctrl+K
// ══════════════════════════════════════════════════════════════════════════════
#include "ConvertDialogs.h"
#include "BrandTheme.h"
#include "CommandRegistry.h"
#include "ToolCatalog.h"
#include "core/PdfConvert.h"
#include "core/PdfDocument.h"
#include "core/PdfForm.h"
#include "core/PdfInspect.h"
#include "core/PdfRedact.h"
#include "core/PdfCompare.h"
#include "RedactGeometry.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <fpdf_formfill.h>

namespace {

QString dimStyle() {
    return QStringLiteral("font-size:11px; color:%1;")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim));
}

QLabel* titleLabel(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setStyleSheet(QStringLiteral("font-size:16px; font-weight:600;"));
    return l;
}

// "1-3,5,8" → {0,1,2,4,7}; rỗng → {} (nghĩa là tất cả)
QVector<int> parsePages(const QString& text, int pageCount) {
    QVector<int> out;
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& raw : parts) {
        const QString p = raw.trimmed();
        if (p.isEmpty()) continue;
        const int dash = p.indexOf(QLatin1Char('-'));
        if (dash > 0) {
            const int a = p.left(dash).toInt();
            const int b = p.mid(dash + 1).toInt();
            for (int i = qMin(a, b); i <= qMax(a, b); ++i)
                if (i >= 1 && i <= pageCount && !out.contains(i - 1)) out.append(i - 1);
        } else {
            const int a = p.toInt();
            if (a >= 1 && a <= pageCount && !out.contains(a - 1)) out.append(a - 1);
        }
    }
    return out;
}

}  // namespace

// ══════════════════════════════════════════════════════════════════════════════
// 1. Convert to PDF
// ══════════════════════════════════════════════════════════════════════════════
ConvertToPdfDialog::ConvertToPdfDialog(const QString& startDir, QWidget* parent)
    : QDialog(parent), m_dir(startDir) {
    setWindowTitle(QStringLiteral("Convert to PDF"));
    setModal(true);
    resize(720, 640);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);
    root->addWidget(titleLabel(QStringLiteral("Convert to PDF"), this));

    auto* srcRow = new QHBoxLayout;
    m_rbImages = new QRadioButton(QStringLiteral("Images"), this);
    m_rbText = new QRadioButton(QStringLiteral("Text / Markdown"), this);
    m_rbImages->setChecked(true);
    srcRow->addWidget(m_rbImages);
    srcRow->addWidget(m_rbText);
    srcRow->addStretch(1);
    root->addLayout(srcRow);

    m_stack = new QStackedWidget(this);

    // trang 0 — danh sách ảnh
    auto* imgPage = new QWidget(this);
    auto* imgLay = new QVBoxLayout(imgPage);
    imgLay->setContentsMargins(0, 0, 0, 0);
    m_files = new QListWidget(imgPage);
    m_files->setSelectionMode(QAbstractItemView::ExtendedSelection);
    imgLay->addWidget(m_files, 1);
    auto* fileBtns = new QHBoxLayout;
    auto* addBtn = new QPushButton(QStringLiteral("Add files…"), imgPage);
    auto* delBtn = new QPushButton(QStringLiteral("Remove"), imgPage);
    auto* upBtn = new QPushButton(QStringLiteral("Move up"), imgPage);
    auto* downBtn = new QPushButton(QStringLiteral("Move down"), imgPage);
    fileBtns->addWidget(addBtn);
    fileBtns->addWidget(delBtn);
    fileBtns->addWidget(upBtn);
    fileBtns->addWidget(downBtn);
    fileBtns->addStretch(1);
    imgLay->addLayout(fileBtns);
    auto* hint = new QLabel(QStringLiteral(
                                "One page per image, in the order listed. Multi-frame TIFF files "
                                "become several pages. Drag the list order with Move up/down."),
                            imgPage);
    hint->setWordWrap(true);
    hint->setStyleSheet(dimStyle());
    imgLay->addWidget(hint);
    m_stack->addWidget(imgPage);

    // trang 1 — văn bản
    auto* txtPage = new QWidget(this);
    auto* txtLay = new QVBoxLayout(txtPage);
    txtLay->setContentsMargins(0, 0, 0, 0);
    auto* kindRow = new QHBoxLayout;
    kindRow->addWidget(new QLabel(QStringLiteral("Format:"), txtPage));
    m_textKind = new QComboBox(txtPage);
    m_textKind->addItems({QStringLiteral("Markdown"), QStringLiteral("Plain text")});
    kindRow->addWidget(m_textKind);
    auto* loadBtn = new QPushButton(QStringLiteral("Load from file…"), txtPage);
    kindRow->addWidget(loadBtn);
    kindRow->addStretch(1);
    txtLay->addLayout(kindRow);
    m_text = new QPlainTextEdit(txtPage);
    m_text->setPlaceholderText(
        QStringLiteral("Paste or type the text here, or use “Load from file…”."));
    txtLay->addWidget(m_text, 1);
    m_stack->addWidget(txtPage);

    root->addWidget(m_stack, 1);

    // tuỳ chọn trang
    auto* box = new QGroupBox(QStringLiteral("Page setup"), this);
    auto* form = new QFormLayout(box);
    m_sheet = new QComboBox(box);
    m_sheet->addItems({QStringLiteral("Fit the image"), QStringLiteral("A4"), QStringLiteral("A3"),
                       QStringLiteral("A5"), QStringLiteral("Letter"), QStringLiteral("Legal")});
    m_sheet->setCurrentIndex(1);
    form->addRow(QStringLiteral("Paper size"), m_sheet);
    m_orient = new QComboBox(box);
    m_orient->addItems({QStringLiteral("Portrait"), QStringLiteral("Landscape")});
    form->addRow(QStringLiteral("Orientation"), m_orient);
    m_margin = new QDoubleSpinBox(box);
    m_margin->setRange(0, 50);
    m_margin->setSuffix(QStringLiteral(" mm"));
    m_margin->setValue(10);
    form->addRow(QStringLiteral("Margin"), m_margin);
    m_fit = new QCheckBox(QStringLiteral("Shrink to fit the page (keep aspect ratio)"), box);
    m_fit->setChecked(true);
    form->addRow(QString(), m_fit);
    root->addWidget(box);

    auto* outRow = new QHBoxLayout;
    outRow->addWidget(new QLabel(QStringLiteral("Save as:"), this));
    m_out = new QLineEdit(this);
    outRow->addWidget(m_out, 1);
    auto* outBtn = new QPushButton(QStringLiteral("Browse…"), this);
    outRow->addWidget(outBtn);
    root->addLayout(outRow);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(dimStyle());
    root->addWidget(m_status);

    auto* btns = new QHBoxLayout;
    btns->addStretch(1);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    m_run = new QPushButton(QStringLiteral("Convert"), this);
    m_run->setDefault(true);
    btns->addWidget(closeBtn);
    btns->addWidget(m_run);
    root->addLayout(btns);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_run, &QPushButton::clicked, this, [this] { run(); });
    connect(addBtn, &QPushButton::clicked, this, [this] { addFiles(); });
    connect(delBtn, &QPushButton::clicked, this, [this] { removeFile(); });
    connect(upBtn, &QPushButton::clicked, this, [this] { moveFile(-1); });
    connect(downBtn, &QPushButton::clicked, this, [this] { moveFile(1); });
    connect(loadBtn, &QPushButton::clicked, this, [this] { loadTextFile(); });
    connect(outBtn, &QPushButton::clicked, this, [this] { browseOut(); });
    connect(m_rbImages, &QRadioButton::toggled, this,
            [this](bool on) { m_stack->setCurrentIndex(on ? 0 : 1); });
    connect(m_files, &QListWidget::itemSelectionChanged, this, [this] {
        if (m_out->text().isEmpty() && !m_files->selectedItems().isEmpty())
            m_status->setText(QStringLiteral("%1 file(s) queued.").arg(m_files->count()));
    });
}

void ConvertToPdfDialog::addFiles() {
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("Choose images"), m_dir,
        QStringLiteral("Images (*.jpg *.jpeg *.png *.webp *.bmp *.tif *.tiff *.svg);;All files (*)"));
    for (const QString& f : files) {
        m_files->addItem(QDir::toNativeSeparators(f));
        m_dir = QFileInfo(f).absolutePath();
    }
    if (!files.isEmpty()) {
        m_status->setText(QStringLiteral("%1 file(s) queued.").arg(m_files->count()));
        if (m_out->text().isEmpty()) {
            const QString base = QFileInfo(files.first()).completeBaseName();
            m_out->setText(QDir::toNativeSeparators(
                QDir(m_dir).filePath(base + QStringLiteral("_from_images.pdf"))));
        }
    }
}

void ConvertToPdfDialog::removeFile() {
    const auto sel = m_files->selectedItems();
    for (QListWidgetItem* it : sel) delete m_files->takeItem(m_files->row(it));
}

void ConvertToPdfDialog::moveFile(int delta) {
    const int row = m_files->currentRow();
    if (row < 0) return;
    const int to = row + delta;
    if (to < 0 || to >= m_files->count()) return;
    QListWidgetItem* it = m_files->takeItem(row);
    m_files->insertItem(to, it);
    m_files->setCurrentRow(to);
}

void ConvertToPdfDialog::loadTextFile() {
    const QString f = QFileDialog::getOpenFileName(
        this, QStringLiteral("Choose a text file"), m_dir,
        QStringLiteral("Text (*.txt *.md *.markdown);;All files (*)"));
    if (f.isEmpty()) return;
    QFile file(f);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, QStringLiteral("Convert to PDF"),
                             QStringLiteral("Cannot read %1").arg(QDir::toNativeSeparators(f)));
        return;
    }
    m_text->setPlainText(QString::fromUtf8(file.readAll()));
    m_dir = QFileInfo(f).absolutePath();
    const bool md = f.endsWith(QLatin1String(".md"), Qt::CaseInsensitive) ||
                    f.endsWith(QLatin1String(".markdown"), Qt::CaseInsensitive);
    m_textKind->setCurrentIndex(md ? 0 : 1);
    if (m_out->text().isEmpty())
        m_out->setText(QDir::toNativeSeparators(
            QDir(m_dir).filePath(QFileInfo(f).completeBaseName() + QStringLiteral(".pdf"))));
}

void ConvertToPdfDialog::browseOut() {
    const QString f = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save PDF as"),
        m_out->text().isEmpty() ? QDir(m_dir).filePath(QStringLiteral("output.pdf")) : m_out->text(),
        QStringLiteral("PDF (*.pdf)"));
    if (!f.isEmpty()) m_out->setText(QDir::toNativeSeparators(f));
}

bool ConvertToPdfDialog::collectOptions(QString* out, QString* payload, bool* isImages) {
    *isImages = m_rbImages->isChecked();
    *out = QDir::fromNativeSeparators(m_out->text()).trimmed();
    if (out->isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Convert to PDF"),
                                 QStringLiteral("Choose where to save the PDF first."));
        return false;
    }
    if (!out->endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) *out += QStringLiteral(".pdf");
    if (*isImages) {
        if (m_files->count() == 0) {
            QMessageBox::information(this, QStringLiteral("Convert to PDF"),
                                     QStringLiteral("Add at least one image."));
            return false;
        }
        payload->clear();
    } else {
        payload->clear();
        if (m_text->toPlainText().trimmed().isEmpty()) {
            QMessageBox::information(this, QStringLiteral("Convert to PDF"),
                                     QStringLiteral("The text is empty."));
            return false;
        }
    }
    return true;
}

void ConvertToPdfDialog::run() {
    QString out;
    QString payload;
    bool isImages = true;
    if (!collectOptions(&out, &payload, &isImages)) return;

    pdfconv::ToPdfOptions opt;
    opt.sheet = pdfconv::Sheet(qBound(0, m_sheet->currentIndex(), 5));
    opt.landscape = (m_orient->currentIndex() == 1);
    opt.marginMm = m_margin->value();
    opt.fitPage = m_fit->isChecked();

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString err;
    bool ok = false;
    int pages = 0;
    if (isImages) {
        QStringList files;
        for (int i = 0; i < m_files->count(); ++i)
            files << QDir::fromNativeSeparators(m_files->item(i)->text());
        ok = pdfconv::imagesToPdf(files, opt, out, &err, &pages);
    } else {
        const QString title = QFileInfo(out).completeBaseName();
        if (m_textKind->currentIndex() == 0)
            ok = pdfconv::markdownToPdf(m_text->toPlainText(), title, opt, out, &err);
        else
            ok = pdfconv::textToPdf(m_text->toPlainText(), title, opt, out, &err);
        pages = ok ? 1 : 0;
    }
    QApplication::restoreOverrideCursor();

    if (!ok) {
        m_status->setText(QStringLiteral("Failed: %1").arg(err));
        QMessageBox::warning(this, QStringLiteral("Convert to PDF"),
                             QStringLiteral("Could not build the PDF.\n\n%1").arg(err));
        return;
    }
    m_status->setText(QStringLiteral("Written %1 — %2 page(s), %3 KB.")
                          .arg(QDir::toNativeSeparators(out))
                          .arg(pages)
                          .arg(QFileInfo(out).size() / 1024));
    if (QMessageBox::question(this, QStringLiteral("Convert to PDF"),
                              QStringLiteral("The PDF is ready:\n%1\n\nOpen it now?")
                                  .arg(QDir::toNativeSeparators(out)),
                              QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes)
        QDesktopServices::openUrl(QUrl::fromLocalFile(out));
}

// ══════════════════════════════════════════════════════════════════════════════
// 2. Convert from PDF
// ══════════════════════════════════════════════════════════════════════════════
ConvertFromPdfDialog::ConvertFromPdfDialog(const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_src(srcPath) {
    setWindowTitle(QStringLiteral("Convert from PDF"));
    setModal(true);
    resize(660, 470);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);
    root->addWidget(titleLabel(QStringLiteral("Convert from PDF"), this));

    auto* file = new QLabel(QDir::toNativeSeparators(srcPath), this);
    file->setWordWrap(true);
    file->setTextInteractionFlags(Qt::TextSelectableByMouse);
    file->setStyleSheet(dimStyle());
    root->addWidget(file);

    auto* form = new QFormLayout;
    m_kind = new QComboBox(this);
    m_kind->addItems({QStringLiteral("PNG images"), QStringLiteral("JPG images"),
                      QStringLiteral("WebP images"), QStringLiteral("TIFF images"),
                      QStringLiteral("BMP images"), QStringLiteral("Text"),
                      QStringLiteral("SVG (vector)"), QStringLiteral("Tables → CSV"),
                      QStringLiteral("Tables → Excel (.xlsx)")});
    form->addRow(QStringLiteral("Make"), m_kind);

    m_pages = new QLineEdit(this);
    m_pages->setPlaceholderText(QStringLiteral("All pages — or e.g. 1-3,5"));
    form->addRow(QStringLiteral("Pages"), m_pages);

    m_dpi = new QSpinBox(this);
    m_dpi->setRange(50, 600);
    m_dpi->setValue(150);
    m_dpi->setSuffix(QStringLiteral(" dpi"));
    form->addRow(QStringLiteral("Resolution"), m_dpi);

    m_quality = new QSpinBox(this);
    m_quality->setRange(40, 100);
    m_quality->setValue(90);
    form->addRow(QStringLiteral("JPG / WebP quality"), m_quality);

    m_gray = new QCheckBox(QStringLiteral("Grayscale"), this);
    form->addRow(QString(), m_gray);
    m_markers = new QCheckBox(QStringLiteral("Add “=== page N ===” markers"), this);
    m_markers->setChecked(true);
    form->addRow(QString(), m_markers);

    auto* outRow = new QHBoxLayout;
    m_out = new QLineEdit(this);
    outRow->addWidget(m_out, 1);
    auto* outBtn = new QPushButton(QStringLiteral("Browse…"), this);
    outRow->addWidget(outBtn);
    form->addRow(QStringLiteral("Save to"), outRow);
    root->addLayout(form);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(dimStyle());
    root->addWidget(m_status);
    root->addStretch(1);

    auto* btns = new QHBoxLayout;
    btns->addStretch(1);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    auto* runBtn = new QPushButton(QStringLiteral("Convert"), this);
    runBtn->setDefault(true);
    btns->addWidget(closeBtn);
    btns->addWidget(runBtn);
    root->addLayout(btns);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(runBtn, &QPushButton::clicked, this, [this] { run(); });
    connect(outBtn, &QPushButton::clicked, this, [this] { browseOut(); });
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this](int) { syncUi(); });
    syncUi();
}

void ConvertFromPdfDialog::syncUi() {
    const int k = m_kind->currentIndex();
    const bool images = (k <= 4);
    m_dpi->setEnabled(images);
    m_quality->setEnabled(images && (k == 1 || k == 2));
    m_gray->setEnabled(images);
    m_markers->setEnabled(k == 5);
    m_pages->setEnabled(k != 8 || true);

    QString suggest;
    const QString base = QFileInfo(m_src).completeBaseName();
    const QString dir = QFileInfo(m_src).absolutePath();
    switch (k) {
    case 0: suggest = QDir(dir).filePath(base + QStringLiteral("_png")); break;
    case 1: suggest = QDir(dir).filePath(base + QStringLiteral("_jpg")); break;
    case 2: suggest = QDir(dir).filePath(base + QStringLiteral("_webp")); break;
    case 3: suggest = QDir(dir).filePath(base + QStringLiteral("_tiff")); break;
    case 4: suggest = QDir(dir).filePath(base + QStringLiteral("_bmp")); break;
    case 5: suggest = QDir(dir).filePath(base + QStringLiteral(".txt")); break;
    case 6: suggest = QDir(dir).filePath(base + QStringLiteral(".svg")); break;
    case 7: suggest = QDir(dir).filePath(base + QStringLiteral("_tables.csv")); break;
    default: suggest = QDir(dir).filePath(base + QStringLiteral("_tables.xlsx")); break;
    }
    m_out->setText(QDir::toNativeSeparators(suggest));
}

void ConvertFromPdfDialog::browseOut() {
    const int k = m_kind->currentIndex();
    if (k <= 4) {
        const QString d = QFileDialog::getExistingDirectory(
            this, QStringLiteral("Choose the folder for the images"), m_out->text());
        if (!d.isEmpty()) m_out->setText(QDir::toNativeSeparators(d));
        return;
    }
    const QString filter = (k == 5)    ? QStringLiteral("Text (*.txt)")
                           : (k == 6)  ? QStringLiteral("SVG (*.svg)")
                           : (k == 7)  ? QStringLiteral("CSV (*.csv)")
                                       : QStringLiteral("Excel (*.xlsx)");
    const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("Save as"), m_out->text(),
                                                   filter);
    if (!f.isEmpty()) m_out->setText(QDir::toNativeSeparators(f));
}

void ConvertFromPdfDialog::run() {
    const int k = m_kind->currentIndex();
    const QString out = QDir::fromNativeSeparators(m_out->text()).trimmed();
    if (out.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Convert from PDF"),
                                 QStringLiteral("Choose an output location."));
        return;
    }
    int pageCount = 0;
    {
        PdfDocument chk;
        if (chk.open(m_src, QByteArray())) pageCount = chk.pageCount();
    }
    const QVector<int> pages = parsePages(m_pages->text(), pageCount);

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString err;
    QString summary;
    bool ok = false;
    if (k <= 4) {
        pdfconv::ImageExportOptions o;
        o.pages = pages;
        o.dpi = m_dpi->value();
        o.fmt = pdfconv::ImageFmt(k);
        o.quality = m_quality->value();
        o.grayscale = m_gray->isChecked();
        o.stem = QFileInfo(m_src).completeBaseName();
        QStringList written;
        ok = pdfconv::pdfToImages(m_src, o, out, &written, &err);
        if (ok)
            summary = QStringLiteral("%1 image(s) written to %2")
                          .arg(written.size())
                          .arg(QDir::toNativeSeparators(out));
    } else if (k == 5) {
        int chars = 0;
        ok = pdfconv::pdfToText(m_src, pages, m_markers->isChecked(), out, &err, &chars);
        if (ok) summary = QStringLiteral("%1 characters written.").arg(chars);
    } else if (k == 6) {
        int paths = 0, texts = 0;
        const int pg = pages.isEmpty() ? 0 : pages.first();
        ok = pdfconv::pdfToSvg(m_src, pg, out, &err, &paths, &texts);
        if (ok)
            summary = QStringLiteral("Page %1 exported: %2 vector paths, %3 text runs.")
                          .arg(pg + 1)
                          .arg(paths)
                          .arg(texts);
    } else {
        int rows = 0, tables = 0;
        ok = pdfconv::pdfTables(m_src, pages, k == 8, out, &err, &rows, &tables);
        if (ok) summary = QStringLiteral("%1 table(s), %2 row(s).").arg(tables).arg(rows);
    }
    QApplication::restoreOverrideCursor();

    if (!ok) {
        m_status->setText(QStringLiteral("Failed: %1").arg(err));
        QMessageBox::warning(this, QStringLiteral("Convert from PDF"),
                             QStringLiteral("Nothing was written.\n\n%1").arg(err));
        return;
    }
    m_status->setText(summary);
}

// ══════════════════════════════════════════════════════════════════════════════
// 3. Redact
// ══════════════════════════════════════════════════════════════════════════════
RedactDialog::RedactDialog(const QString& srcPath, QWidget* parent,
    const QString& savePath, ApplyAndSave applyAndSave)
    : QDialog(parent), m_src(srcPath), m_savePath(savePath.isEmpty()?srcPath:savePath),
      m_applyAndSave(std::move(applyAndSave)) {
    setObjectName(QStringLiteral("redactDialog"));
    setWindowTitle(QStringLiteral("Redact"));
    setModal(true);
    resize(900, 720);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);
    root->addWidget(titleLabel(QStringLiteral("Redact — delete the content, not just hide it"), this));

    auto* warn = new QLabel(
        QStringLiteral("Drag on the page to mark an area. The text and vector objects under every "
                       "marked area are REMOVED from the file, then a black box is drawn. Image "
                       "pixels are changed only where they intersect the marked area; content "
                       "outside the area stays intact. Save As writes a new file.")
            + (m_applyAndSave ? QStringLiteral(" You can Undo and Redo during this session, even after saving.") : QString()),
        this);
    warn->setWordWrap(true);
    warn->setStyleSheet(dimStyle());
    root->addWidget(warn);

    auto* top = new QHBoxLayout;
    top->addWidget(new QLabel(QStringLiteral("Page"), this));
    m_pageSpin = new QSpinBox(this);
    m_pageSpin->setObjectName(QStringLiteral("redactPageSpin"));
    m_pageSpin->setRange(1, 1);
    m_pageSpin->setMinimumWidth(70);
    top->addWidget(m_pageSpin);
    top->addSpacing(12);
    m_query = new QLineEdit(this);
    m_query->setPlaceholderText(QStringLiteral("Find text to mark, e.g. GROUND FLOOR PLAN"));
    top->addWidget(m_query, 1);
    auto* findBtn = new QPushButton(QStringLiteral("Mark all matches"), this);
    top->addWidget(findBtn);
    root->addLayout(top);

    auto* body = new QHBoxLayout;
    auto* scroll = new QScrollArea(this);
    m_canvas = new QLabel(scroll);
    m_canvas->setObjectName(QStringLiteral("redactCanvas"));
    m_canvas->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_canvas->setCursor(Qt::CrossCursor);
    m_canvas->installEventFilter(this);
    scroll->setWidget(m_canvas);
    scroll->setWidgetResizable(false);
    body->addWidget(scroll, 1);

    auto* side = new QVBoxLayout;
    side->addWidget(new QLabel(QStringLiteral("Marked areas"), this));
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("redactMarkedAreas"));
    side->addWidget(m_list, 1);
    auto* undoBtn = new QPushButton(QStringLiteral("Undo last"), this);
    auto* clearBtn = new QPushButton(QStringLiteral("Clear all"), this);
    side->addWidget(undoBtn);
    side->addWidget(clearBtn);
    auto* sideW = new QWidget(this);
    sideW->setLayout(side);
    sideW->setFixedWidth(260);
    body->addWidget(sideW);
    root->addLayout(body, 1);

    auto* bottom = new QHBoxLayout;
    m_drawBlack = new QCheckBox(QStringLiteral("Draw a black box over each area"), this);
    m_drawBlack->setChecked(true);
    bottom->addWidget(m_drawBlack);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("redactStatus"));
    m_status->setStyleSheet(dimStyle());
    bottom->addWidget(m_status, 1);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    auto* applyBtn = new QPushButton(QStringLiteral("Apply redaction…"), this);
    applyBtn->setObjectName(QStringLiteral("redactApply"));
    applyBtn->setDefault(true);
    bottom->addWidget(closeBtn);
    bottom->addWidget(applyBtn);
    root->addLayout(bottom);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(applyBtn, &QPushButton::clicked, this, [this] { apply(); });
    connect(findBtn, &QPushButton::clicked, this, [this] { findText(); });
    connect(undoBtn, &QPushButton::clicked, this, [this] { undoLast(); });
    connect(clearBtn, &QPushButton::clicked, this, [this] { clearAll(); });
    connect(m_pageSpin, &QSpinBox::valueChanged, this, [this](int v) { showPage(v - 1); });

    {
        PdfDocument d;
        if (d.open(m_src, QByteArray())) m_pages = d.pageCount();
    }
    m_pageSpin->setRange(1, qMax(1, m_pages));
    showPage(0);
}

void RedactDialog::showPage(int page) {
    const QImage img = pdfcmp::renderPage(m_src, page, 110);
    m_geometry = redactui::pageGeometry(m_src, page);
    if (img.isNull() || !m_geometry.isValid()) {
        m_base = {};
        m_canvas->clear();
        m_canvas->setText(QStringLiteral("Cannot render this page."));
        return;
    }

    // Bản vẽ khổ lớn: thu nhỏ cho vừa khung nhìn. Quy đổi bằng kích thước
    // ảnh thực và hình học PDFium, kể cả trang xoay hoặc CropBox lệch gốc.
    QImage shown = img;
    const int maxW = 900;
    if (img.width() > maxW) shown = img.scaledToWidth(maxW, Qt::SmoothTransformation);

    // Vẽ đè các vùng đã đánh dấu của trang này để thấy ngay mình đã khoanh đâu.
    QPixmap pm = QPixmap::fromImage(shown);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const pdfredact::Box& b : m_boxes) {
        if (b.page != page) continue;
        const QRectF px = redactui::pageRectToCanvas(b.rectPt, shown.size(), m_geometry);
        p.fillRect(px, QColor(220, 30, 30, 70));
        p.setPen(QPen(QColor(200, 0, 0), 1.5));
        p.drawRect(px);
    }
    p.end();
    m_base = pm;
    m_canvas->setPixmap(pm);
    m_canvas->resize(pm.size());
}

bool RedactDialog::eventFilter(QObject* o, QEvent* e) {
    if (o != m_canvas) return QDialog::eventFilter(o, e);
    switch (e->type()) {
    case QEvent::MouseButtonPress: {
        auto* me = static_cast<QMouseEvent*>(e);
        if (me->button() != Qt::LeftButton) break;
        if (!m_geometry.isValid() || !m_base.rect().contains(me->pos())) return true;
        m_dragging = true;
        m_dragFrom = me->pos();
        m_dragNow = QRect(m_dragFrom, m_dragFrom);
        return true;
    }
    case QEvent::MouseMove: {
        if (!m_dragging) break;
        auto* me = static_cast<QMouseEvent*>(e);
        m_dragNow = QRect(m_dragFrom, me->pos()).normalized();
        QPixmap copy = m_base;
        QPainter p(&copy);
        p.fillRect(m_dragNow, QColor(30, 120, 220, 60));
        p.setPen(QPen(QColor(20, 90, 200), 1.5, Qt::DashLine));
        p.drawRect(m_dragNow);
        p.end();
        m_canvas->setPixmap(copy);
        return true;
    }
    case QEvent::MouseButtonRelease: {
        if (!m_dragging) break;
        m_dragging = false;
        const auto* me = static_cast<QMouseEvent*>(e);
        const QRect px = QRect(m_dragFrom, me->pos()).normalized().intersected(m_base.rect());
        if (px.width() < 4 || px.height() < 4) { showPage(m_pageSpin->value() - 1); break; }
        const QRectF r = redactui::canvasRectToPage(px, m_base.size(), m_geometry);
        if (r.isEmpty()) return true;
        addBox(m_pageSpin->value() - 1, r);
        showPage(m_pageSpin->value() - 1);
        return true;
    }
    default:
        break;
    }
    return QDialog::eventFilter(o, e);
}

void RedactDialog::addBox(int page, const QRectF& rectPt) {
    pdfredact::Box b;
    b.page = page;
    b.rectPt = rectPt;
    m_boxes.append(b);
    refreshList();
}

void RedactDialog::refreshList() {
    m_list->clear();
    for (const pdfredact::Box& b : m_boxes)
        m_list->addItem(QStringLiteral("p.%1   %2 × %3 pt")
                            .arg(b.page + 1)
                            .arg(b.rectPt.width(), 0, 'f', 0)
                            .arg(b.rectPt.height(), 0, 'f', 0));
    m_status->setText(QStringLiteral("%1 area(s) marked.").arg(m_boxes.size()));
}

void RedactDialog::undoLast() {
    if (!m_boxes.isEmpty()) m_boxes.removeLast();
    refreshList();
    showPage(m_pageSpin->value() - 1);
}

void RedactDialog::clearAll() {
    m_boxes.clear();
    refreshList();
    showPage(m_pageSpin->value() - 1);
}

void RedactDialog::findText() {
    const QString q = m_query->text().trimmed();
    if (q.isEmpty()) return;
    QString err;
    const QVector<pdfredact::Hit> hits = pdfredact::findText(m_src, q, false, &err);
    if (hits.isEmpty()) {
        m_status->setText(QStringLiteral("“%1” was not found.").arg(q));
        return;
    }
    for (const pdfredact::Hit& h : hits) addBox(h.page, h.rectPt);
    m_status->setText(QStringLiteral("Marked %1 match(es) of “%2”.").arg(hits.size()).arg(q));
}

void RedactDialog::apply() {
    if (m_boxes.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Redact"),
                                 QStringLiteral("Mark at least one area first."));
        return;
    }
    const auto answer = QMessageBox::warning(
        this, QStringLiteral("Apply redaction"),
        QStringLiteral("This deletes the text and graphics under the %1 marked "
                       "area(s) in the saved PDF.\n\nSave As writes a new copy.\n\n"
                       "Continue?")
            .arg(m_boxes.size()),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes) return;

    QString suggest =
        QDir(QFileInfo(m_savePath).absolutePath())
            .filePath(QFileInfo(m_savePath).completeBaseName() + QStringLiteral("_redacted.pdf"));
    const QString automationPath = qEnvironmentVariable("TR_REDACT_SAVE_PATH");
    if (!automationPath.isEmpty()) suggest = automationPath;
    QFileDialog saveDialog(this, QStringLiteral("Save redacted copy as"),
                           QFileInfo(suggest).absolutePath(), QStringLiteral("PDF (*.pdf)"));
    saveDialog.setObjectName(QStringLiteral("redactSaveDialog"));
    saveDialog.setAcceptMode(QFileDialog::AcceptSave);
    saveDialog.setFileMode(QFileDialog::AnyFile);
    saveDialog.setOption(QFileDialog::DontUseNativeDialog, true);
    saveDialog.selectFile(QFileInfo(suggest).fileName());
    const QString out = saveDialog.exec() == QDialog::Accepted
        ? saveDialog.selectedFiles().value(0) : QString();
    if (out.isEmpty()) return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    pdfredact::Report rep;
    QString err;
    const auto canonical=[](const QString& path){
        const QFileInfo info(path);
        return QDir::cleanPath(info.exists()?info.canonicalFilePath():info.absoluteFilePath());
    };
#ifdef Q_OS_WIN
    const bool sameTarget=canonical(out).compare(canonical(m_savePath),Qt::CaseInsensitive)==0;
#else
    const bool sameTarget=canonical(out)==canonical(m_savePath);
#endif
    bool ok=false;
    if(sameTarget)err=QStringLiteral("Refusing to overwrite the original PDF");
    else ok=m_applyAndSave?m_applyAndSave(m_boxes,m_drawBlack->isChecked(),out,&rep,&err)
        :pdfredact::apply(m_src,m_boxes,m_drawBlack->isChecked(),out,&rep,&err);
    QApplication::restoreOverrideCursor();

    if (!ok) {
        m_status->setText(QStringLiteral("Failed: %1").arg(err));
        QMessageBox::warning(this, QStringLiteral("Redact"),
                             (m_applyAndSave?QStringLiteral("The PDF was not saved. Applied changes remain available in this Edit PDF Pro session.\n\n%1")
                                            :QStringLiteral("Nothing was written.\n\n%1")).arg(err));
        return;
    }
    m_status->setText(QStringLiteral("Written %1").arg(QDir::toNativeSeparators(out)));
    m_outputPath = out;
    QMessageBox::information(
        this, QStringLiteral("Redact"),
        QStringLiteral("Redaction applied.\n\nPages changed: %1\nText objects removed: %2\n"
                       "Vector objects removed: %3\nPages flattened: %4\n\nSaved as:\n%5")
            .arg(rep.pagesTouched)
            .arg(rep.textRemoved)
            .arg(rep.pathsRemoved)
            .arg(rep.pagesFlattened)
            .arg(QDir::toNativeSeparators(out)));
    accept();
}

// ══════════════════════════════════════════════════════════════════════════════
// 4. Forms
// ══════════════════════════════════════════════════════════════════════════════
FormDialog::FormDialog(const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_src(srcPath) {
    setWindowTitle(QStringLiteral("Fill form"));
    setModal(true);
    resize(900, 680);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);
    root->addWidget(titleLabel(QStringLiteral("Fill form"), this));

    auto* body = new QHBoxLayout;
    m_table = new QTableWidget(0, 4, this);
    m_table->setHorizontalHeaderLabels({QStringLiteral("Field"), QStringLiteral("Type"),
                                        QStringLiteral("Page"), QStringLiteral("Value")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setShowGrid(false);
    m_table->setAlternatingRowColors(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setStretchLastSection(true);
    body->addWidget(m_table, 3);

    auto* pv = new QVBoxLayout;
    pv->addWidget(new QLabel(QStringLiteral("Preview (page 1)"), this));
    m_preview = new QLabel(this);
    m_preview->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    m_preview->setMinimumWidth(300);
    pv->addWidget(m_preview, 1);
    auto* pvW = new QWidget(this);
    pvW->setLayout(pv);
    body->addWidget(pvW, 2);
    root->addLayout(body, 1);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(dimStyle());
    root->addWidget(m_status);

    auto* btns = new QHBoxLayout;
    btns->addStretch(1);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    auto* saveBtn = new QPushButton(QStringLiteral("Fill && save as…"), this);
    saveBtn->setDefault(true);
    btns->addWidget(closeBtn);
    btns->addWidget(saveBtn);
    root->addLayout(btns);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, this, [this] { saveAs(); });

    loadFields();
}

void FormDialog::loadFields() {
    QString err;
    m_fields = pdfform::listFields(m_src, &err);
    m_table->setRowCount(m_fields.size());
    for (int i = 0; i < m_fields.size(); ++i) {
        const pdfform::Field& f = m_fields[i];
        auto* name = new QTableWidgetItem(f.name);
        name->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (!f.tooltip.isEmpty()) name->setToolTip(f.tooltip);
        m_table->setItem(i, 0, name);

        auto* type = new QTableWidgetItem(pdfform::typeName(f.type));
        type->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        m_table->setItem(i, 1, type);

        auto* page = new QTableWidgetItem(QString::number(f.page + 1));
        page->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        m_table->setItem(i, 2, page);

        if (f.type == FPDF_FORMFIELD_CHECKBOX || f.type == FPDF_FORMFIELD_RADIOBUTTON) {
            auto* cb = new QCheckBox(m_table);
            cb->setChecked(!f.value.isEmpty() && f.value.compare(QLatin1String("Off"),
                                                                 Qt::CaseInsensitive) != 0);
            cb->setProperty("field", f.name);
            m_table->setCellWidget(i, 3, cb);
        } else if (!f.options.isEmpty()) {
            auto* combo = new QComboBox(m_table);
            combo->addItems(f.options);
            combo->setEditable(true);
            if (!f.value.isEmpty()) combo->setCurrentText(f.value);
            combo->setProperty("field", f.name);
            m_table->setCellWidget(i, 3, combo);
        } else {
            auto* item = new QTableWidgetItem(f.value);
            if (f.readOnly) item->setFlags(Qt::ItemIsEnabled);
            m_table->setItem(i, 3, item);
        }
    }

    if (m_fields.isEmpty())
        m_status->setText(QStringLiteral("This PDF has no fillable form fields."));
    else
        m_status->setText(QStringLiteral("%1 field(s). Edit the Value column, then “Fill & save as…”.")
                              .arg(m_fields.size()));

    const QImage img = pdfform::renderPageWithFields(m_src, 0, 110, &err);
    if (!img.isNull())
        m_preview->setPixmap(QPixmap::fromImage(img).scaledToWidth(360, Qt::SmoothTransformation));
}

void FormDialog::saveAs() {
    if (m_fields.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Fill form"),
                                 QStringLiteral("There is nothing to fill in this PDF."));
        return;
    }
    QMap<QString, QString> values;
    for (int i = 0; i < m_fields.size(); ++i) {
        const pdfform::Field& f = m_fields[i];
        if (auto* cb = qobject_cast<QCheckBox*>(m_table->cellWidget(i, 3)))
            values.insert(f.name, cb->isChecked() ? QStringLiteral("Yes") : QStringLiteral("Off"));
        else if (auto* combo = qobject_cast<QComboBox*>(m_table->cellWidget(i, 3)))
            values.insert(f.name, combo->currentText());
        else if (QTableWidgetItem* it = m_table->item(i, 3))
            values.insert(f.name, it->text());
    }

    const QString suggest =
        QDir(QFileInfo(m_src).absolutePath())
            .filePath(QFileInfo(m_src).completeBaseName() + QStringLiteral("_filled.pdf"));
    const QString out = QFileDialog::getSaveFileName(this, QStringLiteral("Save filled copy as"),
                                                     suggest, QStringLiteral("PDF (*.pdf)"));
    if (out.isEmpty()) return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    pdfform::FillResult res;
    QString err;
    const bool ok = pdfform::fill(m_src, values, out, &res, &err);
    QApplication::restoreOverrideCursor();

    if (!ok) {
        m_status->setText(QStringLiteral("Failed: %1").arg(err));
        QMessageBox::warning(this, QStringLiteral("Fill form"),
                             QStringLiteral("Nothing was written.\n\n%1").arg(err));
        return;
    }
    m_status->setText(QStringLiteral("%1 field(s) filled — saved to %2")
                          .arg(res.filled)
                          .arg(QDir::toNativeSeparators(out)));

    // xác nhận bằng cách đọc lại
    int same = 0;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        if (pdfform::fieldValue(out, it.key(), &err) == it.value()) ++same;

    const QImage img = pdfform::renderPageWithFields(out, 0, 110, &err);
    if (!img.isNull())
        m_preview->setPixmap(QPixmap::fromImage(img).scaledToWidth(360, Qt::SmoothTransformation));

    QMessageBox::information(this, QStringLiteral("Fill form"),
                             QStringLiteral("%1 of %2 field(s) stored and read back correctly.\n\n%3")
                                 .arg(same)
                                 .arg(values.size())
                                 .arg(QDir::toNativeSeparators(out)));
}

// ══════════════════════════════════════════════════════════════════════════════
// 5. Edit metadata
// ══════════════════════════════════════════════════════════════════════════════
MetaEditDialog::MetaEditDialog(const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_src(srcPath) {
    setWindowTitle(QStringLiteral("Edit metadata"));
    setModal(true);
    resize(640, 560);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);
    root->addWidget(titleLabel(QStringLiteral("Edit metadata"), this));

    auto* file = new QLabel(QDir::toNativeSeparators(srcPath), this);
    file->setWordWrap(true);
    file->setStyleSheet(dimStyle());
    root->addWidget(file);

    pdfin::Meta m;
    QString err;
    pdfin::readMeta(srcPath, QByteArray(), &m, &err);

    auto* form = new QFormLayout;
    auto add = [&](const QString& label, QLineEdit** target, const QString& value) {
        *target = new QLineEdit(value, this);
        form->addRow(label, *target);
    };
    add(QStringLiteral("Title"), &m_title, m.title);
    add(QStringLiteral("Author"), &m_author, m.author);
    add(QStringLiteral("Subject"), &m_subject, m.subject);
    add(QStringLiteral("Keywords"), &m_keywords, m.keywords);
    add(QStringLiteral("Creator"), &m_creator, m.creator);
    add(QStringLiteral("Producer"), &m_producer, m.producer);
    add(QStringLiteral("Created (PDF date)"), &m_created, m.createdRaw);
    add(QStringLiteral("Modified (PDF date)"), &m_modified, m.modifiedRaw);
    root->addLayout(form);

    auto* hint = new QLabel(
        QStringLiteral("Leave a box empty to remove that entry. Dates use the PDF form "
                       "D:YYYYMMDDHHmmSS+HH'mm'."),
        this);
    hint->setWordWrap(true);
    hint->setStyleSheet(dimStyle());
    root->addWidget(hint);

    auto* outRow = new QHBoxLayout;
    outRow->addWidget(new QLabel(QStringLiteral("Save as:"), this));
    m_out = new QLineEdit(this);
    m_out->setText(QDir::toNativeSeparators(
        QDir(QFileInfo(srcPath).absolutePath())
            .filePath(QFileInfo(srcPath).completeBaseName() + QStringLiteral("_meta.pdf"))));
    outRow->addWidget(m_out, 1);
    auto* outBtn = new QPushButton(QStringLiteral("Browse…"), this);
    outRow->addWidget(outBtn);
    root->addLayout(outRow);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(dimStyle());
    root->addWidget(m_status);
    root->addStretch(1);

    auto* btns = new QHBoxLayout;
    btns->addStretch(1);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);
    auto* saveBtn = new QPushButton(QStringLiteral("Save a copy"), this);
    saveBtn->setDefault(true);
    btns->addWidget(closeBtn);
    btns->addWidget(saveBtn);
    root->addLayout(btns);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, this, [this] { save(); });
    connect(outBtn, &QPushButton::clicked, this, [this] { browseOut(); });
}

void MetaEditDialog::browseOut() {
    const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("Save a copy as"),
                                                   m_out->text(), QStringLiteral("PDF (*.pdf)"));
    if (!f.isEmpty()) m_out->setText(QDir::toNativeSeparators(f));
}

void MetaEditDialog::save() {
    const QString out = QDir::fromNativeSeparators(m_out->text()).trimmed();
    if (out.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Edit metadata"),
                                 QStringLiteral("Choose where to save the copy."));
        return;
    }
    pdfin::InfoEdit e;
    e.title = m_title->text();
    e.author = m_author->text();
    e.subject = m_subject->text();
    e.keywords = m_keywords->text();
    e.creator = m_creator->text();
    e.producer = m_producer->text();
    e.createdRaw = m_created->text();
    e.modifiedRaw = m_modified->text();

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString err;
    const bool ok = pdfin::writeMeta(m_src, e, out, QByteArray(), &err);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        m_status->setText(QStringLiteral("Failed: %1").arg(err));
        QMessageBox::warning(this, QStringLiteral("Edit metadata"),
                             QStringLiteral("Nothing was written.\n\n%1").arg(err));
        return;
    }
    m_status->setText(QStringLiteral("Saved %1").arg(QDir::toNativeSeparators(out)));
    QMessageBox::information(this, QStringLiteral("Edit metadata"),
                             QStringLiteral("Metadata written to:\n%1")
                                 .arg(QDir::toNativeSeparators(out)));
}

// ══════════════════════════════════════════════════════════════════════════════
// 6. Command palette (Ctrl+K)
// ══════════════════════════════════════════════════════════════════════════════
CommandPalette::CommandPalette(QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("Command palette"));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setModal(true);
    resize(620, 430);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(8);

    m_edit = new QLineEdit(this);
    m_edit->setPlaceholderText(QStringLiteral("Type a command or a tool name…"));
    m_edit->setStyleSheet(QStringLiteral("font-size:14px; padding:8px;"));
    root->addWidget(m_edit);

    m_list = new QListWidget(this);
    m_list->setAlternatingRowColors(true);
    root->addWidget(m_list, 1);

    auto* hint = new QLabel(QStringLiteral("Enter to run · Esc to close"), this);
    hint->setStyleSheet(dimStyle());
    root->addWidget(hint);

    // Nguồn 1: mọi tool trong danh mục Tools
    for (const toolcat::Group& g : toolcat::groups()) {
        for (const toolcat::Entry& e : g.tools) {
            Item it;
            it.id = e.id;
            it.title = e.label;
            it.group = g.label;
            m_all.append(it);
        }
    }
    // Nguồn 2: mọi lệnh đã đăng ký trong CommandRegistry
    for (auto it = TrCmd::store().constBegin(); it != TrCmd::store().constEnd(); ++it) {
        bool dup = false;
        for (const Item& x : m_all)
            if (x.id == it.key()) { dup = true; break; }
        if (dup) continue;
        Item x;
        x.id = it.key();
        x.title = it.value().title;
        x.group = it.value().where.isEmpty() ? QStringLiteral("Command") : it.value().where;
        x.shortcut = it.value().shortcut;
        m_all.append(x);
    }

    connect(m_edit, &QLineEdit::textChanged, this, [this](const QString& t) { filter(t); });
    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem*) { activateCurrent(); });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem*) { activateCurrent(); });

    filter(QString());
    m_edit->setFocus();
}

void CommandPalette::filter(const QString& text) {
    m_list->clear();
    const QString needle = text.trimmed();
    for (const Item& it : m_all) {
        if (!needle.isEmpty() && !it.title.contains(needle, Qt::CaseInsensitive) &&
            !it.group.contains(needle, Qt::CaseInsensitive) &&
            !it.id.contains(needle, Qt::CaseInsensitive))
            continue;
        QString label = it.title;
        if (!it.group.isEmpty()) label += QStringLiteral("     ") + it.group;
        if (!it.shortcut.isEmpty()) label += QStringLiteral("     ") + it.shortcut;
        auto* row = new QListWidgetItem(label, m_list);
        row->setData(Qt::UserRole, it.id);
    }
    if (m_list->count() > 0) m_list->setCurrentRow(0);
}

void CommandPalette::activateCurrent() {
    QListWidgetItem* row = m_list->currentItem();
    if (!row) return;
    const QString id = row->data(Qt::UserRole).toString();
    if (id.isEmpty()) return;
    accept();
    emit runRequested(id);
}
