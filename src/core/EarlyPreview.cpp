#include "EarlyPreview.h"
#include "PdfiumLock.h"
#include "PdfiumLock.h"
#include "PdfDocument.h"
#include <fpdfview.h>
#include <fpdf_progressive.h>

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <QMutexLocker>
#include <QElapsedTimer>
#include <QDebug>
#include <QFileInfo>

namespace {
constexpr qint64 kMinTotal = 6ll << 20;     // duoi muc nay parse day du da nhanh: khong can anh tam
constexpr qint64 kHeadBytes = 5ll << 19;    // ~2,5 MB nen dau (luong Revit dau tien da ra gan du ban ve)

// Ban trich 1 trang (PDF trong bo nho). Rong = khong hop.
QByteArray subsetPdf(const QString& path) {
    try {
        QPDF src;
        src.setSuppressWarnings(true);
        src.processFile(path.toUtf8().constData());
        if (src.isEncrypted()) return {};
        auto pages = src.getAllPages();
        if (pages.empty()) return {};
        QPDFObjectHandle pg = pages.front();
        if (!pg.hasKey("/MediaBox") || !pg.hasKey("/Resources")) {   // thuoc tinh ke thua -> day xuong trang
            QPDFPageDocumentHelper(src).pushInheritedAttributesToPage();
            pg = src.getAllPages().front();
        }
        QPDFObjectHandle c = pg.getKey("/Contents");
        const int n = c.isArray() ? c.getArrayNItems() : 0;
        if (n < 2) return {};
        qint64 total = 0, acc = 0; int k = 0;
        for (int i = 0; i < n; ++i) {
            QPDFObjectHandle s = c.getArrayItem(i);
            if (!s.isStream()) return {};
            QPDFObjectHandle len = s.getDict().getKey("/Length");
            if (!len.isInteger()) return {};
            total += len.getIntValue();
            if (acc < kHeadBytes) { acc += len.getIntValue(); k = i + 1; }
        }
        if (total < kMinTotal || k >= n) return {};
        QPDFObjectHandle head = QPDFObjectHandle::newArray();
        for (int i = 0; i < k; ++i) head.appendItem(c.getArrayItem(i));
        // Luong dau thuong da > 2,5 MB (k=1): chi giu nua dau cac lenh ve (Windows: ve+parse 2,9 s -> ~1,7 s, 1.6 <= 3 s co bien).
        // Nua sau chi them net mo/nen; ban day du thay anh tam khi parse xong. Loi giai ma => giu nguyen luong.
        try {
            QPDFObjectHandle last = c.getArrayItem(k - 1);
            auto buf = last.getStreamData(qpdf_dl_generalized);
            std::string d(reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize());
            size_t at = d.size() / 2;
            if (const size_t nl = d.find('\n', at); nl != std::string::npos) at = nl;
            d.resize(at);
            last.replaceStreamData(d, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
        } catch (const std::exception&) {}
        pg.replaceKey("/Contents", head);
        pg.removeKey("/Annots");   // chu thich co the keo theo ca cay doi tuong; anh tam khong can
        QPDF out;
        out.emptyPDF();
        QPDFPageDocumentHelper(out).addPage(QPDFPageObjectHelper(pg), false);
        QPDFWriter w(out);
        w.setOutputMemory();
        w.setStreamDataMode(qpdf_s_preserve);
        w.setObjectStreamMode(qpdf_o_disable);
        w.write();
        auto buf = w.getBufferSharedPointer();
        return QByteArray(reinterpret_cast<const char*>(buf->getBuffer()), int(buf->getSize()));
    } catch (const std::exception& e) {
        qDebug().noquote() << "[earlyprev] qpdf loi:" << e.what();
        return {};
    }
}
}

// DE 28/12 (YEU_CAU_ghi_nen): luong nen EarlyPreview nhuong khoa cho lenh sua dang cho.
// Chi cho nhuong TOI DA 200 ms moi lan (tranh doi vo han); khong doi noi dung anh.
static void yieldToPendingEdit() {
    QElapsedTimer w; w.start();
    while (pdfiumEditPending() && w.elapsed() < 200) QThread::msleep(5);
}

QImage EarlyPreview::render(const QString& path, int longSide) {
    QElapsedTimer t; t.start();
    // DE 29/12 muc 1: nap trang (FPDF_LoadPage) giu khoa PDFium ~1,9 s trong mot lan. Khong bat dau luc dang sua/chuot/phim;
    // doi het cua so 2 s (tran 4 s, khong treo). Luong nen, khong giu khoa khi doi.
    // DE 29/12: dang trong cua so sua thi bo qua xem truoc (anh rong), khong nap tai lieu con (~1,6 s giu khoa).
    if (editModeOnNow()) { qDebug().noquote() << "[earlyprev] bo qua: dang sua ms=" << t.elapsed(); return {}; }
    {
        QElapsedTimer wi; wi.start();
        while (inputRecentNow() && wi.elapsed() < 4000) QThread::msleep(50);
    }
    const QByteArray pdf = subsetPdf(path);
    if (pdf.isEmpty()) { qDebug().noquote() << "[earlyprev] khong hop (bo qua) ms=" << t.elapsed(); return {}; }
    const qint64 tCut = t.elapsed();
    // DE 29/12 (Do F): luong nap trang tile giu s_pdfiumMutex ~1,7 s khong cat duoc. Neu khoa ban qua 200 ms
    // thi BO QUA xem truoc (anh rong, nhanh co san) thay vi xep hang sau no roi lam tre ui-finish-edit.
    if (!s_pdfiumMutex.tryLock(200)) {
        qDebug().noquote() << "[earlyprev] bo qua: khoa ban ms=" << t.elapsed();
        return {};
    }
    s_pdfiumMutex.unlock();
    QImage img;
    qint64 tLoad = 0, tRender = 0;
    PdfDocument::libAddRef();
    // DE 28/12 04h30: khoa s_pdfiumMutex chia 2 pha (nap / ve), nha khoa giua hai pha de lenh sua khong phai cho
    // ca lan parse+ve. Tai lieu la ban QPDF rieng trong bo nho nen khong can khoa khi chuyen pha.
    FPDF_DOCUMENT d = nullptr;
    FPDF_PAGE pg = nullptr;
    {
        // T14/T17 (GOP 18/12): dung TimedPdfiumLock (cung khoa s_pdfiumMutex) de khoa nay co thong ke giu khoa
        // va ten nguoi giu; ngu nghia cho/giu khong doi (luong render nen, chap nhan cho).
        // DE 29/12 muc 1 (lockhold EarlyPreview.cpp:110 ~212 ms): tach parse tai lieu va nap trang thanh HAI lan giu
        // khoa; nha khoa giua hai pha de lenh sua chen vao. Tai lieu con la ban QPDF rieng (bo nho), khong dung chung.
        QElapsedTimer tDoc; tDoc.start();
        qint64 msWaitDoc = 0;
        {
            yieldToPendingEdit();
            TimedPdfiumLock lk(__FILE__, __LINE__);
            TR_HOLDER_TAG();
            msWaitDoc = tDoc.elapsed();   // DE 29/12: thoi gian CHO khoa (truoc khi nap), tach khoi thoi gian giu
            d = FPDF_LoadMemDocument64(pdf.constData(), size_t(pdf.size()), nullptr);
        }
        const qint64 msDoc = tDoc.elapsed();
        if (msWaitDoc > 100) qDebug().noquote() << "[earlywait] doc cho khoa ms=" << msWaitDoc;
        // DE 29/12 muc 1: FPDF_LoadPage giu khoa ~1,1 s, khong chia nho duoc. Nhuong cho lenh sua truoc; neu van con
        // lenh sua cho thi bo qua nap trang (pg giu null, anh xem truoc rong) de khoi chan prepare-drag.
        if (d) {
            yieldToPendingEdit();
            // DE 29/12 muc 1 (lan 3): khoa dang ban (tile/edit khac) thi KHONG xep hang sau no; bo qua nap trang.
            // Chi la do thu nhanh, nha khoa ngay; khong thay doi noi dung anh khi duoc nap.
            if (pdfiumEditPending()) {
                qDebug().noquote() << "[earlyprev] bo qua nap trang: dang co lenh sua cho";
            } else if (!s_pdfiumMutex.tryLock(50)) {
                qDebug().noquote() << "[earlyprev] bo qua nap trang: khoa ban (tryLock 50 ms)";
            } else {
                s_pdfiumMutex.unlock();
                TimedPdfiumLock lk(__FILE__, __LINE__);
                TR_HOLDER_TAG();
                pg = FPDF_LoadPage(d, 0);
            }
        }
        tLoad = t.elapsed() - tCut;
        if (msDoc > 100 || tLoad - msDoc > 100)
            qDebug().noquote() << "[earlyload] doc ms=" << msDoc << "page ms=" << (tLoad - msDoc) << "pdfBytes=" << pdf.size();
    }
    // DE 28/12 04h30 (ke giu khoa >300 ms = EarlyPreview.cpp:101, 577 ms): ve bang Start/Continue,
    // moi lat ~20 ms giu khoa rieng roi nha; tranh giu khoa suot ca lan ve trang.
    if (pg) {
        QImage im;
        FPDF_BITMAP bmp = nullptr;
        int bw = 0, bh = 0;
        {
            yieldToPendingEdit();
        TimedPdfiumLock lk(__FILE__, __LINE__);
            TR_HOLDER_TAG();
            const double w = FPDF_GetPageWidth(pg), h = FPDF_GetPageHeight(pg);
            const double sc = w > 0 && h > 0 ? longSide / qMax(w, h) : 0;
            bw = int(w * sc); bh = int(h * sc);
            if (bw > 0 && bh > 0) {
                im = QImage(bw, bh, QImage::Format_ARGB32);
                im.fill(Qt::white);
                bmp = FPDFBitmap_CreateEx(bw, bh, FPDFBitmap_BGRA, im.bits(), im.bytesPerLine());
            }
        }
        if (bmp) {
            struct Slice { QElapsedTimer tm; qint64 ms; };
            Slice sl{QElapsedTimer(), 20};
            IFSDK_PAUSE pause;
            pause.version = 1;
            pause.NeedToPauseNow = [](IFSDK_PAUSE* p) -> FPDF_BOOL {
                auto* s = static_cast<Slice*>(p->user);
                return s->tm.elapsed() >= s->ms;
            };
            pause.user = &sl;
            int st = FPDF_RENDER_TOBECONTINUED;
            bool first = true;
            while (st == FPDF_RENDER_TOBECONTINUED) {
                yieldToPendingEdit();
        TimedPdfiumLock lk(__FILE__, __LINE__);
                TR_HOLDER_TAG();
                sl.tm.restart();
                st = first ? FPDF_RenderPageBitmap_Start(bmp, pg, 0, 0, bw, bh, 0, FPDF_RENDER_LIMITEDIMAGECACHE, &pause)
                           : FPDF_RenderPage_Continue(pg, &pause);
                first = false;
            }
            {
                yieldToPendingEdit();
        TimedPdfiumLock lk(__FILE__, __LINE__);
                TR_HOLDER_TAG();
                FPDF_RenderPage_Close(pg);
                FPDFBitmap_Destroy(bmp);
            }
            if (st == FPDF_RENDER_DONE) img = im.convertToFormat(QImage::Format_RGB32);
        }
    }
    {
        yieldToPendingEdit();
        TimedPdfiumLock lk(__FILE__, __LINE__);
        TR_HOLDER_TAG();
        tRender = t.elapsed() - tCut - tLoad;
        if (pg) FPDF_ClosePage(pg);
        if (d) FPDF_CloseDocument(d);
    }
    PdfDocument::libRelease();
    qDebug().noquote() << "[earlyprev] anh tam" << img.width() << "x" << img.height() << "cat=" << tCut << "ms parse+nap=" << tLoad << "ms ve=" << tRender << "ms tong=" << t.elapsed()
                       << "ms (tep" << QFileInfo(path).size() / 1048576 << "MB, ban trich" << pdf.size() / 1024 << "KB)";
    return img;
}
