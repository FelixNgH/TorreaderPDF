#include "PrintDialog.h"
#include "core/PdfPrinter.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QComboBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QPrintDialog>
#include <QPrinterInfo>
#include <memory>
#include <QPainter>
#include <fpdfview.h>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QMessageBox>
#include <QPageSize>
#include <QElapsedTimer>
#include <QtConcurrent>
#include <QDebug>

static const QString kPdfPrinter = QStringLiteral("Save as PDF");

PrintDialog::PrintDialog(PdfDocument* doc, QWidget* parent)
    : QDialog(parent), m_doc(doc) {
    m_printerFut = QtConcurrent::run([] { return std::make_shared<QPrinter>(); });
    setWindowTitle("Print — TorReader PDF");
    setMinimumWidth(420);

    auto* form = new QFormLayout;
    form->setVerticalSpacing(10);
    form->setHorizontalSpacing(12);
    form->setContentsMargins(4, 6, 4, 6);

    // Printer selection
    m_printerCombo = new QComboBox;
    {
        // Luon co muc "Save as PDF" (khong phu thuoc may in) — may khong co may in van "in" duoc ra PDF.
        QElapsedTimer et; et.start();
        QStringList printers = QPrinterInfo::availablePrinterNames();
        qDebug().noquote() << "[print] liet ke may in ms=" << et.elapsed();
        for (const QString& name : printers)
            m_printerCombo->addItem(name);
        m_printerCombo->addItem(kPdfPrinter);
        if (!printers.isEmpty()) {
            QString defaultName = QPrinterInfo::defaultPrinter().printerName();
            int idx = printers.indexOf(defaultName);
            if (idx >= 0) m_printerCombo->setCurrentIndex(idx);
        } else {
            m_printerCombo->setCurrentIndex(m_printerCombo->count() - 1);
        }
    }
    form->addRow("Printer:", m_printerCombo);

    // Paper size
    m_paperCombo = new QComboBox;
    m_paperCombo->addItem("A4",      QVariant::fromValue(QPageSize::A4));
    m_paperCombo->addItem("A2",      QVariant::fromValue(QPageSize::A2));
    m_paperCombo->addItem("A1",      QVariant::fromValue(QPageSize::A1));
    m_paperCombo->addItem("A3",      QVariant::fromValue(QPageSize::A3));
    m_paperCombo->addItem("A5",      QVariant::fromValue(QPageSize::A5));
    m_paperCombo->addItem("Letter",  QVariant::fromValue(QPageSize::Letter));
    m_paperCombo->addItem("Legal",   QVariant::fromValue(QPageSize::Legal));
    m_paperCombo->addItem("Tabloid", QVariant::fromValue(QPageSize::Tabloid));
    m_paperCombo->setCurrentIndex(0); // A4 default
    form->addRow("Paper size:", m_paperCombo);

    // Color mode
    m_colorCombo = new QComboBox;
    m_colorCombo->addItem("Color",      QVariant::fromValue(int(QPrinter::Color)));
    m_colorCombo->addItem("Grayscale",  QVariant::fromValue(int(QPrinter::GrayScale)));
    m_colorCombo->setCurrentIndex(0);
    form->addRow("Color mode:", m_colorCombo);

    // Print quality (DPI)
    m_dpiCombo = new QComboBox;
    m_dpiCombo->addItems({"150 dpi", "300 dpi", "600 dpi"});
    m_dpiCombo->setCurrentIndex(1);
    form->addRow("Quality:", m_dpiCombo);

    // Page range
    m_rangeEdit = new QLineEdit;
    m_rangeEdit->setPlaceholderText("All pages  (e.g. 1-3, 5, 7-9)");
    form->addRow("Page range:", m_rangeEdit);

    // Fit to page
    m_fitPage = new QCheckBox("Scale to fit page");
    m_fitPage->setChecked(true);
    form->addRow("", m_fitPage);

    auto* btnRow = new QHBoxLayout;
    btnRow->setContentsMargins(4, 0, 4, 0);   // thang le trai/phai voi cot form (margin 4)
    auto* printerBtn = new QPushButton("Printer settings…");
    auto* printBtn   = new QPushButton("Print");
    auto* cancelBtn  = new QPushButton("Cancel");
    printBtn->setDefault(true);
    // Cao nut deu nhau 32px, rong toi thieu 96px — het lech 28/30/36 va padding khac nhau (DB-01)
    for (auto* b : { printerBtn, printBtn, cancelBtn }) { b->setFixedHeight(32); b->setMinimumWidth(96); }
    btnRow->addWidget(printerBtn);
    btnRow->addStretch();
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(printBtn);

    auto* main = new QVBoxLayout(this);
    main->addLayout(form);
    main->addSpacing(8);
    main->addLayout(btnRow);

    connect(printerBtn, &QPushButton::clicked, this, [this] {
        QPrintDialog dlg(&printer(), this);
        dlg.exec();
    });
    connect(printBtn,  &QPushButton::clicked, this, &PrintDialog::onPrint);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
}

QList<PrintDialog::PageRange> PrintDialog::parseRange() const {
    QList<PageRange> result;
    QString text = m_rangeEdit->text().trimmed();
    int maxPage = m_doc->pageCount() - 1;

    if (text.isEmpty()) {
        result.append({0, maxPage});
        return result;
    }
    for (const QString& part : text.split(',', Qt::SkipEmptyParts)) {
        if (part.contains('-')) {
            QStringList lr = part.split('-');
            if (lr.size() == 2) {
                int f = lr[0].trimmed().toInt() - 1;
                int l = lr[1].trimmed().toInt() - 1;
                result.append({qBound(0,f,maxPage), qBound(0,l,maxPage)});
            }
        } else {
            int p = part.trimmed().toInt() - 1;
            if (p >= 0 && p <= maxPage) result.append({p, p});
        }
    }
    if (result.isEmpty()) result.append({0, maxPage});
    return result;
}

void PrintDialog::onPrint() {
    if (!m_doc || !m_doc->isOpen()) return;

    // Apply printer selection
    QString pdfOut;
    {
        QString selectedPrinter = m_printerCombo->currentText();
        if (selectedPrinter == kPdfPrinter) {
            const QString src = m_doc->filePath();
            pdfOut = QFileDialog::getSaveFileName(this, "Save as PDF",
                QFileInfo(src).absolutePath() + "/" + QFileInfo(src).completeBaseName() + "_print.pdf",
                "PDF Files (*.pdf)");
            if (pdfOut.isEmpty()) return;          // nguoi dung huy => giu hop thoai
            if (!pdfOut.endsWith(".pdf", Qt::CaseInsensitive)) pdfOut += ".pdf";
            printer().setOutputFormat(QPrinter::PdfFormat);
            printer().setOutputFileName(pdfOut);
        } else {
            printer().setPrinterName(selectedPrinter);
        }
    }

    // Apply paper size
    auto sizeId = static_cast<QPageSize::PageSizeId>(
        m_paperCombo->currentData().value<QPageSize::PageSizeId>());
    printer().setPageSize(QPageSize(sizeId));

    // Apply color mode
    auto colorMode = static_cast<QPrinter::ColorMode>(
        m_colorCombo->currentData().toInt());
    printer().setColorMode(colorMode);

    // Apply DPI
    int dpi = m_dpiCombo->currentText().split(' ').first().toInt();
    printer().setResolution(dpi);

    PdfPrinter pp;
    connect(&pp, &PdfPrinter::progress, this, [](int, int){});

    auto ranges = parseRange();
    bool first = true;
    std::unique_ptr<QPainter> painter;   // MOT painter cho ca cuon; phai ket thuc truoc khi dong tep
    for (auto& r : ranges) {
        for (int i = r.first; i <= r.last; ++i) {
            // Trang ngang in tren giay ngang, trang dung in giay dung (ban ve A1 ngang).
            { double pw = 0, ph = 0;
              if (FPDF_GetPageSizeByIndex(m_doc->raw(), i, &pw, &ph))
                  printer().setPageOrientation(pw > ph ? QPageLayout::Landscape : QPageLayout::Portrait); }
            if (!first) printer().newPage();
            if (!painter) painter = std::make_unique<QPainter>(&printer());
            pp.drawPage(m_doc->raw(), &printer(), painter.get(), i);
            first = false;
        }
    }
    if (painter) painter->end();
    painter.reset();
    if (!pdfOut.isEmpty()) {
        printer().setOutputFileName(QString());   // ket thuc & dong tep
        if (!QFileInfo::exists(pdfOut))
            QMessageBox::warning(this, "Save as PDF", "Couldn't create the PDF file.");
        else
            QMessageBox::information(this, "Save as PDF", "Saved: " + pdfOut);
    }
    accept();
}

QPrinter& PrintDialog::printer() {
    if (!m_printerPtr) m_printerPtr = m_printerFut.result();   // da xong tu luc mo hop thoai; neu chua thi cho (hiem)
    return *m_printerPtr;
}

void PrintDialog::warmUp() {
    QElapsedTimer et; et.start();
    QPrinterInfo::availablePrinterNames();
    QPrinterInfo::defaultPrinter();
    QPrinter warm;   // QPrinter dau tien nap plugin may in + DEVMODE (~190 ms tren Windows); lam o luong nen de hop thoai khong dung UI
    qDebug().noquote() << "[print] warmUp ms=" << et.elapsed();
}

void PrintDialog::print(PdfDocument* doc, QWidget* parent) {
    QElapsedTimer et; et.start();
    PrintDialog dlg(doc, parent);
    qDebug().noquote() << "[print] dung hop thoai ms=" << et.elapsed();
    dlg.exec();
}
