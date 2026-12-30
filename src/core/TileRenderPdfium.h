#pragma once
// L2 TileView: ham ve 1 o (px) cua trang bang PDFium, dung cho TileView::RenderFn.
// Quy tac: moi truy cap PDFium nam trong s_pdfiumMutex (tung lat, khong giu suot lat ve);
// trang lay qua PageCache::acquire va tra bang PageBorrow (cap doi acquire/release);
// FPDF_RenderPageBitmap_Start/Continue co PAUSE de huy giua chung.
#include <QImage>
#include <QRect>
#include <QSizeF>
#include <QVector>
#include <fpdfview.h>
#include <functional>

namespace tr::core {

// Ve vung px cua trang `page` (chi so 0-based) o ti le scale (pixel/pt).
// Tra QImage rong neu huy, loi, hoac trang khong nap duoc.
// hideOwnOverlay: true (mac dinh) = giau markup lop phu ve duoc khoi o nen (lop phu ve no).
// false = trang co overlay tat (PdfRenderer::pageAnnotOverlayOf==0): markup phai nam trong o.
QImage renderTilePdfium(FPDF_DOCUMENT doc, int page, double scale, QRect px,
                        QSizeF pageSizePt, const std::function<bool()>& cancelled,
                        bool hideOwnOverlay = true);

} // namespace tr::core
