#include "TileRenderPdfium.h"

#include "OwnAnnotHideGuard.h"
#include "PageCache.h"
#include "PdfiumLock.h"
#include "TileBusy.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QtGlobal>
#include <fpdf_progressive.h>
#include <set>
#include <utility>

// Mutex PDFium toan cuc (dinh nghia trong PdfRenderer/Document, dung chung moi noi).
extern QMutex s_pdfiumMutex;

namespace tr::core {

namespace {

struct TilePause : IFSDK_PAUSE {
    const std::function<bool()>* cancelled = nullptr;
    // DE 28/12 muc 3: chi nhuong vi lenh sua cho TRONG pha Continue (da parse xong, dung duoc).
    // Nhuong trong Start (parse noi dung) cho ket qua S0_INVALID (rc=5), da thu va bo (YEU_CAU_do_tre_markup).
    bool yieldOnEdit = false;
};

FPDF_BOOL tileNeedToPause(IFSDK_PAUSE* p) {
    auto* tp = static_cast<TilePause*>(p);
    if (tp->yieldOnEdit && pdfiumEditPending()) return 1;
    const auto* c = tp->cancelled;
    return (c && (*c)()) ? 1 : 0;
}

// Xin s_pdfiumMutex cho duong ve o: tryLock(10) lap lai, kiem cancel moi vong.
// DE 26/12 11h20 (1): qua kBusyMs khong co khoa thi bao BAN (busy=true), khong cho them.
// Tra false neu khong co khoa (bi huy hoac BAN). Khong giu khoa khi false.
constexpr qint64 kBusyMs = 20;
class TileLock {
public:
    TileLock(const std::function<bool()>& cancelled, qint64& waitMs, bool& busy, const char* tag = "?") : m_tag(tag) {
        QElapsedTimer tw; tw.start();
        // DE 28/12: co lenh sua cho khoa ⇒ nhuong NGAY (BAN), khong giu khoa them lat nao.
        if (pdfiumEditPending()) { busy = true; waitMs += tw.elapsed(); return; }
        while (!s_pdfiumMutex.tryLock(10)) {
            if (cancelled && cancelled()) { waitMs += tw.elapsed(); return; }
            if (pdfiumEditPending()) { busy = true; waitMs += tw.elapsed(); return; }
            if (tw.elapsed() >= kBusyMs) { busy = true; waitMs += tw.elapsed(); return; }
        }
        waitMs += tw.elapsed();
        m_locked = true;
        m_held.start();   // DE 28/12 do tre markup: thoi gian giu khoa (chi do, khong doi hanh vi)
        // E6 chan doan: gan nhan nguoi giu khoa de khoi bi "none" (khong doi hanh vi).
        m_prevTag = g_pdfiumHolderTag().exchange(tag, std::memory_order_acq_rel);
    }
    ~TileLock() {
        if (!m_locked) return;
        const qint64 held = m_held.elapsed();
        g_pdfiumHolderTag().store(m_prevTag, std::memory_order_release);
        s_pdfiumMutex.unlock();
        if (held >= 30)
            qDebug().noquote() << "[tvhold] tag=" << m_tag << "ms=" << held;
    }
    bool ok() const { return m_locked; }
private:
    bool m_locked = false;
    QElapsedTimer m_held;
    const char* m_tag;
    const char* m_prevTag = nullptr;
};

} // namespace

// DE 30/12 muc 2: trang nang (nap > 1000 ms) ngoai khung nhin: ghi theo (doc, page). Lan sau KHONG nap truoc
// trang do khi no van ngoai khung; khi vao khung nhin thi ve binh thuong. Khoa (doc ptr, page).
namespace {
QMutex& heavyPagesMutex() { static QMutex m; return m; }
std::set<std::pair<quintptr, int>>& heavyPagesSet() { static std::set<std::pair<quintptr, int>> s; return s; }
constexpr qint64 kHeavyLoadMs = 1000;
}

QImage renderTilePdfium(FPDF_DOCUMENT doc, int page, double scale, QRect px,
                        QSizeF pageSizePt, const std::function<bool()>& cancelled,
                        bool hideOwnOverlay) {
    setTileBusy(false);
    // DE 26/12 11h50 (quy tac 4): moi nhanh tra rong KHONG BAN, KHONG HUY phai ghi ly do de tim goc.
    auto fail = [&](const char* why, int st = 0) {
        qDebug().noquote() << "[tvfail]" << why << "page" << page << "st" << st;
        return QImage();
    };
    if (!doc || px.isEmpty() || pageSizePt.isEmpty() || scale <= 0.0)
        return fail(!doc ? "doc-null" : px.isEmpty() ? "px-empty" : pageSizePt.isEmpty() ? "size-empty" : "scale");
    if (cancelled && cancelled()) return {};
    bool busy = false;

    // 1) Lay trang: PageCache::acquire BAT BUOC giu s_pdfiumMutex.
    FPDF_PAGE h = nullptr;
    QElapsedTimer tAll; tAll.start();
    qint64 waitMs = 0;
    qint64 acqMs = 0;         // thoi gian PageCache::acquire (parse trang lan dau) tinh rieng
    // DE 28/12 04h30 (buoc 2): trang CHUA cache thi acquire se parse 1-3 s giu khoa, khong dung giua chung.
    // Co lenh sua cho thi nhuong ngay (BAN), khong parse. Giong nhanh thumbnail pool (ThumbnailRenderPool.cpp).
    // DE 29/12 20h17 (muc 1): luong nen KHONG nap trang chua co trong PageCache khi dang sua va trang ngoai khung nhin.
    // Chot duy nhat o day (truoc khi lay khoa), khong rai dieu kien o noi goi.
    // DE 29/12 20h17 (muc 2): dang sua, trang ngoai khung nhin ⇒ chi nap khi khong thao tac > 5 s VA trang da biet nhe.
    // DE 30/12 muc 1-2: cua so "sau first frame, truoc khi bat sua": trang ngoai khung chua biet nhe
    // khong nap khi con thao tac trong 5 s (tile trang 6 nang 8 s cu bat dau luc nay).
    const bool bgBlocked = !pageInForeground(page) && !PageCache::isKnownLight(doc, page)
        && (backgroundLoadBlocked(page) || inputRecentNow(5000) || PageCache::bigOpenPending());
    // DE 29/12 (trang 6 ~8 s luc mo, truoc khi sua): trong cua so mo tai lieu, trang ngoai khung nhin chua co
    // trong cache cung khong nap (cung ly do: FPDF_LoadPage nang giu khoa PDFium, khong ngat duoc).
    const bool openBlocked = PageCache::bigOpenPending() && !pageInForeground(page);
    {   // Chan doan (TR_LOAD_STACK): ghi trang thai chot de biet vi sao trang chua cache van duoc nap.
        static const bool kGateDiag = qEnvironmentVariableIsSet("TR_LOAD_STACK");
        if (kGateDiag && !PageCache::tryAcquire(doc, page))
            qDebug().noquote() << "[tvload-gate] page=" << page << "uncached inFg=" << pageInForeground(page)
                               << "open=" << PageCache::bigOpenPending() << "edit=" << backgroundLoadBlocked(page);
    }
    if ((bgBlocked || openBlocked) && !PageCache::tryAcquire(doc, page)) {
        setTileBusy(true);
        return {};
    }
    // DE 30/12 muc 2: trang da ghi NANG va van ngoai khung nhin ⇒ khong nap lai, khong Start.
    const std::pair<quintptr, int> heavyKey(quintptr(doc), page);
    {
        QMutexLocker hl(&heavyPagesMutex());
        if (heavyPagesSet().count(heavyKey) && !pageInForeground(page)) return {};
    }
    {
        TileLock lk(cancelled, waitMs, busy, "acquire");   // DE 25/12 22h12 (do CHAM 0,1 s): thoi gian cho khoa PDFium
        if (!lk.ok()) { setTileBusy(busy); return {}; }
        if (cancelled && cancelled()) return {};
        QElapsedTimer ta; ta.start();
        // DE 29/12 (Do H): chan doan (TR_TILE_DIAG) — nap trang bat dau cach lan sua gan nhat bao lau (ms, am = chua tung sua).
        static const bool kLoadDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
        if (kLoadDiag) {
            const qint64 nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch()).count();
            const qint64 last = g_editLastMs().load(std::memory_order_acquire);
            qDebug().noquote() << "[tvload-start] page=" << page << "sinceEditMs=" << (last ? nowMs - last : -1);
        }
        h = PageCache::acquire(doc, page);
        acqMs = ta.elapsed();
    }
    if (!h) return fail("acquire-null");
    PageCache::PageBorrow borrow(doc, page, h);   // cap doi voi acquire, moi duong thoat
    // DE 30/12 muc 2: nap xong > 1000 ms ma trang chua vao khung nhin ⇒ ghi "trang nang", KHONG Start.
    if (acqMs > kHeavyLoadMs && !pageInForeground(page)) {
        QMutexLocker hl(&heavyPagesMutex());
        heavyPagesSet().insert(heavyKey);
        qDebug().noquote() << "[tvheavy] page" << page << "acqMs" << acqMs << "ngoai khung: danh dau nang, khong Start";
        return {};
    }
    qDebug().noquote() << "[tvtile] handle" << page << quintptr(h) << quintptr(doc);

    // 2) Ve: moi lat giu s_pdfiumMutex rieng, nha khoa giua cac lat.
    QImage im(px.size(), QImage::Format_RGB32);
    im.fill(Qt::white);
    FPDF_BITMAP bmp = FPDFBitmap_CreateEx(im.width(), im.height(), FPDFBitmap_BGRx,
                                          im.bits(), int(im.bytesPerLine()));
    if (!bmp) return fail("bitmap-null");

    const int fullW = qMax(1, qRound(pageSizePt.width() * scale));
    const int fullH = qMax(1, qRound(pageSizePt.height() * scale));

    TilePause pz;
    pz.version = 1;
    pz.user = nullptr;
    pz.NeedToPauseNow = tileNeedToPause;
    pz.cancelled = &cancelled;

    // DE 28/12 muc B: bat nhuong ngay tu BUOC START (truoc: chi bat sau Start, nen Start giu khoa 3,2 s
    // lam lenh sua cho [tvhold] tag=start ms=3192). Start tra TOBECONTINUED khi bi nhuong; nhanh ben duoi xu ly.
    pz.yieldOnEdit = true;
    int st = FPDF_RENDER_FAILED;
    {
        TileLock lk(cancelled, waitMs, busy, "start");
        if (!lk.ok()) { FPDFBitmap_Destroy(bmp); setTileBusy(busy); return {}; }
        if (cancelled && cancelled()) { FPDFBitmap_Destroy(bmp); return {}; }
        // DE 26/12 13h32 (1): markup cua ta khong duoc in vao o nen (lop phu ve no).
        // Guard giu trong khoi khoa; danh sach annot lap o Start nen Continue khong can.
        OwnAnnotHideGuard hide(h, hideOwnOverlay, true);
        st = FPDF_RenderPageBitmap_Start(bmp, h, -px.x(), -px.y(), fullW, fullH,
                                         0, FPDF_ANNOT, &pz);
    }
    int lat = 0;
    while (st == FPDF_RENDER_TOBECONTINUED) {
        if (cancelled && cancelled()) break;
        TileLock lk(cancelled, waitMs, busy, "cont");
        if (!lk.ok()) break;   // BAN giua chung: khong bo handle dang do, Close ben duoi van chay
        st = FPDF_RenderPage_Continue(h, &pz);
        ++lat;
    }
    qDebug().noquote() << "[tvtime] page" << page << "scale" << scale << "lat" << lat
                       << "waitMs" << waitMs << "acqMs" << acqMs << "totalMs" << tAll.elapsed();

    // Close/Destroy: van lay khoa (khong duoc ro handle), chi co y nghia khi da Start.
    {
        QMutexLocker lk(&s_pdfiumMutex);
        if (st == FPDF_RENDER_TOBECONTINUED || st == FPDF_RENDER_DONE)
            FPDF_RenderPage_Close(h);
        FPDFBitmap_Destroy(bmp);
    }

    const bool huy = cancelled && cancelled();
    if (!huy && busy) { setTileBusy(true); return {}; }
    if (huy) return {};
    if (st != FPDF_RENDER_DONE) return fail("render-not-done", st);
    return im;
}

} // namespace tr::core
