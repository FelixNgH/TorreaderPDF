#include "EarlyOpen.h"
#include "PdfiumLock.h"
#include "PdfiumLock.h"
#include "PdfDocument.h"
#include "PageCache.h"
#include "PdfiumLock.h"
#include "DocTaskGate.h"
#include "EarlyPreview.h"
#include <QtConcurrent>
#include <QPromise>
#include <QFileInfo>
#include <QDebug>
#include <QElapsedTimer>
#include <memory>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {
QElapsedTimer g_loadClock = [] { QElapsedTimer t; t.start(); return t; }();   // Linux: moc = luc nap thu vien
struct State {
    QString canon;
    std::unique_ptr<PdfDocument> doc;
    QFuture<bool> fut;
    QFuture<QImage> prev;   // anh tam trang 0 (EarlyPreview) — chay truoc, giu khoa PDFium ngan
    qint64 startedMs = 0;
};
std::unique_ptr<State> g_state;   // chi luong chinh cham
QElapsedTimer g_clock;
}

void EarlyOpen::start(const QString& path) {
    if (g_state) return;
    const QFileInfo fi(path);
    if (!fi.isFile() || fi.suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) != 0) return;
    if (!g_clock.isValid()) g_clock.start();
    auto st = std::make_unique<State>();
    st->canon = fi.canonicalFilePath();
    st->doc = std::make_unique<PdfDocument>();
    st->startedMs = g_clock.elapsed();
    PdfDocument* d = st->doc.get();
    const QString p = path;
    // Cung dau hieu "khan" nhu duong mo thuong (MainWindow::openFile): viec nen nhuong khoa cho viec mo + trang dau.
    g_pdfiumUrgentPage().store(0, std::memory_order_release);
    g_pdfiumUrgentPageDeadline().store(QDateTime::currentMSecsSinceEpoch() + 1500, std::memory_order_release);
    g_pdfiumUrgentDoc().store(0, std::memory_order_release);
    // Anh tam: ban trich vai luong dau (xem EarlyPreview.h), ve TRUOC khi trang day du giu khoa PDFium. Chay NGAY TRONG task
    // nap trang 0 (cung mot luong nen) — khong dung them luong pool de cho: may 4 nhan chi co 4 luong, them mot luong cho
    // lam hang doi QtConcurrent cua giao dien (cho ket qua task khac) dung ~6 s (do tren Windows #2).
    auto prevP = std::make_shared<QPromise<QImage>>();
    prevP->start();
    st->prev = prevP->future();
    const bool kyAnhTam = qEnvironmentVariableIsEmpty("TORREADER_NO_EARLYPREVIEW");
    st->fut = QtConcurrent::run([d, p, prevP, kyAnhTam]() -> bool {
        QElapsedTimer t; t.start();
        bool ok;
        {
            UrgentPdfiumScope urgent(true);
            ok = d->open(p, QString());
        }
        qDebug().noquote() << "[early] open ok=" << ok << "ms=" << t.elapsed();
        if (ok && d->pageCount() > 0) {
            // Token DANG KY TRUOC khi tra ket qua open: dong tab giua chung phai cho nap trang 0 xong
            // (DocTaskGate) — khong the dong doc duoi chan task nen.
            trdoc::Task task(d->raw(), "early/page0");
            FPDF_DOCUMENT raw = d->raw();
            QtConcurrent::run([task = std::move(task), raw, prevP, kyAnhTam, p]() mutable {
                prevP->addResult(kyAnhTam && !task.cancelled() ? EarlyPreview::render(p, 1000) : QImage());
                prevP->finish();   // anh tam truoc (~1-2 s), roi moi parse day du trang 0
                QElapsedTimer lt; lt.start();
                // Khoa PDFium chung: LoadPage trang quai vat 3–6 s la mot loi goi khong cat nho duoc (xem PdfiumLock.h);
                // dung cung khoa va cung cach nap (PageCache) voi duong thuong, chi khac la bat dau SOM.
                // DE 22/12 muc 2: huy truoc khi xin khoa — tab dang dong thi KHONG bat dau LoadPage (4 s giu khoa).
                if (task.cancelled()) return;
                {
                    TimedPdfiumLock lk(__FILE__, __LINE__);   // T17 (GOP 18/12): cung khoa, co thong ke giu khoa
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
                    if (task.cancelled()) return;   // huy trong luc cho khoa: van khong nap trang
                    QElapsedTimer ac; ac.start();   // DE 23/12 03h05: do khau LoadPage trang 0 (chi log)
                    FPDF_PAGE pg = PageCache::acquire(raw, 0);
                    qDebug().noquote() << "[early] page0 acquire ms=" << ac.elapsed();
                    if (pg) PageCache::release(raw, 0, pg);
                }
                qDebug().noquote() << "[early] page0 nap xong ms=" << lt.elapsed();
            });
        }
        if (!ok || d->pageCount() <= 0) { prevP->addResult(QImage()); prevP->finish(); }
        return ok;
    });
    g_state = std::move(st);
    qDebug().noquote() << "[early] start" << QFileInfo(path).fileName();
}

bool EarlyOpen::take(const QString& path, Taken& out) {
    if (!g_state) return false;
    std::unique_ptr<State> st = std::move(g_state);   // MOT lan
    if (st->canon != QFileInfo(path).canonicalFilePath()) {
        // Mo som sai tep (khong xay ra tren duong that): don o nen, dong DUNG mot lan.
        auto sh = std::shared_ptr<State>(std::move(st));
        QtConcurrent::run([sh] { sh->fut.waitForFinished(); sh->doc.reset(); });
        return false;
    }
    out.doc = std::move(st->doc);
    out.openFuture = st->fut;
    out.previewFuture = st->prev;
    out.startedMs = st->startedMs;
    qDebug().noquote() << "[early] nhan lai doc cho tab" << QFileInfo(path).fileName();
    return true;
}

qint64 EarlyOpen::sinceProcessStartMs() {
#ifdef _WIN32
    FILETIME c, e, k, u, now;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        GetSystemTimeAsFileTime(&now);
        const ULONGLONG a = (static_cast<ULONGLONG>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
        const ULONGLONG b = (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
        return static_cast<qint64>((b - a) / 10000ULL);
    }
#endif
    return g_loadClock.elapsed();
}
