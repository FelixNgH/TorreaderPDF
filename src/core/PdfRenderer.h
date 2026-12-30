#pragma once
#include <QObject>
#include <QProcess>
#include <QHash>
#include <QSet>
#include <QImage>
#include <QRect>
#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QRunnable>
#include <QAtomicInt>
#include <QThreadPool>
#include <QTimer>
#include <memory>
#include <optional>
#include <functional>
#include <atomic>
#include <vector>
#include <QElapsedTimer>
#include <QDateTime>
#include <QList>
#include <QPair>
#include <fpdf_progressive.h>
#include "DocTaskGate.h"
#include "PageCache.h"
#include "PdfiumLock.h"   // TR-AG4: g_pdfiumUrgentPage/Deadline (nhịp tim nhường thumbnail)
#include "PdfDocument.h"
#include "TileCacheFile.h"

// Ve Widget (chu ky, truong form) len bitmap: PDFium bo qua chung khi render FPDF_ANNOT.
// GIU s_pdfiumMutex, trang con mo. No-op neu tai lieu khong co form. x,y = goc ve (nhu RenderPageBitmap).
void drawFormWidgets(FPDF_DOCUMENT doc, FPDF_PAGE page, FPDF_BITMAP bmp,
                     int w, int h, bool annots, int pageIndex, int x = 0, int y = 0);

// UX35-vang 01/11 (owner bao 4 thao tac deu VANG tren Windows): moi truong form fill
// cua PDFium thiet ke DAI HAN — 1 env / tai lieu, song den khi dong tai lieu. Truoc day
// drawFormWidgets tao–pha env tung lan ve (Init→FFLDraw→Exit) ⇒ moi lan doi theme /
// fullscreen / keo panel deu sinh–huy env 3–4 lan (do 25 lan [formdraw] trong 1 phien
// tren tep co chu ky). Env bay gio duoc cache theo FPDF_DOCUMENT (map, chi cham khi
// DANG GIU s_pdfiumMutex — ca 5 noi goi drawFormWidgets va cac duong dong doc deu giu
// khoa nay). formEnvForgetDocument goi trong duong dong doc (PdfDocument::close, pool)
// TRUOC FPDF_CloseDocument.
void formEnvForgetDocument(FPDF_DOCUMENT doc);

struct RenderRequest {
    int    pageIndex;
    double scaleFactor;
    bool   renderAnnotations;
    bool   fullQuality = false;
    int    generation;
    bool   hideOwnAnnots = false;
    bool   useZoomScale = false;   // GOC1: use scaleFactor instead of kFullRenderMaxPx
};

class PdfRenderer;
class ProgressiveRenderTask;

// One immutable, self-contained vector page. Tasks retain their own revision
// across progressive slices; replacing it never mutates a page being rendered.
class RenderPageContent {
public:
    static std::shared_ptr<RenderPageContent> create(QByteArray pdf);
    ~RenderPageContent();
    FPDF_PAGE page(); // Caller holds the global PDFium mutex and page render guard.
    FPDF_DOCUMENT document() const { return m_document; }
    // B2 (N5): băm TOÀN BỘ bytes nội dung, tính một lần lúc tạo. Cùng nội dung ⇒ cùng băm (Ctrl+Z tìm lại được).
    quint64 contentHash() const { return m_hash; }
private:
    explicit RenderPageContent(QByteArray pdf);
    QByteArray m_pdf;
    quint64 m_hash = 0;
    FPDF_DOCUMENT m_document=nullptr;
    FPDF_PAGE m_page=nullptr;
};

class PageRenderTask : public QObject, public QRunnable {
    Q_OBJECT
public:
    PageRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc, RenderRequest req,
                   QObject* receiver, std::shared_ptr<QAtomicInt> genRef);
    void run() override;
signals:
    void finished(int pageIndex, QImage image);
    void pageObjectCount(int pageIndex, int count);
private:
    PdfRenderer*                 m_renderer = nullptr;
    PdfDocument*                 m_pdfDoc = nullptr;
    RenderRequest                m_req;
    std::shared_ptr<QAtomicInt>  m_genRef;
    std::shared_ptr<RenderPageContent> m_content;
    // 🔴 0928 LƯỢT 22: token ĐĂNG KÝ TRONG CTOR (thread spawn — UI), không chờ
    // run() — pool bão hoà thì task xếp hàng, beginClose phải thấy nó.
    trdoc::Task                  m_task;
};

struct ProgressivePauseCtx {
    QElapsedTimer timer;
    static int sliceMsFromEnv();
    int sliceMs = sliceMsFromEnv();
    int urgentShares = 0;
    // 0928 LƯỢT 23 (DO): PDFium khong bao tien do ve. Mot lan NeedToPauseNow = mot
    // ranh gioi object cua page, nen so lan dem = luong object lat do "an" xong.
    // Duoc [lat] in ra de so lap 1 vs lap 2 tren CUNG mot trang.
    int checks = 0;
};

inline FPDF_BOOL ProgressiveNeedToPauseNow(IFSDK_PAUSE* pThis) {
    auto* ctx = static_cast<ProgressivePauseCtx*>(pThis->user);
    ++ctx->checks;
    // Exclude this render's own priority; queued edits must get the next lock slot.
    if (pdfiumUrgentPendingBeyond(ctx->urgentShares)) return true;
    // ── TR-AG4 (08/11/2026): NHỊP TIM của lượt vẽ ⇒ GIA HẠN cửa sổ nhường ──────
    // Trần nhường 5 s của thumbnail (ContinuousView ghi `g_pdfiumUrgentPageDeadline
    // = now + 5000` lúc trang chính BẮT ĐẦU chờ ảnh) là trần TÍNH TỪ LÚC BẮT ĐẦU,
    // không biết trang nặng bao nhiêu. Trang nặng hơn 5 s ⇒ hết trần, thumbnail
    // GIÀNH khoá PDFium giữa lúc trang chính đang vẽ: đo được `[lockwait] ms= 3964`
    // của thumbnail + `[lockhold] ms= 5616 cpu= 46` của trang chính, cả hai đứng
    // chờ nhau ⇒ mở trang 9,7 s (log TR-AG2).
    // Nay mỗi ranh giới object của PDFium (hàm này) = một nhịp "trang chính CÒN
    // đang vẽ" ⇒ đẩy mốc hết hạn ra 5 s nữa. Nhờ vậy trần chỉ còn tác dụng ĐÚNG
    // như thiết kế cũ: chống ĐÓI khi trang chính KHÔNG vẽ nữa (trang chỉ có vector,
    // vẽ lỗi, view đã chuyển trang) — lúc đó không còn nhịp tim, 5 s sau thumbnail
    // tự vẽ. Không đụng thứ tự ưu tiên, không đụng hàng đợi.
    if (g_pdfiumUrgentPage().load(std::memory_order_acquire) >= 0)
        g_pdfiumUrgentPageDeadline().store(QDateTime::currentMSecsSinceEpoch() + 5000,
                                           std::memory_order_release);
    return ctx->timer.elapsed() >= ctx->sliceMs;
}

class ProgressiveRenderTask : public QObject, public QRunnable {
    Q_OBJECT
public:
    ProgressiveRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc, RenderRequest req,
                          QObject* receiver, std::shared_ptr<QAtomicInt> genRef);
    ~ProgressiveRenderTask() override;
    void run() override;
signals:
    void pagePartial(int pageIndex, double scale, QImage image);
    void finished(int pageIndex, QImage image);
    void pageObjectCount(int pageIndex, int count);
    // DE 22/12 (YEU_CAU_ZOOM_PROG): thoi gian Start thuc te (ms) giu s_pdfiumMutex, de danh dau trang cham.
    void startMs(int pageIndex, int ms);
private:
    PdfRenderer*                 m_renderer;
    PdfDocument*                 m_pdfDoc;
    RenderRequest                m_req;
    std::shared_ptr<QAtomicInt>  m_genRef;
    std::shared_ptr<RenderPageContent> m_content;
    FPDF_BITMAP                  m_bmp = nullptr;
    FPDF_PAGE                    m_fpdfPage = nullptr;
    FPDF_DOCUMENT                m_poolHandle = nullptr;  // VIỆC B: handle từ pool (nếu dùng)
    int                          m_bmpW = 0;
    int                          m_bmpH = 0;
    int                          m_renderStatus = FPDF_RENDER_READY;
    double                       m_renderScale = 0.0;
    QImage                       m_image;
    QElapsedTimer                m_lastEmitTimer;
    // 🔴 0928 LƯỢT 22: token ĐĂNG KÝ TRONG CTOR (luồng UI, trước pool->start) —
    // beginClose thấy cả task còn xếp hàng trong pool.
    trdoc::Task                  m_task;
    double scaleFactor() const { return m_renderScale; }
};

// DE 24/12 21h50 muc 3: luot ve VUNG khong giu khoa PDFium khi Edit dang cho khoa (noi dung moi can khoa nay).
// Tra true ngay o ranh gioi object de nha khoa; vong Continue thay co nay thi huy luot ve (anh cu vo ich).
inline FPDF_BOOL RegionNeedToPauseNow(IFSDK_PAUSE* pThis) {
    if (editPendingNow()) return true;
    return ProgressiveNeedToPauseNow(pThis);
}

class RegionRenderTask : public QObject, public QRunnable {
    Q_OBJECT
public:
    RegionRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc,
                     int pageIndex, double scale, QRect regionPx,
                     QObject* receiver,
                     std::shared_ptr<QAtomicInt> genRef,
                     bool renderAnnotations = true,
                     bool hideOwnAnnots = false);
    void run() override;
signals:
    void finished(int pageIndex, double scale, QRect regionPx, QImage img);
private:
    PdfRenderer*                m_renderer = nullptr;
    PdfDocument*                m_pdfDoc = nullptr;
    int                         m_pageIndex;
    double                      m_scale;
    QRect                       m_regionPx;
    std::shared_ptr<QAtomicInt> m_genRef;
    std::shared_ptr<RenderPageContent> m_content;
    int                         m_reqGen = 0;
    bool                        m_renderAnnotations = true;
    bool                        m_hideOwnAnnots = false;
    FPDF_PAGE                   m_fpdfPage = nullptr;
    FPDF_BITMAP                 m_bmp = nullptr;
    // 🔴 0928 LƯỢT 22: token ĐĂNG KÝ TRONG CTOR (luồng UI, trước pool->start).
    trdoc::Task                 m_task;
    int                         m_bmpW = 0;
    int                         m_bmpH = 0;
    int                         m_renderStatus = FPDF_RENDER_READY;
    QImage                      m_image;
};

class TileBatchRenderTask : public QObject, public QRunnable {
    Q_OBJECT
public:
    TileBatchRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc,
                        int pageIndex, double scale,
                        QVector<QPoint> tiles,
                        QObject* receiver,
                        std::shared_ptr<QAtomicInt> genRef,
                        bool renderAnnotations = true,
                        bool hideOwnAnnots = false);
    void run() override;
signals:
    void tileDone(int page, double scale, int col, int row, QImage img);
private:
    static constexpr int kTileSize = 512;
    PdfRenderer*                m_renderer = nullptr;
    PdfDocument*                m_pdfDoc = nullptr;
    int                         m_pageIndex;
    double                      m_scale;
    QVector<QPoint>             m_tiles;
    std::shared_ptr<QAtomicInt> m_genRef;
    std::shared_ptr<RenderPageContent> m_content;
    int                         m_reqGen = 0;
    bool                        m_renderAnnotations = true;
    bool                        m_hideOwnAnnots = false;
};

struct TileKey {
    int    page;
    double qscale;
    int    col;
    int    row;
    bool operator==(const TileKey& o) const {
        return page == o.page && qAbs(qscale - o.qscale) < 1e-9 && col == o.col && row == o.row;
    }
};
inline size_t qHash(const TileKey& k, size_t seed = 0) {
    return qHash(k.page, qHash(k.col, qHash(k.row, qHash(size_t(k.qscale * 1000), seed))));
}

struct RegionEntry { QRect rect; QImage img; };

class PdfRenderer : public QObject {
    Q_OBJECT
    friend class ProgressiveRenderTask;
    // Test seam: exercise the real pools without timing-dependent PDF content.
    friend int runRendererTeardownProbe(PdfDocument& document);
public:
    explicit PdfRenderer(QObject* parent = nullptr);
    ~PdfRenderer() override;

    void setDocument(PdfDocument* doc);
    // DE 22/12 23h55 (muc 0): renderer da co tai lieu mo chua (requestRegion/requestPage bo qua khi chua co).
    bool documentOpen() const { return m_doc && m_doc->isOpen(); }
    void requestPage(int pageIndex, double scale);
    void requestTiles(int page, double scale, QRect viewportPx);
    void preloadAdjacent(int pageIndex, double scale);
void cancelPending();
    // 0927 LƯỢT 8: CHỜ pool render/thumbnail XONG, có hạn. Phải gọi SAU cancelPending():
    // task kiểm tra generation ở đầu mỗi slice (~50 ms) nên cắt gần như tức thì, kể cả
    // trang nặng 14 s. Trả false = hết giờ mà vẫn còn task; lúc đó KHÔNG được đóng
    // tài liệu (xem MainWindow::shutdownTab).
    bool waitIdle(int ms);
    // Huy RIENG cac lenh render che do lien tuc dang chay (khong dong toi thumbnail,
    // preload hay tile). Dung khi nguoi dung cuon sang trang khac: viec cu thanh vo nghia.
    void cancelContinuous();
    // VIỆC 2 (SPEC_SMOOTH_123 31/08): huy dung MOT trang dang render trong che do lien
    // tuc (tra khe ve), khong dong toi cac trang khac. ContinuousView goi khi trang do
    // khong con nhin thay nua. Khong duoc huy trang con visible — chi co cancelContinuous()
    // moi huy sach (dung cho zoom change).
    void cancelContinuousPage(int page);
    // Trang nay co dang xep hang / dang render trong che do lien tuc khong?
    bool isContinuousPageActive(int page) const;
    // Chi xoa HANG DOI (yeu cau chua chay) — KHONG dung bo dem the he, nen render DANG CHAY
    // van song. Dung khi trang chinh doi ma trang cu VAN CON NHIN THAY: viec dang lam do van
    // co gia tri, huy di la phi. (cancelContinuous() lam ca hai: xoa hang doi + giet dang chay.)
    void cancelContinuousQueueOnly();
    // R2 (SPEC_PERF_HEAVYPAGE): chi huy render FULL-QUALITY dang chay (m_fullRenderGen),
    // khong dong toi thumbnail, preload hay tile.
    void cancelFullQuality();
    // R2: chan lenh render full-quality moi cho trang da co lop vector san sang.
    // MainWindow goi khi lop vector cua trang do ready+complete (suppress=true) va khi
    // lop bi bo / trang doi / build that bai (suppress=false).
    void setSuppressFullQuality(int pageIndex, bool suppress);
    // 🔴🔴 0928 LƯỢT 22b (reviewer mục 2): gọi TRÊN LUỒNG UI, trước khi closeJob
    // đẩy `delete t` (⇒ ~PdfRenderer) xuống nền. Con của renderer gồm
    // QFutureWatcher<void>(this) (1508/1569/1928) + sự kiện Queued
    // invokeMethod(this,...) (1847/1871) thuộc LUỒNG UI — nếu còn sống khi
    // ~PdfRenderer chạy ở nền, Qt huỷ object ngay lúc UI đang giao event
    // ⇒ UAF. Ở đây: cờ closing (chặn spawn mới) + xoá watcher + removePostedEvents.
    void prepareForClose();
    // 🔴🔴 0929 LƯỢT 33h (dump r33g): ~PdfRenderer (waitIdle + closeHandlePool ×12
    // FPDF_CloseDocument) là phần NẶNG nhưng KHÔNG đụng máy móc QObject/event queue.
    // Chạy nó trên LUỒNG NỀN (closeJob) để UI không đứng hình; ~PdfRenderer gọi lại
    // → no-op (guard m_heavyShutdown). Renderer (QObject, affinity UI) sau đó mới bị
    // `delete` TRÊN UI ⇒ hết cảnh ~QObject ở nền đua giao event trên UI (UAF).
    void shutdownHeavy();
    bool isClosing() const { return m_closing.load(std::memory_order_acquire); }
    // 1027 (muc 1.6/6.5): tai lieu LON (>= 12 MB) vua mo va chua co khung hinh nao ve ra — viec phu
    // (vung net, v.v.) phai nhuong trang chinh, vi moi lenh nap trang quai vat giu khoa PDFium 3–6 s.
    // Het hieu luc khi co ban ve dau tien (noteFirstFrame) hoac sau 25 s.
    bool bigDocAwaitingFirstFrame() const;
    void noteFirstFrame() { m_firstFrame.store(true, std::memory_order_release); PageCache::setBigOpenUntil(0); }
    void clearStalePending();
    void clearCache();
    // Tab nen lau khong dung: tra anh raster/tile/vung (khong dung toi the he, annot, so vat the). Dung lai se dung lai tu .torcache/dung hinh.
    void trimImageCaches();
    void releasePageImage(int pageIndex);
    void schedulePageCacheCleanup() { m_pageCacheIdle.start(); }
    // RAM M10: dong cac doc pool RANH (moi doc ~40 MB noi bo PDFium) khi tab nam nen; pool dung lai lazily. Chay o m_mainPool (~PdfRenderer cho pool).
    void trimIdlePool();
    qint64 regionCacheBytes() const { return m_regionCacheBytes; }   // 1027 (7.4): cache vung/tile trong RAM cua tab
    int probeContinuousRunning() const { return m_continuousRunning.load(); }
    void invalidatePage(int pageIndex);
    void setPageContent(int pageIndex,QByteArray pdf);
    // E6 step 2a (lazy bytes): the UI registers a builder that serializes a page's edited bytes. It runs on a
    // worker thread (never the UI thread); the result is applied with setPageContent on the UI thread.
    using PageContentBuilder = std::function<QByteArray(int pageIndex)>;
    void setPageContentBuilder(PageContentBuilder builder);
    // E6 step 2h: asynchronous builder. It may finish on any thread and calls done(bytes) exactly once;
    // an empty result means the build failed. Completion is marshalled back to this renderer's thread.
    using AsyncPageContentBuilder = std::function<void(int pageIndex, std::function<void(QByteArray)> done)>;
    void setPageContentBuilderAsync(AsyncPageContentBuilder builder) { m_pageContentBuilder = std::move(builder); }
    // Returns false when no builder is registered. Coalesces: a second request while one is running is ignored.
    bool requestPageContentBuild(int pageIndex);
    bool pageContentBuildRunning(int pageIndex) const { return m_contentBuildRunning.contains(pageIndex); }
    // Stale page: defers a display request (replayed after the bytes are applied). Returns true when deferred.
    bool deferStaleRequest(int pageIndex, std::function<void()> replay);
    // E6 contract (YEU_CAU_E6): page content changed WITHOUT bytes (live PDFium patch). Must keep the
    // in-memory page image alive. Stub: still the byte path until the live-patch step is implemented.
    // Keeps the live page image (no invalidate, no byte drop). The page is stale until a byte set arrives.
    void markPageContentLive(int pageIndex);
    bool pageContentStale(int pageIndex) const { return m_contentStale.contains(pageIndex); }
    bool hasCachedPage(int pageIndex) const { return m_cache.contains(pageIndex); }
    std::shared_ptr<RenderPageContent> pageContent(int pageIndex) const { return m_pageContents.value(pageIndex); }
    // T4: trang dang cho bytes (m_contentStale) cung la trang da sua; Discard phai xoa ca no.
    QList<int> editedPages() const { auto pages=m_pageContents.keys(); for(int page:m_contentStale) if(!pages.contains(page)) pages.append(page); return pages; }
    // DE 22h45 item 1 (contract step 1): every setPageContent bumps the page's content revision.
    // Monotonic per page; a byte job carries the revision it was built for.
    quint64 contentRevision(int pageIndex) const { return m_contentRevisions.value(pageIndex); }
    // B2 (N5): băm nội dung đang hiện của trang (0 = trang gốc chưa sửa). Khoá kho ô theo nội dung.
    quint64 pageContentHash(int pageIndex) const { auto c=m_pageContents.value(pageIndex); return c?c->contentHash():0; }
    // Contract step 2: pending until a byte job built for the current revision is acknowledged.
    bool contentBytesPending(int pageIndex) const { return m_contentPending.contains(pageIndex); }
    void acknowledgeContentBytes(int pageIndex, quint64 revision) {
        if (revision == contentRevision(pageIndex)) m_contentPending.remove(pageIndex);
    }
    void setContentEditingPage(int pageIndex) { m_contentRenderPages.insert(pageIndex);m_suppressedFullQuality.remove(pageIndex); }
    bool isContentEditingPage(int pageIndex) const { return m_contentRenderPages.contains(pageIndex); }
    void setCurrentPage(int page);
    // 🔴 LƯỢT 31 (A3 + B5 — reviewer bắt): cửa sổ TRANG ĐANG HIỂN trong Continuous
    // (first..last). evictCache BẢO VỆ MỌI trang trong [first-2, last+2] (không chỉ
    // m_currentPage) và đuổi theo KHOẢNG CÁCH tới cửa sổ. Single: view gọi
    // setCurrentPage (window = [page,page]). Continuous: ContinuousView gọi đây mỗi
    // lần cuộn. Mặc định (-1,-1) = chưa biết → fallback m_currentPage.
    void setViewportRange(int first, int last);
    // DE 09h00+: trang dang xem (primary) do Continuous bao cho renderer. Trang CHUA DEM object chi
    // di qua worker khi KHONG phai trang dang xem (trang dang xem ve trong tien trinh chinh nhu cu).
    void setPrimaryPageHint(int page) { m_primaryPageHint = page; }
    // 0928: trang nào đang có quyền ưu tiên khoá PDFium (đọc được từ luồng nền).
    int urgentPage() const { return m_urgentPage.load(std::memory_order_acquire); }
    void setTileCache(std::shared_ptr<TileCacheFile> cache);
    void requestRegion(int pageIndex, double scale, QRect regionPx);
    // DE 25/12 19h42 (1a): ve san vung nhin cua trang ke vao cache. Khong phat regionReady, khong dong
    // m_regionInFlight/generation: nguoi dung thao tac (requestRegion tang generation) thi luot nay tu huy.
    void prewarmRegion(int pageIndex, double scale, QRect regionPx);
    // DE 25/12 19h42 (1a): khong vung net nao dang bay hoac xep hang.
    bool regionIdle() const { return m_regionInFlightPage < 0 && m_regionPendingPage < 0; }
    // YEU_CAU_CUON_1942: trang nay con vung net dang bay/xep hang (khong phai da bi huy hay bo qua).
    bool regionBusyFor(int pageIndex) const { return m_regionInFlightPage == pageIndex || m_regionPendingPage == pageIndex; }
    // Like requestPage but only checks memory/disk cache — emits pageReady if hit,
    // returns true on hit, false if no cache found (no render started).
    bool requestFromCacheOnly(int pageIndex, double scale);
    // Like requestFromCacheOnly but for continuous mode: memory cache ONLY (no disk I/O),
    // validates image dimensions match requested scale, emits continuousPageReady.
    bool requestFromCacheOnlyForContinuous(int pageIndex, double scale);
    // Continuous-mode render: no newest-wins, multiple pages can render concurrently.
    // Passes through to ProgressiveRenderTask without bumping the full-quality gate.
    // priority: 0 = trang chinh + 1 lan can (lam TRUOC), 2 = trang xa (xep SAU).
    void requestPageForContinuous(int pageIndex, double scale, int priority = 2);
    // DE 08h30: trang nặng vẽ ở MỘT tiến trình con sống suốt phiên (torreader.exe --render-worker-serve).
    struct HeavyJob {
        int      page = -1;
        double   scale = 0;
        int      w = 0;
        int      h = 0;
        double   longPt = 0;
        bool     hideOwn = false;
        quint64  contentRev = 0;
        std::shared_ptr<QAtomicInt> pageGen;
        int      gen = 0;
        QString  pdfPath;
        QString  key;      // khoá QSharedMemory của việc này
        quint64  seq = 0;  // số thứ tự việc (chống trần thời gian nhầm việc)
    };
    void heavyWorkerEnsure(const QString& pdfPath);
    void heavyWorkerFeed(QProcess* proc);
    void heavyWorkerShutdown();
    void heavyWorkerRelease(const HeavyJob& j);
    void heavyWorkerSubmit(HeavyJob job);
    void heavyWorkerDispatch();
    void heavyWorkerStart(HeavyJob job);
    void heavyWorkerLine(const QByteArray& line);
    void drainContinuousQueue();

    static std::atomic<int> s_renderCount;
    FPDF_PAGE acquirePage(int pageIndex);
    // Cap doi cua acquirePage() — giam borrow cua trang trong PageCache (SPEC R1).
    void releasePage(int pageIndex);
    // T5 (GOP 18/12): m_pageObjectCount duoc ghi tu luong render va doc tu luong thumbnail ⇒ luon qua m_pageObjectMx.
    // DE 20/12 (muc 3f): so doi tuong chi TANG theo trang. Lan dem tu nhanh phu (vd 90 doi tuong
    // cua vung/phan trang) khong duoc ha gia tri 839769 da biet ⇒ cong cua trang nang (cache kim tu) bi tat.
    void setPageObjectCount(int pageIndex, int count) {
        QMutexLocker lk(&m_pageObjectMx);
        m_pageObjectCount[pageIndex] = qMax(count, m_pageObjectCount.value(pageIndex, 0));
    }
    // DE 30/12 06h20: tien trinh phu (pool ve o) dang dem object ho ⇒ bien "chua biet so" la NANG,
    // khong mo trang o luong nen (PageCache::acquire giu khoa PDFium ~4 s tren trang 840k object).
    void setCountByPool(bool on) { m_countByPool.store(on, std::memory_order_release); }
    bool countByPool() const { return m_countByPool.load(std::memory_order_acquire); }

    // 🔴🔴 2026-09-01 — GOC CUA "tao Note/Text xong khong hien gi".
    // Render chay tren POOL HANDLE: mot ban sao tai lieu RIENG (`FPDF_LoadMemDocument` tren
    // byte goc cua tep). Chu thich vua tao nam trong tai lieu DANG MO TRONG BO NHO, ban sao
    // do KHONG HE CO ⇒ ve bao nhieu lan cung khong ra. Do bang pixel: 0 thay doi.
    // ⇒ Trang nao da co chu thich moi thi PHAI ve tu tai lieu CHINH, khong dung ban sao.
    // 🔴🔴 2026-09-01: nap lai cac BAN SAO tai lieu sau khi sua chu thich.
    // Vi sao can: bo ve chay tren ban sao rieng (pool) nen KHONG thay chu thich vua tao. Truoc
    // do toi vong qua bang cach bat trang do ve tu TAI LIEU CHINH — nhung duong ve tien-dan
    // NHA KHOA giua cac lat, nen luong giao dien co the sua tai lieu ngay giua mot luot ve
    // ⇒ PDFium tu bung loi (0x80000003) roi hong heap (0xc0000374). Da thay trong Event Log.
    // ⇒ Tra lai cach ly: nap lai ban sao tu tep DA LUU. Ban sao co chu thich moi, va moi luong
    //   ve lai co tai lieu rieng nhu cu — khong con dua nhau.
    void reloadHandlePool();

    void markAnnotDirty(int pageIndex) {
        QMutexLocker lk(&m_annotDirtyMx);
        m_annotDirtyPages.insert(pageIndex);
        ++m_annotRevisions[pageIndex];   // B2 (N5): phien ban chu thich cua trang tang moi lan danh dau
    }
    // B2 (DE 25/12): so phien ban chu thich cua trang. Tang qua markAnnotDirty (dau vao hang doi) va
    // qua bumpAnnotRevision (moi lan AnnotationManager doi trang: pageContentChanged).
    quint64 annotRevision(int pageIndex) const {
        QMutexLocker lk(&m_annotDirtyMx);
        return m_annotRevisions.value(pageIndex, 0);
    }
    void bumpAnnotRevision(int pageIndex) {
        QMutexLocker lk(&m_annotDirtyMx);
        ++m_annotRevisions[pageIndex];
    }
    QList<int> annotDirtyPages() const {
        QMutexLocker lk(&m_annotDirtyMx);
        return QList<int>(m_annotDirtyPages.cbegin(), m_annotDirtyPages.cend());
    }
    bool pageAnnotDirty(int pageIndex) const {
        QMutexLocker lk(&m_annotDirtyMx);
        return m_annotDirtyPages.contains(pageIndex);
    }
    int  pageObjectCount(int pageIndex) const { QMutexLocker lk(&m_pageObjectMx); return m_pageObjectCount.value(pageIndex, 0); }
    // [zoomms] trang da biet la nang (so object > kHeavyObjectThreshold, dem sau lan render dau).
    bool pageIsHeavy(int pageIndex) const { return pageObjectCount(pageIndex) > kHeavyObjectThreshold; }
    // [zoomms] da dem object cua trang chua (lan render dau da chay)
    bool pageObjectCountKnown(int pageIndex) const { QMutexLocker lk(&m_pageObjectMx); return m_pageObjectCount.contains(pageIndex); }
    // DE 21/12 (muc 1): kich thuoc trang (pt 72) do tien trinh tile-server bao khi warm, va md5 tep khi tile-server dang dung
    // (rong = khong dung tile-server ⇒ duong cu). Thumbnail trang nang doc hai gia tri nay, khong mo trang trong UI.
    void setPageSizePts(int pageIndex, QSizeF size) { QMutexLocker lk(&m_pageObjectMx); m_pageSizePts.insert(pageIndex, size); }
    QSizeF pageSizePts(int pageIndex) const { QMutexLocker lk(&m_pageObjectMx); return m_pageSizePts.value(pageIndex); }
    void setPyramidMd5(const QString& md5) { QMutexLocker lk(&m_pageObjectMx); m_pyramidMd5 = md5; }
    QString pyramidMd5() const { QMutexLocker lk(&m_pageObjectMx); return m_pyramidMd5; }
    // DE 21/12 05h50 (muc 1): tep vua mo, md5/tile-server CHUA san sang (warmPyramidAtOpen dang chay). Thumbnail
    // trang nang/chua dem khi con cho ⇒ o xam + thu lai, KHONG mo trang trong tien trinh chinh (giu s_pdfiumMutex).
    void setPyramidPending(bool on) { QMutexLocker lk(&m_pageObjectMx); m_pyramidPending = on; }
    bool pyramidPending() const { QMutexLocker lk(&m_pageObjectMx); return m_pyramidPending; }
    void setPageAnnotRender(int page, bool on) { m_pageAnnotRender[page] = on; }
    void setPageAnnotOverlay(int page, bool on) { m_pageAnnotOverlay[page] = on; }
    int pageAnnotRenderOf(int page) const  { return m_pageAnnotRender.value(page, true) ? 1 : 0; }
    // The first raster precedes the visual scan; owned overlays must already be hidden.
    int pageAnnotOverlayOf(int page) const { return m_pageAnnotOverlay.value(page, true) ? 1 : 0; }

    // VIỆC THUMBNAIL SONG SONG: public wrapper để ThumbnailWorker mượn/trả pool handle
    // true = pool handle chi-doc dang san sang => thumbnail KHONG con tranh s_pdfiumMutex,
    // nen khong con ly do tam dung thumbnail luc mo file (xem MainWindow::pauseThumbnails).
    bool hasPoolHandles() const;
    FPDF_DOCUMENT borrowPoolHandleForThumbnail();
    void returnPoolHandleForThumbnail(FPDF_DOCUMENT handle);

    // ponytail: only 1 full-quality render at a time; newest-wins

    // Full-quality renders: 4000px long edge. Resolution is free for PDFium
    // (content-bound, not pixel-bound). Benchmark on page 4 (4.5M drawing
    // commands): 200px=3105ms, 800px=3049ms, 4000px=3265ms.
    // DO NOT lower — it would NOT save render time, only degrade quality.
    static constexpr double kFullRenderMaxPx = 4000.0;
    // DPI cua Continuous (owner chot 2026-08-31: siet theo DPI tung trang, khong tran pixel).
    // Doi theo luot: TORREADER_CONT_DPI=<n>. Mac dinh 150.
    static qint64 globalCacheBytes();   // bai do bo nho
    qint64        tabCacheBytes() const;      // bo dem anh cua RIENG tab nay
    // 🔴 LƯỢT 30 (VIỆC 1 — DO, nghi phạm A): soi kho POOL doc. probePoolInfo đếm
    // slot từng vẽ; probeCloseOneIdlePoolDoc đóng MỘT doc RẢNH (không borrow) để
    // caller đo commit delta = bộ nhớ doc đó đang giữ. Trả false khi không còn doc rảnh.
    QString probePoolInfo() const;
    bool    probeCloseOneIdlePoolDoc();
    int     probeIdlePoolCount() const;   // so doc rảnh co the dong (de lap vong)
    static int    contDpi();
    // So pixel canh dai KY VONG cho mot trang o DPI hien hanh. MOT nguon su that duy nhat —
    // dung cho ca luc RENDER, luc GHI dem va luc DOC dem. Truoc day 3 cho dung 3 cong thuc
    // khac nhau nen chot ghi-dem so voi 4000px da CHAN SACH viec ghi dem o 75 DPI.
    static double contTargetLongPx(double longSidePt);
    // V1 2026-09-01 (HEAVYCAP): tran chat luong day DU THEO DO NANG cua tung trang.
    // Trang nang (so object > kHeavyObjectThreshold — CUNG NGUON SO FPDFPage_CountObjects
    // ma MainWindow in ra "[fgnlayer] SKIP - trang nang objects=") ma ve 4000px thi KHONG
    // DUOC CAT GIUA CHUNG (log 0901: 100 lan "render CHUA XONG" + 779 RETRY cho mot trang
    // 2,54 trieu object). Ha ve dung kich thuoc hien thi that (contDpi, mac dinh 150 DPI —
    // da do 31/08 tren chinh trang nay: 2071 ms/luot, 3/3 trang XONG). Trang thuong giu
    // nguyen 4000px (bench 4.5M lenh ve: 4000px chi 3265ms — van kip ve dich).
    // MOT nguon duy nhat cho ca luc RENDER lan luc CHAP NHAN cache — neu hai cho dung hai
    // so khac nhau thi chot "alreadyFullQuality" khong bao gio khop => bao RETRY.
    double fullQCapPx(int pageIndex, double longSidePt) const {
        if (pageObjectCount(pageIndex) <= kHeavyObjectThreshold)
            return kFullRenderMaxPx;                        // Trang NHE: giu nguyen 4000px.
        const double dpiCap = contTargetLongPx(longSidePt); // 150 DPI CO DINH — tran CU.
        // 🔴 SUA 0902: `contTargetLongPx` KHONG phai tran — no la TI LE co dinh, nen trang
        // cang to so pixel cang lon (A0 2381pt -> 4960px > tran cu 4000px). Trang nang nhat
        // lai bi tang tai 24% => "render DAY DU 4960px" khong bao gio xong. Tran DUNG phai
        // theo KICH THUOC HIEN THI THAT tren man hinh (zoom*dpr), lay min voi dpiCap va nhan
        // he so du phong x1.5 cho zoom (zoom vua phai khong phai ve lai ngay).
        const double dispFactor = m_contDisplayScale.load(std::memory_order_relaxed);
        if (dispFactor <= 0.0)
            return dpiCap;                                  // view chua bom kich thuoc -> nhu cu.
        return qMin(dpiCap, qMax(1.0, longSidePt) * dispFactor * 1.5);
    }
    // Thumbnail renders cap at this long-edge pixel count to avoid 43MB
    // thumbnail images for the page-navigation panel.
    // 2026-08-31: 400px lam thumbnail trang A0 ra 357x252 — owner bao "do phan giai rat thap".
    // Nang len 900: van re (900x637x4 = 2,3 MB/trang) va du net tren man hinh scale 200%.
    static constexpr double kThumbMaxPx = 900.0;  // moc TOT owner xac nhan 31/08

    // GOC1: when true, continuous renders use zoom-based scale (capped at
    // kFullRenderMaxPx) instead of always kFullRenderMaxPx.
    void setContinuousUseZoomScale(bool on) { m_continuousUseZoomScale = on; }
    // 0902: view bom kich thuoc hien thi THAT = (zoom * devicePixelRatio) cua khung nhin.
    // Dung lam tran cho trang nang thay vi DPI co dinh. Khong doan, khong hardcode.
    void setContinuousDisplayScale(double zoomTimesDpr) {
        m_contDisplayScale.store(zoomTimesDpr, std::memory_order_relaxed);
    }

    // Exposed for MainWindow to show placeholder immediately on page navigation
    QImage bestCachedForPage(int pageIndex) const;

signals:
    void pageReady(int pageIndex, QImage image);
    void continuousPageReady(int pageIndex, QImage image, double renderedScale, quint64 contentHash, quint64 annotRevision);
    void pagePartial(int pageIndex, double scale, QImage image);
    void regionReady(int pageIndex, double scale, QRect regionPx, QImage img);
    // DB-ZOOMNET: luot ve vung bi huy/loi (anh rong). Rieng cho ContinuousView xin lai ngay — KHONG di qua regionReady (Single view khong nhan anh rong).
    void regionFailed(int pageIndex, double scale, QRect regionPx);
    // E6 step 5: lazy page bytes were applied to a stale page (the window refreshes its sharp image for it).
    void pageContentApplied(int pageIndex);
    void tileReady(int page, double scale, int col, int row, QImage img);
    void objectCountReady(int pageIndex, int count);
    // DE 20/12 (muc 3b): trang vuot nguong trang nang (>200k doi tuong) — phat tu dem truoc (pool).
    void heavyPageDetected(int pageIndex, int count);
    // DE 21/12 05h50 (muc 1): thumbnail trang chua dem/nang can tile-server nap trang (khong mo trang trong UI).
    void tileWarmNeeded(int pageIndex);

public:
    // Ghi so doi tuong (nhu setPageObjectCount) va phat heavyPageDetected neu trang nang.
    void notePageObjectCount(int pageIndex, int count);
    // DE 21/12 05h50: xin tile-server nap trang (goi duoc tu luong worker thumbnail; MainWindow khu trung).
    void requestTileWarm(int pageIndex) { emit tileWarmNeeded(pageIndex); }

private:
    // VIỆC B: Pool handle chỉ-đọc cho render song song. Mở N handle từ cùng file,
    // mỗi luồng thợ dùng handle riêng => render không cần s_pdfiumMutex.
    // KHÔNG được dùng pool handle cho: SỬA annotation, lưu file, OCR, tìm kiếm.
    struct PooledHandle {
        FPDF_DOCUMENT doc = nullptr;
        bool inUse = false;
        // 🔴 LƯỢT 30 (VIỆC 1 — DO, nghi phạm A): một CPDF_Document khi đã vẽ trang
        // nào thì GIỮ object cache/stream đã giải mã của trang đó tới lúc nó bị đóng.
        // everUsed/renders cho biết có bao nhiêu doc đang tích dữ liệu như vậy.
        bool everUsed = false;
        int  renders  = 0;
    };
    std::vector<PooledHandle> m_handlePool;
    mutable QMutex m_handlePoolMutex;
    // 0927 LƯỢT 2: FPDF_DOCUMENT của pool CHƯA đóng được (còn thợ đang mượn) thì
    // GIỮ LẠI ở đây, KHÔNG quăng bỏ. ~PdfRenderer chờ task xong rồi đóng nốt —
    // bỏ rơi thì handle đó sống hoài trên buffer mmap đã unmap và làm
    // FPDF_DestroyLibrary gặp CHECK.
    QList<FPDF_DOCUMENT> m_orphanPoolDocs;
    // 🔴 2026-08-31: 3 la QUA IT. Do duoc: ~18 tho cung tranh (m_thumbPool 8 luong tren may
    // 16 nhan + m_mainPool 4 + kMaxContinuousRenders 6) ma chi co 3 handle => phan lon phai
    // lui ve s_pdfiumMutex => van NOI TIEP nhu cu, do la vi sao thumbnail lau nhat van ~9,6s.
    // Nang len 12 gan bang so tho. GIA RE: moi handle mo bang FPDF_LoadMemDocument tren CUNG
    // mot vung nho da anh xa (m_doc->mmapData()), nen KHONG ton them ban sao file 58 MB —
    // chi ton cau truc noi bo cua PDFium.
    // 🔴 HA 12 -> 4 (2026-08-31): owner do duoc app ngon 6 GB RAM voi 2 tab. Toi da GIA DINH SAI
    // rang them handle la "re" vi chung vung nho mmap — thuc te PDFium dung CAU TRUC RIENG cho
    // moi handle. 12 handle x 2 tab = 24 ban => no RAM. 4 la du de render song song ma khong phinh.
    static constexpr int kPoolSize = 12;  // moc TOT owner xac nhan 31/08
    // 0928 LƯỢT 24: A/B qua env TORREADER_POOL_SIZE (doc 1 luc khoi dong, kep 1..12,
    // mac dinh van 12 — xem poolSize() trong PdfRenderer.cpp).
    // 🔴 HAN MUC RIENG CHO THUMBNAIL (2026-08-31). Da THU va THAT BAI khi khong co han muc:
    // dung san 75 thumbnail cung luc thi chung chiem SACH 12 handle, render trang bi day ve
    // o khoa chung => thumbnail TB 247 -> 1.796 ms, lau nhat 5.250 -> 17.135 ms, so thumbnail
    // xong TUT 75 -> 21. Bai hoc: 12 handle la tai nguyen CHUNG, them thong luong cho mot viec
    // la lay mat cua viec khac. Nen chia truoc: thumbnail toi da 4/12, render trang luon con >= 8.
    static constexpr int kThumbHandleQuota = 4;
    int m_thumbHandlesInUse = 0;

    void initHandlePool();
    void closeHandlePool();
    FPDF_DOCUMENT borrowPoolHandle();
    void returnPoolHandle(FPDF_DOCUMENT handle);

    static double quantize(double scale) {
        return std::round(scale * 20.0) / 20.0;
    }
    void evictCache();
    bool isHeavyPage(int pageIndex);
    void cacheInsert(int pageIndex, const QImage& img);

    PdfDocument*                m_doc = nullptr;
    QHash<int,std::shared_ptr<RenderPageContent>> m_pageContents; // UI thread only; tasks capture at dispatch.
    QSet<int> m_contentChangedPages; // Never read/write original-file disk pixels after an edit.
    QHash<int,quint64> m_contentRevisions; // UI thread only.
    QSet<int> m_contentPending;
    AsyncPageContentBuilder m_pageContentBuilder;   // UI thread only (set/read); the builder may complete on any thread.
    QSet<int> m_contentBuildRunning;           // UI thread only.
    QSet<int> m_contentStale;                  // UI thread only: edited without bytes yet.
    QHash<int,std::function<void()>> m_staleReplay; // UI thread only: last deferred request per page.
    QHash<int,int> m_contentBuildTries;             // UI thread only: refused-build retries per page (E6 2o).
    QSet<int> m_contentRenderPages;
    QHash<int, QImage>          m_cache;             // key = pageIndex
    QHash<qint64, qint64>       m_pendingRequests;  // compositeKey(pageIndex,fullQuality) → timestamp (ms)
    std::shared_ptr<QAtomicInt> m_regionGeneration;
    std::shared_ptr<QAtomicInt> m_generation;
    std::shared_ptr<QAtomicInt> m_tileGeneration;
    QThreadPool                 m_thumbPool;
    QThreadPool                 m_mainPool;
    QTimer                      m_pageCacheIdle;
    // Ngan sach cache anh trang, DUNG CHUNG cho MOI tab (khong phai moi tab 1.5GB).
    // 1 trang 4000x2825 ARGB = 43 MB. Ngan sach tinh THEO RAM may luc khoi dong:
    // 12% tong RAM vat ly, kep trong [512 MB, 2 GB]; khong lay duoc RAM thi mac dinh 1 GB.
    // (2026-08-30: 384 MB co dinh qua nho — 3 tai lieu A0 (~135 MB/tai lieu) la vuot tran,
    // don-them-don lien tuc => tai lieu thu 3 khong bao gio len. May owner 31,8 GB RAM.)
    static qint64               maxCacheBytes();
    static std::atomic<qint64>  s_globalCacheBytes;   // tong byte cache cua TAT CA PdfRenderer

    qint64         m_cacheBytes  = 0;
    int            m_currentPage = 0;
    // 🔴 LƯỢT 31 (A3): cửa sổ viewport cho evictCache. -1 = chưa biết.
    std::atomic<int> m_vpFirst{-1};
    std::atomic<int> m_vpLast{-1};
    // 🔴 0928 LƯỢT 13: trang đang HIỂN THỊ (đọc được từ luồng render nên phải
    // atomic — `m_currentPage` chỉ an toàn trên luồng giao diện). Trang này có
    // quyền ưu tiên khoá PDFium: thumbnail/OCR thấy nó thì nhường (xem
    // `UrgentPdfiumScope` trong core/PdfiumLock.h). Đây là hàng chờ nhiều mức
    // rút gọn: mức 0 = trang này, mức 1 = prefetch, mức 2 = thumbnail/OCR.
    std::atomic<int> m_urgentPage{-1};
    int            m_lastTilePage  = -1;
    double         m_lastTileScale = 0.0;
    int            m_regionInFlightPage = -1;
    double         m_regionInFlightScale = 0.0;
    QRect          m_regionInFlightRect;
    // DE 25/12 19h05 B1: mot khe cho cho vung moi CHUA vung dang bay (cai moi nhat thang).
    int            m_regionPendingPage = -1;
    double         m_regionPendingScale = 0.0;
    QRect          m_regionPendingRect;
    std::shared_ptr<TileCacheFile> m_tileCache;
    QSet<int>                   m_writingCache;      // pages currently being written to disk cache
    QSet<int>                   m_diskDecodePendingSingle; // requestPage: trang dang giai ma .torcache o luong nen
    bool                        m_skipDiskRead = false;     // dat trong luc requestPage goi lai sau khi entry dia hong
    QSet<int>                   m_diskDecodePending; // trang dang giai ma tu .torcache o luong nen (requestFromCacheOnlyForContinuous)
    std::atomic<bool>           m_firstFrame{true};  // 1027: false = tai lieu lon dang cho khung dau
    std::atomic<qint64>         m_openMs{0};
    std::atomic<bool>           m_closing{false};    // L22b: prepareForClose đã chạy — đừng post thêm
    bool                        m_heavyShutdown = false;  // L33h: shutdownHeavy đã chạy (idempotent)

    // Tile cache for light pages (heavy pages skip tiles entirely)
    static constexpr int        kTileSize       = 512;
    static constexpr qint64     kMaxTileBytes   = 32LL * 1024 * 1024;
    QHash<TileKey, QImage>      m_tileCacheInMem;
    qint64                      m_tileCacheBytes = 0;
    QSet<TileKey>               m_pendingTiles;

    // Region render cache — caches rendered regions (QRect + QImage) per page/scale.
    // Key: TileKey with col/row snapped to kRegionGrid (512px) grid.
    static constexpr int      kRegionGrid = 512;
    static constexpr qint64   kMaxRegionCacheBytes = 96LL * 1024 * 1024;
    QHash<TileKey, RegionEntry> m_regionCache;
    QList<TileKey>            m_regionOrder;   // insertion order for LRU eviction
    qint64                    m_regionCacheBytes = 0;
    static TileKey regionKey(int page, double scale, const QRect& r);
    void evictRegionCache();

    // Heavy page detection: caches FPDFPage_CountObjects result per page
    QHash<int, int> m_pageObjectCount;
    // DE 22/12 (YEU_CAU_ZOOM_PROG): trang co Start > 1 s (bao voi m_pageObjectMx). Dung chi khi TR_HEAVY_WORKER=1.
    QSet<int> m_slowStartPages;
    static constexpr int kSlowStartMs = 1000;
    bool isSlowStartPage(int pageIndex) const { QMutexLocker lk(&m_pageObjectMx); return m_slowStartPages.contains(pageIndex); }
    void noteStartMs(int pageIndex, int ms) {
        if (ms <= kSlowStartMs) return;
        QMutexLocker lk(&m_pageObjectMx);
        m_slowStartPages.insert(pageIndex);
    }
    QHash<int, QSizeF> m_pageSizePts;   // DE 21/12: kich thuoc trang (pt 72) tu tile-server (bao voi m_pageObjectMx)
    QString m_pyramidMd5;               // DE 21/12: md5 tep khi tile-server dang dung cho tep nay (rong = khong dung)
    bool m_pyramidPending = false;      // DE 21/12 05h50: dang cho md5/tile-server sau khi mo tep (bao voi m_pageObjectMx)
    mutable QMutex m_pageObjectMx;   // T5: bao ve m_pageObjectCount (render ghi, thumbnail doc)
    std::atomic<bool> m_countByPool{false};   // DE 30/12 06h20: pool dang gui so object
    static constexpr int kHeavyObjectThreshold = 100000;

public:
    // DE 09h00: trang nang vẽ ở tiến trình con là MẶC ĐỊNH BẬT (đo zoom ra hình median 3-4 ms).
    // TR_HEAVY_WORKER=0 để tắt (đường cũ trong tiến trình chính).
    static bool heavyWorkerEnabled();
    // T7 (DE 18/12): true khi tong cache anh vuot ngan sach. Chi khi do moi bo anh nguon sau downscale.
    static bool cacheOverBudget() { return s_globalCacheBytes.load(std::memory_order_relaxed) > maxCacheBytes(); }
    // DE 09h00+: so object de phan loai trang nang = object cap tren + object CON cua form XObject
    // (mac dinh BAT; TR_HEAVY_RECURSIVE=0 tat). Trang checkback 2: 90 cap tren nhung form con 839k.
    static bool heavyRecursiveEnabled();
    static int heavyObjectCount(FPDF_PAGE page);
    // DE 29/12 muc 1: dem object con cua form trong [from,to) — de nguoi goi nha khoa giua cac lat.
    static int heavyObjectCountSlice(FPDF_PAGE page, int from, int to);
    // DE 18/12: ngưỡng ĐỊNH TUYẾN trang sang tiến trình con (chỉ quyết định chuyển worker, không đổi phân loại
    // khác). Mặc định = kHeavyObjectThreshold (hành vi cũ). TR_HEAVY_ROUTE_OBJ=<n> để thử nghiệm (A/B).
    static int heavyRouteThreshold();
private:

    std::shared_ptr<QAtomicInt> m_fullRenderGen;
    std::shared_ptr<QAtomicInt> m_progressiveGen;
    std::atomic<bool>           m_fullRenderRunning{false};
    std::atomic<int>            m_fullRenderPage{-1};
    double                      m_fullRenderScale = 1.0;
    std::shared_ptr<QAtomicInt> m_continuousGen;
    std::atomic<int>            m_continuousRunning{0};
    // Dem so lan mot trang tra ve anh RONG (bi cat giua chung). Cat giua chung => lat ve DO
    // cuoi cung nam lai tren man hinh VINH VIEN (khung ten ban ve o goc la phan ve sau cung
    // nen mat dau tien). Phai dat lai lenh render, nhung co tran de khong lap vo tan.
    QHash<int,int>              m_contNullRetry;
    static constexpr int        kContNullRetryMax = 3;
    // VIỆC 2: per-page generation for cancelContinuousPage — bump one page's gen
    // to drop its in-flight render without affecting other pages.
    QHash<int, std::shared_ptr<QAtomicInt>> m_contPageGen;
    // VIỆC 2 (SPEC_SMOOTH_123 31/08): hang doi co UU TIEN (0=trang chinh + lan can lam
    // TRUOC, 2=trang xa xep SAU) va huy theo TUNG TRANG. QList de duyet de luon giu do
    // co tiep tuc duoc cap nhat (trang cu lenh cancel se bi loai khi chay).
    struct ContJob {
        int    page;
        double scale;
        int    priority;   // 0 = lam truoc (trang chinh/lan can), 2 = xa
    };
    QList<ContJob>              m_continuousQueue;
    // CEO 06h55 bước 2: trang mà tiến trình con thất bại ⇒ lần sau vẽ trong tiến trình chính.
    QSet<int>                   m_heavyWorkerSkip;
    QSet<int>                   m_heavyInFlight;   // trang nang dang co tien trinh con ve (khong mo them khi zoom)
    // DE 08h30: tien trinh con phien + viec dang ve (m_hwCur, khong huy khi zoom) + khe cho 1 viec (m_hwNext).
    QProcess*                   m_hwProc = nullptr;
    QString                     m_hwPath;
    QByteArray                  m_hwBuf;
    std::optional<HeavyJob>     m_hwCur;
    std::optional<HeavyJob>     m_hwNext;
    quint64                     m_hwSeq = 0;
    // R2: cac trang co lop vector ready+complete -> khong phai phat lenh render full-quality
    // cho chung nua (chi ap dung cho trang chinh single-page; continuous khong doi).
    QSet<int>                   m_suppressedFullQuality;
    // 2026-08-31: 2 khe la QUA IT cho mot khung nhin hien nhieu trang — chinh vi the ma
    // ContinuousView phai HUY SACH moi lan trang chinh doi (cach duy nhat giai phong khe),
    // va do la goc cua "mo file cho 30 giay". Nang len 6 de con cho GIU render trang dang hien.
    static constexpr int        kMaxContinuousRenders = 6;   // moc TOT 31/08
    QHash<int, bool>            m_pageAnnotRender;
    int                         m_primaryPageHint = -1;
    QHash<int, bool>            m_pageAnnotOverlay;
    QSet<int>                   m_annotDirtyPages;   // xem markAnnotDirty()
    QHash<int, quint64>         m_annotRevisions;    // B2: phien ban chu thich theo trang (xem annotRevision())
    mutable QMutex              m_annotDirtyMx;
    bool                        m_continuousUseZoomScale = false;  // GOC1
    std::atomic<double>         m_contDisplayScale{0.0};   // 0902: zoom*dpr cua khung nhin (0 = chua biet)

};
