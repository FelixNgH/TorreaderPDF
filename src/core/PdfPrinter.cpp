#include "PdfPrinter.h"
#include <QPainter>
#include <QPrinter>
#include <fpdfview.h>

PdfPrinter::PdfPrinter(QObject* parent) : QObject(parent) {}

void PdfPrinter::printPage(FPDF_DOCUMENT doc, QPrinter* printer, int pageIdx) {
    QPainter painter(printer);
    drawPage(doc, printer, &painter, pageIdx);
}

// Ve MOT trang len painter dang mo (nhieu trang: dung CHUNG mot QPainter va goi printer->newPage()
// giua cac trang; tao QPainter moi cho moi trang se chi ra duoc 1 trang).
void PdfPrinter::drawPage(FPDF_DOCUMENT doc, QPrinter* printer, QPainter* painter, int pageIdx) {
    FPDF_PAGE page = FPDF_LoadPage(doc, pageIdx);
    if (!page) return;

    double pageW = FPDF_GetPageWidth(page);
    double pageH = FPDF_GetPageHeight(page);
    // Ve thang o kich thuoc dich (trang giay x dpi) thay vi kich thuoc goc: trang A1 o 300 dpi la ~70 MP
    // (hang tram MB) nhung khi in ra A4 chi can ~9 MP.
    const QRectF devRect = printer->pageRect(QPrinter::DevicePixel);
    const QSizeF fit = QSizeF(pageW, pageH).scaled(devRect.size(), Qt::KeepAspectRatio);
    int pixW = qMax(1, static_cast<int>(fit.width()));
    int pixH = qMax(1, static_cast<int>(fit.height()));
    // Tran bo nho: toi da ~12000 px moi chieu.
    if (pixW > 12000 || pixH > 12000) {
        const double k = 12000.0 / qMax(pixW, pixH);
        pixW = qMax(1, int(pixW * k)); pixH = qMax(1, int(pixH * k));
    }

    QImage img(pixW, pixH, QImage::Format_BGR888);   // PDFium BGR: dung RGB888 se doi mau do<->xanh
    img.fill(Qt::white);  // bb-ok: mau du lieu/overlay/test

    FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(
        pixW, pixH, FPDFBitmap_BGR, img.bits(), img.bytesPerLine());
    if (!bitmap) { FPDF_ClosePage(page); return; } // guard: alloc failure
    FPDF_RenderPageBitmap(bitmap, page, 0, 0, pixW, pixH, 0, FPDF_RENDER_LIMITEDIMAGECACHE | FPDF_ANNOT);   // FPDF_ANNOT: in ca chu thich
    FPDFBitmap_Destroy(bitmap);
    FPDF_ClosePage(page);

    // Goc toa do painter = goc vung in duoc => ve tu (0,0), can giua.
    QSizeF scaled = QSizeF(pixW, pixH).scaled(devRect.size(), Qt::KeepAspectRatio);
    QRectF dst(QPointF((devRect.width() - scaled.width()) / 2.0,
                       (devRect.height() - scaled.height()) / 2.0), scaled);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->drawImage(dst, img);
}

void PdfPrinter::printRange(FPDF_DOCUMENT doc, QPrinter* printer, int first, int last) {
    int total = last - first + 1;
    QPainter painter(printer);
    for (int i = first; i <= last; ++i) {
        if (i > first) printer->newPage();
        drawPage(doc, printer, &painter, i);
        emit progress(i - first + 1, total);
    }
}

void PdfPrinter::printAll(FPDF_DOCUMENT doc, QPrinter* printer) {
    int n = FPDF_GetPageCount(doc);
    if (n > 0) printRange(doc, printer, 0, n - 1);
}
