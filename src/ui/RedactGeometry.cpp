#include "RedactGeometry.h"
#include "../core/PdfiumLock.h"
#include "core/PdfDocument.h"

#include <QMutexLocker>

namespace redactui {

PageGeometry pageGeometry(const QString& path, int pageIndex)
{
    PdfDocument document;
    if (!document.open(path) || pageIndex < 0 || pageIndex >= document.pageCount()) return {};

    QMutexLocker lock(&PdfDocument::pdfiumGlobalMutex());
    TR_HOLDER_TAG();
    FPDF_PAGE page = FPDF_LoadPage(document.raw(), pageIndex);
    if (!page) return {};

    PageGeometry geometry;
    double x0 = 0.0, y0 = 0.0, xx = 0.0, yx = 0.0, xy = 0.0, yy = 0.0;
    if (FPDF_DeviceToPage(page, 0, 0, 1, 1, 0, 0, 0, &x0, &y0)
        && FPDF_DeviceToPage(page, 0, 0, 1, 1, 0, 1, 0, &xx, &yx)
        && FPDF_DeviceToPage(page, 0, 0, 1, 1, 0, 0, 1, &xy, &yy)) {
        geometry.displaySizePt = QSizeF(FPDF_GetPageWidth(page), FPDF_GetPageHeight(page));
        geometry.normalizedToPage = QTransform(xx - x0, yx - y0, xy - x0, yy - y0, x0, y0);
    }
    FPDF_ClosePage(page);
    return geometry;
}

} // namespace redactui
