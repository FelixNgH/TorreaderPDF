#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// 🔴 TR-RC3 (mục 4.9) — ĐƯỜNG ĐÓNG TÀI LIỆU DUY NHẤT cho mọi doc đã đăng ký
// với PageCache (doc mở bằng FPDF_LoadDocument / FPDF_CreateNewDocument rồi được
// AnnotationManager / PdfRenderer / probe dùng).
// ══════════════════════════════════════════════════════════════════════════════
// BẰNG CHỨNG (TR-RC3, `--annot-selftest` crash 3/3, 0xC0000005 @ pdfium.dll+0x6BE67):
//   • `AnnotationManager::loadAll` gọi `loadPage(p, nullptr)` trên luồng chính ⇒
//     nhánh "không chờ" trả danh sách RỖNG và đẩy `PageCache::prefetch` sang
//     QtConcurrent (log: `[annot] loadPage SKIP — page chua vao cache, day sang
//     prefetch page= 0`) ⇒ `annotations found = 0`.
//   • Probe đóng tài liệu bằng `FPDF_CloseDocument` TRẦN, không `beginClose`,
//     không `PageCache::forgetDocument` ⇒ luồng prefetch vẫn đang trong
//     `FPDF_LoadPage(doc,0)` (tid khác) khi doc bị giải phóng ⇒ đọc vùng đã free.
//   • Sau đó `~AnnotationManager` mới gọi `PageCache::forgetDocument(doc)` trên
//     doc ĐÃ chết ⇒ `FPDF_ClosePage` handle treo ⇒ cùng offset crash.
//
// ⇒ GỐC KHÔNG PHẢI PROBE: bất kỳ ai đóng doc mà PageCache còn giữ trang đều đi
//   vào đúng cái bẫy này. Vì vậy gom về MỘT hàm, đúng thứ tự đã chứng minh ở
//   `PdfDocument::close()`:
//     (a) beginClose  — bật cờ huỷ + CHỜ task nền (KHÔNG giữ s_pdfiumMutex);
//     (b) giữ khoá PDFium;
//     (c) PageCache::forgetDocument — đóng FPDF_PAGE/TP TRƯỚC khi doc chết;
//     (d) FPDF_CloseDocument;
//     (e) trdoc::forget + PageCache::documentClosed (đánh dấu handle đã free để
//         lời gọi forgetDocument đến MUỘN — ví dụ từ ~AnnotationManager — là no-op).
// ⛔ Đừng gọi hàm này khi ĐANG giữ s_pdfiumMutex (QMutex không đệ quy).
#include "DocTaskGate.h"
#include "PageCache.h"
#include "PdfiumLock.h"
#include <QDebug>

namespace trdoc {

// Trả false ⇔ quá trần chờ (còn việc nền giữ doc) ⇒ ĐÃ KHÔNG đóng, doc vẫn sống.
inline bool closeDocument(FPDF_DOCUMENT doc, const char* where, int waitMs = 3000) {
    if (!doc) return true;
    if (!beginClose(doc, waitMs, where)) {
        qCritical().noquote() << "[dongdoc] KHONG dong doc (qua tran) tai=" << where;
        return false;
    }
    {
        TimedPdfiumLock lk(where, 0);
        PageCache::forgetDocument(doc);
        PdfCloseTrace::docCloseBegin(doc, where);
        FPDF_CloseDocument(doc);
        g_pdfiumDocClose.fetchAndAddOrdered(1);
        PdfCloseTrace::docCloseDone(doc, where);
    }
    forget(doc);
    PageCache::documentClosed(doc);
    return true;
}

}  // namespace trdoc
