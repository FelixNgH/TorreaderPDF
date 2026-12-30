#include "ContinuousView.h"
#include "core/WorkerPriority.h"
#include "edit/EditRoutes.h"
#include "ViewCursorPolicy.h"
#include "ui/ViewPatchRect.h"
#include "ui/PageImagePatchFit.h"
#include "core/EditPhaseAudit.h"
#include <QDynamicPropertyChangeEvent>
#include <QDateTime>
#include <QTime>

// TileView L2: chi bat khi TR_TILEVIEW=1. Khong co co thi ham nay khong lam gi.
static bool tileViewFlagOn()
{
    static const bool on = qEnvironmentVariable("TR_TILEVIEW") != QStringLiteral("0");
    return on;
}

bool ContinuousView::tileViewOn() const { return tileViewFlagOn() && m_tv != nullptr; }

// [zoomms] do thoi gian zoom: moc cuon Ctrl gan nhat va co dang cho ve net hay khong.
static qint64 s_zoomWheelT0 = 0;
static bool   s_zoomPending = false;
static int    s_zoomBlurFrames = 0;   // [zoomms] so khung paint co o mo trong luot zoom hien tai
// DE 18/12 (việc kế: settle 120 ms khi nấc zoom ĐÃ TỪNG có ảnh nét): các mức zoom đã đạt "sharp ready"
// trong phiên (khoá = zoom*10000). Quay lại đúng mức đó ⇒ settle ngắn (TR_ZOOM_SETTLE_HIT_MS, mặc định 40).
// Chỉ là thời gian chờ gộp nấc: render bắt đầu sớm hơn, không đổi nội dung vẽ.
static QSet<qint64> s_sharpZoomLevels;   // mac dinh TR_ZOOM_SETTLE_HIT_MS tat (0)
static qint64 zoomLevelKey(double z) { return qRound64(z * 10000.0); }
// [zoomms] Hoan lop vector khi dang zoom. MAC DINH TAT (chua chung minh giam (a)); TR_ZOOM_DEFER_VEC=1 de bat.
// DE 09h00+: MAC DINH BAT — trong luc zoom khong dung lop vector (xin khoa PDFium o luong chinh bi tranh voi
// luong ve, do: lockwait 377 ms VectorLayer::build). Lop vector dung lai sau khi zoom xong. TR_ZOOM_DEFER_VEC=0 tat.
static bool zoomDeferVecEnabled() {
    static const bool on = qEnvironmentVariable("TR_ZOOM_DEFER_VEC", "1") != QStringLiteral("0");
    return on;
}
#include "ui/PageShadow.h"
#include <QScopeGuard>
#include "annotations/MarqueeSelect.h"
#include "ImageDown.h"
#include "SharpRenderRegion.h"
#include "SharpDirtyRegion.h"
#include "core/EarlyOpen.h"
#include "core/ThinDownscale.h"
#include "PageSizeBadge.h"
#include "LoadingBadge.h"
#include "ThemeTokens.h"
#include "BrandTheme.h"
#include "../core/PdfDocument.h"
#include "../core/PdfRenderer.h"
#include "../core/ProcessPools.h"
#include "../core/PyramidTileRender.h"   // DE 20/12 3e
#include "../core/TileCachePyramid.h"
#include "../core/PdfiumLock.h"
#include "../core/TileBusy.h"
#include "../core/PageCache.h"
#include "../core/ThumbnailRenderPool.h"
#include <QTimer>
#include <QRunnable>
#include <QCoreApplication>
#include <QPointer>
#include <functional>
#include "../core/StartupTiming.h"
#include "../core/DocTaskGate.h"
#include "../core/PdfCoords.h"
#include "../core/VectorCacheFile.h"
#include "../core/TileCacheFile.h"
#include "../core/TileRenderPdfium.h"
#include <QFile>
#include <fpdfview.h>
#include <fpdf_edit.h>
#include "../annotations/AnnotationManager.h"
#include "../core/VectorGpuRenderer.h"

#include <QPainter>
#include <QScrollBar>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QResizeEvent>
#include <QPaintEvent>
#include <QApplication>
#include <QDebug>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QOpenGLWidget>
#include <QOpenGLContext>
#include <QMatrix4x4>
#include <QVector4D>
#include <QtConcurrent>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QThread>
#include <cmath>
#include <algorithm>
#include <utility>
#include <QOpenGLFunctions>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

extern QMutex s_pdfiumMutex;
// DE 25/12 20h55: nguong 300 nghin object (cung LOI GIUA). Trang duoi nguong ve thang vung nhin, khong qua tile-server.
// DE 22/12 (muc 3): trang TU kMinObjects object tro len di tile-server khi zoom (truoc: >200k). Trang 34k object
// giu s_pdfiumMutex 0,3–28 s trong FPDF_RenderPageBitmap_Start (YEU_CAU_ZOOM_START_LOCK).
// CEO 26/12 14h38: mot nguon, mot phep thu nho cho ca trang. Vung 30-70 % dung pixel TOI (net manh khong loang
// thanh xam), dung chung cho moi duong thu nho anh (vung lat, patch, tap). Ngoai khoang hoac sai dinh dang ⇒ Smooth cu.
static QImage scaleThinAware(const QImage& in, const QSize& to) {
    return tr::core::thinAwareScale(in, to);   // DE 26/12 15h09: cung nguon voi TileView
}

static constexpr int kTileZoomMinObjects = 300000;

namespace {
// DE 20/12 16h58: cong chan doan TR_TILE_DIAG, doc mot lan (khong getenv tren duong zoom nong).
bool tileDiagOn() { static const bool on = qEnvironmentVariableIsSet("TR_TILE_DIAG"); return on; }

class ContinuousConversionPool final : public QThreadPool {
public:
    ContinuousConversionPool() {
        // DE 25/12 19h42 (muc 2, zoom 57->111): 1 luong xep hang lam thu nho trang (4000 px -> 2646 px) doi
        // 361-1000 ms sau viec khac (log s4.err: queueMs=361). Thu nho chi dung QImage, khong goi PDFium
        // ⇒ 2 luong an toan; 0,4 s sau doi zoom moi kip ve anh lot.
        setMaxThreadCount(2);
        setExpiryTimeout(-1);
        setThreadPriority(tr::core::workerPriority());
    }
};

QThreadPool* continuousConversionPool() {
    // Keep admission, conversion and future completion above Idle. Jobs own
    // their QImages. DE 22/12: pool song suot tien trinh (core/ProcessPools.h), khong static-destroy.
    static QThreadPool* const pool = [] {
        auto* p = new ContinuousConversionPool;
        tr::core::registerProcessPool(p);
        return static_cast<QThreadPool*>(p);
    }();
    return pool;
}

// DE 20/12 17h15: pool RIENG cho ghep o cache (khong xep sau cac viec nen khac cua global pool).
QThreadPool* tileComposePool() {
    static QThreadPool* const pool = [] {
        auto* p = new QThreadPool;
        p->setMaxThreadCount(2);
        p->setExpiryTimeout(-1);
        tr::core::registerProcessPool(p);
        return p;
    }();
    return pool;
}
}

// DE 20/12 17h30: trang nang (primary) da co cache du ca trang o muc zoom newZoom.
// CEO 22/12: stat ~266 tep o moi muc chay o luong nen; ket qua ghi vao m_wholeCachedOk tren UI.
void ContinuousView::prewarmWholeCached(int page)
{
    if (tileViewFlagOn()) return;   // TileView: khong kho anh trang cu
    if (!m_doc || !m_renderer || page < 0 || page >= m_pageCount) return;
    const QString pdf = m_doc->filePath();
    if (pdf.isEmpty() || m_pyramidMd5Path != pdf || m_pyramidMd5.isEmpty()) return;
    const int n = m_renderer->pageObjectCount(page);
    if (n != 0 && !tr::core::isHeavyPage(n)) return;
    const QString md5 = m_pyramidMd5;
    const QString probed = md5 + QLatin1Char('|') + QString::number(page);
    if (m_wholeCachedProbed.contains(probed)) return;
    m_wholeCachedProbed.insert(probed);
    const QSizeF pts = m_doc->pageSize(page);
    QPointer<ContinuousView> guard(this);
    QtConcurrent::run(tileComposePool(), [guard, md5, page, pts, probed] {
        const QDir dir(tr::core::pyramidCacheRoot());
        QStringList ok;
        bool all = true;
        for (const int dpi : tr::core::kPyramidDpi) {
            const double z = dpi / 72.0;
            const tr::core::PyramidCover cov = tr::core::pyramidCoverFor(pts, z, QRect(0, 0, qRound(pts.width() * z), qRound(pts.height() * z)));
            bool du = cov.dpi == dpi && !cov.tiles.isEmpty();
            for (const auto& rc : cov.tiles) {
                if (!du) break;
                du = QFileInfo::exists(dir.filePath(tr::core::pyramidTileFileName(md5, page, dpi, rc.first, rc.second)));
            }
            if (du) ok << md5 + QLatin1Char('|') + QString::number(page) + QLatin1Char('|') + QString::number(dpi);
            else all = false;
        }
        if (!guard) return;
        QMetaObject::invokeMethod(guard.data(), [guard, ok, all, probed] {
            if (!guard) return;
            for (const QString& k : ok) guard->m_wholeCachedOk.insert(k);
            if (!all) guard->m_wholeCachedProbed.remove(probed);   // o con dang dung: lan dung yen sau kiem lai
        }, Qt::QueuedConnection);
    });
}

bool ContinuousView::wholePageCachedAt(int page, double newZoom, bool allowDisk) const
{
    if (!m_doc || !m_renderer || page < 0 || newZoom <= 0.0) return false;
    { const int n = m_renderer->pageObjectCount(page); if (n != 0 && !tr::core::isHeavyPage(n)) return false; }   // 0 = chua biet (giong requestRegionOrCache)
    if (m_renderer->pageAnnotDirty(page)) return false;
    const QString pdf = m_doc->filePath();
    if (pdf.isEmpty() || m_pyramidMd5Path != pdf || m_pyramidMd5.isEmpty()) return false;   // md5 chua tinh: khong doan
    const QSizeF pts = m_doc->pageSize(page);
    const int w = qRound(pts.width() * newZoom), h = qRound(pts.height() * newZoom);
    if (w <= 0 || h <= 0) return false;
    const tr::core::PyramidCover cov = tr::core::pyramidCoverFor(pts, newZoom, QRect(0, 0, w, h));
    if (cov.dpi <= 0 || cov.tiles.isEmpty()) return false;
    const QString key = m_pyramidMd5 + QLatin1Char('|') + QString::number(page) + QLatin1Char('|') + QString::number(cov.dpi);
    if (m_wholeCachedOk.contains(key)) return true;   // da kiem tra dia truoc do: khong stat lai ~266 tep tren UI
    if (!allowDisk) return false;                      // DE 21/12 muc 2: duong wheel khong stat tep (~28 ms/266 tep)
    const QDir dir(tr::core::pyramidCacheRoot());
    for (const auto& rc : cov.tiles)
        if (!QFileInfo::exists(dir.filePath(tr::core::pyramidTileFileName(m_pyramidMd5, page, cov.dpi, rc.first, rc.second))))
            return false;
    m_wholeCachedOk.insert(key);
    return true;
}

// ── Constructor / Destructor ──────────────────────────────────────────────────

ContinuousView::ContinuousView(QWidget* parent)
    : QAbstractScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    // QAbstractScrollArea mac dinh ve corner mau palette o goc phai-duoi khi
    // ca 2 scrollbar hien ra — dat corner widget rieng de to mau theo token.
    auto* corner = new QWidget(this);
    corner->setObjectName("contCorner");
    setCornerWidget(corner);
    viewport()->setMouseTracking(true);
    viewport()->installEventFilter(this);
    updateViewCursor({});

    // B3 (SPEC_DC): badge "216 x 279 mm" goc duoi-trai khi re chuot
    m_sizeBadge = new PageSizeBadge(this);

    // Link tinh xong o background: cap nhat con tro/hover ngay (SPEC_NO_SYNC_PAGELOAD).
    connect(PdfLinks::notifier(), &PdfLinksNotifier::linksReady, this,
            [this](quintptr doc, int page) { onLinksReady(doc, page); });

    // Zoom debounce: emit zoomChanged after 150 ms of no further scroll
    m_zoomTimer = new QTimer(this);
    m_zoomTimer->setSingleShot(true);
    // 350 ms thay vi 150: moi nac zoom lam huy va render lai CA TRANG (ban ve A1 ~43 MB),
    // 150 ms qua ngan nen zoom lien tiep la render chong nhau => giat. Cho cu chi zoom
    // dung han roi moi render mot lan duy nhat.
    // DE 20/12 muc 2: TR_ZOOM_DEBOUNCE_MS de do thu nghiem (mac dinh 350 = hanh vi cu, khong doi).
    {
        const int dbMs = qEnvironmentVariableIntValue("TR_ZOOM_DEBOUNCE_MS");
        m_zoomDebounceMs = dbMs >= 50 && dbMs <= 2000 ? dbMs : 350;
        m_zoomTimer->setInterval(m_zoomDebounceMs);
    }
    connect(m_zoomTimer, &QTimer::timeout, this, [this] {
        emit zoomChanged(m_zoom);
        // Re-request all visible pages at the new zoom level now that the
        // user has finished the gesture.
        requestVisiblePages();
    });

// Page-changed debounce: emit pageChanged 80 ms after scroll settles
    m_scrollTimer = new QTimer(this);
    m_scrollTimer->setSingleShot(true);
    m_scrollTimer->setInterval(80);
 connect(m_scrollTimer, &QTimer::timeout, this, [this] {    { QElapsedTimer _e; _e.start(); 
             { QElapsedTimer _e; _e.start(); 
                     { QElapsedTimer _e; _e.start(); 
                         
                                  int p = pageAtCenter();
                                  if (p != m_lastEmittedPage) {
                                      m_lastEmittedPage = p;
                                      emit pageChanged(p);
                                      // DE 26/12 (muc 2): trang thanh trang dang xem ⇒ nap truoc trong tien trinh phu.
                                      if (m_thumbPool && !m_thumbPoolOff) m_thumbPool->setFocusPage(p);
                                  }
                                  ensureVectorLayers();
                                  if (m_vecBuildTimer) m_vecBuildTimer->start();
                              
                      const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] scrollTimer ms="<<_m;
                      }
              const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] scrollTimer ms="<<_m;
              }
      const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] scrollTimer ms="<<_m;
      }});

    // Vector layer build timer for primary page (700ms debounce, single-shot)
    m_vecBuildTimer = new QTimer(this);
    m_vecBuildTimer->setSingleShot(true);
    m_vecBuildTimer->setInterval(700);
    connect(m_vecBuildTimer, &QTimer::timeout, this, [this] { if (tileViewOn()) return; buildPrimaryVectorLayer(); });

    // Sharp-region overlay is no longer needed (full-page renders at zoom resolution)

    // Settle timer for primary page (same pattern as single-mode: 400ms delay
    // before starting a new render, so fast scrolling doesn't trigger renders).
    m_contSettleTimer = new QTimer(this);
    m_contSettleTimer->setSingleShot(true);
    m_contSettleTimer->setInterval(400);
    m_prewarmTimer = new QTimer(this);
    m_prewarmTimer->setSingleShot(true);
    m_prewarmTimer->setInterval(200);
    connect(m_prewarmTimer, &QTimer::timeout, this, [this] { if (tileViewOn()) return; prewarmNeighborRegions(); });
    connect(m_contSettleTimer, &QTimer::timeout, this, &ContinuousView::settlePrimaryPage);
    // DE 24/12 19h40: nhip xin lai anh lon con no (chi chay khi m_imgDebt con phan tu).
    m_imgDebtTimer = new QTimer(this);
    m_imgDebtTimer->setSingleShot(true);
    m_imgDebtTimer->setInterval(800);
    connect(m_imgDebtTimer, &QTimer::timeout, this, [this]() { if (tileViewOn()) return; serviceImgDebt(); });

// Sharp-region timer: debounced 180ms, requests crisp overlay for the primary
     // page when zoom is high enough that the base page image is being upscaled.
     m_sharpTimer = new QTimer(this);
     m_sharpTimer->setSingleShot(true);
     m_sharpTimer->setInterval(60);   // DB-ZOOMNET: 180 -> 60 ms (> nhip lan 40-60 ms: khong ve giua 2 nac)
     // DE 18/12 (A/B): TR_SHARP_MS ghi de khoang debounce xin net (mac dinh 60 = hanh vi cu).
     if (const int sharpMs = qEnvironmentVariableIntValue("TR_SHARP_MS"); sharpMs > 0)
         m_sharpTimer->setInterval(sharpMs);
     m_fullRegionTimer = new QTimer(this);
     m_fullRegionTimer->setSingleShot(true);
     m_fullRegionTimer->setInterval(2500);   // chot an toan: loi giua mat tich (khong ve ve, khong tra rong) ⇒ van xin ca vung. KHONG ngan hon: ca vung moi huy loi dang ve ⇒ may tai nang lam net cham gap doi
     connect(m_fullRegionTimer, &QTimer::timeout, this, [this] { if (tileViewOn()) return; requestFullRegionNow(); });
     connect(m_sharpTimer, &QTimer::timeout, this, [this]() {
            if (tileViewFlagOn()) return;   // TileView: khong xin vung net cu
            if (!m_renderer || m_pageCount == 0) {
                qDebug() << "[perf] cont sharp request SKIP reason=chuaCoTaiLieu";
                return;
            }
            // DE 25/12 B1 (N3): moi trang dang thay (khong chi trang giua) xin vung net cua minh.
            requestSideSharpRegions();
           // 🔴🔴 SUA 2026-09-01 — GOC CUA "Continuous mo cam sau khi zoom".
           // `setZoom` dat m_primaryPage = -1 (chua biet trang nao o giua). Bo hen gio lam net
           // ban 180 ms sau do, thay -1 thi BO LUON — ma no la hen gio MOT LAN, khong thu lai.
           // ⇒ Sau MOI lan zoom, yeu cau lam net roi vao khoang trong nay va mat hut; trang o
           //   lai voi anh nen bi phong to ⇒ MO CAM. Do duoc tren file that: "SKIP
           //   reason=noPrimaryPage" lap lien tuc, xen giua dung MOT lan lam net thanh cong.
           // ⇒ Khong biet thi TU TINH LAY (pageAtCenter); van khong ra thi HEN LAI, dung bo cuoc.
           int pgPrimary = m_primaryPage;
           if (pgPrimary < 0) pgPrimary = pageAtCenter();
           if (pgPrimary < 0 || pgPrimary >= m_pageSizePt.size()) {
               qDebug() << "[perf] cont sharp request HEN LAI — chua biet trang giua";
               m_sharpTimer->start();
               return;
           }
           if (m_primaryPage < 0) m_primaryPage = pgPrimary;
           // (TR-AG4) `requestForeignAnnotRegion()` đã dời xuống DƯỚI chốt hoãn: nếu để
           // nguyên chỗ này thì mỗi nhịp hoãn 60 ms lại xin vùng chú thích ngoài một lần
           // (tới 40 lần) — đúng loại tranh khoá mà chốt hoãn sinh ra để tránh.
           const double longSidePt = qMax(m_pageSizePt[m_primaryPage].width(),
                                          m_pageSizePt[m_primaryPage].height());
           const double dpr        = devicePixelRatioF();
           const double longSidePx = longSidePt * m_zoom;
           // 🔴🔴 SUA 2026-09-01 (owner: "zoom 100% phai net, doi den 200% moi ro la nhu cut").
           // Nguong cu la MOT SO CUNG 4000 px: duoi no thi khong bao gio ve lai vung dang nhin.
           // Nhung cai quyet dinh NET hay MO khong phai con so do, ma la: anh NEN co du pixel
           // cho thu man hinh dang can khong.
           //   nen co  = min(zoom * 1.15, 4000/khoGiay) * khoGiay   (cong thuc render Continuous)
           //   can co  = khoGiay * zoom * heSoManHinh
           // Man hinh HiDPI lam "can" lon hon "nen co" ngay tu 100% ⇒ mo, ma nguong cu van coi
           // la "zoom thap" nen bo qua. Nay so THANG hai so do: thieu bao nhieu thi ve lai bay nhieu.
           // 🔴🔴 GOC CUA "mo file roi zoom len thi mo" (owner: "ban mo len thi net, toi Open
           // file thi mo") — do duoc 2026-09-01:
           //     mo o 25%  →  "downscale page= 2 from= 4000 to= 685"  (VUT ban goc 4000 px)
           //     zoom len 100%  →  render lai: 0 lan
           //   ⇒ anh 685 px bi keo len 2384 px ⇒ nhoe. Bai do cua toi khong thay vi no dat zoom
           //     NGAY LUC MO, nen anh sinh ra da dung co.
           // Ban cu doi chieu voi CONG THUC ly thuyet (zoom * 1.15 * khoGiay) — tuc gia dinh anh
           // luon duoc ve o dung zoom hien tai. Sai: anh dang giu la anh cua zoom CU.
           // ⇒ Doi chieu voi ANH THAT dang co. Thieu pixel that thi moi ve lai.
           // 🔴 DB-ZOOMNET (B): TRUOC day coi nenCoPx = cong thuc ly thuyet khi trang CHUA co anh nen
           // (cache miss sau zoom) ⇒ tuong "anh nen da du" ⇒ BO lam net ⇒ trang chi la thumbnail phong to
           // ~1,3 s. Khong co anh that va khong co lop vector thi phai coi la THIEU (nenCoPx = 0).
           double nenCoPx = 0.0;
           {
               auto it = m_pageImages.constFind(m_primaryPage);
               if (it != m_pageImages.constEnd() && !it->isNull()) {
                   nenCoPx = qMax(it->width(), it->height());
               } else {
                   auto vit = m_vecStore->constFind(m_primaryPage);
                   const bool hasVector = (vit != m_vecStore->constEnd() && *vit && (*vit)->isReady()
                                           && (*vit)->isComplete() && !rasterOnlyApplies(m_primaryPage));
                   if (hasVector)   // lop vector la nen sac net vo han ⇒ khong can vung net
                       nenCoPx = qMin(m_zoom * 1.15 * longSidePt, PdfRenderer::kFullRenderMaxPx);
               }
           }
           const double canCoPx = longSidePt * m_zoom * dpr;
           // ══════════════════════════════════════════════════════════════════
           // 🔴🔴 TR-AG4 (08/11/2026) — HOÃN VÙNG NÉT KHI TRANG CHÍNH CHƯA CÓ ẢNH.
           // Đo `--perf-open-probe` (log_ab_after_2): đồng hồ vùng nét bắn 60 ms sau
           // khi đổi trang, tức TRƯỚC khi lượt vẽ trang chính kịp chạy. Task vùng nét
           // (RegionRenderTask) giữ `s_pdfiumMutex` tới **6 925 ms** (`[lockhold] ms=
           // 6925 at RegionRenderTask::Start`) trong lúc nó chỉ chờ `PageCache::s_mutex`
           // — và lượt vẽ TRANG CHÍNH xếp sau nó ⇒ mở trang 22 s dù việc vẽ chỉ 45 ms.
           // Vùng nét là lớp phụ (ảnh nền đã đủ nét thì hàm này còn tự bỏ qua ở dưới);
           // trang chính mới là đường tới hạn. Nay: chưa có ảnh nền + đã xin vẽ trang
           // chính ⇒ HẸN LẠI 60 ms, tối đa 40 nhịp (2,4 s) rồi cứ xin như cũ — trang
           // chỉ có vector / vẽ lỗi vẫn có vùng nét, không đói.
            // [zoomms] Tran 40 nhip ap cho CA dieu kien (truoc day nhanh activeGen/downscale
            // khong co tran ⇒ trang chinh bi giu sau khoa PDFium (7-8 s) lam hoan vung net vo han).
            // [zoomms] Tran nhip hoan vung net. DE 20/12 muc 2 (do --zoomscroll-probe, SITE PLAN 46 MB, 30 buoc):
            // 40 nhip: sharp ket thuc p95 4397 ms, net p95 8000 (2 buoc khong on dinh);
            // 10 nhip: sharp p95 1257 ms, net p95 3864 ms, khung p95 22.3 ms; 1 nhip: net p95 3354 nhung khung p95 34.9.
            // Chon 10 (can bang). TR_ZOOM_SHARP_DEFER_MAX=<n> de thu nghiem.
            static const int sharpDeferMax = [] {
                const int v = qEnvironmentVariableIntValue("TR_ZOOM_SHARP_DEFER_MAX");
                return v > 0 ? v : 10;
            }();
            // DE 20/12 muc 2 phan 2 (thu nghiem TR_ZOOM_CACHE_NOWAIT=1, mac dinh TAT): trang nang
            // (>200k doi tuong) KHONG cho anh nen cua trang chinh; sharp di thang qua requestRegionOrCache
            // (ghep o kim tu thap neu co). Tranh hoan 10 nhip (~1 s) doi PDFium ve ca trang.
            // DE 21/12: MAC DINH BAT (do: cache day, median nét 1,4 s -> 0,4 s; cache trong median 3,6 s -> ~2,6 s,
            // khung max 46 ms). TR_ZOOM_CACHE_NOWAIT=0 de tat.
            static const bool cacheNoWait = [] {
                if (qEnvironmentVariableIsEmpty("TR_ZOOM_CACHE_NOWAIT")) return true;
                return qEnvironmentVariableIntValue("TR_ZOOM_CACHE_NOWAIT") > 0;
            }();
            // DE 20/12 (probe 16h58+): trang chua dem object (count=0) ma ca trang da du o tren dia ⇒ cung khong hoan
            // (truoc day chi xet isHeavyPage(count) ⇒ 10 nhip hoan ~1 s moi buoc dau, net p95 1283 ms).
            // DE 25/12 (B1.1): trang chua dem object (chua biet so net) coi la NANG toi khi dem xong.
            const bool heavyNoWait = cacheNoWait
                && (tr::core::isHeavyPage(m_renderer->pageObjectCount(pgPrimary))
                    || !m_renderer->pageObjectCountKnown(pgPrimary)
                    || (m_renderer->pageObjectCount(pgPrimary) == 0 && wholePageCachedAt(pgPrimary, m_zoom)));
            if (nenCoPx <= 0.0 && !heavyNoWait && m_sharpDefer < sharpDeferMax
                && (m_renderer->isContinuousPageActive(pgPrimary)
                    // PDFium can finish before the background conversion has
                    // installed its page bitmap. Wait for that bitmap too:
                    // otherwise the same revision randomly uses a native-scale
                    // sharp region or a downsampled full-page raster at 100%.
                    || m_contDownscaleInFlight > 0
                    || m_primaryRequested || m_contSettleTimer->isActive())) {
               ++m_sharpDefer;
               // [zoomms] Log chi nhip 1 va moi 10 nhip: moi khung hoan ghi 1 dong lam I/O trong luc zoom
               // (46 dong/lan do 1800) va keo dai paint. Hanh vi hoan khong doi.
               if (m_sharpDefer == 1 || m_sharpDefer % 10 == 0)
               qDebug() << "[perf] cont sharp HOAN — chua co anh trang chinh, defer="
                        << m_sharpDefer
                        << "[why] activeGen=" << m_renderer->isContinuousPageActive(pgPrimary)
                        << "downscale=" << m_contDownscaleInFlight
                        << "primReq=" << m_primaryRequested
                        << "settleAct=" << m_contSettleTimer->isActive();
               m_sharpTimer->start();
               return;
           }
           m_sharpDefer = 0;
           // DE 20/12 muc 2 (phan 2, thu nghiem): VUNG NHIN TRUOC. Khi anh nen trang chinh chua du net
           // va luot ve CA TRANG dang bay, huy luot ca trang de vung nhin ở DPI dich duoc PDFium ranh khoa.
           // Trang con lai se duoc xin lai khi cuon/zoom tiep. Mac dinh TAT; bat bang TR_ZOOM_REGION_FIRST=1.
           static const bool regionFirst = qEnvironmentVariableIntValue("TR_ZOOM_REGION_FIRST") > 0;
           if (regionFirst && nenCoPx < canCoPx * 1.02 && m_renderer->isContinuousPageActive(pgPrimary)) {
               m_renderer->cancelContinuousPage(pgPrimary);
               m_pendingRenderScale.remove(pgPrimary);
               m_continuousRequested.remove(pgPrimary);
               qDebug().noquote() << "[zoomms] region-first: huy luot ca trang page=" << pgPrimary;
           }
           if (s_zoomPending)   // [zoomms] moc chan doan: sharp request thuc su chay (sau hoan)
               qDebug().noquote() << "[zoomms] sharp request ms=" << (QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0);
           // VUNG SAC NET CHU THICH NGOAI: lam TRUOC nhanh lam net anh NEN duoi day, vi
           // nhanh do tu bo qua khi anh nen "da du" (dung ca khi nen la VECTOR — lop vector
           // khong chua annotation nen no khong biet lop bu dang nhoe). Xem requestForeignAnnotRegion.
           // DE 25/12 19h28 (4): chay SAU vung net (queue sau luot dispatch hien tai), khong chen truoc.
           QTimer::singleShot(0, this, [this] { requestForeignAnnotRegion(); });
            // DE 25/12 16h27: chi SKIP khi lop net DA VE DUNG m_zoom (cung trang). Anh nen to hon can
            // KHONG phai "du net": anh co nen co nét thanh xam sau khi co lai. Luon xin vung nhin dung ti le.
            const bool sharpDungZoom = sharpCurrentFor(pgPrimary);
            if (nenCoPx >= canCoPx * 1.02 && sharpDungZoom) {
                qDebug() << "[perf] cont sharp request SKIP reason=anhNenDaDu"
                         << "nenCo=" << nenCoPx << "canCo=" << canCoPx << "longSidePx=" << longSidePx;
                return;
            }
         int scrollX = horizontalScrollBar()->value();
         int scrollY = verticalScrollBar()->value();
    int vpW = viewport()->width();
    int vpH = viewport()->height();
         int pg = m_primaryPage;
         // DE 24/12 09h55 (b): trang co anh trang da va (hoac dang va) va anh du diem ⇒ khong xin lop net 0,39x.
         // DE 25/12 16h27: chi khi lop net da dung zoom hien tai.
         if (pg >= 0 && sharpDungZoom && m_sharpPage == pg
             && (m_pendingImgPatchPage == pg || pageImageDpiOk(pg))) {
             qDebug() << "[perf] cont sharp request SKIP reason=anhTrangDaVa page=" << pg;
             return;
         }
         int pL = pageLeftX(pg);
         int pT = pageTopY(pg);
         int visL = qMax(scrollX, pL);
         int visT = qMax(scrollY, pT);
         int visR = qMin(scrollX + vpW, pL + pageW(pg));
         int visB = qMin(scrollY + vpH, pT + pageH(pg));
         if (visR <= visL || visB <= visT) {
             qDebug() << "[perf] cont sharp request SKIP reason=emptyRegion";
             return;
         }
         // DE 25/12 20h44 TANG 1: xin DUNG vung nhin +64 px moi canh (kep theo trang). Ban 19h28 xin ca trang
         // khi chua co lop net dung zoom (commit 0fcaa0be1); ban nay bo nhanh do de khong xin vung 1,3x vung nhin.
         const QRect visPage(visL-pL, visT-pT, visR-visL, visB-visT);
         const QRect regionPx = tr::ui::sharpRenderRegion(visPage.adjusted(-64, -64, 64, 64),
                                                          QSize(pageW(pg), pageH(pg)));
         // Da co vung net cung trang/ti le bao tron vung nhin ⇒ khong lam lai.
          // DE 25/12 17h40 (3): so NOI DUNG (sharpCurrentFor), khong chi ti le; lop net cu khong duoc coi la du.
          if (sharpCurrentFor(pg) && m_sharpRegion.contains(regionPx)) {
             qDebug() << "[perf] cont sharp request SKIP reason=vungNetDaBaoTrum";
             return;
         }
         // DE 24/12 14h45 (muc b): yeu cau anh trang o ti le LON (sau phong lai) dang bay ⇒ dung xin vung sharp 0,39x:
         // khac ti le se huy yeu cau lon (cancelContinuous) va trang cu hien thumbnail thay vi anh net.
         if (pg >= 0) {
             const auto bigIt = m_pageSrcScale.constFind(pg);
             const auto pendIt = m_pendingRenderScale.constFind(pg);
             if (bigIt != m_pageSrcScale.cend() && pendIt != m_pendingRenderScale.cend()
                 && qAbs(bigIt->second - m_zoom) <= 1e-9 && qAbs(pendIt.value() - bigIt->first) <= 1e-6) {
                 qDebug() << "[perf] cont sharp request SKIP reason=anhLonDangBay page=" << pg;
                 return;
             }
         }
          qDebug() << "[perf] cont sharp request page=" << pg << "scale=" << m_zoom << "region=" << regionPx;
          // DE 25/12 17h40 (rao vong lap): cung khoa (noi dung, chu thich, zoom, dpr, vung) da hen trong 2 s va chua
          // co lop net ⇒ khong hen them. Dung yen 5 s khong sinh them yeu cau ve.
          {
              const quint64 kHash = m_renderer ? m_renderer->pageContentHash(pg) : 0;
              const quint64 kRev = m_renderer ? m_renderer->annotRevision(pg) : 0;
              const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
              if (m_sharpAsk.page == pg && m_sharpAsk.hash == kHash && m_sharpAsk.rev == kRev
                  && qAbs(m_sharpAsk.zoom - m_zoom) < 1e-9 && qAbs(m_sharpAsk.dpr - dpr) < 1e-9
                  && m_sharpAsk.region == regionPx && nowMs - m_sharpAsk.ms < 2000
                  && m_renderer && m_renderer->regionBusyFor(pg)) {   // YEU_CAU_CUON_1942: renderer da huy/bo qua ⇒ khong chan
                  qDebug() << "[perf] cont sharp request SKIP reason=daHenCungKhoa page=" << pg;
                  // DE 25/12 (muc 3 / buoc 3): yeu cau truoc da bi huy ⇒ KHONG duoc bo mat. Hen xin lai dung luc het
                  // cua so 2 s, neu trang van dang nhin va chua co lop net dung (neu khong, 4trang khong bao gio net).
                  const qint64 conLai = qMax<qint64>(50, 2000 - (nowMs - m_sharpAsk.ms));
                  QTimer::singleShot(int(conLai), this, [this, pg] {
                      if (pageVisible(pg) && m_primaryPage == pg && !sharpCurrentFor(pg)) m_sharpTimer->start();
                  });
                  return;
              }
              m_sharpAsk = SharpAsk{pg, kHash, kRev, m_zoom, dpr, regionPx, nowMs};
          }

         // DB-ZOOMNET (D): vung lon ⇒ xin LOI GIUA truoc (render ~38% dien tich), ca vung sau khi loi xong.
         // DE 20/12 17h45: trang nang du o cache cho ca trang ⇒ ghep CA VUNG ngay (khong loi giua, khong cho 2,5 s).
         // DE 25/12 19h05 B2: trang < 300 nghin vat (0 = chua biet) thi BO loi giua: ca vung ngay.
         const int nObjPg = m_renderer ? m_renderer->pageObjectCount(pg) : 0;
         // DE 25/12 19h05 B2.2: cung bo khi vung net cua trang nay DANG BAY (lõi giữa chia đôi chỉ làm chậm).
         const bool sharpBay = m_sharpFlightPage == pg && QDateTime::currentMSecsSinceEpoch() - m_sharpFlightMs < 2000;
         if (qint64(regionPx.width()) * regionPx.height() > 600000 && nObjPg >= 300000 && !sharpBay && !wholePageCachedAt(pg, m_zoom)) {
             const int cw = regionPx.width() * 62 / 100, ch = regionPx.height() * 62 / 100;
             const QRect core(regionPx.center().x() - cw / 2, regionPx.center().y() - ch / 2, cw, ch);
             m_pendFullPage = pg; m_pendFullScale = m_zoom; m_pendFullRect = regionPx; m_pendCoreRect = core;
             m_fullRegionTimer->start();
             qDebug() << "[perf] cont sharp request LOI GIUA page=" << pg << "core=" << core;
             requestRegionOrCache(pg, m_zoom, core);
          } else {
              m_pendFullPage = -1;
              // DE 25/12 20h44 (C): lop net cu dung dung zoom ⇒ chi xin DAI THIEU lon nhat (dan vao lop cu sau nay).
              QRect xin = regionPx;
              if (sharpCurrentFor(pg)) {
                  const QRect dai = tr::ui::largestMissingStrip(m_sharpRegion, regionPx);
                  if (!dai.isEmpty() && tr::ui::stripUnionExact(m_sharpRegion, dai)) {
                      xin = dai;
                      qDebug().noquote() << "[perf] cont sharp request DAI page=" << pg << "dai=" << dai << "vung=" << regionPx;
                  }
              }
              requestRegionOrCache(pg, m_zoom, xin);
          }
     });

     // Retry timer for primary page when rendering is skipped due to maxConcurrent limit.
     // 🔴 V2 2026-09-01 (HEAVYCAP): truoc day 300ms VO HAN — log chu san pham 0901 do ra
     // 779 lan "RETRY primary" cung mot trang 2,54 trieu object: moi dat lai lenh render
     // lai tang the he giet luot render dang chay => vong lap trang tron + app do.
     // Nay: dem theo trang, gui 300*2^n (tran 4s), dung han sau 8 lan. State nam trong
     // property cua timer (khong phai them thanh vien header). Doi trang / da co anh => reset.
     m_retryTimer = new QTimer(this);
     m_retryTimer->setInterval(300);
    connect(m_retryTimer, &QTimer::timeout, this, [this] {
        if (tileViewOn()) { m_retryTimer->stop(); return; }   // DE 26/12 00h58: TileView lo ve, khong retry duong cu
        if (!m_renderer || m_pageCount == 0 || m_primaryPage < 0) return;
        // Da co anh hoac da co lop vector => khong can thu lai nua.
        if (m_pageImages.contains(m_primaryPage) || vectorWillRender(m_primaryPage)) {
            m_retryTimer->stop();
            m_retryTimer->setProperty("tries", 0);
            syncUrgentPrimary();
            return;
        }
        // DE 21/12: trang nang da co NET dung muc zoom (ghep tu cache kim tu thap, onRegionReady)
        // thi khong con gi de cho: khong xin lai (moi lan xin = mot lan ghep + repaint thua).
        if (m_renderer->pageIsHeavy(m_primaryPage) && m_sharpPage == m_primaryPage
            && qAbs(m_sharpScale - m_zoom) < 1e-9 && !m_sharpPixmap.isNull()) {
            m_retryTimer->stop();
            m_retryTimer->setProperty("tries", 0);
            return;
        }
        // 🔴 0928 LƯỢT 18 (VIỆC 1): do log that — moi dong "RETRY primary" deu co
        // "SKIP duplicate" ngay sau ⇒ luot render DANG BAY khong bi cat (gia thuyet
        // L17 "retry giet luot dang chay" LA SAI). Nhung loi that khac: retry van DEM
        // tries khi luot ve con dang chay ⇒ trang nang (~13 s, do r17) cong het ngan
        // sach 8 lan TRUOC khi ve xong; neu luot ay bi loai (nullResult het luot,
        // genStale) thi "RETRY DUNG" noi ra va KHONG BAO GIO xin lai duoc nua —
        // requestContinuousRender bi chinh m_pendingRenderScale chan "SKIP duplicate"
        // vinh vien ⇒ trang trang. ⇒ CHIX thu lai khi khong con luot nao dang bay/
        // xep hang cho dung trang+zoom nay; con thi im lang, khong dem, khong thay.
        if (qAbs(m_pendingRenderScale.value(m_primaryPage, -1.0) - m_zoom) < 1e-6
            && m_renderer->isContinuousPageActive(m_primaryPage))
            return;
        int tries = m_retryTimer->property("tries").toInt();
         if (m_retryTimer->property("page").toInt() != m_primaryPage) {
             tries = 0;
             m_retryTimer->setProperty("page", m_primaryPage);
         }
         if (tries >= 8) {   // ~25s gui lenh cho MOT luot xem trang — du cho luot ve 150 DPI ~2s
             m_retryTimer->stop();
             qDebug().noquote() << "[cont] RETRY DUNG page=" << m_primaryPage
                                << "— that bai lien tiep" << tries << "lan, dung lai khi doi trang";
             return;
         }
        ++tries;
        m_retryTimer->setProperty("tries", tries);
        m_retryTimer->setInterval(qMin(300 * (1 << tries), 4000));   // lui dan 0.6/1.2/2.4/4/4...s
        qDebug().noquote() << "[cont] RETRY primary page=" << m_primaryPage << " zoom=" << m_zoom
                           << "lan=" << tries;
        if (tileDiagOn())
            qDebug().noquote() << "[cont] RETRY tileReq=" << m_tileReqCount
                               << "msSinceTileReq=" << (m_tileReqCount ? m_tileReqClock.elapsed() : -1);
        m_tileReqCount = 0;
        // LƯỢT 18: entry cu trong m_pendingRenderScale chinh la thu chan "SKIP
        // duplicate" — xoa de lenh dat lai THAT SU di toi renderer (khong con
        // duong nao xoan bo: khong co luot nao dang bay o day, da kiem phia tren).
        m_pendingRenderScale.remove(m_primaryPage);
        m_continuousRequested.remove(m_primaryPage);
        requestContinuousRender(m_primaryPage, m_zoom);
     });

     // ── Flash link dich (SPEC_PDF_LINKS muc 4): ve lai lien tuc ~1 giay ────
    m_flashTimer = new QTimer(this);
    m_flashTimer->setInterval(50);
    connect(m_flashTimer, &QTimer::timeout, this, [this] {
        if (m_flashClock.elapsed() >= 1000) {
            m_flashTimer->stop();
            m_flashPage = -1;
            m_flashRect = QRectF();
        }
        viewport()->update();
    });

// Tu cuon khi keo chon chu toi mep tren/duoi vung nhin (SPEC_TEXTSEL_ADOBE).
     m_autoScrollTimer = new QTimer(this);
     m_autoScrollTimer->setInterval(30);
     connect(m_autoScrollTimer, &QTimer::timeout, this, [this]{
         if (!m_selDragging) { stopAutoScroll(); return; }
         const int scrollY = verticalScrollBar()->value();
         const int vpH     = viewport()->height();
         const int zone    = 48;
         int delta = 0;
         if (m_autoScrollMousePos.y() < zone)
             delta = -std::max(8, (zone - m_autoScrollMousePos.y()) * 2);
         else if (m_autoScrollMousePos.y() > vpH - zone)
             delta = std::max(8, (m_autoScrollMousePos.y() - (vpH - zone)) * 2);
         if (delta != 0) {
             verticalScrollBar()->setValue(scrollY + delta);
             viewport()->update();
             updateTextSelectionFocus(m_autoScrollMousePos);
         }
     });

     m_vecPool.setMaxThreadCount(1);
     m_vecPool.setThreadPriority(tr::core::workerPriority());   // DB-ZOOMNET: nhuong UI (xem PdfRenderer ctor)
     m_vecPool.setExpiryTimeout(30000);

     // The offscreen platform has no OpenGL context. Keep the default QWidget
     // viewport so paintEvent can draw the PDF and Edit overlays with QPainter.
     if (QGuiApplication::platformName() != QStringLiteral("offscreen")) {
         auto* glvp = new QOpenGLWidget(this);
         // my thuat vong 42: vung cuoi viewport GL bi sot sau resize (FBO cu con
         // song) → khong dung partial update, moi khung ve TOAN BO FBO.
         glvp->setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
         setViewport(glvp);
     }
     // B3: viewport moi thay o tren phai bat lai mouse tracking (setMouseTracking
     // o dau ctor chi tac dung tren viewport MAC DINH truoc khi bi thay).
     viewport()->setMouseTracking(true);
}

ContinuousView::~ContinuousView()
{
     // TileView L2: dung luong ve TileView truoc khi tai lieu/renderer cua view nay bi huy.
     m_tv.reset();
     m_tvDoc = nullptr;
     m_revUndo.clear(); m_revRedo.clear(); publishMainVisibleReady();
     // 🔴 0928 LƯỢT 14: bật cờ huỷ TRƯỚC `waitForDone()` vô hạn. Mọi
     // `VectorLayer::build` của view này kiểm tra cờ ở đầu mỗi lát ⇒ dừng ở ranh
     // giới lát kế tiếp (≤ 40 ms) thay vì để lượt thoát chậm `--thoat-cham` treo
     // tới hết thời gian build (trang nặng mất vài giây, thậm chí 14 s).
     ++m_vecGen;
     if (m_doc) trdoc::cancelAll(m_doc->raw());
     m_vecPool.clear();
     m_vecPool.waitForDone();

if (m_vgrInit) {
         auto* glw = qobject_cast<QOpenGLWidget*>(viewport());
         if (glw) {
             glw->makeCurrent();
             m_vgr.release();
             glw->doneCurrent();
         }
     }
 }

 // ── Public API ────────────────────────────────────────────────────────────────

void ContinuousView::probeReleaseGl()
{
    if (!m_vgrInit) return;
    auto* glw = qobject_cast<QOpenGLWidget*>(viewport());
    if (!glw) return;
    glw->makeCurrent();
    m_vgr.release();
    m_vgrInit = false;
    if (glw->context()) glw->context()->functions()->glFinish();   // Windows: GL 1.0 khong link truc tiep
    glw->doneCurrent();
}

void ContinuousView::startInitialRender()
{
    // An early settle can consume m_firstRasterPending before the renderer is
    // attached. The document-ready caller now has the final fit and scroll.
    if (!m_doc || !m_doc->isOpen() || !m_renderer
        || m_primaryPage < 0 || m_primaryPage >= m_pageCount
        || !m_contSettleTimer->isActive()) return;
    m_contSettleTimer->stop();
    settlePrimaryPage();
}

void ContinuousView::settlePrimaryPage()
{
    if (s_zoomPending)   // [zoomms] moc chan doan: settle 120 ms da het
        qDebug().noquote() << "[zoomms] settle fire ms=" << (QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0);
    m_contSettleTimer->setInterval(400);   // 🔴 33d: lan "doc moi" co the chay
                                           // voi 1 ms — khuyen ve mac dinh.
    // 🔴 2026-08-31: cuon da DUNG => tu gio moi cho phep dung lop vector.
    m_vecBuildArmed = true;
    m_vecTriedNoCache.clear();
    prewarmWholeCached(pageAtCenter());
    // Doi lai visuals cho moi trang dang nhin thay. Sau mot lan zoom, moi viec dang bay
    // bi huy nen khong con su kien nao keo markup ve — day la luoi an toan cho no.
    for (int i = 0; i < m_pageCount; ++i)
        if (pageVisible(i)) needAnnotVisuals(i);
    // 🔴 2026-09-20: GOI LAI o day — truoc day settle chi bat m_vecBuildArmed va clear
    // m_vecTriedNoCache, nhung KHONG ai goi lai ensureVectorLayers() ⇒ cuon toi trang nang
    // chua co .torvec roi DUNG thi anh van nhoe, phai cuon them mot cai nua moi net (chi
    // m_scrollTimer moi kich hoat lai). Phai co mat tren MOI duong ra khoi handler (2 nhanh
    // `return` som ben duoi + duong chay het).
    // 🔴 2026-09-21: DAT SAU quyet dinh raster. Goi TRUC TIEP o day ghi m_vecBuildStart
    // DONG BO truoc khi vectorWillRender(m_primaryPage) (dong ben duoi) doc no ⇒ ham do thay
    // "lop vector dang dung" (con trong kVectorGraceMs) ⇒ tra true ⇒ BO requestContinuousRender.
    // Voi trang co comment ngoai ma lop vector KHONG duoc dung (rasterOnlyApplies chan),
    // trang nam mai o thumbnail mo va khong ai xin lai raster (settle la timer MOT LAN).
    // ⇒ Dung qScopeGuard: no chay khi handler THOAT (moi nhanh return + duong chay het),
    //    tuc SAU khi raster da quyet ⇒ vectorWillRender van doc m_vecBuildStart o trang thai CU.
    // An toan: ensureVectorLayers() la ham dong bo khong cham m_contSettleTimer, va da co
    // chot m_vecBuilding/m_vecStore chan xep lich trung.
    const auto veLai = qScopeGuard([this] { ensureVectorLayers(); });
    // 🔴 DB-ZOOMNET (C): sau zoom m_primaryPage = -1 — tu tinh tu trang giua, khong bo cuoc.
    if (m_primaryPage < 0 && m_renderer && m_pageCount > 0) {
        const int pc = pageAtCenter();
        if (pc >= 0 && pc < m_pageSizePt.size()) {
            m_primaryPage = pc;
            m_primaryRequested = false;
            m_lastRequestZoom = m_zoom;
            m_retryTimer->setProperty("tries", 0);
            syncUrgentPrimary();
        }
    }
    if (m_primaryPage < 0 || !m_renderer) {
        qDebug() << "[perf] cont settle SKIP reason=noPrimaryPage";
        return;
    }
    // 🔴 TR-AG4: TÀI LIỆU CHƯA GẮN XONG thì đừng đốt lượt "vẽ ngay". Đo được
    // (log_ab_after_3): settle bắn khi renderer chưa có doc ⇒ "cont SKIP page= 0
    // reason=noDoc" — lượt vẽ THẬT rơi vào nhịp RETRY 300 ms sau ⇒ mở trang 595 ms.
    // Nay hẹn lại 20 ms (tối đa 50 nhịp = 1 s) cho tới khi doc mở xong.
    // DE 22/12 23h55 (muc 0): renderer chua gan tai lieu thi yeu cau vung bi bo im lang ⇒ cung cho.
    if (m_firstRasterPending && (!m_doc || !m_doc->isOpen() || !m_renderer->documentOpen()) && m_firstRasterWait < 50) {
        ++m_firstRasterWait;
        m_contSettleTimer->start(20);
        return;
    }
    // Skip re-render if we already have a full-quality image (tran = fullQCapPx).
    auto zit = m_pageImageZoom.constFind(m_primaryPage);
    if (zit != m_pageImageZoom.constEnd()
        && m_pageImages.contains(m_primaryPage)
        && pageImageMatchesZoom(m_primaryPage)
        && zit.value() >= m_zoom - 1e-9 && zit.value() <= m_zoom * 1.6) {
        qDebug() << "[perf] cont settle SKIP reason=anhDungZoom page=" << m_primaryPage
                 << "scale=" << zit.value() << "zoom=" << m_zoom;
        // DE 23/12 22h42 (muc 2): anh cu chi la anh thu nho; vung dang xem phai duoc xin net o zoom dich.
        if (!hasSharpRegion(m_primaryPage)) requestVisibleSharpRegion();
        requestNeighborPages();
        return;
    }
    if (zit != m_pageImageZoom.constEnd() && pageImageMatchesZoom(m_primaryPage)) {
        double maxDim = qMax(m_pageSizePt[m_primaryPage].width(), m_pageSizePt[m_primaryPage].height());
        double maxResZoom = m_renderer->fullQCapPx(m_primaryPage, maxDim) / qMax(maxDim, 1.0);
        // 🔴 LƯỢT 31b: so voi scale THẬT (so nguyen px/longSide) nen dung dung sai
        // 0,9 thay bang 1e-9 — anh day du bi le tron 1px van la "du net moi zoom".
        if (maxDim > 0 && zit.value() >= maxResZoom * 0.9) {
            qDebug() << "[perf] cont settle SKIP reason=alreadyFullQuality page=" << m_primaryPage;
            requestNeighborPages();
            return;
        }
    }
    // DE 20/12 16h58 (probe): trang NANG da co anh (cu, dang phong to) ma ca trang chua co cache ⇒ vong settle
    // se xin PDFium ve CA TRANG trong UI, giu s_pdfiumMutex 25–40 s (ProgressiveRenderTask::Start). Bo qua
    // luot do; vung nhin net van do sharp lo. Trang chua co anh gi thi giu duong cu.
    if (tr::core::heavySettleDraw(m_renderer->pageIsHeavy(m_primaryPage), m_pageImages.contains(m_primaryPage) || hasSharpRegion(m_primaryPage))
            == tr::core::HeavySettleDraw::KeepOldImage) {
        qDebug() << "[perf] cont settle SKIP reason=trangNangCoAnhCu page=" << m_primaryPage;
        m_firstRasterPending = false;
        m_firstRasterWait    = 0;
        requestNeighborPages();
        return;
    }
    if (tileViewOn()) {   // DE 26/12 00h58: TileView lo ve; khong xin PDFium ve ca trang
        m_firstRasterPending = false;
        m_firstRasterWait    = 0;
        m_primaryRequested   = true;
        return;
    }
    qDebug() << "[perf] cont settle timeout — rendering primary page=" << m_primaryPage
             << "[cold] known=" << m_renderer->pageObjectCountKnown(m_primaryPage)
             << "objs=" << m_renderer->pageObjectCount(m_primaryPage)
             << "heavy=" << m_renderer->pageIsHeavy(m_primaryPage)
             << "img=" << m_pageImages.contains(m_primaryPage)
             << "sharp=" << hasSharpRegion(m_primaryPage);
    m_firstRasterPending = false;   // TR-AG4: trang đầu đã tới lượt — hạ cờ Ở ĐÂY
    m_firstRasterWait    = 0;
    if (vectorWillRender(m_primaryPage)) {
        qDebug() << "[cont] skip raster request (vector lo) page=" << m_primaryPage;
    } else {
        requestContinuousRender(m_primaryPage, m_zoom);
    }
    m_primaryRequested = true;
    // DE 18/12 (gốc nấc 4–5 s, log MANHOLE 12:07:12–17): trong lúc zoom, các trang HIỂN THỊ khác không có ảnh
    // đúng mức (blur) không được xin vẽ — requestNeighborPages bị chặn khi zoom chưa nét — nên vùng nét chờ
    // cho tới khi cuộn đổi trang chính. Nay xin riêng các trang hiển thị còn thiếu ảnh.
    if (s_zoomPending) {
        for (int p = 0; p < m_pageCount; ++p) {
            if (p == m_primaryPage || !pageVisible(p) || pageImageMatchesZoom(p)) continue;
            if (m_renderer && m_renderer->isContinuousPageActive(p)) continue;
            if (vectorWillRender(p)) continue;
            // DE 22/12 (muc 2): trang nang vua (>40k object, vd. trang 1 = 49 333) ve trong tien trinh chinh GIU
            // s_pdfiumMutex 4–10 s (do: [lockhold] 9570 at ProgressiveRenderTask::Continue). Trong luc zoom khong xin;
            // requestNeighborPages xin lai sau khi zoom dung (3 s khong zoom).
            if (m_renderer && m_renderer->pageObjectCountKnown(p) && m_renderer->pageObjectCount(p) > 40000) continue;
            qDebug().noquote() << "[zoomms] visible-missing request page=" << p;
            requestContinuousRender(p, m_zoom);
        }
    }
}

void ContinuousView::setDocument(PdfDocument* doc, PdfRenderer* renderer,
                                 const QHash<int, QList<AnnotVisual>>* visualsSrc,
                                 QHash<int, std::shared_ptr<VectorLayer>>* vecStore)
{
    ++m_docSerial;
    // DE 27/12 (loi 10, goc): m_tv va pool cua TEP CU van song den lan syncTileView ke tiep. Neu khong tang
    // the he ngay tai day, anh thumbnail muon cua tep cu van phat ra va MainWindow (so okDoc voi tai lieu
    // HIEN TAI cua view, da la tep moi) nhan nham => thumbnail sai tep. Tang the he => moi ket qua cu bi bo.
    ++m_tvGen;
    ++m_thumbPoolGen;
    // DE 27/12 (muc 2): danh sach trang cot thu nho cua tep cu khong duoc dan pool cua tep moi;
    // cot thu nho se gui lai danh sach cua tep moi qua setThumbWish.
    m_thumbWishPages.clear();
    m_thumbDirect.clear();
    m_drawPage = -1;
    m_drawPoints.clear();
    // Clear any text selection when document changes
    m_selecting = false;
    m_selStart  = m_selEnd = QPoint();
    m_selDragging = false;
    stopAutoScroll();
    clearTextSelectionInternal();

    // LÁT B 09/02: repoint kho lop vector ve tab dang gan. KHONG clear() — do la du lieu
    // cua tai lieu (DocTab::vecLayers), xoá qua con trỏ nay la xoá mat cua tab khac.
    m_vecStore = vecStore ? vecStore : &m_vecStoreEmpty;

    // Việc B: moi duong vao Continuous deu phai co khoa .torvec hop le. MainWindow
    // bo sot cho goi setVectorCacheKey o duong doi tab (onTabChanged) va tinh hash
    // bat dong bo (initWatcher) — nen setDocument tu bao dam key theo doc dang gan.
    updateVecCacheKeyFromDoc(doc);

    ++m_vecGen;
    m_vecTriedNoCache.clear();
    m_vecPool.clear();
    // LÁT B 09/02: bo `m_vecStore->clear()` — day la du lieu cua tab, khong phai cua view.
    m_fgnLayers.clear();
    clearForeignAnnotRegion();
    m_vecBuilding.clear();
    m_vecBuildStart.clear();
    m_rasterOnlyPages.clear();
    m_thumbRequested.clear();
    m_pageLowRes.clear(); m_pageLowResStale.clear();
    m_pagePreview.clear(); m_pagePreviewMs.clear(); m_pagePreviewInk.clear();
    if (m_retryTimer) m_retryTimer->stop();
    m_pickCandidate = false;
    m_pickPage = -1;

    // Clear markup selection/drag state (SPEC_CONTINUOUS_MARKUP_EDIT).
    m_hasSel = false;
    m_selPage = -1;
    m_draggingAnnot = false;
    clearDragTarget();
    m_dragPixelDelta = QPointF();
    m_dragNoteRect = QRectF();
    m_dragNoteOffsetPt = QPointF();

    // Disconnect old renderer
    if (m_renderer) {
        disconnect(m_continuousPageReadyConn);
        disconnect(m_regionReadyConn);
        disconnect(m_regionFailedConn);
        disconnect(m_regionNeededConn);
    }

    // Guard: same doc+renderer → keep m_pageImages, just reconnect signals & refresh
    if (doc && renderer && doc == m_doc && renderer == m_renderer
        && m_pageCount > 0 && m_pageCount == doc->pageCount())
    {
        m_doc      = doc;
        m_renderer = renderer;
        m_continuousRequested.clear();
        m_pendingRenderScale.clear();
        m_continuousPageReadyConn = connect(
            m_renderer, &PdfRenderer::continuousPageReady,
            this, [this](int idx, QImage img, double renderedScale, quint64 contentHash, quint64 annotRev) {
                acceptContinuousImage(idx, img, renderedScale, contentHash, annotRev);   // LƯỢT 36: thu nho xuong nen
            });
        m_regionReadyConn = connect(
            m_renderer, &PdfRenderer::regionReady,
            this, [this](int pageIndex, double scale, QRect regionPx, QImage img) {
                if (!img.isNull()) m_editTempSharpPages.remove(pageIndex);   // DE 23/12 muc 1: anh net truc tiep da ve
                onRegionReady(pageIndex, scale, regionPx, img);
            });
        m_regionFailedConn = connect(
            m_renderer, &PdfRenderer::regionFailed,
            this, [this](int pageIndex, double scale, QRect regionPx) {
                onRegionReady(pageIndex, scale, regionPx, QImage());
            });
        m_regionNeededConn = connect(this, &ContinuousView::regionNeeded,
                                     m_renderer, &PdfRenderer::requestRegion);
        // 🔴 SUA 2026-08-31 — GOC CUA "sang View Quality roi quay lai thi trang bi MO".
        // Day la nhanh CUNG TAI LIEU (giu m_pageImages). Nhung anh nen giu lai la ban DA THU NHO
        // (log: "downscale page= 1 from= 3999 to= 821"); do NET thuc su den tu lop phu
        // m_sharpPixmap. Ban cu vut lop phu do moi lan quay lai => trang tut ve ban thu nho => MO.
        // Giu lai la AN TOAN: cho ve da co chot `m_sharpScale == m_zoom`, zoom khac thi tu khong ve.
        // Re-entering after cancellation must recheck even an unchanged page/zoom.
        m_primaryPage = -1;
        requestVisiblePages();
        m_sharpTimer->start();
        viewport()->update();
        return;
    }

    m_sharpPage = -1;

    m_sharpTemp = false;
    m_sharpPixmap = {};
    m_sharpSide.clear();
    // 🔴 LƯỢT 33d (J): TAI LIEU MOI GAN (nhanh dung chung anh o tren khong toi day) —
    // trang dau cua tab vua mo la uu tien cao nhat, khong co cuoc cuon nao de
    // debounce: cache-miss lech settle 400 ms ⇒ ve ngay sau 30 ms.
    m_freshDocument = true;
    m_firstRasterPending = true;   // TR-AG4: trang đầu của tài liệu mới vẽ NGAY
if (m_vgrInit) {
         auto* glw = qobject_cast<QOpenGLWidget*>(viewport());
         if (glw) {
             glw->makeCurrent();
             m_vgr.release();
             glw->doneCurrent();
         }
         m_vgrInit = false;
     }
    m_doc      = doc;
    m_renderer = renderer;
    // LÁT A 09/02: view đọc kho duy nhất của tài liệu đang gắn — không giữ bản chép,
    // không clear (clear sẽ xoá dữ liệu của cả view Single dùng chung kho).
    m_visualsSrc = visualsSrc;
    // GOC1: tell renderer to use zoom-based scale in fast mode
    if (m_renderer) m_renderer->setContinuousUseZoomScale(m_fastMode);
    // LƯỢT 37 (reviewer lỗi 1): tai lieu DOI (ke ca clearDocument -> setDocument(nullptr)) ⇒ tang
    // dinh danh. Moi luot thu nho nen dang bay cua tai lieu CU se bat doc m_contDocGen != docGen
    // trong finished va BI BO, khong ghi anh cu vao kho cua tai lieu moi. (m_contStoreGen KHONG
    // xoa o day — chi-tang de tranh trung gen; docGen moi la thu chan tai lieu cu.)
    ++m_contDocGen;
    m_contConversions.clear();
    m_pageImages.clear();
    m_pageImageZoom.clear();
    m_pageImageViewZoom.clear();
    m_pageImageContentHash.clear();
    m_pageImageAnnotRev.clear();
    m_contentStash.clear();
    m_contBigScale.clear();
    m_pageSrcScale.clear();
    m_imgDebt.clear();   // DE 24/12 19h40: mo tep khac ⇒ khong con no anh lon cua tep cu
    m_tempText.clear();
    m_continuousRequested.clear();
    m_pendingRenderScale.clear();
    // LÁT B 09/02: bo `m_vecStore->clear()` — do la kho cua tai lieu (DocTab), khong phai
    // cua view. View dung chung giua cac tab; clear o day tung xoá mat lop vector cua tab
    // khac (chính là bẫy Lát A gap phải). Repoint o dau ham nay la du.
    m_fgnLayers.clear();
    clearForeignAnnotRegion();
    m_vecBuilding.clear();
    m_vecTriedNoCache.clear();
    m_rasterOnlyPages.clear();
    m_lastEmittedPage = -1;
    // LOI 2 (0921): tai lieu moi => cho phep canh giua lai mot lan (khong giu moc range cua tab cu).
    m_lastHRange = 0;
    m_lastVpW = -1;   // GIAO-DIEN-ADOBE: moc vpW cua tai lieu truoc khong con dung
    // tai lieu doi => buoc requestVisiblePages coi la 'trang chinh doi'
    m_primaryPage = -1;
    m_lastRequestZoom = -1.0;
    m_primaryRequested = false;

    if (!m_doc || !m_doc->isOpen()) {
        m_pageCount = 0;
        m_pageSizePt.clear();
        syncTileView();
        rebuildLayout();
        viewport()->update();
        return;
    }

    m_pageCount = m_doc->pageCount();
    m_pageSizePt.resize(m_pageCount);
    for (int i = 0; i < m_pageCount; ++i)
        m_pageSizePt[i] = m_doc->pageSize(i);
    syncTileView();

    if (m_renderer) {
        m_continuousPageReadyConn = connect(
            m_renderer, &PdfRenderer::continuousPageReady,
            this, [this](int idx, QImage img, double renderedScale, quint64 contentHash, quint64 annotRev) {
                acceptContinuousImage(idx, img, renderedScale, contentHash, annotRev);   // LƯỢT 36: thu nho xuong nen
            });

        m_regionReadyConn = connect(
            m_renderer, &PdfRenderer::regionReady,
            this, [this](int pageIndex, double scale, QRect regionPx, QImage img) {
                if (!img.isNull()) m_editTempSharpPages.remove(pageIndex);   // DE 23/12 muc 1: anh net truc tiep da ve
                onRegionReady(pageIndex, scale, regionPx, img);
            });
        m_regionFailedConn = connect(
            m_renderer, &PdfRenderer::regionFailed,
            this, [this](int pageIndex, double scale, QRect regionPx) {
                onRegionReady(pageIndex, scale, regionPx, QImage());
            });

        m_regionNeededConn = connect(this, &ContinuousView::regionNeeded,
                                     m_renderer, &PdfRenderer::requestRegion);
    }

    rebuildLayout();
    // Scroll to top. Canvas hep hon khung nhin ⇒ can giua ngang (LOI 2).
    verticalScrollBar()->setValue(0);
    if (m_pageCount == 0) {
        horizontalScrollBar()->setValue(0);
    } else if (m_canvasW <= viewport()->width()) {
        horizontalScrollBar()->setValue((m_canvasW - viewport()->width()) / 2);
    } else {
        centerPageHorizontally(0);
    }
    requestVisiblePages();
}

// DE 20/12 (muc 3e): ghep vung nhin tu o kim tu thap neu trang nang va du o tren dia.
// DE 20/12 17h10: viec ghep (doc+giai ma PNG tu dia) chay o luong nen; UI chi nhan ket qua qua
// queued invoke. Do truoc: 81 lan ghep tren UI, tong 18,2 s, lon nhat 1,8 s (gay khung >250 ms).
// DE 24/12 23h05 B1(b): moi yeu cau vung nhin/vá deu di qua day. Trang dang cho noi dung moi (pageContentApplied)
// thi KHONG phat: yeu cau xep hang truoc job se duoc phat sau job va giu khoa PDFium, lam Undo/Redo cham.
// Vung se duoc xin lai khi noi dung ve (datLaiLenhVeTrang).
void ContinuousView::emitRegionNeeded(int pageIndex, double scale, QRect regionPx)
{
    tlMark("region-req", QStringLiteral("page=%1 scale=%2 rect=%3x%4").arg(pageIndex).arg(scale, 0, 'f', 2).arg(regionPx.width()).arg(regionPx.height()));
    if (m_contentAwait.contains(pageIndex)) {
        qInfo().noquote() << QStringLiteral("[region-gate] bo yeu cau vung page=%1 rect=%2x%3 (cho noi dung)")
                                 .arg(pageIndex).arg(regionPx.width()).arg(regionPx.height());
        return;
    }
    m_sharpFlightPage = pageIndex;   // CEO 25/12 19h28 (2): vùng nét đang bay của trang này
    m_sharpFlightMs = QDateTime::currentMSecsSinceEpoch();
    emit regionNeeded(pageIndex, scale, regionPx);
}

void ContinuousView::requestRegionOrCache(int pageIndex, double scale, QRect regionPx)
{
    if (tileViewFlagOn()) return;   // TileView: moi o do TileView xin, khong dung kho/ve vung cu
    // DE 24/12 22h35 (B2): trang dang cho noi dung moi (pageContentApplied) ⇒ khong xin vung nhin nua; vung
    // se duoc xin lai khi noi dung ve (datLaiLenhVeTrang). Vung ve bang noi dung cu chi giu PDFium khoa vo ich.
    if (m_contentAwait.contains(pageIndex)) return;
    // DE 25/12 19h05 B5 (sua): trang chinh doi ma chua co lenh ve trang thi hint van la trang cu ⇒ vung trang chinh
    // bi huy boi trang lan gieng va nguoc lai. Dong bo hint ngay tai day.
    if (m_renderer && m_primaryPage >= 0) m_renderer->setPrimaryPageHint(m_primaryPage);
    // DE 22/12 23h55 (muc 0, startup admission): chan doan KHONG doi hanh vi - moc tai cac nhanh cua trang 0.
    if (pageIndex == 0) trstartup::mark("page-zero-region-entry");
    // Muc cache nho nhat >= nhu cau (72/144/288). Ghep o o muc do roi thu nho ve dung regionPx:
    // thu nho tu muc cao hon van net, nen moi ti le zoom 25..400% deu co the dung cache.
    const double need = scale * 72.0;
    if (tileDiagOn() && m_doc && m_renderer)
        qDebug().noquote() << "[tiles] gate page=" << pageIndex << "scale=" << scale << "objs=" << m_renderer->pageObjectCount(pageIndex) << "dirty=" << m_renderer->pageAnnotDirty(pageIndex) << "file=" << m_doc->filePath().right(20);
    if (scale > 0.0 && need <= 288.0 + 1e-9 && m_doc && m_renderer && !regionPx.isEmpty()
        && !m_renderer->pageAnnotDirty(pageIndex)   // cache = anh tu tep tren dia: khong dung khi co chu thich chua luu
        // DE 20/12 (probe 16h58+): so object con 0 (chua biet, luc mo tep) ⇒ van thu ghep cache.
        // O chi co tren dia khi tile-server da dung cho dung tep+md5; thieu o ⇒ null ⇒ duong cu.
        && (m_renderer->pageObjectCount(pageIndex) == 0
            || m_renderer->pageObjectCount(pageIndex) >= kTileZoomMinObjects)) {
        const QString pdf = m_doc->filePath();
        if (!pdf.isEmpty()) {
            // Md5 tep: KHONG bam tren luong UI (DE 21/12). Chi doc ban ghi nho; chua co ⇒ bam nen, lan sau doc duoc.
            if (m_pyramidMd5Path != pdf) {
                m_pyramidMd5 = tr::core::pyramidFileMd5Peek(pdf);
                if (!m_pyramidMd5.isEmpty()) m_pyramidMd5Path = pdf;
                else if (tr::core::pyramidMd5Kick(pdf)) QtConcurrent::run([pdf] { tr::core::pyramidFileMd5(pdf); });
            }
            if (!m_pyramidMd5.isEmpty()) {
                const tr::core::PyramidCover cov = tr::core::pyramidCoverFor(
                    m_doc->pageSize(pageIndex), scale, regionPx);
                const int level = cov.dpi;
                if (level > 0) {
                    const double k = level / need;   // >= 1: toa do vung nhin o muc cache
                    const QRect rl(qFloor(regionPx.x() * k), qFloor(regionPx.y() * k),
                                   qCeil(regionPx.width() * k), qCeil(regionPx.height() * k));
                    const QString cacheRoot = tr::core::pyramidCacheRoot();
                    const QString md5 = m_pyramidMd5;
                    const QSizeF pts = m_doc->pageSize(pageIndex);
                    const bool diag = tileDiagOn();
                    // Chay o luong nen; ket qua quay lai UI qua queued invoke (QPointer: view da huy ⇒ bo).
                    QPointer<ContinuousView> guard(this);
                    QElapsedTimer tQueued; tQueued.start();   // M2 (22/12): moc dat hang (do cho hang tileComposePool)
                    // DE 22/12 23h55 (muc 0, startup admission): trang 0 khong co o nao tren dia (cache
                    // thu muc khong co tep md5_p0_*) ⇒ ghep o luon tra rong ⇒ di nhanh "khong co o" NGAY TAI
                    // CHO, khong cho tileComposePool (~300 ms sau khi mo tep). Trang khac giu duong cu.
                    if (pageIndex == 0 && QDir(cacheRoot).entryList(
                            QStringList{md5 + QStringLiteral("_p0_*.png")}, QDir::Files).isEmpty()) {
                        trstartup::mark("page-zero-region-sync-miss");
                        if (tileServerWired() && m_renderer
                            && (m_renderer->pageObjectCount(pageIndex) >= kTileZoomMinObjects
                                || m_renderer->pageObjectCount(pageIndex) == 0)) {
                            const int c0 = rl.left() / tr::core::kTilePixels, c1 = rl.right() / tr::core::kTilePixels;
                            const int r0 = rl.top() / tr::core::kTilePixels, r1 = rl.bottom() / tr::core::kTilePixels;
                            m_tileReqCount++; m_tileReqClock.restart();
                            emit tileRegionNeeded(pageIndex, level, c0, r0, c1, r1, md5);
                            // DE 25/12 20h55 (3): kho o chi la anh tam, khong bao gio la duong duy nhat.
                            emitRegionNeeded(pageIndex, scale, regionPx);
                        } else {
                            emitRegionNeeded(pageIndex, scale, regionPx);
                        }
                        return;
                    }
                    if (pageIndex == 0) trstartup::mark("page-zero-region-compose-queued");
                    QtConcurrent::run(tileComposePool(), [guard, cacheRoot, md5, pts, pageIndex, level, rl, cov, scale, regionPx, diag, need, tQueued]() {
                        const qint64 msWaitPool = tQueued.elapsed();   // M2: cho hang trong tileComposePool
                        QElapsedTimer tCompose; tCompose.start();   // DE 20/12 17h: do thoi gian ghep o (chi chan doan)
                        QImage img = tr::core::pyramidComposeRegion(cacheRoot, md5, pageIndex, level, pts, rl);
                        const qint64 msCompose = tCompose.elapsed();
                        if (diag) {
                            qDebug().noquote() << "[tiles] compose level=" << level << "rl=" << rl << "null=" << img.isNull() << "md5=" << md5.left(8) << "pt=" << pts;
                            if (img.isNull()) {
                                QSet<QString> have;
                                for (const auto& rc : cov.tiles) {
                                    const QString nm = tr::core::pyramidTileFileName(md5, pageIndex, level, rc.first, rc.second);
                                    if (QFileInfo::exists(QDir(cacheRoot).filePath(nm))) have.insert(nm);
                                }
                                const auto miss = tr::core::pyramidMissingTiles(md5, pageIndex, cov, have);
                                qDebug().noquote() << "[tiles] missing level=" << level << "missing=" << miss.size()
                                                   << "of=" << cov.tiles.size();
                            }
                        }
                        // DE 21/12 04h10 (muc 2): o muc net thieu ⇒ phong to tam o muc THAP HON da co tren dia (72/144 dpi)
                        // de khung khong trong; o net thay sau qua tileRegionNeeded. Khong khoa UI.
                        bool coarse = false;
                        if (img.isNull()) {
                            for (const int lvl : {72, 144}) {
                                if (lvl >= level) break;
                                const double k2 = lvl / need;
                                const QRect rl2(qFloor(regionPx.x() * k2), qFloor(regionPx.y() * k2),
                                                qCeil(regionPx.width() * k2), qCeil(regionPx.height() * k2));
                                QImage low = tr::core::pyramidComposeRegion(cacheRoot, md5, pageIndex, lvl, pts, rl2);
                                if (!low.isNull()) { img = low; coarse = true; break; }
                            }
                        }
                        if (!img.isNull() && img.size() != regionPx.size())
                            img = scaleThinAware(img, regionPx.size());
                        if (diag)
                            qDebug().noquote() << "[tiles] timing page=" << pageIndex << "level=" << level
                                               << "compose_ms=" << msCompose << "total_ms=" << tCompose.elapsed()
                                               << "rect=" << regionPx.size() << "coarse=" << coarse << "waitPool_ms=" << msWaitPool;
                        if (!guard) return;
                        QElapsedTimer tToUi; tToUi.start();   // M2: tu luc xong ghep den luc vao luong UI
                        QMetaObject::invokeMethod(guard.data(), [guard, pageIndex, scale, regionPx, img, level, rl, md5, coarse, tToUi, diag]() {
                            if (diag) qDebug().noquote() << "[tiles] toUi_ms=" << tToUi.elapsed() << "page=" << pageIndex;
                            if (!guard) return;
                            if (!img.isNull() && coarse) {
                                // Anh tam: hien ngay, roi xin VE THANG o m_zoom (khong xin o khac). DE 25/12 18h16 (c).
                                // Anh tam KHONG duoc tinh la "nét đầu tiên" của probe: tạm tắt cờ đo trong lúc hiện.
                                if (guard->sharpCurrentFor(pageIndex)) return;   // da co anh ve thang: khong de
                                const bool wasArmed = guard->m_probeArmed;
                                guard->m_probeArmed = false;
                                guard->onRegionReady(pageIndex, scale, regionPx, img);
                                guard->m_probeArmed = wasArmed;
                                if (guard->m_sharpPage == pageIndex) guard->m_sharpTemp = true;
                                // DE 25/12 18h16 (c) + LOI GIUA: loi giua ve xong ⇒ onRegionReady da xin ca vung (requestFullRegionNow);
                                // KHONG xin lai loi giua o luong thang (no huy yeu cau ca vung, ping-pong ~1,3 s).
                                if (!(guard->m_pendFullPage == pageIndex && regionPx == guard->m_pendCoreRect))
                                    guard->emitRegionNeeded(pageIndex, scale, regionPx);
                                return;
                            }
                            if (!img.isNull()) {
                                // DE 23/12 muc 1: trang vua sua/Undo ⇒ anh ghep tile (72 dpi lay mau lai) KHONG duoc
                                // dan vao anh net: chi xin render truc tiep o scale that (regionReady xoa co).
                                if (guard->m_editTempSharpPages.contains(pageIndex)) {
                                    guard->emitRegionNeeded(pageIndex, scale, regionPx);
                                    return;
                                }
                                // DE 25/12 18h16 (c): anh ghep tu kho o chi la anh tam; luon xin ve thang thay the.
                                if (guard->sharpCurrentFor(pageIndex)) return;
                                guard->onRegionReady(pageIndex, scale, regionPx, img);
                                if (guard->m_sharpPage == pageIndex) guard->m_sharpTemp = true;
                                if (!(guard->m_pendFullPage == pageIndex && regionPx == guard->m_pendCoreRect))
                                    guard->emitRegionNeeded(pageIndex, scale, regionPx);
                                return;
                            }
                            // DE 20/12 16h58: trang nang thieu o ⇒ tile-server render dung vung nhin (khong ve ca trang).
                            // Trang chua biet so object (objs=0, lan dau sau mo tep) cung di tile-server: no tu bao CNT,
                            // tranh ve ca trang tren UI (~5 s o buoc zoom dau tien).
                            if (guard->tileServerWired() && guard->m_renderer
                                && (guard->m_renderer->pageObjectCount(pageIndex) >= kTileZoomMinObjects
                                    || guard->m_renderer->pageObjectCount(pageIndex) == 0)) {
                                const int c0 = rl.left() / tr::core::kTilePixels, c1 = rl.right() / tr::core::kTilePixels;
                                const int r0 = rl.top() / tr::core::kTilePixels, r1 = rl.bottom() / tr::core::kTilePixels;
                                guard->m_tileReqCount++; guard->m_tileReqClock.restart();
                                emit guard->tileRegionNeeded(pageIndex, level, c0, r0, c1, r1, md5);
                                // DE 25/12 20h55 (3): kho o chi la anh tam, khong bao gio la duong duy nhat.
                                guard->emitRegionNeeded(pageIndex, scale, regionPx);
                            } else {
                                guard->emitRegionNeeded(pageIndex, scale, regionPx);
                            }
                        }, Qt::QueuedConnection);
                    });
                    return;
                }
            }
        }
    }
    if (pageIndex == 0) trstartup::mark("page-zero-region-emit");
    if (tileDiagOn()) { m_diagRegionClock.restart(); m_diagRegionPage = pageIndex; m_diagRegionRect = regionPx; qDebug().noquote() << "[regiondiag] regionNeeded page=" << pageIndex << "vung=" << regionPx << "objs=" << (m_renderer ? m_renderer->pageObjectCount(pageIndex) : -1); }
    emitRegionNeeded(pageIndex, scale, regionPx);
}

// DE 20/12 16h58: tile-server hong ⇒ trang nang ve lai bang duong cu (PdfRenderer) tu lan ve tiep theo.
void ContinuousView::setTileServerAvailable(bool ok)
{
    if (m_tileOk == ok) return;
    m_tileOk = ok;
    if (!ok) requestVisiblePages();
}

void ContinuousView::requestFullRegionNow()
{
    if (m_fullRegionTimer) m_fullRegionTimer->stop();
    if (tileViewOn()) return;   // DE 26/12 00h58 (muc 1): TileView dang bat ⇒ khong xin vung bang duong cu
    if (m_pendFullPage < 0 || m_pendFullRect.isEmpty() || !m_renderer) { m_pendFullPage = -1; return; }
    const int pg = m_pendFullPage; const double sc = m_pendFullScale; const QRect r = m_pendFullRect;
    m_pendFullPage = -1; m_pendCoreRect = QRect(); m_pendFullRect = QRect();
    if (qAbs(sc - m_zoom) > 1e-9 || pg != pageAtCenter()) return;   // da doi zoom/trang: bo
    requestRegionOrCache(pg, sc, r);
}

void ContinuousView::onRegionReady(int pageIndex, double scale, QRect regionPx, QImage img)
{
    // CEO 25/12 19h28 (2): vùng nét của trang này đã về (kể cả rỗng/huỷ) ⇒ hết bay; xét lại cờ khẩn.
    if (pageIndex == m_sharpFlightPage) {
        m_sharpFlightPage = -1;
        syncUrgentPrimary();
    }
    // DE 21/12 (muc 3): moc "o dau tien co net" = anh vung dau tien ve toi UI sau khi arm (probe). Khong doi hanh vi.
    if (m_probeArmed && !img.isNull() && m_probeFirstSharpMs < 0) {
        m_probeFirstSharpMs = m_probeArmClock.elapsed();
        m_probeArmed = false;
    }
    if (tileDiagOn() && m_diagRegionClock.isValid() && pageIndex == m_diagRegionPage && regionPx == m_diagRegionRect) qDebug().noquote() << "[regiondiag] regionReady page=" << pageIndex << "ms=" << m_diagRegionClock.elapsed() << "null=" << img.isNull();
    // DE 24/12 09h55 (a): vung PDFium xin rieng de va anh trang (ti le anh) ⇒ dan vao anh trang, khong cai lop net.
    if (pageIndex == m_pendingImgPatchPage && regionPx == m_pendingImgPatch && qAbs(scale - m_pendingImgPatchScale) < 1e-9) {
        const QRect dstR = m_pendingImgPatchDst;
        m_pendingImgPatchPage = -1;
        m_pendingImgPatch = QRect();
        m_pendingImgPatchDst = QRect();
        // DE 24/12 12h05 (2): vung o ti le F lan ⇒ thu nho mượt ve khung anh trang roi moi dan.
        if (dstR.isValid() && !img.isNull() && img.size() != dstR.size())
            img = scaleThinAware(img, dstR.size());
        if (dstR.isValid()) regionPx = dstR;
        const auto pit = m_pageImages.find(pageIndex);
        if (pit == m_pageImages.end() || pit->isNull()) {
            // Anh trang da bi bo (invalidate): trang dang duoc ve lai day du ⇒ bo qua mieng nay.
            qDebug().noquote() << "[patch] cont image patch DROP (khong con anh trang) page=" << pageIndex;
            return;
        }
        QImage canvas = pit->toImage();
        const bool okFormat = canvas.format() == QImage::Format_ARGB32_Premultiplied || canvas.format() == QImage::Format_RGB32
                              || canvas.format() == QImage::Format_ARGB32;
        if (img.isNull() || img.size() != regionPx.size() || !okFormat) {
            qDebug().noquote() << "[patch] cont image patch FAIL page=" << pageIndex << "region=" << regionPx;
            invalidatePage(pageIndex);   // khong dan duoc ⇒ duong cu (ve lai trang)
            return;
        }
        {
            QPainter pp(&canvas);
            pp.setCompositionMode(QPainter::CompositionMode_Source);
            pp.drawImage(regionPx.topLeft(), img);
        }
        *pit = QPixmap::fromImage(canvas);
        // Lop net cu cua trang (neu con) khong duoc che anh moi: bo, anh trang da dung.
        // DE 25/12 16h27 (N1): lop net con DUNG m_zoom×dpr cung phien ban thi giu (anh dan chi la anh tam).
        if (m_sharpPage == pageIndex && !sharpCurrentFor(pageIndex)) {
            m_sharpPage = -1;
            m_sharpTemp = false; m_sharpPixmap = {};
            if (pageVisible(pageIndex) && m_primaryPage == pageIndex) m_sharpTimer->start();
        }
        m_imagePatchedPages.insert(pageIndex);
        ++m_contStoreGen[pageIndex];
        m_continuousRequested.remove(pageIndex);
        m_pendingRenderScale.remove(pageIndex);
        if (regionPx == QRect(QPoint(0, 0), canvas.size())) m_pageImageStale.remove(pageIndex);
        qDebug().noquote() << "[patch] cont image pasted page=" << pageIndex << "imgRegion=" << regionPx;
        viewport()->update();
        return;
    }
    // Yeu cau vá anh trang con dang cho nhung ve ve la vung KHAC cua trang: renderer da bo yeu cau cu im lang
    // (theo the he), nen xin lai (toi da 4 lan) de mieng va khong bi mat.
    if (pageIndex == m_pendingImgPatchPage && !(regionPx == m_pendingImgPatch) && m_pendingImgPatchRetry < 4) {
        ++m_pendingImgPatchRetry;
        emitRegionNeeded(pageIndex, m_pendingImgPatchScale, m_pendingImgPatch);
    }
    // BETA-95: vung ve lai sau Delete ⇒ dan dung mieng do vao anh net dang giu, khong thay ca anh.
    // DE 25/12 17h40 (4): vung tra ve co the lech nhe so voi m_pendingSharpPatch (lam tron ben renderer). Van dan
    // neu vung tra ve nam TRONG lop net va cat vung dang cho; pasteSharpPatch dung dung regionPx nen khong sai vi tri.
    const bool khopVaVa = pageIndex == m_pendingSharpPatchPage && !m_pendingSharpPatch.isNull()
                          && (regionPx == m_pendingSharpPatch
                              || (m_sharpRegion.contains(regionPx) && m_pendingSharpPatch.intersects(regionPx)));
    if (khopVaVa) {
        if (regionPx != m_pendingSharpPatch)
            qDebug().noquote() << "[sharp] vung ve lech pending, van dan page=" << pageIndex
                               << "region=" << regionPx << "pending=" << m_pendingSharpPatch;
        m_pendingSharpPatch = QRect();
        m_pendingSharpPatchPage = -1;
        if (img.isNull()) {
            // Ve loi: khong con anh net dung ⇒ bo anh net cu, xin lai theo duong thuong.
            m_sharpPage = -1;
            m_sharpTemp = false;
            m_sharpPixmap = {};
            m_sharpTimer->start();
            return;
        }
        if (m_sharpPage == pageIndex && qAbs(scale - m_sharpScale) < 1e-9 && !m_sharpPixmap.isNull()) {
            QImage sharp = m_sharpPixmap.toImage();
            const bool pasted = tr::ui::pasteSharpPatch(sharp, m_sharpRegion, img, regionPx);
            // Chan doan (TR_SHARP_DIAG): ket qua dan mieng vung sau Delete (khong doi hanh vi).
            if (qEnvironmentVariableIsSet("TR_SHARP_DIAG"))
                qDebug().noquote() << "[sharpdiag] patch page=" << pageIndex << "pasted=" << pasted
                                   << "sharpFmt=" << int(sharp.format()) << "patchFmt=" << int(img.format())
                                   << "region=" << regionPx << "sharpRegion=" << m_sharpRegion;
            if (pasted) {
                m_sharpPixmap = QPixmap::fromImage(sharp);
                static const bool n1DiagDan = qEnvironmentVariableIntValue("TR_N1_DIAG") > 0;
                if (n1DiagDan)
                    qDebug().noquote() << "[n1xoa] pasted-sharp page=" << pageIndex << "region=" << regionPx
                                       << "ms=" << QDateTime::currentMSecsSinceEpoch();
                viewport()->update();
            }
        } else if (qEnvironmentVariableIsSet("TR_SHARP_DIAG")) {
            qDebug().noquote() << "[sharpdiag] patch SKIP page=" << pageIndex << "sharpPage=" << m_sharpPage
                               << "sharpScale=" << m_sharpScale << "scale=" << scale << "empty=" << m_sharpPixmap.isNull();
        }
        return;
    }
    if (img.isNull()) {
        qDebug() << "[perf] cont SKIP regionReady page=" << pageIndex << "reason=nullImage";
        // DE 24/12 22h10 b: vung bi HUY vi Edit cho khoa ⇒ anh cu giu nguyen (khong xoa), ghi no ve lai.
        // serviceImgDebt chi xin lai khi Edit khong con cho (editPendingNow() = false).
        if (editPendingNow() && qAbs(scale - m_zoom) < 1e-9 && pageIndex >= 0) {
            ImgDebt d;
            d.targetScale = scale;
            d.zoom = m_zoom;
            m_imgDebt[pageIndex] = d;
            qDebug().noquote() << "[debt] vung huy vi Edit cho khoa, ghi no page=" << pageIndex;
            if (!m_imgDebtTimer->isActive()) m_imgDebtTimer->start();
        }
        // Loi giua tra rong (loi/huy do luot khac) nhung van la loi dang cho ⇒ xin ca vung nhin ngay.
        if (m_pendFullPage == pageIndex && regionPx == m_pendCoreRect)
            requestFullRegionNow();
        return;
    }
    int curPage = pageAtCenter();
    // DE 25/12 B1 (N3): trang dang thay KHAC trang giua ⇒ cai vung net vao lop rieng cua trang do (khong bo qua).
    if (pageIndex != curPage && pageVisible(pageIndex) && qAbs(scale - m_zoom) < 1e-9 && !pageImageDpiOk(pageIndex)) {
        m_sharpSide[pageIndex] = SideSharp{scale, regionPx, QPixmap::fromImage(img)};
        tlMark("sharp-side", QStringLiteral("page=%1 scale=%2").arg(pageIndex).arg(scale, 0, 'f', 2));
        viewport()->update();
        return;
    }
    if (pageIndex != curPage) {
        qDebug() << "[perf] cont SKIP regionReady page=" << pageIndex << "reason=notCenterPage center=" << curPage;
        m_pendFullPage = -1;
        return;
    }
    if (qAbs(scale - m_zoom) > 1e-9) {
        qDebug() << "[perf] cont SKIP regionReady page=" << pageIndex << "reason=zoomMismatch scale=" << scale << "zoom=" << m_zoom;
        m_pendFullPage = -1;
        return;
    }
    // Cung trang + cung ti le thi noi dung pixel trung nhau ⇒ vung nho nam TRONG vung da co khong can thay.
    const bool daCoBaoTrum = (m_sharpPage == pageIndex && qAbs(m_sharpScale - scale) < 1e-9 && !m_sharpTemp
                              && !m_sharpPixmap.isNull() && m_sharpRegion.contains(regionPx));
    // DE 24/12 09h55 (b): trang da va anh trang va anh do du diem ⇒ KHONG cai lop net 0,39x len no (lech do dam).
    const bool anhDuDiem = pageImageDpiOk(pageIndex);
    // DE 25/12 MOT KIEU VE (CEO chot): anh du diem CHUA stale ⇒ van cai lop net ở m_zoom (ve thang), KHONG bo.
    // Chi nhanh anh stale (noi dung doi, chua va) moi giu luat dan vao anh trang.
    const auto pitDD = m_pageImages.find(pageIndex);
    const QSizeF psDD = pageSizePt(pageIndex);
    const double sImgDD = (pitDD != m_pageImages.end() && psDD.width() > 0) ? pitDD->width() / psDD.width() : 0.0;
    const bool anhStaleDuDiem = anhDuDiem && m_pageImageStale.contains(pageIndex)
                                && pitDD != m_pageImages.end() && !pitDD->isNull() && sImgDD > 0;
    if (anhStaleDuDiem) {
        // DE 24/12 11h15 (1-2): anh trang giu nhung chua va (noi dung doi) ⇒ region moi KHONG duoc vut: dan vao anh
        // neu cung ti le anh; khac ti le ⇒ xin lai dung khung o ti le anh (queueImagePatchRender).
        const auto pit = pitDD;
        const double sImg = sImgDD;
        if (qAbs(sImg - scale) <= 1e-3 * qMax(scale, 1e-9)) {
            // Generation: region render khi bytes noi dung CHUA ap (sau Undo/sua) co the mang noi dung cu ⇒ bo.
            const bool bytesCho = m_renderer && (m_renderer->contentBytesPending(pageIndex) || m_renderer->pageContentStale(pageIndex));
            if (bytesCho) {
                qDebug().noquote() << "[patch] cont stale paste WAIT bytes page=" << pageIndex << "region=" << regionPx;
                // Vung nay co the mang noi dung cu: khong dan, nho lai de xin lai sau khi byte ap (datLaiLenhVeTrang).
                m_staleWaitPage = pageIndex;
                m_staleWaitRegion = regionPx;
                m_staleWaitScale = scale;
            }
            // DE 24/12 12h05 (2): vung stale KHONG dan truc tiep (ve thang 0,39x dam, YEU_CAU_NETDAM_1205 luot 5).
            // Xin lai vung do o 4x roi thu nho muot ve ti le anh (queueImagePatchRender), roi moi dan.
            const bool caTrang = regionPx == QRect(QPoint(0, 0), pit->size());
            if (bytesCho) {
                // da ghi nho o tren; xin lai khi byte da ap (datLaiLenhVeTrang)
            } else if (caTrang) {
                qDebug().noquote() << "[patch] cont stale full-page paste SKIP page=" << pageIndex << "region=" << regionPx;
            } else if (m_pendingImgPatchPage != pageIndex) {
                if (!queueImagePatchRender(pageIndex, scale, regionPx, *pit))
                    qDebug().noquote() << "[patch] cont stale paste refused page=" << pageIndex << "region=" << regionPx;
            } else {
                qDebug().noquote() << "[patch] cont stale paste pending page=" << pageIndex << "region=" << regionPx;
            }
        } else if (m_pendingImgPatchPage != pageIndex) {
            // Khac ti le anh: xin PDFium dung khung nay o ti le anh trang (dung duong 10h45 muc 2).
            if (!queueImagePatchRender(pageIndex, m_zoom, regionPx, *pit))
                qDebug().noquote() << "[patch] cont stale re-request refused page=" << pageIndex;
        }
    } else if (sharpCurrentFor(pageIndex) && img.size() == regionPx.size()
               && tr::ui::stripUnionExact(m_sharpRegion, regionPx)) {
        // DE 25/12 20h44 (C): dai thieu ve xong ⇒ DAN vao lop net cu (hop khong khe), khong thay ca lop.
        const QRect u = m_sharpRegion.united(regionPx);
        QImage canvas(u.size(), QImage::Format_ARGB32_Premultiplied);
        canvas.fill(Qt::transparent);
        {
            QPainter pp(&canvas);
            pp.setCompositionMode(QPainter::CompositionMode_Source);
            pp.drawImage(m_sharpRegion.topLeft() - u.topLeft(), m_sharpPixmap.toImage());
            pp.drawImage(regionPx.topLeft() - u.topLeft(), img);
        }
        m_sharpRegion = u;
        m_sharpPixmap = QPixmap::fromImage(canvas);
        m_sharpAsk.page = -1;
        tlMark("sharp-set", QStringLiteral("page=%1 scale=%2 dai").arg(pageIndex).arg(scale, 0, 'f', 2));
        ++m_sharpInstallSeq;
        viewport()->update();
        m_sharpTimer->start();   // con dai thieu khac cua vung nhin ⇒ xin tiep (neu da du thi timer tu bo qua)
    } else if (!daCoBaoTrum) {
        // DE 25/12 (buoc 1): no anh lon KHONG chan lop net dung m_zoom (lop net da o m_zoom, ve thang).
        m_sharpPage = pageIndex;
        m_sharpScale = scale;
        m_sharpDpr = devicePixelRatioF();
        m_sharpContentHash = m_renderer ? m_renderer->pageContentHash(pageIndex) : 0;
        m_sharpAnnotRev = m_renderer ? m_renderer->annotRevision(pageIndex) : 0;
        m_sharpRegion = regionPx;
        m_sharpPixmap = QPixmap::fromImage(img);
        m_sharpTemp = false;   // DE 25/12 18h16 (d): anh ve thang (khong phai anh tam tu kho o)
        m_sharpAsk.page = -1;   // DE 25/12 17h40: da co lop net ⇒ khong con yeu cau dang cho
        tlMark("sharp-set", QStringLiteral("page=%1 scale=%2").arg(pageIndex).arg(scale, 0, 'f', 2));
        ++m_sharpInstallSeq;
        // DE 25/12 (muc 2): anh lot con cho lop net ⇒ nay net da co, nen moi thu nho lai anh trang.
        if (!pageImageMatchesZoom(pageIndex)) m_contSettleTimer->start();
        viewport()->update();
    } else {
        qDebug().noquote() << "[patch] cont sharp skipped (da bao trum) page=" << pageIndex << "scale=" << scale;
    }
    // Loi giua ve xong ⇒ xin tiep ca vung nhin.
    if (m_pendFullPage == pageIndex && regionPx == m_pendCoreRect)
        requestFullRegionNow();
}

void ContinuousView::centerPageHorizontally(int page)
{
    if (page < 0 || page >= m_pageCount) return;
    if (m_canvasW <= viewport()->width()) { m_autoCenterPage = -1; return; }
    horizontalScrollBar()->setValue(qMax(0, pageLeftX(page) + pageW(page) / 2 - viewport()->width() / 2));
    m_autoCenterPage = page;
    m_autoCenterX    = horizontalScrollBar()->value();
}

void ContinuousView::clearDocument()
{
    setDocument(nullptr, nullptr);
}

void ContinuousView::releaseTileView(FPDF_DOCUMENT doc)
{
    if (!m_tv || !doc || m_tvDoc != doc) return;   // chi huy khi TileView dang giu DUNG tai lieu nay
    m_tv.reset();   // ~TileView join luong ve (cancel + cho)
    m_tvDoc = nullptr;
    m_revUndo.clear(); m_revRedo.clear(); publishMainVisibleReady();
}

// L3 m1+m2: trang vua doi noi dung (PDFium da doi) ⇒ PageCache bo + phien ban moi cua TileView (vung ca trang).
// Khong goi tu invalidatePage (dung chung cho ve thuan tuy).
// L3 m3: step 0 (sua moi) bump va nho phien ban cu de Undo; step 1 (Ctrl+Z) setRevision ve ban truoc;
// step 2 (Ctrl+Y) setRevision ve ban da hoan tac; step 3 (Discard, page<0 = ca tai lieu) bump moi trang.
// Thieu lich su (Undo truoc khi co TileView) ⇒ bump binh thuong, khong bo qua.
// L3 m6: trang chinh (TileView) da co day du o hien thi ⇒ ThumbnailRenderPool khong nhuong nua.
void ContinuousView::publishMainVisibleReady()
{
    const bool ready = m_tv && m_tvDoc && m_tv->missingVisible() == 0;
    ThumbnailRenderPool::setMainVisibleReady(ready ? static_cast<const void*>(m_tvDoc) : nullptr, ready);
}

// DE 25/12 22h00 (m1): PageCache bo TRUOC, phien ban TileView doi SAU (applyPageRevision).
// Khong lay duoc khoa thi ca viec doi phien ban cung hen 20 ms: luong ve khong kip muon trang cu cho phien ban moi.
void ContinuousView::bumpPageRevision(int page, int step, const QVector<QRectF>& boundsPt)
{
    if (!m_tv || !m_tvDoc) return;
    const FPDF_DOCUMENT doc = m_tvDoc;
    QPointer<ContinuousView> self(this);
    if (page < 0) {
        m_revUndo.clear(); m_revRedo.clear(); publishMainVisibleReady();
        // CEO 30/12: khong dung PageCache (xem chu thich ben duoi).
        const int pages = qMin(m_pageCount, static_cast<int>(m_pageSizePt.size()));
        for (int p = 0; p < pages; ++p) applyPageRevision(doc, p, 3, {});
        return;
    }
    if (page >= m_pageCount || page >= m_pageSizePt.size()) return;
    tr::editphase::Scope bumpPhase("view-bump-revision",0,0,page,0);   // E6 2: tach thoi gian bo cache va doi phien ban
    // CEO 30/12: noi dung sua nam o ban sao cua module Edit (EditDocument::openCopy); FPDF_PAGE cua tai lieu goc trong
    // PageCache KHONG doi, o anh cua phien ban moi do m_editedDraw ve. Bo trang goc chi lam luong khac nap lai ca trang:
    // Starview tr.7 (2,28 trieu vat) dung giao dien 1,1 s de dong, giu khoa PDFium 8-9 s de nap ⇒ tha chuot cho 8,8 s.
    tr::editphase::Scope applyPhase("view-apply-revision",0,0,page,0);
    applyPageRevision(doc, page, step, boundsPt);
}

void ContinuousView::applyPageRevision(FPDF_DOCUMENT doc, int page, int step, const QVector<QRectF>& boundsPt)
{
    // Tai lieu/TileView da doi trong luc cho khoa ⇒ bo qua (khong dung phien ban cua tai lieu khac).
    if (!m_tv || m_tvDoc != doc || page < 0 || page >= m_pageCount || page >= m_pageSizePt.size()) return;
    const quint32 cur = m_tv->revision(page);
    // E6 (DE 29/12 muc 2): requestPoolThumbs chay pageFromTiles tren luong giao dien; xep lai qua vong su kien
    // de bước doi phien ban tra ve ngay. Cung luong, thu tu giu nguyen.
    auto requestThumbsLater = [this]() {
        QPointer<ContinuousView> self(this);
        QTimer::singleShot(0, this, [self]() { if (self) self->requestPoolThumbs(); });
    };
    m_tempText.remove(page);   // DE 20h15: Ctrl+Z/Redo ⇒ go lop chu tam cua trang do
    if (tileDiagOn() && (step == 1 || step == 2)) qDebug().noquote() << "[undo] applyRev step="<< step << "page=" << page << "cur=" << cur << "ms=" << QDateTime::currentMSecsSinceEpoch();
    if (step == 1 && !m_revUndo[page].isEmpty()) {
        const quint32 prev = m_revUndo[page].takeLast();
        m_revRedo[page].append(cur);
        m_tv->setRevision(page, prev);
        requestThumbsLater();
        return;
    }
    if (step == 2 && !m_revRedo[page].isEmpty()) {
        const quint32 next = m_revRedo[page].takeLast();
        m_revUndo[page].append(cur);
        m_tv->setRevision(page, next);
        requestThumbsLater();
        return;
    }
    // L3 m4: vung ban = hop cac khung cu+moi (removedBoundsPt, DA o toa do hien thi pt goc tren trai nen khong doi truc y),
    // noi 2 pt, kep vao trang. Khong co khung (hoac nhieu hon mot trang) ⇒ ca trang.
    const QRectF pageRect(QPointF(0, 0), m_pageSizePt[page]);
    QRectF dirty;
    bool any = false;
    for (const QRectF& b : boundsPt) {
        dirty = any ? dirty.united(b.normalized()) : b.normalized();
        any = true;
    }
    QRectF target = pageRect;
    if (any) {
        const QRectF padded = dirty.adjusted(-2, -2, 2, 2).intersected(pageRect);
        if (!padded.isEmpty()) target = padded;
    }
    tr::editphase::Scope bumpRevPhase("view-tv-bump-revision",0,0,page,0);   // E6 2: do TileView bumpRevision
    const quint32 nxt = m_tv->bumpRevision(page, target);
    bumpRevPhase.finish();
    tr::editphase::Scope reqPhase("view-request-pool-thumbs",0,0,page,0);   // E6 2
    requestThumbsLater();   // trang da sua (rev > 0) ⇒ TileView ve; kết quả tien trinh phu cu bi bo
    reqPhase.finish();
    qDebug().noquote() << "[tvrev]" << page << step << cur << nxt
                       << QString("%1,%2 %3x%4").arg(target.x()).arg(target.y()).arg(target.width()).arg(target.height());
    if (step == 0) {
        m_revUndo[page].append(cur);
        m_revRedo[page].clear();
    }
}

// Dong bo m_tv voi tai lieu dang gan: tai lieu moi => dung TileView moi voi setPages(kich thuoc trang);
// khong con tai lieu => huy. Huy TileView join luong ve truoc khi tai lieu cu dong.
void ContinuousView::setThumbWish(const QVector<int>& pages, int widthPx)
{
    m_thumbWishPages = pages;
    if (m_thumbWishW != widthPx) m_thumbDirect.clear();
    m_thumbWishW = widthPx;
    if (m_tv) { m_tv->setThumbs(pages, widthPx); restoreThumbsToTv(); }
}

// DE 27/12 (loi 6): nho anh thu nho rev 0 cua tep dang mo (doi tep ⇒ xoa, cung tep ⇒ giu).
void ContinuousView::rememberThumb(int page, int w, const QImage& img)
{
    if (!m_doc || img.isNull() || page < 0 || w <= 0) return;
    const QString path = m_doc->filePath();
    if (path.isEmpty()) return;
    if (path != m_thumbKeepPath || w != m_thumbKeepW) { m_thumbKeep.clear(); m_thumbKeepPath = path; m_thumbKeepW = w; }
    m_thumbKeep.insert(page, img);
}

// Sau khi TileView moi duoc gan thu nho (setThumbs), nap lai anh da nho cua cung tep/cung chieu rong.
void ContinuousView::restoreThumbsToTv()
{
    if (!m_tv || m_thumbKeep.isEmpty() || !m_doc) return;
    if (m_doc->filePath() != m_thumbKeepPath || m_thumbWishW != m_thumbKeepW) return;
    for (auto it = m_thumbKeep.constBegin(); it != m_thumbKeep.constEnd(); ++it)
        if (m_tv->revision(it.key()) == 0) m_tv->adoptThumb(it.key(), 0, it.value());
}

// DE 25/12 22h50: trang rev 0 trong cot thu nho xin tien trinh phu (hang chung, khong huy khi cuon/zoom).
// Trang rev > 0 tra lai TileView. Ket qua tien tien trinh phu chi nhan khi rev van bang 0 (xem thumbDone).
void ContinuousView::requestPoolThumbs()
{
    if (tileDiagOn())
        qDebug().noquote() << "[thumbpool-req] tv" << (m_tv != nullptr) << "pool" << (m_thumbPool != nullptr)
                           << "off" << m_thumbPoolOff << "wishW" << m_thumbWishW << "wishPages" << m_thumbWishPages.size();
    if (!m_tv || !m_thumbPool || m_thumbPoolOff || m_thumbWishW <= 0) return;
    // Thu tu: trang dang thay truoc, roi ke can (+-3) — ke can cung giao pool, khong de TileView ve.
    QVector<int> order;
    for (int p : m_thumbWishPages) if (!order.contains(p)) order.append(p);
    for (int p : m_thumbWishPages) for (int d = 1; d <= 3; ++d) {
        if (p - d >= 0 && !order.contains(p - d)) order.append(p - d);
        if (p + d < m_pageSizePt.size() && !order.contains(p + d)) order.append(p + d);
    }
    QVector<int> extOn, extOff;   // gom doi co ngoai, doi mot lan o cuoi (mot rebuild)
    for (int p : order) {
        if (p < 0 || p >= m_pageSizePt.size()) continue;
        if (m_tv->revision(p) != 0) { m_thumbDirect.remove(p); extOff.append(p); continue; }
        const QSizeF s = m_pageSizePt[p];
        if (s.width() <= 0.0 || s.height() <= 0.0) continue;
        const int h = qMax(1, qRound(m_thumbWishW * s.height() / s.width()));
        // Ghep tu o TileView cho net manh, nhat hon ve thang o co nho (CEO 26/12: bat Edit la anh trang nang nhat di) ⇒
        // chi dung TAM khi chua co anh ve thang; van xin tien trinh phu de thay the.
        QImage fromTiles;
        bool fromTilesOk=false;
        {
            tr::editphase::Scope tilesPhase("view-page-from-tiles",0,0,p,0);   // E6 2
            fromTilesOk = !m_thumbDirect.contains(p) && m_tv->pageFromTiles(p, m_thumbWishW, h, fromTiles);
        }
        if (fromTilesOk) emit thumbImageReady(p, std::move(fromTiles));
        extOn.append(p);
        {
            tr::editphase::Scope poolPhase("view-pool-request",0,0,p,0);   // E6 2
            m_thumbPool->request(p, m_thumbWishW, h, 0);
        }
    }
    if (!extOff.isEmpty()) m_tv->setThumbExternalMany(extOff, false);
    if (!extOn.isEmpty()) {
        tr::editphase::Scope extPhase("view-set-thumb-external",0,0,-1,0);   // E6 2
        m_tv->setThumbExternalMany(extOn, true);
    }
}

void ContinuousView::syncTileView()
{
    if (!tileViewFlagOn()) return;
    FPDF_DOCUMENT raw = (m_doc && m_doc->isOpen()) ? m_doc->raw() : nullptr;
    if (!m_tv || !raw || m_tvDoc != raw || m_tvDocSerial != m_docSerial) {
        m_tv.reset();
        ++m_tvGen;   // DE 27/12 (loi 10): huy TileView cu ⇒ tin hieu xep hang cua no bi bo
        m_tvDoc = nullptr;
        m_revUndo.clear(); m_revRedo.clear(); publishMainVisibleReady();
        if (!raw) return;
        const QVector<QSizeF> sizes = m_pageSizePt;
        // DE 25/12 22h12: serial tra tren UI thread (luc tao TileView); lambda ve chi chup gia tri, khong chup this.
        const quint64 editedSerial = m_editedSerialOf ? m_editedSerialOf(m_doc) : 0;
        auto editedDraw = m_editedDraw;
        auto ovFlags = m_ovFlags;   // DE 26/12 13h32 (3): co overlay theo trang, doc luc ve o
        auto tv = std::make_unique<tr::ui::TileView>(
            [raw, sizes, editedSerial, editedDraw, ovFlags](int pg, double s, QRect px, const tr::ui::TileView::Cancelled& stop) -> QImage {
                if (pg < 0 || pg >= sizes.size()) return {};
                if (editedSerial && editedDraw) {
                    // Cung kich thuoc trang o pixel nhu renderTilePdfium (qRound(pt * scale)).
                    const QSize full(qMax(1, qRound(sizes[pg].width() * s)), qMax(1, qRound(sizes[pg].height() * s)));
                    bool edBusy = false;   // BAN cua phien sua: tra qua tham so, khong qua co toan cuc
                    QImage img = editedDraw(editedSerial, pg, full, px, stop, &edBusy);
                    if (!img.isNull()) {
                        // renderRegion cat theo mep trang: o mep nho hon 512 px. Ep ve dung khung o (nen trang) de khong lech.
                        if (img.size() == px.size()) return img;
                        QImage out(px.size(), QImage::Format_RGB32);
                        out.fill(Qt::white);
                        QPainter q(&out);
                        q.drawImage(0, 0, img);
                        return out;
                    }
                    // Huy giua chung: tra rong. Roi ve tep goc luc nay se luu nhan NOI DUNG CU vao revision moi.
                    if (stop && stop()) return {};
                    // DE 26/12 11h20 (1): BAN (khong xin duoc khoa) thi khong ve tep goc trong app; TileView se xep lai.
                    if (edBusy) return {};
                }
                return tr::core::renderTilePdfium(raw, pg, s, px, sizes[pg], stop, ovFlags->get(pg));
            });
        tv->setPages(sizes);
        tv->setHeavyFn([this](int pg) { return m_renderer && m_renderer->pageIsHeavy(pg); });
        // DE 27/12 (loi 10): moi TileView mang mot the he; ket qua cua the he cu bi bo.
        const quint64 tvGen = ++m_tvGen;
        // TileView::updated(page, px): px rong = ca trang. Doi ra toa do viewport va chi cap nhat vung do.
        connect(tv.get(), &tr::ui::TileView::updated, this, [this](int page, QRect px) {
            publishMainVisibleReady();
            if (page < 0 || page >= m_pageCount) return;
            const QRect local = px.isEmpty() ? QRect(0, 0, pageW(page), pageH(page)) : px;
            viewport()->update(local.translated(pageLeftX(page) - horizontalScrollBar()->value(),
                                                pageTopY(page) - verticalScrollBar()->value()));
        });
        connect(tv.get(), &tr::ui::TileView::visibleReady, this, [this]() { publishMainVisibleReady(); emit tilesVisibleReady(); });
        connect(tv.get(), &tr::ui::TileView::thumbReady, this, [this, tvGen](int page, quint32 rev, QImage img) {
            // DE 27/12 (loi 10): anh nho cua TileView tai lieu cu (the he khac) KHONG duoc gui len cot thu nho.
            if (tvGen != m_tvGen) return;
            if (rev == 0) rememberThumb(page, m_thumbWishW, img);
            emit thumbImageReady(page, std::move(img));
        });
        m_tv = std::move(tv);
        m_revUndo.clear(); m_revRedo.clear(); publishMainVisibleReady();
        m_tvDoc = raw;
        m_tvDocSerial = m_docSerial;
        // Tai lieu co mat khau: khong dua mat khau vao cmdline cua tien trinh phu ⇒ TileView lo (muc 4).
        m_thumbPool.reset();
        m_thumbDirect.clear();
        m_thumbPoolOff = true;
        if (m_renderer) m_renderer->setCountByPool(false);
        if (m_doc && !m_doc->filePath().isEmpty() && m_doc->password() == nullptr) {
            m_thumbPool = std::make_unique<tr::core::ThumbWorkerPool>(m_doc->filePath());
            m_thumbPoolOff = false;
            const quint64 gen = ++m_thumbPoolGen;
            connect(m_thumbPool.get(), &tr::core::ThumbWorkerPool::thumbDone, this,
                    [this, gen](int page, quint32 rev, QImage img) {
                        // DE 27/12 (muc 2): ket qua cua tep cu (the he khac) bo ngay.
                        if (gen != m_thumbPoolGen) return;
                        // Tre khi rev > 0 (da sua): bo. Dung rev 0 thi phat cho cot thu nho.
                        if (!m_tv || m_tv->revision(page) != rev) return;
                        if (rev == 0) { m_thumbDirect.insert(page); rememberThumb(page, m_thumbWishW, img); }
                        m_tv->adoptThumb(page, rev, img);   // DE 27/12 (loi 6): nen cho o trong cua TileView
                        emit thumbImageReady(page, std::move(img));
                    });
            connect(m_thumbPool.get(), &tr::core::ThumbWorkerPool::thumbFailed, this,
                    [this](int page, quint32) {
                        // Chua tung co anh nao (vd mat khau: tien trinh phu khong mo duoc tep) ⇒ tat pool cho tai lieu.
                        // Da tung co anh: chi mot viec loi (vd watchdog) ⇒ chi trang do lui ve TileView.
                        if (!m_thumbPool || !m_thumbPool->hasWorked()) m_thumbPoolOff = true;
                        if (m_thumbPoolOff && m_tv) m_tv->setPoolOn(false);   // A2: pool tat ⇒ o TileView ve tai luong ve
                        if (m_thumbPoolOff && m_renderer) m_renderer->setCountByPool(false);
                        if (!m_tv) return;
                        if (m_thumbPoolOff) for (int p = 0; p < m_pageSizePt.size(); ++p) m_tv->setThumbExternal(p, false);
                        else m_tv->setThumbExternal(page, false);
                        m_tv->setThumbs(m_thumbWishPages, m_thumbWishW);
                    });
            // A2: o trang rev 0 cua TileView xin qua nhom tien trinh phu (cung hang voi thu nho).
            // Trang uu tien = trang giua man hinh, KHONG phai trang cua o (o ve san cua trang ke lam tien trinh ghim bo trang nang).
            connect(m_tv.get(), &tr::ui::TileView::poolTileRequest, this,
                    [this](quint64 token, int page, int scaleK, QRect px, bool vis) {
                        if (m_thumbPool && !m_thumbPoolOff) { m_thumbPool->setFocusPage(pageAtCenter()); m_thumbPool->requestTile(page, scaleK, px, token, vis); }
                        else if (m_tv) m_tv->onPoolTileFailed(token);
                    });
            // A3: o khong con nhin thay: pool bo neu con trong hang doi; dang ve thi de xong.
            connect(m_tv.get(), &tr::ui::TileView::poolTileCancel, this,
                    [this](quint64 token) {
                        if (m_thumbPool && m_tv && m_thumbPool->cancelTile(token)) m_tv->onPoolTileDropped(token);
                    });
            connect(m_thumbPool.get(), &tr::core::ThumbWorkerPool::tileDone, this,
                    [this, gen](quint64 token, QImage img, int page, int heavy) {
                        // DE 06h20: so object tu tien trinh phu ⇒ bên chính biết trang nặng/nhẹ, không cần PageCache::acquire.
                        if (heavy >= 0 && gen == m_thumbPoolGen && m_renderer) {
                            // DE 30/12 06h20: lan dau biet so ⇒ bao ensureForeignAnnotLayer phan loai lai (cung duong render).
                            const bool first = !m_renderer->pageObjectCountKnown(page);
                            m_renderer->setPageObjectCount(page, heavy);
                            if (first) emit m_renderer->objectCountReady(page, heavy);
                        }
                        // Chi de thu (sua_som_khong_trang_exe.py): gia lap may nang, anh tu tien trinh phu ve muon.
                        static const int kLate = qEnvironmentVariableIntValue("TR_TEST_POOL_DELAY_MS");
                        if (kLate > 0) { QTimer::singleShot(kLate, this, [this, gen, token, img] { if (gen == m_thumbPoolGen && m_tv) m_tv->onPoolTile(token, img); }); return; }
                        if (gen == m_thumbPoolGen && m_tv) m_tv->onPoolTile(token, std::move(img)); });
            connect(m_thumbPool.get(), &tr::core::ThumbWorkerPool::tileFailed, this,
                    [this, gen](quint64 token) { if (gen == m_thumbPoolGen && m_tv) m_tv->onPoolTileFailed(token); });
            // Trang da sua co rev > 0 (TileView.run chi giao rev 0 cho pool). editedSerial la ma tab, khong phai co-sua.
            m_tv->setPoolOn(!m_thumbPoolOff);
            if (m_renderer) m_renderer->setCountByPool(!m_thumbPoolOff);
            // DE 26/12 (muc 2): mo tep ⇒ nap truoc trang dang o giua man hinh.
            m_thumbPool->setFocusPage(pageAtCenter());
        }
        // DE 27/12 (loi 6, tvhole mo tep): panel chua gui wish ngay luc mo tep ⇒ mac dinh 124 px va trang dang giua man hinh,
        // de pool xin thu nho TRUOC lan ve dau (khong de o trong ~300 ms). Panel gui wish that sau thi ghi de.
        if (m_thumbWishW <= 0) m_thumbWishW = 124;
        if (m_thumbWishPages.isEmpty()) m_thumbWishPages = QVector<int>{pageAtCenter()};
        // Xin tien trinh phu TRUOC khi TileView nhan danh sach thu nho: trang da giao pool se khong bi TileView ve chong.
        if (m_thumbWishW > 0) requestPoolThumbs();
        if (m_thumbWishW > 0) m_tv->setThumbs(m_thumbWishPages, m_thumbWishW);   // trang khong giao pool (vd tat pool) van co duong TileView
        restoreThumbsToTv();
    }

    // Toa do: pageTopY/pageLeftX/pageW/pageH la px logic (zoom m_zoom). TileView lam viec o px may:
    // scale = zoom*dpr, moi QRect nhan dpr (paint chia lai dpr).
    const double dpr = devicePixelRatioF();
    const int top = verticalScrollBar()->value();
    const int bot = top + viewport()->height();
    const int left = horizontalScrollBar()->value();
    const int right = left + viewport()->width();
    const int vh = viewport()->height();
    const int dirNow = (top > m_tvLastY) ? 1 : (top < m_tvLastY ? -1 : 0);
    m_tvLastY = top;

    // Vung trang i tu y0..y1 (logic) giao voi vung nhin theo CA CHIEU NGANG, tra px may.
    const auto areaOf = [&](int i, int y0, int y1) -> QRect {
        const int pl = pageLeftX(i);
        const int x0 = qMax(0, left - pl), x1 = qMin(pageW(i), right - pl);
        if (x1 <= x0 || y1 <= y0) return {};
        return QRectF(x0 * dpr, y0 * dpr, (x1 - x0) * dpr, (y1 - y0) * dpr).toAlignedRect();
    };

    QVector<tr::ui::TileView::Area> visible, ahead;
    int first = -1, last = -1;
    for (int i = 0; i < m_pageCount; ++i) {
        const int pt = pageTopY(i), ph = pageH(i);
        if (pt + ph <= top || pt >= bot) continue;
        const QRect r = areaOf(i, qMax(0, top - pt), qMin(ph, bot - pt));
        if (r.isEmpty()) continue;
        visible.push_back({i, r});
        if (first < 0) first = i;
        last = i;
    }
    // Trang ke (+-1) chi lay PHAN SE THAY DAU TIEN, cao 1 vung nhin: dau trang sau khi cuon xuong,
    // cuoi trang truoc khi cuon len; dung yen => ca hai phia.
    if ((dirNow >= 0) && last >= 0 && last + 1 < m_pageCount) {
        const QRect r = areaOf(last + 1, 0, qMin(pageH(last + 1), vh));
        if (!r.isEmpty()) ahead.push_back({last + 1, r});
    }
    if ((dirNow <= 0) && first - 1 >= 0) {
        const int ph = pageH(first - 1);
        const QRect r = areaOf(first - 1, qMax(0, ph - vh), ph);
        if (!r.isEmpty()) ahead.push_back({first - 1, r});
    }
    m_tv->setViewportPx(QSize(qRound(viewport()->width() * dpr), qRound(vh * dpr)));   // DE 01h38 muc 1: vua trang/be ngang
    m_tv->setView(m_zoom * dpr, visible, ahead, dirNow);
}


void ContinuousView::setVectorCacheKey(const QString& keyPath, quint64 keyHash)
{
    if (keyPath.isEmpty()) {
        // Lenh XOA tu MainWindow (dong het tab) — duong rong khong bao gio la key hop le.
        m_vecKeyPath.clear();
        m_vecKeyHash = 0;
        m_vecKeyDoc = nullptr;
        return;
    }
    // Giu cho key lon xon tu async init: MainWindow goi setVectorCacheKey voi
    // t->pdfHash TRUOC khi initWatcher tinh xong (hash bang 0). Key 0 = nokey =
    // chan ca duong nap cache .torvec. Bo qua de giu key da dan xuat tu setDocument.
    if (keyHash == 0) return;
    m_vecKeyPath = keyPath;
    m_vecKeyHash = keyHash;
}

void ContinuousView::updateVecCacheKeyFromDoc(PdfDocument* doc)
{
    // Chot bao mat: doc DOI thi key cu (file A) phai bo, khong duoc nap cache cua
    // file A cho trang cua file B.
    if (m_vecKeyDoc != doc) {
        m_vecKeyPath.clear();
        m_vecKeyHash = 0;
        m_vecKeyDoc = doc;
    }
    if (!doc || !doc->isOpen()) return;
    if (!m_vecKeyPath.isEmpty() && m_vecKeyHash != 0) return;   // da co key hop le
    const QString fp = doc->filePath();
    if (fp.isEmpty()) return;
    // Self-derive: giong fallback cua MainWindow::buildVectorLayer (pdfHash ? pdfHash
    // : TileCacheFile::hashFile). Từ LƯỢT 31 hash đọc 64KB đầu+cuối + 8 khối 4KB rải
    // giữa file + stat mtime (~192 KB, vẫn rẻ ~vài ms), chỉ goi khi thieu key.
    m_vecKeyPath = fp;
    m_vecKeyHash = (quint64)TileCacheFile::hashFile(fp);
}

void ContinuousView::setPageLowRes(int pageIndex, const QImage& img)
{
    if (img.isNull() || pageIndex < 0) return;
    if (tr::editphase::enabled()) tr::editphase::mark("cont-setpagelowres",0,0,pageIndex,m_pageLowRes.contains(pageIndex)?1:0);
    // 2026-09-20: anh nen ve SAU ⇒ `daCoGiDeNhin` doi tu false sang true. Dau cu trong
    // m_vecTriedNoCache se chan khong cho xep lich lai ⇒ phai xoa. setPageLowRes() duoc
    // goi o MOI duong co anh (raster day du lan thumbnail tu MainWindow), nen day la chot chung.
    m_vecTriedNoCache.remove(pageIndex);
    QImage lowres = (img.width() >= img.height())
        ? downscaleToWidth(img, qMin(320, img.width()))
        : downscaleToHeight(img, qMin(320, img.height()));
    m_pageLowRes.insert(pageIndex, QPixmap::fromImage(lowres));
    m_pageLowResStale.remove(pageIndex);   // DE 24/12 14h45: thumbnail moi da ghi ⇒ go dau het han
}

// Dem mau luoi 96x64 khac trang (do "muc" cua anh, khong phu thuoc do phan giai nhieu). 0 neu khong phai anh 32 bit.
static int inkSample(const QImage& img)
{
    if (img.isNull() || img.depth() != 32) return 0;
    int n = 0;
    for (int y = 0; y < 64; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y * img.height() / 64));
        for (int x = 0; x < 96; ++x)
            if ((row[x * img.width() / 96] & 0xFFFFFF) != 0xFFFFFF) ++n;
    }
    return n;
}

void ContinuousView::setCachedPagePreview(int pageIndex, const QImage& img)
{
    if (img.isNull() || pageIndex < 0 || pageIndex >= m_pageCount) return;
    if (m_pageImages.contains(pageIndex) || m_pageLowRes.contains(pageIndex)) return;   // da co hinh that/thumbnail: khong de len
    m_pagePreview.insert(pageIndex, QPixmap::fromImage(img));
    m_pagePreviewInk.insert(pageIndex, inkSample(img));
    qDebug().noquote() << "[preview] cache page=" << pageIndex << "w=" << img.width();
    if (pageVisible(pageIndex)) viewport()->update();
}

void ContinuousView::setPagePartialPreview(int pageIndex, const QImage& img)
{
    if (img.isNull() || img.depth() != 32 || pageIndex < 0 || pageIndex >= m_pageCount) return;
    if (m_pageImages.contains(pageIndex) || m_pageLowRes.contains(pageIndex)) {   // da co gi do de nhin
        // B1b (DE 25/12): ghi nhan ban do DO bi chan de bang chung (rate-limit 1 dong/trang, TR_B1B_LOG=1 moi in).
        static const bool logOn = qEnvironmentVariableIsSet("TR_B1B_LOG");
        static QSet<int> sLogged;
        if (logOn && !sLogged.contains(pageIndex)) {
            if (sLogged.size() > 256) sLogged.clear();
            sLogged.insert(pageIndex);
            qDebug().noquote() << "[b1b] chan ban do dang de len lop da co hinh page=" << pageIndex
                               << "full=" << m_pageImages.contains(pageIndex)
                               << "tho=" << m_pageLowRes.contains(pageIndex);
        }
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_pagePreviewMs.value(pageIndex, 0) < 400) return;   // toi da ~2 ban/giay: tu nho + tao pixmap tren UI
    // Ban do dang ban dau con trang tron (chua ve duoc net nao) ⇒ de nguyen "Loading..." (trang trang
    // khong co chu bao la te hon). Lay mau luoi thua, can >= 3 diem khac trang.
    const int nonWhite = inkSample(img);
    if (nonWhite < 3) return;
    // 1.6: da co anh tam / anh cache that cua trang nay ⇒ chi doi khi ban do dang da co muc >= 60% (net mong o do phan giai cao
    // ra it diem hon): tranh chuyen tu mot ban ve day du sang cac cham thua roi lap lai ve tu dau.
    if (m_pagePreviewInk.value(pageIndex, 0) > 0 && nonWhite * 10 < m_pagePreviewInk.value(pageIndex) * 6) return;
    m_pagePreviewInk.insert(pageIndex, nonWhite);
    m_pagePreviewMs.insert(pageIndex, now);
    const QImage prevImg = img.format() == QImage::Format_ARGB32 || img.format() == QImage::Format_ARGB32_Premultiplied
                             || img.format() == QImage::Format_RGB32
        ? ((img.width() >= img.height()) ? img.scaledToWidth(qMin(1024, img.width()), Qt::FastTransformation)
                                         : img.scaledToHeight(qMin(1024, img.height()), Qt::FastTransformation))
        : img;
    m_pagePreview.insert(pageIndex, QPixmap::fromImage(prevImg));
    qDebug().noquote() << "[preview] ban ve do dang page=" << pageIndex << "w=" << prevImg.width();
    if (pageVisible(pageIndex)) viewport()->update();
}

// 🔴 LƯỢT 36 (mục 2) — handler continuousPageReady gom về một chỗ, VIỆC NẶNG xuống nền.
// Đo r36 guilock m1 (bước I, zoom 200% trang quái vật): UI đứng hình 2 326 ms trong cửa sổ
// zoomsharp; chuỗi đồng bộ cacheProbe→emit→`img.scaledToWidth(4000→1100)` + lowres +
// QPixmap::fromImage chạy trên UI MỌI ảnh tới (kể cả phát trực tiếp từ requestFromCacheOnly
// ForContinuous). UI giờ chỉ làm bookkeeping; ảnh quá cỡ thì pool thu nhỏ, về tới nơi kiểm
// generation (ảnh mới hơn đã tới ⇒ bỏ bản cũ, không ghi đè).
// DE 18/12 (mục 1, việc kế "giữ mức zoom"): nhớ các kết quả THU NHỎ trang lớn (ảnh chính + lowres) theo
// (tài liệu, trang, cacheKey ảnh nguồn, chiều rộng đích). Zoom ra/vào lại đúng mức đã tính ⇒ bỏ qua
// lần thu nhỏ ~100–140 ms từ ảnh nguồn 3000+ px. Giới hạn tổng 64 MB (LRU). TR_DOWNSCALE_MEMO=0 tắt.
namespace {
struct DownscaleMemo {
    struct Entry { quint64 docGen; int page; qint64 srcKey; int w; QPair<QImage,QImage> out; qint64 bytes; };
    static constexpr qint64 kMaxBytes = 64LL * 1024 * 1024;
    QMutex mu;
    QList<Entry> items;   // cuoi = moi nhat
    qint64 total = 0;

    // DE 20/12 (đuôi zoom-out): ảnh thu nhỏ đã nhớ RỘNG HƠN w nhưng nhỏ nhất ⇒ nguồn rẻ cho w.
    bool getWiderSource(quint64 docGen, int page, qint64 key, int w, QImage& src) {
        QMutexLocker lk(&mu);
        int best = -1;
        for (int i = 0; i < items.size(); ++i) {
            const Entry& e = items.at(i);
            if (e.docGen == docGen && e.page == page && e.srcKey == key && e.w > w
                && (best < 0 || e.w < items.at(best).w))
                best = i;
        }
        if (best < 0) return false;
        src = items.at(best).out.first;
        return !src.isNull();
    }
    bool get(quint64 docGen, int page, qint64 key, int w, QPair<QImage,QImage>& out) {
        QMutexLocker lk(&mu);
        for (int i = items.size() - 1; i >= 0; --i) {
            const Entry& e = items.at(i);
            if (e.docGen == docGen && e.page == page && e.srcKey == key && e.w == w) {
                out = e.out;
                Entry moved = e;
                items.removeAt(i);
                items.append(moved);
                return true;
            }
        }
        return false;
    }
    void put(quint64 docGen, int page, qint64 key, int w, const QPair<QImage,QImage>& out) {
        QMutexLocker lk(&mu);
        const qint64 bytes = out.first.sizeInBytes() + out.second.sizeInBytes();
        if (bytes <= 0 || bytes > kMaxBytes) return;
        for (int i = 0; i < items.size();) {
            const Entry& e = items.at(i);
            if (e.docGen == docGen && e.page == page && e.srcKey == key && e.w == w) {
                total -= e.bytes;
                items.removeAt(i);
            } else {
                ++i;
            }
        }
        items.append(Entry{docGen, page, key, w, out, bytes});
        total += bytes;
        while (total > kMaxBytes && !items.isEmpty()) {
            total -= items.first().bytes;
            items.removeFirst();
        }
    }
};
DownscaleMemo& downscaleMemo() { static DownscaleMemo m; return m; }
bool downscaleMemoEnabled() {
    static const bool on = !(qEnvironmentVariableIsSet("TR_DOWNSCALE_MEMO")
                             && qEnvironmentVariable("TR_DOWNSCALE_MEMO") == QStringLiteral("0"));
    return on;
}
}

void ContinuousView::acceptContinuousImage(int idx, QImage img, double renderedScale, quint64 contentHash, quint64 annotRev)
{
    m_cacheProbed.remove(idx);
    m_pendingRenderScale.remove(idx);
    if (img.isNull()) {
        qDebug() << "[perf] cont SKIP continuousPageReady idx=" << idx << "reason=nullImage";
        return;
    }
    if (idx < 0 || idx >= m_pageCount) {
        qDebug() << "[perf] cont SKIP continuousPageReady idx=" << idx << "reason=outOfRange count=" << m_pageCount;
        return;
    }
    if (idx == 0) trstartup::mark("page-zero-raster-received");
    if (!pageVisible(idx)) {
        m_continuousRequested.remove(idx);
        setPageLowRes(idx, img);
        return;
    }
    // Accept any image — even zoom-mismatched — as a temporary placeholder.
    // The settle timer will request a zoom-matched render if needed.
    const double needW = pageSizePt(idx).width() * m_zoom * devicePixelRatioF();
    const bool phaiNho = needW > 1.0 && img.width() > needW * 1.5;
    // 🔴 UX31-04 (Sol31, 3FL nhập trang 1→5: cacheProbe NEIGHBOR 313 ms): ảnh ARGB32 ~43 MB đổi
    // premultiplied + thu lowres chạy đồng bộ trên UI cho trang LÁNG GIỀNG. Láng giềng hoặc ảnh >4 Mpx
    // ⇒ đi đường nền như phaiNho (UI chỉ gán pixmap đã premultiplied sẵn).
    // shortcut: trang láng giềng đang hiện sẽ thấy lowres/ảnh tạm ~vài chục ms trước khi ảnh nét về.
    const bool nang = !phaiNho && (idx != m_primaryPage || qint64(img.width()) * img.height() > 4000000);
    const int outputWidth = phaiNho ? int(needW) : img.width();
    const auto pending = m_contConversions.constFind(idx);
    if (pending != m_contConversions.cend()
        && pending->imageKey == img.cacheKey() && pending->outputWidth == outputWidth
        && pending->renderedScale == renderedScale && pending->docGen == m_contDocGen
        && pending->storeGen == m_contStoreGen.value(idx, 0)) {
        // A retry/cache hit must not invalidate the identical conversion that is
        // about to install this page. New pixels, target size or document still win.
        qDebug() << "[perf] cont REUSE conversion idx=" << idx << "imgW=" << img.width();
        return;
    }
    m_vecTriedNoCache.remove(idx);   // 2026-09-20: anh day du ve ⇒ xoa dau (xem setPageLowRes)
    m_thumbRequested.remove(idx);    // BAC 2: da co raster, khong can thumbnail nua
    // ⚠️ KHONG dat nhan vao m_pageImageZoom o day neu anh con do lai nen: settle timer
    // doc no de quyet "alreadyFullQuality" — nhan som = anh 357px mang nhan 4000px
    // ⇒ bo ve lai ⇒ KET MO (chinh cai bẫy 31b). Nhan chi ghi khi ANH THAT da nam trong store.
    if (!phaiNho && !nang) m_pageImageZoom[idx] = renderedScale;
    // DE 24/12 14h45 (WD_B): nho tỉ lệ vẽ mở đầu (nguồn lớn) để vá sau sửa/Undo vẽ đúng tỉ lệ đó.
    m_pageSrcScale[idx] = qMakePair(renderedScale, m_zoom);
    // DE 24/12 12h35: nho tỉ lệ vẽ LON (da thu nho mượt) de lan xin lai sau sua/Undo di cung duong.
    if (phaiNho) m_contBigScale[idx] = qMakePair(renderedScale / qMax(devicePixelRatioF(), 1e-9), m_zoom);
    qDebug() << "[perf] cont ACCEPT continuousPageReady idx=" << idx
             << "imgW=" << img.width() << "renderedScale=" << renderedScale
             << (phaiNho ? "nhoNen=background" : nang ? "nang=background" : "");
    { static const bool dump = qEnvironmentVariableIsSet("TORREADER_DUMP");
      if (dump) {
          const QString fn = QString("contview_dump_p%1.png").arg(idx);
          img.save(fn);
          qDebug() << "[dump] saved" << fn << "w=" << img.width() << "h=" << img.height();
      } }
    m_continuousRequested.remove(idx);
    // U2 (flicker CR9 Windows: anh tam -> TRANG TRANG ~280 ms -> anh net): anh se thu nho o nen thi GIU anh tam
    // toi khi ban thu nho ve (lambda duoi go no), khong go ngay roi de trang trang trong luc cho.
    if (!phaiNho && !nang) { m_pagePreview.remove(idx); m_pagePreviewMs.remove(idx); m_pagePreviewInk.remove(idx); }
    syncUrgentPrimary();   // L18: trang nay da co anh => tha cho thumbnail
    needAnnotVisuals(idx); // noi dung da san — lay lop bu neu bi DEFER lan 1
    if (idx == m_primaryPage) {
        m_contSettleTimer->stop();
        requestNeighborPages();
    }
    const quint64 gen = ++m_contStoreGen[idx];
    const quint64 docGen = m_contDocGen;   // LƯỢT 37: dinh danh tai lieu luc phat hanh thu nhỏ
    m_contConversions.remove(idx);
    if (!phaiNho && !nang) {
        m_pageImages[idx] = QPixmap::fromImage(img);
        m_tempText.remove(idx);   // DE 12h05 muc 3: anh that da ve ⇒ go lop chu tam
        m_pageImageStale.remove(idx);   // DE 24/12 11h15: anh trang moi ve ⇒ khong con cu
        m_pageImageViewZoom[idx] = m_zoom;
        m_pageImageContentHash[idx] = contentHash;
        m_pageImageAnnotRev[idx] = annotRev;
        // DE 24/12 18h50: anh trang nay DU DIEM ⇒ lop net 0,39x cu (cai khi anh trang con nho) phai go, neu khong
        // no de len anh trang va lam net dam (probe D: sharpRegion 0,0 934x659 van con sau khi anh lon ve).
        // DE 25/12 17h40 (N1): chi go lop net khi no KHONG con dung (m_zoom/dpr/phien ban). Go xong ma trang
        // dang nhin thi hen ve lai ngay, khong cho nhu truoc (khung mau cu het han "mat net").
        if (m_sharpPage == idx && !sharpCurrentFor(idx)) {
            m_sharpPage = -1;
            m_sharpTemp = false; m_sharpPixmap = {};
            if (pageVisible(idx) && m_primaryPage == idx) m_sharpTimer->start();
        }
        setPageLowRes(idx, img);
        if (idx == 0) trstartup::mark("page-zero-raster-installed");
        if (pageVisible(idx))
            viewport()->update();
        return;
    }
    // Co thang ve DUNG co man hinh: chi con MOT lan lay mau (SUA 2026-09-01 giu nguyen
    // chat luong), nhung GIU NGUOI lam — QtConcurrent, khong phai UI.
    auto* w = new QFutureWatcher<QPair<QImage,QImage>>(this);
    const auto progress = std::make_shared<ContinuousConversionProgress>();
    progress->page = idx;
    progress->sourceWidth = img.width();
    progress->sourceHeight = img.height();
    progress->outputWidth = outputWidth;
    progress->docGen = docGen;
    progress->storeGen = gen;
    progress->elapsed.start();
    // DE 22/12 (muc 2): job cu cung trang da bi gen moi thay the ⇒ danh dau, worker queued se bo qua
    // (pool 1 luong: job thu nho cu chay truoc lam tre ca vung net 1–5 s; ket qua cu van bi bo o luong xong).
    for (const auto& old : m_contConversionJobs)
        if (old->page == idx) old->superseded.store(true, std::memory_order_relaxed);
    m_contConversionJobs.append(progress);
    m_contConversions.insert(idx, {img.cacheKey(), outputWidth, renderedScale, docGen, gen});
    ++m_contDownscaleInFlight;   // LƯỢT 37 bước O: probe biết có thu nhỏ đang bay để đổi tab ĐÚNG LÚC
    const double viewZoom = m_zoom;
    connect(w, &QFutureWatcher<QPair<QImage,QImage>>::finished, this, [this, w, idx, gen, docGen, renderedScale, viewZoom, contentHash, annotRev, progress] {
        const QPair<QImage,QImage> res = w->result();
        w->deleteLater();
        --m_contDownscaleInFlight;
        m_contConversionJobs.removeAll(progress);
        const auto pending = m_contConversions.find(idx);
        if (pending != m_contConversions.end()
            && pending->docGen == docGen && pending->storeGen == gen)
            m_contConversions.erase(pending);
        // LƯỢT 37 (reviewer lỗi 1): bỏ bản cũ nếu TÀI LIỆU đã đổi (docGen) HOẶC ảnh mới hơn cùng
        // trang đã về (gen). Trước đây chỉ chặn gen ⇒ đổi tab/đóng tab giữa chừng ghi ảnh tài liệu
        // CŨ vào kho tài liệu MỚI + dán nhãn zoom giả ⇒ trang sai vĩnh viễn (settle không vẽ lại).
        if (m_contDocGen != docGen || m_contStoreGen.value(idx, 0) != gen || !pageVisible(idx)) {
            ++m_contStaleDrops;
            return;
        }
        // DE 25/12 16h27 (luat chung): anh co chi la anh tam. Neu anh dang giu da dung ti le hien thi
        // (viewZoom) va cung phien ban noi dung/chu thich thi KHONG thay bang ban co.
        const bool giuAnhDungTiLe = m_pageImages.contains(idx) && !m_pageImages.value(idx).isNull()
            && contentHash != 0 && m_pageImageViewZoom.value(idx, -1.0) == viewZoom
            && m_pageImageContentHash.value(idx, 0) == contentHash
            && m_pageImageAnnotRev.value(idx, 0) == annotRev;
        // DE 25/12 (muc 2): trang dang nhin co anh lot dang hien ma CHUA co lop net dung m_zoom ⇒ giu anh dang
        // hien (da dung noi dung) va xin net truoc; net ve roi moi thay anh lot. Khong de nhip nhat.
        const bool giuAnhCho = !res.first.isNull() && !giuAnhDungTiLe && pageVisible(idx) && m_primaryPage == idx
            && m_pageImages.contains(idx) && !m_pageImages.value(idx).isNull() && !sharpCurrentFor(idx);
        if (giuAnhCho) {
            qDebug().noquote() << "[cont] downscale-giu page=" << idx << "(cho lop net dung m_zoom truoc khi thay anh lot)";
            m_sharpTimer->start();
        } else if (!res.first.isNull() && !giuAnhDungTiLe) {
            m_pageImages[idx] = QPixmap::fromImage(res.first);
            m_tempText.remove(idx);   // DE 12h05 muc 3: anh that da ve ⇒ go lop chu tam
            m_pageImageStale.remove(idx);   // DE 24/12 11h15: anh trang moi ve ⇒ khong con cu
            const auto size = pageSizePt(idx);
            m_pageImageZoom[idx] = size.width() > 0 && size.height() > 0
                ? qMin(renderedScale, qMin(res.first.width() / size.width(),
                                          res.first.height() / size.height()))
                : renderedScale;
            m_pageImageViewZoom[idx] = viewZoom;
            m_pageImageContentHash[idx] = contentHash;
            m_pageImageAnnotRev[idx] = annotRev;
            // DE 24/12 18h50: anh nguon lon da thu nho xong ⇒ lop net cu cua trang go (xem nhanh tren).
            // DE 25/12 16h27: KHONG xoa lop net da ve dung m_zoom (cung phien ban): anh co chi la anh tam.
            if (m_sharpPage == idx && (qAbs(m_sharpScale - m_zoom) >= 1e-9 || m_sharpPixmap.isNull())) {
                m_sharpPage = -1;
                m_sharpTemp = false; m_sharpPixmap = {};
            }
            // The view owns its display pixels; release the oversized source bitmap.
            // DE 09h00+: TRONG LUC ZOOM (chua net) giu anh nguon: bo di ⇒ nấc zoom ke tiep phai VE LAI trang
            // tu PDFium (~240 ms, giu khoa PDFium) truoc khi thu nho lai (log: render 0.978 roi downscale).
            // T7 (DE 18/12): chi bo anh nguon KHI tong cache vuot ngan sach (truoc: luon bo ⇒ ve lai khi cuon nguoc).
            if (m_renderer && !s_zoomPending && PdfRenderer::cacheOverBudget()) m_renderer->releasePageImage(idx);
        }
        if (!res.second.isNull())
            m_pageLowRes.insert(idx, QPixmap::fromImage(res.second));
        m_pagePreview.remove(idx); m_pagePreviewMs.remove(idx); m_pagePreviewInk.remove(idx);
        // DE 09h00+: thoi gian chuyen doi nen (tu luc xep viec toi khi xong) de tach khoi do (a).
        // DE 22/12 (muc 2): tach thoi gian CHO trong hang doi pool va THOI GIAN TINH de biet nut that.
        const qint64 tStart = progress->workerStartedMs.load(std::memory_order_acquire);
        const qint64 tEnd = progress->workerFinishedMs.load(std::memory_order_acquire);
        qDebug().noquote() << "[cont] downscale-xong page=" << idx
                           << "to=" << res.first.width() << "ms=" << progress->elapsed.elapsed()
                           << "queueMs=" << tStart << "computeMs=" << (tEnd >= 0 && tStart >= 0 ? tEnd - tStart : -1);
        if (idx == 0 && !res.first.isNull()) trstartup::mark("page-zero-raster-installed");
        if (!pageImageMatchesZoom(idx)) m_contSettleTimer->start();
        // DE 09h00+: khi zoom dang cho ret net, anh trang vua thu nho xong phai DAT LAI hen vung net. Truoc
        // day khong ai hen lai ⇒ vung net cho ~4,4 s (log: blur tiles=1 roi khong co moc nao den sharp request).
        // DE 25/12 17h40: khong con dieu kien s_zoomPending; chi can trang dang nhin chua co lop net dung.
        if (pageVisible(idx) && m_primaryPage == idx && !sharpCurrentFor(idx)) m_sharpTimer->start();
        if (pageVisible(idx))
            viewport()->update();
    });
    if (idx == 0) {
        trstartup::mark("page-zero-conversion-queued");
        if (trstartup::enabled())
            qDebug() << "[startup-conversion] globalActive=" << QThreadPool::globalInstance()->activeThreadCount()
                     << "globalMax=" << QThreadPool::globalInstance()->maxThreadCount()
                     << "conversionActive=" << continuousConversionPool()->activeThreadCount()
                     << "conversionMax=" << continuousConversionPool()->maxThreadCount();
    }
    const quint64 memoDocGen = docGen;
    const qint64 memoKey = img.cacheKey();
    const int memoW = int(needW);
    const bool memoOn = phaiNho && downscaleMemoEnabled();
    auto startDown = [w, img, needW, phaiNho, idx, progress, memoDocGen, memoKey, memoW, memoOn]() {
    w->setFuture(QtConcurrent::run(continuousConversionPool(), [img, needW, phaiNho, idx, progress, memoDocGen, memoKey, memoW, memoOn]() -> QPair<QImage,QImage> {
        progress->workerThreadId.store(reinterpret_cast<quintptr>(QThread::currentThreadId()), std::memory_order_relaxed);
        progress->workerPriority.store(int(QThread::currentThread()->priority()), std::memory_order_relaxed);
        progress->workerStartedMs.store(progress->elapsed.elapsed(), std::memory_order_release);
        // DE 22/12 (muc 2): da bi thay the khi con dang xep hang ⇒ khong thu nho (ket qua se bi bo o luong UI).
        if (progress->superseded.load(std::memory_order_relaxed)) {
            progress->workerFinishedMs.store(progress->elapsed.elapsed(), std::memory_order_release);
            return QPair<QImage,QImage>();
        }
        if (idx == 0) trstartup::mark("page-zero-conversion-run");
        if (idx == 0 && trstartup::enabled())
            qDebug() << "[startup-conversion] workerPriority=" << int(QThread::currentThread()->priority());
        // LƯỢT 37 bước O (probe-only, env TORREADER_PROBE_DOWNSCALE_DELAY, mặc định 0 ⇒ không ảnh
        // hưởng sản xuất): kéo dài cửa sổ "thu nhỏ đang bay" để probe ĐỔI TAB đúng giữa chừng và
        // chứng minh guard docGen bỏ bản cũ. Đây là cách duy nhất test deterministic một race bất đồng bộ.
        static const int s_probeDelay = qEnvironmentVariableIntValue("TORREADER_PROBE_DOWNSCALE_DELAY");
        if (s_probeDelay > 0) QThread::msleep(s_probeDelay);
        // DE 09h00+: trang lon (phaiNho) — lowres lay tu ANH DA THU NHO (nho hon nhieu) thay vi quet lai
        // anh nguon 3090 px hai lan (log: downscale nen 140-200 ms gan nhu la ban than phep quet nay).
        QPair<QImage,QImage> result;
        bool memoHit = false;
        if (memoOn && downscaleMemo().get(memoDocGen, idx, memoKey, memoW, result)) {
            memoHit = true;
            qDebug().noquote() << "[cont] downscale-memo HIT page=" << idx << "w=" << memoW;
        } else if (!phaiNho) {   // chỉ đổi định dạng ở nền để QPixmap::fromImage trên UI khỏi sao chép
            QImage lowres = (img.width() >= img.height())
                ? img.scaledToWidth(qMin(320, img.width()), Qt::SmoothTransformation)
                : img.scaledToHeight(qMin(320, img.height()), Qt::SmoothTransformation);
            result = { img.convertToFormat(QImage::Format_ARGB32_Premultiplied), lowres };
        } else {
            // DE 18/12 (gốc zoom ra nét >150 ms): đo riêng pha thu nhỏ và pha lowres, kèm định dạng nguồn.
            QElapsedTimer tScale; tScale.start();
            // A/B (TR_DOWNSCALE_RGB=1, mặc định TẮT): nguồn ARGB32 của PDFium luôn đổ nền trắng đục ⇒ alpha 255;
            // đổi sang RGB32 trước khi thu nhỏ để Qt khỏi tính premultiply từng điểm.
            // DE 18/12: TAT MAC DINH (hoi quy TestEditCursor: RGB32 lam hong singleRightClickDeleteFidelity,
            // continuousA1RightClickDelete, singleDeleteFidelity, addTextPreviewBudget, continuousHoverFrameTime).
            // Bat thu nghiem bang TR_DOWNSCALE_RGB=1. Chot alpha ben duoi van giu ARGB32 neu co diem khong dac.
            static const bool useRgb = qEnvironmentVariableIsSet("TR_DOWNSCALE_RGB")
                && qEnvironmentVariable("TR_DOWNSCALE_RGB") != QStringLiteral("0");
            // Chốt an toàn: RGB32 chỉ khi mẫu lưới thưa (mỗi 8 dòng/cột) đều alpha 255; có điểm không đục ⇒ giữ ARGB32.
            bool allOpaque = true;
            if ((useRgb || qEnvironmentVariableIsSet("TR_DOWNSCALE_PHASE")) && img.format() == QImage::Format_ARGB32) {
                for (int y = 0; y < img.height() && allOpaque; y += 8) {
                    const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                    for (int x = 0; x < img.width(); x += 8) { if (qAlpha(row[x]) != 255) { allOpaque = false; break; } }
                }
            }
            QImage src = (useRgb && allOpaque && img.format() == QImage::Format_ARGB32) ? img.convertToFormat(QImage::Format_RGB32) : img;
            // DE 20/12: nguồn là ảnh đã thu nhỏ (rộng hơn đích, nhỏ nhất đã nhớ) thay vì ảnh 3090 px.
            QImage chained;
            if (memoOn && downscaleMemo().getWiderSource(memoDocGen, idx, memoKey, memoW, chained)
                && chained.format() == src.format()) {
                src = chained;
                qDebug().noquote() << "[cont] downscale-chain page=" << idx << "src=" << src.width() << "dst=" << memoW;
            }
            // Chan doan (TR_DOWNSCALE_PHASE, khong doi hanh vi): ket qua chot alpha cho tung anh nguon ARGB32.
            if (qEnvironmentVariableIsSet("TR_DOWNSCALE_PHASE") && img.format() == QImage::Format_ARGB32)
                qDebug().noquote() << "[cont] downscale-alpha page=" << idx << "allOpaque=" << allOpaque << "src=" << img.width() << "x" << img.height();
            // DE 26/12 14h20 (muc 2): vung 30-70 % thu nho net manh bang pixel toi (khong pha loang net mong thanh xam).
            QImage main;
            {
                const double ratio = src.width() > 0 ? double(needW) / double(src.width()) : 1.0;
                // Mac dinh (TR_DOWNSCALE_RGB tat) nguon van la ARGB32 nen nhanh nay truoc day khong bao gio chay.
                // Neu mau luoi thua deu dac (alpha 255) thi doi sang RGB32 rieng cho nhanh nay, khong doi useRgb.
                QImage thinSrc = src;
                if (ratio >= 0.3 && ratio <= 0.7 && thinSrc.format() == QImage::Format_ARGB32) {
                    bool opaque = true;
                    for (int y = 0; y < thinSrc.height() && opaque; y += 8) {
                        const QRgb* row = reinterpret_cast<const QRgb*>(thinSrc.constScanLine(y));
                        for (int x = 0; x < thinSrc.width(); x += 8) { if (qAlpha(row[x]) != 255) { opaque = false; break; } }
                    }
                    if (opaque) thinSrc = thinSrc.convertToFormat(QImage::Format_RGB32);
                }
                if (ratio >= 0.3 && ratio <= 0.7 && thinSrc.format() == QImage::Format_RGB32) {
                    const int dh = qMax(1, qRound(thinSrc.height() * ratio));
                    main = tr::core::thinStrokeDownscale(thinSrc, int(needW), dh);
                }
                if (main.isNull()) main = src.scaledToWidth(int(needW), Qt::SmoothTransformation);
            }
            const qint64 scaleMs = tScale.elapsed();
            QElapsedTimer tLow; tLow.start();
            QImage lowres = (main.width() >= main.height())
                ? main.scaledToWidth(qMin(320, main.width()), Qt::SmoothTransformation)
                : main.scaledToHeight(qMin(320, main.height()), Qt::SmoothTransformation);
            if (qEnvironmentVariableIsSet("TR_DOWNSCALE_PHASE"))
                qDebug().noquote() << "[cont] downscale-phase page=" << idx << "fmt=" << int(img.format())
                                   << "src=" << img.width() << "x" << img.height()
                                   << "dst=" << main.width() << "scaleMs=" << scaleMs
                                   << "lowresMs=" << tLow.elapsed();
            result = { main, lowres };
        }
        if (memoOn && !memoHit)
            downscaleMemo().put(memoDocGen, idx, memoKey, memoW, result);
        if (idx == 0) trstartup::mark("page-zero-conversion-finished");
        progress->workerFinishedMs.store(progress->elapsed.elapsed(), std::memory_order_release);
        return result;
    }));
    };
    // DE 25/12 19h28 (4): anh thu nho CHAY SAU vung net. Dang co vung net bay thi hen lai (moi 20 ms, toi da
    // 1 s); khong bay thi chay ngay, khong tre them.
    const auto sharpFlying = [this] {
        return m_sharpFlightPage >= 0 && QDateTime::currentMSecsSinceEpoch() - m_sharpFlightMs < 2000;
    };
    if (!sharpFlying()) {
        startDown();
    } else {
        auto* hen = new QTimer(this);
        hen->setInterval(20);
        auto dem = std::make_shared<int>(0);
        connect(hen, &QTimer::timeout, this, [this, hen, dem, startDown, sharpFlying] {
            if (sharpFlying() && ++*dem < 50) return;
            hen->stop();
            hen->deleteLater();
            startDown();
        });
        hen->start();
    }
}

// Neo zoom theo TOA DO TAI LIEU (dung chung setZoom + Ctrl+wheel).
//
// 🔴 GOC LOI "Ctrl+cuon zoom lam nhay vi tri": cong thuc cu neo bang ti le pixel
//    `canvas * (newZoom/m_zoom)`. No GIA DINH canvas no deu quanh goc (0,0), nhung
//    bo cuc co HANG SO KHONG NO THEO ZOOM:
//      · kGap = 12  (khoang cach giua cac trang)
//      · kHPad = 40 (dem ngang, m_canvasW = maxPageW + kHPad)
//      · pageLeftX(i) = m_canvasW/2 - pageW(i)/2  (can giua — phu thuoc m_canvasW)
//    ⇒ lech DOC `i * kGap * (ratio - 1)` (CONG DON theo chi so trang) va lech NGANG
//      `(kHPad/2) * (ratio - 1)`. Cang zoom nhieu / cang o cuoi tai lieu cang nhay to.
//    Cach dung: doc lai pageLeftX/pageTopY SAU rebuildLayout, vi moi thu da doi.
//
// anchorVp khong nam tren trang nao (khoang trong giua 2 trang / vung dem) ⇒
// GIU NGUYEN diem tai lieu o TAM KHUNG NHIN, khong neo theo con tro.
void ContinuousView::zoomAnchored(double newZoom, const QPointF& anchorVp)
{
    if (qAbs(newZoom - m_zoom) < 1e-9) return;

    QElapsedTimer tLayout; tLayout.start();
    const int scrollX = horizontalScrollBar()->value();
    const int scrollY = verticalScrollBar()->value();

    if (m_pageCount <= 0) {
        // Khong co trang => khong co moc tai lieu; lui ve ti le thuong.
        const double ratio = newZoom / m_zoom;
        const double cx = scrollX + anchorVp.x();
        const double cy = scrollY + anchorVp.y();
        m_zoom = newZoom;
        rebuildLayout();
        // setValue tu clamp vao range (co the AM khi canvas hep hon khung nhin — LOI 2).
        horizontalScrollBar()->setValue(qRound(cx * ratio - anchorVp.x()));
        verticalScrollBar()->setValue(qMax(0, qRound(cy * ratio - anchorVp.y())));
        qDebug().noquote() << "[zoomms] rebuildLayout ms=" << tLayout.elapsed();
        return;
    }

    // 1) TRUOC khi doi zoom: tim trang GAN diem neo nhat, va diem do nam o dau TRONG
    //    trang — do bang POINT cua PDF (khong phai pixel da ve, tranh sai so lam tron).
    //    🔴 LOI 1 (0921): con tro roi vao KHE 12px giua 2 trang thi ban cu BO NEO, lui
    //    ve neo TAM KHUNG NHIN ⇒ diem duoi con tro troi (cursorY-centerY)*(ratio-1)
    //    (do 400px o ratio 3). Nay: chon trang GAN NHAT, de fy ngoai suy ra ngoai
    //    [0,1] (fy<0 hoac >1) — phep bien doi la TUYEN TINH nen van chinh xac.
    //    Chi lui ve tam khung nhin khi THAT SU khong co trang nao (m_pageCount==0,
    //    da xu ly o tren).
    const double canvasY = scrollY + anchorVp.y();
    // T17 (GOP 18/12): tim trang neo bang nhi phan (tr::edit::nearestPageAt), giu ket qua vong quet cu.
    const int pg = tr::edit::nearestPageAt(m_pageCount, [this](int i) { return double(pageTopY(i)); },
                                           [this](int i) { return double(pageH(i)); }, canvasY);
    const double pwPt = qMax(1e-6, m_pageSizePt[pg].width());
    const double phPt = qMax(1e-6, m_pageSizePt[pg].height());
    const double fx = (scrollX + anchorVp.x() - pageLeftX(pg)) / (pwPt * m_zoom);
    const double fy = (scrollY + anchorVp.y() - pageTopY(pg)) / (phPt * m_zoom);

    // 2) Doi zoom + dung lai bo cuc.
    m_zoom = newZoom;
    rebuildLayout();
    syncTileView();   // TileView L2 (chi khi TR_TILEVIEW=1): zoom moi => setView scale moi
    // DE 26/12 11h50 (b): doi zoom ⇒ bo viec ve san trong hang doi cua tien trinh phu; tra token ve TileView.
    if (m_thumbPool && m_tv) for (quint64 t : m_thumbPool->dropPrewarm()) m_tv->onPoolTileDropped(t);

    // 3) SAU rebuild: tinh lai vi tri canvas cua DUNG diem tai lieu do.
    const double newCanvasX = pageLeftX(pg) + fx * pwPt * m_zoom;
    const double newCanvasY = pageTopY(pg)  + fy * phPt * m_zoom;
    // setValue tu clamp vao range ngang (co the AM khi canvas hep hon khung nhin — LOI 2).
    horizontalScrollBar()->setValue(qRound(newCanvasX - anchorVp.x()));
    verticalScrollBar()->setValue(qMax(0, qRound(newCanvasY - anchorVp.y())));
    qDebug().noquote() << "[zoomms] rebuildLayout ms=" << tLayout.elapsed();
}

void ContinuousView::setZoom(double scale)
{
    double newZoom = qBound(0.1, scale, 10.0);
    if (qAbs(newZoom - m_zoom) < 1e-9) return;
    m_imgDebt.clear();   // DE 24/12 19h40: doi zoom ⇒ anh lon con no bo (ti le cu)
    m_tempText.clear();  // DE 20h15: doi zoom ⇒ go lop chu tam (toa do cu)
    m_zooming = true;
        qDebug().noquote() << "[zoomms] setZoom ENTER from=" << m_zoom << " to=" << newZoom;
    // DE 23/12 (zoomedHeaderPixels, chan doan, chi khi TR_EDIT_PHASE_AUDIT): anh trang giu lai luc doi zoom
    // (zoom anh goc). Khong doi hanh vi.
    static const bool auditZoomRetain=qEnvironmentVariableIsSet("TR_EDIT_PHASE_AUDIT");
    if(auditZoomRetain) {
        for(auto it=m_pageImageZoom.cbegin(); it!=m_pageImageZoom.cend(); ++it)
            qInfo().noquote()<<"[zoomretain] page="<<it.key()<<" imageZoom="<<it.value()<<" to="<<newZoom<<" from="<<m_zoom;
    }

    // Giu diem tai lieu o TAM KHUNG NHIN (cung goc neo voi Ctrl+wheel; cong thuc
    // ti le cu lam nhay vi kGap/kHPad khong no theo zoom).
    // Keep old images as blurry placeholders; paintEvent scales them until
    // new renders arrive. Clearing here would cause a blank-page flash.
    zoomAnchored(newZoom, QPointF(viewport()->width() / 2.0, viewport()->height() / 2.0));
    // DE 25/12 19h42 (1a): doi zoom cung hen lai prewarm (dung yen 200 ms roi ve vung nhin trang ke).
    m_prewarmRetries = 0;
    if (m_prewarmTimer) m_prewarmTimer->start();

    // L4: Khong xoa m_sharpPixmap ngay de giu ban mo phong to trong luc cho render vung net moi
    // DE 25/12 17h40 (loi 2): KHONG xoa vung sac net chu thich khi doi zoom — paint() ve no gian theo ti le.
    m_primaryPage = -1;
    // 🔴 DB-ZOOMNET (A): xem chu thich o wheelEvent — huy render zoom cu ngay, KHONG de -1 lai.
    if (m_renderer) m_renderer->cancelContinuous();
    m_lastRequestZoom = m_zoom;
    m_primaryRequested = false;
    m_contSettleTimer->stop();
    // GOC3: don't clear m_continuousRequested — let in-flight renders finish
    // and be accepted as blurry placeholders. Dedup in requestContinuousRender
    // will cancel+replace if scale differs.
    // Don't clear m_pageImageZoom — keep existing scale info so settle timer
    // can check "already full quality" and skip unnecessary re-renders.
    m_pendingRenderScale.clear();
    m_cacheProbed.clear();
    // 🔴🔴 SUA 2026-08-31 — hai loi cua chinh ban va truoc do, lo ra khi owner bao
    // "Continuous bi mat Markup khi zoom":
    // (1) `m_vecBuildArmed` CHI duoc bat boi m_contSettleTimer, ma setZoom lai STOP chinh
    //     bo hen gio do (dong ngay tren) ⇒ sau mot lan zoom, duong vector bi khoa VINH VIEN.
    // (2) Markup ve bang overlay lay tu `kho visuals duy nhat cua tai lieu`, ma visuals chi duoc xin lai khi
    //     raster/vector toi. Zoom huy het viec dang bay ⇒ khong con su kien nao xin lai visuals.
    // ⇒ Hen gio lai sau khi zoom: 400 ms sau se vua mo cong dung vector, vua DOI LAI visuals
    //   cho moi trang dang nhin thay.
    m_vecBuildArmed = false;
    m_vecTriedNoCache.clear();
    m_contSettleTimer->setInterval(120);   // DB-ZOOMNET (C): zoom lenh/ nut — ve ngay, khong cho 400 ms
    m_contSettleTimer->start();
viewport()->update();
 m_zoomTimer->start();
        m_sharpTimer->start();
        requestHeavyPrimaryNow();   // DE 21/12: TR_HEAVY_ZOOM_NOW=1 ⇒ khong cho debounce
        if (m_vecBuildTimer) m_vecBuildTimer->start();
        m_zooming = false;
        qDebug().noquote() << "[zoomms] setZoom DONE ms=" << QDateTime::currentMSecsSinceEpoch();
    }

// DE 21/12 (thu nghiem, mac dinh TAT): trang nang dang o giua + vung nhin ghep duoc tu cache
// kim tu thap ⇒ xin ngay (requestRegionOrCache) thay vi doi zoomTimer/sharpTimer.
// DE 23/12 22h42 (muc 2): xin vung dang xem cua trang chinh o zoom hien tai (khong phu thuoc trang nang).
void ContinuousView::requestVisibleSharpRegion()
{
    if (!m_renderer || !m_doc || m_pageCount == 0 || m_zoom <= 0.0) return;
    const int pg = pageAtCenter();
    if (pg < 0) return;
    const int pL = pageLeftX(pg), pT = pageTopY(pg);
    const int sx = horizontalScrollBar()->value(), sy = verticalScrollBar()->value();
    const int vx0 = qMax(sx, pL), vy0 = qMax(sy, pT);
    const int vx1 = qMin(sx + viewport()->width(), pL + pageW(pg));
    const int vy1 = qMin(sy + viewport()->height(), pT + pageH(pg));
    if (vx1 <= vx0 || vy1 <= vy0) return;
    requestRegionOrCache(pg, m_zoom, QRect(vx0 - pL, vy0 - pT, vx1 - vx0, vy1 - vy0));
}

// DE 25/12 B1 (N3): xin vung net cho MOI trang dang thay (tru trang giua, da xin o duong chinh).
// Lop cua trang khong con thay thi bo (N4: viec da ra khoi man hinh thi huy).
// DE 25/12 19h42 (1a): trang ke center±1 ⇒ ve san vung nhin o DAU TRANG (nhu luc bam sang trang), ke ca khi
// trang do chua hien trong khung (sang trang dung vi tri nay, khong phai vi tri cuon hien tai).
void ContinuousView::prewarmNeighborRegions()
{
    if (tileViewFlagOn()) return;   // TileView: khong prewarm vung cu
    if (!m_renderer || !m_doc || m_pageCount == 0 || m_zoom <= 0.0) return;
    // Vung net con ban ⇒ hen lai (toi da 10 lan ~2 s) thay vi bo luon (log: prewarm chi chay 1 lan o zoom 1,1).
    if (!m_renderer->regionIdle()) {
        if (m_prewarmRetries++ < 10 && m_prewarmTimer) m_prewarmTimer->start();
        return;
    }
    m_prewarmRetries = 0;
    const int center = pageAtCenter();
    if (center < 0) return;
    const int vpW = viewport()->width(), vpH = viewport()->height();
    for (int p : {center - 1, center + 1}) {
        if (p < 0 || p >= m_pageCount) continue;
        const QRect top(0, 0, qMin(vpW, pageW(p)), qMin(vpH, pageH(p)));
        if (top.isEmpty()) continue;
        const QRect regionPx = tr::ui::sharpRenderRegion(top, QSize(pageW(p), pageH(p)));
        m_renderer->prewarmRegion(p, m_zoom, regionPx);
    }
}


void ContinuousView::requestSideSharpRegions()
{
    if (!m_renderer || !m_doc || m_pageCount == 0 || m_zoom <= 0.0) return;
    for (auto it = m_sharpSide.begin(); it != m_sharpSide.end();) {
        if (!pageVisible(it.key())) it = m_sharpSide.erase(it); else ++it;
    }
    const int center = pageAtCenter();
    const int sx = horizontalScrollBar()->value(), sy = verticalScrollBar()->value();
    const int vpW = viewport()->width(), vpH = viewport()->height();
    for (int p = 0; p < m_pageCount; ++p) {
        if (p == center || !pageVisible(p) || pageImageDpiOk(p)) continue;
        const int pL = pageLeftX(p), pT = pageTopY(p);
        const int vx0 = qMax(sx, pL), vy0 = qMax(sy, pT);
        const int vx1 = qMin(sx + vpW, pL + pageW(p)), vy1 = qMin(sy + vpH, pT + pageH(p));
        if (vx1 <= vx0 || vy1 <= vy0) continue;
        const QRect regionPx = tr::ui::sharpRenderRegion(QRect(vx0 - pL, vy0 - pT, vx1 - vx0, vy1 - vy0),
                                                         QSize(pageW(p), pageH(p)));
        const auto sit = m_sharpSide.constFind(p);
        if (sit != m_sharpSide.constEnd() && qAbs(sit->scale - m_zoom) < 1e-9 && sit->region.contains(regionPx))
            continue;
        requestRegionOrCache(p, m_zoom, regionPx);
    }
}

void ContinuousView::requestHeavyPrimaryNow()
{
    static const bool on = qEnvironmentVariableIntValue("TR_HEAVY_ZOOM_NOW") > 0;
    if (!on || !m_renderer || !m_doc || m_pageCount == 0) return;
    const int pg = pageAtCenter();
    if (pg < 0 || !m_renderer->pageIsHeavy(pg) || m_zoom <= 0.0) return;
    const int pL = pageLeftX(pg), pT = pageTopY(pg);
    const int sx = horizontalScrollBar()->value(), sy = verticalScrollBar()->value();
    const int vx0 = qMax(sx, pL), vy0 = qMax(sy, pT);
    const int vx1 = qMin(sx + viewport()->width(), pL + pageW(pg));
    const int vy1 = qMin(sy + viewport()->height(), pT + pageH(pg));
    if (vx1 <= vx0 || vy1 <= vy0) return;
    const QRect regionPx(vx0 - pL, vy0 - pT, vx1 - vx0, vy1 - vy0);
    requestRegionOrCache(pg, m_zoom, regionPx);
}

void ContinuousView::setDarkMode(bool dark)
{
    m_darkMode = dark;
    // 🔴 Spec DC "dải trắng đáy vùng đọc (Tối)": QSS toàn cục KHÔNG ăn vào
    // scrollbar của QAbstractScrollArea dùng viewport QOpenGLWidget (kiểm chứng
    // probe magenta — track vẫn 243,243,243). Style TRỰC TIẾP từng scrollbar
    // theo token của mode hiện tại.
    const ThemeTokens& t = dark ? BrandTheme::tokensFor(BrandTheme::Mode::Dark)
                                : BrandTheme::tokensFor(BrandTheme::Mode::Light);
    // DB-GD (R3/C3): dai cuon MANH 8px, track cung mau mat ban (deskBg) — thumb noi len tren mat ban
    // thay vi mot dai xam rieng ke sat tay cam splitter (dai nay tung bi nham la "vach" cua tay cam).
    const QString desk = dark ? QString::fromLatin1(darkHC().deskBg) : QString::fromLatin1(lightHC().deskBg);
    const QString bar = QStringLiteral(
        "QScrollBar { background:%1; border:none; padding:0; margin:0; }"
        "QScrollBar:horizontal { background:%1; height:10px; border:none; }"
        "QScrollBar::groove:horizontal { background:%1; border:none; }"
        "QScrollBar::sub-page:horizontal, QScrollBar::add-page:horizontal { background:%1; border:none; }"
        "QScrollBar::handle:horizontal { background:%2; min-width:24px; margin:2px 0; border-radius:3px; }"
        "QScrollBar::handle:horizontal:hover { background:%3; margin:1px 0; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width:0; }"
        "QScrollBar:vertical { background:%1; width:10px; border:none; }"
        "QScrollBar::groove:vertical { background:%1; border:none; }"
        "QScrollBar::sub-page:vertical, QScrollBar::add-page:vertical { background:%1; border:none; }"
        "QScrollBar::handle:vertical { background:%2; min-height:24px; margin:0 2px; border-radius:3px; }"
        "QScrollBar::handle:vertical:hover { background:%3; margin:0 1px; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; }"
        "QWidget#contCorner { background:%1; border:none; }")
        .arg(desk, BrandTheme::qssColor(t.sliderBg), BrandTheme::qssColor(t.sliderHover));
    horizontalScrollBar()->setStyleSheet(bar);
    verticalScrollBar()->setStyleSheet(bar);
    if (QWidget* corner = cornerWidget()) corner->setStyleSheet(
        QStringLiteral("QWidget#contCorner { background:%1; border:none; }").arg(desk));
    viewport()->update();
}

void ContinuousView::scrollToPage(int pageIndex, const char* via)
{
    if (m_pageCount == 0) return;
    pageIndex = qBound(0, pageIndex, m_pageCount - 1);
    m_tempText.clear();   // DE 20h15: doi trang ⇒ go lop chu tam
    // 🔴 LƯỢT 33f (mục 5 — L tab đang load hiện trang 2 thay vì 0): nghi AI CUỘN LẠI
    // offset sau restore. `via` = caller tự khai ở từng chỗ gọi. Đo, không đoán.
    qDebug().noquote() << "[cont-scroll] scrollToPage" << pageIndex
                       << "via=" << via << "primary=" << m_primaryPage;
    int targetY = pageTopY(pageIndex);
    verticalScrollBar()->setValue(targetY);
}

// 🔴 LƯỢT 33b (L): doc/ghi offset cuon THAT de khoi phuc dung vi tri khi quay lai
// tab. setValue tu clamp vao range ⇒ an toan khi layout cua tab chua bang luc luu.
int ContinuousView::scrollY() const
{
    return verticalScrollBar()->value();
}

ContinuousView::TopAlign ContinuousView::captureTopAlign() const
{
    TopAlign a;
    if (m_pageCount == 0) return a;
    const int y = verticalScrollBar()->value();
    a.y = y;
    if (y > 0) {
        // T17 (GOP 18/12): tops tang dan ⇒ trang DAU TIEN co |top-y|<=2 la lower_bound(y-2) neu no <= y+2.
        int lo = 0, hi = m_pageCount;
        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;
            if (pageTopY(mid) < y - 2) lo = mid + 1; else hi = mid;
        }
        if (lo < m_pageCount && qAbs(pageTopY(lo) - y) <= 2) a.page = lo;
        if (a.page < 0) a.y = -1;   // dang giua trang: de zoomAnchored neo theo tam nhu cu
    }
    return a;
}

void ContinuousView::restoreTopAlign(const TopAlign& a)
{
    if (m_pageCount == 0 || a.y < 0) return;
    if (a.y == 0) verticalScrollBar()->setValue(0);
    else if (a.page >= 0 && a.page < m_pageCount) verticalScrollBar()->setValue(pageTopY(a.page));
}

void ContinuousView::restoreScrollY(int y)
{
    if (m_pageCount == 0) return;
    // 🔴 LƯỢT 33f (muc 5 — L): moc restore de so sinh voi cac lan cuon SAU do.
    qDebug().noquote() << "[cont-scroll] restoreScrollY" << y
                       << "primary=" << m_primaryPage;
    verticalScrollBar()->setValue(qMax(0, y));   // setValue tu clamp theo maximum
    // Muc 2.1/3.5: vao lai Fast tren cung trang/zoom (Quality->ve markup->Fast) thi primary KHONG doi
    // nen requestVisiblePages() khong xin gi, trong khi anh raster cua trang da bi bo (markup doi noi dung)
    // => "Loading..." mai. Buoc danh gia lai de nhu mot lan cuon moi vao trang (cache van trung ngay).
    m_primaryPage = -1;
    // Khong de vung xem TRANG: xin anh ngay cac trang vuot vao khung nhin sau khi
    // dat lai offset, va bao view ve (setDocument o tren moi reset ve dinh + clear anh).
    requestVisiblePages();
    viewport()->update();
}

void ContinuousView::scrollToPageRect(int page, const QRectF& rectPdf)
{
    if (m_pageCount == 0) return;
    page = qBound(0, page, m_pageCount - 1);
    const QRectF nr = rectPdf.normalized();
    if (nr.width() < 0.5 || nr.height() < 0.5) {
        scrollToPage(page, "scrollToPageRect");
        return;
    }
    // Dung lai DUNG phep quy doi paintEvent dang dung de ve highlight:
    // display point -> canvas pixel (linear theo pageW/pageH tren pageSizePt).
    double pw   = pageW(page);
    double ph   = pageH(page);
    double pwPt = m_pageSizePt[page].width();
    double phPt = m_pageSizePt[page].height();
    double rectCx = pageLeftX(page) + (nr.x() + nr.width()  / 2.0) / (pwPt > 0 ? pwPt : 1.0) * pw;
    double rectCy = pageTopY(page) + (nr.y() + nr.height() / 2.0) / (phPt > 0 ? phPt : 1.0) * ph;
    int vpW = viewport()->width();
    int vpH = viewport()->height();
    // Tam rect vao GIUA vung nhin (goc cuon = tam - nua vung nhin), khong doi zoom.
    // setValue tu clamp: range ngang co the AM khi canvas hep hon khung nhin (LOI 2).
    // 🔴 LOI 3 (0921): khi ca trang LOT NGANG (canvas <= vpW), ket qua tim kiem da nam
    // trong tam nhin => KHONG keo ngang nua. Truoc day range 0..0 nen bi kep o 0 => dung
    // yen; tu khi cho range am, tam rect lech tam se truot ca trang sang ngang (nhay mat).
    // Chi keo ngang khi trang RONG hon khung nhin (luc do moi that su can).
    if (m_canvasW > vpW)
        horizontalScrollBar()->setValue(static_cast<int>(rectCx - vpW / 2.0));
    verticalScrollBar()->setValue(qMax(0, static_cast<int>(rectCy - vpH / 2.0)));
}

QPointF ContinuousView::probeRectCenterInViewport(int page, const QRectF& rectPdf) const
{
    if (page < 0 || page >= m_pageCount) return QPointF(1e9, 1e9);
    const QRectF nr = rectPdf.normalized();
    double pw   = pageW(page);
    double ph   = pageH(page);
    double pwPt = m_pageSizePt[page].width();
    double phPt = m_pageSizePt[page].height();
    double rectCx = pageLeftX(page) + (nr.x() + nr.width()  / 2.0) / (pwPt > 0 ? pwPt : 1.0) * pw;
    double rectCy = pageTopY(page) + (nr.y() + nr.height() / 2.0) / (phPt > 0 ? phPt : 1.0) * ph;
    return QPointF(rectCx - horizontalScrollBar()->value(),
                   rectCy - verticalScrollBar()->value());
}

QPointF ContinuousView::probeCharCenterInViewport(int page, const QRectF& rectPdf) const
{
    if (!m_doc || !m_doc->isOpen() || page < 0 || page >= m_pageCount) return QPointF(1e9, 1e9);
    const TextSelection::PageInfo info = TextSelection::pageFor(m_doc->raw(), page);
    if (!info.tp) return QPointF(1e9, 1e9);
    const QPointF c = TextSelection::pageRectToDispPt(info, rectPdf.normalized()).center();
    return QPointF(pageLeftX(page) + c.x() * m_zoom - horizontalScrollBar()->value(),
                   pageTopY(page) + c.y() * m_zoom - verticalScrollBar()->value());
}

QTransform ContinuousView::contentEditTransform(int page) const {
    if(page<0 || page>=m_pageCount) return {};
    const auto size=m_pageSizePt[page];
    return QTransform(pageW(page)/std::max(0.00001,size.width()),0,0,
        pageH(page)/std::max(0.00001,size.height()),
        pageLeftX(page)-horizontalScrollBar()->value(),pageTopY(page)-verticalScrollBar()->value());
}

bool ContinuousView::contentEditPageVisible(int page) const {
    if(page<0 || page>=m_pageCount) return false;
    return QRectF(pageLeftX(page)-horizontalScrollBar()->value(),
        pageTopY(page)-verticalScrollBar()->value(),pageW(page),pageH(page)).intersects(viewport()->rect());
}

void ContinuousView::centerContentEditPoint(int page,const QPointF& displayPoint) {
    if(page<0 || page>=m_pageCount || !std::isfinite(displayPoint.x()) || !std::isfinite(displayPoint.y()))return;
    const auto point=contentEditTransform(page).map(displayPoint);
    horizontalScrollBar()->setValue(horizontalScrollBar()->value()+qRound(point.x()-viewport()->width()/2.));
    verticalScrollBar()->setValue(verticalScrollBar()->value()+qRound(point.y()-viewport()->height()/2.));
    viewport()->update();
}

void ContinuousView::flashPageRect(int page, const QRectF& rectDisp)
{
    m_flashPage = qBound(0, page, qMax(0, m_pageCount - 1));
    m_flashRect = rectDisp.normalized();
    m_flashClock.restart();
    m_flashTimer->start();
    viewport()->update();
}

int ContinuousView::currentPage() const
{
    return pageAtCenter();
}

// ── Layout ────────────────────────────────────────────────────────────────────

void ContinuousView::rebuildLayout()
        {
            QElapsedTimer timerAll; timerAll.start();
            m_pageTopY_cache.resize(m_pageCount);
            m_canvasW = 0;
            m_canvasH = 0;

            if (m_pageCount == 0) {
                updateScrollBars();
                qDebug().noquote() << "[zoomms]   layout loop ms=" << 0;
                qDebug().noquote() << "[zoomms] rebuildLayout BODY ms=" << timerAll.elapsed() << " pages=" << m_pageCount;
                return;
            }

    if (m_twoUp) {
        // TR-T2 — two-up: trang 1&2, 3&4, … cung mot hang.
        int maxPairW = 0;
        for (int i = 0; i < m_pageCount; i += 2) {
            const int w = pageW(i) + ((i + 1 < m_pageCount) ? kPairGap + pageW(i + 1) : 0);
            if (w > maxPairW) maxPairW = w;
        }
        m_canvasW = maxPairW + kHPad;

        int y = kVPad;
        for (int i = 0; i < m_pageCount; i += 2) {
            const int h = qMax(pageH(i), (i + 1 < m_pageCount) ? pageH(i + 1) : 0);
            m_pageTopY_cache[i] = y;
            if (i + 1 < m_pageCount) m_pageTopY_cache[i + 1] = y;
            y += h + kGap;
        }
        m_canvasH = (m_pageCount > 0) ? y - kGap + kVPad : 0;
        updateScrollBars();
        return;
    }

    // Find widest rendered page for canvas width
    int maxPageW = 0;
    for (int i = 0; i < m_pageCount; ++i) {
        int w = pageW(i);
        if (w > maxPageW) maxPageW = w;
    }
    m_canvasW = maxPageW + kHPad;

// Stack pages top-to-bottom
            int y = kVPad;  // DB-01: le tren
            QElapsedTimer timerLoop; timerLoop.start();
            for (int i = 0; i < m_pageCount; ++i) {
                m_pageTopY_cache[i] = y;
                y += pageH(i) + kGap;
            }
    // Remove the trailing gap after the last page
    m_canvasH = (m_pageCount > 0) ? y - kGap + kVPad : 0;

    updateScrollBars();
}

void ContinuousView::updateScrollBars()
{
    int vpW = viewport()->width();
    int vpH = viewport()->height();
    const int hv0 = horizontalScrollBar()->value();

// 🔴 LOI 2 (0921): khi canvas HEP hon khung nhin (trang nho / zoom thap), ban cu
    // range ngang 0..0 ⇒ scrollX=0, trang dinh MEP TRAI va gian sang phai khi zoom.
    // Vung zoom do dung HANG NGAY (A4 cua so 1500px: zoom < ~245%) nen trieu chung
    // "hay nhay" chua het. Nay: cho range ngang xuong AM — do la luong dem can de
    // truot trang tu mep trai sang mep phai. QUY UOC DUY NHAT KHONG DOI:
    //   viewport_x = canvasX - scrollX
    // (paintEvent + moi ham pageLeftX/pageTopY dung chung quy uoc nay; chi scrollX
    //  duoc phep AM). Mac dinh dat GIUA khung nhin khi ca trang lot trong.
    // UI4-01: refit/zoom-neo de lai lech vai px so voi tam ly thuong; "==" chinh xac lam trang
    // troi tam sau resize 1280->1600. shortcut: 12px co dinh, neu nguoi dung keo < 12px cung bi canh giua lai.
    constexpr int kCentreTol = 12;
    const bool fitsW = (m_canvasW <= vpW);
    const int hRange = m_canvasW - vpW;

    // 🔴 LOI B (0921): nguoi dung CHUA keo (con o giua) thi khi vpW doi (dong/mo sidebar
    // hoac doi co cua so) PHAI canh giua lai. Ban cu chi canh giua khi `m_lastHRange >= 0`
    // nen khi dang lot-trong (range AM) ma vpW doi thi scrollX giu nguyen => trang lech tam
    // (vd canvas 635 trong vpW 1369: -367; dong sidebar cho vpW 1620 => lech ~125px).
    // Chup TRUOC setRange: "chua keo" = gia tri cu == tam range cu (m_lastHRange/2).
    const bool wasCentred = (m_lastHRange < 0) &&
                            (qAbs(horizontalScrollBar()->value() - m_lastHRange / 2) <= kCentreTol);

    // 🔴 LOI 1 (0921): Qt hien thanh cuon khi min < max; range am ([hRange,0]) nen thanh
    // LUON hien, ke ca khi khong co gi de cuon — an mat ~17px chieu cao o dung truong hop
    // PHO BIEN NHAT (zoom thap / chua mo tai lieu). Vi `hRange < 0 ⟺ canvas <= vpW`, ta an
    // han thanh ngang trong truong hop lot-trong. Range AM VAN duoc dat (setValue/setRange
    // chay du thanh an) nen `zoomAnchored` VAN neo duoc diem duoi con tro — khong pha 31 PASS.
    // Khong can nguong "|hRange| >= 2px": range am chi ton tai khi canvas lot-trong, ma khi
    // do thanh da an => khong bao gio hien mot thanh ngang "rong".
    // ⛔ KHONG chuyen khoi policy nay xuong CUOI ham. Da do tren file quai vat (2,54 trieu
    // object, `--scroll-probe 12 500`): dat policy o cuoi ⇒ doi policy lam viewport resize ⇒
    // goi LONG lai updateScrollBars ⇒ dat range lan nua ⇒ TANG bo dem the he render ⇒ render
    // dang bay bi VUT (`reason=genMismatchMid progressive`) gap 6 lan (2 -> 12) ⇒ cham ~70%
    // (slice tb 2,0s -> 4,2s). Giu o DAU ham: doi policy TRUOC khi tinh range la duong nhe,
    // khong sinh them the he render. (xem them GIOI HAN da chap nhan o comment LOI 2 duoi.)
    const Qt::ScrollBarPolicy wantPolicy =
        fitsW ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded;
    if (horizontalScrollBarPolicy() != wantPolicy)
        setHorizontalScrollBarPolicy(wantPolicy);

    horizontalScrollBar()->setRange(qMin(0, hRange), qMax(0, hRange));
    horizontalScrollBar()->setPageStep(vpW);
    horizontalScrollBar()->setSingleStep(20);

    verticalScrollBar()->setRange(0, qMax(0, m_canvasH - vpH));
    verticalScrollBar()->setPageStep(vpH);
    verticalScrollBar()->setSingleStep(40);

    // 🔴 LOI 2 (0921): canh giua khi range VUA tro nen lot-trong (m_lastHRange >= 0 = lan
    // dau dat range / truoc do con cuon ngang duoc) HOAC khi nguoi dung con o giua (LOI B:
    // vpW doi luc dang lot-trong). Neu nguoi dung DA keo lech tam thi giu nguyen vi tri
    // (setRange o tren de Qt tu clamp vao range moi). Ban cu ep `setValue(hRange/2)` MOI lan
    // => huy thao tac keo.
    // ⚠️ GIOI HAN DA CHAP NHAN — KHONG "SUA LAI": vi policy doi o DAU ham (truoc setRange),
    // o luot CHUYEN TIEP lot<->khong-lot range DOC lech ~17px (thanh ngang hien/an lam viewport
    // doi chieu cao NGAY trong cung mot luot). Loi nay TU LANH o lan resize/zoom ke tiep.
    // Da can nhac chuyen policy xuong cuoi de het lech — KHONG lam: xem comment khoi policy,
    // cai gia la cham ~70% tren file nang. Dung "sua lai" roi tai pham.
    if (fitsW && (m_lastHRange >= 0 || wasCentred))
        horizontalScrollBar()->setValue(hRange / 2);   // trang giua khung nhin
    m_lastHRange = hRange;
    if (fitsW) m_autoCenterPage = -1;
    // dung sai 2px (truoc day so sanh bang) vi tryInitialFit/refit nudges zoom lam lech
    // moc 1-2 px ma van la "nguoi dung chua keo" — khong nen tat auto-center vi vay.
    else if (m_autoCenterPage >= 0 && qAbs(hv0 - m_autoCenterX) <= 2) centerPageHorizontally(m_autoCenterPage);

    // GIAO-DIEN-ADOBE (F4/F9, loi verifier vong 8 "trang khong canh giua khi doi panel"):
    // vpW DOI (dong/mo Navigation pane F4, Tools pane F9, keo splitter, doi co cua so)
    // thi canh giua lai MIEN la nguoi dung chua tu keo ngang lech tam (hv0 khac tam
    // canvas tinh theo vpW CU). Truoc day chi co 2 duong phu — recenter khi canvas LOT
    // trong, va centerPageHorizontally qua moc m_autoCenterX de bi stale sau fit nudges —
    // nen 3FL (canvas WIDE hon viewport vi co trang ngang) khong duoc canh giua lai.
    // So sanh TRUC TIEP voi tam canvas cua vpW cu dung cho ca range am lan duong.
    // Zoom khong doi vpW nen khong roi vao nhanh nay (zoomAnchored tu giu vi tri cu).
    if (m_lastVpW >= 0 && vpW != m_lastVpW && m_pageCount > 0) {
        const int cOld = (m_canvasW - m_lastVpW) / 2;   // tam canvas voi viewport CU
        const int cNew = (m_canvasW - vpW) / 2;         // tam canvas voi viewport MOI
        if (qAbs(hv0 - cOld) <= kCentreTol)
            horizontalScrollBar()->setValue(cNew);
    }
    m_lastVpW = vpW;
}

// ── Coordinate helpers ────────────────────────────────────────────────────────

int ContinuousView::pageTopY(int i) const
{
    if (i < 0 || i >= m_pageTopY_cache.size()) return 0;
    return m_pageTopY_cache[i];
}

// T17 (GOP 18/12): khoang chi so trang [first,end) co dinh Y cat (y0,y1). Tops/bottoms tang dan ⇒ nhi phan, O(log N).
// Trang ngoai khoang deu bi bo qua y het o vong ve (continue), nen thu tu va ket qua giu nguyen.
std::pair<int,int> ContinuousView::visiblePageYRange(int y0, int y1) const
{
    int lo = 0, hi = m_pageCount;
    while (lo < hi) {                       // dau tien co day > y0
        const int mid = lo + (hi - lo) / 2;
        if (pageTopY(mid) + pageH(mid) <= y0) lo = mid + 1; else hi = mid;
    }
    const int first = lo;
    hi = m_pageCount;
    while (lo < hi) {                       // dau tien co dinh >= y1
        const int mid = lo + (hi - lo) / 2;
        if (pageTopY(mid) >= y1) hi = mid; else lo = mid + 1;
    }
    return {first, lo};
}

int ContinuousView::pageLeftX(int i) const
{
    // Center each page horizontally inside the canvas
    int center = m_canvasW / 2;
    if (!m_twoUp) return center - pageW(i) / 2;

    // Two-up: can giua CA CAP, trang le nam ben trai, trang chan ben phai.
    const int a = (i / 2) * 2;
    const int b = a + 1;
    const int wa = pageW(a);
    const int hasB = (b < m_pageCount) ? 1 : 0;
    const int wb = hasB ? pageW(b) : 0;
    const int total = hasB ? (wa + kPairGap + wb) : wa;
    const int left = center - total / 2;
    return (i == a) ? left : left + wa + kPairGap;
}

void ContinuousView::setTwoUp(bool on)
{
    if (m_twoUp == on) return;
    m_twoUp = on;
    rebuildLayout();
    viewport()->update();
    updateScrollBars();
}

QString ContinuousView::probeTwoUpGeometry() const
{
    QString s;
    const int n = qMin(m_pageCount, 4);
    for (int i = 0; i < n; ++i)
        s += QStringLiteral("p%1=(%2,%3) ").arg(i + 1).arg(pageLeftX(i)).arg(pageTopY(i));
    s += QStringLiteral("canvasW=%1").arg(m_canvasW);
    return s.trimmed();
}

// Read the existing cache/layout without scheduling rendering or dispatching events.
QJsonObject ContinuousView::probeStartupState(int page) const
{
    const QPixmap pixmap = m_pageImages.value(page);
    const int sx = horizontalScrollBar()->value();
    const int sy = verticalScrollBar()->value();
    const QRect rect = page >= 0 && page < m_pageCount
        ? QRect(pageLeftX(page) - sx, pageTopY(page) - sy, pageW(page), pageH(page)) : QRect();
    QJsonArray conversionJobs;
    for (const auto& progress : m_contConversionJobs) {
        // Read completion first: observing it also publishes the worker start.
        const qint64 finished = progress->workerFinishedMs.load(std::memory_order_acquire);
        const qint64 started = progress->workerStartedMs.load(std::memory_order_acquire);
        const qint64 age = progress->elapsed.elapsed();
        const bool currentDocument = progress->docGen == m_contDocGen;
        conversionJobs.append(QJsonObject{
            {"page", progress->page},
            {"documentGeneration", QString::number(progress->docGen)},
            {"pageStoreGeneration", QString::number(progress->storeGen)},
            {"currentDocument", currentDocument},
            {"currentStore", currentDocument && progress->storeGen == m_contStoreGen.value(progress->page)},
            {"sourceWidth", progress->sourceWidth}, {"sourceHeight", progress->sourceHeight},
            {"outputWidth", progress->outputWidth},
            {"phase", finished >= 0 ? "awaiting-install" : started >= 0 ? "converting" : "queued"},
            {"ageMs", age}, {"queueWaitMs", started >= 0 ? started : age},
            {"workerElapsedMs", started < 0 ? 0 : (finished >= 0 ? finished : age) - started},
            {"completionWaitMs", finished >= 0 ? age - finished : 0},
            {"workerThreadId", QString::number(progress->workerThreadId.load(std::memory_order_relaxed), 16)},
            {"workerPriority", progress->workerPriority.load(std::memory_order_relaxed)}
        });
    }
    QJsonObject state{
        {"documentId", QString::number(reinterpret_cast<quintptr>(m_doc), 16)},
        {"documentGeneration", QString::number(m_contDocGen)},
        {"pageStoreGeneration", QString::number(m_contStoreGen.value(page))},
        {"vectorGeneration", m_vecGen.load(std::memory_order_relaxed)},
        {"pageImageKey", QString::number(pixmap.cacheKey())},
        {"pageImageWidth", pixmap.width()}, {"pageImageHeight", pixmap.height()},
        {"hasPageImage", !pixmap.isNull()}, {"pageImageScale", pageImageScale(page)},
        {"pageCount", m_pageCount}, {"primaryPage", m_primaryPage},
        {"zoom", m_zoom}, {"devicePixelRatio", devicePixelRatioF()},
        {"scrollX", sx}, {"scrollY", sy},
        {"viewportWidth", viewport() ? viewport()->width() : 0},
        {"viewportHeight", viewport() ? viewport()->height() : 0},
        {"page0Rect", QJsonObject{{"x", rect.x()}, {"y", rect.y()},
                                  {"width", rect.width()}, {"height", rect.height()}}},
        {"pageRenderRequested", m_continuousRequested.contains(page)},
        {"pendingRenderScale", m_pendingRenderScale.value(page, -1.0)},
        {"conversionPending", m_contConversions.contains(page)},
        {"conversionJobs", conversionJobs},
        {"conversionPoolActive", continuousConversionPool()->activeThreadCount()},
        {"conversionPoolMax", continuousConversionPool()->maxThreadCount()},
        {"downscaleInFlight", m_contDownscaleInFlight},
        {"staleDrops", QString::number(m_contStaleDrops)}
    };
#ifdef Q_OS_WIN
    state.insert("processPriorityClass", int(GetPriorityClass(GetCurrentProcess())));
#endif
    return state;
}

// TR-T2 — ảnh dựng lại khung nhìn cho probe.
// Vì sao cần: ở chế độ Fast, viewport là QOpenGLWidget; cửa sổ chạy ẩn thì
// grabFramebuffer() trả khung trắng (không có GL context thật để đọc lại),
// nên ảnh chụp two-up ra trống dù view đã vẽ. Hàm này vẽ lại y hệt lớp RASTER
// mà paintEvent vẽ (nền → nền trắng trang → pixmap trang đang giữ → viền),
// dùng đúng pageLeftX()/pageTopY()/pageW()/pageH() và đúng vị trí cuộn, nên
// vị trí hai trang trong ảnh là vị trí thật của view. Lớp vector (GL) bị bỏ.
QImage ContinuousView::probeSnapshotViewport(int* pagesDrawn, int* pagesWithPixmap) const
{
    if (pagesDrawn) *pagesDrawn = 0;
    if (pagesWithPixmap) *pagesWithPixmap = 0;
    if (!viewport() || m_pageCount == 0) return QImage();

    const int vpW = viewport()->width();
    const int vpH = viewport()->height();
    if (vpW <= 0 || vpH <= 0) return QImage();

    QImage img(vpW, vpH, QImage::Format_ARGB32_Premultiplied);
    img.fill(m_darkMode ? QColor(darkHC().deskBg) : QColor(lightHC().deskBg));

    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const int scrollX = horizontalScrollBar()->value();
    const int scrollY = verticalScrollBar()->value();

    int drawn = 0;
    int withPix = 0;
    for (int i = 0; i < m_pageCount; ++i) {
        const int cx = pageLeftX(i);
        const int cy = pageTopY(i);
        const int cw = pageW(i);
        const int ch = pageH(i);
        if (cy + ch <= scrollY || cy >= scrollY + vpH) continue;
        if (cx + cw <= scrollX || cx >= scrollX + vpW) continue;

        const int vx = cx - scrollX;
        const int vy = cy - scrollY;
        p.fillRect(vx, vy, cw, ch, Qt::white);   // bb-ok: mau giay
        const QPixmap px = m_pageImages.value(i);
        if (!px.isNull() && !px.size().isEmpty()) {
            p.drawPixmap(QRect(vx, vy, cw, ch), px, px.rect());
            ++withPix;
        }
        // Lop net vung nhin (cold region, DE 22/12): paintEvent ve no tren trang chinh; probe cung phai
        // thay no, neu khong trang chi co vung net se hien trang trong snapshot du man hinh da dung.
        if (i == m_sharpPage && !m_sharpPixmap.isNull() && qAbs(m_sharpScale - m_zoom) < 1e-9)
            p.drawPixmap(QPoint(vx + m_sharpRegion.x(), vy + m_sharpRegion.y()), m_sharpPixmap);
        // DE 29/12 (probe z200): chu tam cua lenh sua phai co trong anh chup (giong paintEvent).
        if (auto tt = m_tempText.constFind(i); tt != m_tempText.constEnd()) {
            const QSizeF tpt = pageSizePt(i);
            const double sx = tpt.width() > 0 ? cw / tpt.width() : 0.0, sy = tpt.height() > 0 ? ch / tpt.height() : 0.0;
            const QRect cell = (sx > 0 && sy > 0) ? QRectF(tt->boundsPt.left() * sx, tt->boundsPt.top() * sy,
                                      tt->boundsPt.width() * sx, tt->boundsPt.height() * sy)
                                   .toAlignedRect().intersected(QRect(0, 0, cw, ch)) : QRect();
            if (!cell.isEmpty()) {
                const QRect dst = cell.translated(vx, vy).adjusted(-1, -1, 1, 1);
                p.fillRect(dst, QColor::fromRgb(tt->bg));
                QFont f(tt->family);
                f.setPixelSize(qMax(1, qRound(tt->sizePt * sx)));
                f.setHintingPreference(QFont::PreferNoHinting);
                p.save();
                p.setFont(f);
                p.setPen(QColor::fromRgba(tt->color));
                p.drawText(QPointF(dst.left(), dst.top() + QFontMetrics(f).ascent()), tt->text);
                p.restore();
            }
        }
        p.setPen(m_darkMode ? QColor(255, 255, 255, 46) : QColor(15, 30, 60, 28));  // bb-ok: vien
        p.setBrush(Qt::NoBrush);
        p.drawRect(vx - 1, vy - 1, cw + 1, ch + 1);
        ++drawn;
    }
    p.end();
    if (pagesDrawn) *pagesDrawn = drawn;
    if (pagesWithPixmap) *pagesWithPixmap = withPix;
    return img;
}

int ContinuousView::pageW(int i) const
{
    if (i < 0 || i >= m_pageSizePt.size()) return 0;
    return qMax(1, static_cast<int>(m_pageSizePt[i].width() * m_zoom));
}

int ContinuousView::pageH(int i) const
{
    if (i < 0 || i >= m_pageSizePt.size()) return 0;
    return qMax(1, static_cast<int>(m_pageSizePt[i].height() * m_zoom));
}

bool ContinuousView::pageVisible(int i) const
{
    if (i < 0 || i >= m_pageCount) return false;
    int scrollY = verticalScrollBar()->value();
    int vpH     = viewport()->height();
    int top     = pageTopY(i);
    int bottom  = top + pageH(i);
    return bottom > scrollY && top < scrollY + vpH;
}

// ── Rendering helpers ─────────────────────────────────────────────────────────

int ContinuousView::pageAtCenter() const
{{ QElapsedTimer _e; _e.start(); 
    { QElapsedTimer _e; _e.start(); 
        { QElapsedTimer _e; _e.start(); 
            
                if (m_pageCount == 0) return 0;
                int scrollY = verticalScrollBar()->value();
                int vpH     = viewport()->height();
                int centerY = scrollY + vpH / 2;  // canvas Y at viewport center

                // 🔴🔴 SUA 2026-08-31 — GOC CUA "trang minh dang nhin thi khong ai ve".
                // Luat cu lay trang nam o DIEM GIUA man hinh. Voi ban ve A0 NAM NGANG o muc
                // vua-khung, chieu cao trang tren man hinh nho hon nhieu chieu cao khung nhin,
                // nen diem giua roi vao trang KHAC. Do duoc bang --scroll-probe: cuon toi
                // trang 0 nhung "cont primary" bao 2 — lech DUNG 2 trang, va vi chi trang chinh
                // ±1 duoc dat lenh ve, TRANG 0 KHONG HE DUOC YEU CAU VE MOT LAN NAO
                // (0 dong nhac toi trang 0 trong toan bo log Continuous).
                // Day chinh la trieu chung owner bao: trang 1 quai vat chi thay may net, va
                // "trang 2, 3 mo lau hon cac trang khac" — chung bi lech ra ngoai vung uu tien.
                // ⇒ Lay trang CHIEM NHIEU DIEN TICH NHAT trong khung nhin. Do la trang nguoi
                // dung thuc su dang doc, du trang cao hay thap.
                {
                    const int vpTop = scrollY, vpBot = scrollY + vpH;
                    int bestPg = -1, bestCover = 0;
                    // T17 (GOP 18/12): tim trang dau tien co day > vpTop bang nhi phan (tops/bottoms tang dan),
                    // thay vi quet tu trang 0 (O(N) moi lan ve/di chuot). Thu tu duyet va ket qua giu nguyen.
                    int first = 0, endIdx = m_pageCount;
                    while (first < endIdx) {
                        const int mid = first + (endIdx - first) / 2;
                        if (pageTopY(mid) + pageH(mid) <= vpTop) first = mid + 1;
                        else endIdx = mid;
                    }
                    for (int i = first; i < m_pageCount; ++i) {
                        const int top = pageTopY(i);
                        if (top >= vpBot) break;              // cac trang sau deu nam duoi
                        const int bot = top + pageH(i);
                        if (bot <= vpTop) continue;           // trang nay da troi len tren
                        const int cover = qMin(bot, vpBot) - qMax(top, vpTop);
                        if (cover > bestCover) { bestCover = cover; bestPg = i; }
                    }
                    if (bestPg >= 0) return bestPg;
                }
            
                // Binary search for the page whose range contains centerY
                int lo = 0, hi = m_pageCount - 1, best = 0;
                while (lo <= hi) {
                    int mid    = (lo + hi) / 2;
                    int top    = pageTopY(mid);
                    int bottom = top + pageH(mid);
                    if (centerY >= top && centerY < bottom) {
                        return mid;
                    }
                    if (centerY < top) {
                        best = mid;   // centerY is in the gap before mid; keep as candidate
                        hi = mid - 1;
                    } else {
                        best = mid;
                        lo = mid + 1;
                    }
                }
                return qBound(0, best, m_pageCount - 1);
        const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] pageAtCenter ms="<<_m;
        }
    const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] pageAtCenter ms="<<_m;
    }
const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] pageAtCenter ms="<<_m;
}}

// Probe-only (--zoomanchor-probe): phep do DUOC cho loi "Ctrl+zoom lam nhay vi tri".
// Dat con tro tai diem (fx,fy) TRONG trang (ti le 0..1), ban mot su kien Ctrl+wheel
// THAT, roi do toa do TAI LIEU (PDF point) duoi con tro TRUOC va SAU zoom.
// Dong thoi mo phong cong thuc CU (ti le `ratio`) de chung minh ban cu SAI.
QString ContinuousView::probeZoomAnchor(int page, double zoomFrom, double zoomTo,
                                        double fx, double fy, int mode, double offY)
{
    if (m_pageCount <= 0) return QStringLiteral("ZOOMANCHOR_SKIP pages=0\n");
    page = qBound(0, page, m_pageCount - 1);

    setZoom(zoomFrom);
    scrollToPage(page, "probeZoomAnchor");

    const int vpW = viewport()->width();
    const int vpH = viewport()->height();

    // Diem neo tren canvas (canvas coords). mode=0: diem (fx,fy) TRONG trang.
    // mode=1 (LOI 1): KHE 12px ngay duoi trang `page`, dat tai 25% khe (gan trang
    // TREN) ⇒ trang gan nhat la trang `page` — cung luat chon trang voi zoomAnchored.
    int refPage = page;
    double anchorX = pageLeftX(page) + fx * pageW(page);
    double anchorY = pageTopY(page)  + fy * pageH(page);
    if (mode == 1) {
        if (page + 1 < m_pageCount)
            anchorY = pageTopY(page) + pageH(page) + kGap * 0.25;
        else
            anchorY = pageTopY(page) + kGap * 0.25;   // trang cuoi: khong co khe duoi
    }

    // Con tro dat lech tam khung nhin `offY` px (de lo loi fallback neo TAM khung nhin).
    const double cursorX = vpW / 2.0;
    const double cursorY = vpH / 2.0 + offY;
    // setValue tu clamp vao range (range ngang co the AM khi canvas hep hon khung nhin).
    horizontalScrollBar()->setValue(qRound(anchorX - cursorX));
    verticalScrollBar()->setValue(qMax(0, qRound(anchorY - cursorY)));
    const QPointF cursorVp(anchorX - horizontalScrollBar()->value(),
                           anchorY - verticalScrollBar()->value());

    auto docPt = [&](int pg) {
        return QPointF((horizontalScrollBar()->value() + cursorVp.x() - pageLeftX(pg)) / m_zoom,
                       (verticalScrollBar()->value() + cursorVp.y() - pageTopY(pg))  / m_zoom);
    };
    // Mep trang GAN con tro nhat (vat ly nguoi dung nhin thay) trong he viewport.
    auto nearestEdgeVpY = [&]() {
        const double bottom  = pageTopY(refPage) + pageH(refPage) - verticalScrollBar()->value();
        if (refPage + 1 < m_pageCount) {
            const double topNext = pageTopY(refPage + 1) - verticalScrollBar()->value();
            return (qAbs(topNext - cursorVp.y()) < qAbs(bottom - cursorVp.y())) ? topNext : bottom;
        }
        return bottom;
    };

    const double zoom0 = m_zoom;
    const double cursorCanvasX = horizontalScrollBar()->value() + cursorVp.x();
    const double cursorCanvasY = verticalScrollBar()->value() + cursorVp.y();
    const double centerCanvasY0 = verticalScrollBar()->value() + vpH / 2.0;  // TRUOC zoom
    const QPointF before = docPt(refPage);
    const double edgeBefore = nearestEdgeVpY();

    // Mot nac Ctrl+wheel THAT, delta du de toi dung zoomTo trong mot su kien.
    const int angle = qRound((zoomTo - zoom0) * 1200.0);
    QWheelEvent ev(cursorVp, mapToGlobal(cursorVp.toPoint()), QPoint(0, 0), QPoint(0, angle),
                   Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
    wheelEvent(&ev);

    const QPointF after = docPt(refPage);
    const double edgeAfter = nearestEdgeVpY();
    const double devX = (after.x() - before.x()) * m_zoom;
    const double devY = (after.y() - before.y()) * m_zoom;
    const double devNew = qMax(qAbs(devX), qAbs(devY));
    const double devEdge = edgeAfter - edgeBefore;

    // Bi chan boi thanh cuon? (range ngang nay co the AM — chi bao khi vuot ca range).
    const int wantScrollX = qRound(pageLeftX(refPage) + before.x() * m_zoom - cursorVp.x());
    const int wantScrollY = qMax(0, qRound(pageTopY(refPage)  + before.y() * m_zoom - cursorVp.y()));
    const bool clampX = qAbs(horizontalScrollBar()->value() - wantScrollX) > 1;
    const bool clampY = qAbs(verticalScrollBar()->value()  - wantScrollY) > 1;
    const bool clamped = clampX || clampY;

    // Mo phong cong thuc CU (da xoa): scroll = canvas * ratio, range ngang 0..max.
    const double ratio = m_zoom / zoom0;
    const int maxX = qMax(0, m_canvasW - vpW);
    const int maxY = qMax(0, m_canvasH - vpH);
    const int oldScrollX = qBound(0, static_cast<int>(cursorCanvasX * ratio - cursorVp.x()), maxX);
    const int oldScrollY = qBound(0, static_cast<int>(cursorCanvasY * ratio - cursorVp.y()), maxY);
    const double oldDocX = (oldScrollX + cursorVp.x() - pageLeftX(refPage)) / m_zoom;
    const double oldDocY = (oldScrollY + cursorVp.y() - pageTopY(refPage))  / m_zoom;
    const double devOld = qMax(qAbs((oldDocX - before.x()) * m_zoom),
                               qAbs((oldDocY - before.y()) * m_zoom));

    // Mo phong FALLBACK CU cua LOI 1: neu diem neo khong nam tren trang nao thi ban cu
    // bo neo, lui ve neo TAM khung nhin (scroll = canvas cua tam * ratio).
    double devOldFallback = devOld;
    if (mode == 1) {
        const int oldFallScrollY = qBound(0, static_cast<int>(centerCanvasY0 * ratio - vpH / 2.0), maxY);
        const double oldFallDocY = (oldFallScrollY + cursorVp.y() - pageTopY(refPage)) / m_zoom;
        devOldFallback = qAbs((oldFallDocY - before.y()) * m_zoom);
    }

    const int rangeMinX = qMin(0, m_canvasW - vpW);
    const int rangeMaxX = qMax(0, m_canvasW - vpW);

    QString rep;
    rep += QStringLiteral("ZOOMANCHOR page=%1 fx=%2 fy=%3 mode=%4 offY=%5 zoom %6 -> %7\n")
               .arg(page).arg(fx, 0, 'f', 2).arg(fy, 0, 'f', 2).arg(mode)
               .arg(offY, 0, 'f', 0).arg(zoom0, 0, 'f', 3).arg(m_zoom, 0, 'f', 3);
    rep += QStringLiteral("  docPt TRUOC (pt) x=%1 y=%2\n")
               .arg(before.x(), 0, 'f', 3).arg(before.y(), 0, 'f', 3);
    rep += QStringLiteral("  docPt SAU   (pt) x=%1 y=%2\n")
               .arg(after.x(), 0, 'f', 3).arg(after.y(), 0, 'f', 3);
    rep += QStringLiteral("  lech MOI (px) dx=%1 dy=%2 max=%3  %4%5\n")
               .arg(devX, 0, 'f', 3).arg(devY, 0, 'f', 3).arg(devNew, 0, 'f', 3)
               .arg(devNew < 2.0 ? QStringLiteral("PASS") : QStringLiteral("FAIL"))
               .arg(clamped ? QStringLiteral(" [CLAMPED]") : QString());
    rep += QStringLiteral("  lech CU  (px) dx=%1 dy=%2 max=%3 (cong thuc ti le cu)\n")
               .arg((oldDocX - before.x()) * m_zoom, 0, 'f', 3)
               .arg((oldDocY - before.y()) * m_zoom, 0, 'f', 3)
               .arg(devOld, 0, 'f', 3);
    if (mode == 1)
        rep += QStringLiteral("  lech FALLBACK CU (px) max=%1 (bo neo -> tam khung nhin)\n")
                   .arg(devOldFallback, 0, 'f', 3);
    if (mode == 1)
        rep += QStringLiteral("  mep trang gan con tro doi (px) %1\n").arg(devEdge, 0, 'f', 3);
    rep += QStringLiteral("  cuon: rangeX=%1..%2 rangeY=0..%3\n")
               .arg(rangeMinX).arg(rangeMaxX).arg(qMax(0, m_canvasH - vpH));
    return rep;
}

// Probe-only (--scrollpersist-probe 0921): LOI 2 + LOI B — updateScrollBars khong ep ve giua
// moi lan goi (resizeEvent). Dat canvas < khung nhin, keo ngang lech tam, goi lai
// updateScrollBars => vi tri nguoi dung giu nguyen; con lan dau dat range thi VAN canh giua.
// LOI B: khi vpW DOI luc dang lot-trong thi chua keo => canh giua lai, da keo => giu nguyen.
QString ContinuousView::probeScrollPersist(double zoom, bool probeRealWindow)
{
    if (m_pageCount <= 0) return QStringLiteral("SCROLLPERSIST_SKIP pages=0\n");
    setZoom(zoom);

    const int vpW = viewport()->width();
    const bool fits = (m_canvasW <= vpW);
    const int hRange = m_canvasW - vpW;
    const int center = hRange / 2;               // cho dat giua khung nhin khi lot-trong
    const int rMin = horizontalScrollBar()->minimum();
    const int rMax = horizontalScrollBar()->maximum();

    // Gia lap nguoi dung keo ngang lech tam (trong range).
    int userVal = qBound(rMin, center + 40, rMax);
    if (userVal == center) userVal = qBound(rMin, center - 40, rMax);
    horizontalScrollBar()->setValue(userVal);
    const int before = horizontalScrollBar()->value();
    updateScrollBars();                          // DUNG duong resizeEvent goi
    const int after = horizontalScrollBar()->value();
    // Cu (ep moi lan): se doi ve center bat cu khi nao canvas lot trong.
    const bool persistPass = (after == before);

    // Lan dau dat range (m_lastHRange==0) + lot-trong => PHAI canh giua.
    m_lastHRange = 0;
    updateScrollBars();
    const int firstCenter = horizontalScrollBar()->value();
    const bool centerPass = !fits || (firstCenter == center);

    // ── LOI B (0921): doi vpW (dong/mo sidebar hoac doi co cua so) ────────────────
    // Probe cu KHONG bat duoc vi no goi lai updateScrollBars voi vpW KHONG DOI.
    // (1) CHUA keo (dang o giua) + doi vpW => PHAI canh giua lai (lech tam < 2px).
    //     Luc nay m_lastHRange = hRange (<0) va value = center (tu khoi "lan dau").
    const int vpW2 = vpW + qMax(1, vpW / 3);
    viewport()->resize(vpW2, viewport()->height());
    updateScrollBars();
    const int hRange2 = m_canvasW - vpW2;
    const int center2 = hRange2 / 2;
    const int nowCentred = horizontalScrollBar()->value();
    const bool recentrePass = !fits || (qAbs(nowCentred - center2) < 2);

    // (2) DA keo lech tam + doi vpW => PHAI giu nguyen vi tri nguoi dung (khong ep ve giua).
    viewport()->resize(vpW, viewport()->height());   // ve co cu
    setZoom(zoom);
    m_lastHRange = hRange;                            // dang lot-trong, dang o giua
    const int dragVal = qBound(rMin, center + 60, rMax);   // keo lech tam
    horizontalScrollBar()->setValue(dragVal);
    updateScrollBars();                               // ghi nhan m_lastHRange, GIU drag
    viewport()->resize(vpW2, viewport()->height());
    updateScrollBars();
    const int nowDragged = horizontalScrollBar()->value();
    const bool keepPass = (qAbs(nowDragged - dragVal) < 2);

    QString rep;
    rep += QStringLiteral("SCROLLPERSIST zoom=%1 vpW=%2 canvasW=%3 fits=%4 rangeX=%5..%6\n")
               .arg(zoom, 0, 'f', 3).arg(vpW).arg(m_canvasW).arg(fits ? 1 : 0).arg(rMin).arg(rMax);
    rep += QStringLiteral("  [LOI 2] keo nguoi dung=%1 -> sau updateScrollBars=%2 (cu ep ve giua=%3)  %4\n")
               .arg(before).arg(after).arg(center).arg(persistPass ? "PASS" : "FAIL");
    rep += QStringLiteral("  [lan dau] m_lastHRange=0 -> sau updateScrollBars=%1 (giua=%2)  %3\n")
               .arg(firstCenter).arg(center).arg(centerPass ? "PASS" : "FAIL");
    rep += QStringLiteral("  [LOI B.1 chua keo] vpW %1->%2, value=%3 (giua moi=%4, lech=%5px)  %6\n")
               .arg(vpW).arg(vpW2).arg(nowCentred).arg(center2)
               .arg(qAbs(nowCentred - center2)).arg(recentrePass ? "PASS" : "FAIL");
    rep += QStringLiteral("  [LOI B.2 da keo] vpW %1->%2, keo=%3 -> giu=%4 (lech=%5px)  %6\n")
               .arg(vpW).arg(vpW2).arg(dragVal).arg(nowDragged)
               .arg(qAbs(nowDragged - dragVal)).arg(keepPass ? "PASS" : "FAIL");
    // Do luong LOI A da CHAP NHAN (khong sua): policy doi o dau ham nen o luot chuyen tiep
    // lot<->khong-lot range doc lech ~17px, roi tu lanh o lan resize/zoom ke tiep. Chi chay
    // khi argv co "real"; IN so do, KHONG tinh PASS/FAIL.
    if (probeRealWindow) {
        ContinuousView wv;
        wv.resize(1600, 1000);          // co cua so: viewport se bi thanh cuon an 17px
        wv.show();
        QCoreApplication::processEvents();
        wv.setDocument(m_doc, nullptr, nullptr, nullptr);
        QCoreApplication::processEvents();
        const int vpWr0 = wv.viewport()->width();
        // Doi luong: day trang = scrollY + vpH (rect page bottom TINH TU scrollY). Neu range
        // ghi thieu/dua 17px (LOI A) thi khi dung tro lai (fits=0) khong dat duoc dong cuoi
        // vao mep duoi => lech khac 0. So nay duoc CHAP NHAN, khong phai tieu chi nghiem thu.
        auto bottomResidual = [&]() {
            const int vpHl = wv.viewport()->height();
            return qAbs((wv.verticalScrollBar()->value() + vpHl) - wv.m_canvasH);
        };
        wv.setZoom(zoom * 0.30);       // LOT: range ep 0, viewport CAO hon (thanh an)
        QCoreApplication::processEvents();
        const int vpHrShrink = wv.viewport()->height();
        wv.setZoom(zoom);              // KHONG LOT: day la luot chuyen tiep
        QCoreApplication::processEvents();
        wv.scrollToPage(0);
        QCoreApplication::processEvents();
        const int vpHrGrow = wv.viewport()->height();
        wv.verticalScrollBar()->setValue(wv.verticalScrollBar()->maximum());
        const int botTransition = bottomResidual();
        wv.setZoom(zoom * 0.30);
        QCoreApplication::processEvents();
        wv.setZoom(zoom);
        QCoreApplication::processEvents();
        wv.scrollToPage(0);
        QCoreApplication::processEvents();
        wv.verticalScrollBar()->setValue(wv.verticalScrollBar()->maximum());
        const int botAgain = bottomResidual();
        rep += QStringLiteral("  [LOI A cua so that — CHAP NHAN] vpW=%1 vpH lot=%2 vpH khong-lot=%3 "
                              "| day sau chuyen tiep lech=%4px / %5px (tu lanh o lan sau, khong tinh PASS/FAIL)\n")
                   .arg(vpWr0).arg(vpHrShrink).arg(vpHrGrow).arg(botTransition).arg(botAgain);
    }
    return rep;
}

void ContinuousView::requestVisiblePages()
{{ QElapsedTimer _e; _e.start(); 
    { QElapsedTimer _e; _e.start(); 
        { QElapsedTimer _e; _e.start(); 
            
                if (!m_renderer || m_pageCount == 0) {
                    qDebug() << "[perf] cont SKIP requestVisiblePages reason=noDoc";
                    return;
                }
                if (m_zooming) {
                    qDebug() << "[cont] SKIP request — dang zoom";
                    return;
                }
            
                int primary = pageAtCenter();
                bool primaryChanged = (primary != m_primaryPage
                                       || qAbs(m_zoom - m_lastRequestZoom) >= 1e-9);
            
if (primaryChanged) {
                      // 🔴 VIỆC 2 (SPEC_SMOOTH_123 31/08) — thay huy SACH bang huy TUNG TRANG.
                      // Luc mo file bo cuc dung dan (0 -> N trang) nen pageAtCenter() nhay lien
                      // tuc (do 12 lan doi y trong vai giay dau). Ban cu goi cancelContinuous()
                      // moi lan doi — vua xoa hang doi VUA giet render DANG CHAY — nen app khong
                      // bao gio ve xong. Gio: chi huy nhung trang DANG RENDER ma KHONG con nhin
                      // thay (tra khe ve), trang con visible thi GIU. Phai lam CUNG LUC voi viec
                      // nang kMaxContinuousRenders (2 -> 6) — lam mot minh se hong: khong huy thi
                      // 2 khe cu bi trang cu chiem, moi trang moi bi tu choi (CEO da thu, 0 anh).
                      if (m_renderer) {
                          const bool zoomChanged = (qAbs(m_zoom - m_lastRequestZoom) >= 1e-9);
                          if (zoomChanged) {
                              // Doi ZOOM: anh cu sai do phan giai — phai giet that.
                              m_renderer->cancelContinuous();
                              qDebug().noquote() << "[cont] huy HET — zoomDoi=" << zoomChanged;
                          } else {
                              // Cuon (trang chinh doi): chi huy trang dang render khong con
                              // visible, giu trang con nhin thay (bo di khe chong nhau).
                              int nCancelled = 0;
                              for (int p = 0; p < m_pageCount; ++p) {
                                  if (!pageVisible(p) && m_renderer->isContinuousPageActive(p)) {
                                      m_renderer->cancelContinuousPage(p);
                                      m_pendingRenderScale.remove(p);
                                      m_continuousRequested.remove(p);
                                      ++nCancelled;
                                  }
                              }
                              qDebug().noquote() << "[cont] huy theo trang n=" << nCancelled
                                                 << "trangCu=" << m_primaryPage
                                                 << "conHien=" << (m_primaryPage >= 0 && m_primaryPage < m_pageCount
                                                                   && pageVisible(m_primaryPage));
                          }
                      }
                      m_pendingRenderScale.clear();
                      qDebug() << "[perf] cont primary=" << primary << "zoom=" << m_zoom;
                      m_primaryPage = primary;
                      {   // DE 25/12 18h28 (B): do thoi gian dung yen truoc lan doi trang nay
                          const qint64 nowPrim = QDateTime::currentMSecsSinceEpoch();
                          m_primaryIdleMs = m_primarySetMs ? nowPrim - m_primarySetMs : 1000000;
                          m_primarySetMs = nowPrim;
                      }
                     m_lastRequestZoom = m_zoom;
                      m_primaryRequested = false;
                      m_retryTimer->setProperty("tries", 0);   // V2: luot xem trang moi = ngan sach thu lai moi
                      m_retryTimer->start();
                      syncUrgentPrimary();   // L18: trang moi dang cho anh => thumbnail phai nhuong
                     m_contSettleTimer->stop();
                     m_cacheProbed.clear();
            
                    // Step a: primary page already determined (primary).
                    //
                    // Step b: try cache first — same pattern as single-mode:
                    // requestFromCacheOnly → if hit, image served immediately (synchronous
                    // signal), no settle.
                    // Accept image at exact zoom match OR at full quality (kFullRenderMaxPx).
                    auto it = m_pageImages.find(primary);
                    if (it != m_pageImages.end()) {
                        auto zit = m_pageImageZoom.constFind(primary);
                        if (zit != m_pageImageZoom.constEnd()) {
                            double storedZoom = zit.value();
                            double maxDim = qMax(m_pageSizePt[primary].width(), m_pageSizePt[primary].height());
                            double maxResZoom = (m_renderer ? m_renderer->fullQCapPx(primary, maxDim)
                                                             : PdfRenderer::kFullRenderMaxPx) / qMax(maxDim, 1.0);
                            if (pageImageMatchesZoom(primary)
                                && (qAbs(storedZoom - m_zoom) < 1e-9
                                    || (maxDim > 0 && storedZoom >= maxResZoom * 0.9))) {   // L31b: dung sai 0,9
                                // Reuse only sampling prepared for this display zoom,
                                // at the requested scale or the renderer's quality cap.
                                m_continuousRequested.remove(primary);
{ QElapsedTimer _q; _q.start(); requestNeighborPages(); const qint64 _n=_q.elapsed(); if(_n>15) qDebug().noquote()<<"[scrollms] requestNeighborPages ms="<<_n; }
                                goto evict;
                            }
                        }
                    }
                    if (vectorWillRender(primary)) {
                        qDebug() << "[cont] skip raster request (vector lo) page=" << primary;
{ QElapsedTimer _q; _q.start(); requestNeighborPages(); const qint64 _n=_q.elapsed(); if(_n>15) qDebug().noquote()<<"[scrollms] requestNeighborPages ms="<<_n; }
                        goto evict;
                    }
                    bool _hit; { QElapsedTimer _q; _q.start(); _hit = m_renderer->requestFromCacheOnlyForContinuous(primary, m_zoom); const qint64 _n=_q.elapsed(); if(_n>15) qDebug().noquote()<<"[scrollms] cacheProbe PRIMARY ms="<<_n; }
                    if (_hit) {
                        // Cache hit → image arrives synchronously via continuousPageReady
                        // handler, which calls requestNeighborPages for us.
                        m_continuousRequested.remove(primary);
                        // After cache, check if the returned image matches zoom exactly.
                        // If not (e.g. full-quality at different scale), we still accept it
                        // but the settle timer below handles re-render if needed.
                        auto zit = m_pageImageZoom.constFind(primary);
                        if (zit != m_pageImageZoom.constEnd()
                            && qAbs(zit.value() - m_zoom) >= 1e-9) {
                            // 🔴 LƯỢT 31b (reviewer mục 2): renderedScale giờ là kích thước
                            // THẬT của ảnh. Ảnh DƯỚI zoom cần (vd 357px mở lại, zoom 200%)
                            // chỉ là ảnh tạm ⇒ PHẢI lên lịch settle vẽ lại nét (renderer sẽ
                            // vượt cache mem vì memScale < cần). Ảnh >= zoom cần ⇒ đã nét.
                            if (zit.value() < m_zoom * 0.9) {
                                qDebug().noquote() << "[cont] cache-hit anh tam duoi zoom page=" << primary
                                                   << "scale=" << zit.value() << "zoom=" << m_zoom
                                                   << "— hen settle ve net";
                                m_contSettleTimer->start();
                            }
 { QElapsedTimer _q; _q.start(); requestNeighborPages(); const qint64 _n=_q.elapsed(); if(_n>15) qDebug().noquote()<<"[scrollms] requestNeighborPages ms="<<_n; }
                        }
                        goto evict;
                    }
            
                    // Step c: cache miss → record probe (skip re-probe) and start settle timer
                    m_cacheProbed[primary] = m_zoom;
                    qDebug() << "[perf] cont primary cache miss page=" << primary
                             << "— starting 400ms settle";
                    m_vecBuildArmed = false;   // dang cuon => cam dung vector
                    // ── TR-AG4 (08/11/2026): TRANG ĐẦU CỦA TÀI LIỆU MỚI VẼ NGAY ──
                    // Không có thao tác cuộn nào để debounce; settle chỉ làm chậm
                    // 120–400 ms (đo TR-AG2 §4.1: 126 ms). Ép interval về 0 thay vì
                    // tin `m_contSettleTimer` đang mang interval nào (setZoom đã đổi
                    // nó thành 120 ms). Các lượt sau vẫn debounce như cũ.
                    if (m_firstRasterPending) {
                        // KHÔNG hạ cờ ở đây: đồng hồ có thể bắn khi tài liệu CHƯA
                        // gắn xong ("cont SKIP page=… reason=noDoc") ⇒ hạ sớm là mất
                        // tác dụng. Cờ chỉ hạ ở handler settle, lúc THẬT SỰ đặt lệnh vẽ.
                        qDebug() << "[perf] cont settle NON ly do=trang-dau page=" << primary;
                        m_contSettleTimer->start(0);
                    } else if (m_freshDocument) {
                        m_freshDocument = false;
                        qDebug() << "[perf] cont settle NON ly do=doc-moi page=" << primary;
                        m_contSettleTimer->start(1);
                    } else if (m_primaryIdleMs >= 400) {
                        // DE 25/12 18h28 (B): trang dung yen >= 400 ms truoc khi chuyen toi ⇒ ve ngay, khong cho settle 400 ms.
                        // Chuyen trang lien tiep (< 400 ms) van settle nhu cu.
                        qDebug() << "[perf] cont settle NON ly do=dung-yen page=" << primary;
                        m_contSettleTimer->start(0);
                    } else
                        m_contSettleTimer->start();
                }
            
            evict:
                // Always bound RAM: drop pages outside a small window around visible range.
                // T17 (GOP 18/12): tim dai trang nhin thay bang nhi phan (visiblePageYRange), khong quet tu trang 0.
                // Cung ket qua voi vong cu: pageVisible(i) ⇔ bottom > scrollY && top < scrollY+vpH.
                int first = -1, last = -1;
                {
                    const int sy = verticalScrollBar()->value();
                    const auto yrEvict = visiblePageYRange(sy, sy + viewport()->height());
                    if (yrEvict.first < yrEvict.second) { first = yrEvict.first; last = yrEvict.second - 1; }
                }
                // 🔴 LƯỢT 31 (A3): báo renderer cửa sổ trang ĐANG HIỂN để evictCache
                // bảo vệ cả cửa sổ (±2), không chỉ m_currentPage — Continuous hiển
                // nhiều trang một lúc.
                if (m_renderer && first >= 0) m_renderer->setViewportRange(first, last);
                // Chi giu vung nhin +-1 trang. Trang A1 render o 4000 px ton ~43 MB/anh, giu +-4
                // la ~450 MB chi rieng kho nay => tien trinh phinh qua 2 GB va Windows bat dau trao
                // bo nho ra dia, do chinh la cai "Not Responding" khi cuon.
                // T7 (DE 18/12): ±1 trang đúng như chú thích; 0 làm cuộn ngược phải vẽ lại trang vừa rời khỏi khung.
                const int kKeepMargin = 1;
                int keepFirst = qMax(0, first - kKeepMargin);
                int keepLast  = qMin(m_pageCount - 1, last + kKeepMargin);
                for (auto it = m_pageImages.begin(); it != m_pageImages.end(); ) {
                    // DE 09h00+: trang NANG giu anh (worker ve ton 10-20 s; bo ra la zoom ra phai cho lai).
                    const bool keepHeavy = m_renderer && PdfRenderer::heavyWorkerEnabled() && m_renderer->pageIsHeavy(it.key());
                    if ((it.key() < keepFirst || it.key() > keepLast) && !keepHeavy) {
                        m_continuousRequested.remove(it.key());
                        m_pendingRenderScale.remove(it.key());
                        m_pageImageZoom.remove(it.key());
                        m_pageImageViewZoom.remove(it.key());
                        m_pageImageContentHash.remove(it.key());
                        m_pageImageAnnotRev.remove(it.key());
                        ++m_contStoreGen[it.key()];   // LƯỢT 37: trang bi don kho ⇒ thu nhỏ nền đang
                                                      // bay cho no khong duoc ghi nguoc lai (cung
                                                      // nguyên nhân như doi tai lieu).
                        m_pageImageStale.remove(it.key());
                        if (tr::editphase::enabled()) tr::editphase::mark("cont-sweep-drop-image",0,0,it.key(),0);
                        it = m_pageImages.erase(it);
                    } else {
                        ++it;
                    }
                }
                // 🔴 VIỆC 3 (SPEC_SMOOTH_123 31/08): KHONG BAO GIO ve o trong.
                // Trang visible chua co noi dung (chua co anh to, chua co lop vector,
                // chua co ban tho) → xin THUMBNAIL ngay (bac 0, re ~200-500ms) de ve
                // de. Khong phai doi render day du (1.300-4.900 ms/trang) moi co hinh.
                for (int i = first; i <= last && i >= 0; ++i) {
                    if (i < 0 || i >= m_pageCount) continue;
                    const bool hasImg = m_pageImages.contains(i);
                    const bool hasVector = (m_vecStore->constFind(i) != m_vecStore->constEnd()
                                            && *m_vecStore->constFind(i)
                                            && (*m_vecStore->constFind(i))->isReady()
                                            && (*m_vecStore->constFind(i))->isComplete()
                                            && !rasterOnlyApplies(i));
                    bool hasLow = m_pageLowRes.contains(i);
                    if (!hasImg && !hasVector && !hasLow) {
                        if (m_renderer) {
                            const QImage bc = m_renderer->bestCachedForPage(i);
                            if (!bc.isNull()) {
                                setPageLowRes(i, bc);
                                hasLow = true;
                            }
                        }
                        // DE 25/12 (muc 3): trang cho noi dung moi ⇒ khong thumbnail.
                        if (!hasLow && !m_contentAwait.contains(i) && !tileViewFlagOn())   // TileView: khong thumbnail ca trang
                            emit needThumbnail(i);
                    }
                }
        const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] requestVisiblePages ms="<<_m;
        }
    const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] requestVisiblePages ms="<<_m;
    }
const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] requestVisiblePages ms="<<_m;
}}

void ContinuousView::requestNeighborPages()
{
    if (tileViewOn()) return;   // DE 26/12 11h25: TileView bat ⇒ khong xin trang ke can bang duong cu (PDFium ve ca trang)
    if (m_zooming) {
        qDebug() << "[cont] SKIP requestNeighborPages — dang zoom";
        return;
    }
    // Neighbors (primary ±1) are requested AFTER primary is done, using the
    // non-cancellable requestPageForContinuous path. Never before primary.
    if (m_primaryPage < 0) return;
    // [zoomms] Trang lan can nang (vd. form 839k object) giu khoa PDFium 7-14 s luc render
    // prefetch; neu bat dau ngay sau mo tep, nut zoom dau tien se bi cho. Hoan prefetch
    // cho toi khi 2 s khong co zoom/cuon; khong prefetch khi dang zoom Continuous chua net.
    if (contZoomPendingNow()) return;
    // Chi prefetch khi nguoi dung RANH: cach nut Ctrl+cuon gan nhat it nhat 3 s. Neu chua, hen lai
    // dung luc du 3 s (khong huy: prefetch van xay ra, chi lui ra sau cum zoom).
    {
        // Chi MOT timer hen lai tai mot thoi diem: nhieu lan goi trong khoang hoan (cuon, ve lai)
        // khong duoc chong timer. Co s_neighborHenPending xoa khi timer chay.
        static bool s_neighborHenPending = false;
        static bool s_openDeferDone = false;
        const qint64 sinceZoom = s_zoomWheelT0 > 0 ? QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0 : 1LL << 40;
        int waitMs = 0;
        if (!s_openDeferDone) {
            s_openDeferDone = true;     // hoan 2 s MOT LAN sau khi mo tep
            waitMs = 2000;
        } else if (sinceZoom < 3000) {
            waitMs = static_cast<int>(3000 - sinceZoom);
        }
        if (waitMs > 0) {
            if (!s_neighborHenPending) {
                s_neighborHenPending = true;
                QTimer::singleShot(waitMs, this, [this] {
                    s_neighborHenPending = false;
                    requestNeighborPages();
                });
                qDebug() << "[zoomms] neighbor prefetch HOAN" << waitMs << "ms";
            }
            return;
        }
    }
    int pages[] = {m_primaryPage - 1, m_primaryPage + 1};
    // [zoomms] TR_SKIP_HEAVY_NEIGHBOR=1: khong prefetch trang lan can DA BIET la nang (form 839k):
    // moi lan prefetch lai giu s_pdfiumMutex ~8 s trong mot FPDF_RenderPageBitmap_Start. Mac dinh TAT.
        static const bool skipHeavyNeighbor = qEnvironmentVariableIntValue("TR_SKIP_HEAVY_NEIGHBOR") > 0;
    // [zoomms] TR_NEIGHBOR_AFTER_PRIMARY=1: chua nap lan can khi trang chinh chua net o zoom hien tai.
    // Trang lan can (form 839k) giu s_pdfiumMutex vai giay ⇒ chan trang chinh. Mac dinh TAT (chua do).
    static const bool neighborAfterPrimary = qEnvironmentVariableIntValue("TR_NEIGHBOR_AFTER_PRIMARY") > 0;
    if (neighborAfterPrimary && m_primaryPage >= 0 && !pageImageMatchesZoom(m_primaryPage)) {
        qDebug() << "[zoomms] neighbor WAIT primary not sharp page=" << m_primaryPage;
        return;
    }
    for (int i : pages) {
        if (i < 0 || i >= m_pageCount) continue;
        if (!pageVisible(i)) continue;
        if (skipHeavyNeighbor && m_renderer && m_renderer->pageIsHeavy(i)) {
            qDebug() << "[zoomms] neighbor SKIP heavy page=" << i;
            continue;
        }
        // [zoomms] TR_NEIGHBOR_NEEDS_COUNT=1: khong nap trang lan can CHUA DEM object (co the la form 839k giu
        // s_pdfiumMutex ~4-8 s trong FPDF_LoadPage). Mac dinh TAT.
        static const bool neighborNeedsCount = qEnvironmentVariableIntValue("TR_NEIGHBOR_NEEDS_COUNT") > 0;
        if (neighborNeedsCount && m_renderer && !m_renderer->pageObjectCountKnown(i)) {
            qDebug() << "[zoomms] neighbor SKIP uncounted page=" << i;
            continue;
        }
        if (vectorWillRender(i)) {
            qDebug() << "[cont] skip raster request (vector lo) page=" << i;
            continue;
        }
        if (m_pageImages.contains(i))
            continue;
bool _hit; { QElapsedTimer _q; _q.start(); _hit = m_renderer->requestFromCacheOnlyForContinuous(i, m_zoom); const qint64 _n=_q.elapsed(); if(_n>15) qDebug().noquote()<<"[scrollms] cacheProbe NEIGHBOR ms="<<_n; }
         if (_hit)
             continue;
        if (!m_continuousRequested.contains(i)) {
            qDebug() << "[perf] cont neighbor request page=" << i << "zoom=" << m_zoom;
            requestContinuousRender(i, m_zoom);
            m_continuousRequested.insert(i);
        }
    }
}

void ContinuousView::syncUrgentPrimary()
{
    // 🔴 0928 LƯỢT 18 (VIỆC 2): cho hang doi thumbnail biet trang nao cua TAB DANG
    // XEM dang cho anh nen — do log r17: thumbnail trang 3 giu khoa 1335 ms
    // (FPDF_LoadPage pool handle) dung luc render trang 3 can khoa => no dung chai
    // tu lat 3797 ms sang 5233 ms. Thu truong so: day la SO TRANG, khong kem tai
    // lieu — an toan vi hang doi thumbnail chi chay cho tab dang xem (L16 dong bang
    // tab nen), va gia tri cu bi tran nhoi doi 5 s o phia worker.
    auto& g = g_pdfiumUrgentPage();
    // vectorWillRender: trang do lop vector ve, raster KHONG bao gio ve => khong duoc
    // gi thumbnail mai mai (bang 5 s o worker chi la phep bua, day moi la dung).
    const bool waiting0 = m_primaryPage >= 0 && !m_pageImages.contains(m_primaryPage)
                         && !vectorWillRender(m_primaryPage);
    // CEO 25/12 19h28 (2): vùng nét của trang chính đang bay ⇒ không đặt cờ khẩn (vùng nét không bị
    // ngủ chờ ảnh cả trang). Về rồi onRegionReady gọi lại hàm này.
    const bool sharpFlying = m_sharpFlightPage == m_primaryPage
                             && QDateTime::currentMSecsSinceEpoch() - m_sharpFlightMs < 2000;
    const bool waiting = waiting0 && !sharpFlying;
    if (isVisible()) {
        if (waiting)
            g_pdfiumUrgentPageDeadline().store(QDateTime::currentMSecsSinceEpoch() + 5000,
                                               std::memory_order_release);   // L19: trần 5 s TINH TU LUC primary bat dau cho
        g.store(waiting ? m_primaryPage : -1, std::memory_order_release);
        // 🔴 LƯỢT 33f (mục 2): ghi token doc — cửa sổ này là của tab HIỆN HÀNH,
        // trang hiển thị cùng doc KHÔNG được nhường cho nó (chỉ tab khác nhường).
        if (waiting)
            g_pdfiumUrgentDoc().store(m_doc ? (uintptr_t)m_doc->raw() : 0,
                                      std::memory_order_release);
        return;
    }
    // View an (tab nen): chi don dung phan cua minh, khong lot cua tab dang nhin.
    if (waiting) return;
    int expect = m_primaryPage;
    g.compare_exchange_strong(expect, -1, std::memory_order_acq_rel);
}

bool ContinuousView::pageImageMatchesZoom(int page) const
{
    // A display-sized raster is only a placeholder after zoom changes. Having
    // enough pixels does not preserve text sampling when it is scaled again.
    return qAbs(m_pageImageViewZoom.value(page, -1.0) - m_zoom) < 1e-9;
}

bool ContinuousView::imageAtViewScale(int page) const
{
    return pageImageMatchesZoom(page);
}

void ContinuousView::serviceImgDebt()
{
    if (tileViewOn()) return;   // DE 26/12 00h58 (muc 1): TileView lo hinh, khong xin lai anh lon bang duong cu
    // DE 24/12 19h40: xin lai anh lon cho trang con no. Moi trang: xong (co anh lon o zoom hien tai) ⇒ go;
    // khong con nhin thay ⇒ go (trang tu xin khi cuon toi); dang co yeu cau cho ⇒ cho; het 3 lan ⇒ go.
    if (m_imgDebt.isEmpty() || !m_renderer || !m_doc) return;
    // DE 24/12 22h10 b: Edit con cho khoa ⇒ chua xin lai, cho timer ke tiep (no khong bi mat).
    if (editPendingNow()) { if (!m_imgDebtTimer->isActive()) m_imgDebtTimer->start(); return; }
    const int vy0 = verticalScrollBar()->value(), vy1 = vy0 + viewport()->height();
    const QList<int> pages = m_imgDebt.keys();
    for (int page : pages) {
        ImgDebt d = m_imgDebt.value(page);
        const auto src = m_pageSrcScale.value(page);
        const bool got = m_pageImages.contains(page) && !m_pageImageStale.contains(page)
                         && src.first >= d.targetScale - 1e-9 && qAbs(src.second - m_zoom) < 1e-9
                         && qAbs(m_pageImageViewZoom.value(page, -1.0) - m_zoom) < 1e-9;
        if (qAbs(d.zoom - m_zoom) > 1e-9 || got) { m_imgDebt.remove(page); continue; }
        const int pT = pageTopY(page), pB = pT + pageH(page);
        if (pB < vy0 || pT > vy1 || d.tries >= 3) { m_imgDebt.remove(page); continue; }
        if (m_continuousRequested.contains(page) || m_pendingRenderScale.contains(page)) continue;
        d.tries++;
        m_imgDebt[page] = d;
        qDebug().noquote() << "[debt] xin lai anh lon page=" << page << "lan=" << d.tries << "scale=" << d.targetScale;
        // Ve CA TRANG o ti le nguon, KHONG qua duong vung nhin (vung o ti le khac zoom bi onRegionReady bo: zoomMismatch).
        m_pendingRenderScale.insert(page, d.targetScale);
        m_renderer->requestPageForContinuous(page, d.targetScale * devicePixelRatioF(), 0);
    }
    if (!m_imgDebt.isEmpty() && !m_imgDebtTimer->isActive()) m_imgDebtTimer->start();
}

void ContinuousView::requestContinuousRender(int page, double scale)
{
    if (tileViewOn()) return;   // DE 26/12 00h58: TileView dang bat ⇒ khong ve ca trang bang duong cu
    if (tileDiagOn())
        qInfo().noquote()<<"[zoomreq] requestContinuousRender page="<<page<<"scale="<<scale<<"renderer="<<(m_renderer!=nullptr)<<"doc="<<(m_doc!=nullptr);
    if (!m_renderer || !m_doc) return;
    // DE 24/12 12h35: trang da duoc ve LON roi thu nho (phaiNho) o cung zoom ⇒ xin lai o dung tỉ lệ lon do,
    // de ảnh về đúng đường thu nho mượt như lần mở đầu (không vẽ thẳng ở tỉ lệ nhỏ ⇒ không đậm).
    // DE 24/12 20h50 (A): da nang len ti le lon ⇒ di THANG duong ca trang (khong vao nhanh vung nhin: vung o ti le
    // khac zoom bi onRegionReady bo, zoomMismatch).
    bool bigUpgraded = false;
    // DE 25/12 16h27 (N1): lop net DUNG m_zoom×dpr cung phien ban noi dung thi KHONG keo anh lon 4000 px
    // (no co xuong va ghi de len lop net ⇒ nét thành xám sau xoá/hoàn tác).
    const bool sharpCurrent = sharpCurrentFor(page);
    if (auto bit = m_contBigScale.constFind(page); bit != m_contBigScale.constEnd() && !sharpCurrent
        && qAbs(bit->second - m_zoom) <= 1e-9 && qAbs(scale - m_zoom) <= 1e-9 && bit->first > scale * 1.5) {
        qDebug().noquote() << "[perf] cont re-request at big scale page=" << page << "scale=" << bit->first << "was=" << scale;
        scale = bit->first;
        bigUpgraded = true;
    }
    // DE 20/12 (YEU_CAU_ZOOM_1220 buoc a): dem theo trang moi lan xin ve ca trang khi zoom. Chi log, khong doi hanh vi.
    if (tileDiagOn()) {
        qDebug().noquote() << "[zoomcnt] requestContinuousRender page=" << page << "scale=" << scale
                           << "objs=" << m_renderer->pageObjectCount(page) << "heavy=" << m_renderer->pageIsHeavy(page);
        // DE 21/12: lan dau chua biet so object trang ⇒ trang nang bi coi la nhe, di duong ve ca trang (~3-4 s).
        if (!m_renderer->pageObjectCountKnown(page))
            qDebug().noquote() << "[coldcount] page=" << page << "chua biet so object (lan dau)";
    }
    // DE 20/12 (thu nghiem TR_HEAVY_VIEW_ONLY=1, mac dinh TAT): trang nang khong xin ve CA TRANG (~1,4 s PDFium)
    // ma chi xin VUNG NHIN qua requestRegionOrCache (ghep o kim tu thap neu co). Vung = giao viewport voi trang.
    // DE 20/12 17h (do HV warm/cold, BAO_CAO_ZOOM_1220): mac dinh BAT (trang nang di duong vung nhin,
    // o thieu di tile-server). TR_HEAVY_VIEW_ONLY=0 de tat.
    static const bool heavyViewOnly = qEnvironmentVariableIsSet("TR_HEAVY_VIEW_ONLY")
        ? qEnvironmentVariableIntValue("TR_HEAVY_VIEW_ONLY") > 0 : true;
    // DE 21/12 (TR_COLD_REGION): trang CHUA biet so object (lan dau sau mo tep) coi la nang
    // ⇒ di duong vung nhin, khong ve ca trang (PdfRenderer::isHeavyPage cung mac dinh "nang").
    // DE 22/12: mac dinh BAT (gốc khung max: pageIsHeavy=false khi objs=0 ⇒ ve ca trang 8-13 s). TR_COLD_REGION=0 de tat.
    static const bool coldRegion = !qEnvironmentVariableIsSet("TR_COLD_REGION")
        || qEnvironmentVariableIntValue("TR_COLD_REGION") > 0;
    const bool unknownCount = coldRegion && page >= 0 && !m_renderer->pageObjectCountKnown(page);
    // DE 20/12 18h10: trang nang co DU o cache cho ca trang o muc scale nay ⇒ ghep vung nhin tu cache,
    // KHONG xin PDFium ve ca trang (ProgressiveRenderTask giu s_pdfiumMutex 10+ s khi mo tep).
    // Chi doc dia; cache chua du thi giu nguyen duong cu.
    const bool wholeCached = page >= 0 && scale > 0.0 && wholePageCachedAt(page, scale);
    if (!bigUpgraded && (heavyViewOnly || unknownCount || wholeCached) && page >= 0
        && (m_renderer->pageIsHeavy(page) || unknownCount || wholeCached) && scale > 0.0) {
        const int pL = pageLeftX(page), pT = pageTopY(page);
        const int sx = horizontalScrollBar()->value(), sy = verticalScrollBar()->value();
        const int vx0 = qMax(sx, pL), vy0 = qMax(sy, pT);
        const int vx1 = qMin(sx + viewport()->width(), pL + pageW(page));
        const int vy1 = qMin(sy + viewport()->height(), pT + pageH(page));
        if (vx1 > vx0 && vy1 > vy0) {
            const QRect regionPx(vx0 - pL, vy0 - pT, vx1 - vx0, vy1 - vy0);
            requestRegionOrCache(page, scale, regionPx);
            return;
        }
    }
    // DE 20/12 16h58 (chan doan, khong doi hanh vi): trang nang roi xuong duong ve CA TRANG tren UI
    // (requestPageForContinuous) ⇒ ghi ly do (scale, zoom, trang chinh, dem object) de khoanh nguon net cham.
    if (tileDiagOn() && m_renderer->pageIsHeavy(page))
        qDebug().noquote() << "[heavyfall] page=" << page << "scale=" << scale << "zoom=" << m_zoom
                           << "primary=" << m_primaryPage << "objs=" << m_renderer->pageObjectCount(page)
                           << "hasImg=" << m_pageImages.contains(page);
    // DE 25/12 19h28 (B3 gay "hai ben cho nhau"): KHONG hoan ca trang de cho vung net bay. Vung net
    // khong con ngu cho anh ca trang (PdfRenderer RegionRenderTask), nen anh ca trang chay ngay.
    m_renderer->setPrimaryPageHint(m_primaryPage);   // DE 09h00+: trang dang xem khong bi day sang worker khi chua dem
    // [zoomms] TR_DEFER_HEAVY_ZOOM=1: dang zoom thi KHONG xin ve lai trang nang DA CO anh (anh cu van hien,
    // mo nhung khong trang). Trang nang giu s_pdfiumMutex vai giay; hoan toi khi zoom xong, roi hen lai.
    // Mac dinh TAT (chua do).
    static const bool deferHeavyZoom = qEnvironmentVariableIntValue("TR_DEFER_HEAVY_ZOOM") > 0;
    if (deferHeavyZoom && contZoomPendingNow() && m_pageImages.contains(page) && m_renderer->pageIsHeavy(page)) {
        qDebug() << "[zoomms] defer HEAVY page=" << page << "(zoom dang chay)";
        static bool s_heavyHenPending = false;
        if (!s_heavyHenPending) {
            s_heavyHenPending = true;
            QTimer::singleShot(400, this, [this] { s_heavyHenPending = false; requestVisiblePages(); });
        }
        return;
    }
    auto it = m_pendingRenderScale.constFind(page);
    if (it != m_pendingRenderScale.constEnd()) {
        const double pending = it.value();
        if (qAbs(pending - scale) < 1e-6) {
            qDebug().noquote() << QString("[cont] SKIP duplicate page=%1 scale=%2")
                                  .arg(page).arg(scale, 0, 'g', 10);
            return;
        }
        // Zoom doi trong luc dang render: huy ban yeu cau cu truoc (cung luc
        // huy het render continuous cu dang bay — khong de chong them ban moi
        // len ban cu). Sau do moi dat yeu cau moi theo scale moi.
        qDebug().noquote() << QString("[cont] zoom change cancels in-flight render page= %1 oldScale= %2 newScale= %3")
                              .arg(page).arg(pending, 0, 'g', 10).arg(scale, 0, 'g', 10);
        m_renderer->cancelContinuous();
        m_pendingRenderScale.clear();
    }
    m_pendingRenderScale.insert(page, scale);
    // 🔴 SUA 2026-08-31: khung nhin ve o `pageWpt * m_zoom * devicePixelRatioF()` (xem
    // `needW` dong ~306/424) nhung truoc day dat hang render CHI voi `scale` — thieu han
    // he so DPR => render 273px trong khi can 547px => phong len thanh MO CAM.
    // Truyen dung do phan giai thiet bi ma khung nhin se ve.
    // VIỆC 2: uu tien — trang dang xem + 1 trang moi phia lam TRUOC (prio=0), con lai sau.
    const int prio = (m_primaryPage >= 0 && page >= m_primaryPage - 1 && page <= m_primaryPage + 1) ? 0 : 2;
    m_renderer->requestPageForContinuous(page, scale * devicePixelRatioF(), prio);
}

bool ContinuousView::vectorWillRender(int pg) const
{
    // Muc 2.1/3.5 (nghiem thu 27/10): ban cu tra true khi trang LA raster-only (rasterOnlyApplies)
    // ma lop vector da san sang -> bo yeu cau raster, trong khi paintEvent KHONG ve vector cho trang
    // raster-only => o trang "Loading..." mai (vd: xem trang co comment ngoai o Fast, sang Quality ve markup, tro lai Fast).
    // Trang KHONG raster-only thi ban cu da tra false (raster van duoc xin nhu bay gio) => hanh vi
    // cua moi trang khac KHONG doi. Raster luon duoc xin.
    (void)pg;
    return false;
}

// TORREADER_CONT_RASTER=1 -> Continuous ve HOAN TOAN bang raster, bo han nhanh vector.
// Y tuong cua owner 31/08: Single da co san 3 lop (thumbnail / raster / vector GPU); raster
// von rat muot va nhanh, chi kem net o zoom 400-500%. Continuous chi can raster + xep N trang.
// Bo nhanh vector cung chan duong dung lop vector trong KHO CHUNG (m_vecStore ->
// DocTab::vecLayers) — chinh la thu
// da gay "hai kho vector" va markup mat trong Continuous.
bool ContinuousView::contRasterOnlyEnv()
{
    static const bool on = !qEnvironmentVariableIsEmpty("TORREADER_CONT_RASTER");
    return on;
}

bool ContinuousView::trangCanRaster(int pg) const
{
    if (!m_visualsSrc) return false;
    auto it = m_visualsSrc->constFind(pg);
    if (it == m_visualsSrc->constEnd()) return false;
    bool coThuOverlayKhongVe = false;
    for (const AnnotVisual& av : it.value())
        if (!av.paintByOverlay) { coThuOverlayKhongVe = true; break; }
    if (!coThuOverlayKhongVe) return false;
    // 🔴 2026-09-01: co LOP BU san sang thi khong can hy sinh nen vector nua — lop bu ve
    // chu thich (do PDFium dung, dung phong dung nen) de len tren nen vector.
    auto fl = m_fgnLayers.constFind(pg);
    if (fl != m_fgnLayers.constEnd() && *fl && (*fl)->isReady()
        && (*fl)->pageIndex() == pg && !(*fl)->image().isNull())
        return false;
    return true;
}

bool ContinuousView::vectorBuildBlocked(int pg) const
{
    if(m_renderer && m_renderer->isContentEditingPage(pg))return true;
    // CAU TRUC thuan: chan dung/xdp lop vector CHỈ vi env raster hoac trang nang bi ep
    // raster. KHONG nhuc den chu thich — nen vector phai dung duoc cho ca trang co comment
    // (comment do lop comment ve de len). Day la thu giup trang comment thoat ket raster.
    if (contRasterOnlyEnv()) return true;
    // DE 09h00+: trang NANG (da dem) khong dung FPDF_LoadPage o tien trinh chinh de dung lop vector
    // (VectorLayer::build ~3,3 s giu s_pdfiumMutex, log loadstack). Trang nang ve bang tien trinh con.
    if (PdfRenderer::heavyWorkerEnabled() && m_renderer && m_renderer->pageIsHeavy(pg)) return true;
    if (!m_rasterOnlyPages.contains(pg)) return false;
    if (m_renderer && m_renderer->pageObjectCount(pg) > kHeavyObjectThreshold)
        return false;
    return true;
}

bool ContinuousView::rasterOnlyApplies(int pg) const
{
    // ── LUAT VAY (owner chot 02/09, "mot nguon nhieu lop") — AP DUNG GIONG HET PdfGpuView.
    // Nen vector duoc dung khi: (a) co nen vector (khong bi chan cau truc) VA (b) hoac
    // overlay ve duoc het chu thich, hoac lop comment da san sang ve chu thich de len.
    // Trang co comment ma lop comment CHUA xong => tam ve raster (trangCanRaster true);
    // khi lop comment xong, setForeignAnnotLayer() bao ve lai => chuyen sang vector.
    // (Da go bo cay "cong" m_vecAnnotSafe cu: no ep trang co comment o lai raster VINH VIEN
    //  ma khong biet lop comment da san sang — chinh la nguyen nhan vectorPages=0.)
    if (vectorBuildBlocked(pg)) return true;
    return trangCanRaster(pg);
}

void ContinuousView::ensureVectorLayers()
{
    if (tileViewFlagOn()) return;   // TileView: khong dung lop vector
    if (contRasterOnlyEnv()) return;   // raster-only: khong dung lop vector nao ca
    // 🔴 GO BO 2026-08-31: dong `if (m_fastMode) return;` chan CHINH duong lam View Fast nhanh.
    // Owner hoi dung cho: "sao khong xem Single xu ly trang quai vat the nao ma nhanh vay".
    // Cau tra loi: Single dung LOP VECTOR GPU. Con View Fast thi tu loai bo no bang dong return
    // nay, chi con duong raster => phai ve lai 2,54 trieu doi tuong moi lan (do duoc 6-44 giay).
    // Ham nay CHI NAP tu cache .torvec (~46 ms, KHONG cham khoa PDFium) — xem TASK-START ben duoi;
    // khong co cache thi bo cuoc ngay, de raster lo. Nen no RE va AN TOAN, khong co ly do chan.
    // (Dong nay khong co trong cac ban luu 30/08 — them gan day, va chan nham ca duong NAP.)
    // Che do lien tuc CHI NAP lop vector tu cache .torvec (29-50 ms, khong dung PDFium).
    // KHONG BAO GIO dung moi o day: mot luot build om khoa PDFium vai giay va lam chet
    // ca duong raster (do 2026-08-23). Trang chua co cache thi cu de raster ve.

    if (!m_doc || m_pageCount == 0) return;
    // [zoomms] Lop vector KHONG duoc dung luc dang zoom Continuous chua net xong: luot build
    // giu s_pdfiumMutex (do: SCHEDULE pg=0 ngay nac zoom dau, lockwait 9,2 s tai VectorLayer::build
    // chan luot ve net). Hoan lai; het zoom (sharp ready) thi ensureVectorLayers() chay lai.
    // Mac dinh tat (TR_ZOOM_DEFER_VEC=1 bat).
    if (zoomDeferVecEnabled() && contZoomPendingNow()) return;
    // DE 18/12 (vcaller_1: 10–12 lan dung lop vector trang 0 ngay sau moi nac, nac sau huy): chi dung sau khi
    // yen ~1 s ke tu nac zoom cuoi. Mot hen lai duy nhat (khong chong nhieu timer trong luc cuon/zoom).
    if (zoomDeferVecEnabled()) {
        static bool s_vecQuietHen = false;
        const qint64 sinceWheel = s_zoomWheelT0 > 0 ? QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0 : 1LL << 40;
        constexpr qint64 kVecQuietMs = 1000;
        if (sinceWheel < kVecQuietMs) {
            if (!s_vecQuietHen) {
                s_vecQuietHen = true;
                QTimer::singleShot(kVecQuietMs - sinceWheel + 20, this, [this] {
                    s_vecQuietHen = false;
                    ensureVectorLayers();
                });
            }
            return;
        }
    }
    int center = pageAtCenter();
    // 🔴🔴 2026-09-20: DOI TRANG TRUNG TAM = xoa dau "da thu, khong co cache".
    // Ban va truoc bo quen dieu kien nay: mot trang lan can bi danh dau luc no chua phai
    // trang trung tam (choPhepDung=0, khong co .torvec) se mang dau MAI MAI, ke ca khi
    // nguoi dung cuon toi dung no ⇒ trang DANG XEM khong bao gio duoc dung lop vector.
    // Chi xoa khi center THAT SU doi, nen khi dung yen khong co lan clear nao (khong quay
    // lai vong lap ban). Cac lan clear khac: setZoom, settle timer, anh nen ve sau.
    if (center != m_vecTriedCenter) {
        m_vecTriedNoCache.clear();
        m_vecTriedCenter = center;
    }
    int lo = qMax(0, center - kKeepRadius);
    int hi = qMin(m_pageCount - 1, center + kKeepRadius);
    qDebug().noquote() << QString("[contvec] ENTER center=%1 lo=%2 hi=%3 layers=%4 building=%5 poolActive=%6 poolMax=%7")
                          .arg(center).arg(lo).arg(hi).arg(m_vecStore->size())
                          .arg(m_vecBuilding.size())
                          .arg(QThreadPool::globalInstance()->activeThreadCount())
                          .arg(QThreadPool::globalInstance()->maxThreadCount());
for (int pg = lo; pg <= hi; ++pg) {
        if (vectorBuildBlocked(pg)) {
            qDebug() << "[contvec] rasterOnly pg=" << pg;
            continue;
        }
        if (m_rasterOnlyPages.contains(pg))
            qDebug().noquote() << "[contvec] rasterOnly BO QUA - trang nang objects="
                               << (m_renderer ? m_renderer->pageObjectCount(pg) : 0)
                               << "pg=" << pg << "(uu tien hien trang)";
        if (m_vecStore->contains(pg) || m_vecBuilding.contains(pg)) {
            qDebug().noquote() << QString("[contvec] skip pg=%1 hasLayer=%2 isBuilding=%3")
                                  .arg(pg).arg(m_vecStore->contains(pg)).arg(m_vecBuilding.contains(pg));
            continue;
        }
        // 2026-09-20: KHONG in o day — dong nay chay MOI trang bi skip MOI nhip ensureVectorLayers
        // tren luong giao dien ⇒ phinh nhat ky. Chi in dung MOT LAN luc ghi dau (xem ben duoi).
        if (m_vecTriedNoCache.contains(pg)) continue;
        // 🔴 2026-09-20: chot `choPhepDung` PHAI chay TRUOC khi ghi m_vecBuilding/m_vecBuildStart
        // va cap phat QFutureWatcher. Neu dat sau, nhanh `continue` (khong co .torvec tren dia)
        // bo lai pg trong m_vecBuilding VINH VIEN: lambda `finished` la cho DUY NHAT xoa no,
        // ma lambda do khong bao gio chay vi w->setFuture() chua duoc goi
        // => trang bi chan dung lop vector mai mai (anh nhoe nang hon truoc khi va).
        const QString keyPath = m_vecKeyPath;
        const quint64 keyHash = m_vecKeyHash;
        // 🔴 2026-08-31: CHI trang TRUNG TAM moi duoc DUNG moi khi khong co cache.
        // Cac trang khac chi duoc NAP tu cache; khong co thi de raster lo.
        // Ly do gioi han 1 trang: moi lop vector cua trang nang ton 4,4 giay dung va 135 MB.
        // Cho ca 5 trang lan can cung dung la 22 giay + ~700 MB — khong kham noi.
        // 🔴🔴 SIET 2026-08-31 — DUNG THU TU: DAY DU-MA-MO TRUOC, NET SAU.
        // Do duoc tren file mo SACH (khong con dem): ban truoc do lao vao dung vector cho trang
        // quai vat chi 32 ms sau khi mo file, dung mat 6.226 ms, va thumbnail trang do mai
        // +6.710 ms moi len => nguoi dung ngoi nhin o TRONG gan 7 giay.
        // Nghich ly: chinh ban va "chon dung trang dang xem" gay ra — truoc do app tuong trang
        // chinh la trang 2 (trang nhe) nen thumbnail chay ve nhanh; nay no nhan dung trang nang.
        // ⇒ Chi dung vector khi: (a) cuon DA DUNG HAN (m_vecBuildArmed) VA (b) trang do DA co
        //    anh day du de nhin (thumbnail hoac anh raster). Net la viec LAM SAU, khong duoc
        //    tranh cho voi viec cho nguoi dung thay noi dung.
        const bool daCoGiDeNhin = m_pageLowRes.contains(pg) || m_pageImages.contains(pg);
        const bool choPhepDung = (pg == center) && m_vecBuildArmed && daCoGiDeNhin;
        if (!choPhepDung) {
            const QString cp = VectorCache::pathFor(keyPath, keyHash, pg);
            if (cp.isEmpty() || !QFile::exists(cp)) {
                qDebug().noquote() << "[contvec] SKIP pg=" << pg << "reason=noCacheFile choPhepDung=0";
                m_vecTriedNoCache.insert(pg);
                continue;
            }
        }
        m_vecBuilding.insert(pg);
        m_vecBuildStart.insert(pg, QDateTime::currentMSecsSinceEpoch());
        qDebug().noquote() << "[contvec] SCHEDULE pg=" << pg;
        auto layer = std::make_shared<VectorLayer>();
        auto* w = new QFutureWatcher<bool>(this);
        const int myGen = m_vecGen;
        connect(w, &QFutureWatcher<bool>::finished, this, [this, w, pg, layer, myGen] {
            if (myGen != m_vecGen || vectorBuildBlocked(pg)) {
                w->deleteLater();
                m_vecBuilding.remove(pg);
                m_vecBuildStart.remove(pg);
                m_vecTriedNoCache.remove(pg);
                return;
            }
            qDebug().noquote() << "[contvec] FINISHED pg=" << pg << " result=" << w->result();
            w->deleteLater();
            m_vecBuilding.remove(pg);
            m_vecBuildStart.remove(pg);
            const auto current = m_vecStore->value(pg);
            if (w->result()) {
                // A layer may have arrived from MainWindow while this cache read was in flight.
                if (!current || !current->isReady() || !current->isComplete())
                    m_vecStore->insert(pg, layer);
                m_vecTriedNoCache.remove(pg);
            }
            else if (!contZoomPendingNow()) { m_vecTriedNoCache.insert(pg); }
            qDebug().noquote() << "[cont] vecLayer" << (w->result() ? "READY" : "SKIP")
                               << "page=" << pg << "cached=" << m_vecStore->size();
            // Noi dung trang da san — bao MainWindow truoc (de push visuals + lay lop bu).
            if (w->result()) needAnnotVisuals(pg);
            viewport()->update();
        });
        FPDF_DOCUMENT docRaw = (m_doc && m_doc->isOpen()) ? m_doc->raw() : nullptr;
        // 🔴 0928 LƯỢT 22: token ĐĂNG KÝ LÚC SPAWN (UI thread) + RAII move —
        // beginClose thấy cả task còn xếp hàng trong m_vecPool.
        // 0928 LƯỢT 14: token sổ việc nền — PdfDocument::close()
        // chờ token này về 0 TRƯỚC FPDF_CloseDocument (4/4 minidump
        // LƯỢT 13 chết ở đúng chuỗi này).
        trdoc::Task task(docRaw, "VectorLayer::build/cont");
        w->setFuture(QtConcurrent::run(&m_vecPool, [layer, pg, keyPath, keyHash, choPhepDung, docRaw, this,
                                                    task = std::move(task)] {        { QElapsedTimer _e; _e.start();
                    { QElapsedTimer _e; _e.start();

                                    QElapsedTimer _t; _t.start();
                                    qDebug().noquote() << "[contvec] TASK-START pg=" << pg
                                                       << "keyPath=" << (keyPath.isEmpty() ? QStringLiteral("(RONG)") : keyPath)
                                                       << "keyHash=" << QString::number(keyHash, 16);
                                    // (thân lambda cũ khai báo Task tại đây — đã dời lên lúc spawn)
                                    // 1. Thu cache .torvec truoc: nap ~46 ms thay vi dung lai het vai giay.
                                    //    KHONG can khoa PDFium vi khong dong toi tai lieu.
                                    if (!keyPath.isEmpty() && VectorCache::tryLoad(*layer, keyPath, keyHash, pg)) {
                                        qDebug().noquote() << "[contvec] TASK-END pg=" << pg
                                                           << " ok= true src=cache ms=" << _t.elapsed();
                                        return true;
                                    }
                                    // 🔴 2026-08-31: khong co cache thi TRANG TRUNG TAM duoc DUNG moi.
                                    // Truoc day luon bo cuoc => Continuous KHONG BAO GIO co duong vector,
                                    // nen trang quai vat phai di raster (6-44 giay, lap di lap lai).
                                    // Chi dung cho MOT trang tai mot thoi diem, va chi khi cuon DA DUNG.
                                    // 🔴 2026-09-20: cau cu ghi "ham nay duoc goi tu contSettleTimer"
                                    // la SAI — truoc ban va, ensureVectorLayers() chi duoc goi tu
                                    // m_scrollTimer (~80 ms) va resizeEvent; contSettleTimer chi bat
                                    // m_vecBuildArmed + clear dau ma khong goi lai, nen settle xong
                                    // khong ai xep lich dung lop ⇒ trang nang chua cache dung yen mai
                                    // nhoe. Nay contSettleTimer da GOI ensureVectorLayers() ngay sau
                                    // vong needAnnotVisuals (tim m_contSettleTimer), nen cau nay moi dung.
                                    if (choPhepDung && docRaw) {
                                        // 0928 LUOT 13: vet huy theo lat — m_vecGen tang moi
                                        // lan doi trang trung tam; trang da roi o rong o giua
                                        // luc cuon thi build dung lai la viec thua.
                                        // CHI doc moc thoi (atomic); KHONG doc m_primaryPage
                                        // o luong nay — no la int thuan, doc la race moi.
                                        // Lua chon "trang nao dang xem" da nam trong choPhepDung
                                        // va duoc kiem lai tren luong giao dien o lambda finished.
                                        const int myGenW = m_vecGen.load(std::memory_order_acquire);
                                        const auto huy = [this, myGenW, &task] {
                                            return m_vecGen.load(std::memory_order_acquire) != myGenW
                                                || task.cancelled();
                                        };
                                        qDebug().noquote() << "[contvec] DUNG MOI pg=" << pg << " (trang trung tam)";
                                        // DE 18/12 (log vcaller_1: 9/10 lan dung den tu day, bat dau NGAY giua chuoi nac zoom):
                                        // tac vu da xep truoc khi zoom van dung khoa PDFium truoc khi bi huy o lat dau.
                                        // Kiem co zoom ngay truoc khi dung; khong danh dau "da thu" (de lan sau xep lai).
                                        if (zoomDeferVecEnabled() && contZoomPendingNow()) {
                                            qDebug().noquote() << "[contvec] BO DUNG (zoom dang cho net) pg=" << pg;
                                            return false;
                                        }
                                        const bool ok = layer->build(docRaw, pg, huy);
                                        qDebug().noquote() << "[contvec] TASK-END pg=" << pg
                                                           << " ok=" << ok << " src=build ms=" << _t.elapsed();
                                        return ok;
                                    }
                                    qDebug().noquote() << "[contvec] TASK-END pg=" << pg << " ok= false src=nocache ms=" << _t.elapsed();
                                    return false;
                                
                    const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] needAnnotVisuals ms="<<_m;
                    }
        const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] needAnnotVisuals ms="<<_m;
        }}));
    }
for (auto it = m_vecStore->begin(); it != m_vecStore->end(); ) {
            const int dist = qAbs(it.key() - center);
            // Viec C: trang nang phai DUNG MOI vai giay moi hien lai — noi long ban
            // kinh giu lop (dist > 3). Trang thong thuong van giu dist > 1 nhu cu.
            const int keep = (m_renderer
                              && m_renderer->pageObjectCount(it.key()) > kHeavyObjectThreshold)
                                 ? kHeavyKeepRadius : kKeepRadius;
            if (dist > keep) {
                qDebug().noquote() << "[cont] vecLayer EVICT page=" << it.key()
                                   << "dist=" << dist << ">" << keep
                                   << "remaining=" << m_vecStore->size() - 1;
                qDebug().noquote() << "[contvec] EVICT pg=" << it.key();
                it = m_vecStore->erase(it);
            } else {
                if (keep > kKeepRadius)
                    qDebug().noquote() << "[cont] vecLayer GIU trang nang pg=" << it.key()
                                       << "dist=" << dist;
                ++it;
            }
}
        evictForeignLayers();
        // Evict building and buildStart outside the window
        for (auto it = m_vecBuilding.begin(); it != m_vecBuilding.end(); ) {
            if (qAbs(*it - center) > kKeepRadius) {
                qDebug().noquote() << "[contvec] DROP-STALE pg=" << *it;
                m_vecBuildStart.remove(*it);
                it = m_vecBuilding.erase(it);
            } else {
                ++it;
            }
}
    }

void ContinuousView::buildPrimaryVectorLayer()
{
    if (tileViewOn()) return;   // DE 26/12 00h58: TileView lo ve, khong dung lop vector cua duong cu
    if (m_fastMode) return;
    if (!m_doc || m_pageCount == 0) return;
    const int pg = m_primaryPage;
    if (pg < 0 || pg >= m_pageCount) return;
    if (m_vecStore->contains(pg) || m_vecBuilding.contains(pg)) return;
    if (m_vecKeyPath.isEmpty()) return;
    // DE 18/12 (gốc nấc 827 ms, MANHOLE ab_40000_1): đường trang chính này KHÔNG qua cổng zoom của
    // ensureVectorLayers ⇒ dựng lớp vector (giữ khóa PDFium, 34 714 object) ngay lúc zoom chờ nét, và
    // downscale nền bị chậm 802 ms. Khi zoom đang chờ nét: hẹn lại sau, không dựng.
    if (zoomDeferVecEnabled() && contZoomPendingNow()) {
        if (m_vecBuildTimer) m_vecBuildTimer->start();
        return;
    }

    const int objs = m_renderer ? m_renderer->pageObjectCount(pg) : 0;

    m_vecBuilding.insert(pg);
    m_vecBuildStart.insert(pg, QDateTime::currentMSecsSinceEpoch());
    qDebug().noquote() << "[contvec] BUILD-PRIMARY pg=" << pg;

    auto layer = std::make_shared<VectorLayer>();
    auto* w = new QFutureWatcher<bool>(this);
    const int myGen = m_vecGen;
    connect(w, &QFutureWatcher<bool>::finished, this, [this, w, pg, layer, myGen] {
        if (myGen != m_vecGen) { w->deleteLater(); m_vecBuilding.remove(pg); m_vecBuildStart.remove(pg); return; }
        w->deleteLater();
        m_vecBuilding.remove(pg);
        m_vecBuildStart.remove(pg);
        if (w->result() && pg == m_primaryPage) {
            const auto current = m_vecStore->value(pg);
            if (!current || !current->isReady() || !current->isComplete())
                m_vecStore->insert(pg, layer);
            qDebug().noquote() << "[contvec] BUILD-PRIMARY READY pg=" << pg;
            needAnnotVisuals(pg);
            viewport()->update();
        }
    });
    FPDF_DOCUMENT d = m_doc->raw();
    const QString keyPath = m_vecKeyPath;
    const quint64 keyHash = m_vecKeyHash;
    // 🔴 0928 LƯỢT 22: token ĐĂNG KÝ LÚC SPAWN + RAII move (xem ensureVectorLayers).
    // 0928 LƯỢT 14: token sổ việc nền — xem ensureVectorLayers().
    trdoc::Task task(d, "VectorLayer::build/contPrimary");
    w->setFuture(QtConcurrent::run(&m_vecPool, [layer, d, pg, keyPath, keyHash, objs, this, myGen,
                                                task = std::move(task)] {
        QElapsedTimer t; t.start();
        // KHONG duoc khoa PDFium ben ngoai o day: VectorLayer::build() tu khoa va NHA
        // theo lat (xem VectorLayer.cpp dau ham). Om khoa ben ngoai la vo hieu hoa co
        // che nha-theo-lat => giu khoa PDFium vai giay => chet duong raster.
        // Viec A: TACH hai duong. Trang nang van duoc NAP CACHE .torvec (96 ms, khong
        // dong toi PDFium) — chi CAM DUNG MOI (vai chuc giay + om khoa).
        if (!keyPath.isEmpty() && VectorCache::tryLoad(*layer, keyPath, keyHash, pg)) {
            if (objs > kHeavyObjectThreshold)
                qDebug().noquote() << "[contvec] HEAVY nhung co cache -> nap pg=" << pg;
            qDebug().noquote() << "[contvec] BUILD-PRIMARY DONE pg=" << pg << " ok= true src=cache ms=" << t.elapsed();
            return true;
        }
        if (objs > kHeavyObjectThreshold) {
            // Trang nang MA KHONG co cache: bo cuoc, de raster/lowres lo.
            // Chi ap SKIP-HEAVY cho truong hop phai DUNG MOI — khong duoc build.
            qDebug().noquote() << "[contvec] SKIP-HEAVY pg=" << pg << " objects=" << objs;
            return false;
        }
        // 0928: trang chinh da bi bo roi trong khi build ⇒ dung o ranh giat lat.
        const auto huy = [this, myGen, &task] {
            return m_vecGen.load(std::memory_order_acquire) != myGen
                || task.cancelled();
        };
        const bool ok = layer->build(d, pg, huy);
        if (ok) VectorCache::trySave(*layer, keyPath, keyHash, pg);
        qDebug().noquote() << "[contvec] BUILD-PRIMARY DONE pg=" << pg << " ok=" << ok << " ms=" << t.elapsed();
        return ok;
    }));
}

void ContinuousView::setTool(PdfGpuView::ViewTool tool) {
    m_tool = tool;
    m_drawPage = -1;
    m_drawPoints.clear();
    m_selecting = false;   // huy vung chon dang keo khi doi cong cu
    m_selDragging = false;
    stopAutoScroll();
    if (tool != PdfGpuView::ViewTool::SelectText)
        clearTextSelectionInternal();
    // Chon markup: roi Pan thi bo chon (giong PdfGpuView doi tool xoa chon).
    if (tool != PdfGpuView::ViewTool::Pan) {
        m_hasSel = false;
        m_selPage = -1;
        clearDragTarget();
    }
    m_panning = false;
    updateViewCursor(m_lastHoverPos);
    viewport()->update();
}

void ContinuousView::setAllHighlights(const QHash<int, QList<QRectF>>& byPage,
                                      int currentPage, int currentIdxInPage) {
    m_highlightsByPage = byPage;
    m_highlightCurrentPage = currentPage;
    m_highlightCurrentIdx  = currentIdxInPage;
    qDebug().noquote() << QString("[find] paint highlights pages=%1 current=%2/%3")
        .arg(byPage.size()).arg(currentPage).arg(currentIdxInPage);
    viewport()->update();
}

void ContinuousView::clearAllHighlights() {
    m_highlightsByPage.clear();
    m_highlightCurrentPage = -1;
    m_highlightCurrentIdx  = -1;
    viewport()->update();
}

// 🔴🔴 BAT BIEN 2026-09-01 — "NEN VECTOR KHONG DUOC NUOT MARKUP".
// Lop vector dung tu NOI DUNG TRANG; annotation KHONG nam trong do. Khi overlay ve duoc
// het markup (overlayCapable) thi khong sao. Nhung khi overlayCapable=false, thiet ke cu
// trong cay vao ANH RASTER de ve markup (`pagesNeedGenerate`) — ma o nen vector thi
// KHONG CO raster nao ca ⇒ markup BIEN MAT. Lop vector dung xong luc nao thi mat luc do,
// va zoom chinh la thu kich hoat dung vector ⇒ trieu chung "mat markup khi zoom" o CA
// Single lan Continuous. ⇒ Trang nao chua an toan thi O LAI voi raster.
void ContinuousView::setVectorAnnotSafe(int page, bool safe) {
    if (m_vecAnnotSafe.value(page, true) == safe) return;
    m_vecAnnotSafe[page] = safe;
    qDebug().noquote() << "[vector] cont trang" << page << (safe ? "AN TOAN" : "KHONG an toan")
                       << "cho nen vector (markup)";
    viewport()->update();
}

void ContinuousView::setAnnotVisualsForPage(int page, const QList<AnnotVisual>&) {
    // LÁT A 09/02: khong con ban chép rieng — visuals da nam trong kho duy nhat
    // cua tai lieu (DocTab::visualsCache). Day chi la lenh ve lai.
    Q_UNUSED(page);
    viewport()->update();
}

void ContinuousView::setPageRasterOnly(int page, bool on) {
    if (on && m_renderer && m_renderer->pageObjectCount(page) > kHeavyObjectThreshold) {
        // Trang nang (>= nguong SKIP-HEAVY): raster khong bao gio ve xong, phai dung lop
        // vector (tu cache .torvec). KHONG doi rasterOnly cho trang nay.
        qDebug().noquote() << "[contvec] rasterOnly BO QUA - trang nang objects="
                           << m_renderer->pageObjectCount(page) << "pg=" << page
                           << "(uu tien hien trang)";
        m_rasterOnlyPages.remove(page);
        viewport()->update();
        return;
    }
    if (on) m_rasterOnlyPages.insert(page);
    else m_rasterOnlyPages.remove(page);
    // ⭐ Khong giai phong tai nguyen GPU co the dang nam trong khung hinh dang ve —
    // chi danh dau de cho ve bo qua, de co che EVICT san co don. Xoa layer giua
    // chung khi GPU renderer con giu tham chieu/uid ⇒ access violation Qt6Gui.dll.
    viewport()->update();
}

void ContinuousView::setForeignAnnotLayer(int page, std::shared_ptr<ForeignAnnotLayer> layer) {
    if (layer && layer->pageIndex() != page) {
        qDebug().noquote() << "[fgnlayer] Continuous set mismatch layerPage="
                           << layer->pageIndex() << "want=" << page;
        return;
    }
    if (layer && (!layer->isReady() || layer->image().isNull())) {
        // Lop bu chua co img hop le — giu old (neu co) de khong lam mat markup dang dung.
        qDebug().noquote() << "[fgnlayer] Continuous keep-old page=" << page
                           << "newReady=" << layer->isReady();
        return;
    }
    if (layer)
        m_fgnLayers.insert(page, std::move(layer));
    else
        m_fgnLayers.remove(page);
    // CHOT 4 (doi lop tho => xoa vung sac net cu): vung cu thuoc lop CU, de lai la chong
    // hinh sai. Vung se duoc dung lai theo lop moi o nhip sharpTimer ke tiep.
    clearForeignAnnotRegion();
    evictForeignLayers();
    // Lop tho vua san sang ma nhip lam net gan nhat da chay TRUOC do (lop chua kip ready)
    // => khong co su kien nao keo no quay lai. Hen lai mot nhip de vung sac net duoc xin.
    if (layer && m_sharpTimer) m_sharpTimer->start();
    viewport()->update();
}

// Vung sac net chu thich ngoai (2026-09-21) — xem ContinuousView.h.
void ContinuousView::clearForeignAnnotRegion()
{
    m_fgnRegPage  = -1;
    m_fgnRegScale = 0.0;
    m_fgnRegRect  = QRect();
    m_fgnRegImg   = QImage();
    m_fgnRegFailPage  = -1;
    m_fgnRegFailScale = 0.0;
    // KHONG dong m_fgnRegionBuilding: tac vu dang bay se tu tra ve qua
    // setForeignAnnotRegion() va mo chot. Dong o day la mo duong cho 2 build chong nhau.
}

void ContinuousView::setForeignAnnotRegion(int page, double scale, QRect regionPx, const QImage& img)
{
    // CHOT 3: moi ket thuc (thanh cong hay that bai) deu mo chot chong-chong-viec.
    m_fgnRegionBuilding = false;
    if (img.isNull()) {
        // That bai (huy / alloc): ghi moc da-thu de khong xep lai vo han o cung zoom.
        m_fgnRegFailPage  = page;
        m_fgnRegFailScale = scale;
        return;
    }
    if (qAbs(scale - m_zoom) > 1e-6) return;   // zoom da doi — vung cu, bo
    m_fgnRegPage  = page;
    m_fgnRegScale = scale;
    m_fgnRegRect  = regionPx;
    m_fgnRegImg   = img;
    m_fgnRegFailPage = -1;
    viewport()->update();
}

// Tinh vung nhin cua TRANG TRUNG TAM roi xin mot vung sac net cho lop chu thich ngoai cua
// trang do, theo DUNG zoom hien tai. Gioi han 1 trang/luot (gioi han spec): khong bung cho
// ca 5 trang lan can. Chi chay khi du 4 chot: hasForeign + base vector + chong chong viec
// (m_fgnRegionBuilding) + vung cu duoc xoa khi doi lop tho (clearForeignAnnotRegion).
void ContinuousView::requestForeignAnnotRegion()
{
    if (contRasterOnlyEnv()) return;
    if (m_fgnRegionBuilding) return;                 // chot chong-chong-viec
    if (!m_doc || !m_renderer || m_pageCount == 0) return;
    int pg = m_primaryPage;
    if (pg < 0 || pg >= m_pageCount) pg = pageAtCenter();
    if (pg < 0 || pg >= m_pageCount) return;
    // CHOT 1 — co lop bu chu thich ngoai cho dung trang nay.
    auto fit = m_fgnLayers.constFind(pg);
    if (fit == m_fgnLayers.constEnd() || !*fit || !(*fit)->isReady()
        || (*fit)->pageIndex() != pg || (*fit)->image().isNull())
        return;
    // CHOT 2 — nen phai la VECTOR (nen raster da nung san annotation, khong can bu).
    auto vit = m_vecStore->constFind(pg);
    if (vit == m_vecStore->constEnd() || !*vit || !(*vit)->isReady()
        || !(*vit)->isComplete() || rasterOnlyApplies(pg))
        return;
    if (pg >= m_pageSizePt.size()) return;
    // Vung nhin ∩ trang, toa do px cua trang tai scale = m_zoom (giong pageW/pageH).
    const int scrollX = horizontalScrollBar()->value();
    const int scrollY = verticalScrollBar()->value();
    const int vpW = viewport()->width();
    const int vpH = viewport()->height();
    const int pL = pageLeftX(pg), pT = pageTopY(pg);
    const int pW = pageW(pg), pH = pageH(pg);
    const int visL = qMax(scrollX, pL);
    const int visT = qMax(scrollY, pT);
    const int visR = qMin(scrollX + vpW, pL + pW);
    const int visB = qMin(scrollY + vpH, pT + pH);
    if (visR <= visL || visB <= visT) return;
    const QRect vis(visL - pL, visT - pT, visR - visL, visB - visT);
    // Da co vung dung zoom nay phu kin vung nhin => khong dung lai (pan nhe vo ich).
    if (m_fgnRegPage == pg && qAbs(m_fgnRegScale - m_zoom) < 1e-6
        && !m_fgnRegImg.isNull() && m_fgnRegRect.contains(vis))
        return;
    // Da thu o dung zoom nay ma that bai => khong xep lai.
    if (m_fgnRegFailPage == pg && qAbs(m_fgnRegFailScale - m_zoom) < 1e-6) return;
    // Dung thua 1/4 moi be (giong updateHeavyRegion): pan nhe khong khoi dung lai tu dau.
    QRect region = vis.adjusted(-vis.width() / 4, -vis.height() / 4,
                                 vis.width() / 4,  vis.height() / 4)
                       .intersected(QRect(0, 0, pW, pH));
    if (region.isEmpty()) return;
    m_fgnRegionBuilding = true;
    m_fgnRegFailPage = -1;
    qDebug().noquote() << "[fgncont] YEU CAU vung net page=" << pg
                       << "scale=" << m_zoom << "region=" << region;
    emit foreignAnnotRegionNeeded(pg, m_zoom, region);
}

void ContinuousView::evictForeignLayers() {
    // 🔴🔴 SUA 02/09/2026 — "chu thich tu nhien mat, lat view/doi che do thi hien lai".
    // Luat CU: giu lop co dist-toi-pageAtCenter() ≤ kKeepRadius. Nham: "trang o tam"
    // KHONG PHAI "trang dang xem" — o Continuous nhieu trang cung hien tren man mot luc,
    // tam dich mot cai la lop bu cua trang DANG NHIN bi vut (log: EVICT page=2 dist=2,
    // roi set page=2 ready=true dung lai ngay; trang 1 bi dung lai 11 lan/phiên).
    // Luat MOI (tam nhìn that, khong khoang cach tam):
    //   1. ⛔ Trang DANG HIEN THI tren viewport (gap ≤ 0) KHONG BAO GIO bi duoi.
    //   2. Giu them cac lop trong vung dem 1 chieu cao viewport quanh vung nhìn
    //      (cuon nhe khong phai dung lai).
    //   3. Tran cung kFgnMaxLayers lop (moi lop la ANH LON ~10-45 MB): duoi theo thu
    //      tu XA VUNG NHIN NHAT truoc, bat ke ly do 2 — khong giu vo han (RAM 6,2 GB).
    const int vpTop = verticalScrollBar()->value();
    const int vpBot = vpTop + viewport()->height();
    QVector<QPair<int,int>> cand;   // (gap px, page) — cac lop CHUA hien tren man
    for (auto it = m_fgnLayers.constBegin(); it != m_fgnLayers.constEnd(); ++it) {
        const int top = pageTopY(it.key());
        const int gap = qMax(vpTop - (top + pageH(it.key())),   // <0: trang nay phia tren
                             top - vpBot);                      // >0: trang nay phia duoi
        if (gap <= 0) continue;      // ⛔ dang hien thi — khong bao gio duoi
        cand.append(qMakePair(gap, it.key()));
    }
    std::sort(cand.begin(), cand.end());   // gap tang dan = gan vung nhìn truoc
    // So lop duoc giu them: trong vung dem (gap ≤ chieu cao viewport)...
    int keep = 0;
    while (keep < cand.size() && cand[keep].first <= vpBot - vpTop) ++keep;
    // ...nhung tong so lop khong vuot tran kFgnMaxLayers (duoi XA VUNG NHIN NHAT truoc).
    keep = qMin(keep, qMax(0, kFgnMaxLayers - (m_fgnLayers.size() - cand.size())));
    for (int i = keep; i < cand.size(); ++i) {
        m_fgnLayers.remove(cand[i].second);
        qDebug().noquote() << "[cont] fgnLayer EVICT page=" << cand[i].second
                           << "gapPx=" << cand[i].first << "(ngoai vung dem/vo tran)"
                           << "remaining=" << m_fgnLayers.size();
    }
}

bool ContinuousView::pageHasContent(int page) const {
    if (page < 0 || page >= m_pageCount) return false;
    auto vit = m_vecStore->constFind(page);
    if (vit != m_vecStore->constEnd() && *vit && (*vit)->isReady()) return true;
    if (m_pageImages.contains(page)) return true;
    return false;
}

bool ContinuousView::pageHasVector(int page) const {
    if (page < 0 || page >= m_pageCount) return false;
    // CAU TRUC: co nen vector dung duoc (khong phai "dang duoc ve luc nay"). Trang comment
    // co nen vector xong nhung van tam raster cho den khi lop comment san sang — MainWindow
    // can tho tin nay de know duoc dung lop comment. Dung !vectorBuildBlocked, KHONG phai
    // !rasterOnlyApplies (neu khong thi trang comment ket raster: khong nen => khong lop).
    auto vit = m_vecStore->constFind(page);
    return vit != m_vecStore->constEnd() && *vit && (*vit)->isReady()
        && (*vit)->isComplete() && !vectorBuildBlocked(page);
}

void ContinuousView::datLaiLenhVeTrang(int page) {
    if (!m_renderer || page < 0 || page >= m_pageCount) return;
    qDebug().noquote() << "[markup] dat lai lenh ve trang" << page;
    requestContinuousRender(page, m_zoom);
    // DE 24/12 12h05 (2): vung da hoan vi byte ⇒ xin lai dung vung do o ti le anh khi noi dung da ap.
    if (m_staleWaitPage == page && !m_renderer->contentBytesPending(page) && !m_renderer->pageContentStale(page)) {
        const int wp = m_staleWaitPage;
        const QRect wr = m_staleWaitRegion;
        const double ws = m_staleWaitScale;
        m_staleWaitPage = -1;
        m_staleWaitRegion = QRect();
        const auto pit = m_pageImages.constFind(wp);
        if (pit != m_pageImages.constEnd() && !pit->isNull() && ws > 0) {
            qDebug().noquote() << "[patch] cont stale re-request page=" << wp << "region=" << wr;
            queueImagePatchRender(wp, m_zoom, wr, *pit);
        }
    }
}

// DE 24/12 09h55 (a): anh trang co du diem cho zoom hien tai (cung dieu kien dpiOk o paint).
bool ContinuousView::pageImageDpiOk(int page) const
{
    const auto imIt = m_pageImages.constFind(page);
    if (imIt == m_pageImages.constEnd() || imIt->isNull()) return false;
    const QSizeF ps = pageSizePt(page);
    const double needPx = qMax(ps.width(), ps.height()) * m_zoom * devicePixelRatioF() * 0.98;
    return qreal(qMax(imIt->width(), imIt->height())) >= needPx;
}

// DE 24/12 09h55 (a): anh trang o ti le s (px/pt) khac luoi view m_zoom. Xin PDFium render DUNG vung (quy ve ti le
// anh, nới 2 px) roi onRegionReady dan vao anh trang. Tra false neu khong ap dung duoc (duong cu).
bool ContinuousView::queueImagePatchRender(int page, double scale, const QRect& regionPx, const QPixmap& pageImage)
{
    // DE 24/12 10h45 muc 1: ly do tu choi xin ve lai vung (chi de chan doan trong log).
    auto why=[&](const char* w){ qInfo().noquote()<<QStringLiteral("[patch-why] queueImagePatch reject=%1 page=%2 zoom=%3 scale=%4 img=%5x%6").arg(QLatin1String(w)).arg(page).arg(m_zoom,0,'g',6).arg(scale,0,'g',6).arg(pageImage.width()).arg(pageImage.height()); return false; };
    if (!m_renderer) return why("no-renderer");
    if (m_fgnRegPage == page) return why("fgn-page");
    if (pageImage.isNull()) return why("img-null");
    if (!pageImageMatchesZoom(page)) return why("zoom-mismatch-cache");
    if (qAbs(scale - m_zoom) > 1e-3 * qMax(m_zoom, 1e-9)) return why("scale-ne-zoom");
    const QSizeF ps = pageSizePt(page);
    if (ps.width() <= 0 || ps.height() <= 0) return why("page-size");
    const double sImg = pageImage.width() / ps.width();          // px anh / pt
    const double sImgH = pageImage.height() / ps.height();
    if (sImg <= 0 || qAbs(sImg - sImgH) > 0.02 * sImg) return why("aspect");
    const double k = sImg / qMax(m_zoom, 1e-9);                  // ti le anh / view
    if (k < 0.25 || k > 8.0) return why("ratio-range");
    const int x0 = qFloor(regionPx.left() * k) - 2, y0 = qFloor(regionPx.top() * k) - 2;
    const int x1 = qCeil((regionPx.right() + 1) * k) + 2, y1 = qCeil((regionPx.bottom() + 1) * k) + 2;
    const QRect imgR = QRect(QPoint(x0, y0), QPoint(x1, y1)).intersected(QRect(QPoint(0, 0), pageImage.size()));
    if (imgR.isEmpty()) return why("empty-region");
    // DE 24/12 12h05 (2): vung o ti le F lan ti le anh roi thu nho SmoothTransformation ve imgR truoc khi dan (nhu ngoi tren dia).
    // DE 24/12 (muc 1): thu anh trang tu ngoi 72 dpi (TR_PATCH_LEVEL=1). Probe WD_B cho xau hon (203 trong khung, max 62),
    // nen MAC DINH giu F=4 (cach cu). Khong bat mac dinh.
    const bool legacy = qEnvironmentVariableIntValue("TR_PATCH_LEVEL") <= 0;
    int dpiLvl = 72;
    if (!legacy) for (int d : {72, 144, 288}) { dpiLvl = d; if (d / 72.0 + 1e-9 >= sImg) break; }
    // DE 24/12 14h45 (WD_B): neu anh trang lay tu nguon LON hon (lan mo dau, cung zoom) thi vá o DUNG tỉ lệ vẽ
    // nguon do (rồi thu nho mượt ve ti le anh), giong duong tao ra anh trang. Khong thi giu 4x nhu cu.
    // DE 25/12 MOT KIEU VE: anh trang DUNG ti le view (k≈1) ⇒ ve THANG o m_zoom, khong 4x/nguon lon roi thu nho.
    const bool directOne = imageAtViewScale(page);
    const auto srcIt = m_pageSrcScale.constFind(page);
    const bool useSrc = !directOne && srcIt != m_pageSrcScale.cend() && qAbs(srcIt->second - m_zoom) <= 1e-9
                        && srcIt->first > sImg * 1.5;
    const bool plainLegacy = legacy && !useSrc && !directOne;
    const double kk = directOne ? 1.0 : useSrc ? srcIt->first / sImg : (legacy ? 4.0 : (dpiLvl / 72.0) / sImg);   // px o muc ngoi / px anh trang
    const int F = plainLegacy ? qMax(1, qEnvironmentVariableIntValue("TR_PATCH_F") > 0 ? qEnvironmentVariableIntValue("TR_PATCH_F") : 4) : 0;
    const QRect hiR = plainLegacy ? QRect(imgR.topLeft() * F, imgR.size() * F)
                                  : QRect(QPoint(qFloor(imgR.left() * kk), qFloor(imgR.top() * kk)),
                                          QPoint(qCeil((imgR.right() + 1) * kk), qCeil((imgR.bottom() + 1) * kk)) - QPoint(1, 1));
    m_pendingImgPatchPage = page;
    m_pendingImgPatch = hiR;
    m_pendingImgPatchScale = directOne ? m_zoom : useSrc ? srcIt->first : (plainLegacy ? sImg * F : (dpiLvl / 72.0));
    m_pendingImgPatchDst = imgR;
    m_pendingImgPatchRetry = 0;
    ++m_contStoreGen[page];
    m_continuousRequested.remove(page);
    m_pendingRenderScale.remove(page);
    qDebug().noquote() << "[patch] cont image patch render page=" << page << "imgRegion=" << imgR << "hi=" << hiR << "scale=" << m_pendingImgPatchScale;
    emitRegionNeeded(page, m_pendingImgPatchScale, hiR);
    return true;
}

// DE 16/12 muc 2: dan patch vao anh nen cua trang khi khong co anh net. Chi khi anh khop tuyet doi voi
// luoi pixel cua trang o zoom hien tai (cung ti le, cung kich thuoc, khong co chu thich ngoai doi lap); con lai ⇒ false.
bool ContinuousView::applyDirtyPatchToPageImage(int page, double scale, const QRect& regionPx, const QImage& img)
{
    auto reject=[&](const char* why){
        if(tr::editphase::enabled())tr::editphase::mark(why,0,0,page,0);
        return false;
    };
    const auto it=m_pageImages.find(page);
    if (it==m_pageImages.end() || it->isNull()) return reject("view-patch-reject-no-page-image");
    // DE 16/12 muc 2: dieu kien khop luoi pixel nam trong tr::ui::pageImagePatchFits (co test the Edit module).
    if (tr::editphase::enabled())
        qInfo().noquote() << QStringLiteral("[e6-fit] page=%1 pageW=%2 pageH=%3 img=%4x%5 cacheScale=%6 cacheViewZoom=%7 zoom=%8 patchScale=%9 region=%10 patchPx=%11x%12 fgn=%13")
            .arg(page).arg(pageW(page)).arg(pageH(page)).arg(it->width()).arg(it->height())
            .arg(m_pageImageZoom.value(page,-1.0),0,'g',9).arg(m_pageImageViewZoom.value(page,-1.0),0,'g',9).arg(m_zoom,0,'g',9).arg(scale,0,'g',9)
            .arg(QStringLiteral("%1,%2 %3x%4").arg(regionPx.x()).arg(regionPx.y()).arg(regionPx.width()).arg(regionPx.height())).arg(img.width()).arg(img.height()).arg(m_fgnRegPage==page);
    if (!tr::ui::pageImagePatchFits(QSize(pageW(page),pageH(page)), it->size(), regionPx, img.size(),
            m_pageImageZoom.value(page,-1.0), m_pageImageViewZoom.value(page,-1.0), m_zoom, scale, m_fgnRegPage==page)) {
        // DE 24/12 09h55 (a): anh trang giu o ti le khac luoi view (vd 1,68x) ⇒ khong dan thang duoc. Xin PDFium
        // dung LAI DUNG VUNG do o ti le cua anh trang roi dan khi ve (onRegionReady); khong dung lai ca trang.
        if (queueImagePatchRender(page, scale, regionPx, *it)) return true;
        return reject("view-patch-reject-page-fit");
    }
    {
        QImage canvas=it->toImage();
        if (canvas.isNull() || (canvas.format()!=QImage::Format_ARGB32_Premultiplied && canvas.format()!=QImage::Format_RGB32 && canvas.format()!=QImage::Format_ARGB32))
            return reject("view-patch-reject-page-format");
        QPainter pp(&canvas);
        pp.setCompositionMode(QPainter::CompositionMode_Source);
        pp.drawImage(regionPx.topLeft(), img);
        pp.end();
        *it=QPixmap::fromImage(canvas);
    }
    ++m_contStoreGen[page];
    m_continuousRequested.remove(page);
    m_pendingRenderScale.remove(page);
    m_tempText.remove(page);   // DE 12h05 muc 3: anh that da dan ⇒ go lop chu tam
    qDebug().noquote() << "[patch] cont dirty pasted page-image page=" << page << "region=" << regionPx;
    const QRect onViewport = tr::ui::viewportPatchRect(regionPx, QPoint(pageLeftX(page), pageTopY(page)),
        QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value()), viewport()->size(), 2);
    tr::editphase::mark("view-update-req-patch",0,0,page,0);
    viewport()->update(onViewport);
    return true;
}

bool ContinuousView::applyDirtyPatch(int page, double scale, const QRect& regionPx, const QImage& img)
{
    // E6 (DE 16/12 muc 2, diagnostic): ly do tu choi dan patch (chi khi TR_EDIT_PHASE_AUDIT; hanh vi khong doi).
    // Trang cua mark = m_sharpPage (trang dang co anh net), de thay ro lech trang hay thieu anh.
    const auto reject=[&](const char* why){
        if(tr::editphase::enabled())tr::editphase::mark(why,0,0,m_sharpPage,page);
        return false;
    };
    if (img.isNull()) return reject("view-patch-reject-img-null");
    // DE 25/12 18h28 (A): LUON dan vao anh trang nam duoi (khong con bo qua vi pageImageDpiOk).
    // Khong co lop net cua trang ⇒ chi anh trang.
    if (page != m_sharpPage || m_sharpPixmap.isNull()) return applyDirtyPatchToPageImage(page, scale, regionPx, img);
    // Vung ban ve theo luoi pixel that cua trang (pageW/ptW), anh net theo m_zoom: hai luoi lech
    // <0,1 % (≈<1 px o mep trang). Chap nhan trong 0,1 %.
    const double tol = 1e-3 * qMax(m_zoom, 1e-9);
    const char* sharpWhy = nullptr;
    if (qAbs(scale - m_sharpScale) > tol) sharpWhy = "view-patch-reject-scale-sharp";
    else if (qAbs(scale - m_zoom) > tol) sharpWhy = "view-patch-reject-scale-zoom";
    else if (img.size() != regionPx.size()) sharpWhy = "view-patch-reject-img-size";
    else if (m_sharpPixmap.size() != m_sharpRegion.size()) sharpWhy = "view-patch-reject-pixmap-size";
    if (sharpWhy) {
        // Lop net cu khong con dung ti le/kich thuoc: bo no (anh trang da dan ben duoi) va xin lai net.
        reject(sharpWhy);
        m_sharpPage = -1; m_sharpTemp = false; m_sharpPixmap = {};
        if (pageVisible(page) && m_primaryPage == page) m_sharpTimer->start();
        return applyDirtyPatchToPageImage(page, scale, regionPx, img);
    }
    // Lop net: chi dan phan GIAO voi vung dirty (khong dan ra ngoai m_sharpRegion).
    const QRect g = regionPx & m_sharpRegion;
    if (!g.isEmpty()) {
        QPainter pp(&m_sharpPixmap);
        pp.setCompositionMode(QPainter::CompositionMode_Source);
        pp.drawImage(g.topLeft() - m_sharpRegion.topLeft(), img, QRect(g.topLeft() - regionPx.topLeft(), g.size()));
    }
    // Anh trang nam duoi LUON duoc dan (phan ngoai lop net cung can), khong de anh cu che sau lop net.
    return applyDirtyPatchToPageImage(page, scale, regionPx, img);
}

bool ContinuousView::patchPageBounds(int page, const QVector<QRectF>& boundsPt)
{
    // BETA-95: chi vá khi trang dang co anh net cung zoom. Khong co thi tra false (goi invalidatePage).
    if (!m_renderer || !m_doc || page < 0 || page >= m_pageCount || boundsPt.isEmpty()) return false;
    // DE 24/12 09h55 (a/b): trang co anh du diem ⇒ KHONG giu lop net 0,39x (lech do dam). Ve lai bbox o ti le anh
    // trang va dan vao anh trang; khong dung lop net cu.
    if (pageImageDpiOk(page) && pageImageMatchesZoom(page)) {
        const QSizeF pt = pageSizePt(page);
        const QSize pagePx(pageW(page), pageH(page));
        const double marginPt = 2.0 / qMax(m_zoom, 1e-6);
        QRect patch;
        for (const QRectF& b : boundsPt) {
            const QRect r = tr::ui::displayBoundsToPixels(b.adjusted(-marginPt, -marginPt, marginPt, marginPt),
                                                          pt, pagePx);
            if (!r.isEmpty()) patch = patch.isNull() ? r : patch.united(r);
        }
        // DE 25/12 muc 1 B.1: KHONG bo hinh net khi chua co hinh thay. Chi ve lai phan bbox nam trong anh net.
        auto keepSharpAndPatch = [this, page, patch]() {
            if (m_sharpPage != page || m_sharpPixmap.isNull() || qAbs(m_sharpScale - m_zoom) > 1e-9) return;
            const QRect sp = patch.intersected(m_sharpRegion);
            if (sp.isEmpty()) return;
            m_pendingSharpPatch = sp;
            m_pendingSharpPatchPage = page;
            // DE 25/12 17h40 (chan doan xoa cham, TR_N1_DIAG>0): moc thoi gian dat yeu cau va dan vung net.
            static const bool n1DiagXoa = qEnvironmentVariableIntValue("TR_N1_DIAG") > 0;
            if (n1DiagXoa)
                qDebug().noquote() << "[n1xoa] pending-sharp page=" << page << "region=" << sp
                                   << "ms=" << QDateTime::currentMSecsSinceEpoch();
            emitRegionNeeded(page, m_zoom, sp);
        };
        // DE 24/12 14h45 (WD_B): anh trang lay tu nguon LON (lan mo dau). Vung va thu nho tu 1 khung KHONG trung
        // pha voi lan thu nho ca trang ⇒ lech net. Trang nay xin lai CA TRANG o dung ti le lon, thu nho nhu lan mo dau.
        const auto srcIt = m_pageSrcScale.constFind(page);
        const auto pit0 = m_pageImages.constFind(page);
        if (srcIt != m_pageSrcScale.cend() && qAbs(srcIt->second - m_zoom) <= 1e-9 && pit0 != m_pageImages.cend()
            && srcIt->first > (pageSizePt(page).width() > 0 ? pit0->width() / pageSizePt(page).width() : 0.0) * 1.5
            && !patch.isEmpty()) {
            // DE 25/12 (muc 1, HIEN TRUOC DEP SAU): dan vung dirty o zoom dang xem len anh dang co, coi la da hien.
            // Anh lon (ca trang o ti le nguon) KHONG phat ngay: xin lai sau 1,5 s yen qua m_imgDebt (khong dung
            // PDFium giu khoa khi dang sua/Undo/Redo).
            if (queueImagePatchRender(page, m_zoom, patch, *pit0)) {
                m_imgDebt[page] = ImgDebt{srcIt->first, m_zoom, 0};
                m_imgDebtTimer->start(1500);
                keepSharpAndPatch();
                qDebug().noquote() << "[patch] cont dan vung truoc, anh lon sau 1,5 s yen page=" << page << "scale=" << srcIt->first;
                return true;
            }
            ++m_contStoreGen[page];
            m_imagePatchedPages.remove(page);
            m_pageImageStale.insert(page);
            m_continuousRequested.remove(page);
            m_pendingRenderScale.remove(page);
            // Vung va dang cho (xin truoc do) se dan len anh MOI ⇒ lech pha. Bo han.
            if (m_pendingImgPatchPage == page) { m_pendingImgPatchPage = -1; m_pendingImgPatch = QRect(); m_pendingImgPatchDst = QRect(); }
            keepSharpAndPatch();
            qDebug().noquote() << "[patch] cont full-page at src scale page=" << page << "scale=" << srcIt->first;
            // DE 24/12 19h40: anh lon co the bi bo (genMismatch) ⇒ ghi "con no", xin lai khi hang doi ranh (toi da 3 lan).
            m_imgDebt[page] = ImgDebt{srcIt->first, m_zoom, 0};
            if (!m_imgDebtTimer->isActive()) m_imgDebtTimer->start();
            requestContinuousRender(page, m_zoom);
            return true;
        }
        const auto pit = m_pageImages.find(page);
        if (!patch.isEmpty() && pit != m_pageImages.end() && queueImagePatchRender(page, m_zoom, patch, *pit)) {
            keepSharpAndPatch();
            return true;
        }
    }
    // DE 24/12 21h50 muc 2: moi nhanh xoa yeu cau ca trang / tang gen ma trang chua du anh lon ⇒ ghi no ve lai
    // (ti le lay tu m_contBigScale, roi m_pageSrcScale), bat timer; khong de lượt vẽ bị bỏ im lặng.
    auto noteImgDebt = [this, page]() {
        const bool dangCho = m_continuousRequested.contains(page) || m_pendingRenderScale.contains(page);
        if (!dangCho && pageImageDpiOk(page)) return;
        double tgt = m_zoom;
        if (auto b = m_contBigScale.constFind(page); b != m_contBigScale.constEnd() && qAbs(b->second - m_zoom) < 1e-9)
            tgt = b->first;
        else if (auto s = m_pageSrcScale.constFind(page); s != m_pageSrcScale.constEnd() && qAbs(s->second - m_zoom) < 1e-9)
            tgt = s->first / qMax(devicePixelRatioF(), 1e-9);
        m_imgDebt[page] = ImgDebt{tgt, m_zoom, 0};
        qDebug().noquote() << "[debt] patch ghi no anh lon page=" << page << "scale=" << tgt;
        if (!m_imgDebtTimer->isActive()) m_imgDebtTimer->start();
    };
    if (m_sharpPage != page || m_sharpPixmap.isNull() || qAbs(m_sharpScale - m_zoom) > 1e-9) return false;
    const QSizeF pt = pageSizePt(page);
    if (pt.isEmpty()) return false;
    const QSize pagePx(pageW(page), pageH(page));
    const double marginPt = 2.0 / qMax(m_zoom, 1e-6);   // le net ~2 px
    QRect patch;
    for (const QRectF& b : boundsPt) {
        const QRect r = tr::ui::displayBoundsToPixels(b.adjusted(-marginPt, -marginPt, marginPt, marginPt),
                                                      pt, pagePx);
        if (!r.isEmpty()) patch = patch.isNull() ? r : patch.united(r);
    }
    if (patch.isEmpty() || !m_sharpRegion.intersects(patch)) {
        // DE 13/12 16h55 muc 1: bbox nam ngoai anh net ⇒ anh net KHONG co noi dung cu can thay;
        // giu nguyen anh net (khong ha xuong ban mo), chi bo yeu cau cu cua trang.
        noteImgDebt();
        ++m_contStoreGen[page];
        m_continuousRequested.remove(page);
        m_pendingRenderScale.remove(page);
        qDebug() << "[patch] cont sharp kept page=" << page << "bbox outside sharp region";
        return true;
    }
    // Chi ve lai phan bbox nam trong anh net; phan con lai cua anh net khong doi.
    patch = patch.intersected(m_sharpRegion);
    // Bo cac yeu cau cu cua trang (co the mang noi dung truoc Delete); anh trang/anh net GIU NGUYEN.
    noteImgDebt();
    ++m_contStoreGen[page];

    m_continuousRequested.remove(page);
    m_pendingRenderScale.remove(page);
    m_pendingSharpPatch = patch;
    m_pendingSharpPatchPage = page;
    qDebug() << "[patch] cont sharp patch page=" << page << "region=" << patch;
    emitRegionNeeded(page, m_zoom, patch);
    return true;
}

// DE 24/12 12h05 muc 3: lop chu tam. Chu moi ve bang font duoc nhung trong tai lieu (fallbackFont), cung co chu va mau
// voi lenh sua; nen giay phu khung chu cu. Chi hien thi tren man hinh: khong ghi vao PDF. Anh that se go lop nay.
// DE 28/12 20h15 (vung trang): trang chi co lop vector, khong co anh raster trong dem ⇒ render DONG BO
// ca trang o kich thuoc hien thi (cw x ch) de lay nen. Chi doc, giu s_pdfiumMutex, khong dong vao cache view.
// Chi ve VUNG `area` (toa do pixel cua trang cw x ch), khong ve ca trang: anh tra ve co kich thuoc area.
// DE 29/12 (VIEC 1): luong UI KHONG cho khoa PDFium. Chi tryLock(0); trang chua co trong dem thi KHONG nap
// (FPDF_LoadPage trang nang ~1,5 s). Khong lay duoc khoa hoac khong co trang ⇒ tra ve null ngay.
static QImage sampleBackgroundSync(FPDF_DOCUMENT doc, int page, int cw, int ch, const QRect& area, bool* lockBusy)
{
    if (lockBusy) *lockBusy = false;
    if (!doc || cw <= 0 || ch <= 0 || area.isEmpty()) return {};
    if (!s_pdfiumMutex.tryLock(0)) {
        if (lockBusy) *lockBusy = true;
        return {};
    }
    struct PdfiumUnlock { ~PdfiumUnlock() { s_pdfiumMutex.unlock(); } } unlockGuard;
    TR_HOLDER_TAG();
    // DE 28/12 muc A: do thoi gian giu khoa cua lay mau nen (so voi nguong 60 ms).
    QElapsedTimer tSample; tSample.start();
    FPDF_PAGE h = PageCache::tryAcquire(doc, page, true);
    if (!h) return {};
    PageCache::PageBorrow borrow(doc, page, h);
    QImage im(area.width(), area.height(), QImage::Format_ARGB32);
    im.fill(Qt::white);
    FPDF_BITMAP bmp = FPDFBitmap_CreateEx(area.width(), area.height(), FPDFBitmap_BGRA, im.bits(), im.bytesPerLine());
    if (!bmp) return {};
    FPDFBitmap_FillRect(bmp, 0, 0, area.width(), area.height(), 0xFFFFFFFF);
    // Toa do goc trang (cw x ch) dich sao cho vung area nam o goc bitmap.
    FPDF_RenderPageBitmap(bmp, h, -area.left(), -area.top(), cw, ch, 0, FPDF_ANNOT);
    FPDFBitmap_Destroy(bmp);
    qDebug().noquote() << "[sampleBG] ms=" << tSample.elapsed() << "page" << page << "area" << area.size();
    return im;
}

void ContinuousView::setTempTextLayer(int page, const QRectF& oldBoundsPt, const QString& text, const QByteArray& fontData,
                                      double sizePt, QRgb color)
{
    if (page < 0 || page >= m_pageCount || oldBoundsPt.isNull() || text.isEmpty() || !(sizePt > 0)) return;
    static QHash<QByteArray, QString> s_families;   // font noi bo da nap ⇒ ten ho chu
    QString family = s_families.value(fontData);
    if (family.isEmpty() && !fontData.isEmpty()) {
        const int id = QFontDatabase::addApplicationFontFromData(fontData);
        const QStringList fams = QFontDatabase::applicationFontFamilies(id);
        if (!fams.isEmpty()) { family = fams.first(); s_families.insert(fontData, family); }
    }
    if (family.isEmpty()) family = QStringLiteral("Arial");
    // Lay nen that: bo lop chu tam cu cua trang (neu co) de khung khong con chu tam cu, roi doc vien quanh o.
    m_tempText.remove(page);
    const QSizeF tpt = pageSizePt(page);
    const int cw = pageW(page), ch = pageH(page);
    const double sx = tpt.width() > 0 ? cw / tpt.width() : 0.0, sy = tpt.height() > 0 ? ch / tpt.height() : 0.0;
    if (!(sx > 0 && sy > 0)) return;
    const QRect cell = QRectF(oldBoundsPt.left() * sx, oldBoundsPt.top() * sy,
                              oldBoundsPt.width() * sx, oldBoundsPt.height() * sy)
                           .toAlignedRect().intersected(QRect(0, 0, cw, ch));
    if (cell.isEmpty()) return;
    // Mau nen lay tu ANH TRANG DA CO TRONG DEM (m_pageImages, roi low-res/preview), KHONG chup viewport:
    // khung chon/con tro/tay nam cua Edit khong lot vao mau. Diem vien 3 px quanh o (toa do trang, khong
    // cuon) gom theo mau (sai 8/kenh); nhom lon nhat >= 60 % thi lam nen, duoi 60 % giu trang cu.
    const QRect localDst = cell.adjusted(-1, -1, 1, 1);                 // dung y het khung ve trong paint
    const QRect localOuter = localDst.adjusted(-3, -3, 3, 3).intersected(QRect(0, 0, cw, ch));
    QImage img;
    // Hai nguon anh cache co kich thuoc ca trang (goc (0,0)); anh lay mau tu sampleBackgroundSync chi co vung localOuter.
    int ox = 0, oy = 0;
    bool sampled = false;   // true: img la vung localOuter lay mau tu PDFium (toa do 1:1 voi trang)
    if (auto it = m_pageImages.constFind(page); it != m_pageImages.constEnd()) img = it->toImage();
    else if (auto lo = m_pageLowRes.constFind(page); lo != m_pageLowRes.constEnd()) img = lo->toImage();
    else if (auto pv = m_pagePreview.constFind(page); pv != m_pagePreview.constEnd()) img = pv->toImage();
    // Trang chua co ban raster trong ContinuousView (dang ve bang lop vector): lay anh cache cua renderer, chi doc.
    if (img.isNull() && m_renderer) img = m_renderer->bestCachedForPage(page);
    bool lockBusy = false;
    // DE 29/12 (VIEC 1a): uu tien o anh dang co trong dem TileView (dung phien ban noi dung, ti le khop zoom).
    if (img.isNull() && m_tv && m_zoom > 0) {
        QImage tiled;
        if (m_tv->regionFromTiles(page, qRound(m_zoom * 10000), localOuter, tiled)) {
            img = tiled;
            ox = localOuter.left();
            oy = localOuter.top();
            sampled = true;
        }
    }
    if (img.isNull() && m_doc && m_doc->isOpen()) {
        img = sampleBackgroundSync(m_doc->raw(), page, cw, ch, localOuter, &lockBusy);
        ox = localOuter.left();
        oy = localOuter.top();
        sampled = !img.isNull();
    }
    // DE 28/12 20h15 chan doan: nguon nen nao co, o nam dau (chi khi TR_EDIT_PHASE_AUDIT).
    if (tr::editphase::enabled())
        qDebug().noquote() << "[tempText-src] page=" << page << "pageImg=" << m_pageImages.contains(page)
                           << "low=" << m_pageLowRes.contains(page) << "preview=" << m_pagePreview.contains(page)
                           << "renderer=" << (!img.isNull()) << "cell=" << cell << "cw=" << cw << "ch=" << ch
                           << "sampled=" << localOuter;
    // DE 29/12 (VIEC 1): khong co nguon nen (khoa PDFium dang ban, trang chua dem) ⇒ ve chu tam voi nen TRANG,
    // KHONG cho khoa. Ghi lai de do.
    if (img.isNull()) {
        qDebug().noquote() << "[tempText] NEN TRANG page=" << page << "lockBusy=" << lockBusy;
        TempTextLayer layer;
        layer.boundsPt = oldBoundsPt;
        layer.text = text;
        layer.family = family;
        layer.sizePt = sizePt;
        layer.color = color;
        layer.bg = qRgb(255, 255, 255);
        m_tempText.insert(page, layer);
        viewport()->update();
        return;
    }
    // Anh cache: ti le cw->img.width(); anh lay mau: 1:1 voi toa do trang, lech theo (ox,oy).
    const double kx = sampled ? 1.0 : double(img.width()) / cw, ky = sampled ? 1.0 : double(img.height()) / ch;
    struct Cluster { long long s[3]; int n; int mean[3]; };
    QList<Cluster> clusters;
    int total = 0;
    for (int y = localOuter.top(); y <= localOuter.bottom(); ++y) {
        for (int x = localOuter.left(); x <= localOuter.right(); ++x) {
            if (localDst.contains(QPoint(x, y))) continue;
            const int u = sampled ? qBound(0, x - ox, img.width() - 1) : qBound(0, qFloor((x + 0.5) * kx), img.width() - 1);
            const int v = sampled ? qBound(0, y - oy, img.height() - 1) : qBound(0, qFloor((y + 0.5) * ky), img.height() - 1);
            const QRgb c = img.pixel(u, v);
            const int c3[3] = {qRed(c), qGreen(c), qBlue(c)};
            ++total;
            int hit = -1;
            for (int ci = 0; ci < clusters.size() && hit < 0; ++ci) {
                const Cluster& cl = clusters[ci];
                if (qAbs(cl.mean[0] - c3[0]) <= 8 && qAbs(cl.mean[1] - c3[1]) <= 8 && qAbs(cl.mean[2] - c3[2]) <= 8)
                    hit = ci;
            }
            if (hit < 0) {
                Cluster nc{{0, 0, 0}, 0, {c3[0], c3[1], c3[2]}};
                clusters.append(nc);
                hit = clusters.size() - 1;
            }
            Cluster& cl = clusters[hit];
            for (int k = 0; k < 3; ++k) cl.s[k] += c3[k];
            ++cl.n;
            for (int k = 0; k < 3; ++k) cl.mean[k] = int(cl.s[k] / cl.n);
        }
    }
    if (total == 0 || clusters.isEmpty()) return;
    int best = 0;
    for (int ci = 1; ci < clusters.size(); ++ci)
        if (clusters[ci].n > clusters[best].n) best = ci;
    if (clusters[best].n * 10 < total * 6) {                           // < 60 %: giu trang cu
        qDebug().noquote() << "[tempText] BO page=" << page << "nhom lon nhat=" << clusters[best].n << "/" << total;
        return;
    }
    qDebug().noquote() << "[tempText] DA SO page=" << page << "nen=" << clusters[best].n << "/" << total;
    TempTextLayer layer;
    layer.boundsPt = oldBoundsPt;
    layer.text = text;
    layer.family = family;
    layer.sizePt = sizePt;
    layer.color = color;
    layer.bg = qRgb(clusters[best].mean[0], clusters[best].mean[1], clusters[best].mean[2]);
    m_tempText.insert(page, layer);
    viewport()->update();
}

void ContinuousView::clearTempTextLayers()
{
    if (m_tempText.isEmpty()) return;
    m_tempText.clear();
    viewport()->update();
}

bool ContinuousView::sharpCurrentFor(int page) const
{
    return page >= 0 && m_sharpPage == page && qAbs(m_sharpScale - m_zoom) < 1e-9 && !m_sharpTemp
           && qAbs(m_sharpDpr - devicePixelRatioF()) < 1e-9 && !m_sharpPixmap.isNull()
           && m_renderer && m_sharpContentHash == m_renderer->pageContentHash(page)
           && m_sharpAnnotRev == m_renderer->annotRevision(page);
}

// DE 25/12 (muc 3): vector chi dung khi dang phong/cuon. Dung yen ma lop net PDFium da dung m_zoom va
// trang co anh ⇒ ve PDFium thang (ca lop bu chu thich da nam trong lop net), khong ve lop vector.
bool ContinuousView::restingPdfiumOverVector(int page) const
{
    if (s_zoomPending || (m_scrollTimer && m_scrollTimer->isActive())) return false;
    // DE 25/12 18h58 (B): KHONG yeu cau anh ca trang. Lop net phu phan dang nhin du de ve PDFium thang;
    // nhanh raster tu lo nen (thumb/anh tho) roi ve paint-sharp-1to1 de len.
    // Chi nhuong khi lop net phu PHAN TRANG DANG NHIN (lop loi giua chi phu vung giua ⇒ phan con lai se nhat).
    // Trang cao hon khung nhin: lop net chi can phu phan nhin duoc, khong phai ca trang (DE 25/12 muc 3).
    const int pL = pageLeftX(page), pT = pageTopY(page);
    const int visL = qMax(horizontalScrollBar()->value(), pL), visT = qMax(verticalScrollBar()->value(), pT);
    const int visR = qMin(horizontalScrollBar()->value() + viewport()->width(), pL + pageW(page));
    const int visB = qMin(verticalScrollBar()->value() + viewport()->height(), pT + pageH(page));
    if (visR <= visL || visB <= visT) return false;
    const QRect visPage(visL - pL, visT - pT, visR - visL, visB - visT);
    // DE 25/12 19h05 B4: anh TAM (m_sharpTemp, cung noi dung/zoom/dpr) cung GIU khung: khong nhay sang vector
    // trong khi ve thang dang bay (nhat → rang cua → net la hai lan giat).
    const bool giuTam = m_sharpTemp && m_sharpPage == page && !m_sharpPixmap.isNull()
                        && qAbs(m_sharpScale - m_zoom) < 1e-9 && qAbs(m_sharpDpr - devicePixelRatioF()) < 1e-9
                        && m_renderer && m_sharpContentHash == m_renderer->pageContentHash(page)
                        && m_sharpAnnotRev == m_renderer->annotRevision(page);
    return (sharpCurrentFor(page) || giuTam) && m_sharpRegion.contains(visPage);
}

void ContinuousView::invalidatePageKeepSharp(int pageIndex) {
    m_keepSharpOnInvalidate = true;
    invalidatePage(pageIndex);
    m_keepSharpOnInvalidate = false;
}

void ContinuousView::invalidatePage(int pageIndex) {
    if (tr::editphase::enabled()) tr::editphase::mark("cont-invalidate-page-state",0,0,pageIndex,m_pageImages.contains(pageIndex)?1:0);
    // DE 24/12 14h45: noi dung trang doi (sua/Undo/Redo) ⇒ tho hien co het han, thumbnail moi phai thay no.
    if (m_pageLowRes.contains(pageIndex)) m_pageLowResStale.insert(pageIndex);
    // E6 chan doan (chi khi TR_EDIT_PHASE_AUDIT): ai bo anh nen cua trang => paint sau do roi vao nhanh thumbnail.
    tr::editphase::mark("cont-invalidate-page",0,0,pageIndex,0);
    // DE 24/12 09h55 (a): co vung dang duoc PDFium render de va anh trang ⇒ giu anh trang (khong xoa) de mieng va
    // con cho dung noi. Anh trang khong con la anh cu cua noi dung do (chi mieng do thay doi) nen giu duoc.
    if (m_pendingImgPatchPage == pageIndex && m_pageImages.contains(pageIndex)) {
        ++m_contStoreGen[pageIndex];   // anh render cu cua trang (truoc sua) khong duoc ghi de anh dang va
        m_pageImageStale.insert(pageIndex);
        qDebug().noquote() << "[markup] invalidatePage page=" << pageIndex << "giu anh trang (dang va vung sua)";
        return;
    }
    // DE 24/12 09h55 (a): anh trang du diem (dpiOk) cua zoom hien tai GIU toi khi anh moi ve (khong xoa ⇒ khong
    // roi xuong o thu nho/o vuong, khong can lop net). Anh cu chi bi thay boi anh render day du ke tiep.
    const bool giuAnhTrang = pageImageDpiOk(pageIndex) && pageImageMatchesZoom(pageIndex);
    // B2 (N5/N6, sau TR_B2_STASH=1): anh bi bo ⇒ cat vao kho theo KHOA CUA CHINH ANH (bam + annotRev luc render +
    // zoom hien thi), khong theo noi dung hien tai. Ctrl+Z ve noi dung cu ⇒ khoa khop ⇒ lay lai duoc.
    static const bool b2Stash = qEnvironmentVariableIsSet("TR_B2_STASH");
    if (!giuAnhTrang) {
        if (b2Stash && m_pageImages.contains(pageIndex) && !m_pageImages.value(pageIndex).isNull()) {
            const quint64 h = m_pageImageContentHash.value(pageIndex, 0);
            if (h != 0) {
                const tr::ContentRevisionStore::Key k{pageIndex, h, m_pageImageViewZoom.value(pageIndex, -1.0),
                                                  m_pageImageAnnotRev.value(pageIndex, 0)};
                m_contentStash.put(k, m_pageImages.value(pageIndex).toImage());
            }
        }
        m_pageImages.remove(pageIndex);
        m_pageImageZoom.remove(pageIndex);
        m_pageImageViewZoom.remove(pageIndex);
        m_pageImageContentHash.remove(pageIndex);
        m_pageImageAnnotRev.remove(pageIndex);
    }
    m_imagePatchedPages.remove(pageIndex);
    // DE 24/12 11h15: anh trang giu lai ⇒ danh dau "chua va" (region moi se dan vao); anh bi bo ⇒ xoa dau.
    if (giuAnhTrang) m_pageImageStale.insert(pageIndex);
    else m_pageImageStale.remove(pageIndex);
    // B2: khoa noi dung HIEN TAI khop anh trong kho ⇒ khoi phuc lam anh tam (da danh dau stale ⇒ ve net lai theo N1).
    if (b2Stash && !m_pageImages.contains(pageIndex) && m_renderer) {
        // Trang goc (khong co noi dung sua) ⇒ pageContentHash = 0 ⇒ dung khoa kOriginalContentHash (xem ContentRevisionStore.h).
        const quint64 h = m_renderer->pageContentHash(pageIndex) != 0 ? m_renderer->pageContentHash(pageIndex) : tr::kOriginalContentHash;
        if (h != 0) {
            const tr::ContentRevisionStore::Key k{pageIndex, h, m_zoom, m_renderer->annotRevision(pageIndex)};
            const QImage back = m_contentStash.get(k);
            if (!back.isNull()) {
                m_pageImages.insert(pageIndex, QPixmap::fromImage(back));
                m_pageImageZoom.insert(pageIndex, m_zoom * devicePixelRatioF());
                m_pageImageViewZoom.insert(pageIndex, m_zoom);
                m_pageImageContentHash.insert(pageIndex, h);
                m_pageImageAnnotRev.insert(pageIndex, k.annotRevision);
                m_pageImageStale.insert(pageIndex);
                qDebug().noquote() << "[b2] khoi phuc o kho page=" << pageIndex
                                   << "hash=" << QString::number(h, 16) << "zoom=" << m_zoom;
            }
        }
    }
    m_continuousRequested.remove(pageIndex);
    m_pendingRenderScale.remove(pageIndex);
    ++m_contStoreGen[pageIndex];   // LƯỢT 37: trang bi vo hieu hoa (noi dung doi) ⇒ thu nhỏ nen
                                   // dang bay cho no phai bi bo, khong ghi lai anh cu da invalidate.
    // 🔴 LÁT C 0902 — GOC cua "qua Continuous thi khong thay ca 2, giong nhu cho ay".
    // Lop lam net (m_sharpPixmap) nam DE LEN anh nen va chi duoc cap lai khi zoom/scroll.
    // Xoa anh nen ma giu lop phu cu ⇒ nen ve lai co chu thich den dau man hinh van
    // lo anh chap cua luc CHUA co chu thich — va no nam vay cho toi khi ai do zoom
    // ("chờ" chính là đây). Khac voi truong hop 01/09 (giu lop phu khi doi tab —
    // noi dung KHONG doi): o day noi dung trang DA DOI thi lop phu ay that su CU.
    // DE 25/12 muc 1 B.1 (tiep): khong bo lop net khi chua co hinh thay. Giu m_sharpPixmap, xin lai dung vung
    // net (m_sharpRegion) qua duong dan vá (emitRegionNeeded + m_pendingSharpPatch) de dan de len.
    // Anh net loi/huy ⇒ nhanh img.isNull() o onRegionReady bo lop net cu va xin lai binh thuong.
    const bool giuNetVaVa = m_sharpPage == pageIndex && !m_sharpPixmap.isNull() && !m_sharpRegion.isEmpty()
                            && !m_keepSharpOnInvalidate && qAbs(m_sharpScale - m_zoom) < 1e-9;
    if (m_sharpPage == pageIndex && !m_keepSharpOnInvalidate && !giuNetVaVa) {
        m_sharpPage = -1;
        m_sharpTemp = false;
        m_sharpPixmap = {};
    }
    if (!m_keepSharpOnInvalidate) m_sharpSide.remove(pageIndex);
    if (m_pendingSharpPatchPage == pageIndex) { m_pendingSharpPatchPage = -1; m_pendingSharpPatch = QRect(); }
    if (giuNetVaVa) {
        m_pendingSharpPatch = m_sharpRegion;
        m_pendingSharpPatchPage = pageIndex;
        emitRegionNeeded(pageIndex, m_zoom, m_sharpRegion);
        qDebug().noquote() << "[patch] invalidate giu net page=" << pageIndex << "region=" << m_sharpRegion;
    }
    m_editTempSharpPages.insert(pageIndex);   // DE 23/12 muc 1: anh net cua trang nay se duoc render lai o scale that
    if (m_pendFullPage == pageIndex) {
        m_fullRegionTimer->stop();
        m_pendFullPage = -1;
        m_pendFullRect = {};
        m_pendCoreRect = {};
    }
    // Content changes do not scroll or zoom, so neither of those paths will
    // restart sharpening. Rebuild the visible region for the new revision too;
    // the full-page raster is capped and cannot supply 400% display pixels.
    tr::editphase::mark("view-update-req-invalidate",0,0,pageIndex,0);
    // DE 25/12 16h35: sau sua/Undo goi duong vung net NGAY. Bo dem hoan con sot tu lan truoc khong duoc giu
    // yeu cau nét them nhieu nhip (moi nhip ~60 ms) khi noi dung vua doi.
    m_sharpDefer = 0;
    if (isVisible() && contentEditPageVisible(pageIndex)) m_sharpTimer->start();
    // Lop chu thich ngoai cua trang nay da doi => vung sac net cu het hieu luc.
    if (m_fgnRegPage == pageIndex) clearForeignAnnotRegion();
    // 🔴🔴 BO 2026-09-01 — day la GOC cua "Single co markup, Continuous khong".
    // Ham nay lam moi ANH TRANG. Markup la LOP RIENG (owner chot) nen no KHONG duoc
    // dinh liu gi o day. Ban cu xoa luon kho visuals ⇒ moi lan sua markup:
    //   refreshAnnotVisuals (bat dong bo) chay truoc → invalidatePage XOA visuals →
    //   neu ban refresh da ve xong TU BO DEM truoc do thi khong con ai day visuals lai nua
    //   ⇒ nen da giau markup cua ta, overlay lai rong ⇒ MARKUP BIEN MAT.
    // Single khong co dong tac xoa nay nen Single van hien — dung nhu owner quan sat.
    // LÁT A 09/02: khong con kho rieng de xoa — ca hai view doc DocTab::visualsCache.
    qDebug() << "[markup] invalidatePage page=" << pageIndex << "(giu nguyen lop markup)";
    // B2 (N5/N6, chan doan, sau TR_B2_STASH=1, mac dinh tat): ghi khoa noi dung + phien ban chu thich
    // luc invalidate de do Ctrl+Z co dua khoa ve gia tri cu hay khong. Khong doi hanh vi ve.
    static const bool b2Log = qEnvironmentVariableIsSet("TR_B2_STASH");
    if (b2Log && m_renderer)
        qDebug().noquote() << "[b2] invalidate page=" << pageIndex
                           << "hash=" << QString::number(m_renderer->pageContentHash(pageIndex), 16)
                           << "annotRev=" << m_renderer->annotRevision(pageIndex) << "anhAnnotRev=" << m_pageImageAnnotRev.value(pageIndex, 0)
                           << "anhHash=" << QString::number(m_pageImageContentHash.value(pageIndex, 0), 16);
}

// ── Chon/keo markup (SPEC_CONTINUOUS_MARKUP_EDIT_2026-08-16) ────────────────
// rectPdf o TOA DO HIEN THI (Y-down, da ap /Rotate + pageBoxOrigin) — cung
// khong gian voi AnnotInfo.rect nen ve thang khong can quy doi lai.

void ContinuousView::setSelectedAnnot(int page, const QRectF& rectPdf) {
    m_dragPixelDelta = QPointF();
    m_selPage  = page;
    m_selRect  = rectPdf;
    m_hasSel   = true;
    viewport()->update();
}

void ContinuousView::setSelectResizable(bool on) {
    m_selResizable = on;
    viewport()->update();
}

void ContinuousView::startMarquee(int page, const QPoint& widgetPos) {
    m_marquee = true;
    m_marqPage = page;
    m_marqStartCanvas = m_marqEndCanvas = widgetPos + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    viewport()->update();
}

void ContinuousView::setSelectedGroup(const QList<QRectF>& rectsDisp) {
    m_groupRects = rectsDisp;
    viewport()->update();
}

void ContinuousView::clearSelectedAnnot() {
    m_groupRects.clear();
    m_hasSel = false;
    m_selPage = -1;
    m_selResizable = false;
    m_resizingCorner = -1;
    clearDragTarget();
    viewport()->update();
}

void ContinuousView::setDragTarget(const QString& uid, const QString& ghostText,
                                   float fontSizePt, const QColor& ghostColor) {
    m_dragUid = uid;
    Q_UNUSED(ghostText); Q_UNUSED(fontSizePt); Q_UNUSED(ghostColor);
}

void ContinuousView::clearDragTarget() {
    m_dragUid.clear();
}

void ContinuousView::setDragNote(const QRectF& rPt) {
    m_dragNoteRect = rPt;
    m_dragNoteOffsetPt = QPointF();
    viewport()->update();
}

void ContinuousView::clearDragState() {
    m_dragPixelDelta = QPointF();
    m_dragNoteRect = QRectF();
    m_dragNoteOffsetPt = QPointF();
    m_dragUid.clear();
    m_draggingAnnot = false;
    m_resizingCorner = -1;
    viewport()->update();
}

// ── Resize handles (Insert Image, SPEC_INSERT_IMAGE_2026-08-30) ───────────────
QPointF ContinuousView::selHandlePos(int corner) const {
    const QRectF r = m_selRect;
    switch (corner) {
        case 1: return QPointF(r.right(), r.top());
        case 2: return QPointF(r.right(), r.bottom());
        case 3: return QPointF(r.left(),  r.bottom());
        default: return QPointF(r.left(), r.top());
    }
}

int ContinuousView::handleAt(const QPointF& dispPt) const {
    if (!m_hasSel || !m_selResizable) return -1;
    const double tol = 8.0 / m_zoom;
    for (int c = 0; c < 4; ++c) {
        const QPointF h = selHandlePos(c);
        if (qAbs(dispPt.x() - h.x()) <= tol && qAbs(dispPt.y() - h.y()) <= tol)
            return c;
    }
    return -1;
}

QPointF ContinuousView::selPageWidgetToDisp(const QPoint& widgetPos) const {
    const int sx = horizontalScrollBar()->value();
    const int sy = verticalScrollBar()->value();
    return QPointF((widgetPos.x() + sx - pageLeftX(m_selPage)) / m_zoom,
                   (widgetPos.y() + sy - pageTopY(m_selPage)) / m_zoom);
}

QRectF ContinuousView::resizeRectFor(int corner, const QPointF& drag, bool keepAspect) const {
    const QRectF orig = m_resizeOrigRect;
    const QPointF anchor = selHandlePos((corner + 2) % 4);
    const double kMin = 20.0 / m_zoom;
    const double kAspect = orig.height() / qMax(0.1, orig.width());
    double w = drag.x() - anchor.x();
    double h = drag.y() - anchor.y();
    if (keepAspect) {
        const bool dir = (w * h >= 0.0);
        const double hw = qMax(qAbs(w), kMin);
        w = (w >= 0.0 ? 1.0 : -1.0) * hw;
        h = (dir ? (w >= 0.0 ? 1.0 : -1.0) : (w >= 0.0 ? -1.0 : 1.0)) * hw * kAspect;
    }
    QRectF nr = QRectF(anchor, QPointF(anchor.x() + w, anchor.y() + h)).normalized();
    if (nr.width()  < kMin) { double c = nr.center().x(); nr.setLeft(c - kMin / 2); nr.setRight(c + kMin / 2); }
    if (nr.height() < kMin) { double c = nr.center().y(); nr.setTop(c - kMin / 2); nr.setBottom(c + kMin / 2); }
    return nr;
}

bool ContinuousView::resolvePageDisplayPos(const QPoint& widgetPos, int* page, QPointF* dispPt) const {
    if (!m_doc || !m_doc->isOpen() || m_pageCount == 0) return false;
    const QPoint canvasPos = widgetPos
        + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    const auto yr = visiblePageYRange(canvasPos.y(), canvasPos.y() + 1);   // T17
    for (int i = yr.first; i < yr.second; ++i) {
        const int left = pageLeftX(i), top = pageTopY(i);
        const int right = left + pageW(i), bottom = top + pageH(i);
        if (canvasPos.x() >= left && canvasPos.x() < right
            && canvasPos.y() >= top && canvasPos.y() < bottom) {
            if (page) *page = i;
            if (dispPt) *dispPt = QPointF((canvasPos.x() - left) / m_zoom,
                                          (canvasPos.y() - top) / m_zoom);
            return true;
        }
    }
    return false;
}

bool ContinuousView::probeViewportCenter(int* page, QPointF* dispCenter) const {
    if (!viewport() || viewport()->width() <= 0 || viewport()->height() <= 0) return false;
    const QPoint center = viewport()->rect().center();
    return resolvePageDisplayPos(center, page, dispCenter);
}

void ContinuousView::probeSimulatePickDrag(int page, const QPointF& pressDisp, const QPointF& dragDisp) {
    if (page < 0 || page >= m_pageCount) return;
    int scrollX = horizontalScrollBar()->value();
    int scrollY = verticalScrollBar()->value();
    const QPointF pressW(pageLeftX(page) + pressDisp.x() * m_zoom - scrollX,
                         pageTopY(page) + pressDisp.y() * m_zoom - scrollY);
    const QPointF relW(pressW.x() + dragDisp.x() * m_zoom,
                       pressW.y() + dragDisp.y() * m_zoom);
    // Nhan chuot trai → pick (MainWindow handler chay dong bo, dat m_hasSel).
    {
        QMouseEvent pe(QEvent::MouseButtonPress, pressW, pressW,
                       Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        mousePressEvent(&pe);
    }
    // Keo → cap nhat khung chon.
    {
        QMouseEvent me(QEvent::MouseMove, relW, relW,
                       Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        mouseMoveEvent(&me);
    }
    // Tha → emit annotationMoveRequested.
    {
        QMouseEvent re(QEvent::MouseButtonRelease, relW, relW,
                       Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        mouseReleaseEvent(&re);
    }
}

void ContinuousView::prewarmGl()
{
    auto* glw = qobject_cast<QOpenGLWidget*>(viewport());
    if (!glw || glw->isValid() || isVisible()) return;
    QElapsedTimer t; t.start();
    m_warmDraw = true;
    show();                        // khong processEvents giua show/hide => khong ve ra man hinh
    const QImage img = glw->grabFramebuffer();
    hide();
    m_warmDraw = false;
    qDebug().noquote() << "[glwarm] ContinuousView prewarm ms=" << t.elapsed() << "valid=" << glw->isValid() << "img=" << img.size();
}

// ── QAbstractScrollArea overrides ─────────────────────────────────────────────

void ContinuousView::scrollContentsBy(int /*dx*/, int /*dy*/)
{
    QElapsedTimer _e; _e.start();
    syncTileView();   // TileView L2 (chi khi TR_TILEVIEW=1)
    viewport()->update();
    requestVisiblePages();
    m_scrollTimer->start();
    m_sharpTimer->start();
    if (m_prewarmTimer) m_prewarmTimer->start();   // dung yen >= 200 ms moi ve san
    const qint64 _m = _e.elapsed();
    if (_m > 20) qDebug().noquote() << "[scrollms] scrollContentsBy ms=" << _m;
}

void ContinuousView::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScrollBars();
    syncTileView();   // TileView L2 (chi khi TR_TILEVIEW=1)
    requestVisiblePages();
    ensureVectorLayers();
    m_sharpTimer->start();
}

// ── Paint ─────────────────────────────────────────────────────────────────────

void ContinuousView::paintEvent(QPaintEvent* event)
{
    tlMark("paint", QStringLiteral("sharpPage=%1 sharpEmpty=%2").arg(m_sharpPage).arg(m_sharpPixmap.isNull() ? 1 : 0));
    // E6 (17h35 15/12): pha paint de tach khoang "job xong -> anh len man hinh" (chi khi TR_EDIT_PHASE_AUDIT).
    tr::editphase::Scope paintPhase("view-paint");
    QElapsedTimer _pt;
    _pt.start();
    
    { static bool logged = false;
      if (!logged) {
          qDebug() << "[cont] viewport=" << (qobject_cast<QOpenGLWidget*>(viewport()) ? "QOpenGLWidget" : "plain");
          logged = true;
      }
    }

    QElapsedTimer paintTimer;
    paintTimer.start();
    qint64 pfShadow = 0, pfVec = 0, pfFgn = 0, pfPix = 0, pfRest = 0, pfT = 0; int pfPages = 0; qint64 pfOverlay = 0;   // DE 21/12: lop phu (highlight/chon/flash) sau anh, do rieng de tach restLoop   // DB-ZOOMNET: do paint
    int blurVisible = 0;   // [zoomms] trang trong vung nhin chua co anh dung muc zoom hien tai (sau khi tru vung net phu)
    int blurRaw = 0;       // [zoomms] nhu tren nhung KHONG tru vung net (do de doi chieu voi ban cu)
    int shownVisible = 0;  // [zoomms] trang trong vung nhin da co ANH CU (co gian) de ve ngay
    int emptyVisible = 0;  // [zoomms] O TRONG: trang trong vung nhin KHONG co anh, khong co lowres, khong co thumbnail
    QElapsedTimer pfClock; pfClock.start();

    QPainter p(viewport());
    if (pfClock.elapsed() > 30) qDebug().noquote() << "[paintprof] QPainter begin ms=" << pfClock.elapsed();   // DB-ZOOMNET2
    p.setRenderHint(QPainter::SmoothPixmapTransform);

    // Background
    // Mau nen ban (sau to giay) theo theme HC: dark => #000000, light => bgAlt. bb-ok
    QColor bg = m_darkMode ? QColor(darkHC().deskBg) : QColor(lightHC().deskBg);  // bb-ok: mau du lieu/overlay/test
    { tr::editphase::Scope bgPhase("paint-bg"); p.fillRect(viewport()->rect(), bg); }   // E6 diagnostic (phase audit only)

    if (m_pageCount == 0) {
        // LƯỢT 35: KHONG ve chu o day nua. Ve text bang QPainter len viewport
        // QOpenGLWidget sau khi GL resource cua cac tab bi huy => glyph cache GL hong
        // => chu be/bien dang (owner bao r33h). Man chao bay gio la tab "Welcome"
        // (PdfView widget thuong, ve bang CPU) — MainWindow an ContinuousView khi
        // khong con tai lieu nao. Chi giu nen ban.
        if (m_warmDraw) {   // DB-ZOOMNET2: nap texture lon 1 lan de driver khoi tao duong ve anh
            QImage im(1234, 872, QImage::Format_ARGB32_Premultiplied); im.fill(Qt::white);
            const QPixmap px = QPixmap::fromImage(im);
            p.drawPixmap(viewport()->rect(), px, px.rect());
        }
        return;
    }

    int scrollX = horizontalScrollBar()->value();
    int scrollY = verticalScrollBar()->value();
    int vpW     = viewport()->width();
    int vpH     = viewport()->height();
    const QRect paintRect = event ? event->rect() : viewport()->rect();

    // Nghiem thu bang so (SPEC_SEARCH_STATE_R3): dem highlight duoc ve.
    int hlTotalPages = 0;
    int hlVisiblePages = 0;
    int hlDrawnRects = 0;
    for (auto it = m_highlightsByPage.constBegin(); it != m_highlightsByPage.constEnd(); ++it)
        if (!it->isEmpty()) ++hlTotalPages;

    { tr::editphase::Scope pageLoopPhase("paint-page-loop");
    const auto yr = visiblePageYRange(scrollY, scrollY + vpH);
    for (int i = yr.first; i < yr.second; ++i) {
        // Canvas rect of this page
        int cx = pageLeftX(i);
        int cy = pageTopY(i);
        int cw = pageW(i);
        int ch = pageH(i);

        // Quick visibility test (canvas coords vs scroll window)
        if (cy + ch <= scrollY || cy >= scrollY + vpH) continue;
        if (cx + cw <= scrollX || cx >= scrollX + vpW) continue;
        // DE 15/12 muc 3: trang khong cham vung can ve (event->rect, cong 12 px cho bong va vien) thi bo qua.
        // Qt cat moi net ve theo vung nay, nen cac trang bi bo khong doi pixel nao trong vung.
        // Trang co highlight van duoc giu de so dem [hl] (nghiem thu bang so) khong doi.
        const auto hlPage = m_highlightsByPage.constFind(i);
        const bool pageHasHighlight = hlPage != m_highlightsByPage.constEnd() && !hlPage->isEmpty();
        if (!pageHasHighlight && !paintRect.adjusted(-12, -12, 12, 12).intersects(QRect(cx - scrollX, cy - scrollY, cw, ch))) continue;

        // Convert canvas rect to viewport coords
        int vx = cx - scrollX;
        int vy = cy - scrollY;

        ++pfPages; pfT = pfClock.nsecsElapsed();
        // [zoomms] "net" = khop zoom VA du pixel cho DPI man hinh (canh dai x zoom x DPR, sai so 2%).
        // Chi dung cho bo do; khong doi cach ve.
        {
            const auto imIt = m_pageImages.constFind(i);
            const QSizeF ps = pageSizePt(i);
            const double needPx = qMax(ps.width(), ps.height()) * m_zoom * devicePixelRatioF() * 0.98;
            const bool dpiOk = imIt != m_pageImages.constEnd() && !imIt->isNull()
                               && qreal(qMax(imIt->width(), imIt->height())) >= needPx;
            // DE 09h00+: trang NANG co anh du pixel cho zoom hien tai (dpiOk) duoc coi net du the nao
            // ti le the cua anh con mang zoom cu: ve lai trang nang ton vai giay, khong can thiet.
            const bool heavyPageEnough = dpiOk && m_renderer && m_renderer->pageIsHeavy(i);
            if ((!pageImageMatchesZoom(i) && !heavyPageEnough) || !dpiOk) {
                ++blurRaw;
                // DE 09h00 (a): "ra net" = CA vung nhin net DPI man hinh. Neu vung net hien tai (dung zoom,
                // cung trang) phu PHAN DANG NHIN cua trang thi trang da net ngay; khong cho downscale toan
                // trang (~1,5 s, log 'downscale-xong') moi ve. Anh trang van duoc thay sau khi xong.
                bool covered = false;
                if (i == m_sharpPage && qAbs(m_sharpScale - m_zoom) < 1e-9 && !m_sharpPixmap.isNull()) {
                    const int vL = qMax(scrollX, cx), vT = qMax(scrollY, cy);
                    const QRect vis(vL - cx, vT - cy, qMin(scrollX + vpW, cx + cw) - vL, qMin(scrollY + vpH, cy + ch) - vT);
                    covered = vis.isValid() && m_sharpRegion.contains(vis);
                }
                if (!covered) {
                ++blurVisible;
                // [zoomms] ghi trang nao con mo (bo do: biet o nao giu khung mo lau)
                // Chi ghi 1 lan moi (trang, nac zoom): ghi moi khung lam I/O log tang thoi gian paint do chinh bo do.
                static qint64 s_blurLoggedWheelT0 = -1;
                static QSet<int> s_blurLogged;
                if (s_zoomPending) {
                    if (s_blurLoggedWheelT0 != s_zoomWheelT0) { s_blurLoggedWheelT0 = s_zoomWheelT0; s_blurLogged.clear(); }
                    if (!s_blurLogged.contains(i)) {
                        s_blurLogged.insert(i);
                        qDebug().noquote() << "[zoomms] blur page=" << i
                            << "activeRender=" << (m_renderer ? m_renderer->isContinuousPageActive(i) : false);
                    }
                }
                }
            }
        }
        // Drop shadow (offset 4 px, semi-transparent)
        // DB-01: bong mem nhieu lop (truoc: khoi den cung lech kShadow)
        // DB-ZOOMNET: bong chi nhin thay o VIEN NGOAI trang (trang duoc to trang de len) ⇒ chi to phan
        // nam ngoai trang, giam fill-rate 8 lop x ca khoi; hinh anh y het.
        {
            tr::editphase::Scope shadowPhase("paint-shadow");
            // E6 (DE 16/12 muc 1): the rings are composed once per (size, theme) (tr::ui::pageShadowImage) and blitted.
            // Source-over is associative, so this matches the per-frame draws within rounding (TestEditShadowParity).
            // Opt-in (TR_EDIT_SHADOW_CACHE): max diff measured 5 levels (target 4), so the default path stays per-frame.
            static const bool shadowCacheOn = qEnvironmentVariableIsSet("TR_EDIT_SHADOW_CACHE");
            if (shadowCacheOn) {
                if (m_shadowCache.isNull() || m_shadowCacheSize != QSize(cw, ch) || m_shadowCacheDark != m_darkMode) {
                    m_shadowCache = tr::ui::pageShadowImage(cw, ch, m_darkMode);
                    m_shadowCacheSize = QSize(cw, ch);
                    m_shadowCacheDark = m_darkMode;
                }
                p.drawImage(vx - tr::ui::kPageShadowMargin, vy - tr::ui::kPageShadowMargin, m_shadowCache);
            } else {
                tr::ui::drawPageShadowDirect(p, vx, vy, cw, ch, m_darkMode);
            }
        }

        // DB-01: vien 1px tach trang khoi nen (sang: xam mo; toi: sang mo)
        p.setPen(m_darkMode ? QColor(255, 255, 255, 46) : QColor(15, 30, 60, 28));  // bb-ok: mau du lieu/overlay/test
        p.setBrush(Qt::NoBrush);
        p.drawRect(vx - 1, vy - 1, cw + 1, ch + 1);

        // White page background
        p.fillRect(vx, vy, cw, ch, Qt::white);  // bb-ok: mau du lieu/overlay/test

        pfShadow += pfClock.nsecsElapsed() - pfT; pfT = pfClock.nsecsElapsed();
        // TileView L2 (TR_TILEVIEW=1): nen trang = cac o TileView; bo qua vector/raster/anh cu.
        // Khong co co => m_tv == nullptr, khoi duoi chay y nhu cu.
        const bool tvOn = m_tv != nullptr;
        if (tvOn) {
            QElapsedTimer tvT; tvT.start();
            m_tv->paint(p, i, QPointF(vx, vy), devicePixelRatioF());
            static int tvPaints = 0; static qint64 tvMs = 0;   // chan doan do: so lan ve va tong ms
            tvMs += tvT.elapsed();
            if (++tvPaints % 50 == 0) qDebug().noquote() << "[tvpaint] lan=" << tvPaints << "tongMs=" << tvMs;
        }
        if (!tvOn) {
        tr::editphase::Scope vecSectionPhase("paint-vector-section");   // E6 diagnostic
        // Vector overlay
        bool drewVector = false;
        tr::editphase::Scope vectorPhase("paint-vector-stage");   // E6 diagnostic
        auto vit = m_vecStore->constFind(i);
        if (vit != m_vecStore->constEnd() && *vit && (*vit)->isReady() && (*vit)->isComplete()
            && !rasterOnlyApplies(i) && !restingPdfiumOverVector(i)) {
            const QSizeF vpSize = (*vit)->pageSizePt();
            if (vpSize.width() > 0 && vpSize.height() > 0) {
                const int rot = (*vit)->rotation() & 3;
                const double sx = (rot & 1) ? (cw / vpSize.height()) : (cw / vpSize.width());
                const double sy = (rot & 1) ? (ch / vpSize.width())  : (ch / vpSize.height());
                QMatrix4x4 mvp;
                mvp.ortho(0.f, (float)vpW, (float)vpH, 0.f, -1.f, 1.f);
                mvp.translate((float)vx, (float)vy, 0.f);
                switch (rot) {
                    case 1: mvp.translate((float)cw, 0.f, 0.f);       mvp.rotate(90.f,  0.f,0.f,1.f); break;
                    case 2: mvp.translate((float)cw, (float)ch, 0.f); mvp.rotate(180.f, 0.f,0.f,1.f); break;
                    case 3: mvp.translate(0.f, (float)ch, 0.f);       mvp.rotate(270.f, 0.f,0.f,1.f); break;
                    default: break;
                }
                mvp.scale((float)sx, (float)sy, 1.f);
                const float pxPerPt = (float)sx;
                p.beginNativePainting();
                QOpenGLContext* ctx = QOpenGLContext::currentContext();
                if (!ctx) {
                    qDebug().noquote() << "[contpaint] SKIP vector - KHONG co GL context page=" << i;
                    p.endNativePainting();
                    // khong ve vector cho trang nay; drewVector giu nguyen false ->
                    // raster lo phan hien thi
                } else {
                if (!m_vgrInit) { m_vgr.initialize(); m_vgrInit = true; }
                {
                    QVector4D c0 = mvp * QVector4D(0, 0, 0, 1);
                    QVector4D c1 = mvp * QVector4D((float)vpW, (float)vpH, 0, 1);
                    static int s_i = -1; static float s_vx = -1, s_vy = -1;
                    static int s_cw = -1, s_ch = -1;
                    static int s_vpW = -1, s_vpH = -1;
                    static float s_c0x = 0, s_c0y = 0, s_c1x = 0, s_c1y = 0;
                    if (i != s_i || vx != s_vx || vy != s_vy || cw != s_cw || ch != s_ch
                        || vpW != s_vpW || vpH != s_vpH
                        || qAbs(c0.x() - s_c0x) > 0.01f || qAbs(c0.y() - s_c0y) > 0.01f
                        || qAbs(c1.x() - s_c1x) > 0.01f || qAbs(c1.y() - s_c1y) > 0.01f) {
                        qDebug().noquote() << "[cont] page=" << i << "vx=" << vx << "vy=" << vy
                                           << "cw=" << cw << "ch=" << ch
                                           << "vpW=" << vpW << "vpH=" << vpH
                                           << "ndc0=(" << c0.x() << "," << c0.y() << ")"
                                           << "ndc1=(" << c1.x() << "," << c1.y() << ")";
                        s_i = i; s_vx = vx; s_vy = vy; s_cw = cw; s_ch = ch;
                        s_vpW = vpW; s_vpH = vpH;
                        s_c0x = c0.x(); s_c0y = c0.y(); s_c1x = c1.x(); s_c1y = c1.y();
                    }
                }
                {
                    QOpenGLFunctions* gl = ctx->functions();
                    const qreal dpr = devicePixelRatioF();
                    const int sx = int(std::floor(vx * dpr));
                    const int sy = int(std::floor((vpH - (vy + ch)) * dpr));
                    const int sw = int(std::ceil(cw * dpr));
                    const int sh = int(std::ceil(ch * dpr));
                    GLint prevBox[4] = {0,0,0,0};
                    gl->glGetIntegerv(GL_SCISSOR_BOX, prevBox);
                    GLboolean prevOn = gl->glIsEnabled(GL_SCISSOR_TEST);
                    gl->glEnable(GL_SCISSOR_TEST);
                    gl->glScissor(sx, sy, qMax(0, sw), qMax(0, sh));

QElapsedTimer _dt; _dt.start();
                    m_vgr.draw(*(*vit), mvp, QSize(vpW, vpH), pxPerPt);
                    const qint64 _dms = _dt.elapsed(); if (_dms > 30) qDebug().noquote() << "[contpaint] vgr.draw page=" << i << " ms=" << _dms;
                    if (m_vgr.takePendingUploads())   // tile chu con thieu texture ⇒ ve tiep khung sau, KHONG dung hinh
                        QMetaObject::invokeMethod(viewport(), "update", Qt::QueuedConnection);
                    
                    if (prevOn)
                        gl->glScissor(prevBox[0], prevBox[1], prevBox[2], prevBox[3]);
                    else
                        gl->glDisable(GL_SCISSOR_TEST);
                }
                p.endNativePainting();
                drewVector = true;
                }

            }
        }

        pfVec += pfClock.nsecsElapsed() - pfT; pfT = pfClock.nsecsElapsed();
        vectorPhase.finish();
        // Lop bu foreign annot (C1): ve DE LEN lop vector ngay sau khi lop vector xong
        // (cho drewVector == true), lam GIONG PdfGpuView::drawForeignAnnotLayers — dung
        // he toa do (vx, vy, cw, ch) cua trang i trong ContinuousView.
        if (drewVector) {
            auto fit = m_fgnLayers.constFind(i);
            if (fit != m_fgnLayers.constEnd() && *fit && (*fit)->isReady()
                && (*fit)->pageIndex() == i && !(*fit)->image().isNull()) {
                // Nghiem thu (SPEC_BO_RASTERONLY 2026-08-30): trang markup ngoai ve bang
                // lop vector NEN + lop bu DE LEN, dung nhu Single.
                qDebug().noquote() << "[contvec] vector + lop bu page=" << i;
                p.save();
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                p.drawImage(QRectF(vx, vy, cw, ch), (*fit)->image());
                p.restore();
            }
            // VUNG SAC NET (theo dung zoom hien tai) DE LEN lop bu THO — giong
            // PdfGpuView::drawForeignAnnotLayers. Lop bu toan trang duoc dung o mot muc zoom
            // (maxPx=900/1103) nen bi keo gian khi zoom len => chu thich doi tac nhoe; vung
            // nay thay dung pixel o 1:1. Anh trong suot: chi pixel chu thich duoc ghi.
            // DE 25/12 17h40 (loi 2): khi zoom doi, vung cu KHONG duoc bo (khung may do bien mat tới ~1 s). Ve vung cu
            // co gian theo ti le cho toi khi vung moi cung zoom duoc dat; vung moi thay the ngay khi san sang.
            if (m_fgnRegPage == i && m_fgnRegScale > 1e-6 && !m_fgnRegImg.isNull()) {
                p.save();
                if (qAbs(m_fgnRegScale - m_zoom) < 1e-6) {
                    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                    p.drawImage(QPoint(vx + m_fgnRegRect.x(), vy + m_fgnRegRect.y()), m_fgnRegImg);
                } else {
                    const double ratio = m_zoom / m_fgnRegScale;
                    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    p.drawImage(QRectF(vx + m_fgnRegRect.x() * ratio, vy + m_fgnRegRect.y() * ratio,
                                       m_fgnRegRect.width() * ratio, m_fgnRegRect.height() * ratio),
                                m_fgnRegImg);
                }
                p.restore();
            }
        }

        pfFgn += pfClock.nsecsElapsed() - pfT; pfT = pfClock.nsecsElapsed();
        {   // E6 chan doan: khoang phai (nhanh raster) chi tinh trong block nay
        tr::editphase::Scope rasterPhase("paint-raster-branch");   // E6 diagnostic
        // Page content — skip raster + sharp region when vector layer is present
        if (!drewVector) {
            if (m_pageImages.contains(i)) {
                const QPixmap& px = m_pageImages[i];
                ++shownVisible;
                if (tr::editphase::enabled()) {   // E6 chan doan (chi audit): anh nen trang co phu vung paint khong
                    const QRect dest(vx, vy, cw, ch);
                    const QRect hit = dest.intersected(paintRect);
                    tr::editphase::mark("paint-raster-dest-area", 0, static_cast<quint64>(dest.width()) * dest.height(),
                                        i, static_cast<quint64>(hit.width()) * hit.height());
                }
                {   // DB-ZOOMNET: do rieng tung lenh ve anh nen (lan dau cua moi pixmap = nap texture GL)
                    static QSet<qint64> sSeen; const qint64 ck = px.cacheKey();
                    const bool lanDau = !sSeen.contains(ck); if (lanDau) { if (sSeen.size() > 256) sSeen.clear(); sSeen.insert(ck); }
                    tr::editphase::Scope pageImagePhase("paint-page-image");
                    QElapsedTimer dt; dt.start();
                    p.drawPixmap(QRect(vx, vy, cw, ch), px, px.rect());
                    if (dt.elapsed() > 15)
                        qDebug().noquote() << "[paintprof] drawPixmap nen page=" << i << "px=" << px.width() << "x" << px.height()
                                           << "dest=" << cw << "x" << ch << "ms=" << dt.elapsed() << (lanDau ? "LAN-DAU" : "lai");
                }
            } else if (m_pageLowRes.contains(i)) {
                // Chua co anh full va chua co lop vector: ve ban THO keo gian ra,
                // giong PaintTile(renderMissing) cua SumatraPDF. Mo nhung CO HINH —
                // tuyet doi khong de trang trang.
                p.fillRect(vx, vy, cw, ch, m_darkMode ? QColor(45, 45, 45) : Qt::white);  // bb-ok: mau du lieu/overlay/test
                const QPixmap& lo = m_pageLowRes[i];
                // Anh tho la placeholder phong to tam: khong can smooth (smooth tren dich lon ton ~20–30 ms/lenh tren UI).
                p.save();
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                p.drawPixmap(QRect(vx, vy, cw, ch), lo, lo.rect());
                p.restore();
                // Log chi 1 lan moi trang: moi lan paint in mot dong stderr lam cham khung dau sau job (E6).
                { static QSet<int> sBac2Logged; if (sBac2Logged.size() > 256) sBac2Logged.clear();
                  tr::editphase::mark("paint-thumb-branch",0,0,i,0);
                  if (!sBac2Logged.contains(i)) { sBac2Logged.insert(i);
                      qDebug().noquote() << "[bac2] ve bang thumbnail page=" << i; } }
            } else if (m_pagePreview.contains(i)) {
                // 1027: trang nang (CAD hang trieu object) — ban ve DO DANG cua lat progressive hien truoc,
                // thay vi "Loading..." suot 10–20 s. Mo/thieu nhung CO HINH; anh that ve toi se de len.
                p.fillRect(vx, vy, cw, ch, m_darkMode ? QColor(45, 45, 45) : Qt::white);  // bb-ok: mau du lieu/overlay/test
                tr::editphase::mark("paint-preview-branch",0,0,i,0);   // E6 chan doan (chi audit)
                const QPixmap& pv = m_pagePreview[i];
                p.drawPixmap(QRect(vx, vy, cw, ch), pv, pv.rect());
                { static bool once = false; if (!once) { once = true; qDebug().noquote() << "[preview] VE LAN DAU (ContinuousView) page=" << i << "t_ms=" << EarlyOpen::sinceProcessStartMs(); } }
            } else {
                // L3: Thu lay ban mo tu cache muc thap (bestCachedForPage) truoc khi buoc phai ve Loading
                QImage fallback;
                if (m_renderer) {
                    fallback = m_renderer->bestCachedForPage(i);
                }
                tr::editphase::mark("paint-fallback-branch",0,0,i,fallback.isNull()?0:1);   // E6 chan doan (chi audit)
                if (!fallback.isNull()) {
                    setPageLowRes(i, fallback);
                    p.fillRect(vx, vy, cw, ch, m_darkMode ? QColor(45, 45, 45) : Qt::white);  // bb-ok: mau du lieu/overlay/test
                    const QPixmap& lo = m_pageLowRes[i];
                    p.drawPixmap(QRect(vx, vy, cw, ch), lo, lo.rect());
                } else {
                    ++emptyVisible;   // [zoomms] o trong (DE (b))
                    // Khong co gi de ve — nen tron + bao "Loading" de user khong tuong
                    // treo roi bam chong lam app Not Responding (owner 30/08). Chu bien
                    // mat khi co noi dung (vector/raster/lowres) ve de len.
                    tr::editphase::mark("paint-loading-branch",0,0,i,0);   // E6 chan doan (chi audit)
                    p.fillRect(vx, vy, cw, ch, m_darkMode ? QColor(45, 45, 45) : Qt::white);  // bb-ok: mau du lieu/overlay/test
                    // LUOT 42 (30/09): chu Loading ve qua QImage CPU, khong qua glyph
                    // cache GL (viewport la QOpenGLWidget, xem LoadingBadge.h).
                    const QColor loadingColor = m_darkMode ? QColor(190, 190, 190) : QColor(150, 150, 150);  // bb-ok: mau du lieu/overlay/test
                    const QImage badge = loadingBadgeImage(QStringLiteral("Loading..."), 11, false,
                                                            loadingColor, devicePixelRatioF());
                    drawLoadingBadge(p, QRectF(vx, vy, cw, ch * 0.9), badge);
                }
            }
            // CEO 25/12: VUNG NET la LOP TREN CUNG, ve cho MOI nhanh nen (anh trang / tho / preview / chua co gi).
            // Truoc day chi ve khi da co anh nen ⇒ vung net nap xong (~20 ms) ma man hinh van trang.
            if (i == m_sharpPage && !m_sharpPixmap.isNull()) {
                tr::editphase::Scope sharpPhase("paint-sharp-1to1");
                // DE 25/12 16h27 (chan doan N1, env TR_N1_DIAG=1): lop net dang ve o ti le nao, co khop zoom khong.
                static const bool n1Diag = qEnvironmentVariableIntValue("TR_N1_DIAG") > 0;
                if (n1Diag)
                    qDebug().noquote() << "[n1diag] paint-sharp page=" << i << "sharpScale=" << m_sharpScale
                                       << "zoom=" << m_zoom << "pix=" << m_sharpPixmap.size()
                                       << "region=" << m_sharpRegion;
                QElapsedTimer dt2; dt2.start();
                if (qAbs(m_sharpScale - m_zoom) < 1e-9) {
                    p.drawPixmap(QPoint(vx + m_sharpRegion.x(), vy + m_sharpRegion.y()), m_sharpPixmap);
                } else if (m_sharpScale > 1e-6) {
                    const double ratio = m_zoom / m_sharpScale;
                    p.drawPixmap(QRect(vx + qRound(m_sharpRegion.x() * ratio), vy + qRound(m_sharpRegion.y() * ratio),
                                       qMax(1, qRound(m_sharpPixmap.width() * ratio)),
                                       qMax(1, qRound(m_sharpPixmap.height() * ratio))),
                                 m_sharpPixmap, m_sharpPixmap.rect());
                }
                if (dt2.elapsed() > 30)
                    qDebug().noquote() << "[paintprof] drawPixmap vungnet ms=" << dt2.elapsed() << m_sharpPixmap.size();
            }
            // DE 25/12 B1 (N3): lop net cua trang khac trang giua (cung cach ve, theo ti le cua no).
            if (auto sit = m_sharpSide.constFind(i); sit != m_sharpSide.constEnd() && !sit->pix.isNull() && sit->scale > 1e-6) {
                const double ratio = m_zoom / sit->scale;
                p.drawPixmap(QRect(vx + qRound(sit->region.x() * ratio), vy + qRound(sit->region.y() * ratio),
                                   qMax(1, qRound(sit->pix.width() * ratio)),
                                   qMax(1, qRound(sit->pix.height() * ratio))),
                             sit->pix, sit->pix.rect());
            }
        }
        }
        }   // het if (!tvOn)
        // DE 24/12 12h05 muc 3: lop chu tam ve SAU moi nhanh, ngoai moi nhanh ve trang (ke ca vector/tvOn).
        if (auto tt = m_tempText.constFind(i); tt != m_tempText.constEnd()) {
            // DE 24/12 13h25: boundsPt la toa do HIEN THI (pdfToDisplay: pt, y xuong) ⇒ chi nhan ti le trang
            // dang ve (cw/ch = kich thuoc trang tren man hinh). Khong dung bbox PDF tho (sai khi trang lech goc).
            const QSizeF tpt = pageSizePt(i);
            const double sx = tpt.width() > 0 ? cw / tpt.width() : 0.0, sy = tpt.height() > 0 ? ch / tpt.height() : 0.0;
            const QRect cell = (sx > 0 && sy > 0) ? QRectF(tt->boundsPt.left() * sx, tt->boundsPt.top() * sy,
                                      tt->boundsPt.width() * sx, tt->boundsPt.height() * sy)
                                   .toAlignedRect().intersected(QRect(0, 0, cw, ch)) : QRect();
            // DE 28/12 22h55 muc 2 (chan doan 400 %): gate TR_TEST_INSTANCE=1, khong spam ban thuong.
            static const bool tempTextDbg = qgetenv("TR_TEST_INSTANCE") == QByteArray("1");
            if (tempTextDbg)
                qDebug().noquote() << "[tempText-paint] page=" << i << "zoom=" << m_zoom
                                   << "cell=" << cell << "cw=" << cw << "ch=" << ch;
            if (!cell.isEmpty()) {
                const QRect dst = cell.translated(vx, vy).adjusted(-1, -1, 1, 1);
                // Nen = mau that quanh o chu cu (lay luc dat lop, setTempTextLayer), khong phai trang.
                p.fillRect(dst, QColor::fromRgb(tt->bg));
                QFont f(tt->family);
                f.setPixelSize(qMax(1, qRound(tt->sizePt * sx)));
                // Tat hinting: hinting o co chu nho lam net chu tam dam hon ban PDFium (4 s).
                f.setHintingPreference(QFont::PreferNoHinting);
                p.save();
                p.setFont(f);
                p.setPen(QColor::fromRgba(tt->color));
                p.drawText(QPointF(dst.left(), dst.top() + QFontMetrics(f).ascent()), tt->text);
                p.restore();
            }
        }

        pfPix += pfClock.nsecsElapsed() - pfT; pfT = pfClock.nsecsElapsed();
        const qint64 pfOv0 = pfClock.nsecsElapsed();
        tr::editphase::Scope postPhase("paint-after-pixels");   // E6 diagnostic
        // DB-01: che do Toi — ha do chay cua giay trang (~10%) de khong choi tren nen toi; net ve giu nguyen.
        if (m_darkMode) p.fillRect(vx, vy, cw, ch, QColor(0, 0, 0, 12));  // bb-ok: mau du lieu/overlay/test

        // Search highlights cua trang nay — chi ve trang dang trong vung nhin.
        auto hit = m_highlightsByPage.constFind(i);
        if (hit != m_highlightsByPage.constEnd() && !hit->isEmpty()) {
            const QList<QRectF>& hls = *hit;
            double pwPt = m_pageSizePt[i].width();
            double phPt = m_pageSizePt[i].height();
            for (int hi = 0; hi < hls.size(); ++hi) {
                QRectF nr = hls[hi].normalized();
                if (nr.width() < 0.5 || nr.height() < 0.5) continue;
                double hx = vx + nr.x() / pwPt * cw;
                double hy = vy + nr.y() / phPt * ch;
                double hw = nr.width() / pwPt * cw;
                double hh = nr.height() / phPt * ch;
                if (i == m_highlightCurrentPage && hi == m_highlightCurrentIdx) {
                    // Vong 18 (Z4): match hien hanh MO trong suot kieu Adobe (truoc
                    // day cam dac 220 — gop y "highlight cam đạc" vong 18).
                    p.fillRect(QRectF(hx, hy, hw, hh), QColor(255, 140, 0, 110));  // bb-ok: mau du lieu/overlay/test
                    p.setPen(QPen(QColor(200, 80, 0, 170), 1.5));  // bb-ok: mau du lieu/overlay/test
                    p.drawRect(QRectF(hx, hy, hw, hh));
                } else {
                    p.fillRect(QRectF(hx, hy, hw, hh), QColor(255, 220, 0, 90));  // bb-ok: mau du lieu/overlay/test
                }
                ++hlDrawnRects;
            }
            ++hlVisiblePages;
        }

        // Vung chon chu (SPEC_TEXTSEL_ADOBE): cung DUONG quy doi hien thi nhu
        // highlight search, mau xanh ban trong suot kieu Adobe, khong vien.
        auto sit = m_selRectsByPage.constFind(i);
        if (sit != m_selRectsByPage.constEnd() && !sit->isEmpty()) {
            double pwPt = m_pageSizePt[i].width();
            double phPt = m_pageSizePt[i].height();
            for (const QRectF& nr0 : *sit) {
                QRectF nr = nr0.normalized();
                if (nr.width() < 0.5 || nr.height() < 0.5) continue;
                double hx = vx + nr.x() / pwPt * cw;
                double hy = vy + nr.y() / phPt * ch;
                double hw = nr.width() / pwPt * cw;
                double hh = nr.height() / phPt * ch;
                p.fillRect(QRectF(hx, hy, hw, hh), QColor(0, 102, 204, 89));  // rgba(0,102,204,0.35) bb-ok
            }
        }

        // Flash khung dich khi nhay link noi bo (SPEC_PDF_LINKS muc 4):
        // ve vien ~1 giay roi mo dan. rectDisp cung khong gian toa do hien thi.
        if (i == m_flashPage && !m_flashRect.isEmpty() && m_flashClock.isValid()) {
            double pwPt = m_pageSizePt[i].width();
            double phPt = m_pageSizePt[i].height();
            double fx = vx + m_flashRect.x() / (pwPt > 0 ? pwPt : 1.0) * cw;
            double fy = vy + m_flashRect.y() / (phPt > 0 ? phPt : 1.0) * ch;
            double fw = m_flashRect.width()  / (pwPt > 0 ? pwPt : 1.0) * cw;
            double fh = m_flashRect.height() / (phPt > 0 ? phPt : 1.0) * ch;
            double fade = qBound(0.0, 1.0 - m_flashClock.elapsed() / 1000.0, 1.0);
            p.setPen(QPen(QColor(255, 120, 0, int(255 * fade)),  // bb-ok: mau du lieu/overlay/test
                          qMax(1.5, 2.0 * m_zoom)));
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(fx, fy, fw, fh));
        }
        pfOverlay += pfClock.nsecsElapsed() - pfOv0;   // DE 21/12: thoi gian lop phu cua trang nay
    }

    }   // E6 diagnostic: end of paint-page-loop scope
    const qint64 pfLoopEnd = pfClock.nsecsElapsed();
    // ── BAC 2 (SPEC_SMOOTH_123 31/08): yeu cau thumbnail cho trang visible chua co noi dung ─
    const auto yr2 = visiblePageYRange(scrollY, scrollY + vpH);
    for (int i = yr2.first; i < yr2.second; ++i) {
        int cx = pageLeftX(i), cy = pageTopY(i), cw2 = pageW(i), ch2 = pageH(i);
        if (cy + ch2 <= scrollY || cy >= scrollY + vpH) continue;
        if (cx + cw2 <= scrollX || cx >= scrollX + vpW) continue;
        // Trang visible: co vector? co raster? co low-res?
        auto vit2 = m_vecStore->constFind(i);
        bool hasVector = vit2 != m_vecStore->constEnd() && *vit2 && (*vit2)->isReady() && (*vit2)->isComplete()
                         && !rasterOnlyApplies(i);
        bool hasRaster = m_pageImages.contains(i);
        bool hasLowRes = m_pageLowRes.contains(i);
        // Neu trang visible ma khong co noi dung (vector/raster/lowres) thi yeu cau thumbnail.
        // Chi yeu cau mot lan (m_thumbRequested) de tranh spam.
        // DE 25/12 (muc 3): trang dang cho noi dung moi (m_contentAwait) ⇒ khong thumbnail (anh cu se gay nham).
        // TileView (TR_TILEVIEW=1): khong xin thumbnail ca trang (buoc 5).
        if (!tileViewFlagOn() && !hasVector && !hasRaster && !hasLowRes && !m_thumbRequested.contains(i) && !m_contentAwait.contains(i)) {
            m_thumbRequested.insert(i);
            emit needThumbnail(i);
        }
    }

    {
        static int lastHlP = -1, lastHlV = -1, lastHlD = -1;
        if (hlTotalPages != lastHlP || hlVisiblePages != lastHlV || hlDrawnRects != lastHlD) {
            qInfo().noquote() << QString("[hl] pages=%1 visiblePages=%2 drawn=%3")
                .arg(hlTotalPages).arg(hlVisiblePages).arg(hlDrawnRects);
            lastHlP = hlTotalPages; lastHlV = hlVisiblePages; lastHlD = hlDrawnRects;
        }
    }

    {
        static int lastNv = -1, lastNr = -1;
        int nv = 0, nr = 0;
        const auto yr3 = visiblePageYRange(scrollY, scrollY + vpH);
        for (int i = yr3.first; i < yr3.second; ++i) {
            int cx = pageLeftX(i), cy = pageTopY(i), cw2 = pageW(i), ch2 = pageH(i);
            if (cy + ch2 <= scrollY || cy >= scrollY + vpH) continue;
            if (cx + cw2 <= scrollX || cx >= scrollX + vpW) continue;
            auto vit2 = m_vecStore->constFind(i);
            if (vit2 != m_vecStore->constEnd() && *vit2 && (*vit2)->isReady() && (*vit2)->isComplete()
                && !rasterOnlyApplies(i))
                ++nv;
            else if (m_pageImages.contains(i))
                ++nr;
        }
        if (nv != lastNv || nr != lastNr) {
            qDebug() << "[cont] paint vectorPages=" << nv << "rasterPages=" << nr << "ms=" << _pt.elapsed();
            lastNv = nv; lastNr = nr;
        }
    }

    // ── Annotation overlay visuals ────────────────────────────────────────────
    // 🔴 BO DEM 2026-08-31: dem so markup THUC SU ve ra moi luot paint. Dung de tra loi
    // dut khoat cau "mat markup khi zoom" — mat o dau: khong co visuals, hay co ma khong ve.
    {
        static int _lastN = -1, _lastVis = -1; static double _lastZ = -1;
        int nVis = 0, nOverlay = 0;
        if (m_visualsSrc)
        for (auto it = m_visualsSrc->constBegin(); it != m_visualsSrc->constEnd(); ++it) {
            if (!pageVisible(it.key())) continue;
            const int pg = it.key();
            auto vv = m_vecStore->constFind(pg);
            const bool veVec = (vv != m_vecStore->constEnd() && *vv && (*vv)->isReady()
                                && (*vv)->isComplete() && !rasterOnlyApplies(pg));
            // Dem theo DUNG luat ma ma ve dung (xem vong ve ben duoi), khong dem theo luat cu.
            for (const AnnotVisual& av : it.value()) { ++nVis; if (av.paintByOverlay) ++nOverlay; }
        }
        if (nVis != _lastVis || nOverlay != _lastN || qAbs(m_zoom - _lastZ) > 1e-9) {
            _lastVis = nVis; _lastN = nOverlay; _lastZ = m_zoom;
            qDebug().noquote() << "[markup] overlay visuals=" << nVis << "seVe=" << nOverlay
                               << "zoom=" << m_zoom;
        }
    }
    // T10 (GOP 18/12): chi cap phat/ve/upload overlay khi TRANG DANG NHIN co visual duoc ve bang overlay.
    // Truoc day: 1 annotation o bat ky trang nao ⇒ moi khung cap phat QImage toan viewport va duyet ca tai lieu.
    const auto yrOverlay = visiblePageYRange(scrollY, scrollY + vpH);
    bool anyOverlayVisible = false;
    if (m_visualsSrc && !m_visualsSrc->isEmpty()) {
        for (int i = yrOverlay.first; i < yrOverlay.second && !anyOverlayVisible; ++i) {
            auto vit = m_visualsSrc->constFind(i);
            if (vit == m_visualsSrc->constEnd()) continue;
            for (const AnnotVisual& av : *vit) if (av.paintByOverlay) { anyOverlayVisible = true; break; }
        }
    }
    if (anyOverlayVisible) {
        tr::editphase::Scope markupPhase("paint-markup-overlay");
        // GL without multisampling ignores path antialiasing; rasterize just the viewport overlay.
        // T10 (GOP 18/12 muc 2): dung lai buffer overlay (khong malloc/free 15-33 MB moi khung); chi cap phat lai khi doi kich thuoc.
        const QSize wantOv = viewport()->size() * viewport()->devicePixelRatioF();
        if (m_overlayScratch.size() != wantOv || m_overlayScratch.format() != QImage::Format_ARGB32_Premultiplied)
            m_overlayScratch = QImage(wantOv, QImage::Format_ARGB32_Premultiplied);
        QImage& overlay = m_overlayScratch;
        overlay.setDevicePixelRatio(viewport()->devicePixelRatioF());
        overlay.fill(Qt::transparent);
        {
        QPainter p(&overlay);
        p.setRenderHint(QPainter::Antialiasing, true);
        for (int i = yrOverlay.first; i < yrOverlay.second; ++i) {
            auto vit = m_visualsSrc->constFind(i);
            if (vit == m_visualsSrc->constEnd() || vit->isEmpty()) continue;

            int vx = pageLeftX(i) - scrollX;
            int vy = pageTopY(i) - scrollY;

            // Trang nay co dang duoc ve bang LOP VECTOR khong?
            auto vitV = m_vecStore->constFind(i);
            const bool veBangVector = (vitV != m_vecStore->constEnd() && *vitV
                                       && (*vitV)->isReady() && (*vitV)->isComplete()
                                       && !rasterOnlyApplies(i));
            for (const AnnotVisual& av : *vit) {
                    // 🔴 GO BO 2026-09-01 (owner: "sai font sai nen, markup bien dang").
                    // Ve FreeText/Text bang QPainter la ban VE GAN DUNG: phong chu mac dinh cua Qt,
                    // khong nen, khong vien, khong theo appearance stream (/AP) cua chu thich.
                    // No KHONG BAO GIO giong ban PDFium ve. Single dep vi Single lay comment tu
                    // ANH PDFIUM chu khong tu ban gan dung nay.
                    // ⇒ Quay ve: overlay chi ve thu no ve DUNG duoc. Comment ngoai lay tu anh raster
                    //   (PDFium ve), va do NET nay do duong lam net vung nhin (da sua cung ngay).
                    if (!av.paintByOverlay) continue;
                const bool isDragged = m_draggingAnnot && !m_dragUid.isEmpty()
                    && av.page == m_selPage && av.uid == m_dragUid;
                if (isDragged) { p.save(); p.translate(m_dragPixelDelta); }
                QPointF dOrig(vx + av.rect.x() * m_zoom, vy + av.rect.y() * m_zoom);
                QRectF dRect(dOrig, QSizeF(av.rect.width() * m_zoom, av.rect.height() * m_zoom));
                QPen strokePen(av.stroke.isValid() ? av.stroke : QColor(Qt::red), qMax(1.0, av.border * m_zoom));  // bb-ok: mau du lieu/overlay/test
                p.setPen(strokePen);
                p.setBrush(av.fill.isValid() && av.fill.alpha() > 0 ? QBrush(av.fill) : Qt::NoBrush);

                switch (av.subtype) {
                    case FPDF_ANNOT_INK: {
                        for (const auto& stroke : av.ink) {
                            if (stroke.size() < 2) continue;
                            QPolygonF poly;
                            for (const QPointF& pt : stroke)
                                poly << QPointF(vx + pt.x() * m_zoom, vy + pt.y() * m_zoom);
                            p.setBrush(Qt::NoBrush);
                            p.drawPolyline(poly);
                        }
                        break;
                    }
                    case FPDF_ANNOT_SQUARE:
                        p.drawRect(dRect);
                        break;
                    case FPDF_ANNOT_CIRCLE:
                        p.drawEllipse(dRect);
                        break;
                    case FPDF_ANNOT_HIGHLIGHT: {
                        if (!av.quads.isEmpty()) {
                            p.setBrush(QColor(255, 255, 0, 90));  // bb-ok: mau du lieu/overlay/test
                            p.setPen(Qt::NoPen);
                            for (const QRectF& qr : av.quads) {
                                QPointF qo(vx + qr.x() * m_zoom, vy + qr.y() * m_zoom);
                                p.drawRect(QRectF(qo, QSizeF(qr.width() * m_zoom, qr.height() * m_zoom)));
                            }
                        } else {
                            p.setBrush(QColor(255, 255, 0, 90));  // bb-ok: mau du lieu/overlay/test
                            p.setPen(Qt::NoPen);
                            p.drawRect(dRect);
                        }
                        break;
                    }
                    case FPDF_ANNOT_LINE: {
                        QPointF lA(vx + av.rect.left() * m_zoom, vy + av.rect.top() * m_zoom);
                        QPointF lB(vx + av.rect.right() * m_zoom, vy + av.rect.bottom() * m_zoom);
                        p.drawLine(lA, lB);
                        break;
                    }
                    case FPDF_ANNOT_POLYGON: {
                        if (!av.ink.isEmpty() && av.ink[0].size() >= 3) {
                            QPolygonF poly;
                            for (const QPointF& pt : av.ink[0])
                                poly << QPointF(vx + pt.x() * m_zoom, vy + pt.y() * m_zoom);
                            p.drawPolygon(poly);
                        }
                        break;
                    }
                    case FPDF_ANNOT_FREETEXT: {
                        // 3 lớp NỀN→VIỀN→CHỮ. CHU ve qua drawFreeTextOverlay CHUNG
                        // voi PdfGpuView — cung pixelSize=fontSize*zoom, cung le,
                        // cung wrap, khong bao gio cat cuth.
                        p.save();
                        if (av.hasFill && av.fill.isValid() && av.fill.alpha() > 0)
                            p.fillRect(dRect, av.fill);
                        if (av.border > 0.0f) {
                            p.setPen(QPen(av.stroke.isValid() ? av.stroke : QColor(Qt::black),  // bb-ok: mau du lieu/overlay/test
                                          qMax(1.0, av.border * m_zoom)));
                            p.setBrush(Qt::NoBrush);
                            p.drawRect(dRect);
                        }
                        p.restore();
                        drawFreeTextOverlay(p, dRect, av.text, av.fontSize, m_zoom, av.stroke);
                        break;
                    }
                    case FPDF_ANNOT_STAMP: {
                        // Insert Image: anh goc giu kenh alpha (khong do nen trang).
                        if (!av.image.isNull()) {
                            p.save();
                            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                            p.drawImage(dRect, av.image);
                            p.restore();
                        }
                        break;
                    }
                    case FPDF_ANNOT_TEXT: {
                        QRectF badge(dRect.center().x() - 14, dRect.center().y() - 14, 28, 28);
                        p.setBrush(QColor(245, 158, 11, 220));  // bb-ok: mau du lieu/overlay/test
                        p.setPen(QColor(180, 100, 0, 200));  // bb-ok: mau du lieu/overlay/test
                        p.drawRoundedRect(badge, 6, 6);
                        p.setPen(Qt::white);  // bb-ok: mau du lieu/overlay/test
                        QFont fnt = p.font(); fnt.setPointSize(10); fnt.setBold(true); p.setFont(fnt);
                        p.drawText(badge, Qt::AlignCenter, "N");
                        break;
                    }
                    default: break;
                }
                if (isDragged) p.restore();
            }
        }
        }
        p.drawImage(QPointF(0, 0), overlay);
    }

    if (m_drawPage >= 0 && !m_drawPoints.isEmpty()) {
        p.save();
        p.setPen(QPen(Qt::blue, 2, Qt::DashLine)); // bb-ok: drawing preview
        p.setBrush(Qt::NoBrush);
        const QPointF origin(pageLeftX(m_drawPage) - scrollX, pageTopY(m_drawPage) - scrollY);
        const QPointF a = origin + m_drawPoints.first() * m_zoom;
        const QPointF b = origin + m_drawPoints.last() * m_zoom;
        if (m_tool == PdfGpuView::ViewTool::Freehand) {
            QPolygonF points;
            for (const auto& point : m_drawPoints) points << origin + point * m_zoom;
            p.drawPolyline(points);
        } else if (m_tool == PdfGpuView::ViewTool::Line || m_tool == PdfGpuView::ViewTool::Arrow) {
            p.drawLine(a, b);
        } else if (m_tool == PdfGpuView::ViewTool::Ellipse) {
            p.drawEllipse(QRectF(a, b).normalized());
        } else {
            p.drawRect(QRectF(a, b).normalized());
        }
        p.restore();
    }

    // Khung chon markup (SPEC_CONTINUOUS_MARKUP_EDIT): giong PdfGpuView —
    // vien gach, toa do hien thi cua m_selPage, adjusted(-3,-3,3,3).
    if (m_hasSel && m_selPage >= 0 && m_selPage < m_pageCount) {
        int sx = pageLeftX(m_selPage) - scrollX;
        int sy = pageTopY(m_selPage) - scrollY;
        QRectF wr(sx + m_selRect.x() * m_zoom, sy + m_selRect.y() * m_zoom,
                  m_selRect.width() * m_zoom, m_selRect.height() * m_zoom);
        wr = wr.adjusted(-3, -3, 3, 3);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 120, 215), 1.5, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
        p.drawRect(wr);
        // Insert Image: 4 tay nam goc khi Stamp dang chon.
        if (m_selResizable) {
            p.setBrush(QColor(0, 120, 215));  // bb-ok: mau du lieu/overlay/test
            p.setPen(Qt::NoPen);
            for (int c = 0; c < 4; ++c) {
                QPointF hp(sx + selHandlePos(c).x() * m_zoom,
                           sy + selHandlePos(c).y() * m_zoom);
                p.drawRect(QRectF(hp.x() - 5, hp.y() - 5, 10, 10));
            }
        }
    }

    // Chon khung: khung tung markup trong nhom + khung dang keo (net dut xanh).
    if (m_selPage >= 0 && m_selPage < m_pageCount) {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 120, 215), 1.5, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
        const int gx = pageLeftX(m_selPage) - scrollX, gy = pageTopY(m_selPage) - scrollY;
        for (const QRectF& gr : m_groupRects)
            p.drawRect(QRectF(gx + gr.x() * m_zoom, gy + gr.y() * m_zoom, gr.width() * m_zoom, gr.height() * m_zoom)
                           .adjusted(-3, -3, 3, 3));
    }
    if (m_marquee) {
        const QPoint sc(scrollX, scrollY);
        const QRectF mr = QRectF(m_marqStartCanvas - sc, m_marqEndCanvas - sc).normalized();
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setBrush(QColor(0, 120, 215, 40));  // bb-ok: mau du lieu/overlay/test
        p.setPen(QPen(QColor(0, 120, 215), 1.5, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
        p.drawRect(mr);
    }

    // Draw Alt+drag selection rect on top of all pages
    if (m_selecting || m_selStart != m_selEnd)
        drawSelection(p);

    if (s_zoomPending) {
        // [zoomms] "zoom ra hinh" (DE 09h00): khung ve dau tien sau nac zoom co anh cu duoc PHONG TO
        // (khong cho PDFium). Do rieng voi "sharp ready" (ra nét). Mot dong moi nac zoom.
        static qint64 s_showLoggedT0 = -1;
        if (s_showLoggedT0 != s_zoomWheelT0) {
            s_showLoggedT0 = s_zoomWheelT0;
            qDebug().noquote() << "[zoomms] show ms=" << (QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0)
                               << "shown=" << shownVisible << "blur=" << blurVisible;
        }
        // [zoomms] DE (b) o trong: log MOT lan moi nac zoom co o trong (khung dau tien co o trong).
        if (emptyVisible > 0) {
            static qint64 s_emptyLoggedT0 = -1;
            if (s_emptyLoggedT0 != s_zoomWheelT0) {
                s_emptyLoggedT0 = s_zoomWheelT0;
                qDebug().noquote() << "[zoomms] empty tiles=" << emptyVisible << "ms=" << (QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0);
            }
        }
        if (blurVisible > 0) {
            ++s_zoomBlurFrames;
            // Chi ghi khi so o mo doi (ghi moi khung paint tao I/O lam lech do paint (c)).
            static qint64 s_lastBlurT0 = -1;
            static int s_lastBlurN = -1;
            if (s_lastBlurT0 != s_zoomWheelT0 || s_lastBlurN != blurVisible) {
                s_lastBlurT0 = s_zoomWheelT0;
                s_lastBlurN = blurVisible;
                qDebug().noquote() << "[zoomms] blur tiles=" << blurVisible;
            }
        } else {
            qDebug().noquote() << "[zoomms] sharp ready ms=" << (QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0)
                               << "rawBlur=" << blurRaw
                               << "blurFrames=" << s_zoomBlurFrames
                               << "lockWaitMs=" << g_zoomLockWaitMs().load() << "lockHoldMs=" << g_zoomLockHoldMs().load()
                               << "lockN=" << g_zoomLockCount().load();
            s_zoomPending = false;
            g_contZoomPendingFlag().store(false, std::memory_order_release);
            s_sharpZoomLevels.insert(zoomLevelKey(m_zoom));
            // [zoomms] Het zoom: cho lop vector duoc xep lich lai (xem ensureVectorLayers).
            if (zoomDeferVecEnabled()) QTimer::singleShot(0, this, [this] { ensureVectorLayers(); });
        }
    }

    qint64 paintMs = paintTimer.elapsed();
    // T14 (GOP 18/12): moi log trong khung ve deu flush dia dong bo (logHandler). Khung cham lai ghi log ⇒ them tre.
    // Chi ghi khi bat chan doan TORREADER_PAINTLOG=1.
    static const bool kPaintLog = qEnvironmentVariableIsSet("TORREADER_PAINTLOG");
    if (kPaintLog && paintMs > 16)
        qDebug().noquote() << "[scrollms] paint=" << paintMs;
    if (kPaintLog && paintMs > 50)
        qDebug().noquote() << "[paintprof] total=" << paintMs << "pages=" << pfPages << "shadow/bg=" << pfShadow / 1000000
                           << "vec=" << pfVec / 1000000 << "fgn=" << pfFgn / 1000000 << "pix=" << pfPix / 1000000
                           << "overlay=" << pfOverlay / 1000000 << "restLoop=" << (pfLoopEnd - pfShadow - pfVec - pfFgn - pfPix) / 1000000
                           << "postLoop=" << (pfClock.nsecsElapsed() - pfLoopEnd) / 1000000;
    if (kPaintLog && paintMs > 16)
        qDebug() << "[perf] cont paint ms=" << paintMs;
}

// ── Input events ──────────────────────────────────────────────────────────────

void ContinuousView::wheelEvent(QWheelEvent* event)
{{ QElapsedTimer _e; _e.start(); 
    tr::ui::TileView::noteUserInput();   // DE 29/12 VIEC 2
    { QElapsedTimer _e; _e.start(); 
        { QElapsedTimer _e; _e.start(); 
            
                if (event->modifiers() & Qt::ControlModifier) {
                    // [zoomms] nac truoc chua kip bao "sharp ready" ma nac moi da den: ghi de lai
                    // de bo do dem duoc du moi nac (nac bi thay the = "superseded", khong mat im lang).
                    if (s_zoomPending)
                        qDebug().noquote() << "[zoomms] superseded ageMs=" << (QDateTime::currentMSecsSinceEpoch() - s_zoomWheelT0);
                    s_zoomWheelT0 = QDateTime::currentMSecsSinceEpoch();
                    // DE 18/12 (gốc nấc 7,5 s, log 12:59:27–30): build lớp vector trang đang chạy (4,8 s, giữ khóa PDFium
                    // theo lát 110 ms) không bị huỷ khi zoom bắt đầu vì m_vecGen chỉ tăng khi đổi trang trung tâm.
                    // Tăng m_vecGen ở đây ⇒ build đang chạy dừng ở lát kế; ensureVectorLayers() xếp lại sau khi zoom xong.
                    if (zoomDeferVecEnabled() && !s_zoomPending) ++m_vecGen;
                    s_zoomPending = true;
                    s_zoomBlurFrames = 0;
                    g_zoomLockWaitMs().store(0); g_zoomLockHoldMs().store(0); g_zoomLockCount().store(0);
                    g_contZoomPendingFlag().store(true, std::memory_order_release);
                    qDebug().noquote() << "[zoomms] wheel t=" << QTime::currentTime().toString("hh:mm:ss.zzz");
                    // Zoom gesture — keep canvas point under cursor fixed
                    double delta   = event->angleDelta().y() / 1200.0;
                    double newZoom = qBound(0.1, m_zoom + delta, 10.0);
                    if (qAbs(newZoom - m_zoom) < 1e-9) {
                        event->accept();
                        return;
                    }
            
                    // Neo DIEM TAI LIEU duoi con tro (khong neo bang ti le pixel:
                    // kGap/kHPad/can-giua khong no theo zoom => hinh nhay).
                    const int wholeCachePg = pageAtCenter();   // truoc khi doi trang chinh (m_primaryPage = -1 ben duoi)
                    zoomAnchored(newZoom, event->position());
            
                    m_sharpPage = -1;
            
                    m_sharpTemp = false;
                    m_sharpPixmap = {};
                    // DE 25/12 17h40 (loi 2): giu vung sac net chu thich cu, paint() ve no gian theo ti le.
                    m_primaryPage = -1;
                    // 🔴 DB-ZOOMNET (A): TRUOC day dat m_lastRequestZoom=-1 o day ⇒ 350 ms sau nac cuoi,
                    // m_zoomTimer goi requestVisiblePages thay "zoom doi" GIA ⇒ cancelContinuous() giet
                    // luot render DA BAT DAU dung zoom (log "huy HET — zoomDoi" lan 2 + genMismatchMid,
                    // mat ~0,8 s). Nay: huy render zoom cu NGAY luc doi zoom, roi ghi nhan zoom da xu ly.
                    // [zoomms] THU NGHIEM: TR_ZOOM_KEEP_INFLIGHT=1 chi bo hang doi (render dang chay
                    // duoc hoan tat, ket qua la anh cu co gian). Mac dinh 0 = huy het nhu cu.
                    static const bool keepInflight = qEnvironmentVariableIntValue("TR_ZOOM_KEEP_INFLIGHT") > 0;
                    if (m_renderer) {
                        if (keepInflight) m_renderer->cancelContinuousQueueOnly();
                        else              m_renderer->cancelContinuous();
                    }
                    m_lastRequestZoom = m_zoom;
                    m_primaryRequested = false;
                    m_contSettleTimer->stop();
                    m_pendingRenderScale.clear();
                    // GOC3: don't clear m_pageImageZoom — keep existing images as
                    // blurry placeholders; paintEvent scales them via QPainter.
                    m_cacheProbed.clear();
                    viewport()->update();
                    // DE 20/12 17h30: trang nang da co du o cache cho ca trang o muc zoom moi ⇒ nhip cho
                    // (debounce) ngan 60 ms thay 350 ms; ve bang o cache, khong phai cho PDFium.
                    m_zoomTimer->setInterval(wholePageCachedAt(wholeCachePg, newZoom, /*allowDisk=*/false) ? 60 : m_zoomDebounceMs);
                    m_zoomTimer->start();
                    // 🔴 DB-ZOOMNET (C): cache miss sau zoom ⇒ ve ngay khi nguoi dung dung lan (120 ms
                    // yen), khong cho settle 400 ms + retry 300 ms. Lan dang chay thi timer bi dat lai.
                    // [zoomms] THU NGHIEM: TR_ZOOM_SETTLE_MS (mac dinh 120 = hanh vi cu) doi thoi gian
                    // cho sau nac cuoi truoc khi ve net. Dung cho do (a); chua bat mac dinh.
                    static const int zoomSettleMs = [] {
                        const int v = qEnvironmentVariableIntValue("TR_ZOOM_SETTLE_MS");
                        return v > 0 ? v : 120;
                    }();
                    // Mac dinh TAT (0): 3 dot do cho ra median 141/104/92, <=150 39/49, khung mo tang 32–38 (truoc 22–25).
                    static const int zoomSettleHitMs = [] {
                        const int v = qEnvironmentVariableIntValue("TR_ZOOM_SETTLE_HIT_MS");
                        return v > 0 ? v : 0;
                    }();
                    const bool hitLevel = zoomSettleHitMs > 0 && s_sharpZoomLevels.contains(zoomLevelKey(m_zoom));
                    m_contSettleTimer->setInterval(hitLevel ? zoomSettleHitMs : zoomSettleMs);
                    m_contSettleTimer->start();
                    m_sharpTimer->start();
                    event->accept();
                } else {
                    // Normal scroll — let QAbstractScrollArea handle it (moves scrollbars)
                    QAbstractScrollArea::wheelEvent(event);
                }
        const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] wheelEvent ms="<<_m;
        }
    const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] wheelEvent ms="<<_m;
    }
const qint64 _m=_e.elapsed(); if(_m>20) qDebug().noquote()<<"[scrollms] wheelEvent ms="<<_m;
}}

QPointF ContinuousView::drawingPoint(const QPointF& position) const {
    const QSizeF size = pageSizePt(m_drawPage);
    return {qBound(0.0, (position.x() + horizontalScrollBar()->value() - pageLeftX(m_drawPage)) / m_zoom, size.width()),
            qBound(0.0, (position.y() + verticalScrollBar()->value() - pageTopY(m_drawPage)) / m_zoom, size.height())};
}

void ContinuousView::mousePressEvent(QMouseEvent* event)
{
    tr::ui::TileView::noteUserInput();   // DE 29/12 VIEC 2
    const auto cursorGuard = qScopeGuard([this, event] { updateViewCursor(event->pos()); });
    if (event->button() == Qt::LeftButton && m_tool != PdfGpuView::ViewTool::Pan
        && m_tool != PdfGpuView::ViewTool::SelectText && !(event->modifiers() & Qt::ControlModifier)) {
        int page = -1; QPointF point;
        if (resolvePageDisplayPos(event->pos(), &page, &point) && probeHasPageContent(page)) {
            if (m_tool == PdfGpuView::ViewTool::PlaceNote) emit noteRequested(page, point);
            else { m_drawPage = page; m_drawPoints = {point, point}; }
        }
        event->accept();
        return;
    }
    // Ctrl+Left drag = text selection for translation (giu nguyen, SPEC phan 2).
    // Rieng tool Select: Ctrl+keo = khung chon markup cong them (xuong nhanh Select ben duoi).
    if ((event->modifiers() & Qt::ControlModifier)
        && event->button() == Qt::LeftButton
        && m_tool != PdfGpuView::ViewTool::SelectText)
    {
        m_selecting = true;
        m_selStart  = event->pos();
        m_selEnd    = event->pos();
        viewport()->update();
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        // Link: chi khi tool la Pan hoac Select, khong bat Ctrl. Bam vao link
        // thi di theo link truoc khi bat dau pan/chon chu (SPEC_PDF_LINKS muc 3).
        if (m_tool == PdfGpuView::ViewTool::Pan
            || m_tool == PdfGpuView::ViewTool::SelectText) {
            if (tryActivateLink(event)) {
                event->accept();
                return;
            }
        }
        if (m_tool == PdfGpuView::ViewTool::SelectText) {
            // Cong cu Select: nhan chuot = chon chu theo CHI SO KY TU (Adobe),
            // khong con quet hinh chu nhat.
            if (m_clickValid && m_clickClock.elapsed() > QApplication::doubleClickInterval())
                m_clickValid = false;
            m_marqMods = (event->modifiers() & Qt::ControlModifier ? Marquee::Add : 0)
                       | (event->modifiers() & Qt::ShiftModifier ? Marquee::Inside : 0);
            int mpage = -1; QPointF mdisp;
            const bool onPage = resolvePageDisplayPos(event->pos(), &mpage, &mdisp);
            if (onPage && !(m_marqMods & Marquee::Add) && m_markupHit && m_markupHit(mpage, mdisp)) {
                emit annotationPickRequested(mpage, mdisp);   // bam markup => chon don (Continuous khong keo duoc)
                event->accept();
                return;
            }
            if (onPage && (m_marqMods & Marquee::Add)) {
                clearTextSelectionInternal();
                startMarquee(mpage, event->pos());
                event->accept();
                return;
            }
            m_clickClock.restart();
            m_clickValid = true;
            beginTextSelection(event->pos(), 1);
            event->accept();
            return;
        }
        if (m_tool == PdfGpuView::ViewTool::Pan) {
            // LUOT 41 (30/09): Continuous chi-xem markup — owner chot 30/09 chi con
            // CHON, KHONG keo di chuyen, KHONG co gian tay nam goc Stamp. Bo han
            // nhanh khoi dong resize (handleAt) + drag (khung chon) truoc day; bam
            // luon roi xuong pick + pan nhu vung thuong. annotationPickRequested
            // van chay o mouseReleaseEvent (m_pickCandidate ben duoi), nen bam lai
            // markup dang chon van CHON duoc, chi khong con keo/co gian.
            int page = -1;
            QPointF dispPt;
            if (resolvePageDisplayPos(event->pos(), &page, &dispPt)) {
                m_pickCandidate = true;
                m_pickPage = page;
                m_pickPt = dispPt;
            } else {
                m_pickCandidate = false;
            }
        }
        // Pan (mac dinh): keo chuot trai = keo trang.
        m_panning      = true;
        m_panPressPos = event->pos();
        m_lastMousePos = event->pos();
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        m_panning      = true;
        m_lastMousePos = event->pos();
        event->accept();
        return;
    }
    QAbstractScrollArea::mousePressEvent(event);
}

void ContinuousView::mouseMoveEvent(QMouseEvent* event)
{
    tr::ui::TileView::noteUserInput();   // DE 29/12 VIEC 2
    const auto cursorGuard = qScopeGuard([this, event] { updateViewCursor(event->pos()); });
    if (m_drawPage >= 0) {
        QPointF point = drawingPoint(event->position());
        if (m_tool == PdfGpuView::ViewTool::Freehand) {
            if ((point - m_drawPoints.last()).manhattanLength() * m_zoom > 2) m_drawPoints.append(point);
        } else {
            if ((event->modifiers() & Qt::ShiftModifier)
                && (m_tool == PdfGpuView::ViewTool::Line || m_tool == PdfGpuView::ViewTool::Arrow)) {
                const QPointF delta = point - m_drawPoints.first();
                constexpr double step = 3.14159265358979323846 / 4;
                const double angle = std::round(std::atan2(delta.y(), delta.x()) / step) * step;
                point = m_drawPoints.first() + QPointF(std::cos(angle), std::sin(angle)) * std::hypot(delta.x(), delta.y());
            }
            m_drawPoints.last() = point;
        }
        viewport()->update();
        event->accept();
        return;
    }
    // B3 (SPEC_DC): kich thuoc trang hien o goc duoi-trai khi re chuot, tu an 2 s.
    if (m_sizeBadge && m_pageCount > 0) {
        const int canvasY = verticalScrollBar()->value() + event->position().y();
        int pg = 0;
        // T17: trang dau tien co day > canvasY (nhi phan); neu khong co thi lay trang cuoi (nhu vong cu).
        pg = qMin(visiblePageYRange(canvasY, canvasY + 1).first, m_pageCount - 1);
        const QSizeF pt = pageSizePt(pg);
        if (!pt.isEmpty())
            m_sizeBadge->flash(this, QStringLiteral("%1 × %2 mm")
                .arg(qRound(pt.width() * 25.4 / 72.0)).arg(qRound(pt.height() * 25.4 / 72.0)));
    }
    // Insert Image: keo tay nam goc de co gian (Shift = tu do, giu ty le mac dinh).
    if (m_resizingCorner >= 0) {
        const QPointF dispPt = selPageWidgetToDisp(event->pos());
        const bool keep = !(event->modifiers() & Qt::ShiftModifier);
        m_selRect = resizeRectFor(m_resizingCorner, dispPt, keep);
        viewport()->update();
        event->accept();
        return;
    }
    if (m_draggingAnnot) {
        // Keo khung chon theo con tro (display space, Y-down nhu m_selRect).
        QPointF d = (QPointF(event->pos()) - QPointF(m_dragStart)) / m_zoom;
        m_selRect = m_dragOrigRect.translated(d);
        m_dragPixelDelta = event->pos() - m_dragStart;
        m_dragNoteOffsetPt = d;
        viewport()->update();
        event->accept();
        return;
    }

    if (m_marquee) {
        m_marqEndCanvas = event->pos() + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
        viewport()->update();
        event->accept();
        return;
    }
    if (m_selDragging) {
        m_autoScrollMousePos = event->pos();
        startAutoScrollIfNeeded(event->pos());
        updateTextSelectionFocus(event->pos());
        event->accept();
        return;
    }

    if (m_selecting) {
        m_selEnd = event->pos();
        viewport()->update();
        event->accept();
        return;
    }

    if (m_panning) {
        QPoint delta   = event->pos() - m_lastMousePos;
        m_lastMousePos = event->pos();

        int newH = verticalScrollBar()->value()   - delta.y();
        int newV = horizontalScrollBar()->value() - delta.x();
        verticalScrollBar()->setValue(newH);
        horizontalScrollBar()->setValue(newV);
        emit userPanned();
        event->accept();
    } else {
        m_lastHoverPos = event->pos();
        updateLinkHover(event->pos());
        QAbstractScrollArea::mouseMoveEvent(event);
    }
}

void ContinuousView::keyPressEvent(QKeyEvent* event)
{
    tr::ui::TileView::noteUserInput();   // DE 29/12 VIEC 2
    QAbstractScrollArea::keyPressEvent(event);
}

void ContinuousView::mouseReleaseEvent(QMouseEvent* event)
{
    const auto cursorGuard = qScopeGuard([this, event] { updateViewCursor(event->pos()); });
    if (m_drawPage >= 0) {
        const int page = m_drawPage;
        const auto points = m_drawPoints;
        m_drawPage = -1;
        m_drawPoints.clear();
        if (event->button() == Qt::LeftButton) {
            const QPointF a = points.first(), b = points.last();
            if (m_tool == PdfGpuView::ViewTool::FreeText) {
                emit textBoxRequested(page, (b-a).manhattanLength() > 5 ? QRectF(a,b).normalized()
                                                                      : QRectF(a, QSizeF(160,40)));
            } else if (m_tool == PdfGpuView::ViewTool::Freehand) {
                if (points.size() > 2) emit freehandCommitRequested(page, points);
            } else if ((b-a).manhattanLength() > 5) {
                AnnotTool tool = AnnotTool::Line;
                switch (m_tool) {
                    case PdfGpuView::ViewTool::Arrow: tool = AnnotTool::Arrow; break;
                    case PdfGpuView::ViewTool::Rectangle: tool = AnnotTool::Rectangle; break;
                    case PdfGpuView::ViewTool::Ellipse: tool = AnnotTool::Ellipse; break;
                    case PdfGpuView::ViewTool::Cloud: tool = AnnotTool::Cloud; break;
                    case PdfGpuView::ViewTool::Highlight: tool = AnnotTool::Highlight; break;
                    default: break;
                }
                emit shapeCommitRequested(page, tool, a, b);
            }
        }
        viewport()->update();
        event->accept();
        return;
    }
    if (m_resizingCorner >= 0 && event->button() == Qt::LeftButton) {
        m_resizingCorner = -1;
        m_dragPixelDelta = QPointF();
        m_dragNoteRect = QRectF();
        m_dragNoteOffsetPt = QPointF();
        viewport()->update();
        // Chi ghi vao PDF khi KET THUC keo.
        if (m_hasSel && m_selPage >= 0)
            emit annotationResizeRequested(m_selPage, m_selRect);
        event->accept();
        return;
    }
    if (m_draggingAnnot && event->button() == Qt::LeftButton) {
        m_draggingAnnot = false;
        m_dragPixelDelta = QPointF();
        m_dragNoteRect = QRectF();
        m_dragNoteOffsetPt = QPointF();
        viewport()->update();
        // Cung dinh dang PdfGpuView: dx,dy o he display (Y up) — MainWindow se
        // xoay nguoc theo /Rotate truoc khi goi AnnotationManager (dung duong san co).
        double dx = (event->pos().x() - m_dragStart.x()) / m_zoom;
        double dy = -(event->pos().y() - m_dragStart.y()) / m_zoom;
        if (qAbs(dx) > 1.0 || qAbs(dy) > 1.0)
            emit annotationMoveRequested(m_selPage, dx, dy);
        event->accept();
        return;
    }
    if (m_marquee && event->button() == Qt::LeftButton) {
        m_marquee = false;
        m_marqEndCanvas = event->pos() + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
        const int pg = m_marqPage;
        auto toDisp = [&](const QPoint& c) { return QPointF((c.x() - pageLeftX(pg)) / m_zoom, (c.y() - pageTopY(pg)) / m_zoom); };
        const QPointF a = toDisp(m_marqStartCanvas), b = toDisp(m_marqEndCanvas);
        if ((m_marqEndCanvas - m_marqStartCanvas).manhattanLength() <= 4) {
            if (!(m_marqMods & Marquee::Add)) emit annotationPickRequested(pg, a);   // bam vung trong = bo chon
        } else {
            emit annotationMarqueeRequested(pg, QRectF(a, b).normalized(), m_marqMods);
        }
        viewport()->update();
        event->accept();
        return;
    }
    if (m_selDragging && event->button() == Qt::LeftButton) {
        if (m_selClickGesture)
            m_selClickGesture = false;   // nhay dup/ba: giu nguyen vung chon
        else
            updateTextSelectionFocus(event->pos());
        finishTextSelection();
        event->accept();
        return;
    }
    if (m_selecting && event->button() == Qt::LeftButton) {
        m_selecting = false;

        int scrollX = horizontalScrollBar()->value();
        int scrollY = verticalScrollBar()->value();

        // Canvas coordinates of the selection rect
        int cx0 = qMin(m_selStart.x(), m_selEnd.x()) + scrollX;
        int cx1 = qMax(m_selStart.x(), m_selEnd.x()) + scrollX;
        int cy0 = qMin(m_selStart.y(), m_selEnd.y()) + scrollY;
        int cy1 = qMax(m_selStart.y(), m_selEnd.y()) + scrollY;

        // Ensure minimum height so horizontal drag captures a line of text
        const int kMinSelHeight = static_cast<int>(18 * m_zoom);
        if (cy1 - cy0 < kMinSelHeight) {
            int mid = (cy0 + cy1) / 2;
            cy0 = mid - kMinSelHeight / 2;
            cy1 = mid + kMinSelHeight / 2;
        }

        // Find the page that contains the top of the selection
        int foundPage = -1;
        {   // T17: chi trang dau tien co day > cy0 can kiem tra (trang sau khong chua cy0).
            const int k = visiblePageYRange(cy0, cy0 + 1).first;
            if (k < m_pageCount && cy0 >= pageTopY(k) && cy0 < pageTopY(k) + pageH(k)) foundPage = k;
        }

        if (foundPage >= 0 && m_zoom > 0.0) {
            // Canvas pixel -> diem hien thi (Y-down, goc trai tren). Day la
            // CUNG khong gian ma scrollToPageRect / highlight ve dang dung:
            // pageW/pageH da la kich thuoc hien thi (render thread sua theo
            // /Rotate), nen buoc nay khong can biet rotation.
            double xd0 = (cx0 - pageLeftX(foundPage)) / m_zoom;
            double xd1 = (cx1 - pageLeftX(foundPage)) / m_zoom;
            double yd0 = (cy0 - pageTopY(foundPage))  / m_zoom;
            double yd1 = (cy1 - pageTopY(foundPage))  / m_zoom;
            const QRectF disp = QRectF(QPointF(xd0, yd0), QPointF(xd1, yd1)).normalized();
            const QSizeF dsp  = m_pageSizePt[foundPage];

            // KHONG duoc chan luong chinh o day: khoa PDFium co the dang bi mot luot dung
            // lop vector giu hang chuc giay (do duoc: lockwait 35.973 ms main=1).
            // Goc hop trang lay tu ban CACHE (khong can khoa). Goc xoay lay tu bo nho dem
            // rieng; chua co thi thu lay bang tryLock ngan, that bai thi dung 0.
            const QPointF box = (m_doc ? m_doc->pageBoxOriginCached(foundPage) : QPointF(0.0, 0.0));
            const QPoint gpos = event->globalPosition().toPoint();
            // DE 21/12 (muc 2): luong UI khong cho khoa PDFium va khong LoadPage trang nang (vai giay).
            // Goc xoay chua nho + trang nhe + chua lay duoc khoa ngay ⇒ HEN LAI (khong phat tin hieu voi goc 0,
            // tranh chon sai vung tren trang xoay). Trang nang chua nho ⇒ goc 0 (khong nap tren UI).
            auto emitSel = [this, foundPage, disp, dsp, box, gpos](int rot) {
                const double Wd = dsp.width(), Hd = dsp.height();
                const QPointF tl = dispToPdf(disp.left(),  disp.top(),    Wd, Hd, rot, box.x(), box.y());
                const QPointF br = dispToPdf(disp.right(), disp.bottom(), Wd, Hd, rot, box.x(), box.y());
                emit textRegionSelected(foundPage, QRectF(tl, br).normalized(), gpos);
            };
            const int cachedRot = m_pageRot.value(foundPage, -1);
            if (cachedRot >= 0) {
                emitSel(cachedRot);
            } else {
                // DE 21/12 (muc 2) + DE 22/12: trang CHUA dem object coi nhu nang ⇒ luong UI khong FPDF_LoadPage
                // (pageIsHeavy tra false khi chua dem nen truoc day roi UI nap trang 840k object).
                const bool heavyP = m_renderer && (m_renderer->pageIsHeavy(foundPage)
                                                   || !m_renderer->pageObjectCountKnown(foundPage));
                if (heavyP || !m_doc || !m_doc->raw()) {
                    emitSel(0);
                } else if (s_pdfiumMutex.tryLock(0)) {
                    TR_HOLDER_TAG();
                    int rot = 0;
                    FPDF_PAGE pg = FPDF_LoadPage(m_doc->raw(), foundPage);
                    if (pg) {
                        rot = FPDFPage_GetRotation(pg) & 3;
                        FPDF_ClosePage(pg);
                        m_pageRot.insert(foundPage, rot);
                    }
                    s_pdfiumMutex.unlock();
                    emitSel(rot);
                } else {
                    // Khoa dang ban: hen lai 20 ms (toi da ~1 s), khong chan UI va khong dung goc gia.
                    QPointer<ContinuousView> self(this);
                    auto retry = std::make_shared<std::function<void(int)>>();
                    *retry = [self, retry, emitSel, foundPage](int left) {
                        if (!self) return;
                        const int r = self->m_pageRot.value(foundPage, -1);
                        if (r >= 0) { emitSel(r); return; }
                        if (left <= 0) { emitSel(0); return; }   // het luot: goc 0 (hiem)
                        if (s_pdfiumMutex.tryLock(0)) {
                            TR_HOLDER_TAG();
                            int rot = 0;
                            if (FPDF_PAGE pg = FPDF_LoadPage(self->m_doc->raw(), foundPage)) {
                                rot = FPDFPage_GetRotation(pg) & 3;
                                FPDF_ClosePage(pg);
                                self->m_pageRot.insert(foundPage, rot);
                            }
                            s_pdfiumMutex.unlock();
                            emitSel(rot);
                            return;
                        }
                        QTimer::singleShot(20, self, [retry, left]() { (*retry)(left - 1); });
                    };
                    QTimer::singleShot(20, this, [retry]() { (*retry)(50); });
                }
            }
        }

        viewport()->update();
        event->accept();
        return;
    }
    if (m_panning &&
        (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton))
    {
        if (m_pickCandidate && (event->pos() - m_panPressPos).manhattanLength() <= 4)
            emit annotationPickRequested(m_pickPage, m_pickPt);
        m_pickCandidate = false;
        m_panning = false;
        event->accept();
    } else {
        QAbstractScrollArea::mouseReleaseEvent(event);
    }
}

void ContinuousView::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (m_tool == PdfGpuView::ViewTool::SelectText && event->button() == Qt::LeftButton) {
        // Nhay ba = dblclick thu 2 lien tiep trong doubleClickInterval.
        const bool isTriple = m_clickValid && m_clickClock.elapsed() <= QApplication::doubleClickInterval();
        m_clickClock.restart();
        m_clickValid = true;
        beginTextSelection(event->pos(), isTriple ? 3 : 2);
        event->accept();
        return;
    }
    QAbstractScrollArea::mouseDoubleClickEvent(event);
}

void ContinuousView::contextMenuEvent(QContextMenuEvent* event)
{
    // Tim trang duoi con tro chuot (tinh theo vi tri cuon). Bam phai len annot
    // → annotationContextRequested (MainWindow hien menu Edit/Properties/Delete nhu
    // PdfGpuView — SPEC_CONTINUOUS_MARKUP_EDIT muc 4). Chuot phai vung trong → van
    // la menu OCR page (handler cung xu ly miss).
    int page = -1;
    QPointF dispPt;
    if (resolvePageDisplayPos(event->pos(), &page, &dispPt)) {
        emit annotationContextRequested(page, dispPt, event->globalPos());
        return;
    }
    QAbstractScrollArea::contextMenuEvent(event);
}

void ContinuousView::drawSelection(QPainter& p)
{
    if (!m_selecting || m_selStart == m_selEnd) return;
    int x = qMin(m_selStart.x(), m_selEnd.x());
    int y = qMin(m_selStart.y(), m_selEnd.y());
    int w = qAbs(m_selEnd.x() - m_selStart.x());
    int h = qAbs(m_selEnd.y() - m_selStart.y());
    p.fillRect(x, y, w, h, QColor(0, 120, 255, 50));  // bb-ok: mau du lieu/overlay/test
    p.setPen(QPen(QColor(0, 100, 220, 200), 1));  // bb-ok: mau du lieu/overlay/test
    p.drawRect(x, y, w, h);
}

// ── Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE) ──────────────────────────

void ContinuousView::setSelectionRects(const QHash<int, QList<QRectF>>& byPage) {
    m_selRectsByPage = byPage;
    viewport()->update();
}

void ContinuousView::clearSelectionRects() {
    m_selRectsByPage.clear();
    viewport()->update();
}

bool ContinuousView::resolvePageSpacePos(const QPoint& widgetPos, int* page, QPointF* pagePt,
                                         bool load) const {
    if (!m_doc || !m_doc->isOpen() || m_pageCount == 0) return false;
    const QPoint canvasPos = widgetPos
        + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    const auto yr = visiblePageYRange(canvasPos.y(), canvasPos.y() + 1);   // T17
    for (int i = yr.first; i < yr.second; ++i) {
        const int left = pageLeftX(i), top = pageTopY(i);
        const int right = left + pageW(i), bottom = top + pageH(i);
        if (canvasPos.x() < left || canvasPos.x() >= right
            || canvasPos.y() < top || canvasPos.y() >= bottom) continue;
        // Diem hien thi (Y-down, goc trai tren, da ap /Rotate + CropBox) —
        // cung khong gian voi highlight search.
        const QPointF disp((canvasPos.x() - left) / m_zoom,
                           (canvasPos.y() - top) / m_zoom);
        // mouseMove chi doc dem (khong nap); press duoc phep nap.
        const TextSelection::PageInfo info = load
            ? TextSelection::pageFor(m_doc->raw(), i)
            : TextSelection::pageForCached(m_doc->raw(), i);
        if (!info.tp) return false;   // trang chua san — khong xac dinh toa do
        *page   = i;
        *pagePt = TextSelection::dispToPagePt(info, disp);
        return true;
    }
    return false;
}

void ContinuousView::beginTextSelection(const QPoint& widgetPos, int clickCount) {
    int page = -1;
    QPointF pagePt;
    if (!resolvePageSpacePos(widgetPos, &page, &pagePt, /*load=*/true)) {
        clearTextSelectionInternal();
        viewport()->update();
        return;
    }
    // T9 (GOP 18/12 muc 1): resolvePageSpacePos vua nap trang (load=true) ⇒ lan nay chi doc cache khong khoa.
    // Chi roi ve pageFor (co khoa) khi cache thieu, de hanh vi giu nguyen.
    const TextSelection::PageInfo info = [&]() {
        auto cached = TextSelection::pageForCached(m_doc->raw(), page);
        return cached.tp ? std::move(cached) : TextSelection::pageFor(m_doc->raw(), page);
    }();
    const double tolX = 4.0 / m_zoom;
    const double tolY = 6.0 / m_zoom;
    int idx = TextSelection::charIndexAt(info.tp, pagePt.x(), pagePt.y(), tolX, tolY);
    if (idx < 0)
        idx = TextSelection::nearestCharAt(info.tp, pagePt.x(), pagePt.y(), tolY);
    // DE 23/12 chan doan textsel (chi log khi TR_EDIT_PHASE_AUDIT): nhanh nao xu ly nut nhan, khong doi hanh vi.
    static const bool textselAudit = qEnvironmentVariableIsSet("TR_EDIT_PHASE_AUDIT");
    if (textselAudit)
        qInfo().noquote() << QStringLiteral("[textsel-begin] page=%1 idx=%2 clickCount=%3").arg(page).arg(idx).arg(clickCount);
    if (idx < 0) {
        // Khong co ky tu/dong nao gan: vung rong => keo = chon khung markup.
        clearTextSelectionInternal();
        startMarquee(page, widgetPos);
        return;
    }
    if (clickCount >= 3) {
        int s = 0, c = 0;
        TextSelection::lineRange(info.tp, idx, &s, &c);
        m_selAnchorPage = page; m_selAnchorChar = s;
        m_selFocusPage  = page; m_selFocusChar  = s + c - 1;
    } else if (clickCount == 2) {
        int s = 0, c = 0;
        TextSelection::wordRange(info.tp, idx, &s, &c);
        m_selAnchorPage = page; m_selAnchorChar = s;
        m_selFocusPage  = page; m_selFocusChar  = s + c - 1;
    } else {
        m_selAnchorPage = page; m_selAnchorChar = idx;
        m_selFocusPage  = page; m_selFocusChar  = idx;
    }
    m_selClickGesture = (clickCount >= 2);
    m_selDragging = true;
    emitSelectionState();
    viewport()->update();
}

void ContinuousView::updateTextSelectionFocus(const QPoint& widgetPos) {
    int page = -1;
    QPointF pagePt;
    if (!resolvePageSpacePos(widgetPos, &page, &pagePt)) return;
    const TextSelection::PageInfo info = TextSelection::pageForCached(m_doc->raw(), page);
    const double tolX = 4.0 / m_zoom;
    const double tolY = 6.0 / m_zoom;
    int idx = TextSelection::charIndexAt(info.tp, pagePt.x(), pagePt.y(), tolX, tolY);
    if (idx < 0)
        idx = TextSelection::nearestCharAt(info.tp, pagePt.x(), pagePt.y(), tolY);
    if (idx < 0) return;   // keo qua vung trong: giu focus cu
    m_selFocusPage = page;
    m_selFocusChar = idx;
    emitSelectionState();
    viewport()->update();
}

void ContinuousView::finishTextSelection() {
    m_selDragging = false;
    stopAutoScroll();
}

void ContinuousView::emitSelectionState() {
    emit textSelectionChanged(m_selAnchorPage, m_selAnchorChar,
                              m_selFocusPage, m_selFocusChar);
}

void ContinuousView::clearTextSelectionInternal() {
    m_selAnchorPage = m_selFocusPage = -1;
    m_selAnchorChar = m_selFocusChar = -1;
    m_selRectsByPage.clear();
    m_selClickGesture = false;
    emit textSelectionCleared();
}

bool ContinuousView::hasSelectableTextAt(const QPoint& widgetPos) {
    int page = -1;
    QPointF pagePt;
    bool overText = false;
    if (resolvePageSpacePos(widgetPos, &page, &pagePt)) {
        const TextSelection::PageInfo info = TextSelection::pageForCached(m_doc->raw(), page);
        const double tolX = 4.0 / m_zoom;
        const double tolY = 6.0 / m_zoom;
        const int idx = TextSelection::charIndexAtTry(info.tp, pagePt.x(), pagePt.y(), tolX, tolY);
        overText = idx >= 0;
    }
    return overText;
}

bool ContinuousView::eventFilter(QObject* watched, QEvent* event) {
    if (watched == viewport() && event->type() == QEvent::DynamicPropertyChange
        && static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "contentEditActive") {
        setEditModeOn(viewport()->property("contentEditActive").toBool());   // DE 29/12 20h17 (muc 1)
        updateViewCursor(m_lastHoverPos);
    }
    return QAbstractScrollArea::eventFilter(watched, event);
}

void ContinuousView::updateViewCursor(const QPoint& widgetPos) {
    const bool editing = viewport()->property("contentEditActive").toBool();
    int page = -1; QPointF point;
    const bool overMarkup = !editing && m_markupHit
        && resolvePageDisplayPos(widgetPos, &page, &point) && m_markupHit(page, point);
    auto shape = ViewCursorPolicy::shapeFor(editing, overMarkup || m_hoveringLink,
                                           m_panning || m_draggingAnnot || m_resizingCorner >= 0,
                                           editing && viewport()->property("contentEditHoverObject").toBool());
    if (!editing && !m_panning && !m_draggingAnnot && m_resizingCorner < 0) {
        if (m_tool != PdfGpuView::ViewTool::Pan && m_tool != PdfGpuView::ViewTool::SelectText)
            shape = Qt::CrossCursor;
        else if (m_selecting || (m_tool == PdfGpuView::ViewTool::SelectText && !overMarkup
                 && !m_hoveringLink && hasSelectableTextAt(widgetPos)))
            shape = Qt::IBeamCursor;
    }
    viewport()->setCursor(shape);
}

void ContinuousView::startAutoScrollIfNeeded(const QPoint& widgetPos) {
    const int vpH = viewport()->height();
    const int zone = 48;
    const bool atEdge = (widgetPos.y() < zone || widgetPos.y() > vpH - zone);
    if (atEdge && !m_autoScrollTimer->isActive())
        m_autoScrollTimer->start();
    else if (!atEdge && m_autoScrollTimer->isActive())
        m_autoScrollTimer->stop();
}

void ContinuousView::stopAutoScroll() {
    if (m_autoScrollTimer && m_autoScrollTimer->isActive())
        m_autoScrollTimer->stop();
}

// ── Link hover / click (SPEC_PDF_LINKS) ──────────────────────────────────────

void ContinuousView::updateLinkHover(const QPoint& widgetPos)
{
    const bool linkTool = (m_tool == PdfGpuView::ViewTool::Pan
                           || m_tool == PdfGpuView::ViewTool::SelectText);
    const QString hoverTxt = [&]() -> QString {
        if (!linkTool || !m_doc || !m_doc->isOpen() || m_pageCount == 0)
            return QString();
        const QPoint canvasPos = widgetPos
            + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
        const auto yr = visiblePageYRange(canvasPos.y(), canvasPos.y() + 1);   // T17
        for (int i = yr.first; i < yr.second; ++i) {
            int left = pageLeftX(i), top = pageTopY(i);
            int right = left + pageW(i), bottom = top + pageH(i);
            if (canvasPos.x() < left || canvasPos.x() >= right
                || canvasPos.y() < top || canvasPos.y() >= bottom) continue;

            const QPointF dispPt((canvasPos.x() - left) / m_zoom,
                                 (canvasPos.y() - top) / m_zoom);
            // T14 (GOP 18/12): khong ghi log moi MouseMove (flush dia dong bo tren duong nong).
            const PdfLinks::CachedPage cp = PdfLinks::cachedForPage(m_doc->raw(), i);
            if (!cp.ready) {
                // Chua tinh link: KHONG chan giao dien. Con tro giu mui ten,
                // xep viec tinh nen; xong thi notifier bao ve lai (lan re sau
                // cung co ban tay).
                PdfLinks::requestPage(m_doc->raw(), i);
                return QString();
            }
            const int li = PdfLinks::linkAt(cp.links, dispPt, cp.info);
            if (li >= 0) {
                // Link LAUNCH/REMOTEGOTO khong co uri va dest: khong doi con tro.
                if (cp.links[li].uri.isEmpty() && cp.links[li].destPage < 0) return QString();
                return cp.links[li].uri.isEmpty()
                    ? QString("Page %1").arg(cp.links[li].destPage + 1) : cp.links[li].uri;
            }
            return QString();
        }
        return QString();
    }();

    if (hoverTxt.isEmpty()) {
        if (m_hoveringLink) {
            m_hoveringLink = false;
            emit linkHovered(QString());
        }
    } else {
        if (!m_hoveringLink) {
            m_hoveringLink = true;
        }
        emit linkHovered(hoverTxt);
    }
}

// Link tinh xong: neu con tro van dang nam tren widget thi chay lai hover de
// hien ban tay / boi to ngay, khong can re chuot (SPEC_NO_SYNC_PAGELOAD muc 1).
void ContinuousView::onLinksReady(quintptr /*doc*/, int pageIndex)
{
    if (!viewport()->underMouse()) return;
    if (pageIndex < 0 || pageIndex >= m_pageCount) return;
    updateLinkHover(m_lastHoverPos);
    updateViewCursor(m_lastHoverPos);
}

bool ContinuousView::tryActivateLink(QMouseEvent* event)
{
    if (!m_doc || !m_doc->isOpen() || m_pageCount == 0) return false;
    const QPoint canvasPos = event->pos()
        + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    const auto yr = visiblePageYRange(canvasPos.y(), canvasPos.y() + 1);   // T17
    for (int i = yr.first; i < yr.second; ++i) {
        int left = pageLeftX(i), top = pageTopY(i);
        int right = left + pageW(i), bottom = top + pageH(i);
        if (canvasPos.x() < left || canvasPos.x() >= right
            || canvasPos.y() < top || canvasPos.y() >= bottom) continue;

        const QPointF dispPt((canvasPos.x() - left) / m_zoom,
                             (canvasPos.y() - top) / m_zoom);
        const PdfLinks::CachedPage cp = PdfLinks::cachedForPage(m_doc->raw(), i);
        if (!cp.ready) {
            // Chua co dem: KHONG tra link, xu ly nhu binh thuong (Pan/Select).
            // Khong duoc "cho cho co dem roi moi xu ly" — cho la dung hinh.
            PdfLinks::requestPage(m_doc->raw(), i);
            return false;
        }
        const int li = PdfLinks::linkAt(cp.links, dispPt, cp.info);
        if (li >= 0) {
            emit linkActivated(i, cp.links[li]);
            return true;
        }
        return false;
    }
    return false;
}

quint64 ContinuousView::probeContentRevision(int page) const { return m_renderer ? m_renderer->contentRevision(page) : 0; }

// DE 29/12: chup trang dang xem tu cac o TileView (dung revision hien tai, co trang da sua).
bool ContinuousView::probeRevTilesReady() const {
    if (!m_tv || !tileViewOn()) return false;
    QImage tmp;
    for (int p = 0; p < m_tv->pageCount(); ++p)
        if (m_tv->revision(p) > 0 && m_tv->pageRegionFromTiles(p, tmp)) return true;
    return false;
}

// DE 30/12 (muc 1): duong chup du phong = DUNG thu man hinh ve (TileView::paint), khong ghep o rieng.
// Uu tien trang da sua (rev>0), roi trang dang xem.
QImage ContinuousView::grabPageFromTiles() const {
    if (!m_tv || !tileViewOn()) return QImage();
    QImage out;
    for (int p = 0; p < m_tv->pageCount(); ++p)
        if (m_tv->revision(p) > 0 && m_tv->paintPageImage(p, out)) return out;
    const int page = currentPage();
    if (page < 0) return QImage();
    if (!m_tv->paintPageImage(page, out)) return QImage();
    return out;
}

