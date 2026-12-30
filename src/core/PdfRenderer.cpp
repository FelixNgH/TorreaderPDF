#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "EditPhaseAudit.h"
#include "WorkerPriority.h"
#include "PdfRenderer.h"
#include "FileHolderRegistry.h"
#include "ContentRevisionStore.h"
#include <QTimer>
#include <QProcess>
#include <QSharedMemory>
#include <malloc.h>
#include <set>
#include <map>
#include <QWaitCondition>
#include "PdfCoords.h"
#include "PageCache.h"
#include "HeavyWorkerFlag.h"

// DE 18/12 (ưu tiên 1): mặc định TẮT — bật mặc định làm thumbnail trống cho trang nặng chưa xem (T15.1).
// TR_HEAVY_WORKER=1 (khác 0) để bật thử nghiệm.
bool PdfRenderer::heavyWorkerEnabled()
{
    static const bool on = [] {
        return tr::core::heavyWorkerFromEnvValue(qgetenv("TR_HEAVY_WORKER"));
    }();
    return on;
}

#include "PdfPageRenderGuard.h"
#include "PdfiumLock.h"
#include "StartupTiming.h"
#include "StartupDispatchAudit.h"
#include "DocTaskGate.h"
#include "Bisect.h"
#include "../annotations/AnnotationManager.h"
#include <QMutex>
#include <QSet>
#include <QMutexLocker>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QDebug>
#include <QtConcurrent>
#include <QPointer>
#include <QFutureWatcher>
#include <fpdf_annot.h>
#include <fpdf_formfill.h>
#include <fpdf_edit.h>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <QDateTime>
#include <QElapsedTimer>
#include <QThread>
#include <QCoreApplication>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

extern QMutex s_pdfiumMutex;

RenderPageContent::RenderPageContent(QByteArray pdf):m_pdf(std::move(pdf)) { m_hash=static_cast<quint64>(qHash(m_pdf,0x7E12)); PdfDocument::libAddRef(); }
std::shared_ptr<RenderPageContent> RenderPageContent::create(QByteArray pdf) {
    return {new RenderPageContent(std::move(pdf)),[](RenderPageContent* content){
        // Last ownership can leave a UI cache while a different PDFium task is
        // busy. Resource destruction must not wait for that mutex on the UI.
        (void)QtConcurrent::run([content]{delete content;});
    }};
}
RenderPageContent::~RenderPageContent() {
    { QMutexLocker lock(&s_pdfiumMutex); TR_HOLDER_TAG();
      if(m_page)FPDF_ClosePage(m_page);
      if(m_document){formEnvForgetDocument(m_document);FPDF_CloseDocument(m_document);} }
    PdfDocument::libRelease();
}
FPDF_PAGE RenderPageContent::page() {
    if(!m_document)m_document=FPDF_LoadMemDocument64(m_pdf.constData(),m_pdf.size(),nullptr);
    if(m_document && !m_page){
        // [zoomms] do: FPDF_LoadPage (parse trang) co ton thoi gian khong. Chi ghi khi > 100 ms.
        QElapsedTimer lp; lp.start();
        m_page=FPDF_LoadPage(m_document,0);
        const qint64 lpMs=lp.elapsed();
        if(lpMs>100) qDebug().noquote()<<"[zoomms] loadpage ms="<<lpMs<<"bytes="<<m_pdf.size();
    }
    return m_page;
}

// 0927 LƯỢT 8: trần chờ pool render. Đủ cho task cắt ở slice kế tiếp (slice =
// 50 ms, xem ProgressivePauseCtx::sliceMsFromEnv) + thời gian trả pool handle.
// Trang CAD nặng nhất đo được (quaivat.pdf) render 14,7 s — cần CẮT, không cần chờ.
static const int kPoolWaitMs = 3000;

// ponytail: RAII wrapper that logs s_pdfiumMutex WAIT (>300ms) and HOLD (>300ms)
class TimedMutexLocker {
    QMutex&       m_m;
    const char*   m_label;
    QElapsedTimer m_hold;
    const char* m_prevTag = nullptr;
    qint64 m_waited = 0;   // ms cho khoa (de RegionRenderTask do max moi luot)
public:
    qint64 waitedMs() const { return m_waited; }
    TimedMutexLocker(QMutex& m, const char* label) : m_m(m), m_label(label) {
        QElapsedTimer w; w.start();
        // BETA-128 audit (TR_EDIT_PHASE_AUDIT): mot luong lay mau duy nhat (khong tao thread moi lan khoa),
        // de cho biet ai giu khoa trong khoang cho >300 ms. Khong doi cach khoa.
        const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
        if (&m_m == &s_pdfiumMutex) tr::pdfiumaudit::ensureSampler();
        m_m.lock(); if (&m_m == &s_pdfiumMutex) m_prevTag = g_pdfiumHolderTag().exchange(m_label, std::memory_order_acq_rel);
        const qint64 waited = w.elapsed();
        m_waited = waited;
        m_hold.start();
        if (&m_m == &s_pdfiumMutex && contZoomPendingNow()) { g_zoomLockWaitMs().fetch_add(waited); g_zoomLockCount().fetch_add(1); }
        // DE 21/12 (muc 2): luong UI cho khoa > 16 ms (chi do khi TR_TILE_DIAG=1).
        static const bool kUiWait16 = qEnvironmentVariableIsSet("TR_TILE_DIAG");
        if (kUiWait16 && waited > 16 && QThread::currentThread() == QCoreApplication::instance()->thread())
            qInfo().noquote() << "[uilock16] mutex ms=" << waited << "at" << m_label;
        if (waited > 300) {
            const bool isMain = (QThread::currentThread() == QCoreApplication::instance()->thread());
            qDebug().noquote() << "[lockwait] ms=" << waited << "at" << m_label
                               << "main=" << (isMain ? 1 : 0);
            if (&m_m == &s_pdfiumMutex && tr::pdfiumaudit::samplerOn()) {
                const auto hist = tr::pdfiumaudit::histogram(t0, QDateTime::currentMSecsSinceEpoch());
                for (auto it = hist.constBegin(); it != hist.constEnd(); ++it)
                    qDebug().noquote() << "[lockwait-holder]" << it.key() << "samples=" << it.value();
            }
        }
    }
    ~TimedMutexLocker() {
        const qint64 e = m_hold.elapsed();
        if (&m_m == &s_pdfiumMutex && contZoomPendingNow()) g_zoomLockHoldMs().fetch_add(e);
        if (&m_m == &s_pdfiumMutex) g_pdfiumHolderTag().store(m_prevTag, std::memory_order_release); m_m.unlock();
        if (e > 300)
            qDebug().noquote() << "[lockhold] ms=" << e << "at" << m_label;
    }
    TimedMutexLocker(const TimedMutexLocker&) = delete;
    TimedMutexLocker& operator=(const TimedMutexLocker&) = delete;
};

#include "core/TileCachePyramid.h"   // DE 20/12 3b: isHeavyPage
#include "core/PyramidTileClient.h"  // DE 20/12 16h45: tile-server song cho tep ⇒ bo dem object song song
#include "core/WorkerJob.h"        // DE 26/12 01h52 muc 1: tien trinh phu vao Job Object
#include "OwnAnnotHideGuard.h"

// DE 18/12: nguong dinh tuyen sang tien trinh con. Mac dinh 40 000 (MANHOLE max 3,5 s -> 0,67 s; hoi quy
// TestEditCursor day du bang nhau: 86 pass / 3 fail, 3 fail la baseline). TR_HEAVY_ROUTE_OBJ=100000 de quay lai cu.
int PdfRenderer::heavyRouteThreshold()
{
    static const int v = [] {
        const int e = qEnvironmentVariableIntValue("TR_HEAVY_ROUTE_OBJ");
        return e > 0 ? e : 40000;
    }();
    return v;
}

bool PdfRenderer::heavyRecursiveEnabled()
{
    static const bool on = [] {
        const QByteArray v = qgetenv("TR_HEAVY_RECURSIVE");
        return v.isEmpty() || v.toInt() != 0;
    }();
    return on;
}

int PdfRenderer::heavyObjectCount(FPDF_PAGE page)
{
    const int nObj = FPDFPage_CountObjects(page);
    if (!heavyRecursiveEnabled()) return nObj;
    int n = nObj;
    for (int q = 0; q < nObj; ++q) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, q);
        if (o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_FORM) n += FPDFFormObj_CountObjects(o);
    }
    return n;
}

int PdfRenderer::heavyObjectCountSlice(FPDF_PAGE page, int from, int to)
{
    int n = 0;
    for (int q = from; q < to; ++q) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, q);
        if (o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_FORM) n += FPDFFormObj_CountObjects(o);
    }
    return n;
}


// ── [closeorder] 0927 LƯỢT 2: FORM FILL ───────────────────────────────────────
// PDFium (fpdf_formfill.h) noi ro:
//   "The FPDF_FORMFILLINFO passed in via |formInfo| must remain valid until the
//    returned FPDF_FORMHANDLE is closed."
// ⇒ `ffi` BAT BUOC phai cung so voi `form`. Truoc day TileBatchRenderTask khai
// bao `ffi` TRONG khoi `if (hasForms)` nen no CHET truoc FPDF_FFLDraw va
// truoc FPDFDOC_ExitFormFillEnvironment ⇒ moi dung doc la doc rác, va
// CPDFSDK_FormFillEnvironment giu con tro treo (ke ca FPDF_PAGE da ghi qua
// FORM_OnAfterLoadPage) ⇒ duong nguon CHECK 0x80000003 khi dong trang/doc.
// ⇒ O day: mot RAII duy nhat — `ffi` o HAM, va LUON co FORM_OnBeforeClosePage
// truoc moi FPDF_ClosePage cua trang da tung FORM_OnAfterLoadPage, roi
// FPDFDOC_ExitFormFillEnvironment. Het scope = da dong sach.
//
// 🔴 UX35-vang 01/11 (owner: 4 thao tac deu VANG tren Windows): NGOAI ra env con
// phai DAI HAN — PDFium thiet ke 1 env / tai lieu, khong phai 1 env / lan ve.
// Truoc day drawFormWidgets tao–pha FormEnv moi lan goi (Init→FFLDraw→Exit);
// tep co form thi moi lan doi theme / vao-ra fullscreen / keo panel deu sinh–huy
// env 3–4 lan (do: 25 lan [formdraw] trong 1 phien signed_TO7). Nay: env
// cache theo FPDF_DOCUMENT trong formEnvFor() — chi cham khi DANG GIU
// s_pdfiumMutex (ca 5 noi goi drawFormWidgets + cac duong dong doc deu giu khoa);
// cap doi FORM_OnAfterLoadPage/OnBeforeClosePage van quanh tung lan FFLDraw;
// Exit chay DUNG MOT LAN trong formEnvForgetDocument() truoc FPDF_CloseDocument.
struct FormEnv {
    FPDF_FORMFILLINFO ffi{};      // PHAI o HAM (o day: trong holder dai han), cung so voi `form`
    FPDF_FORMHANDLE   form = nullptr;
    FPDF_PAGE         page = nullptr;   // trang DANG ky voi env (cap doi voi OnAfterLoad/OnBeforeClose)
    FPDF_DOCUMENT     doc  = nullptr;

    void open(FPDF_DOCUMENT d) {
        doc = d;
        if (!d) return;
        if (FPDF_GetFormType(d) == FORMTYPE_NONE) return;   // an toan: doc khong co form
        std::memset(&ffi, 0, sizeof(ffi));
        ffi.version = 2;
        form = FPDFDOC_InitFormFillEnvironment(d, &ffi);
    }
    void pageBegin(FPDF_PAGE pg) {
        if (!form || !pg) return;
        FORM_OnAfterLoadPage(pg, form);      // PDFium: bat buoc truoc FPDF_FFLDraw
        page = pg;
    }
    void pageEnd() {
        if (!form || !page) return;
        FORM_OnBeforeClosePage(page, form);
        page = nullptr;
    }
    void draw(FPDF_BITMAP bmp, int w, int h, int flags, int x = 0, int y = 0) {
        if (form) FPDF_FFLDraw(form, bmp, page, x, y, w, h, 0, flags);
    }
    void exit() {
        if (!form) return;
        if (page) { FORM_OnBeforeClosePage(page, form); page = nullptr; }
        FPDFDOC_ExitFormFillEnvironment(form);
        form = nullptr; doc = nullptr;
    }
    ~FormEnv() { exit(); }
    // 🔴 Phai khai bao TAY: mot copy-ctor (ke ca `= delete`) da "user-declared"
    // nen implicit default-ctor bi KHONG sinh ⇒ `FormEnv f;` loi C2512.
    FormEnv() = default;
    FormEnv(const FormEnv&) = delete;
    FormEnv& operator=(const FormEnv&) = delete;
};

namespace {
// SO HUU RIENG khi dang giu s_pdfiumMutex. Khoa doc = con tro FPDF_DOCUMENT;
// muc bi goi bo dung trong formEnvForgetDocument() TRUOC khi con tro do chattai.
std::map<FPDF_DOCUMENT, FormEnv*>& docFormEnvs() {
    static std::map<FPDF_DOCUMENT, FormEnv*> m;
    return m;
}
}  // namespace

// UX35-vang 01/11: tra env dai han cua tai lieu; tao lazily lan dau. GOI KHI DANG GIU
// s_pdfiumMutex. Env khong co form (FORMTYPE_NONE) van duoc cache — drawFormWidgets
// tu thoat som, chi phi la mot struct nho cho den khi dong tai lieu.
static FormEnv* formEnvFor(FPDF_DOCUMENT doc) {
    if (!doc) return nullptr;
    auto& m = docFormEnvs();
    auto it = m.find(doc);
    if (it != m.end()) return it->second;
    auto* f = new FormEnv;
    f->open(doc);
    m.emplace(doc, f);
    qDebug().noquote() << "[formenv] init doc=" << doc << "coForm=" << (f->form ? 1 : 0);
    return f;
}

void formEnvForgetDocument(FPDF_DOCUMENT doc) {
    // GOI KHI DANG GIU s_pdfiumMutex — trong duong dong doc, TRUOC FPDF_CloseDocument.
    if (!doc) return;
    auto& m = docFormEnvs();
    auto it = m.find(doc);
    if (it == m.end()) return;
    it->second->exit();
    delete it->second;
    m.erase(it);
    qDebug().noquote() << "[formenv] exit doc=" << doc;
}

// UX32-S1: PDFium bo qua Widget (o chu ky, truong form) khi render voi FPDF_ANNOT; chi
// FPDF_FFLDraw moi ve. Duong chinh (Progressive) truoc day khong goi ⇒ dau ky da luu khong
// bao gio len man hinh. Goi SAU FPDF_RenderPage_Close, trong s_pdfiumMutex, khi trang con mo.
// UX35-vang 01/11: env Lay TU CACHE (dai han); chi cap doi OnAfterLoad/OnBeforeClose quanh lan FFLDraw.
void drawFormWidgets(FPDF_DOCUMENT doc, FPDF_PAGE page, FPDF_BITMAP bmp,
                            int w, int h, bool annots, int pageIndex, int x, int y) {
    if (!annots || !doc || !page || !bmp) return;
    FormEnv* f = formEnvFor(doc);
    if (!f->form) return;
    QElapsedTimer t; t.start();
    f->pageBegin(page);
    f->draw(bmp, w, h, FPDF_ANNOT | FPDF_RENDER_LIMITEDIMAGECACHE, x, y);
    f->pageEnd();
    qDebug() << "[formdraw] page=" << pageIndex << "ms=" << t.elapsed();
}

bool PdfRenderer::waitIdle(int ms) {
    // ══════════════════════════════════════════════════════════════════════════
    // 🔴🔴 TR-AG4 (08/11/2026) — TRẦN THẬT. Đo TR-AG2: `waitIdle(20)` của đường
    // đóng tab chặn luồng UI **26 839 ms** (log owner 34 928 ms) dù trần danh
    // nghĩa là 20 ms. Nguyên nhân: `QThreadPool::waitForDone(msecs)` của Qt 6.8
    // KHÔNG phải "ngủ tối đa msecs rồi trả về" — nó khoá `d->mutex` của pool và
    // chờ trên biến điều kiện `noActiveThreads` cho tới khi `queue rỗng VÀ
    // activeThreads == 0`, chỉ thoát sớm khi deadline của **QDeadlineTimer** hết
    // hạn. Khi luồng công nhân đứng trong vùng khoá PDFium (đo được `[lockhold]
    // ms= 5616 cpu= 46`), lời gọi kẹt luôn trong đó ⇒ trần 20 ms vô hiệu, UI
    // đứng hình đúng bằng thời gian worker còn sống.
    //
    // Nay KHÔNG gọi waitForDone() nữa. Chỉ ĐỌC bộ đếm `activeThreadCount()`
    // (atomic + khoá trong vài µs) theo nhịp 1 ms và tự canh đồng hồ của mình:
    //   • tổng thời gian chờ ≤ ms (đo bằng QElapsedTimer, không tin QThreadPool);
    //   • hết trần ⇒ trả false NGAY, không chờ worker "chết cho xong";
    //   • việc huỷ đã làm TRƯỚC (cancelPending: bump generation + clear hàng đợi)
    //     nên task đang chạy tự cắt ở lát kế tiếp và tự trả FPDF_PAGE/handle;
    //   • phần nặng còn lại do closeJob nền lo (shutdownHeavy → waitIdle(3 s) +
    //     closeHandlePool có lưới orphan) — đúng thiết kế sẵn có, xem
    //     MainWindow::onTabClose.
    // ══════════════════════════════════════════════════════════════════════════
    QElapsedTimer t; t.start();
    const int capMs = qMax(0, ms);
    int aThumb = m_thumbPool.activeThreadCount();
    int aMain  = m_mainPool.activeThreadCount();
    while (aThumb > 0 || aMain > 0) {
        if (t.elapsed() >= capMs) break;             // 🔴 hết trần ⇒ BỎ, không chờ nữa
        QThread::msleep(1);                          // nhường CPU, không khoá pool
        aThumb = m_thumbPool.activeThreadCount();
        aMain  = m_mainPool.activeThreadCount();
    }
    const bool ok = (aThumb == 0 && aMain == 0);
    const qint64 waited = t.elapsed();
    if (ok) { PdfCloseTrace::note("WAIT-POOL-OK", QStringLiteral("main+thumb sach sau %1 ms").arg(waited)); return true; }
    // TR-AG4: dòng này là BẰNG CHỨNG trần có hiệu lực — trước đây nó chỉ hiện khi
    // quá trần mà thực tế chờ 26 s; nay `waited` luôn xấp xỉ `ms`.
    qDebug().noquote() << "[cho] HET-TRAN" << capMs << "ms that=" << waited
                       << "main=" << aMain << "thumb=" << aThumb;
    PdfCloseTrace::note("WAIT-POOL-HO",
        QStringLiteral("main=%1 thumb=%2 con chay sau %3 ms — BO CHO (tran that), task tu tra handle")
            .arg(aMain).arg(aThumb).arg(waited));
    return false;
}

// 🔴 0928 LƯỢT 23 — TRẦN NHƯỜNG CỦA THUMBNAIL PHAI BẰNG THỜI GIAN THỰC CỦA TRANG.
// Đo r23 (lap 2, thumbnail bật): render trang 3 Phần ngầm chờ khoá 19,1 s chỉ để
// làm 8,1 s việc; 455 lát, mỗi lát chỉ vượt ~1 ranh giới object. Lý do: trần nhường
// 5 s (L19) tính từ lúc primary BẮT ĐẦU chờ, mà ContinuousView đặt nó lúc đó chưa
// biết trang này nặng bao nhiêu — pre-count của PDFium chưa chạy. Nơi duy nhất biết
// sớm nhất là đúng chỗ pre-count, nên vũ khí nặng được giao ở đây: trang ≥1 M object
// mà ĐANG là trang primary chờ ảnh ⇒ kéo trần lên 30 s (đúng trần phe do dung cho
// mot trang). Hết 30 s thumbnail vẫn vẽ — chống đói giữ nguyên.
static void armHeavyThumbYield(int page, int nObj) {
    if (nObj < 1000000) return;
    if (g_pdfiumUrgentPage().load(std::memory_order_acquire) != page) return;
    g_pdfiumUrgentPageDeadline().store(QDateTime::currentMSecsSinceEpoch() + 30000,
                                       std::memory_order_release);
}

// 0928 LƯỢT 24 — [lat] in ra MỖI lát (~500 dong/trang nang) theo reviewer L23:
// boc sau env TORREADER_LATLOG=1, mac dinh TAT. Vong dem can thi bat.
static bool latLogOn() {
    static const bool on = qEnvironmentVariableIsSet("TORREADER_LATLOG");
    return on;
}

// 🔴 0928 LƯỢT 26 (VIỆC 1) — CPU THỰC của luồng render cho MỘT lượt vẽ trang.
// Phân biệt dứt điểm "làm nhiều việc hơn" (cpu≈wall) vs "bị cướp CPU/ngủ"
// (cpu<<wall) mà không cần đào tiếp PDFium. GetThreadTimes chỉ đếm thời gian
// luồng NÀY chạy trên nhân ⇒ lúc chờ khoá / chờ tới lượt chạy không tính vào cpu.
// Windows-only (bọc #ifdef), LUÔN BẬT — 1 dòng/lượt, in ở cuối lượt + khi huỷ.
struct ThreadCpuAcc {
    qint64 cpuMs = 0;
#ifdef Q_OS_WIN
    qint64 lastU = -1, lastK = -1;
    static qint64 ft(const FILETIME& f) {
        LARGE_INTEGER li; li.LowPart = f.dwLowDateTime; li.HighPart = f.dwHighDateTime;
        return li.QuadPart / 10000;   // don vi 100ns -> ms
    }
    void snap() {   // goi sau moi lat: cong don user+kernel tu lan snap truoc
        FILETIME c, e, u, k;
        if (GetThreadTimes(GetCurrentThread(), &c, &e, &u, &k)) {
            const qint64 uu = ft(u), kk = ft(k);
            if (lastU >= 0) cpuMs += (uu - lastU) + (kk - lastK);
            lastU = uu; lastK = kk;
        }
    }
    static int prio() { return GetThreadPriority(GetCurrentThread()); }
#else
    void snap() {}
    static int prio() { return -99; }
#endif
};

int ProgressivePauseCtx::sliceMsFromEnv() {
    static const int value = [] {
        int v = 50;
        bool ok = false;
        int parsed = qgetenv("TORREADER_SLICE_MS").toInt(&ok);
        if (ok && parsed > 0)
            v = parsed;
        qDebug().noquote() << "[perf] sliceMs=" << v;
        return v;
    }();
    return value;
}

std::atomic<int> PdfRenderer::s_renderCount{0};
std::atomic<qint64> PdfRenderer::s_globalCacheBytes{0};

qint64 PdfRenderer::maxCacheBytes() {
    static const qint64 budget = [] {
        const qint64 MB = 1024LL * 1024;
        const qint64 GB = 1024LL * MB;
        qint64 b = 0;
        quint64 ramBytes = 0;
#ifdef Q_OS_WIN
        MEMORYSTATUSEX ms;
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) ramBytes = ms.ullTotalPhys;
#endif
        // DE 01h38 muc 4: dem theo RAM may. RAM/32 ⇒ 8 GB = 256 MB, 31 GB = 992 MB
        // (tran 1 GB). Truoc day 12% RAM kep 250 MB nen may 31 GB van chi 250 MB,
        // lam mat cac muc ve san khi zoom.
        if (ramBytes > 0) {
            b = static_cast<qint64>(ramBytes / 32);
            b = qBound(64LL * MB, b, 1024LL * MB);
        } else {
            b = 250LL * MB;
        }
        // 🔴 LƯỢT 30 (VIỆC 2 — theo SỐ): ram-probe chứng minh globalCache (ảnh raster)
        // là GIỎ chứa LỚN NHẤT (2 GB trần, pinned ở MỌI cỡ pool) — nghi phạm A (pool doc)
        // SAI (pool 12 vs 1 chỉ khác 8%). Trần RAM chủ nhân đòi (≤3 GB cho 2 file) ⇒
        // hạ trần kho ảnh. TORREADER_CACHE_MB=<MB> cho phép đo/đổi mà không rebuild.
        bool ok = false;
        const int envMB = qEnvironmentVariableIntValue("TORREADER_CACHE_MB", &ok);
        if (ok && envMB > 0) b = static_cast<qint64>(envMB) * MB;
        qDebug().noquote() << "[cache] budget=" << (b / MB)
                           << "MB (RAM=" << (ramBytes / GB) << "GB)";
        return b;
    }();
    return budget;
}

// ── PageRenderTask ────────────────────────────────────────────────────────────

PageRenderTask::PageRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc, RenderRequest req,
                               QObject* receiver,
                               std::shared_ptr<QAtomicInt> genRef)
    : m_renderer(renderer), m_pdfDoc(pdfDoc), m_req(req)
    , m_genRef(std::move(genRef))
    , m_content(renderer->pageContent(req.pageIndex))
    // 🔴 0928 LƯỢT 22: token ĐĂNG KÝ LÚC SPAWN (ctor chạy trên luồng gọi, trước
    // pool->start) — task xếp hàng trong pool cũng hiện trong sổ beginClose.
    , m_task(m_pdfDoc ? m_pdfDoc->raw() : nullptr, "PageRenderTask")
{
    setAutoDelete(true);
    connect(this, &PageRenderTask::finished, receiver,
            [](int, QImage){}, Qt::QueuedConnection);
}


void PageRenderTask::run() {
    PdfPageRenderGuard pageGuard(m_content?static_cast<const void*>(m_content.get()):m_pdfDoc?static_cast<const void*>(m_pdfDoc->raw()):nullptr,
        m_req.pageIndex,[this]{return !m_genRef || m_genRef->loadRelaxed()!=m_req.generation;});
    if(!pageGuard.held){emit finished(m_req.pageIndex,QImage());return;}
    // 0928 LƯỢT 14: acquirePage() mượn FPDF_PAGE của doc CHÍNH qua PageCache.
    // waitIdle() có trần (3 s) nên quá trần thì doc vẫn bị đóng ⇒ token này giữ
    // doc sống tới khi task thật sự xong, kể cả lúc đó. LƯỢT 22: token dời vào
    // CTOR (m_task) — đăng ký lúc spawn, huỷ khi QRunnable bị xoá sau run.
    if (!m_genRef || m_genRef->loadRelaxed() != m_req.generation) {
        qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatch thread=" << QThread::currentThreadId() << "fullQuality=" << m_req.fullQuality;
        emit finished(m_req.pageIndex, QImage()); return;
    }

    qDebug() << "[perf] render start page=" << m_req.pageIndex
             << "scale=" << m_req.scaleFactor
             << "fullQuality=" << m_req.fullQuality
             << "thread=" << QThread::currentThreadId();

    QImage image;
    if (m_genRef->loadRelaxed() != m_req.generation) {
        qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchPreLock thread=" << QThread::currentThreadId();
        emit finished(m_req.pageIndex, QImage()); return;
    }

    qDebug() << "[Renderer]   PDFium render page=" << m_req.pageIndex;
    QElapsedTimer renderTimer;
    renderTimer.start();
    {
        TimedMutexLocker lock(s_pdfiumMutex, "PageRenderTask::run");
        if (m_genRef->loadRelaxed() != m_req.generation) {
            qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchPostLock thread=" << QThread::currentThreadId();
            emit finished(m_req.pageIndex, QImage()); return;
        }

        FPDF_PAGE page = m_content?m_content->page():m_renderer->acquirePage(m_req.pageIndex);
        if (!page) { emit finished(m_req.pageIndex, QImage()); return; }

        OwnAnnotHideGuard _ah(page, m_req.hideOwnAnnots, true);

        double w = FPDF_GetPageWidth(page);
        double h = FPDF_GetPageHeight(page);
        if (m_pdfDoc) m_pdfDoc->updatePageSize(m_req.pageIndex, w, h);
        if (m_pdfDoc) m_pdfDoc->updatePageBoxOrigin(m_req.pageIndex, pdfBoxOrigin(page));
        if (m_pdfDoc) m_pdfDoc->updatePageRotation(m_req.pageIndex, FPDFPage_GetRotation(page));

        // V1b 0901: biet so object TRUOC khi chon tran. Lenh emit pageObjectCount o cuoi
        // chi chay SAU khi ve xong => trang ve 4000px khong bao gio xong => tran mai la 4000
        // => long khoa chan-ga-quay. Do ngay luc vua co page (chi doc danh sach object, re).
        // 0927 LƯỢT 10 (--no-precount): BO khoi dem FPDFPage_CountObjects o day.
        // setPageObjectCount khong chay ⇒ pageObjectCount luon = 0 ⇒ fullQCapPx tra
        // kFullRenderMaxPx cho MOI trang (trang nang cung ve 4000px) — dung y do la
        // thay doi HANH VI CANH DO, dung khi tach phan.
        if (!trNoPreCount()) { QElapsedTimer ct; ct.start();
          const int nObj = PdfRenderer::heavyObjectCount(page);
          if (!m_renderer->isClosing())   // L33h: đừng ghi hash của renderer đang đóng (luồng nền)
            m_renderer->notePageObjectCount(m_req.pageIndex, nObj);
          qDebug() << "[heavycap] pre-count page=" << m_req.pageIndex << "objects=" << nObj
                   << "ms=" << ct.elapsed();
          armHeavyThumbYield(m_req.pageIndex, nObj); }   // 0928 LƯỢT 23

        double longSide = qMax(w, h);
        double maxPx = m_req.fullQuality ? m_renderer->fullQCapPx(m_req.pageIndex, longSide)
            : qMin(m_req.scaleFactor * longSide, PdfRenderer::kThumbMaxPx);
        double scale = maxPx / qMax(longSide, 1.0);
        int imgW = qMax(1, static_cast<int>(w * scale));
        int imgH = qMax(1, static_cast<int>(h * scale));

        image = QImage(imgW, imgH, QImage::Format_ARGB32);
        image.fill(Qt::white);  // bb-ok: mau du lieu/overlay/test
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(imgW, imgH, FPDFBitmap_BGRA,
                                                image.bits(), image.bytesPerLine());
        PdfRenderer::s_renderCount.fetch_add(1);
        int renderFlags = FPDF_RENDER_LIMITEDIMAGECACHE;
        if (m_req.renderAnnotations) renderFlags |= FPDF_ANNOT;
        FPDF_RenderPageBitmap(bmp, page, 0, 0, imgW, imgH, 0, renderFlags);
        // 0927 LƯỢT 2: FORM FILL qua FormEnv (ffi + form cung so mot, LUON co
        // FORM_OnBeforeClosePage truoc khi trang rời khoi ham). Ban cũ viet tay,
        // deo khoi nhac do doc vao FPDF_ClosePage/FPDF_CloseDocument.
        // UX35-vang 01/11: env DAI HAN tu formEnvFor — chi cap doi trang quanh lan FFLDraw.
        {
            FPDF_DOCUMENT _fd = m_content?m_content->document():m_pdfDoc ? m_pdfDoc->raw() : nullptr;
            FormEnv* _form = _fd ? formEnvFor(_fd) : nullptr;
            if (_form && _form->form) {
                _form->pageBegin(page);
                _form->draw(bmp, imgW, imgH, FPDF_ANNOT | FPDF_RENDER_LIMITEDIMAGECACHE);
                _form->pageEnd();
            }
        }
        FPDFBitmap_Destroy(bmp);
        int objCount = PdfRenderer::heavyObjectCount(page);
        emit pageObjectCount(m_req.pageIndex, objCount);
        // R1: cap doi acquirePage() — tra borrow (still inside s_pdfiumMutex).
        if(!m_content)m_renderer->releasePage(m_req.pageIndex);
    }

    if (m_genRef->loadRelaxed() != m_req.generation) {
        qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchPostRender thread=" << QThread::currentThreadId();
        emit finished(m_req.pageIndex, QImage()); return;
    }
    qDebug() << "[perf] render done page=" << m_req.pageIndex
             << "ms=" << renderTimer.elapsed()
             << "thread=" << QThread::currentThreadId();
    m_renderer->noteFirstFrame();
    emit finished(m_req.pageIndex, image);
}

// 🔴 CONG TAC A/B 2026-09-01: TORREADER_ALLOW_PARTIAL=1 tra lai hanh vi CU (phat ca anh ve do).
// Dung de tra loi dut khoat: bo va "chan anh ve do" co phai thu lam mat markup khong.
// Doi mot bien moi truong re hon nhieu so voi dung lai hai ban exe roi doan.
// 🔴🔴 DAO MAC DINH 2026-09-01: owner bao MAT MARKUP o CA Single lan Continuous.
// Viec chan anh ve do (them 31/08) la thay doi DUY NHAT trong ngay cham vao ma DUNG CHUNG
// ca hai che do — va trieu chung cung la trieu chung dung chung. Chua chung minh duoc nhan qua,
// nhung markup dung > anh khong bi thieu net: tra ve hanh vi cu, bat lai bang
// TORREADER_BLOCK_PARTIAL=1 khi can doi chung.
// 🔴🔴 CHOT LAI 2026-09-01 — nay CO BANG CHUNG SO, khong con la phong doan.
// Do tren tep that, trang 3 @75%:  con dem cu = 60.800 net  |  don sach dem = 319.866 net.
// Gap 5,3 lan ⇒ dem dia dang giu mot ANH HONG gan nhu rong va app doc lai no moi lan mo.
// Nguon cua anh hong: luot render bi CAT GIUA CHUNG van duoc phat ra nhu anh hoan chinh roi
// GHI VAO DEM. Chot doc chi kiem KICH THUOC nen anh du kich thuoc ma thieu net van lot.
// ⇒ Chua ve xong thi KHONG phat ra, do do cung khong bao gio vao dem.
static bool allowPartialEnv() {
    static const bool on = !qEnvironmentVariableIsEmpty("TORREADER_ALLOW_PARTIAL");
    return on;
}

// ── ProgressiveRenderTask ─────────────────────────────────────────────────────

ProgressiveRenderTask::ProgressiveRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc, RenderRequest req,
                                             QObject* receiver, std::shared_ptr<QAtomicInt> genRef)
    : m_renderer(renderer), m_pdfDoc(pdfDoc), m_req(req)
    , m_genRef(std::move(genRef))
    , m_content(renderer->pageContent(req.pageIndex))
    // 🔴 0928 LƯỢT 22: token lúc SPAWN (xem PageRenderTask).
    , m_task(m_pdfDoc ? m_pdfDoc->raw() : nullptr, "ProgressiveRenderTask")
{
    setAutoDelete(true);
    connect(this, &ProgressiveRenderTask::finished, receiver,
            [](int, QImage){}, Qt::QueuedConnection);
    connect(this, &ProgressiveRenderTask::pagePartial, receiver,
            [](int, double, QImage){}, Qt::QueuedConnection);
}

ProgressiveRenderTask::~ProgressiveRenderTask() {
    if (m_poolHandle) {
        m_renderer->returnPoolHandle(m_poolHandle);
        m_poolHandle = nullptr;
    }
    if (m_bmp) {
        // 0927 LƯỢT 9: đường phòng thủ — m_bmp đã bị huỷ DƯỚI KHOÁ ở run[pool]/run[PageCache]
        // nên gần như không tới đây, nhưng FPDFBitmap_Destroy vẫn là lệnh PDFium.
        MaybePdfiumLock lk(__FILE__, __LINE__, trPoolLockOn(), m_req.pageIndex);
        FPDFBitmap_Destroy(m_bmp);
        m_bmp = nullptr;
    }
}

void ProgressiveRenderTask::run() {
    if (m_req.pageIndex == 0) trstartup::mark("page-zero-render-run");
    // 0928 LƯỢT 14: xem PageRenderTask::run() — cùng lý do, và task này còn giữ
    // FPDF_PAGE riêng (m_fpdfPage) suốt nhiều lát progressive. LƯỢT 22: m_task.
    if (!m_genRef || m_genRef->loadRelaxed() != m_req.generation) {
        qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatch" << "fullQuality=" << m_req.fullQuality << "thread=" << QThread::currentThreadId();
        emit finished(m_req.pageIndex, QImage()); return;
    }
    // UX_THAT 6.3: doc dang dong (Ctrl+S/dong tab) ⇒ khong FPDF_LoadPage trang nang (163 ms) roi moi bo;
    // UI dang cho viec nen nha doc (Windows #2 5f17787: dongdoc cho 255 ms).
    if (m_pdfDoc && m_task.cancelled()) {
        qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=docClosing truoc-load";
        emit finished(m_req.pageIndex, QImage()); return;
    }

    // 🔴 LƯỢT 33b (J — tab nặng chặn tab mới): tab NỀN (không phải tab đang xem)
    // KHÔNG được BẮT ĐẦU FPDF_LoadPage trang quái vật — nó giữ s_pdfiumMutex
    // ~1,7 s (đo r31b: PdfRenderer.cpp:464 giu ms=1724 trang=3), đúng lúc tab vừa
    // mở cần khoá để FPDF_LoadMemDocument + trang đầu. Trang nền sẽ vẽ lại khi tab
    // thành hiện hành (onTabChanged → setDocument → requestVisiblePages).
    // 🔴 LƯỢT 33d (J): activeDoc NULL không còn là "cho qua" — khoảng trống tab mới
    // đang mở (setActiveDoc(raw=null) cho tới lúc doc mở xong) chính là lúc f2 cần
    // khoá nhất. Đo r33b JKL: lượt vẽ trang 3 f3 BẮT ĐẦU sau khi f2 mở (log 284 >
    // 275) mà vẫn lọt qua chốt cũ vì activeDoc đang null ⇒ giữ khoá 1749 ms chặn
    // FPDF_LoadMemDocument của f2. Nay: null + có việc khẩn (scope mở doc) ⇒ nền
    // đứng lại. Không khẩn ⇒ cho qua (đừng chặn nhầm lúc không ai chờ).
    if (m_pdfDoc) {
        const FPDF_DOCUMENT a = PageCache::activeDoc();
        if ((a && m_pdfDoc->raw() != a) || (!a && pdfiumUrgentPending())) {
            qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=tab-nen";
            emit finished(m_req.pageIndex, QImage()); return;
        }
    }

    // Full-page and region renders share one PDFium render context per cached page.
    if (m_req.pageIndex == 0) trstartup::mark("page-zero-render-guard-begin");
    PdfPageRenderGuard pageGuard(m_content?static_cast<const void*>(m_content.get()):m_pdfDoc ? static_cast<const void*>(m_pdfDoc->raw()) : nullptr,
                                 m_req.pageIndex, [this] { return !m_genRef || m_genRef->loadRelaxed() != m_req.generation; });
    if (!pageGuard.held) { emit finished(m_req.pageIndex, QImage()); return; }
    if (m_req.pageIndex == 0) trstartup::mark("page-zero-render-guard-acquired");
    qDebug() << "[perf] progressive start page=" << m_req.pageIndex
             << "scale=" << m_req.scaleFactor
             << "fullQuality=" << m_req.fullQuality
             << "thread=" << QThread::currentThreadId();

    // 🔴 0928 LƯỢT 13 — ĐÂY LÀ LỐI VÀO ƯU TIÊN. Trang đang hiển thị thì bất kỳ
    // lát PDFium nào của nó cũng được quyền khoá trước; thumbnail + OCR probe
    // nhìn thấy số đếm > 0 và lùi lại. Trước đây không có gì phân biệt, nên log
    // khoachung cho thấy đường raster của TRANG ĐANG XEM chờ 2346 ms sau một
    // hàng thumbnail 350 việc.
    // Task cũ (sau khi đổi trang) tự thoát ở kiem gen o dau ham hoac giua vong
    // lap ⇒ urgent khu vuc cung dung thoi, khong chan thumbnail vo han.
    const bool laTrangHienThi = (m_renderer->urgentPage() == m_req.pageIndex);
    UrgentPdfiumScope _urgent(laTrangHienThi);
    // 🔴 LOG-ONLY 2026-09-01: hai co quyet dinh chu thich co duoc ve vao anh khong.
    qDebug().noquote() << "[annotflag] page=" << m_req.pageIndex
                       << "veChuThich=" << m_req.renderAnnotations
                       << "giauMarkupCuaTa=" << m_req.hideOwnAnnots;

    // 🔴 0927 LƯỢT 12 — GHI CHÚ SAI ĐÃ SỬA. Bản gốc ghi "mượn handle từ pool để
    // render mà KHÔNG cần s_pdfiumMutex" và suy ra "PDFium an toàn khi hai luồng dùng
    // hai FPDF_DOCUMENT khác nhau". Suy luận đó SAI, và CEO đã đo được:
    //   • ASan: heap-use-after-free trong CPDF_Color::~CPDF_Color lúc FPDF_ClosePage —
    //     đối tượng bị thả là ColorSpace TOÀN CỤC (CPDF_ColorSpace::InitializeGlobals
    //     / GetStockCS) dùng chung MỌI FPDF_DOCUMENT, RetainPtr đếm KHÔNG nguyên tử.
    //   • TSan: 229 tranh chấp dính pdfium (PageCache.cpp:524/280/705 ↔
    //     ThumbnailRenderPool.cpp:152/245 ↔ PdfRenderer.cpp:367/425).
    // Bằng chứng gốc: crash_dump_evidence_0927/asan_run*_heap_use_after_free.txt,
    // tsan_khongkhoa.txt, tsan_cokhoa.txt. Báo cáo: REPORT_CRASH_EYACHO_0927.md.
    //
    // Handle pool KHÔNG tạo vùng trạng thái riêng — nó chỉ tách cấu trúc
    // parse riêng theo handle. Nên "render song song không khoá" là đường đã biết
    // HỎNG. Giờ đây nhánh pool ĐÃ khoá đúng như mọi nhánh khác (xem lkPoolStart
    // bên dưới); vẫn NHẢ khoá giữa các lát để giao diện không đứng.
    //
    // ⚠️ Vẫn giữ quy tắc: trang có chú thích MỚI phải vẽ từ TÀI LIỆU CHÍNH (bản sao
    // trong pool không chứa chúng) — `pageAnnotDirty` bên dưới.
    // 🔴 LƯỢT 33d (J): CHOT KHAN TRUOC KHI MUON HANDLE/GIU KHOA lat Start. Do r33d:
    // task ve trang 3 f3 entry luc activeDoc van la f3 (fen true) ⇒ thoat chot nen
    // o dau ham, roi nam LOCK 1726 ms dung ngay cua so f2 mo. Nay: co khan khac
    // dang cho (scope mo doc HOAC cua so trang-dau) va day KHONG phai trang khan
    // ⇒ ngu toi da 2 s, tynh lai; neu da thanh tab nen ⇒ BO (view se xin lai khi
    // tab hien hanh). Trang chinh cua tab hien hanh (laTrangHienThi) khong bi chan.
    if (m_pdfDoc && !laTrangHienThi) {
        int guard = 0;
        while (guard++ < 100
               && (pdfiumUrgentPending()
                   || (g_pdfiumUrgentPage().load(std::memory_order_acquire) >= 0
                       && QDateTime::currentMSecsSinceEpoch()
                          <= g_pdfiumUrgentPageDeadline().load(std::memory_order_acquire)))
               && m_req.pageIndex != g_pdfiumUrgentPage().load(std::memory_order_acquire)
               && m_genRef->loadRelaxed() == m_req.generation)
            QThread::msleep(20);
        const FPDF_DOCUMENT a2 = PageCache::activeDoc();
        if (a2 && m_pdfDoc->raw() != a2) {
            qDebug() << "[perf] drop page=" << m_req.pageIndex
                     << "reason=tab-nen-truoc-khoa";
            emit finished(m_req.pageIndex, QImage()); return;
        }
    }
    // 🔴 LƯỢT 33e (mục 5 — J, nguyên tắc "null ⇒ nhường khi khẩn"): ngay cả trang
    // ĐANG HIỂN THỊ cũng NHƯỜNG khi (a) có tab khác ĐANG MỞ (UrgentPdfiumScope —
    // ngắn 0,1–0,5 s) HOẶC (b) cửa sổ "trang đầu chờ ảnh" (g_pdfiumUrgentPage,
    // openFile đặt 1,5 s / open-finished đặt 5 s) đang nhắm trang KHÁC. Đo r33e:
    // task f3-trang-3 khởi động đúng khe open xong nhưng open-finished chưa chạy —
    // khẩn scope đã tắt, cửa sổ trang-0 đang bật — chốt cũ chỉ nhìn scope ⇒ lọt,
    // parse quái vật 1749 ms chặn ngay lượt vẽ trang 0 f2. Trang hiển thị trễ
    // ~0,5 s, đổi lại tab mới có ảnh < 1,5 s (đúng phàn nàn owner). Trần 2 s.
    if (m_pdfDoc && laTrangHienThi) {
        auto canNhoCuaSo = [this] {
            const int up = g_pdfiumUrgentPage().load(std::memory_order_acquire);
            // 🔴 LƯỢT 33f (mục 2 — reviewer): cửa sổ chỉ chặn khi thuộc doc KHÁC
            // (tab khác / tab đang mở — token 0). Cùng tab ⇒ trang hiển thị không bị
            // trang phụ của chính tab chặn trọn 5 s.
            if (up >= 0 && up != m_req.pageIndex
                && g_pdfiumUrgentDoc().load(std::memory_order_acquire)
                       != (uintptr_t)m_pdfDoc->raw()
                && QDateTime::currentMSecsSinceEpoch()
                   <= g_pdfiumUrgentPageDeadline().load(std::memory_order_acquire))
                return true;
            // 🔴 LƯỢT 33f (mục 1): nhường chỉ khi có việc khẩn KHÁC — UrgentPdfiumScope
            // của CHÍNH task này đã tăng bộ đếm từ lúc vào hàm ⇒ đếm quá 1 mới là khẩn
            // khác (hồi quy 33e: tự nhường, ngủ trọn trần 2 s mỗi lượt vẽ).
            return pdfiumUrgentPendingBeyond(1);
        };
        if (canNhoCuaSo()) {
            int guard = 0;
            while (guard++ < 100 && canNhoCuaSo()
                   && m_genRef->loadRelaxed() == m_req.generation)
                QThread::msleep(20);
            // 🔴 LƯỢT 33e (mục 5 — J, đo r33e): sau giấc nhường, tab gần như chắc
            // ĐÃ thành nền (doc khẩn vừa mở xong + activeDoc đổi). Không kiểm lại ⇒
            // task phụ tỉnh dậy rồi FPDF_LoadPage trang quái vật LẦN HAI (đo:
            // LOADPAGE 1647 + 1651 ms cho CÙNG trang 3) ⇒ J phụt 2776 ⇒ 8029 ms.
            // Bỏ — view xin lại khi tab thành hiện hành.
            const FPDF_DOCUMENT a3 = PageCache::activeDoc();
            if (a3 && m_pdfDoc->raw() != a3) {
                qDebug() << "[perf] drop page=" << m_req.pageIndex
                         << "reason=tab-nen-sau-nhuong-khan";
                emit finished(m_req.pageIndex, QImage()); return;
            }
        }
    }
    if (m_content || m_renderer->pageAnnotDirty(m_req.pageIndex)) {
        m_poolHandle = nullptr;
    } else if (m_pdfDoc && PageCache::loadMs(m_pdfDoc->raw(), m_req.pageIndex) >= PageCache::kSlowLoadMs) {
        // 1027 (6.5/1.6): moi lenh PDFium deu giu khoa chung nen handle pool KHONG chay song song voi ai;
        // no chi buoc nap trang LAN HAI (COMBINE p1: 5,8–10,5 s giu khoa tren Windows). Trang da nap cham o
        // tai lieu chinh thi ve thang tren trang do (nhanh PageCache ben duoi).
        m_poolHandle = nullptr;
    } else {
        m_poolHandle = m_renderer->borrowPoolHandle();
    }

    std::unique_ptr<OwnAnnotHideGuard> _ahGuard;
    QElapsedTimer renderTimer;
    renderTimer.start();
    // 0928 LƯỢT 26 (VIỆC 1): cong don CPU that cua luồng render cho lượt này.
    ThreadCpuAcc cpuAcc;
    cpuAcc.snap();

    // ── Step 1: FPDF_RenderPageBitmap_Start ───────────────────────────────────
    int startStatus = FPDF_RENDER_READY;

    // 1027 (6.5/1.6): luc xin handle pool trang quai vat co the CHUA nap o tai lieu chinh (visuals dang nap,
    // giu khoa 3–6 s). Cho toi luot khoa ke tiep roi hoi lai: neu da nap cham thi ve thang tren trang do —
    // handle pool khong song song voi ai (moi lenh PDFium deu khoa chung), no chi them lan nap thu hai.
    if (m_poolHandle && (m_renderer->bigDocAwaitingFirstFrame()
                         || m_renderer->pageObjectCount(m_req.pageIndex) >= 1000000)) {
        qint64 lm = 0;
        { TimedPdfiumLock pk(__FILE__, __LINE__, m_req.pageIndex);
          if (m_pdfDoc) lm = PageCache::loadMs(m_pdfDoc->raw(), m_req.pageIndex); }
        if (lm >= PageCache::kSlowLoadMs) {
            m_renderer->returnPoolHandle(m_poolHandle);
            m_poolHandle = nullptr;
            qDebug().noquote() << "[perf] render page=" << m_req.pageIndex
                               << "bo handle pool — trang da nap cham o tai lieu chinh ms=" << lm;
        }
    }

    // 🔴 0927 LƯỢT 12 — GHI CHÚ SAI ĐÃ SỬA. Bản gốc ghi "nếu có pool handle thì KHÔNG
    // cần s_pdfiumMutex, chạy song song". Đo bằng TSan/ASan (crash_dump_evidence_0927/)
    // đã chứng minh điều đó sai: 229 tranh chấp dính pdfium, và use-after-free trên
    // ColorSpace toàn cục lúc FPDF_ClosePage — dù là handle RIÊNG. Nay nhánh pool
    // khoá ĐÚNG NHƯ nhánh PageCache, chỉ khác ở chỗ nằm trên handle riêng.
    if (m_poolHandle) {
        qDebug() << "[song bang] trang=" << m_req.pageIndex << "dung pool handle";

        // Lát Start: giữ khoá tới hết lát, rồi `unlock()` ngay dưới — TRƯỚC vòng
        // Continue, đúng nhịp nhả khoá của nhánh PageCache để UI không đứng.
        // 🔴 LƯỢT 33e (mục 5 — J): TÁCH lát Start thành HAI vùng khoá —
        //   vùng 1: FPDF_LoadPage (đo riêng bằng [lat] LOADPAGE — đây là nghi phạm
        //   giữ 1,7 s của trang quái vật 2,18M object, giữa chứng KHÔNG cắt được);
        //   khe giữa: NHƯỜNG nếu có mở doc khẩn đang chờ (khan ngắn, vào được khe
        //   này trước khi vùng 2 khởi động);
        //   vùng 2: pre-count + FPDF_RenderPageBitmap_Start.
        // Mục đích: cửa sổ f2 mở không phải chờ trọn lát gộp của f3.
        FPDF_PAGE poolPage = nullptr;
        bool poolSuperseded = false;
        bool poolToMain = false;
        {
            // 1027: ngay sau khi mo tai lieu lon, yeu cau dau thuong bi thay ngay (layout/zoom dieu chinh
            // trong ~100 ms) ⇒ de the he kip doi truoc khi tranh khoa; nap trang quai vat 3–6 s la vo ich.
            if (m_renderer->bigDocAwaitingFirstFrame()) QThread::msleep(120);
            MaybePdfiumLock lkLoad(__FILE__, __LINE__, trPoolLockOn(), m_req.pageIndex);
            // 1027 (muc 6.5/1.6): trong luc xep hang cho khoa (trang quai vat: lat Start cua region
            // giu 3–6 s) the he co the da doi ⇒ anh nay se bi vut o lat dau tien, nhung nap trang
            // 2,5 trieu object ton 3–6 s GIU KHOA PDFium chung. Hoi lai the he ngay khi co khoa.
            if (m_genRef->loadRelaxed() != m_req.generation) {
                lkLoad.unlock();
                poolSuperseded = true;
            } else if (m_pdfDoc && PageCache::loadMs(m_pdfDoc->raw(), m_req.pageIndex) >= PageCache::kSlowLoadMs) {
                // 1029 (6.5): trong luc cho khoa o tren, tai lieu chinh/EarlyOpen vua nap xong trang quai vat
                // (kiem o dau ham chay truoc khi no nap xong). Nap lai tren handle pool = 5,9 s giu khoa (h40a1061
                // c1_3). Ve thang tren trang da nap, nhu nhanh PageCache.
                lkLoad.unlock();
                poolToMain = true;
            } else {
                QElapsedTimer lpT; lpT.start();
                poolPage = FPDF_LoadPage(m_poolHandle, m_req.pageIndex);
                PageCache::noteLoad(m_poolHandle, m_req.pageIndex, "pool-progressive");
                const qint64 lpMs = lpT.elapsed();
                if (poolPage)
                    PdfCloseTrace::openPage(m_poolHandle, poolPage, m_req.pageIndex,
                                            "ProgressiveRenderTask::run[pool]");
                lkLoad.unlock();
                if (lpMs >= 50)
                    qDebug().noquote() << "[lat] LOADPAGE trang=" << m_req.pageIndex
                                       << "ms=" << lpMs;
            }
        }
        if (poolToMain) {
            m_renderer->returnPoolHandle(m_poolHandle);
            m_poolHandle = nullptr;
            qDebug() << "[perf] render page=" << m_req.pageIndex << "bo handle pool sau khi co khoa — trang da nap cham o tai lieu chinh";
            goto veTrenTaiLieuChinh;
        }
        if (!poolPage) {
            qDebug() << "[perf] drop page=" << m_req.pageIndex
                     << (poolSuperseded ? "reason=genMismatchPreLoad (khong nap trang)" : "reason=poolLoadPageFailed");
            // 🔴 LƯỢT 12 — THỨ TỰ KHOÁ: `returnPoolHandle` lấy `m_handlePoolMutex`,
            // còn `initHandlePool` (:1170) giữ `m_handlePoolMutex` RỒI mới xin
            // `s_pdfiumMutex`. Gọi trả handle khi còn giữ khoá PDFium là AB-BA ⇒
            // hai luồng kẹt nhau, treo app. Nhả khoá PDFium TRƯỚC rồi mới trả handle.
            m_renderer->returnPoolHandle(m_poolHandle);
            emit finished(m_req.pageIndex, QImage());
            return;
        }
        // 🔴 LƯỢT 33e (mục 5): khe giữa hai vùng khoá — mở doc khẩn đang chờ ⇒
        // nhường ở đây (LoadPage đã xong, không phải làm lại). Trần 2 s chống đói.
        // 🔴 LƯỢT 33f (mục 1 — reviewer): UrgentPdfiumScope của CHÍNH task này (nếu là
        // trang hiển thị) đang sống ở đây ⇒ pdfiumUrgentPending() luôn true ⇒ khe ngủ
        // trọn 2 s mỗi lượt (hồi quy 33e). Trừ phần của mình: khẩn KHÁC mới nhường.
        { int gKhe = 0;
          while (gKhe++ < 100 && pdfiumUrgentPendingBeyond(laTrangHienThi ? 1 : 0)
                 && m_genRef->loadRelaxed() == m_req.generation)
              QThread::msleep(20); }
        MaybePdfiumLock lkPoolStart(__FILE__, __LINE__, trPoolLockOn(), m_req.pageIndex);
        QElapsedTimer startT; startT.start();   // LƯỢT 23 (DO): giu cua lat Start

        if (m_req.hideOwnAnnots)
            _ahGuard = std::make_unique<OwnAnnotHideGuard>(poolPage, true, true);

        double w = FPDF_GetPageWidth(poolPage);
        double h = FPDF_GetPageHeight(poolPage);
        if (m_pdfDoc) m_pdfDoc->updatePageSize(m_req.pageIndex, w, h);
        if (m_pdfDoc) m_pdfDoc->updatePageBoxOrigin(m_req.pageIndex, pdfBoxOrigin(poolPage));
        if (m_pdfDoc) m_pdfDoc->updatePageRotation(m_req.pageIndex, FPDFPage_GetRotation(poolPage));

        // V1b 0901: do so object TRUOC khi chon tran (xem PageRenderTask::run — cùng một lỗi
        // long-khoa: emit cuoi chi chay khi ve xong, trang 4000px khong bao gio xong).
        // 0927 LƯỢT 10 (--no-precount): BO khoi dem o ca nhanh POOL handle.
        if (!trNoPreCount()) { QElapsedTimer ct; ct.start();
          const int nObj = PdfRenderer::heavyObjectCount(poolPage);
          if (!m_renderer->isClosing())   // L33h: đừng ghi hash của renderer đang đóng (luồng nền)
            m_renderer->notePageObjectCount(m_req.pageIndex, nObj);
          qDebug() << "[heavycap] pre-count page=" << m_req.pageIndex << "objects=" << nObj
                   << "ms=" << ct.elapsed();
          armHeavyThumbYield(m_req.pageIndex, nObj); }   // 0928 LƯỢT 23

        double longSide = qMax(w, h);
        double maxPx;
        if (m_req.fullQuality && m_req.useZoomScale) {
            maxPx = m_renderer->fullQCapPx(m_req.pageIndex, longSide);
            qDebug().noquote() << "[dem] page=" << m_req.pageIndex << "render DAY DU"
                               << int(maxPx) << "px (hien thi thu nho ve"
                               << PdfRenderer::contDpi() << "DPI)";
        } else if (m_req.fullQuality) {
            maxPx = m_renderer->fullQCapPx(m_req.pageIndex, longSide);
        } else {
            maxPx = qMin(m_req.scaleFactor * longSide, PdfRenderer::kThumbMaxPx);
        }
        m_renderScale = maxPx / qMax(longSide, 1.0);
        m_bmpW = qMax(1, static_cast<int>(w * m_renderScale));
        m_bmpH = qMax(1, static_cast<int>(h * m_renderScale));

        m_image = QImage(m_bmpW, m_bmpH, QImage::Format_ARGB32);
        m_image.fill(Qt::white);  // bb-ok: mau du lieu/overlay/test
        m_bmp = FPDFBitmap_CreateEx(m_bmpW, m_bmpH, FPDFBitmap_BGRA,
                                     m_image.bits(), m_image.bytesPerLine());

        ProgressivePauseCtx pctx;
        pctx.urgentShares = laTrangHienThi ? 1 : 0;
        // 🔴 TR-RC3 (mục 6.5): LÁT START CHỈ 1 ms.
        // Đo được `[lockhold] ms= 8281 at ProgressiveRenderTask::Start` (và 5833,
        // 5102): lát Start là lát DUY NHẤT mà PDFium còn tự do chạy trọn một
        // khối lượng lớn (parse nội dung + object đầu) trước khi trả về
        // TOBECONTINUED. Hạ ngân sách lát Start xuống 1 ms ⇒ PDFium dừng ở ranh
        // giới object ĐẦU TIÊN rồi trả khoá; phần còn lại do vòng Continue
        // (50 ms/lát, nhả khoá giữa các lát) làm tiếp. Không đổi kết quả vẽ.
        pctx.sliceMs = 1;
        pctx.timer.start();
        IFSDK_PAUSE pause;
        pause.version = 1;
        pause.NeedToPauseNow = ProgressiveNeedToPauseNow;
        pause.user = &pctx;

        PdfRenderer::s_renderCount.fetch_add(1);
        { int rflags = FPDF_RENDER_LIMITEDIMAGECACHE;
          if (m_req.renderAnnotations) rflags |= FPDF_ANNOT;
        // 0928 LƯỢT 26 (VIỆC 1): TOAN bo tham so dau vao Start — so lan 1 vs lan 2
        // (page cache giu trang da parse? flags/scale/bitmap khac nhau?). 1 dong/luot.
        qDebug().noquote() << "[startargs] pool=1 page=" << m_req.pageIndex
                           << "bmp=" << m_bmpW << "x" << m_bmpH << "scale=" << m_renderScale
                           << "rot=0 l=0 t=0 flags=" << rflags
                           << "annot=" << m_req.renderAnnotations
                           << "hideOwn=" << m_req.hideOwnAnnots
                           << "fullQ=" << m_req.fullQuality << "zoomSc=" << m_req.useZoomScale
                           << "nObj=" << m_renderer->pageObjectCount(m_req.pageIndex);
        startStatus = FPDF_RenderPageBitmap_Start(m_bmp, poolPage, 0, 0,
                                                   m_bmpW, m_bmpH, 0,
                                                   rflags,
                                                   &pause); }

        m_renderStatus = startStatus;
        m_fpdfPage = poolPage;  // Lưu page để dùng trong loop Continue
        if (startStatus == FPDF_RENDER_TOBECONTINUED || startStatus == FPDF_RENDER_DONE)
            PdfCloseTrace::renderOpen(m_poolHandle, poolPage, "ProgressiveRenderTask::run[pool]");

        // 0927 LƯỢT 9: trả khoá trước vòng Continue (giống nhánh PageCache) — lát
        // Start đã xong, giao diện không phải chờ cả trang.
        lkPoolStart.unlock();
        // 0928 LƯỢT 23 (DO): lat Start = i=0, cùng khuôn [lat] de cong don Σkiem.
        if (latLogOn()) qDebug().noquote() << "[lat] trang=" << m_req.pageIndex << "i=0"
                           << "giu=" << startT.elapsed() << "cho=-1 kiem=" << pctx.checks;
        long long kiemCum = pctx.checks;

        // Emit first partial after Start
        if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE) {
            QImage partial = m_image.copy();
            m_renderer->noteFirstFrame();
            emit pagePartial(m_req.pageIndex, scaleFactor(), partial);
            qDebug() << "[perf] slice ms=" << renderTimer.elapsed() << "page=" << m_req.pageIndex;
        }

        // ── Loop Continue với pool handle (KHÔNG cần khoá) ──
        m_lastEmitTimer.start();
        // 0928 LƯỢT 23 (DO): dem lat + do rieng thoi gian CHO KHOÁ va GIU KHOÁ cua
        // tung lat, cùng số ranh giới object PDFium đã vượt (`kiem`). Trả lời dứt
        // điểm: lap 2 chậm vì (a) phải chờ khoá dày hơn, hay (b) mỗi lat ăn ít
        // object hơn (việc cũ làm lại / cache toàn cục hỏng).
        int latIdx = 0;
        while (m_renderStatus == FPDF_RENDER_TOBECONTINUED) {
            if (m_genRef->loadRelaxed() != m_req.generation) {
                qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchMid progressive";
                break;
            }
            // UX_THAT 6.3: PdfDocument::close() da bat co huy ⇒ dung o ranh gioi lat, dung de UI cho het trang.
            if (m_pdfDoc && m_task.cancelled()) {
                qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=docClosing progressive";
                break;
            }
            // 🔴 LƯỢT 33b (J): tab NỀN dừng ở RANH GIỚI LÁT. Đo r31b/r33b: render trang
            // quái vật của tab nền chạy tiếp 3,7 s lát 50 ms sau khi tab khác được mở,
            // mỗi lát giành s_pdfiumMutex ⇒ tab mới chết đói. Check nay cat no ngay
            // lat ke tiep khi doc khong con la tab hien hanh.
            if (m_pdfDoc) {
                const FPDF_DOCUMENT a = PageCache::activeDoc();
                if (a && m_pdfDoc->raw() != a) {
                    qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=tab-nen-mid";
                    break;
                }
            }

            ProgressivePauseCtx pctx2;
            pctx2.urgentShares = laTrangHienThi ? 1 : 0;
            IFSDK_PAUSE pause2;
            pause2.version = 1;
            pause2.NeedToPauseNow = ProgressiveNeedToPauseNow;
            pause2.user = &pctx2;

            // 0927 LƯỢT 9: khoá chỉ bọc lệnh Continue, ngoài khối này KHÔNG khoá
            // ⇒ vẫn nhả khoá giữa các lát cho luồng giao diện và cho các task khác.
            qint64 choMs = 0, giuMs = 0; int kiem = 0;
            {
                QElapsedTimer latT; latT.start();
                MaybePdfiumLock lkPoolCont(__FILE__, __LINE__, trPoolLockOn(), m_req.pageIndex);
                choMs = latT.elapsed();                                  // thời gian xếp hàng
                // 🔴 LƯỢT 23 — GỐC CỦA "LAP 2 PAUSE DÀY HƠN". Đồng hồ lát phải chạy
                // TỪ LÚC VÀO KHOÁ, không phải từ lúc xin khoá. Bản cũ start() trước
                // khi khoá: mỗi lát chờ 40 ms (thumbnail giành) thì vào PDFium là
                // kim đã quá 50 ms ⇒ NeedToPauseNow trả lời ĐÚNG tại ranh giới object
                // kế tiếp ⇒ lát chỉ làm ~4 ms việc rồi nhả khoá, và cứ thế 455 lát
                // cho việc mà 166 lát làm xong (đo r23: lap2 giu_sum 8,1 s việc /
                // cho_sum 19,1 s chờ, kiem 1/lát; lap1 kiem 281/lát). Nhánh PageCache
                // (:710) đã đúng từ đầu — chỉ nhánh pool sai.
                pctx2.timer.start();
                m_renderStatus = FPDF_RenderPage_Continue(poolPage, &pause2);
                giuMs = latT.elapsed() - choMs;                          // thời gian trong khoá
                kiem = pctx2.checks;
            }
            cpuAcc.snap();                                               // L26: CPU sau moi lat
            ++latIdx;
            kiemCum += kiem;
            if (latLogOn()) qDebug().noquote() << "[lat] trang=" << m_req.pageIndex << "i=" << latIdx
                               << "giu=" << giuMs << "cho=" << choMs
                               << "kiem=" << kiem << "tong=" << kiemCum
                               << "lyDo=" << (giuMs >= pctx2.sliceMs ? "timeout" : "het-viec");

            if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE) {
                if (m_renderStatus == FPDF_RENDER_DONE || m_lastEmitTimer.elapsed() >= 200) {
                    QImage partial = m_image.copy();
                    m_renderer->noteFirstFrame();
                    emit pagePartial(m_req.pageIndex, scaleFactor(), partial);
                    if (m_renderStatus == FPDF_RENDER_TOBECONTINUED)
                        m_lastEmitTimer.restart();
                    qDebug() << "[perf] slice ms=" << renderTimer.elapsed() << "page=" << m_req.pageIndex;
                }
            }
        }

        // Cleanup với pool handle
        {
            // 🔴 0927 LƯỢT 8 — bắt buộc giữ `s_pdfiumMutex` cho CẢ BA lệnh PDFium dưới
            // đây. Bản `ProgressiveRenderTask::Close()` (dùng PageCache) đã khoá từ
            // trước; bản pool thì chạy lock-free vì vòng Continue cần nhả khoá, và hậu quả
            // là `FPDF_ClosePage` ở đây chạy SONG SONG với `PageCache::closeEntry` trên
            // luồng UI (qua `TextSelection::closeDocument`) — hai lệnh huỷ trang của hai
            // FPDF_DOCUMENT khác nhau nhưng CÙNG buffer mmap ⇒ bộ đệm stream/object dùng
            // chung bị thả quá tay ⇒ `CFX_RetainablePtr::Reset()` thấy refcount 0 ⇒ int3
            // tại RVA 0x1754b. Bằng chứng: crash8_quaivat.log dòng #000036 in `PAGE-CLOSE` bb-ok
            // (tid=1ef8) mà không có `PAGE-CLOSE-XONG`.
            TimedMutexLocker lockClose(s_pdfiumMutex, "ProgressiveRenderTask::Close[pool]");
            if (startStatus == FPDF_RENDER_TOBECONTINUED || startStatus == FPDF_RENDER_DONE) {
                PdfCloseTrace::renderClose(m_poolHandle, poolPage, "ProgressiveRenderTask::run[pool]");
                FPDF_RenderPage_Close(poolPage);
                if (m_renderStatus == FPDF_RENDER_DONE)
                    drawFormWidgets(m_poolHandle, poolPage, m_bmp, m_bmpW, m_bmpH,
                                    m_req.renderAnnotations, m_req.pageIndex);
            }
            if (m_bmp) { FPDFBitmap_Destroy(m_bmp); m_bmp = nullptr; }

            _ahGuard.reset();

            int objCount = PdfRenderer::heavyObjectCount(poolPage);
            emit pageObjectCount(m_req.pageIndex, objCount);

            PdfCloseTrace::closePage(m_poolHandle, poolPage,
                                     "ProgressiveRenderTask::run[pool]");
        }

        m_renderer->returnPoolHandle(m_poolHandle);
        m_poolHandle = nullptr;

        // 🔴🔴 SUA 2026-08-31 — GOC CUA "trang quai vat luot qua chi thay may net".
        // Vong lap tren THOAT SOM khi the he doi (genMismatchMid) — luc do m_renderStatus van la
        // TOBECONTINUED, KHONG phai FAILED. Ban cu chi chan FAILED nen anh VE DO roi thang xuong
        // `emit finished(m_image)` va duoc doi xu nhu ANH DAY DU: hien len man hinh VA ghi vao
        // bo dem CA bo nho LAN dia. Chot bo dem chi do CANH DAI nen anh thieu net van lot.
        // ⇒ Mot trang bi cat giua chung la HONG VINH VIEN tren dia; lan sau mo lai van thieu net.
        // Khung ten nam o goc, thuoc phan ve SAU CUNG, nen la thu mat dau tien — dung trieu chung.
        // Owner chot: "trang luot qua phai TRON VEN, du doi tuong, MO cung duoc".
        // ⇒ Chua ve xong thi coi nhu KHONG CO ANH: tra rong, de duong ve tut xuong thumbnail
        // (day du, mo) va de co che dat lai lenh render chay.
        cpuAcc.snap();
        qDebug().noquote() << "[latcpu] page=" << m_req.pageIndex
                           << "wall=" << renderTimer.elapsed() << "cpu=" << cpuAcc.cpuMs
                           << "lat=" << latIdx << "kiem=" << kiemCum
                           << "prio=" << ThreadCpuAcc::prio() << "pool=1";
        if (m_renderStatus != FPDF_RENDER_DONE && !allowPartialEnv()) {
            qDebug() << "[perf] render CHUA XONG page=" << m_req.pageIndex
                     << "status=" << m_renderStatus
                     << "— vut anh ve do, KHONG ghi bo dem";
            emit finished(m_req.pageIndex, QImage());
            return;
        }

        qDebug() << "[perf] render done page=" << m_req.pageIndex
                 << "ms=" << renderTimer.elapsed()
                 << "thread=" << QThread::currentThreadId();
        if (m_req.pageIndex == 0) trstartup::mark("page-zero-render-finished");
        emit finished(m_req.pageIndex, std::move(m_image));
        return;
    }

    veTrenTaiLieuChinh:
    // VIỆC B: Pool rỗi — dùng đường cũ (s_pdfiumMutex), NHA KHOA giua cac lat.
    //
    // 🔴 0902 — BO GIU KHOA SUOT ("ProgressiveRenderTask::GiuSuot" 0901): no om
    // s_pdfiumMutex 2,7-2,9 gi moi luot ve trang vua sua chu thich; luong giao dien
    // xin khoa kieu chan o MainWindow:1835 bi chan theo thanh 7,1 gi, chu thich xep
    // hang khong hien (log 02/09). Chot bao ve chu thich lai giết hien thi chu thich.
    // 🔴🔴 VAN GIU YEU CAU CUA VA CHONG SAP 2026-09-01: sau khi nha khoa, luong giao
    // dien co the sua tai lieu ngay giua hai lat ⇒ tiep tuc FPDF_RenderPage_Continue
    // tren trang da bi sua sinh PDFium tu bung loi (0x80000003) hong heap (0xc0000374).
    // ⇒ Tinh nhat quan gi bang THE HE ANNOT, khong bang khoa doc quyen: moi luot
    //   them/xoa/sua chu thich tang PageCache::annotGeneration DUNG TRONG LUC no giu
    //   s_pdfiumMutex (bumpAnnotGeneration — xem AnnotationManager.cpp). Kiem tra the
    //   he DUOI KHOA truoc moi lat nen KHONG CON KHE HO: hoac ta thay bump truoc khi
    //   Continue (=> huy luot ve), hoac luot sua phai cho ta xong lat roi moi lay
    //   duoc khoa. Huy luot ve an toan vi cung luot sua da invalidatePage + dat luot
    //   ve moi (annotationAdded/pageContentChanged) — chu thich KHONG mat, chi hien
    //   o luot sau. Duong pool handle (phia tren) doc tai lieu rieng nen khong lien quan.
    FPDF_DOCUMENT annotDoc = m_pdfDoc ? m_pdfDoc->raw() : nullptr;
    quint64 annotGen0 = 0;
    bool annotStale = false;
    {
        TimedMutexLocker lockStart(s_pdfiumMutex, "ProgressiveRenderTask::Start");
        if (m_genRef->loadRelaxed() != m_req.generation) {
            qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchPreStart";
            emit finished(m_req.pageIndex, QImage()); return;
        }

        // [zoomms] DO: tach thoi gian lay FPDF_PAGE (parse trang, giu khoa) khoi Start.
        QElapsedTimer acqT; acqT.start();
        m_fpdfPage = m_content?m_content->page():m_renderer->acquirePage(m_req.pageIndex);
        qDebug().noquote() << "[zoomms] acquire page=" << m_req.pageIndex << "ms=" << acqT.elapsed();
        if (!m_fpdfPage) { emit finished(m_req.pageIndex, QImage()); return; }
        annotGen0 = PageCache::annotGeneration(annotDoc, m_req.pageIndex);  // moc the he DUOI KHOA

        if (m_req.hideOwnAnnots)
            _ahGuard = std::make_unique<OwnAnnotHideGuard>(m_fpdfPage, true, true);

        double w = FPDF_GetPageWidth(m_fpdfPage);
        double h = FPDF_GetPageHeight(m_fpdfPage);
        if (m_pdfDoc) m_pdfDoc->updatePageSize(m_req.pageIndex, w, h);
        if (m_pdfDoc) m_pdfDoc->updatePageBoxOrigin(m_req.pageIndex, pdfBoxOrigin(m_fpdfPage));

        // V1b 0901: do so object TRUOC khi chon tran (xem PageRenderTask::run — cùng một lỗi
        // long-khoa: emit cuoi chi chay khi ve xong, trang 4000px khong bao gio xong).
        // 0927 LƯỢT 10 (--no-precount): BO khoi dem o ca nhanh PageCache.
        if (!trNoPreCount()) { QElapsedTimer ct; ct.start();
          const int nObj = FPDFPage_CountObjects(m_fpdfPage);
          // DE 09h00+: so cong them object CON cua form (mac dinh BAT, TR_HEAVY_RECURSIVE=0 tat).
          // Ly do: trang 2 cua checkback (90 object cap tren) bi xem la "nhe" du form con 839k.
          const int nHeavy = PdfRenderer::heavyObjectCount(m_fpdfPage);
          if (!m_renderer->isClosing())   // L33h: đừng ghi hash của renderer đang đóng (luồng nền)
            m_renderer->notePageObjectCount(m_req.pageIndex, nHeavy);
          qDebug() << "[heavycap] pre-count page=" << m_req.pageIndex << "objects=" << nObj
                   << "heavyCount=" << nHeavy << "ms=" << ct.elapsed();
          // [zoomms] CHAN DOAN (mac dinh tat): TR_DIAG_OBJTYPES=1 dem doi tuong theo loai
          // (1 text, 2 path, 3 image, 4 shading, 5 form) va do thoi gian duyet. Chi de do.
          { static const bool diagObjTypes = qEnvironmentVariableIsSet("TR_DIAG_OBJTYPES");
            if (diagObjTypes) {
              QElapsedTimer ot; ot.start();
              int byType[8] = {0, 0, 0, 0, 0, 0, 0, 0};
              long segTotal = 0; int segMax = 0; int bigPath = 0; float bbMaxW = 0, bbMaxH = 0;
              const double pgW = FPDF_GetPageWidth(m_fpdfPage), pgH = FPDF_GetPageHeight(m_fpdfPage);
              for (int q = 0; q < nObj; ++q) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(m_fpdfPage, q);
                const int t = o ? FPDFPageObj_GetType(o) : 0;
                byType[(t >= 0 && t < 8) ? t : 0]++;
                if (o && t == FPDF_PAGEOBJ_PATH) {
                  const int sc = FPDFPath_CountSegments(o);
                  segTotal += sc; if (sc > segMax) segMax = sc;
                  float l = 0, b = 0, r = 0, tp = 0;
                  if (FPDFPageObj_GetBounds(o, &l, &b, &r, &tp)) {
                    const float w = r - l, h = tp - b;
                    if (w > bbMaxW) bbMaxW = w;
                    if (h > bbMaxH) bbMaxH = h;
                    if (pgW > 0 && pgH > 0 && double(w) * h > 0.5 * pgW * pgH) ++bigPath;
                  }
                }
              }
              QElapsedTimer ft; ft.start();   // do rieng: duyet con tung ton thoi gian (xem KET)
              // Form XObject: dem doi tuong CON (dem cap tren khong thay text/anh trong form).
              int subType[8] = {0, 0, 0, 0, 0, 0, 0, 0}; int subTotal = 0;
              for (int q = 0; q < nObj; ++q) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(m_fpdfPage, q);
                if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_FORM) continue;
                const int nc = FPDFFormObj_CountObjects(o);
                for (int c = 0; c < nc; ++c) {
                  FPDF_PAGEOBJECT co = FPDFFormObj_GetObject(o, c);
                  const int ct2 = co ? FPDFPageObj_GetType(co) : 0;
                  subType[(ct2 >= 0 && ct2 < 8) ? ct2 : 0]++; ++subTotal;
                }
              }
              qDebug().noquote() << "[objtypes-form] page=" << m_req.pageIndex << "children=" << subTotal
                  << "text=" << subType[1] << "path=" << subType[2] << "image=" << subType[3]
                  << "shading=" << subType[4] << "form=" << subType[5] << "other=" << subType[0] << "ms=" << ft.elapsed();
              qDebug().noquote() << "[objtypes] page=" << m_req.pageIndex
                  << "other=" << byType[0] << "text=" << byType[1] << "path=" << byType[2]
                  << "image=" << byType[3] << "shading=" << byType[4] << "form=" << byType[5]
                  << "segTotal=" << segTotal << "segMax=" << segMax
                  << "bigPathOver50pct=" << bigPath << "bbMaxW=" << bbMaxW << "bbMaxH=" << bbMaxH
                  << "pageW=" << pgW << "pageH=" << pgH
                  << "ms=" << ot.elapsed();
            } }
          armHeavyThumbYield(m_req.pageIndex, nObj); }   // 0928 LƯỢT 23

        double longSide = qMax(w, h);
        double maxPx;
        // ── DO PHAN GIAI CUA CONTINUOUS: SIET THEO DPI TUNG TRANG, KHONG DUNG TRAN PIXEL ──
        // (owner chot 2026-08-31). 72pt = 1 inch, nen so pixel do CHINH KHO GIAY quyet dinh.
        //
        // Vi sao bo tran 4000px: tran ap cung mot so pixel cho moi kho giay nen chat luong THAT
        // lai lech nhau — A0 (2381pt) chi duoc 121 DPI (tho), A4 (842pt) duoc toi 342 DPI (thua).
        // Siet theo DPI thi A0 net hon VA A4 nhe di, duoc ca hai dau.
        //
        // Vi sao 150 chu khong 300 (da DO 2026-08-31 tren trang A0 2,54 trieu doi tuong):
        //   150 DPI -> 4960 px, 2071 ms/trang, cache 199 MB, 3/3 trang XONG
        //   300 DPI -> 9921 px, 266 MB MOT trang -> "render FAILED page=2" + "cont drop
        //              reason=nullResult" khi nhieu trang render cung luc => TRANG TRONG.
        // ⇒ Day chinh la mot trong nhung nguon "trang trang/den": day do phan giai len cao
        //   lam cap phat anh that bai, va no hong IM LANG.
        // Doi theo luot: TORREADER_CONT_DPI=<n>.
        if (m_req.fullQuality && m_req.useZoomScale) {
            // 🔴 THIET KE 2026-08-31 (owner chot): MOT o dem duy nhat, CHAT LUONG DAY DU,
            // Single va Continuous DUNG CHUNG. Continuous khong ghi anh thap vao o Full nua —
            // truoc do no ghi 2480px (75 DPI) vao chinh o Single doc, lam Single mo theo.
            //
            // Vi sao render day du ma van nhanh: DA DO — tang 6,15 lan so pixel chi lam thoi gian
            // tang chua toi gap doi (khau to pixel chi ~10-20% chi phi; 80% la PDFium doc noi dung).
            // Nen render day du MOT LAN roi thu nho de hien la re hon render lai moi muc zoom.
            // Hien thi: ContinuousView tu `scaledToWidth(needW*1.15)` ve dung DPI dang xem.
            maxPx = m_renderer->fullQCapPx(m_req.pageIndex, longSide);
            qDebug().noquote() << "[dem] page=" << m_req.pageIndex << "render DAY DU"
                               << int(maxPx) << "px (hien thi thu nho ve"
                               << PdfRenderer::contDpi() << "DPI)";
        } else if (m_req.fullQuality) {
            maxPx = m_renderer->fullQCapPx(m_req.pageIndex, longSide);
        } else {
            maxPx = qMin(m_req.scaleFactor * longSide, PdfRenderer::kThumbMaxPx);
        }
        m_renderScale = maxPx / qMax(longSide, 1.0);
        m_bmpW = qMax(1, static_cast<int>(w * m_renderScale));
        m_bmpH = qMax(1, static_cast<int>(h * m_renderScale));

        m_image = QImage(m_bmpW, m_bmpH, QImage::Format_ARGB32);
        m_image.fill(Qt::white);  // bb-ok: mau du lieu/overlay/test
        m_bmp = FPDFBitmap_CreateEx(m_bmpW, m_bmpH, FPDFBitmap_BGRA,
                                     m_image.bits(), m_image.bytesPerLine());

        ProgressivePauseCtx pctx;
        pctx.urgentShares = laTrangHienThi ? 1 : 0;
        // 🔴 TR-RC3 (mục 6.5): LÁT START CHỈ 1 ms.
        // Đo được `[lockhold] ms= 8281 at ProgressiveRenderTask::Start` (và 5833,
        // 5102): lát Start là lát DUY NHẤT mà PDFium còn tự do chạy trọn một
        // khối lượng lớn (parse nội dung + object đầu) trước khi trả về
        // TOBECONTINUED. Hạ ngân sách lát Start xuống 1 ms ⇒ PDFium dừng ở ranh
        // giới object ĐẦU TIÊN rồi trả khoá; phần còn lại do vòng Continue
        // (50 ms/lát, nhả khoá giữa các lát) làm tiếp. Không đổi kết quả vẽ.
        pctx.sliceMs = 1;
        pctx.timer.start();
        IFSDK_PAUSE pause;
        pause.version = 1;
        pause.NeedToPauseNow = ProgressiveNeedToPauseNow;
        pause.user = &pctx;

        PdfRenderer::s_renderCount.fetch_add(1);
        // [objprobe] DIAG (TORREADER_OBJPROBE=1): liet ke object trang, log 3 anh co pixel lon nhat + so loai.
        if (qEnvironmentVariableIntValue("TORREADER_OBJPROBE") > 0 && m_fpdfPage) {
            QElapsedTimer ot; ot.start();
            const int n = FPDFPage_CountObjects(m_fpdfPage);
            int cnt[8] = {0};
            struct Big { qint64 px; int idx; int w; int h; int filt; };
            Big top[3] = {{0,-1,0,0,0},{0,-1,0,0,0},{0,-1,0,0,0}};
            long segTotal = 0, clipSegTotal = 0; int segMax = 0, clipN = 0, clipSegMax = 0;
            for (int k = 0; k < n; ++k) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(m_fpdfPage, k);
                const int t = FPDFPageObj_GetType(o);
                if (t >= 0 && t < 8) ++cnt[t];
                if (t == FPDF_PAGEOBJ_PATH) {
                    const int segs = FPDFPath_CountSegments(o);
                    segTotal += segs; if (segs > segMax) segMax = segs;
                    if (FPDF_CLIPPATH cp = FPDFPageObj_GetClipPath(o)) {
                        ++clipN;
                        const int np = FPDFClipPath_CountPaths(cp);
                        for (int c = 0; c < np; ++c) {
                            const int ns = FPDFClipPath_CountPathSegments(cp, c);
                            clipSegTotal += ns; if (ns > clipSegMax) clipSegMax = ns;
                        }
                    }
                }
                if (t == FPDF_PAGEOBJ_IMAGE) {
                    unsigned int w = 0, h = 0;
                    FPDFImageObj_GetImagePixelSize(o, &w, &h);
                    const qint64 px = qint64(w) * h;
                    for (int q = 0; q < 3; ++q)
                        if (px > top[q].px) { for (int r = 2; r > q; --r) top[r] = top[r-1];
                                              top[q] = {px, k, int(w), int(h), 0}; break; }
                }
            }
            qDebug().noquote() << "[objprobe] page=" << m_req.pageIndex << "n=" << n << "ms=" << ot.elapsed()
                               << "path=" << cnt[FPDF_PAGEOBJ_PATH] << "text=" << cnt[FPDF_PAGEOBJ_TEXT]
                               << "img=" << cnt[FPDF_PAGEOBJ_IMAGE] << "shade=" << cnt[FPDF_PAGEOBJ_SHADING]
                               << "form=" << cnt[FPDF_PAGEOBJ_FORM]
                               << "segTotal=" << segTotal << "segMax=" << segMax << "clipped=" << clipN << "clipSeg=" << clipSegTotal << "clipSegMax=" << clipSegMax;
            for (int q = 0; q < 3; ++q)
                if (top[q].idx >= 0)
                    qDebug().noquote() << "[objprobe] bigimg idx=" << top[q].idx << "px=" << top[q].w << "x" << top[q].h;
        }
        { int rflags = FPDF_RENDER_LIMITEDIMAGECACHE;
          if (m_req.renderAnnotations) rflags |= FPDF_ANNOT;
          // [zoomms] CHAN DOAN (chi do, mac dinh tat): TR_DIAG_NOANNOT=1 bo FPDF_ANNOT de tach
           // thoi gian Start cua trang 1 do chu thich/form. Khong dung trong san pham.
           { static const bool diagNoAnnot = qEnvironmentVariableIsSet("TR_DIAG_NOANNOT");
             if (diagNoAnnot) rflags &= ~FPDF_ANNOT; }
        // 0928 LƯỢT 26 (VIỆC 1): xem nhanh pool=1 ở tren — cung khuon, 1 dong/luot.
        qDebug().noquote() << "[startargs] pool=0 page=" << m_req.pageIndex
                           << "bmp=" << m_bmpW << "x" << m_bmpH << "scale=" << m_renderScale
                           << "rot=0 l=0 t=0 flags=" << rflags
                           << "annot=" << m_req.renderAnnotations
                           << "hideOwn=" << m_req.hideOwnAnnots
                           << "fullQ=" << m_req.fullQuality << "zoomSc=" << m_req.useZoomScale
                           << "nObj=" << m_renderer->pageObjectCount(m_req.pageIndex);
        m_renderStatus = FPDF_RenderPageBitmap_Start(m_bmp, m_fpdfPage, 0, 0,
                                                       m_bmpW, m_bmpH, 0,
                                                        rflags,
                                                        &pause); }
        startStatus = m_renderStatus;
        // [zoomms] DO: Start tra ve sau bao lau (page-cache path). Rat lau = trong MOT object khong co diem dung.
        qDebug().noquote() << "[prog] start ret page=" << m_req.pageIndex << "status=" << m_renderStatus
                           << "ms=" << pctx.timer.elapsed();
        emit startMs(m_req.pageIndex, int(pctx.timer.elapsed()));
        if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE)
            PdfCloseTrace::renderOpen(m_pdfDoc ? m_pdfDoc->raw() : nullptr, m_fpdfPage,
                                     "ProgressiveRenderTask::run[PageCache]");
        // Mutex unlocked here
    }

    // Emit first partial after Start regardless of status
    if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE) {
        QImage partial = m_image.copy();
        m_renderer->noteFirstFrame();
        emit pagePartial(m_req.pageIndex, scaleFactor(), partial);
        qDebug() << "[perf] slice ms=" << renderTimer.elapsed() << "page=" << m_req.pageIndex;
    }

    // ── Step 2: Continue loop ──────────────────────────────────────────────────
    m_lastEmitTimer.start();
    // 0928 LƯỢT 26 (VIỆC 1): dem lat + kiem cho [latcpu] nhanh — nhu nhanh pool.
    int latIdx2 = 0; long long kiemCum2 = 0;
    bool docClosing = false;
    while (m_renderStatus == FPDF_RENDER_TOBECONTINUED) {
        // Check generation before each slice — cancel if stale
        if (m_genRef->loadRelaxed() != m_req.generation) {
            qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchMid progressive";
            break;
        }
        // UX_THAT 6.3: nhu nhanh pool — doc dang dong thi bo, UI khong phai cho het trang.
        if (m_pdfDoc && m_task.cancelled()) {
            docClosing = true;
            qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=docClosing progressive";
            break;
        }
        // 🔴 LƯỢT 33b (J): tab NỀN dừng ở ranh giới lát (xem nhanh pool ben tren).
        if (m_pdfDoc) {
            const FPDF_DOCUMENT a = PageCache::activeDoc();
            if (a && m_pdfDoc->raw() != a) {
                qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=tab-nen-mid";
                break;
            }
        }

        ProgressivePauseCtx pctx;
        pctx.urgentShares = laTrangHienThi ? 1 : 0;
        {
            TimedMutexLocker lockCont(s_pdfiumMutex, "ProgressiveRenderTask::Continue");
            // Kiem the he DUOI KHOA, TRUOC khi tiep tuc lat ve: co luot sua chu thich
            // xen giua hai lat => KHONG Continue tren trang da bi sua (nguon crash
            // 0x80000003 ngay 01/09) — huy luot ve, luot moi da duoc ben sua dat.
            if (PageCache::annotGeneration(annotDoc, m_req.pageIndex) != annotGen0) {
                annotStale = true;
                qDebug().noquote() << "[perf] drop page=" << m_req.pageIndex
                                   << "reason=annotGenMid — huy luot ve, khong ve tiep tren trang da sua";
                break;
            }
            pctx.timer.start();
            IFSDK_PAUSE pause;
            pause.version = 1;
            pause.NeedToPauseNow = ProgressiveNeedToPauseNow;
            pause.user = &pctx;

            m_renderStatus = FPDF_RenderPage_Continue(m_fpdfPage, &pause);
            // Mutex unlocked here — other threads can use PDFium between slices
            if (pctx.timer.elapsed() > 200)
                qDebug().noquote() << "[prog] lat dai page=" << m_req.pageIndex << "ms=" << pctx.timer.elapsed()
                                   << "status=" << m_renderStatus << "checks=" << pctx.checks;
        }
        cpuAcc.snap();
        ++latIdx2; kiemCum2 += pctx.checks;

        // Emit partial after Continue (throttled to 200ms)
        if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE) {
            if (m_renderStatus == FPDF_RENDER_DONE || m_lastEmitTimer.elapsed() >= 200) {
                QImage partial = m_image.copy();
                m_renderer->noteFirstFrame();
                emit pagePartial(m_req.pageIndex, scaleFactor(), partial);
                if (m_renderStatus == FPDF_RENDER_TOBECONTINUED)
                    m_lastEmitTimer.restart();
                qDebug() << "[perf] slice ms=" << renderTimer.elapsed() << "page=" << m_req.pageIndex;
            }
        }
    }

    // 🔴 GO BO 2026-09-01: da thu ve lop form (FPDF_FFLDraw) ngay tai day de tra lai nen cho
    // comment. HONG NANG: goi PDFium khi luot render tien-dan CHUA DONG va KHONG giu khoa chung
    // ⇒ pha luon anh dang ve (owner: "re-render duoc vai net, con lai trang tron", va trang moi
    //   tao khong bao gio hien). Neu lam lai: phai ve form SAU khi FPDF_RenderPage_Close va
    //   PHAI nam trong TimedMutexLocker, hoac ve o mot luot rieng.
    // ── Step 3: Close / finalise ──────────────────────────────────────────────
    bool cancelled = (m_genRef->loadRelaxed() != m_req.generation) || annotStale || docClosing;

    // Emit one final partial if Done
    if (m_renderStatus == FPDF_RENDER_DONE && !cancelled) {
        QImage finalPartial = m_image.copy();
        m_renderer->noteFirstFrame();
        emit pagePartial(m_req.pageIndex, scaleFactor(), finalPartial);
    }

    {
        TimedMutexLocker lockClose(s_pdfiumMutex, "ProgressiveRenderTask::Close");
        if (startStatus == FPDF_RENDER_TOBECONTINUED || startStatus == FPDF_RENDER_DONE) {
            PdfCloseTrace::renderClose(m_pdfDoc ? m_pdfDoc->raw() : nullptr, m_fpdfPage,
                                       "ProgressiveRenderTask::run[PageCache]");
            FPDF_RenderPage_Close(m_fpdfPage);
            if (m_renderStatus == FPDF_RENDER_DONE)
                drawFormWidgets(m_content?m_content->document():m_pdfDoc ? m_pdfDoc->raw() : nullptr, m_fpdfPage, m_bmp,
                                m_bmpW, m_bmpH, m_req.renderAnnotations, m_content?0:m_req.pageIndex);
        }
        if (m_bmp) { FPDFBitmap_Destroy(m_bmp); m_bmp = nullptr; }

        _ahGuard.reset();  // unhide our annots before closing page

        int objCount = 0;
        if (m_fpdfPage) {
            objCount = FPDFPage_CountObjects(m_fpdfPage);
            emit pageObjectCount(m_req.pageIndex, objCount);
        }
        // R1: cap doi acquirePage() — moi duong thoat sau acquire deu qua block nay
        // (ke ca genMismatchMid -> break). Tra borrow khi xong (con giu s_pdfiumMutex).
        if(!m_content)m_renderer->releasePage(m_req.pageIndex);
    }

    cpuAcc.snap();
    qDebug().noquote() << "[latcpu] page=" << m_req.pageIndex
                       << "wall=" << renderTimer.elapsed() << "cpu=" << cpuAcc.cpuMs
                       << "lat=" << latIdx2 << "kiem=" << kiemCum2
                       << "prio=" << ThreadCpuAcc::prio() << "pool=0";
    if (cancelled) {
        qDebug() << "[perf] drop page=" << m_req.pageIndex << "reason=genMismatchPost progressive";
        emit finished(m_req.pageIndex, QImage());
        return;
    }

    // 🔴🔴 SUA 2026-08-31 — GOC CUA "trang quai vat luot qua chi thay may net".
    // Vong lap tren THOAT SOM khi the he doi (genMismatchMid) — luc do m_renderStatus van la
    // TOBECONTINUED, KHONG phai FAILED. Ban cu chi chan FAILED nen anh VE DO roi thang xuong
    // `emit finished(m_image)` va duoc doi xu nhu ANH DAY DU: hien len man hinh VA ghi vao
    // bo dem CA bo nho LAN dia. Chot bo dem chi do CANH DAI nen anh thieu net van lot.
    // ⇒ Mot trang bi cat giua chung la HONG VINH VIEN tren dia; lan sau mo lai van thieu net.
    // Khung ten nam o goc, thuoc phan ve SAU CUNG, nen la thu mat dau tien — dung trieu chung.
    // Owner chot: "trang luot qua phai TRON VEN, du doi tuong, MO cung duoc".
    // ⇒ Chua ve xong thi coi nhu KHONG CO ANH: tra rong, de duong ve tut xuong thumbnail
    // (day du, mo) va de co che dat lai lenh render chay.
    if (m_renderStatus != FPDF_RENDER_DONE && !allowPartialEnv()) {
        qDebug() << "[perf] render CHUA XONG page=" << m_req.pageIndex
         << "status=" << m_renderStatus
         << "— vut anh ve do, KHONG ghi bo dem";
        emit finished(m_req.pageIndex, QImage());
        return;
    }

    qDebug() << "[perf] render done page=" << m_req.pageIndex
             << "ms=" << renderTimer.elapsed()
             << "thread=" << QThread::currentThreadId();
    if (m_req.pageIndex == 0) trstartup::mark("page-zero-render-finished");
    emit finished(m_req.pageIndex, std::move(m_image));
}

// ── RegionRenderTask ──────────────────────────────────────────────────────────

RegionRenderTask::RegionRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc,
                                   int pageIndex, double scale, QRect regionPx,
                                   QObject* receiver,
                                   std::shared_ptr<QAtomicInt> genRef,
                                   bool renderAnnotations,
                                   bool hideOwnAnnots)
    : m_renderer(renderer), m_pdfDoc(pdfDoc)
    , m_pageIndex(pageIndex), m_scale(scale), m_regionPx(regionPx)
    , m_genRef(std::move(genRef))
    , m_content(renderer->pageContent(pageIndex))
    , m_reqGen(m_genRef ? m_genRef->loadRelaxed() : 0)
    , m_renderAnnotations(renderAnnotations)
    , m_hideOwnAnnots(hideOwnAnnots)
    // 🔴 0928 LƯỢT 22: token lúc SPAWN (xem PageRenderTask).
    , m_task(m_pdfDoc ? m_pdfDoc->raw() : nullptr, "RegionRenderTask")
{
    setAutoDelete(true);
    connect(this, &RegionRenderTask::finished, receiver,
            [](int, double, QRect, QImage){}, Qt::QueuedConnection);
}

// ── DB-ZOOMNET: moi trang CHI MOT luot ve vung (FPDF_RenderPageBitmap_Start..Close) tai mot thoi diem ──
// Cac RegionRenderTask dung chung FPDF_PAGE cua PageCache; PDFium chi giu MOT render-context tren moi
// FPDF_PAGE ⇒ luot sau Start de len ngu canh cua luot truoc, roi Close cua luot truoc xoa ngu canh cua luot
// sau ⇒ FPDF_RenderPage_Continue tra FAILED ("region render FAILED"), mat vung net ~1-2 s. Do duoc tren T4 khi
// "loi giua" bi "ca vung" huy nhung chua kip Close. Chua den luot thi cho (huy thi bo), khong giu s_pdfiumMutex.
void RegionRenderTask::run() {
    // 0928 LƯỢT 14: xem PageRenderTask::run(). LƯỢT 22: m_task (ctor đăng ký).
    if (!m_genRef || m_genRef->loadRelaxed() != m_reqGen) {
        emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return;
    }

    // 1027 (muc 1.6): tai lieu lon dang cho khung dau — vung net DUNG SAU trang chinh (nap trang quai vat
    // 3–6 s giu khoa; vung net chay truoc se day anh dau tien lui them mot lan nap).
    // L4: tran toi da 50 lat (1 s) thay vi 1250 (25 s) de tranh treo vung net khi da doi zoom / doi che do.
    for (int w = 0; w < 50 && m_renderer->bigDocAwaitingFirstFrame()
                    && m_genRef->loadRelaxed() == m_reqGen; ++w)
        QThread::msleep(20);
    // 🔴 TR-RC3 (mục 6.5): TRANG ĐANG CHỜ ẢNH CHÍNH THÌ VÙNG NÉT NHƯỜNG.
    // Đo được (Riverside, `[lockhold] ms= 5185 at RegionRenderTask::Start`): vùng nét
    // và lượt vẽ CẢ TRANG cùng parse một trang (mỗi lượt đều parse toàn bộ nội dung,
    // PDFium không có API vẽ riêng một vùng) — lượt vùng nét còn bị UI bỏ ngay sau đó
    // (`[region] TRA VE RONG` → `cont SKIP reason=nullImage`). Hai lượt parse trùng
    // nhau, mỗi lượt giữ khoá PDFium toàn cục vài giây. Nay: nếu chính trang này đang
    // là trang chờ ảnh chính (ContinuousView đặt g_pdfiumUrgentPage + hạn), vùng nét
    // chờ tối đa 1 s rồi mới chạy — ảnh chính về là vùng nét thành thừa và tự huỷ.
    // CEO 25/12 19h28 (1): vòng ngủ CHỈ giữ cho trang đã BIẾT là quái vật (≥ 300 nghìn vật).
    // Trang chưa biết số vật (0) không ngủ: vùng nét đang nhìn chạy ngay, ảnh cả trang đứng sau.
    for (int w = 0; w < 50 && m_genRef->loadRelaxed() == m_reqGen; ++w) {
        if (m_renderer->pageObjectCount(m_pageIndex) < 300000) break;
        if (g_pdfiumUrgentPage().load(std::memory_order_acquire) != m_pageIndex) break;
        if (QDateTime::currentMSecsSinceEpoch() > g_pdfiumUrgentPageDeadline().load(std::memory_order_acquire)) break;
        QThread::msleep(20);
    }
    if (m_genRef->loadRelaxed() != m_reqGen) { emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return; }

    PdfPageRenderGuard _pageGuard(m_content?static_cast<const void*>(m_content.get()):m_pdfDoc ? static_cast<const void*>(m_pdfDoc->raw()) : nullptr,
                                  m_pageIndex, [this] { return !m_genRef || m_genRef->loadRelaxed() != m_reqGen; });
    if (!_pageGuard.held) { emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return; }

    qint64 maxLockWaitMs = 0;   // DE 24/12 22h10 muc 3: cho khoa PDFium lon nhat cua luot ve vung nay
    struct LockWaitLog { qint64& v; int page; ~LockWaitLog() { qInfo().noquote() << "[perf] region lock-wait max ms=" << v << "page=" << page; } } lockWaitLog{maxLockWaitMs, m_pageIndex};

    int rw = m_regionPx.width();
    int rh = m_regionPx.height();
    constexpr qint64 kMaxArea = 16LL * 1024 * 1024;
    if (static_cast<qint64>(rw) * rh > kMaxArea) {
        emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return;
    }

    for (int attempt = 0; ; ++attempt) {
        bool opened = false;
        int fullWi = 1, fullHi = 1;   // kich thuoc ca trang (px) cho FFLDraw
        // ── Step 1a: NẠP TRANG — vùng khoá RIÊNG ─────────────────────────────────
        // 🔴 TR-RC3 (mục 6.5): tách khỏi Step 1b. Bản cũ gộp "FPDF_LoadPage + tạo
        // bitmap + FPDF_RenderPageBitmap_Start" trong MỘT vùng khoá ⇒ đo được
        // `[lockhold] ms= 13695 at RegionRenderTask::Start` (RC2, 05:34:18) trong
        // khi riêng FPDF_LoadPage trang quái vật đã 5–14 s (không cắt được — một
        // lời gọi PDFium nguyên tử). Tách ra thì: (i) mỗi vùng khoá chỉ còn một
        // loại việc, (ii) log [lat] LOADPAGE nói rõ phần nào dài, (iii) giữa hai
        // vùng có khe nhả khoá cho luồng khác chen vào.
        {
            TimedMutexLocker lock(s_pdfiumMutex, "RegionRenderTask::LoadPage");
            maxLockWaitMs = qMax(maxLockWaitMs, lock.waitedMs());
            if (m_genRef->loadRelaxed() != m_reqGen) {
                emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return;
            }
            QElapsedTimer lpT; lpT.start();
            m_fpdfPage = m_content?m_content->page():m_renderer->acquirePage(m_pageIndex);
            const qint64 lpMs = lpT.elapsed();
            if (lpMs >= 300)
                qDebug().noquote() << "[lat] LOADPAGE region page=" << m_pageIndex << "ms=" << lpMs;
        }
        if (!m_fpdfPage) {
            emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return;
        }

        // ── Step 1b: START — vùng khoá riêng (bitmap + FPDF_RenderPageBitmap_Start) ──
        {
            TimedMutexLocker lock(s_pdfiumMutex, "RegionRenderTask::Start");
            maxLockWaitMs = qMax(maxLockWaitMs, lock.waitedMs());
            if (m_genRef->loadRelaxed() != m_reqGen) {
                // Trả borrow trước khi bỏ lượt (R1: cấp đôi acquire/release).
                if(!m_content)m_renderer->releasePage(m_pageIndex);
                m_fpdfPage = nullptr;
                emit finished(m_pageIndex, m_scale, m_regionPx, QImage()); return;
            }

            OwnAnnotHideGuard _ah(m_fpdfPage, m_hideOwnAnnots, true);

            double wPt = FPDF_GetPageWidth(m_fpdfPage);
            double hPt = FPDF_GetPageHeight(m_fpdfPage);
            double fullW = qMax(1.0, wPt * m_scale);
            double fullH = qMax(1.0, hPt * m_scale);
            fullWi = static_cast<int>(fullW); fullHi = static_cast<int>(fullH);
            m_bmpW = rw;
            m_bmpH = rh;

            m_image = QImage(m_bmpW, m_bmpH, QImage::Format_ARGB32);
            m_image.fill(Qt::white);  // bb-ok: mau du lieu/overlay/test
            m_bmp = FPDFBitmap_CreateEx(m_bmpW, m_bmpH, FPDFBitmap_BGRA,
                                         m_image.bits(), m_image.bytesPerLine());

            ProgressivePauseCtx pctx;
            // 🔴 TR-RC3 (mục 6.5): LÁT START CHỈ 1 ms.
            // Đo được `[lockhold] ms= 8281 at ProgressiveRenderTask::Start` (và 5833,
            // 5102): lát Start là lát DUY NHẤT mà PDFium còn tự do chạy trọn một
            // khối lượng lớn (parse nội dung + object đầu) trước khi trả về
            // TOBECONTINUED. Hạ ngân sách lát Start xuống 1 ms ⇒ PDFium dừng ở ranh
            // giới object ĐẦU TIÊN rồi trả khoá; phần còn lại do vòng Continue
            // (50 ms/lát, nhả khoá giữa các lát) làm tiếp. Không đổi kết quả vẽ.
            pctx.sliceMs = 1;
            pctx.timer.start();
            IFSDK_PAUSE pause;
            pause.version = 1;
            pause.NeedToPauseNow = RegionNeedToPauseNow;
            pause.user = &pctx;

            PdfRenderer::s_renderCount.fetch_add(1);
            { int rflags = FPDF_RENDER_LIMITEDIMAGECACHE;
              if (m_renderAnnotations) rflags |= FPDF_ANNOT;
              m_renderStatus = FPDF_RenderPageBitmap_Start(m_bmp, m_fpdfPage,
                                                            -m_regionPx.x(), -m_regionPx.y(),
                                                            static_cast<int>(fullW),
                                                            static_cast<int>(fullH),
                                                            0, rflags, &pause); }
            if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE) opened = true;
            if (opened)
                PdfCloseTrace::renderOpen(m_pdfDoc ? m_pdfDoc->raw() : nullptr, m_fpdfPage,
                                         "RegionRenderTask::run[PageCache]");
            // Mutex unlocked here — other threads can use PDFium between slices
        }

        // ── Step 2: Continue loop — lock per slice, unlock between ──────────────────
        bool abortedForEdit = false;   // DE 24/12 21h50 muc 3
        while (m_renderStatus == FPDF_RENDER_TOBECONTINUED) {
            if (m_genRef->loadRelaxed() != m_reqGen) {
                qDebug() << "[perf] region HUY giua chung page=" << m_pageIndex;
                break;
            }
            // DE 24/12 21h50 muc 3: Edit dang cho khoa ⇒ huy luot ve vung nay (nha khoa, anh do vo ich).
            if (editPendingNow()) {
                qDebug() << "[perf] region HUY vi Edit cho khoa page=" << m_pageIndex;
                abortedForEdit = true;
                break;
            }

            {
                TimedMutexLocker lock(s_pdfiumMutex, "RegionRenderTask::Continue");
                maxLockWaitMs = qMax(maxLockWaitMs, lock.waitedMs());
                // Cancellation may arrive while waiting for another PDFium
                // operation. Do not start another render slice after that wait.
                if (m_genRef->loadRelaxed() != m_reqGen) break;
                ProgressivePauseCtx pctx;
                pctx.timer.start();
                IFSDK_PAUSE pause;
                pause.version = 1;
                pause.NeedToPauseNow = RegionNeedToPauseNow;
                pause.user = &pctx;

                m_renderStatus = FPDF_RenderPage_Continue(m_fpdfPage, &pause);
                // Mutex unlocked here — other threads can use PDFium between slices
            }
        }

        // ── Step 3: Close — lock, cleanup resources ─────────────────────────────────
        {
            TimedMutexLocker lock(s_pdfiumMutex, "RegionRenderTask::Close");
            maxLockWaitMs = qMax(maxLockWaitMs, lock.waitedMs());
            if (m_renderStatus == FPDF_RENDER_TOBECONTINUED || m_renderStatus == FPDF_RENDER_DONE || (m_renderStatus == FPDF_RENDER_FAILED && opened)) {
                PdfCloseTrace::renderClose(m_pdfDoc ? m_pdfDoc->raw() : nullptr, m_fpdfPage,
                                           "RegionRenderTask::run[PageCache]");
                FPDF_RenderPage_Close(m_fpdfPage);
                if (m_renderStatus == FPDF_RENDER_DONE)
                    drawFormWidgets(m_content?m_content->document():m_pdfDoc ? m_pdfDoc->raw() : nullptr, m_fpdfPage, m_bmp,
                                    fullWi, fullHi,
                                    m_renderAnnotations, m_content?0:m_pageIndex, -m_regionPx.x(), -m_regionPx.y());
            }
            if (m_bmp) { FPDFBitmap_Destroy(m_bmp); m_bmp = nullptr; }
            // R1: cap doi acquirePage() — moi duong thoat sau acquire deu qua block nay.
            if(!m_content)m_renderer->releasePage(m_pageIndex);
        }

        if (abortedForEdit) {
            // DE 24/12 21h50 muc 3: anh dang ve da bi cat ⇒ khong phat ra nhu anh hop le.
            emit finished(m_pageIndex, m_scale, m_regionPx, QImage());
            return;
        }

        if (m_renderStatus == FPDF_RENDER_FAILED) {
            qDebug() << "[perf] region render FAILED page=" << m_pageIndex << "lan=" << attempt;
            // DB-ZOOMNET: thu lai NGAY trong luot nay (do T4: 1 trong ~20 luot Continue tra FAILED khi vector build / luot khac
            // dung chung FPDF_PAGE) ⇒ truoc day mat vung net ~1,3 s (cho render ca trang 4000 px).
            if (attempt < 2 && m_genRef->loadRelaxed() == m_reqGen) { m_fpdfPage = nullptr; continue; }
            emit finished(m_pageIndex, m_scale, m_regionPx, QImage());
            return;
        }

        if (m_genRef->loadRelaxed() != m_reqGen) {
            qDebug() << "[perf] region HUY sau render page=" << m_pageIndex;
            emit finished(m_pageIndex, m_scale, m_regionPx, QImage());
            return;
        }

    break;   // het vong thu lai: da co anh (hoac da huy)
    }
    emit finished(m_pageIndex, m_scale, m_regionPx, std::move(m_image));
}

// ── TileBatchRenderTask ────────────────────────────────────────────────────────

TileBatchRenderTask::TileBatchRenderTask(PdfRenderer* renderer, PdfDocument* pdfDoc,
                                         int pageIndex, double scale,
                                         QVector<QPoint> tiles,
                                         QObject* receiver,
                                         std::shared_ptr<QAtomicInt> genRef,
                                         bool renderAnnotations,
                                         bool hideOwnAnnots)
    : m_renderer(renderer), m_pdfDoc(pdfDoc)
    , m_pageIndex(pageIndex), m_scale(scale)
    , m_tiles(std::move(tiles))
    , m_genRef(std::move(genRef))
    , m_content(renderer->pageContent(pageIndex))
    , m_reqGen(m_genRef ? m_genRef->loadRelaxed() : 0)
    , m_renderAnnotations(renderAnnotations)
    , m_hideOwnAnnots(hideOwnAnnots)
{
    setAutoDelete(true);
    connect(this, &TileBatchRenderTask::tileDone, receiver,
            [](int, double, int, int, QImage){}, Qt::QueuedConnection);
}

void TileBatchRenderTask::run() {
    PdfPageRenderGuard pageGuard(m_content?static_cast<const void*>(m_content.get()):m_pdfDoc?static_cast<const void*>(m_pdfDoc->raw()):nullptr,
        m_pageIndex,[this]{return !m_genRef || m_genRef->loadRelaxed()!=m_reqGen;});
    if(!pageGuard.held){emit tileDone(m_pageIndex,m_scale,0,0,QImage());return;}
    if (!m_genRef || m_genRef->loadRelaxed() != m_reqGen) {
        emit tileDone(m_pageIndex, m_scale, 0, 0, QImage()); return;
    }
    if (m_tiles.isEmpty()) {
        emit tileDone(m_pageIndex, m_scale, 0, 0, QImage()); return;
    }

    {
        TimedMutexLocker lock(s_pdfiumMutex, "TileBatchRenderTask::run");
        if (m_genRef->loadRelaxed() != m_reqGen) {
            emit tileDone(m_pageIndex, m_scale, 0, 0, QImage()); return;
        }

        FPDF_PAGE page = m_content?m_content->page():m_renderer->acquirePage(m_pageIndex);
        if (!page) {
            emit tileDone(m_pageIndex, m_scale, 0, 0, QImage()); return;
        }

        OwnAnnotHideGuard _ah(page, m_hideOwnAnnots, true);

        double wPt = FPDF_GetPageWidth(page);
        double hPt = FPDF_GetPageHeight(page);
        if (m_pdfDoc) m_pdfDoc->updatePageSize(m_pageIndex, wPt, hPt);
        if (m_pdfDoc) m_pdfDoc->updatePageBoxOrigin(m_pageIndex, pdfBoxOrigin(page));

        int fullW = qMax(1, static_cast<int>(wPt * m_scale));
        int fullH = qMax(1, static_cast<int>(hPt * m_scale));

        // 🔴 0927 LƯỢT 2: `ffi` TRƯỚC khai báo TRONG khoi `if (hasForms)` nên nó chết
        // ở dấu `}` bên dưới, TRƯỚC khi FPDF_FFLDraw dùng nó ở vòng for và trước
        // FPDFDOC_ExitFormFillEnvironment — trái hợp đồng "formInfo must remain
        // valid until the FPDF_FORMHANDLE is closed" (fpdf_formfill.h). Nay dung
        // FormEnv (RAII, `ffi` o HAM) ⇒ còn sống tới hết handle + luôn OnBeforeClosePage.
        // UX35-vang 01/11: env DAI HAN tu formEnvFor — EXIT chi khi dong tai lieu;
        // chi cap doi OnAfterLoad/OnBeforeClose quanh vong ve tile.
        FPDF_DOCUMENT _fd = m_content?m_content->document():m_pdfDoc ? m_pdfDoc->raw() : nullptr;
        FormEnv* _form = _fd ? formEnvFor(_fd) : nullptr;
        if (_form) _form->pageBegin(page);

        for (const QPoint& tile : m_tiles) {
            if (m_genRef->loadRelaxed() != m_reqGen) {
                if (_form) _form->pageEnd();
                // R1: cap doi acquirePage() — huy giua chung van phai tra borrow.
                if(!m_content)m_renderer->releasePage(m_pageIndex);
                return;
            }

            int col = tile.x();
            int row = tile.y();
            int rw = kTileSize;
            int rh = kTileSize;

            QImage image(rw, rh, QImage::Format_ARGB32);
            image.fill(Qt::white);  // bb-ok: mau du lieu/overlay/test
            FPDF_BITMAP bmp = FPDFBitmap_CreateEx(rw, rh, FPDFBitmap_BGRA,
                                                   image.bits(), image.bytesPerLine());
            PdfRenderer::s_renderCount.fetch_add(1);
            { int rflags = 0;
              if (m_renderAnnotations) rflags |= FPDF_ANNOT;
            FPDF_RenderPageBitmap(bmp, page,
                                  -col * kTileSize, -row * kTileSize,
                                  fullW, fullH, 0, rflags); }
            if (_form && _form->form) {
                FPDF_FFLDraw(_form->form, bmp, page,
                             -col * kTileSize, -row * kTileSize,
                             fullW, fullH, 0, FPDF_ANNOT);
            }
            FPDFBitmap_Destroy(bmp);

            emit tileDone(m_pageIndex, m_scale, col, row, std::move(image));
        }

        if (_form) _form->pageEnd();
        // R1: cap doi acquirePage() — tra borrow khi ve xong toan bo tile.
        if(!m_content)m_renderer->releasePage(m_pageIndex);
    }
}

// ── Page handle ────────────────────────────────────────────────────────────────

FPDF_PAGE PdfRenderer::acquirePage(int pageIndex) {
    if (!m_doc || !m_doc->raw()) return nullptr;
    // R1: moi truy cap FPDF_PAGE di qua PageCache — NGUON SU THAT DUY NHAT.
    // GIA DINH caller DA giu s_pdfiumMutex (dung nhu luat PageCache.h).
    return PageCache::acquire(m_doc->raw(), pageIndex);
}

void PdfRenderer::notePageObjectCount(int pageIndex, int count) {
    setPageObjectCount(pageIndex, count);
    if (tr::core::isHeavyPage(count)) {
        PageCache::markHeavy(m_doc ? m_doc->raw() : nullptr, pageIndex);   // DE 20/12 16h58: prefetch nen bo qua trang nang
        emit heavyPageDetected(pageIndex, count);
    }
}

void PdfRenderer::releasePage(int pageIndex) {
    // GIA DINH caller giu s_pdfiumMutex (nhu acquirePage). Cap doi bat buoc.
    if (m_doc) PageCache::release(m_doc->raw(), pageIndex);
}

// ── Heavy page detection ───────────────────────────────────────────────────────

qint64 PdfRenderer::globalCacheBytes() { return s_globalCacheBytes.load(); }

qint64 PdfRenderer::tabCacheBytes() const {
    qint64 t = 0;
    for (auto it = m_cache.constBegin(); it != m_cache.constEnd(); ++it)
        t += it.value().sizeInBytes();
    return t;
}

// 🔴 LƯỢT 30 (VIỆC 1 — DO, nghi phạm A): đếm slot pool ĐÃ TỪNG vẽ (mỗi cái giữ
// object cache của các trang nó vẽ cho tới khi doc đóng).
QString PdfRenderer::probePoolInfo() const {
    QMutexLocker lk(&m_handlePoolMutex);
    int nSlots = 0, ever = 0, idle = 0;
    long long renders = 0;
    for (const auto& s : m_handlePool) {
        if (!s.doc) continue;
        ++nSlots;
        if (s.everUsed) ++ever;
        if (!s.inUse)   ++idle;
        renders += s.renders;
    }
    return QStringLiteral("slots=%1 everUsed=%2 idle=%3 renders=%4")
        .arg(nSlots).arg(ever).arg(idle).arg(renders);
}

int PdfRenderer::probeIdlePoolCount() const {
    QMutexLocker lk(&m_handlePoolMutex);
    int idle = 0;
    for (const auto& s : m_handlePool)
        if (s.doc && !s.inUse) ++idle;
    return idle;
}

// Đóng MỘT doc pool RẢNH (không ai mượn) — cùng thứ tự/đếm như closeHandlePool.
// Caller đo commit truoc/sau de biet doc nay giu bao nhieu bo nho (nghi phạm A).
bool PdfRenderer::probeCloseOneIdlePoolDoc() {
    QMutexLocker lock(&m_handlePoolMutex);
    for (auto& slot : m_handlePool) {
        if (!slot.doc || slot.inUse) continue;
        PdfCloseTrace::docCloseBegin(slot.doc, "PdfRenderer::probeCloseOneIdlePoolDoc");
        {
            BoundedPdfiumLock plock(__FILE__, __LINE__);
            formEnvForgetDocument(slot.doc);   // UX35-vang: env dai han cua doc nay phai Exit truoc
            FPDF_CloseDocument(slot.doc); g_pdfiumPoolClose.fetchAndAddOrdered(1);
        }
        PdfCloseTrace::docCloseDone(slot.doc, "PdfRenderer::probeCloseOneIdlePoolDoc");
        slot.doc = nullptr;
        return true;
    }
    return false;
}

int PdfRenderer::contDpi() {
    static const int v = []{
        const int e = qEnvironmentVariableIntValue("TORREADER_CONT_DPI");
        return e > 0 ? e : 150;
    }();
    return v;
}

double PdfRenderer::contTargetLongPx(double longSidePt) {
    return qMax(1.0, longSidePt) / 72.0 * double(contDpi());
}

bool PdfRenderer::isHeavyPage(int pageIndex) {
    QMutexLocker lk(&m_pageObjectMx);
    auto it = m_pageObjectCount.constFind(pageIndex);
    if (it != m_pageObjectCount.constEnd())
        return it.value() > kHeavyObjectThreshold;
    // Not yet counted by background render — assume heavy (safe default:
    // full-page render at 4000px is fine, tiling a heavy page is not).
    return true;
}

// ── PdfRenderer ───────────────────────────────────────────────────────────────

PdfRenderer::PdfRenderer(QObject* parent)
    : QObject(parent)
    , m_generation(std::make_shared<QAtomicInt>(0))
    , m_regionGeneration(std::make_shared<QAtomicInt>(0))
    , m_tileGeneration(std::make_shared<QAtomicInt>(0))
    , m_fullRenderGen(std::make_shared<QAtomicInt>(0))
    , m_progressiveGen(std::make_shared<QAtomicInt>(0))
    , m_continuousGen(std::make_shared<QAtomicInt>(0))
{
    tr::core::registerFileHolder(this, [this](const QString& p) {
        if (m_hwProc && QFileInfo(m_hwPath) == QFileInfo(p)) heavyWorkerShutdown();
    });
    const int cpus = qMax(1, QThread::idealThreadCount());
    m_thumbPool.setMaxThreadCount(qMax(2, cpus / 2));
    m_thumbPool.setExpiryTimeout(-1);
    // DB-ZOOMNET: chua 1 nhan cho UI thread (4 luong render tren may 4 nhan lam paint dung 600+ ms).
    m_mainPool.setMaxThreadCount(qBound(2, cpus - 1, 4));
    m_mainPool.setExpiryTimeout(-1);
    // DB-ZOOMNET: luong dung hinh (pdfium) chay UU TIEN THAP hon luong giao dien. Do tren T4 4 nhan:
    // zoom gan ⇒ 3 luong render + vector + thumbnail xep day 4 nhan ⇒ paint cua UI bi doi 0,6-1,4 s
    // (treo, do bang SendMessageTimeout). Giao dien phai luon duoc chay truoc; render van dung het nhan
    // ranh khi UI nghi.
    // DB-ZOOMNET2: historic T4 A/B (db_150c192 x3) used Idle + 2 workers for UI headroom.
    if (cpus <= 4) m_mainPool.setMaxThreadCount(2);   // shortcut: nguong 4 nhan theo T4; may it nhan hon van 2, nhieu nhan giu cu
    // Global jobs include visible-page vectors and prefetch holding PDFium's
    // shared mutex. Idle can starve those owners under CPU load and stall raster
    // work behind them; Low still leaves the GUI at a higher priority.
    QThreadPool::globalInstance()->setThreadPriority(tr::core::workerPriority());   // CEO 30/12: xem WorkerPriority.h
    // DE 30/12 12h35 muc 4: khong dat luong ve ve Idle/Low. Thumb pool cung la luong ve.
    m_thumbPool.setThreadPriority(tr::core::workerPriority());
    // Raster admission at Idle can leave the first page ready but unscheduled
    // for seconds. Low preserves GUI headroom and the existing worker limits.
    m_mainPool.setThreadPriority(tr::core::workerPriority());
    auto* idle = &m_pageCacheIdle;
    idle->setSingleShot(true);
    // T8 (DE 18/12): trang CAD nang (FPDF_LoadPage 3-6 s) khong bi dong 250 ms sau moi lan ve. Con trong ngan sach
    // RAM thi cho 5 s; vuot ngan sach thi van don nhanh (250 ms).
    auto arm = [idle] {
        idle->setInterval(PageCache::totalBytes() > PageCache::kMaxBytes ? 250 : 5000);
        idle->start();
    };
    connect(this, &PdfRenderer::continuousPageReady, idle, arm);
    connect(this, &PdfRenderer::pageReady, idle, arm);
    connect(this, &PdfRenderer::regionReady, idle, arm);
    connect(idle, &QTimer::timeout, this, [this, arm] {
        if (isClosing() || !m_doc || !m_doc->isOpen()) return;
        // Keep retrying while thumbnail/vector tasks still borrow pages.
        if (trdoc::inflight(m_doc->raw()) || PageCache::totalBytes() > PageCache::kMaxBytes)
            arm();
        const auto doc = m_doc->raw();
        auto task = std::make_shared<trdoc::Task>(doc, "release rendered page cache");
        m_mainPool.start(QRunnable::create([this, doc, task] {
            if (task->cancelled()) return;
            // E6 (DE 16/12 muc 1): co lenh sua dang cho/chay => khong dong trang (trang hien thi se phai nap lai giua lenh).
            if (!editPendingNow()) {
                BoundedPdfiumLock lock(__FILE__, __LINE__);
                // Edits may arrive while this job waits for the engine lock.
                const auto dirty = annotDirtyPages();
                PageCache::trimIdlePages(doc, QSet<int>(dirty.cbegin(), dirty.cend()));
            }
#ifdef Q_OS_WIN
            _heapmin();
#elif defined(Q_OS_LINUX)
            malloc_trim(0);
#endif
        }));
    });
}

PdfRenderer::~PdfRenderer() {
    tr::core::unregisterFileHolder(this);
    // 🔴 0927 LƯỢT 8 — ĐÚNG THỨ TỰ, dùng chung với setDocument() và với
    // MainWindow::shutdownTab() (đóng tab / thoát app):
    //   ① HUỶ (bump generation) → task cắt ở slice kế tiếp
    //   ② CHỜ pool có hạn   → task trả FPDF_PAGE + trả pool handle
    //   ③ đóng doc của POOL → FPDF_CloseDocument ×12
    // Trước đây (lượt 2) là `m_generation += 999` rồi `waitForDone()` VÔ HẠN, và
    // `closeHandlePool()` chạy khi task còn sống (POOL-SKIP). `setDocument()` lại
    // `waitForDone()` vô hạn. Cả hai đều treo 14 s với trang CAD nặng.
    s_globalCacheBytes.fetch_sub(m_cacheBytes);
    m_cacheBytes = 0;
    // 🔴🔴 0929 LƯỢT 33h: phần nặng (①②③) đã chạy trên LUỒNG NỀN qua shutdownHeavy()
    // (closeJob ở MainWindow::onTabClose) ⇒ ở đây là no-op (guard). Nếu ~PdfRenderer
    // chạy trên UI (thoát app) thì shutdownHeavy() làm nốt tại đây — đúng luồng.
    heavyWorkerShutdown();
    shutdownHeavy();
    if (s_renderCount.load() > 0)
        qDebug() << "[Renderer] total FPDF_RenderPageBitmap calls:" << s_renderCount.load();
}

// 🔴🔴 0929 LƯỢT 33h (dump r33g, ACCESS VIOLATION đọc 0x8 ở setPageObjectCount):
// PdfRenderer là QObject affinity LUỒNG UI nhưng bị `delete` trên luồng nền (closeJob
// `delete t`). Trong lúc ~QObject chạy ở nền, ProgressiveRenderTask vẫn phát
// pageObjectCount ⇒ QMetaCallEvent được UI giao cho renderer đang chết ⇒ UAF.
// SỬA GỐC: nền chỉ làm phần nặng KHÔNG đụng máy móc QObject (huỷ + chờ pool + đóng
// 12 doc pool + orphan); renderer sau đó bị `delete` TRÊN UI. Hàm này chỉ chạm
// m_generation/m_pending*/m_mainPool/m_thumbPool/m_handlePool* — toàn atomic/mutex/
// QThreadPool, KHÔNG đụng event queue ⇒ an toàn khi gọi từ luồng nền. Idempotent.
void PdfRenderer::shutdownHeavy() {
    if (m_heavyShutdown) return;
    m_heavyShutdown = true;
    m_closing.store(true, std::memory_order_release);
    cancelPending();                            // ①
    if (!waitIdle(kPoolWaitMs)) {               // ②
        // Final ownership teardown must join BEFORE closing borrowed documents
        // or destroying renderer members. QThreadPool's member destructor would
        // otherwise join only after those resources have already been freed.
        // The close-tab path runs this on its background close job; waitIdle()
        // itself retains its bounded UI contract.
        PdfCloseTrace::note("WAIT-POOL-FINAL", QStringLiteral("join before renderer resources are released"));
        m_mainPool.waitForDone();
        m_thumbPool.waitForDone();
        PdfCloseTrace::note("WAIT-POOL-FINAL-DONE", QStringLiteral("main+thumb workers finished"));
    }
    closeHandlePool();                          // ③
    // Lưới an toàn: slot nào lúc `closeHandlePool` còn `inUse` thì handle được giữ ở
    // `m_orphanPoolDocs` (KHÔNG quăng bỏ như bản lượt 2 — bỏ rơi thì 12 doc sống mãi
    // trên buffer đã unmap). Các worker của renderer đã join ở trên; pool thumbnail
    // bên ngoài cũng được closeJob dừng trước khi gọi shutdownHeavy().
    if (!m_orphanPoolDocs.isEmpty()) {
        BoundedPdfiumLock plock(__FILE__, __LINE__);
        while (!m_orphanPoolDocs.isEmpty()) {
            FPDF_DOCUMENT d = m_orphanPoolDocs.takeFirst();
            PdfCloseTrace::docCloseBegin(d, "~PdfRenderer::orphanPool");
            formEnvForgetDocument(d);   // UX35-vang: env dai han cua doc nay phai Exit truoc
            FPDF_CloseDocument(d); g_pdfiumPoolClose.fetchAndAddOrdered(1);
            PdfCloseTrace::docCloseDone(d, "~PdfRenderer::orphanPool");
        }
    }
}

// 🔴🔴 0928 LƯỢT 22b (reviewer mục 2) — LUỒNG UI, trước `delete t` xuống nền.
// ~QObject xoá posted events của từng object nó huỷ — nhưng chỉ HỢP LỆ khi việc
// huỷ đó xảy ra trên luồng sở hữu queue (UI). ở nền thì nó sửa queue của UI trong
// lúc UI đang giao event ⇒ race/UAF. Nên dọn hết NGAY ĐÂY, trên UI:
//   ① cờ closing: các site spawn watcher/invokeMethod Queued dừng lại;
//   ② delete watcher con (UI thread — đúng chủ queue, ~QObject tự gỡ event của nó);
//   ③ removePostedEvents(this): QMetaCallEvent của invokeMethod Queued (1847/1871)
//      và các lambda queued còn nằm trong hàng đợi UI.
// Không chờ future writePage: huỷ watcher chỉ detach interface (Qt đảm bảo), task
// ghi đĩa tự xong rồi bỏ kết quả — không đụng renderer nữa sau ③.
void PdfRenderer::prepareForClose() {
    m_closing.store(true);
    qDeleteAll(findChildren<QFutureWatcherBase*>());
    QCoreApplication::removePostedEvents(this);
}

void PdfRenderer::setDocument(PdfDocument* doc) {
    cancelPending();
    // DE 21/12 (muc 1, sua): tep moi ⇒ thumbnail phai cho md5/tile-server truoc khi mo trang trong UI.
    // Dat ngay tai day (truoc khi pool thumbnail co the chay); warmPyramidAtOpen xoa co khi khong co tile-server.
    setPyramidPending(doc && doc->isOpen());
    waitIdle(kPoolWaitMs);
    closeHandlePool();
    if(m_doc!=doc){m_pageContents.clear();m_contentChangedPages.clear();m_contentRenderPages.clear();}
    m_doc = doc;
    {   // 1027: cong cho-khung-dau chi bat voi tai lieu lon
        qint64 bytes = 0;
        if (doc && !doc->filePath().isEmpty()) bytes = QFileInfo(doc->filePath()).size();
        m_openMs.store(QDateTime::currentMSecsSinceEpoch(), std::memory_order_relaxed);
        m_firstFrame.store(bytes < (12LL << 20), std::memory_order_release);
        PageCache::setBigOpenUntil(bytes < (12LL << 20) ? 0 : m_openMs.load(std::memory_order_relaxed) + 25000);
    }
    clearCache();
    { QMutexLocker lk(&m_pageObjectMx); m_pageObjectCount.clear(); }
    // DE 21/12 (muc YEU_CAU_ZOOM_COLD, TR_PRECOUNT=1, mac dinh TAT): dem object 3 trang dau bang TIEN
    // TRINH CON (--count-objects, PDFium rieng) ⇒ UI khong giu s_pdfiumMutex. Nen; bo neu tai lieu/generation doi.
    if (doc && qEnvironmentVariableIntValue("TR_PRECOUNT") > 0 && !doc->filePath().isEmpty()) {
        const QString pdf = doc->filePath();
        const QString exe = QCoreApplication::applicationFilePath();
        const int gen = m_generation->loadRelaxed();
        std::shared_ptr<QAtomicInt> genPtr = m_generation;
        (void)QtConcurrent::run([this, pdf, exe, gen, genPtr] {
            QElapsedTimer t; t.start();
            for (int i = 0; i < 3; ++i) {
                if (genPtr->loadRelaxed() != gen) return;
                // DE 20/12 16h45: tile-server dang song cho tep nay ⇒ khong dem song song (dang ky nguyen tu).
                if (!tr::core::PyramidTileClient::tryBeginCount(pdf)) {
                    qDebug() << "[precount] bo qua: tile-server dang chay cho tep nay";
                    return;
                }
                QProcess p;
                p.start(exe, {QStringLiteral("--count-objects"), pdf, QString::number(i)});
                const bool okRun = p.waitForFinished(120000) && p.exitCode() == 0;
                tr::core::PyramidTileClient::endCount(pdf);
                if (!okRun) continue;
                const QString out = QString::fromLocal8Bit(p.readAllStandardOutput()).trimmed();
                if (!out.startsWith(QLatin1String("OK "))) continue;
                const int cnt = out.mid(3).toInt();
                if (genPtr->loadRelaxed() == gen) notePageObjectCount(i, cnt);
            }
            qDebug() << "[precount] tien trinh con 3 trang ms=" << t.elapsed();
        });
    }
    m_pageAnnotRender.clear();
    m_pageAnnotOverlay.clear();
    // 🔴 LƯỢT 33e (muc 5 — freeze J 1766 ms): setDocument chay tren GUI KHONG con
    // dung handle pool nua — initHandlePool = 3 lan FPDF_LoadMemDocument xep hang
    // sau trang quai vat giu khoa ⇒ UI dong 1,7 s (do r33e: "bounded-gui blocked
    // at :1527" + freeze_max step=J=1766). Worker (borrowPoolHandle) tu dung lazy.
}

bool PdfRenderer::bigDocAwaitingFirstFrame() const {
    if (m_firstFrame.load(std::memory_order_acquire)) return false;
    return QDateTime::currentMSecsSinceEpoch() - m_openMs.load(std::memory_order_relaxed) < 25000;
}

void PdfRenderer::cancelPending() {
    m_generation->fetchAndAddOrdered(1);
    m_regionGeneration->fetchAndAddOrdered(1);
    // clear() can delete a queued region task without emitting finished().
    m_regionInFlightPage = -1;
    m_regionPendingPage = -1;
    m_fullRenderGen->fetchAndAddOrdered(1);
    m_progressiveGen->fetchAndAddOrdered(1);
    m_continuousGen->fetchAndAddOrdered(1);
    m_tileGeneration->fetchAndAddOrdered(1);
    m_pendingRequests.clear();
    m_pendingTiles.clear();
    m_thumbPool.clear();
    m_mainPool.clear();
    m_fullRenderRunning = false;
    // VIỆC 2: huy theo trang
    for (auto& kv : m_contPageGen) kv->fetchAndAddOrdered(1);
    m_contPageGen.clear();
    m_continuousQueue.clear();
}

void PdfRenderer::cancelContinuous() {
    // Huy SACH: bump het per-page gen + xoa hang doi. Dung cho zoom change.
    m_continuousQueue.clear();
    m_continuousGen->fetchAndAddOrdered(1);
    for (auto& kv : m_contPageGen) kv->fetchAndAddOrdered(1);
    m_contPageGen.clear();
}

// VIỆC 2 (SPEC_SMOOTH_123 31/08): huy dung MOT trang. Chi huy trang khong con
// nhin thay, tra khe ve. ContinuousView goi trong requestVisiblePages thay vi
// cancelContinuous() huy sach.
void PdfRenderer::cancelContinuousPage(int page) {
    // Bump per-page gen: in-flight task of this page drops at next slice.
    auto it = m_contPageGen.find(page);
    if (it != m_contPageGen.end()) it.value()->fetchAndAddOrdered(1);
    // Remove from queue.
    for (int i = m_continuousQueue.size() - 1; i >= 0; --i)
        if (m_continuousQueue[i].page == page)
            m_continuousQueue.removeAt(i);
}

bool PdfRenderer::isContinuousPageActive(int page) const {
    // Check if page is in queue or has a per-page gen entry (rendering or queued).
    if (m_contPageGen.contains(page)) return true;
    for (const auto& j : m_continuousQueue)
        if (j.page == page) return true;
    return false;
}

void PdfRenderer::cancelContinuousQueueOnly() {
    // Chi bo yeu cau CHUA chay. KHONG dung m_continuousGen => render dang chay van ve xong
    // va van phat continuousPageReady. Dung khi trang cu con nhin thay.
    m_continuousQueue.clear();
}

// R2 (SPEC_PERF_HEAVYPAGE): chi huy render full-quality dang chay. Lenh render do phan giai
// THAP (thumbnail / preload qua m_generation, continuous qua m_continuousGen) van chay binh
// thuong — day la cai "anh mo tam luc lat trang" phai giu.
void PdfRenderer::cancelFullQuality() {
    m_fullRenderGen->fetchAndAddOrdered(1);
    m_fullRenderRunning = false;
}

void PdfRenderer::setSuppressFullQuality(int pageIndex, bool suppress) {
    if (suppress) m_suppressedFullQuality.insert(pageIndex);
    else          m_suppressedFullQuality.remove(pageIndex);
}

// ── Handle Pool Management (VIỆC B) ───────────────────────────────────────────

void PdfRenderer::reloadHandlePool() {
    qDebug().noquote() << "[pool] nap lai ban sao tai lieu (sau khi sua chu thich)";
    closeHandlePool();
    // 🔴 LƯỢT 33e: KHONG init tai day — worker xin handle se tu dung (lazy),
    // GUI khong FPDF_LoadMemDocument ×3 nua (cùng nguyên nhân freeze J).
}

// 0928 LƯỢT 24 — A/B cho CEO: TORREADER_POOL_SIZE đọc MỘT lần lúc khởi động,
// kẹp 1..12.
// 🔴 LƯỢT 30 (VIỆC 2, theo SỐ): --ram-probe đo pool 12 vs 3 vs 1 chỉ khác nhau 8%
// commit (4 698 / 4 456 / 4 334 MB) vì KHOÁ CHUNG s_pdfiumMutex serialise mọi lượt vẽ
// ⇒ chỉ ~2 handle THỰC SỰ vẽ, 10 cái kia chỉ giữ xref. L24 đã đo "12 vs 3 cùng tốc độ".
// ⇒ Hạ mặc định 12 → 3: bớt ~9 FPDF_DOCUMENT vô dụng/tab, không chậm hơn.
static int poolSize() {
    static const int v = [] {
        bool ok = false;
        const int n = qEnvironmentVariableIntValue("TORREADER_POOL_SIZE", &ok);
        const int bound = ok ? qBound(1, n, 12) : 3;
        qDebug().noquote() << "[pool] size=" << bound << (ok ? "(env)" : "(mac dinh 3)");
        return bound;
    }();
    return v;
}

// 🔴🔴 TR-RC3 (mục 6.5) — BỂ HANDLE PHỤ: MẶC ĐỊNH TẮT.
// ĐO ĐƯỢC (cùng harness 4 lượt có kiểm soát, Riverside + 300 trang):
//   `[lockhold] ms= 9589 at PdfRenderer.cpp:1864`  ← FPDF_LoadMemDocument của pool
//   `[lockhold] ms= 5139 at PdfRenderer.cpp:1864`
//   `[lockwait] ms= 16438 at RegionRenderTask::LoadPage`  ← mọi luồng khác xếp sau
// Tức: MỖI lần mở tệp, ta mở thêm 3 FPDF_DOCUMENT trên cùng buffer mmap, mỗi cái
// phải parse lại toàn bộ xref/cây đối tượng — dưới ĐÚNG khoá PDFium toàn cục.
// Nhưng PDFium KHÔNG chạy song song được (xem PdfiumLock.h: ASan/TSan 0927 chứng
// minh không an toàn đa luồng kể cả khác FPDF_DOCUMENT) ⇒ handle phụ KHÔNG tăng
// thông lượng, chỉ nhân đôi chi phí parse và bộ nhớ. Ghi chú LƯỢT 30 trong chính
// file này đã đo "pool 12 vs 3 vs 1 chỉ khác 8% commit, cùng tốc độ".
// Vì vậy mặc định dùng ĐƯỜNG CŨ (PageCache/tài liệu chính) — chính là nhánh
// `--no-pool` đã có và đã chạy được; bật lại bằng TORREADER_POOL_ON=1 khi cần A/B.
static bool trUsePoolDocs() {
    static const bool on = [] {
        const bool force = !qEnvironmentVariableIsEmpty("TORREADER_POOL_ON");
        const bool off   = trNoPool();
        qDebug().noquote() << "[pool] be handle phu =" << ((force && !off) ? "BAT (env)" : "TAT (mac dinh TR-RC3)");
        return force && !off;
    }();
    return on;
}

void PdfRenderer::initHandlePool() {
    if (!m_doc || !m_doc->isOpen() || !m_doc->hasMmap()) {
        qDebug() << "[song song] pool SKIP — no mmap available";
        return;
    }
    QMutexLocker lock(&m_handlePoolMutex);
    // 🔴 LƯỢT 33e (lazy init): worker A vừa dựng pool + đang giữ handle ⇒ worker B
    // KHÔNG được clear() rồi dựng lại (hủy document A đang vẽ giữa chứng).
    if (!m_handlePool.empty()) return;
    m_handlePool.clear();

    // Mở poolSize() handle bổ sung từ cùng buffer memory-mapped
    for (int i = 0; i < poolSize(); ++i) {
        BoundedPdfiumLock plock(__FILE__, __LINE__);
        FPDF_DOCUMENT poolDoc = FPDF_LoadMemDocument(
            m_doc->mmapData(),
            static_cast<int>(m_doc->mmapSize()),
            m_doc->password()
        ); if (poolDoc) g_pdfiumPoolOpen.fetchAndAddOrdered(1);
        if (poolDoc) {
            PdfCloseTrace::docOpen(poolDoc, "PdfRenderer::initHandlePool");
            m_handlePool.push_back({poolDoc, false});
            qDebug() << "[song song] pool INIT slot=" << i;
        } else {
            qDebug() << "[song song] pool FAIL open slot=" << i;
        }
    }
}

void PdfRenderer::closeHandlePool() {
    QMutexLocker lock(&m_handlePoolMutex);
    int skipped = 0;
    for (auto& slot : m_handlePool) {
        if (!slot.doc) continue;
        if (slot.inUse) {
            // 0927: co nguoi VAN MUON handle nay. FPDF_CloseDocument luc nay se pha
            // trang no dang mo ⇒ CHECK 0x80000003 trong pdfium. Giu lai (ro doc do
            // bi "phinh" khi he ket thuc — an toan hon CHECK) va bao loi de biet
            // duong nao goi closeHandlePool() khi luong render con chay.
            PdfCloseTrace::note("POOL-SKIP",
                QStringLiteral("doc=%1 (dang muon — KHONG dong)").arg(reinterpret_cast<quintptr>(slot.doc), 0, 16));
            ++skipped;
            continue;
        }
        PdfCloseTrace::docCloseBegin(slot.doc, "PdfRenderer::closeHandlePool");
        {
            BoundedPdfiumLock plock(__FILE__, __LINE__);
            formEnvForgetDocument(slot.doc);   // UX35-vang: env dai han cua doc nay phai Exit truoc
            FPDF_CloseDocument(slot.doc); g_pdfiumPoolClose.fetchAndAddOrdered(1);
        }
        PdfCloseTrace::docCloseDone(slot.doc, "PdfRenderer::closeHandlePool");
        slot.doc = nullptr;
    }
    // 🔴 0927 LƯỢT 2: ban "POOL-SKIP" truoc day ROI handle (continue) roi `clear()`
    // ⇒ FPDF_DOCUMENT do bi QUANG BO, KHONG bao gio FPDF_CloseDocument: 12 tai lieu
    // con no tren cung buffer mmap, va FPDF_DestroyLibrary gap CHECK. LUU lai,
    // ~PdfRenderer cho task ve het roi dong.
    for (auto& slot : m_handlePool)
        if (slot.doc) m_orphanPoolDocs.append(slot.doc);
    if (!m_orphanPoolDocs.isEmpty())
        PdfCloseTrace::note("POOL-ORPHAN",
            QStringLiteral("giu lai %1 tai lieu de dong lai o ~PdfRenderer").arg(m_orphanPoolDocs.size()));
    if (skipped)
        qWarning().noquote() << QStringLiteral(
            "[closeorder] POOL-CLOSE xong boQua=%1 — co task chua tra handle (xem POOL-SKIP)").arg(skipped);
    m_handlePool.clear();
}

bool PdfRenderer::hasPoolHandles() const {
    // Goi tu luong GUI (pauseThumbnails). initHandlePool/trimIdlePool giu m_handlePoolMutex
    // suốt FPDF_LoadMemDocument/CloseDocument duoi khoa PDFium (COMBINE: nhieu giay) => KHONG
    // duoc cho: r21 do7 "[stall] 5823 ms" tai day. Mutex dang bi giu = pool dang dung/don.
    // shortcut: tra true ca luc pool dang dong (chi bo qua viec tam dung thumbnail), doi sang atomic neu can chinh xac.
    if (!m_handlePoolMutex.tryLock()) return true;
    const bool has = !m_handlePool.empty();
    m_handlePoolMutex.unlock();
    return has;
}

FPDF_DOCUMENT PdfRenderer::borrowPoolHandle() {
    // 0927 LƯỢT 10 (--no-pool): KHONG cap handle pool. Day la PHAI DUY NHAT de
    // `ProgressiveRenderTask::run` (ProgressiveRenderTask.cpp ~340) va
    // `ThumbnailWorker::run` (qua borrowPoolHandleForThumbnail, :1265) luon rơi ve
    // DUONG CU: FPDF_LoadPage tren PageCache / tai lieu chinh DUOI s_pdfiumMutex.
    // 🔴 TR-RC3 (6.5): nay la MAC DINH (xem trUsePoolDocs) — handle phu chi nhan
    // doi chi phi parse duoi khoa chung, khong song song duoc.
    if (!trUsePoolDocs() || trNoPool()) return nullptr;
    auto timKiem = [this]() -> FPDF_DOCUMENT {
        QMutexLocker lock(&m_handlePoolMutex);
        for (auto& slot : m_handlePool) {
            if (slot.doc && !slot.inUse) {
                slot.inUse = true;
                slot.everUsed = true;              // 🔴 LƯỢT 30 (DO): doc này giờ giữ object cache
                ++slot.renders;
                qDebug() << "[song song] muon handle — available";
                return slot.doc;
            }
        }
        return nullptr;
    };
    if (FPDF_DOCUMENT h = timKiem()) return h;
    // 🔴 LƯỢT 33e: pool RỠNG (chưa dựng — setDocument GUI không còn init) ⇒
    // worker tự dựng ngay đây (load FPDF_LoadMemDocument ×N nằm trên luồng nền).
    {
        QMutexLocker lock(&m_handlePoolMutex);
        if (!m_handlePool.empty()) {
            qDebug() << "[song song] muon handle — pool empty, fallback to main doc";
            return nullptr;                        // pool đã dựng, chỉ hết slot rỗi
        }
    }
    initHandlePool();
    if (FPDF_DOCUMENT h2 = timKiem()) return h2;
    qDebug() << "[song song] muon handle — pool empty, fallback to main doc";
    return nullptr;
}

void PdfRenderer::returnPoolHandle(FPDF_DOCUMENT handle) {
    if (!handle) return;
    QMutexLocker lock(&m_handlePoolMutex);
    for (auto& slot : m_handlePool) {
        if (slot.doc == handle) {
            slot.inUse = false;
            qDebug() << "[song song] tra handle";
            return;
        }
    }
}

// VIỆC THUMBNAIL SONG PARALLEL: public wrappers để ThumbnailWorker dùng
FPDF_DOCUMENT PdfRenderer::borrowPoolHandleForThumbnail() {
    {   // Chan truoc theo han muc: thumbnail khong duoc chiem qua kThumbHandleQuota handle,
        // de render TRANG luon con it nhat (kPoolSize - kThumbHandleQuota) handle ma dung.
        // 0928 LƯỢT 24 — kẹp han muc theo kich thuoc pool THUC (A/B POOL_SIZE): voi pool 3
        // ma quota 4 thi thumbnail an het, render trang mat duong song song; pool 1 thi
        // thumbnail khong muon gi ca. Mac dinh 12: min(4, 11) = 4 — KHONG doi.
        const int quota = qMin(kThumbHandleQuota, qMax(0, poolSize() - 1));
        QMutexLocker lock(&m_handlePoolMutex);
        if (m_thumbHandlesInUse >= quota) {
            qDebug() << "[thumb quota] du" << m_thumbHandlesInUse << "/" << quota
                     << "— cho luot sau";
            return nullptr;   // di duong cu (s_pdfiumMutex), khong cuop cho cua render trang
        }
    }
    FPDF_DOCUMENT h = borrowPoolHandle();
    if (h) {
        QMutexLocker lock(&m_handlePoolMutex);
        ++m_thumbHandlesInUse;
    }
    return h;
}

void PdfRenderer::returnPoolHandleForThumbnail(FPDF_DOCUMENT handle) {
    if (handle) {
        QMutexLocker lock(&m_handlePoolMutex);
        if (m_thumbHandlesInUse > 0) --m_thumbHandlesInUse;
    }
    returnPoolHandle(handle);
}

void PdfRenderer::clearStalePending() {
    m_pendingRequests.clear();
}

void PdfRenderer::cacheInsert(int pageIndex, const QImage& img) {
    auto it = m_cache.find(pageIndex);
    if (it != m_cache.end()) {
        const qint64 oldSz = static_cast<qint64>(it.value().sizeInBytes());
        m_cacheBytes -= oldSz;
        s_globalCacheBytes.fetch_sub(oldSz);
    }
    const qint64 sz = static_cast<qint64>(img.sizeInBytes());
    m_cacheBytes += sz;
    s_globalCacheBytes.fetch_add(sz);
    m_cache.insert(pageIndex, img);
}

// 🔴 LƯỢT 31 (A3 + B5 — reviewer bắt): đuổi theo KHOẢNG CÁCH TỚI CỬA SỔ VIEWPORT,
// không chỉ m_currentPage. Ở Continuous nhiều trang cùng hiển; bản cũ chỉ bảo vệ
// ĐÚNG m_currentPage ⇒ các trang hiển khác có thể bị đuổi khỏi m_cache. Luật mới:
//   - BẢO VỆ mọi trang trong [viewport-2, viewport+2] (dù vượt trần — chúng đang
//     hiện/gần hiện, đuổi đi là re-render ngay ⇒ churn + đứng hình).
//   - Ngoài cửa sổ: đuổi trang XA cửa sổ nhất trước, tới khi về dưới trần.
//   - Single: view gọi setCurrentPage nên cửa sổ = [page,page] — giữ nguyên ý cũ.
void PdfRenderer::evictCache() {
    const qint64 budget = maxCacheBytes();
    int vpLo = m_vpFirst.load(std::memory_order_relaxed);
    int vpHi = m_vpLast.load(std::memory_order_relaxed);
    if (vpLo < 0 || vpHi < vpLo) { vpLo = vpHi = m_currentPage; }
    // T7 (DE 18/12): kVpMargin 0 ⇒ 1 (giữ thêm một trang đệm quanh viewport).
    const int kVpMargin = 1;
    const int protLo = vpLo - kVpMargin, protHi = vpHi + kVpMargin;
    auto distToVp = [&](int page) {
        if (page < vpLo) return vpLo - page;
        if (page > vpHi) return page - vpHi;
        return 0;
    };
    using KV = QPair<int, int>;  // distance, pageIndex
    QVector<KV> byDist;
    byDist.reserve(m_cache.size());
    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it)
        byDist.append({distToVp(it.key()), it.key()});
    std::sort(byDist.begin(), byDist.end(),
              [](const KV& a, const KV& b) { return a.first > b.first; });
    // Mo tai lieu duoc giu TOI THIEU 3 trang de khong bi vet sach — duoi ap luc bo
    // nho cung con noi trang.
    const int kMinKeep = 0;
    // DE 08h30 (bo sung): anh NET cua trang nang (vẽ ở tiến trình con, ~8–11 s mỗi lần) không
    // bị bỏ khi vượt ngân sách: bỏ đi là zoom ra lại phải vẽ lại. Chỉ bật cùng TR_HEAVY_WORKER.
    static const bool keepHeavy = heavyWorkerEnabled();
    for (const auto& kv : byDist) {
        // T7 (DE 18/12): dưới ngân sách thì DỪNG — trước đây không có điều kiện này nên mọi trang ngoài
        // viewport bị xoá dù RAM còn trống (kể cả trang vừa preload page±1).
        if (s_globalCacheBytes.load(std::memory_order_relaxed) <= budget) break;
        const int page = kv.second;
        // TUYET DOI khong don trang DANG XEM / trong cua so bao ve: don no di thi
        // no render lai roi lai bi don, vong lap vo tan va man hinh khong bao gio net.
        if (page >= protLo && page <= protHi) continue;
        if (keepHeavy && pageIsHeavy(page)) continue;
        if (m_cache.size() <= kMinKeep) break;
        qint64 sz = static_cast<qint64>(m_cache[page].sizeInBytes());
        m_cacheBytes -= sz;
        s_globalCacheBytes.fetch_sub(sz);
        m_cache.remove(page);
    }
    // A visible image belongs to its view even if it is too large for the RAM cache.
    if (s_globalCacheBytes.load() > budget) {
        if (keepHeavy) {
            for (auto it = m_cache.begin(); it != m_cache.end();) {
                if (pageIsHeavy(it.key())) { ++it; continue; }
                const qint64 sz = static_cast<qint64>(it.value().sizeInBytes());
                m_cacheBytes -= sz;
                s_globalCacheBytes.fetch_sub(sz);
                it = m_cache.erase(it);
            }
        } else {
            s_globalCacheBytes.fetch_sub(m_cacheBytes);
            m_cacheBytes = 0;
            m_cache.clear();
        }
    }
}

TileKey PdfRenderer::regionKey(int page, double scale, const QRect& r) {
    return TileKey{ page, scale, r.x() / kRegionGrid, r.y() / kRegionGrid };
}

void PdfRenderer::evictRegionCache() {
    while (m_regionCacheBytes > kMaxRegionCacheBytes && !m_regionOrder.isEmpty()) {
        TileKey oldest = m_regionOrder.takeFirst();
        auto it = m_regionCache.find(oldest);
        if (it != m_regionCache.end()) {
            m_regionCacheBytes -= it->img.sizeInBytes();
            m_regionCache.erase(it);
        }
    }
}

QImage PdfRenderer::bestCachedForPage(int pageIndex) const {
    auto it = m_cache.constFind(pageIndex);
    if (it != m_cache.constEnd())
        return it.value();
    return {};
}

static qint64 pendingCacheKey(int pageIndex, bool fullQuality) {
    return (static_cast<qint64>(pageIndex) << 1) | (fullQuality ? 1 : 0);
}

void PdfRenderer::requestPage(int pageIndex, double scale) {
    if (!m_doc || !m_doc->isOpen()) return;
    if (deferStaleRequest(pageIndex, [this,pageIndex,scale]{ requestPage(pageIndex,scale); })) return;
    // DE 21/12 (chan doan, khong doi hanh vi): ai xin ve CA TRANG cho trang nang — TR_TILE_DIAG=1 de bat.
    static const bool heavyDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
    if (heavyDiag && isHeavyPage(pageIndex))
        qDebug().noquote() << "[heavyreq] requestPage page=" << pageIndex << "scale=" << scale
                           << "objs=" << pageObjectCount(pageIndex);
    const auto content=pageContent(pageIndex);

    // These callers display pages; thumbnails use ThumbnailRenderPool, not display zoom.
    scale = qMax(scale, 0.3);
    // Single and Continuous share the heavy-page resolution cap. A Single
    // request must supply its current display scale instead of inheriting the
    // zoom from the last time the hidden Continuous view was configured.
    setContinuousDisplayScale(scale);
    const auto pageSize = m_doc->pageSize(pageIndex);
    const double requiredLong = fullQCapPx(pageIndex, qMax(pageSize.width(), pageSize.height()));
    const auto sufficient = [requiredLong](const QImage& image) {
        return !image.isNull() && qMax(image.width(), image.height()) >= requiredLong * 0.9;
    };
    bool isThumb      = (scale <= 0.25);
    bool fullQuality  = !isThumb;
    const bool suppressFull = fullQuality && m_suppressedFullQuality.contains(pageIndex);

    qint64 pendKey    = pendingCacheKey(pageIndex, fullQuality);

    // Only full-quality images go into m_cache
    if (fullQuality && m_cache.contains(pageIndex) && !sufficient(m_cache[pageIndex]))
        releasePageImage(pageIndex);
    if (fullQuality && m_cache.contains(pageIndex)) {
        qDebug() << "[perf] cache hit page=" << pageIndex << "thread=" << QThread::currentThreadId();
        emit pageReady(pageIndex, m_cache[pageIndex]);
        return;
    }

    // Check persistent disk cache (only for full-quality)
    if (fullQuality && m_tileCache && m_tileCache->isOpen() && !m_skipDiskRead && !m_contentChangedPages.contains(pageIndex)) {
        if (m_tileCache->hasPage(pageIndex, CacheZoom::Full)) {
            // Giai ma PNG ~4000 px (200-450 ms) KHONG chay tren luong UI (UX_THAT r6: doi Fast<->Quality dung 257 ms).
            // Anh den qua pageReady khi giai ma xong; entry hong/null => ve lai nhu MISS (m_skipDiskRead).
            if (m_diskDecodePendingSingle.contains(pageIndex)) return;
            m_diskDecodePendingSingle.insert(pageIndex);
            auto tc = m_tileCache;
            PdfDocument* const docAtStart = m_doc;
            auto* w = new QFutureWatcher<QImage>(this);
            connect(w, &QFutureWatcher<QImage>::finished, this, [this, w, tc, docAtStart, pageIndex, scale, sufficient] {
                QImage cached = w->result();
                w->deleteLater();
                m_diskDecodePendingSingle.remove(pageIndex);
                if (m_doc != docAtStart || m_tileCache != tc || m_contentChangedPages.contains(pageIndex)) return;
                if (m_cache.contains(pageIndex) && sufficient(m_cache[pageIndex])) { emit pageReady(pageIndex, m_cache[pageIndex]); return; }
                if (sufficient(cached)) {
                    qDebug() << "[perf] cache hit page=" << pageIndex << "source=disk(async)";
                    cacheInsert(pageIndex, cached);
                    qDebug() << "[perf] cache add page=" << pageIndex
                             << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                             << "pages(tab)=" << m_cache.size();
                    evictCache();
                    emit pageReady(pageIndex, cached);
                    return;
                }
                m_skipDiskRead = true;
                requestPage(pageIndex, scale);
                m_skipDiskRead = false;
            });
            w->setFuture(QtConcurrent::run([tc, pageIndex] { return tc->readPage(pageIndex, CacheZoom::Full); }));
            return;
        }
    }

    // ponytail: newest-wins for full-quality renders — cancel pending, keep at most 1
    std::shared_ptr<QAtomicInt> genRef = m_generation;
    int gen = m_generation->loadRelaxed();

    if (!suppressFull) {
        m_pendingRequests.insert(pendKey, QDateTime::currentMSecsSinceEpoch());

        if (fullQuality) {
            if (m_fullRenderRunning) {
                qDebug() << "[perf] drop page=" << m_fullRenderPage << "reason=newest-wins replacing with page=" << pageIndex;
                m_fullRenderGen->fetchAndAddOrdered(1);
            }
            m_fullRenderRunning = true;
            m_fullRenderPage = pageIndex;
            m_fullRenderScale = scale;
            genRef = m_fullRenderGen;
            gen = m_fullRenderGen->loadRelaxed();
        }
    }

    // Show any cached version (from preload) immediately (only for full-quality)
    if (fullQuality) {
        QImage placeholder = bestCachedForPage(pageIndex);
        if (!placeholder.isNull()) {
            emit pageReady(pageIndex, placeholder);
        }
    }

    // R2 (SPEC_PERF_HEAVYPAGE): trang da co lop vector ready+complete thi KHONG can
    // render raster full-quality nua (no se khong bao gio duoc ve — drawPageBase bo khi
    // pureVector). Van emit pageReady (cache hit / placeholder) o tren; chi chan viec
    // tao task render thuc su, de SAFETY NET (line ~795) cung khong phat lai.
    if (suppressFull) {
        qDebug() << "[perf] drop page=" << pageIndex << "reason=vectorReady";
        return;
    }

    bool renderAnnots = m_pageAnnotRender.value(pageIndex, true);
    bool hideOwn = renderAnnots && pageAnnotOverlayOf(pageIndex);
    RenderRequest req{pageIndex, scale, renderAnnots, fullQuality, gen, hideOwn};

    if (fullQuality) {
        if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[heavytask] site=A-requestPage-full page=" << pageIndex << "scale=" << scale;
        auto* ptask = new ProgressiveRenderTask(this, m_doc, req, this,
                                                 genRef);
        connect(ptask, &ProgressiveRenderTask::finished, this,
                [this, pageIndex, fullQuality, gen, content](int idx, QImage img) {
            if(gen!=m_fullRenderGen->loadRelaxed() || pageContent(pageIndex)!=content)return;
            // E6 zoom fix: a render that started before a live edit shows the pre-edit page (pageContent is still
            // null, so the pointer check above cannot see the edit). Drop it and rebuild through the deferred path.
            if(fullQuality && m_pageContentBuilder && m_contentStale.contains(idx)){
                m_pendingRequests.remove(pendingCacheKey(idx, fullQuality));
                m_fullRenderRunning = false;
                requestPage(idx, m_fullRenderScale);
                return;
            }
            qint64 finishedKey = pendingCacheKey(idx, fullQuality);
            m_pendingRequests.remove(finishedKey);
            if (fullQuality) {
                if (gen == m_fullRenderGen->loadRelaxed())
                    m_fullRenderRunning = false;
            }
            bool hasCache = m_cache.contains(idx);
            if (img.isNull()) {
                qDebug() << "[perf] drop page=" << idx << "reason=nullResult" << "currentPage=" << m_currentPage << "hasCache=" << hasCache;
            } else if (fullQuality && idx != m_currentPage) {
                qDebug() << "[perf] drop page=" << idx << "reason=notCurrent" << "currentPage=" << m_currentPage << "hasCache=" << hasCache;
                return;
            }
            if (!img.isNull()) {
                if (fullQuality && !m_cache.contains(pageIndex)) {
                    m_cacheBytes += static_cast<qint64>(img.sizeInBytes());
                    s_globalCacheBytes.fetch_add(static_cast<qint64>(img.sizeInBytes()));
                    m_cache.insert(pageIndex, img);
                    qDebug() << "[perf] cache add page=" << pageIndex
                             << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                             << "pages(tab)=" << m_cache.size();
                }
                evictCache();
                if (fullQuality && !m_contentChangedPages.contains(pageIndex) && !m_closing.load() && m_tileCache && m_tileCache->isOpen() && !m_writingCache.contains(pageIndex)) {
                    m_writingCache.insert(pageIndex);
                    QImage cacheImg = img;
                    auto* watcher = new QFutureWatcher<void>(this);
                    connect(watcher, &QFutureWatcher<void>::finished, this,
                            [this, watcher, pageIndex]() {
                        m_writingCache.remove(pageIndex);
                        watcher->deleteLater();
                    });
                    watcher->setFuture(QtConcurrent::run([tc = m_tileCache, pageIndex, cacheImg]() {
                        tc->writePage(pageIndex, CacheZoom::Full, cacheImg);
                    }));
                }
                emit pageReady(idx, img);
            } else if (fullQuality && idx == m_currentPage && !hasCache && !m_fullRenderRunning
                       && !(m_doc && trdoc::isCancelled(m_doc->raw()))) {   // doc dang dong: dung xin lai
                qDebug() << "[perf] SAFETY NET: re-request page=" << idx << "scale=" << m_fullRenderScale;
                requestPage(idx, m_fullRenderScale);
            }
        });
        connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::setPageObjectCount);
        connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::objectCountReady);
        connect(ptask, &ProgressiveRenderTask::pagePartial, this,
                [this,genRef,gen,content](int idx, double sc, QImage img) {
            if(genRef->loadRelaxed()!=gen || pageContent(idx)!=content)return;
            emit pagePartial(idx, sc, img);
        });
        if (isThumb)
            m_thumbPool.start(ptask, 0);
        else
            m_mainPool.start(ptask, 10);
        return;
    }

    // VIỆC 2 (SPEC_VIEWFAST 2026-08-31): trang nặng không được giữ khoá pdfium cả cục
    // (lockhold 58,7s). Chuyển hẳn sang đường progressive — ProgressiveRenderTask nhả khoá
    // giữa các lát (sliceMs) và vẫn phát finished đầy đủ (không mất tín hiệu render xong).
    const bool heavyPage = isHeavyPage(pageIndex);
    auto onFinished = [this, pageIndex, fullQuality, gen, genRef, content](int idx, QImage img) {
        if(genRef->loadRelaxed()!=gen || pageContent(pageIndex)!=content)return;
        qint64 finishedKey = pendingCacheKey(idx, fullQuality);
        m_pendingRequests.remove(finishedKey);
        if (fullQuality) {
            if (gen == m_fullRenderGen->loadRelaxed())
                m_fullRenderRunning = false;
        }
        bool hasCache = m_cache.contains(idx);
        if (img.isNull()) {
            qDebug() << "[perf] drop page=" << idx << "reason=nullResult" << "currentPage=" << m_currentPage << "hasCache=" << hasCache;
        } else if (fullQuality && idx != m_currentPage) {
            qDebug() << "[perf] drop page=" << idx << "reason=notCurrent" << "currentPage=" << m_currentPage << "hasCache=" << hasCache;
            return;
        }
        if (!img.isNull()) {
            if (fullQuality && !m_cache.contains(pageIndex)) {
                m_cacheBytes += static_cast<qint64>(img.sizeInBytes());
                s_globalCacheBytes.fetch_add(static_cast<qint64>(img.sizeInBytes()));
                m_cache.insert(pageIndex, img);
                qDebug() << "[perf] cache add page=" << pageIndex
                         << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                         << "pages(tab)=" << m_cache.size();
            }
            evictCache();

            if (fullQuality && !m_contentChangedPages.contains(pageIndex) && !m_closing.load() && m_tileCache && m_tileCache->isOpen() && !m_writingCache.contains(pageIndex)) {
                m_writingCache.insert(pageIndex);
                QImage cacheImg = img;
                auto* watcher = new QFutureWatcher<void>(this);
                connect(watcher, &QFutureWatcher<void>::finished, this,
                        [this, watcher, pageIndex]() {
                    m_writingCache.remove(pageIndex);
                    watcher->deleteLater();
                });
                watcher->setFuture(QtConcurrent::run([tc = m_tileCache, pageIndex, cacheImg]() {
                    tc->writePage(pageIndex, CacheZoom::Full, cacheImg);
                }));
            }

            emit pageReady(idx, img);
        } else if (fullQuality && idx == m_currentPage && !hasCache && !m_fullRenderRunning
                       && !(m_doc && trdoc::isCancelled(m_doc->raw()))) {   // doc dang dong: dung xin lai
            qDebug() << "[perf] SAFETY NET: re-request page=" << idx << "scale=" << m_fullRenderScale;
            requestPage(idx, m_fullRenderScale);
        }
    };

    if (heavyPage) {
        if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[heavytask] site=B-requestPage-heavy page=" << pageIndex << "scale=" << scale;
        auto* ptask = new ProgressiveRenderTask(this, m_doc, req, this,
                                                 genRef);
        connect(ptask, &ProgressiveRenderTask::finished, this, onFinished);
        connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::setPageObjectCount);
        connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::objectCountReady);
        connect(ptask, &ProgressiveRenderTask::pagePartial, this,
                [this,genRef,gen,content](int idx, double sc, QImage img) {
            if(genRef->loadRelaxed()!=gen || pageContent(idx)!=content)return;
            emit pagePartial(idx, sc, img);
        });
        if (isThumb)
            m_thumbPool.start(ptask, 0);
        else
            m_mainPool.start(ptask, 10);
        return;
    }

    auto* task = new PageRenderTask(this, m_doc, req, this,
                                    genRef);

    connect(task, &PageRenderTask::finished, this, onFinished);
    connect(task, &PageRenderTask::pageObjectCount, this, &PdfRenderer::setPageObjectCount);
    connect(task, &PageRenderTask::pageObjectCount, this, &PdfRenderer::objectCountReady);

    if (isThumb)
        m_thumbPool.start(task, 0);
    else
        m_mainPool.start(task, 10);
}

void PdfRenderer::requestRegion(int pageIndex, double scale, QRect regionPx) {
    // 🔴 LOG 2026-09-01: truoc day ham nay chi log khi TRUNG dem hoac khi XONG, nen khi
    // Continuous mo cam ta khong phan biet duoc "chua ai goi" voi "goi roi ma chua ve xong".
    qDebug().noquote() << "[region] YEU CAU page=" << pageIndex << "scale=" << scale
                       << "vung=" << regionPx << "docMo=" << (m_doc && m_doc->isOpen());
    if (!m_doc || !m_doc->isOpen()) return;
    if (deferStaleRequest(pageIndex, [this,pageIndex,scale,regionPx]{ requestRegion(pageIndex,scale,regionPx); })) return;

    // 2.2 Cache HIT — must be BEFORE m_regionInFlightPage and m_regionGeneration
    {
        const TileKey k = regionKey(pageIndex, scale, regionPx);
        auto it = m_regionCache.constFind(k);
        if (it != m_regionCache.constEnd() && it->rect == regionPx) {
            m_regionOrder.removeAll(k);
            m_regionOrder.append(k);
            qDebug() << "[perf] region CACHE HIT page=" << pageIndex << "scale=" << scale;
            emit regionReady(pageIndex, scale, regionPx, it->img);
            return;
        }
    }

    // DE 25/12 19h05 B1: cung trang + cung ti le. Vung dang bay CHUA vung moi ⇒ bo qua (khong tang generation).
    // Vung moi CHUA vung dang bay ⇒ cho cai dang bay chay xong, roi chay cai moi (mot khe cho, cai moi nhat thang).
    const bool sameJob = m_regionInFlightPage == pageIndex && qAbs(m_regionInFlightScale - scale) < 1e-6;
    if (sameJob && m_regionInFlightRect.contains(regionPx)) {
        qDebug().noquote() << "[region] BO QUA page=" << pageIndex << "vung moi nam trong vung dang bay";
        return;
    }
    if (sameJob && regionPx.contains(m_regionInFlightRect)) {
        m_regionPendingPage = pageIndex;
        m_regionPendingScale = scale;
        m_regionPendingRect = regionPx;
        qDebug().noquote() << "[region] XEP HANG page=" << pageIndex << "vung=" << regionPx << "cho vung dang bay xong";
        return;
    }
    // DE 25/12 19h05 B5: vung dang bay la TRANG CHINH (dang hien) ma yeu cau moi la trang LANG GIENG ⇒ khong huy,
    // bo qua (trang lang gieng se xin lai sau). Tranh trang 3 huy trang 2 dang doi khoa PDFium.
    if (m_regionInFlightPage >= 0 && m_regionInFlightPage == m_primaryPageHint
        && pageIndex != m_primaryPageHint) {
        qDebug().noquote() << "[region] BO QUA page=" << pageIndex << "lang gieng, dang bay la trang chinh" << m_primaryPageHint;
        return;
    }
    m_regionPendingPage = -1;
    if (m_regionInFlightPage >= 0) {
        qDebug().noquote() << "[region] HUY ly do=" << (m_regionInFlightPage != pageIndex ? "khac trang"
                                : !sameJob ? "khac ti le" : "vung moi khong nam trong")
                           << "page_cu=" << m_regionInFlightPage << "page_moi=" << pageIndex;
    }
    m_regionInFlightPage = pageIndex;
    m_regionInFlightScale = scale;
    m_regionInFlightRect = regionPx;

    const int gen = m_regionGeneration->fetchAndAddOrdered(1) + 1;
    auto genRef = m_regionGeneration;
    bool regionRenderAnnots = m_pageAnnotRender.value(pageIndex, true);
    bool regionHideOwn = regionRenderAnnots && pageAnnotOverlayOf(pageIndex);
    auto* task = new RegionRenderTask(this, m_doc,
                                       pageIndex, scale, regionPx,
                                       this, genRef, regionRenderAnnots, regionHideOwn);
    connect(task, &RegionRenderTask::finished, this,
            [this, gen](int idx, double sc, QRect reg, QImage img) {
        if (gen != m_regionGeneration->loadRelaxed()) return;
        m_regionInFlightPage = -1;
        if (img.isNull()) {
            qDebug().noquote() << "[region] TRA VE RONG page=" << idx << "scale=" << sc;
            emit regionFailed(idx, sc, reg);
        }
        if (!img.isNull()) {
            const TileKey k = regionKey(idx, sc, reg);
            auto old = m_regionCache.constFind(k);
            if (old != m_regionCache.constEnd()) m_regionCacheBytes -= old->img.sizeInBytes();
            m_regionOrder.removeAll(k);
            m_regionCache.insert(k, RegionEntry{reg, img});
            m_regionOrder.append(k);
            m_regionCacheBytes += img.sizeInBytes();
            evictRegionCache();
            qDebug() << "[perf] region CACHE ghi page=" << idx
                     << "tong=" << (m_regionCacheBytes / 1048576) << "MB";
            emit regionReady(idx, sc, reg, img);
        }
        // DE 25/12 19h05 B1: chay vung dang xep hang (neu co) sau khi vung hien tai xong.
        if (m_regionPendingPage >= 0) {
            const int pp = m_regionPendingPage; const double ps = m_regionPendingScale; const QRect pr = m_regionPendingRect;
            m_regionPendingPage = -1;
            requestRegion(pp, ps, pr);
        }
    });
    // 🔴 DB-ZOOMNET (D): VUNG DANG NHIN la thu nguoi dung can thay truoc nhat — uu tien cao hon
    // render ca to (progressive = 10) de khong xep sau hang doi tran/neighbor 4000 px.
    if (pageIndex == 0) trstartup::mark("page-zero-region-pool-queued");   // DE 22/12 23h55 (chan doan, khong doi hanh vi)
    m_mainPool.start(task, 20);
}

// DE 25/12 19h42 (1a): ve san vung nhin trang ke. Dung chung luot RegionRenderTask nhung KHONG tang
// m_regionGeneration, KHONG dat m_regionInFlight: ket qua chi vao m_regionCache (khong phat regionReady).
void PdfRenderer::prewarmRegion(int pageIndex, double scale, QRect regionPx) {
    if (!m_doc || !m_doc->isOpen() || regionPx.isEmpty()) return;
    if (!regionIdle()) return;
    const TileKey k = regionKey(pageIndex, scale, regionPx);
    if (m_regionCache.contains(k)) return;
    const int gen = m_regionGeneration->loadRelaxed();
    auto genRef = m_regionGeneration;
    const bool regionRenderAnnots = m_pageAnnotRender.value(pageIndex, true);
    const bool regionHideOwn = regionRenderAnnots && pageAnnotOverlayOf(pageIndex);
    auto* task = new RegionRenderTask(this, m_doc, pageIndex, scale, regionPx,
                                      this, genRef, regionRenderAnnots, regionHideOwn);
    connect(task, &RegionRenderTask::finished, this,
            [this, gen, k](int idx, double sc, QRect reg, QImage img) {
        if (img.isNull() || gen != m_regionGeneration->loadRelaxed()) return;
        if (m_regionCache.contains(k)) return;
        m_regionCache.insert(k, RegionEntry{reg, img});
        m_regionOrder.append(k);
        m_regionCacheBytes += img.sizeInBytes();
        evictRegionCache();
        qDebug().noquote() << "[prewarm] ve san page=" << idx << "scale=" << sc << "vung=" << reg;
    });
    m_mainPool.start(task, 0);   // thap nhat: vung nhin va cuon chen truoc
}

bool PdfRenderer::requestFromCacheOnly(int pageIndex, double scale) {
    if (!m_doc || !m_doc->isOpen()) return false;
    if (m_cache.contains(pageIndex)) {
        qDebug() << "[perf] cache-only hit mem page=" << pageIndex;
        emit pageReady(pageIndex, m_cache[pageIndex]);
        return true;
    }
    if (!m_skipDiskRead && !m_contentChangedPages.contains(pageIndex) && m_tileCache && m_tileCache->isOpen() && m_tileCache->hasPage(pageIndex, CacheZoom::Full)) {
        // UX32-01: giai ma PNG ~3-4 Kpx tren luong UI = 185-226 ms (Sol32: QMenu "Go to page"). Doc dia o luong nen,
        // tra "hit" ngay (khong dat settle timer); anh den qua pageReady. shortcut: anh den tre ~0,2 s sau placeholder.
        if (m_diskDecodePending.contains(pageIndex)) return true;
        m_diskDecodePending.insert(pageIndex);
        auto tc = m_tileCache;
        PdfDocument* const docAtStart = m_doc;
        auto* w = new QFutureWatcher<QImage>(this);
        connect(w, &QFutureWatcher<QImage>::finished, this, [this, w, tc, docAtStart, pageIndex, scale] {
            QImage cached = w->result();
            w->deleteLater();
            m_diskDecodePending.remove(pageIndex);
            if (m_doc != docAtStart || m_tileCache != tc || m_cache.contains(pageIndex) || m_contentChangedPages.contains(pageIndex)) return;
            if (cached.isNull()) { requestPage(pageIndex, qMax(scale, 0.3)); return; }   // entry hong: ve lai (>0.25: khong phai thumbnail)
            qDebug() << "[perf] cache-only hit disk(async) page=" << pageIndex;
            cacheInsert(pageIndex, cached);
            evictCache();
            emit pageReady(pageIndex, cached);
        });
        w->setFuture(QtConcurrent::run([tc, pageIndex] { return tc->readPage(pageIndex, CacheZoom::Full); }));
        return true;
    }
    return false;
}

bool PdfRenderer::requestFromCacheOnlyForContinuous(int pageIndex, double scale)
{
    if (!m_doc || !m_doc->isOpen()) return false;

    // All full-quality renders use kFullRenderMaxPx for the long edge,
    // so we compute the actual rendered scale from page geometry, NOT from
    // the requested scale. This ensures cache hits regardless of visual zoom.
    QSizeF pgSz = m_doc->pageSize(pageIndex);
    double longSide = qMax(pgSz.width(), pgSz.height());

    // Memory cache — accept any full-quality image (zoom-independent)
    if (m_cache.contains(pageIndex)) {
        const QImage& cached = m_cache[pageIndex];
        // 🔴 LƯỢT 31b (reviewer mục 2): phát scale THẬT của ảnh đang giữ, như nhánh
        // disk bên dưới. Đính nhãn fullQCapPx/longSide (= ~4000px khi mở lại mà
        // pageObjectCount=0) lên ảnh tạm 357px ⇒ ContinuousView tưởng đã nét, bỏ
        // vẽ lại ⇒ KẸT MỜ ở zoom lớn.
        const double memScale = qMax(cached.width(), cached.height()) / qMax(longSide, 1.0);
        qDebug() << "[perf] cache-only-for-cont hit mem page=" << pageIndex
                 << "renderedScale=" << memScale;
        emit continuousPageReady(pageIndex, cached, memScale, 0, 0);
        return true;
    }

    // Disk cache — also zoom-independent (all CacheZoom::Full entries
    // are at kFullRenderMaxPx resolution).
    if (!m_skipDiskRead && !m_contentChangedPages.contains(pageIndex) && m_tileCache && m_tileCache->isOpen()
        && m_tileCache->hasPage(pageIndex, CacheZoom::Full))
    {
        // Giai ma PNG ~4000 px mat 200-450 ms: KHONG chay tren luong UI (UX_THAT M10 r4: 12 lan dung 420-460 ms moi lan
        // quay lai tab nen vua tra cache). Tra "hit" ngay; anh den qua continuousPageReady khi giai ma xong.
        // shortcut: anh cu co the den tre ~0,4 s (trang hien nen/anh tam), khong co "tat ca hoac khong" nhu ban dong bo.
        if (m_diskDecodePending.contains(pageIndex)) return true;
        m_diskDecodePending.insert(pageIndex);
        // 🔴 CHOT 2026-08-31: `!isNull()` KHONG du — anh 1x1 / anh Fast do phan giai thap lot qua => TRANG TRANG/DEN.
        // 🔴 LƯỢT 31 (B6): so voi CANH DAI DA LUU (TorEntry.pad); entry cu (stored=0) → fallback fullQCapPx.
        int expectLong = m_tileCache->storedLongPx(pageIndex, CacheZoom::Full);
        if (expectLong <= 0) expectLong = int(fullQCapPx(pageIndex, longSide));
        const int acceptMin = qMax(64, int(expectLong * 0.9));
        auto tc = m_tileCache;                 // giu song TileCacheFile suot luc giai ma
        PdfDocument* const docAtStart = m_doc;
        auto* w = new QFutureWatcher<QImage>(this);
        connect(w, &QFutureWatcher<QImage>::finished, this,
                [this, w, tc, docAtStart, pageIndex, longSide, acceptMin, scale] {
            QImage cached = w->result();
            w->deleteLater();
            m_diskDecodePending.remove(pageIndex);
            if (m_doc != docAtStart || m_tileCache != tc || m_contentChangedPages.contains(pageIndex)) return;
            if (m_cache.contains(pageIndex)) return;                // trang da dung xong tu duong khac (da phat anh)
            const int cachedLong = cached.isNull() ? 0 : qMax(cached.width(), cached.height());
            if (cached.isNull() || cachedLong < acceptMin) {
                if (!cached.isNull())
                    qWarning() << "[cache] VUT entry hong page=" << pageIndex
                               << "canhDai=" << cachedLong << "can>=" << acceptMin;
                requestPageForContinuous(pageIndex, scale, 0);       // MISS: ve lai nhu khi khong co cache
                return;
            }
            // Phat scale THAT cua anh da luu (canhDai/longSide) — xem LƯỢT 31 (B6)
            const double diskScale = double(cachedLong) / qMax(longSide, 1.0);
            qDebug() << "[perf] cache-only-for-cont hit disk(async) page=" << pageIndex
                     << "renderedScale=" << diskScale << "canhDai=" << cachedLong;
            cacheInsert(pageIndex, cached);
            qDebug() << "[perf] cache add page=" << pageIndex
                     << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                     << "pages(tab)=" << m_cache.size();
            evictCache();
            emit continuousPageReady(pageIndex, cached, diskScale, 0, 0);
        });
        w->setFuture(QtConcurrent::run([tc, pageIndex] { return tc->readPage(pageIndex, CacheZoom::Full); }));
        return true;
    }
    return false;
}

void PdfRenderer::drainContinuousQueue()
{
    // CEO 06h55 bước 2: tách từ lambda "destroyed" của ProgressiveRenderTask để cả đường tiến trình con dùng chung.
    if (!m_continuousQueue.isEmpty()) {
        // VIỆC 2: rut ra job UU TIEN NHAT (priority nho nhat). Cung muc uu tien
        // thi lay LIFO (moi nhat truoc).
        int bestIdx = 0;
        for (int i = 1; i < m_continuousQueue.size(); ++i)
            if (m_continuousQueue[i].priority < m_continuousQueue[bestIdx].priority)
                bestIdx = i;
        const ContJob nx = m_continuousQueue.takeAt(bestIdx);
        qDebug() << "[perf] cont DEQUEUE page=" << nx.page
                 << "prio=" << nx.priority << "con lai=" << m_continuousQueue.size();
        const int queueGen = m_continuousGen->loadRelaxed();
        if (!m_closing.load()) {
            const auto dequeueContext = trstartup::dispatch::capture(this, m_doc, nullptr,
                nx.page, queueGen, m_continuousGen.get());
            trstartup::dispatch::mark("renderer-cont-dequeue", "enqueue", dequeueContext);
            QMetaObject::invokeMethod(this, [this, nx, queueGen, dequeueContext] {
                trstartup::dispatch::Scope timing("renderer-cont-dequeue", dequeueContext);
                if (!m_closing.load() && queueGen == m_continuousGen->loadRelaxed())
                    requestPageForContinuous(nx.page, nx.scale, nx.priority);
            }, Qt::QueuedConnection);
        }
    }
}

// DE 08h30 bước 1-3: MỘT tiến trình con phiên (torreader.exe --render-worker-serve) cho mỗi
// renderer. Việc đang vẽ (m_hwCur) KHÔNG bị huỷ khi zoom; yêu cầu mới THAY khe chờ (m_hwNext).
// Kết quả xong vẫn được giữ khi đã stale (cùng nội dung, cùng trang) — xem heavyWorkerLine.
// Mọi lỗi (tiến trình chết, không khởi động được, việc lỗi) ⇒ trang vào m_heavyWorkerSkip và
// vẽ trong tiến trình chính như cũ.
void PdfRenderer::heavyWorkerEnsure(const QString& pdfPath)
{
    if (m_hwProc && m_hwPath == pdfPath) return;
    if (m_hwProc) heavyWorkerShutdown();   // khác tệp (không xảy ra trong thực tế): dựng lại
    auto* proc = new QProcess(this);
    m_hwProc = proc;
    m_hwPath = pdfPath;
    m_hwBuf.clear();
    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc] {
        if (proc == m_hwProc) heavyWorkerFeed(proc);
    });
    connect(proc, &QProcess::finished, this, [this, proc](int, QProcess::ExitStatus) {
        if (proc != m_hwProc) { proc->deleteLater(); return; }
        heavyWorkerFeed(proc);                 // dòng OK cuối cùng (nếu còn trong bộ đệm)
        m_hwProc = nullptr;
        proc->deleteLater();
        qDebug() << "[heavy-worker] tien trinh con thoat ⇒ viec dang cho ve trong tien trinh chinh";
        auto fallBack = [this](const HeavyJob& j) {
            m_heavyInFlight.remove(j.page);
            heavyWorkerRelease(j);
            if (m_closing.load()) return;
            m_heavyWorkerSkip.insert(j.page);
            QMetaObject::invokeMethod(this, [this, page = j.page, scale = j.scale] {
                requestPageForContinuous(page, scale);
            }, Qt::QueuedConnection);
        };
        if (m_hwCur) { const HeavyJob j = *m_hwCur; m_hwCur.reset(); fallBack(j); }
        if (m_hwNext) { const HeavyJob j = *m_hwNext; m_hwNext.reset(); fallBack(j); }
        drainContinuousQueue();
    });
    // TR_HEAVY_WORKER_EXE: exe chua che do --render-worker-serve (mac dinh: chinh tien trinh nay). Dung khi
    // chay test (TestEditCursor.exe khong co che do nay) de worker khong that bai roi ve tien trinh chinh.
    static const QString workerExe = qEnvironmentVariable("TR_HEAVY_WORKER_EXE");
    proc->start(workerExe.isEmpty() ? QCoreApplication::applicationFilePath() : workerExe,
                {QStringLiteral("--render-worker-serve"), pdfPath});
    trJobAttachWorker(proc);   // DE 26/12 01h52 muc 1
}

// Tách các dòng "OK/ERR" trong bộ đệm và chuyển cho heavyWorkerLine.
void PdfRenderer::heavyWorkerFeed(QProcess* proc)
{
    m_hwBuf.append(proc->readAllStandardOutput());
    int nl = -1;
    while ((nl = m_hwBuf.indexOf('\n')) >= 0) {
        const QByteArray line = m_hwBuf.left(nl);
        m_hwBuf.remove(0, nl + 1);
        heavyWorkerLine(line);
        if (proc != m_hwProc) return;          // dòng vừa xử lý đã đóng tiến trình
    }
}

void PdfRenderer::heavyWorkerShutdown()
{
    if (!m_hwProc) return;
    QProcess* proc = m_hwProc;
    m_hwProc = nullptr;
    m_hwCur.reset();
    m_hwNext.reset();
    m_hwBuf.clear();
    disconnect(proc, nullptr, this, nullptr);
    // Trạng thái của tiến trình con không cần giữ (chỉ là bản vẽ tạm): giết là đủ.
    // DE 22/12: ~PdfRenderer có thể chạy trên LUỒNG NỀN (closeJob) nhưng QProcess thuộc luồng UI
    // ⇒ kill/delete trực tiếp là UAF (crash Qt6Core khi thoát tab trang nặng, TR_HEAVY_WORKER=1).
    // Chuyển việc giết + giải phóng về luồng sở hữu QProcess.
    if (QThread::currentThread() == proc->thread()) {
        if (proc->state() != QProcess::NotRunning) proc->kill();
        delete proc;
    } else {
        QMetaObject::invokeMethod(proc, [proc] {
            if (proc->state() != QProcess::NotRunning) proc->kill();
            proc->deleteLater();
        }, Qt::QueuedConnection);
    }
}

// Trả phần đếm của một việc (không ghi ảnh).
void PdfRenderer::heavyWorkerRelease(const HeavyJob& j)
{
    m_continuousRunning.fetch_sub(1);
    if (m_contPageGen.value(j.page) == j.pageGen) m_contPageGen.remove(j.page);
}

// Yêu cầu mới của một trang nặng: đang có việc ⇒ thay khe chờ (việc đang vẽ giữ nguyên).
void PdfRenderer::heavyWorkerSubmit(HeavyJob job)
{
    if (m_hwCur) {
        if (m_hwNext) heavyWorkerRelease(*m_hwNext);   // việc chờ bị thay thế
        m_hwNext = job;
        qDebug() << "[heavy-worker] cho: page=" << job.page << "(thay khe cho)";
        return;
    }
    heavyWorkerStart(job);
    heavyWorkerDispatch();
}

void PdfRenderer::heavyWorkerDispatch()
{
    while (!m_hwCur && m_hwNext) {
        const HeavyJob next = *m_hwNext;
        m_hwNext.reset();
        heavyWorkerStart(next);
    }
}

void PdfRenderer::heavyWorkerStart(HeavyJob job)
{
    heavyWorkerEnsure(job.pdfPath);
    if (!m_hwProc || m_hwProc->state() == QProcess::NotRunning) {
        qDebug() << "[heavy-worker] FAIL khoi dong page=" << job.page << "-> ve trong tien trinh chinh";
        m_heavyInFlight.remove(job.page);
        heavyWorkerRelease(job);
        m_heavyWorkerSkip.insert(job.page);
        QMetaObject::invokeMethod(this, [this, page = job.page, scale = job.scale] {
            requestPageForContinuous(page, scale);
        }, Qt::QueuedConnection);
        return;
    }
    static std::atomic<unsigned> s_seq{0};
    job.key = QStringLiteral("TR-HW-%1-%2")
                  .arg(QCoreApplication::applicationPid()).arg(++s_seq);
    job.seq = ++m_hwSeq;
    qDebug() << "[heavy-worker] start page=" << job.page << "px=" << job.w << "x" << job.h;
    m_hwCur = job;
    m_heavyInFlight.insert(job.page);
    m_hwProc->write(QStringLiteral("%1 %2 %3 %4 %5\n")
                        .arg(job.page).arg(job.w).arg(job.h).arg(job.hideOwn ? 1 : 0).arg(job.key)
                        .toLatin1());
    // Trần thời gian cho MỘT việc: treo ⇒ giết tiến trình; nhánh finished đưa việc về tiến trình chính.
    const quint64 seq = job.seq;
    QTimer::singleShot(60000, this, [this, seq] {
        if (m_hwCur && m_hwCur->seq == seq && m_hwProc) m_hwProc->kill();
    });
}

// Một dòng "OK <w> <h> heavy=<n>" hoặc "ERR <lý do>" cho việc đang vẽ.
void PdfRenderer::heavyWorkerLine(const QByteArray& line)
{
    if (!m_hwCur) return;
    const HeavyJob job = *m_hwCur;
    m_hwCur.reset();
    m_heavyInFlight.remove(job.page);
    const bool ok = line.startsWith("OK ");
    QImage img;
    if (ok) {
        const int at = line.indexOf("heavy=");
        if (at >= 0) {
            const int n = line.mid(at + 6).trimmed().toInt();
            setPageObjectCount(job.page, n);
            emit objectCountReady(job.page, n);
        }
        QSharedMemory shm(job.key);
        if (shm.attach(QSharedMemory::ReadOnly) && shm.size() >= job.w * job.h * 4)
            img = QImage(static_cast<const uchar*>(shm.constData()), job.w, job.h, job.w * 4,
                         QImage::Format_ARGB32).copy();
        shm.detach();
    }
    const bool stale = job.pageGen->loadRelaxed() != job.gen;
    heavyWorkerRelease(job);
    // Ket qua da ve XONG van duoc giu khi zoom da doi (cung noi dung, cung trang): ban net o
    // ti le cu tot hon khung trong khi cho; ben xem se xin ve lai o ti le moi.
    if (ok && !img.isNull() && !m_closing.load() && contentRevision(job.page) == job.contentRev
        && !pageContent(job.page)) {
        const double doneScale = job.longPt > 0 ? double(qMax(job.w, job.h)) / job.longPt : job.scale;
        qDebug() << "[heavy-worker] done page=" << job.page << "px=" << job.w << "x" << job.h;
        cacheInsert(job.page, img);
        evictCache();
        noteFirstFrame();
        emit continuousPageReady(job.page, img, doneScale, 0, 0);
    } else if (!(ok && !img.isNull()) && !stale && !m_closing.load()) {
        qDebug() << "[heavy-worker] FAIL page=" << job.page << "-> ve trong tien trinh chinh";
        m_heavyWorkerSkip.insert(job.page);
        QMetaObject::invokeMethod(this, [this, page = job.page, scale = job.scale] {
            requestPageForContinuous(page, scale);
        }, Qt::QueuedConnection);
    }
    heavyWorkerDispatch();
    drainContinuousQueue();
}

void PdfRenderer::requestPageForContinuous(int pageIndex, double scale, int priority)
{
    const auto requestContext = trstartup::dispatch::capture(this, m_doc, nullptr, pageIndex, -1, nullptr);
    trstartup::dispatch::Scope requestTiming("renderer-cont-request", requestContext);
    if (!m_doc || !m_doc->isOpen()) {
        qDebug() << "[perf] cont SKIP page=" << pageIndex << "reason=noDoc";
        return;
    }
    if (deferStaleRequest(pageIndex, [this,pageIndex,scale,priority]{ requestPageForContinuous(pageIndex,scale,priority); })) return;

    // 0902: `scale` day = zoom * devicePixelRatio = kich thuoc hien thi THAT cua khung nhin
    // (chinh la so `canCo` in ra o "cont sharp request"). Bom vao renderer de fullQCapPx
    // cat tran trang nang theo PIXEL MAN HINH, khong theo DPI co dinh nua. Moi duong goi
    // (primary/neighbor/dequeue/retry) deu qua day => luon dung gia tri hien hanh.
    setContinuousDisplayScale(scale);

    // GOC1: when m_continuousUseZoomScale is set (fast mode), render at the
    // requested zoom resolution instead of always kFullRenderMaxPx.  This
    // avoids rendering 4000px when the screen only needs ~1300px at Fit zoom.
    QSizeF pgSz = m_doc->pageSize(pageIndex);
    double longSide = qMax(pgSz.width(), pgSz.height());
    double renderedScale;
    if (m_continuousUseZoomScale) {
        // 🔴 SUA 2026-08-31: dau ngoac dat sai lam TRANG TRANG/DEN o View Fast.
        // `scale` la HE SO ZOOM (vd 0.1), khong phai so pixel. Ban cu chia CA qMin cho
        // longSide => 0.115/2381 = 4.83e-05 => trang render ra 0,115 PIXEL (do dung log:
        // "cont render start renderScale= 4.82982e-05"). Phep chia /longSide chi thuoc ve
        // CAI TRAN (doi kFullRenderMaxPx tu pixel sang he so), KHONG thuoc ve zoom.
        renderedScale = qMin(scale * 1.15,
                             fullQCapPx(pageIndex, longSide) / qMax(longSide, 1.0));
    } else {
        renderedScale = fullQCapPx(pageIndex, longSide) / qMax(longSide, 1.0);
    }
    // E6 (DE 16/12 muc 2, THU NGHIEM — chi khi TR_EDIT_E6_EXACT_SCALE=1, mac dinh tat): anh nen dung dung ti le zoom
    // (bo overscale x1,15 fast) de do chi phi va kha nang dan patch. Khong bat trong san pham.
    if (m_continuousUseZoomScale && qEnvironmentVariableIsSet("TR_EDIT_E6_EXACT_SCALE"))
        renderedScale = qMin(scale, fullQCapPx(pageIndex, longSide) / qMax(longSide, 1.0));
    // E6 (DE 16/12 muc 2, chan doan chi khi TR_EDIT_PHASE_AUDIT): ti le anh nen thuc te so voi zoom (tran ti le).
    if (tr::editphase::enabled())
        qInfo().noquote() << QStringLiteral("[e6-scale] page=%1 zoom=%2 renderedScale=%3 ratio=%4 cap=%5 longSide=%6 fast=%7")
            .arg(pageIndex).arg(scale,0,'f',4).arg(renderedScale,0,'f',4).arg(renderedScale/qMax(scale,1e-9),0,'f',3)
            .arg(fullQCapPx(pageIndex,longSide)).arg(longSide,0,'f',1).arg(m_continuousUseZoomScale?1:0);

    // Accept any full-quality cached image (all at kFullRenderMaxPx resolution)
    if (m_cache.contains(pageIndex)) {
        const QImage& cached = m_cache[pageIndex];
        // 🔴 LƯỢT 31b (reviewer mục 2): phát scale THẬT của ảnh trong cache. Nếu nó
        // thấp hơn độ phân giải cần (dung sai 0,9 — làm tròn px) thì ảnh cache CHỈ LÀ
        // ẢNH TẠM: phát nó làm placeholder rồi RƠI XUỐNG vẽ thật (dedup
        // m_contPageGen bên dưới chặn xếp chồng lượt đang bay).
        const double memScale = qMax(cached.width(), cached.height()) / qMax(longSide, 1.0);
        qDebug() << "[perf] cont cache hit mem page=" << pageIndex
                 << "renderedScale=" << memScale;
        noteFirstFrame();
        emit continuousPageReady(pageIndex, cached, memScale, 0, 0);
        if (memScale >= renderedScale * 0.9)
            return;
    }

    // VIỆC A: Dedup — nếu trang này đang render rồi, không dispatch lần thứ hai.
    // Chỉ kiểm tra, không thêm vào queue — render lần đầu sẽ phát kết quả cho tất cả.
    // Trang ddang cho trong khe cho cua tien trinh con: cho phep di tiep de yeu cau moi THAY khe cho.
    const bool heavyPending = m_hwNext && m_hwNext->page == pageIndex;
    if (m_contPageGen.contains(pageIndex) && !heavyPending) {
        qDebug() << "[dedup] gop yeu cau trung page=" << pageIndex;
        return;
    }

    if (m_continuousRunning.load() >= kMaxContinuousRenders) {
        // VIỆC 2: hang doi UU TIEN — giu do tang dan (0=trang chinh+lan can lam truoc).
        // Khong xep trung trang da o trong hang doi.
        bool already = false;
        for (const auto& q : m_continuousQueue)
            if (q.page == pageIndex) { already = true; break; }
        if (!already) {
            int insertAt = 0;
            while (insertAt < m_continuousQueue.size()
                   && m_continuousQueue[insertAt].priority <= priority)
                ++insertAt;
            m_continuousQueue.insert(insertAt, ContJob{pageIndex, scale, priority});
        }
        qDebug() << "[perf] cont QUEUE page=" << pageIndex
                 << "prio=" << priority << "depth=" << m_continuousQueue.size();
        return;
    }
    // CEO 06h55 bước 2 (TR_HEAVY_WORKER=1): trang NẶNG đã đếm object ⇒ vẽ ở TIẾN TRÌNH CON, không giữ
    // s_pdfiumMutex của tiến trình chính. Chỉ khi tệp còn nguyên trên đĩa (không sửa trong bộ nhớ, không
    // overlay riêng); thất bại ⇒ trang vào m_heavyWorkerSkip và vẽ trong tiến trình chính như cũ.
    static const bool heavyWorker = heavyWorkerEnabled();
    // DE 18/12 (chan doan, chi khi TR_HEAVY_WHY=1): ly do trang nang KHONG di tien trinh con.
    if (heavyWorker && qEnvironmentVariableIsSet("TR_HEAVY_WHY")
        && (pageIsHeavy(pageIndex) || !pageObjectCountKnown(pageIndex))) {
        qDebug().noquote() << "[heavy-why] page=" << pageIndex
                           << "routeThreshold=" << heavyRouteThreshold()
                           << "heavy=" << pageIsHeavy(pageIndex)
                           << "known=" << pageObjectCountKnown(pageIndex)
                           << "primHint=" << m_primaryPageHint
                           << "skip=" << m_heavyWorkerSkip.contains(pageIndex)
                           << "content=" << (pageContent(pageIndex) != nullptr)
                           << "annotRender=" << m_pageAnnotRender.value(pageIndex, true)
                           << "path=" << !m_doc->filePath().isEmpty()
                           << "closing=" << m_closing.load();
    }
    // Trang DA BIET la nang: worker. Trang CHUA DEM: worker chi khi KHONG phai trang dang xem (trang dang xem
    // ve trong tien trinh chinh nhu cu — test continuousEditActivateReadyA1 hong neu worker that bai).
    if (heavyWorker && ((pageObjectCountKnown(pageIndex) && pageObjectCount(pageIndex) > heavyRouteThreshold())
                        || (!pageObjectCountKnown(pageIndex) && pageIndex != m_primaryPageHint)
                        || isSlowStartPage(pageIndex))
        && !m_heavyWorkerSkip.contains(pageIndex)
        && !pageContent(pageIndex) && m_pageAnnotRender.value(pageIndex, true)
        && !m_doc->filePath().isEmpty() && !m_closing.load()) {
        // Dang ve trang nay trong tien trinh con: giu nguyen (khong xep lai). Yeu cau khac trang
        // hoac kich thuoc khac chi THAY khe cho (heavyWorkerSubmit), khong huy viec dang ve.
        if (m_heavyInFlight.contains(pageIndex)) return;
        const double longPt = qMax(pgSz.width(), pgSz.height());
        const int ww = qMax(1, int(pgSz.width() * renderedScale));
        const int hh = qMax(1, int(pgSz.height() * renderedScale));
        std::shared_ptr<QAtomicInt> wGen = std::make_shared<QAtomicInt>(0);
        m_contPageGen[pageIndex] = wGen;
        HeavyJob job;
        job.page = pageIndex;
        job.scale = scale;
        job.w = ww;
        job.h = hh;
        job.longPt = longPt;
        job.hideOwn = pageAnnotOverlayOf(pageIndex) != 0;
        job.contentRev = contentRevision(pageIndex);
        job.pageGen = wGen;
        job.gen = wGen->loadRelaxed();
        job.pdfPath = m_doc->filePath();
        m_continuousRunning.fetch_add(1);
        heavyWorkerSubmit(job);
        return;
    }
    m_continuousRunning.fetch_add(1);

    // VIỆC 2: per-page generation — cancelContinuousPage(page) bump rieng trang nay.
    std::shared_ptr<QAtomicInt> pageGen = std::make_shared<QAtomicInt>(0);
    m_contPageGen[pageIndex] = pageGen;
    const int gen = pageGen->loadRelaxed();
    // Revision noi dung luc yeu cau: ket qua ve tu noi dung cu KHONG duoc giu/ghi (E6 zoom, cung loi stale).
    const quint64 contentRev = contentRevision(pageIndex);
    const quint64 annotRev = annotRevision(pageIndex);   // B2 (N6): phien ban chu thich luc YEU CAU, khong luc nhan anh
    bool renderAnnots = m_pageAnnotRender.value(pageIndex, true);
    bool hideOwn = renderAnnots && pageAnnotOverlayOf(pageIndex);
    RenderRequest req{pageIndex, renderedScale, renderAnnots, true, gen, hideOwn, m_continuousUseZoomScale};
    const auto content=pageContent(pageIndex);

    if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[heavytask] site=C-requestPageForContinuous page=" << pageIndex << "scale=" << scale;
    auto* ptask = new ProgressiveRenderTask(this, m_doc, req, this,
                                             pageGen);
    const auto callbackContext = trstartup::dispatch::capture(this, m_doc, ptask, pageIndex, gen, pageGen.get());
    if (trstartup::enabled()) {
        // Direct observation runs at signal emission, before the normal queued
        // GUI callbacks. It touches only captured numeric identities, not `this`.
        connect(ptask, &ProgressiveRenderTask::finished, this, [callbackContext](int, QImage) {
            trstartup::dispatch::mark("renderer-cont-finished-signal", "signal", callbackContext);
        }, Qt::DirectConnection);
        connect(ptask, &ProgressiveRenderTask::pagePartial, this, [callbackContext](int, double, QImage) {
            trstartup::dispatch::mark("renderer-cont-partial-signal", "signal", callbackContext);
        }, Qt::DirectConnection);
        connect(ptask, &QObject::destroyed, this, [callbackContext] {
            trstartup::dispatch::mark("renderer-cont-destroyed-signal", "signal", callbackContext);
        }, Qt::DirectConnection);
    }

    // 🔴🔴 THIEU DAY 2026-09-01 — GOC CUA "Continuous khong hien comment cua phan mem khac".
    // MOI nhanh render khac (1234 · 1301 · 1318 · 1701 · 1722) deu noi `pageObjectCount`,
    // RIENG nhanh Continuous nay thi khong. Hau qua day chuyen:
    //   pageObjectCount(page) luon = 0 ⇒ ensureForeignAnnotLayer bo qua voi
    //   "[fgnlayer] DEFER - chua biet so object" ⇒ LOP BU KHONG BAO GIO DUNG ⇒ chu thich ngoai
    //   khong co gi ve no tren nen vector ⇒ Continuous mat comment, Single thi khong.
    // Day la mot SOI DAY BI QUEN, khong phai loi thuat toan — nen no am tham suot thoi gian dai.
    connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::setPageObjectCount);
    connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::objectCountReady);
    connect(ptask, &ProgressiveRenderTask::startMs, this, &PdfRenderer::noteStartMs);

    // Release admission on destruction, including QRunnables deleted by clear()
    // before run(). Always queue this: clear() may delete a task on the GUI thread
    // while cancelPending() is still invalidating the old page generations.
    connect(ptask, &QObject::destroyed, this, [this, pageIndex, pageGen, callbackContext] {
        trstartup::dispatch::Scope timing("renderer-cont-destroyed", callbackContext);
        if (pageIndex == 0 && trstartup::enabled()) {
            trstartup::mark("page-zero-render-task-destroyed");
            qDebug() << "[startup-render] destroyed generation=" << pageGen->loadRelaxed()
                     << "closing=" << m_closing.load();
        }
        m_continuousRunning.fetch_sub(1);
        if (m_contPageGen.contains(pageIndex) && m_contPageGen[pageIndex] == pageGen)
            m_contPageGen.remove(pageIndex);
        drainContinuousQueue();
    }, Qt::QueuedConnection);

    connect(ptask, &ProgressiveRenderTask::finished, this,
            [this, pageIndex, renderedScale, gen, pageGen, scale, renderAnnots, hideOwn, content, contentRev, annotRev, callbackContext](int idx, QImage img) {
        trstartup::dispatch::Scope timing("renderer-cont-finished", callbackContext);
        if(pageContent(pageIndex)!=content)return;
        if (m_contPageGen.value(pageIndex) == pageGen)
            m_contPageGen.remove(pageIndex);
        if (contentRevision(pageIndex) != contentRev) {
            // Trang da sua noi dung sau khi yeu cau: anh nay (ca nhanh genStale) la pixel cu, bo luon.
            qDebug() << "[perf] cont drop page=" << idx << "reason=contentRevision";
            return;
        }
        if (img.isNull()) {
            // 🔴 SUA 2026-08-31 — GOC CUA "trang quai vat chi hien mot it net, mat khung ten".
            // Anh RONG o day = luot render bi CAT GIUA CHUNG. Cac lat ve dan (pagePartial) DA
            // nam tren man hinh, nhung nhanh phat anh day du khong chay => lat ve DO cuoi cung
            // O NGUYEN do vinh vien. Khung ten nam o goc, la phan ve SAU CUNG, nen mat dau tien.
            // Cung co che nay giai thich "trang 2, 3 mo lau hon" — chung bi cat ngang nhieu lan
            // hon trang chinh, chu khong phai vi nang hon.
            // ⇒ DAT LAI lenh render thay vi bo. Co tran kContNullRetryMax de khong lap vo tan.
            // 🔴 BO SUNG 2026-08-31: phan biet BI HUY voi THAT BAI.
            // Sau khi chan anh ve do (xem ProgressiveRenderTask), moi lan HUY cung tra ve anh
            // rong. Neu cu the ma dat lai lenh thi lenh dat lai se DANH NHAU voi chinh lenh huy:
            // khung nhin vua bao "trang nay khong con nhin thay, bo di" thi day lai xin render.
            // The he da doi = bi huy co chu y => im lang, de khung nhin tu xin lai khi can.
            if (gen != pageGen->loadRelaxed()) {
                qDebug() << "[perf] cont page=" << idx << "bi HUY (khong phai loi) — khong dat lai";
                return;
            }
            const int nRetry = m_contNullRetry.value(idx, 0);
            if (nRetry < kContNullRetryMax) {
                m_contNullRetry[idx] = nRetry + 1;
                qDebug() << "[perf] cont anh RONG page=" << idx
                         << "— dat lai lan" << (nRetry + 1) << "/" << kContNullRetryMax;
                if (!m_closing.load()) {  // L22b: như trên — không post khi đang đóng tab
                    const auto retryContext = trstartup::dispatch::capture(this, m_doc, nullptr,
                        idx, gen, pageGen.get());
                    trstartup::dispatch::mark("renderer-cont-retry", "enqueue", retryContext);
                    QMetaObject::invokeMethod(this, [this, idx, scale, retryContext]{
                        trstartup::dispatch::Scope timing("renderer-cont-retry", retryContext);
                        requestPageForContinuous(idx, scale);
                    }, Qt::QueuedConnection);
                }
            } else {
                qDebug() << "[perf] cont drop page=" << idx << "reason=nullResult (het luot thu lai)";
            }
            return;
        }
        m_contNullRetry.remove(idx);   // thanh cong => xoa bo dem thu lai
        const bool stale = gen != pageGen->loadRelaxed();
        if (stale) {
            // Layout may change after completion; edited pages and changed layers cannot reuse those pixels.
            const bool currentAnnots = m_pageAnnotRender.value(pageIndex, true);
            if (pageAnnotDirty(pageIndex) || renderAnnots != currentAnnots
                || hideOwn != (currentAnnots && pageAnnotOverlayOf(pageIndex))) return;
            // 🔴 SUA 2026-08-31 — GOC CUA "trang quai vat cho mai khong hien".
            // Do duoc tren trang 2,54 trieu doi tuong: render XONG sau 6.173 ms nhung ket qua
            // bi vut ca 2 luot (genMismatchMid + genStale), KHONG luot nao toi man hinh.
            // Trang mat 6 giay thi trong 6 giay do chi can MOT su kien tang the he (cuon nhe,
            // dung thumbnail, doi tab) la mat trang cong — roi lam lai, roi lai mat.
            // NHUNG PIXEL VAN DUNG: noi dung trang khong doi, chi thu tu uu tien doi.
            // => KHONG vut nua. CAT VAO BO DEM de lan sau hoi toi la co ngay.
            // Van khong phat continuousPageReady (vi yeu cau da cu), chi giu lai cong suc.
            if (!img.isNull() && !m_cache.contains(pageIndex)) {
                m_cacheBytes += static_cast<qint64>(img.sizeInBytes());
                s_globalCacheBytes.fetch_add(static_cast<qint64>(img.sizeInBytes()));
                trstartup::dispatch::mark("renderer-cont-cache-insert", "begin", callbackContext);
                m_cache.insert(pageIndex, img);
                trstartup::dispatch::mark("renderer-cont-cache-insert", "end", callbackContext);
                qDebug() << "[perf] cont genStale — GIU vao bo dem page=" << idx
                         << "imgW=" << img.width();
                trstartup::dispatch::Scope evictTiming("renderer-cont-evict", callbackContext);
                evictCache();
            } else {
                qDebug() << "[perf] cont drop page=" << idx << "reason=genStale";
            }
        } else {
            // 🔴 LƯỢT 31b: THAY ảnh cũ bằng ảnh vừa vẽ (cacheInsert tự trừ size cũ). Bản cũ
            // `if (!contains)` giữ ảnh tạm 357px từ lần mở lại ⇒ hit mem kế tiếp phát lại
            // ảnh mờ đè lên ảnh net vừa về.
            trstartup::dispatch::mark("renderer-cont-cache-insert", "begin", callbackContext);
            cacheInsert(pageIndex, img);
            trstartup::dispatch::mark("renderer-cont-cache-insert", "end", callbackContext);
            qDebug() << "[perf] cache add page=" << pageIndex
                     << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                     << "pages(tab)=" << m_cache.size();
            trstartup::dispatch::Scope evictTiming("renderer-cont-evict", callbackContext);
            evictCache();
        }

        // 🔴 CHOT 2026-08-31: View Fast render o scale zoom (vd 274px) — KHONG duoc ghi
        // vao o CacheZoom::Full, vi lan doc sau se tuong do la anh day du 4000px.
        // Day chinh la co che DAU DOC cache: mot lan render hong la hong VINH VIEN
        // tren dia, sua code cung khong cuu duoc cho toi khi xoa file cache.
        // 🔴 SUA 2026-08-31 (lan 2): truoc day so voi kFullRenderMaxPx*0.9 = 3600px. Sau khi
        // chuyen sang siet theo DPI thi o 75 DPI trang A0 chi 2480px => chot NAY CHAN SACH
        // viec ghi dem, moi lan mo lai phai render lai tu dau. Phai so voi KY VONG theo DPI.
        const int outLong = qMax(img.width(), img.height());
        trstartup::dispatch::mark("renderer-cont-page-size", "begin", callbackContext);
        const QSizeF fullSz = m_doc ? m_doc->pageSize(pageIndex) : QSizeF();
        trstartup::dispatch::mark("renderer-cont-page-size", "end", callbackContext);
        // O Full chi nhan anh DAY DU theo tran cua chinh trang nay (fullQCapPx).
        const bool fullQualityImg = outLong >= int(fullQCapPx(pageIndex, qMax(fullSz.width(), fullSz.height())) * 0.9);
        if (!fullQualityImg)
            qDebug() << "[cache] KHONG ghi dia page=" << pageIndex
                     << "canhDai=" << outLong << "(chua du chat luong day du)";
        if (fullQualityImg && !m_contentChangedPages.contains(pageIndex) && !m_closing.load() && m_tileCache && m_tileCache->isOpen() && !m_writingCache.contains(pageIndex)) {
            m_writingCache.insert(pageIndex);
            QImage cacheImg = img;
            auto* watcher = new QFutureWatcher<void>(this);
            connect(watcher, &QFutureWatcher<void>::finished, this,
                    [this, watcher, pageIndex, callbackContext]() {
                trstartup::dispatch::Scope timing("renderer-cont-cache-write-finished", callbackContext);
                m_writingCache.remove(pageIndex);
                watcher->deleteLater();
            });
            watcher->setFuture(QtConcurrent::run([tc = m_tileCache, pageIndex, cacheImg]() {
                tc->writePage(pageIndex, CacheZoom::Full, cacheImg);
            }));
        }

        if (stale) return;
        qDebug() << "[perf] cont render done page=" << idx;
        // 🔴 LƯỢT 31b: phát scale THẬT của ảnh vừa vẽ. `renderedScale` chốt lúc dispatch
        // (pageObjectCount có thể còn 0 → 4000px), còn task đã tự tính lại trần sau
        // pre-count (trang 2,18M object → ~1240px) ⇒ nhãn cũ phình to ảnh thật.
        const double doneLong = qMax(fullSz.width(), fullSz.height());
        const double doneScale = doneLong > 0 ? double(outLong) / doneLong : renderedScale;
        noteFirstFrame();
        trstartup::dispatch::Scope publishTiming("renderer-cont-publish", callbackContext);
        emit continuousPageReady(idx, img, doneScale, content ? content->contentHash() : tr::kOriginalContentHash, annotRev);
    });

    connect(ptask, &ProgressiveRenderTask::pagePartial, this,
            [this,pageGen,gen,content,callbackContext](int idx, double sc, QImage img) {
        trstartup::dispatch::Scope timing("renderer-cont-partial", callbackContext);
        if(pageGen->loadRelaxed()!=gen || pageContent(idx)!=content)return;
        emit pagePartial(idx, sc, img);
    });

    qDebug() << "[perf] cont render start page=" << pageIndex
             << "renderScale=" << renderedScale << "zoom=" << scale
             << (m_continuousUseZoomScale ? "(fast)" : "(quality)");
    if (pageIndex == 0) trstartup::mark("page-zero-render-queued");
    if (pageIndex == 0 && trstartup::enabled())
        qDebug() << "[startup-render] before-start active=" << m_mainPool.activeThreadCount()
                 << "max=" << m_mainPool.maxThreadCount()
                 << "priority=" << int(m_mainPool.threadPriority());
    trstartup::dispatch::mark("renderer-cont-task", "submit", callbackContext);
    m_mainPool.start(ptask, 5);
    if (pageIndex == 0 && trstartup::enabled()) {
        qDebug() << "[startup-render] after-start active=" << m_mainPool.activeThreadCount()
                 << "max=" << m_mainPool.maxThreadCount();
        QTimer::singleShot(500, this, [this] {
            qDebug() << "[startup-render] at500ms active=" << m_mainPool.activeThreadCount()
                     << "max=" << m_mainPool.maxThreadCount()
                     << "admitted=" << m_continuousRunning.load()
                     << "closing=" << m_closing.load();
        });
    }
}

void PdfRenderer::requestTiles(int page, double scale, QRect /*viewportPx*/) {
    if (!m_doc || !m_doc->isOpen()) return;
    // Tile path removed: full-page render at kFullRenderMaxPx serves every
    // zoom level — resolution is free for PDFium (benchmarked: 200px and
    // 4000px both cost ~3.1s on page 4). Tiles only added value for zoom
    // beyond 4000px, but each tile on a heavy page costs the same 3.1s,
    // multiplied by tile count.
    // Keep TileBatchRenderTask / RegionRenderTask and all tile code in
    // case lightweight pages need deep-zoom tiles in the future.
    requestPage(page, scale);
}

void PdfRenderer::preloadAdjacent(int pageIndex, double scale) {
    if (!m_doc || !m_doc->isOpen()) return;
    // Dang render trang chinh o chat luong day du -> KHONG preload, se cuop khoa cua no.
    if (m_fullRenderRunning) {
        qDebug() << "[perf] preload SKIP (full render dang chay) page=" << pageIndex;
        return;
    }
    int total = m_doc->pageCount();
    // Preload only 1 page each side (each full 4000px render costs ~4.4s on heavy pages)
    for (int delta : {1, -1}) {
        int idx = pageIndex + delta;
        if (idx < 0 || idx >= total) continue;
        if (m_cache.contains(idx)) continue;
        if (pageObjectCount(idx) > 400000) continue;
        qint64 pendKey = pendingCacheKey(idx, true);
        if (m_pendingRequests.contains(pendKey)) {
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_pendingRequests.value(pendKey) < 30000) continue;
            m_pendingRequests.remove(pendKey);
        }
        m_pendingRequests.insert(pendKey, QDateTime::currentMSecsSinceEpoch());
        int gen = m_generation->loadRelaxed();
        RenderRequest req{idx, 1.0, false, true, gen};
        const auto content=pageContent(idx);
        // VIỆC 2 (SPEC_VIEWFAST 2026-08-31): trang nặng (hoặc chưa đếm → giả định nặng)
        // không được giữ khoá pdfium cả cục — dùng ProgressiveRenderTask nhả khoá từng lát.
        if (isHeavyPage(idx)) {
            if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[heavytask] site=D-preload page=" << idx << "scale=" << scale;
            auto* ptask = new ProgressiveRenderTask(this, m_doc, req, this,
                                                     m_generation);
            connect(ptask, &ProgressiveRenderTask::finished, this,
                    [this, idx, content](int /*idx2*/, QImage img) {
                if(pageContent(idx)!=content)return;
                qint64 fk = pendingCacheKey(idx, true);
                m_pendingRequests.remove(fk);
                if (!img.isNull() && !m_cache.contains(idx)) {
                    m_cacheBytes += static_cast<qint64>(img.sizeInBytes());
                    s_globalCacheBytes.fetch_add(static_cast<qint64>(img.sizeInBytes()));
                    m_cache.insert(idx, img);
                    qDebug() << "[perf] cache add page=" << idx
                             << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                             << "pages(tab)=" << m_cache.size();
                    evictCache();
                }
            });
            connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::setPageObjectCount);
            connect(ptask, &ProgressiveRenderTask::pageObjectCount, this, &PdfRenderer::objectCountReady);
            m_thumbPool.start(ptask, 0);
            continue;
        }
        auto* task = new PageRenderTask(this, m_doc, req, this,
                                        m_generation);
        connect(task, &PageRenderTask::finished, this,
                [this, idx, content](int /*idx2*/, QImage img) {
            if(pageContent(idx)!=content)return;
            qint64 fk = pendingCacheKey(idx, true);
            m_pendingRequests.remove(fk);
            if (!img.isNull() && !m_cache.contains(idx)) {
                m_cacheBytes += static_cast<qint64>(img.sizeInBytes());
                s_globalCacheBytes.fetch_add(static_cast<qint64>(img.sizeInBytes()));
                m_cache.insert(idx, img);
                qDebug() << "[perf] cache add page=" << idx
                         << "global=" << (s_globalCacheBytes.load() / 1048576) << "MB"
                         << "pages(tab)=" << m_cache.size();
                evictCache();
            }
        });
        connect(task, &PageRenderTask::pageObjectCount, this, &PdfRenderer::setPageObjectCount);
        connect(task, &PageRenderTask::pageObjectCount, this, &PdfRenderer::objectCountReady);
        m_thumbPool.start(task, 0);
    }
}

void PdfRenderer::clearCache() {
    m_generation->fetchAndAddOrdered(1);
    m_fullRenderGen->fetchAndAddOrdered(1);
    m_progressiveGen->fetchAndAddOrdered(1);
    m_continuousGen->fetchAndAddOrdered(1);
    m_tileGeneration->fetchAndAddOrdered(1);
    for (auto& kv : m_contPageGen) kv->fetchAndAddOrdered(1);
    m_contPageGen.clear();
    m_continuousQueue.clear();
    s_globalCacheBytes.fetch_sub(m_cacheBytes);
    m_cacheBytes = 0;
    m_cache.clear();
    m_tileCacheInMem.clear();
    m_tileCacheBytes = 0;
    m_pendingTiles.clear();
    m_regionCache.clear();
    m_regionOrder.clear();
    m_regionCacheBytes = 0;
    { QMutexLocker lk(&m_pageObjectMx); m_pageObjectCount.clear(); }
    m_pageAnnotOverlay.clear();
    m_suppressedFullQuality.clear();
    m_fullRenderRunning = false;
}

void PdfRenderer::trimImageCaches() {
    s_globalCacheBytes.fetch_sub(m_cacheBytes);
    m_cacheBytes = 0;
    m_cache.clear();
    m_tileCacheInMem.clear();
    m_tileCacheBytes = 0;
    m_regionCache.clear();
    m_regionOrder.clear();
    m_regionCacheBytes = 0;
}

void PdfRenderer::trimIdlePool() {
    m_mainPool.start(QRunnable::create([this] {
        QMutexLocker lock(&m_handlePoolMutex);
        for (const auto& slot : m_handlePool)
            if (slot.inUse) return;   // co nguoi muon: de lan sau, KHONG dong doc dang dung
        // r8 M10: tab nen cung tra FPDF_PAGE trong PageCache (trang ban ve nang giu hang chuc MB/trang; entry dang muon/borrow duoc bo qua)
        if (m_doc && m_doc->raw()) { BoundedPdfiumLock plock(__FILE__, __LINE__); PageCache::trimDocument(m_doc->raw(), 40); }
        for (auto& slot : m_handlePool) {
            if (!slot.doc) continue;
            PdfCloseTrace::docCloseBegin(slot.doc, "PdfRenderer::trimIdlePool");
            {
                BoundedPdfiumLock plock(__FILE__, __LINE__);
                formEnvForgetDocument(slot.doc);   // UX35-vang: env dai han cua doc nay phai Exit truoc
                FPDF_CloseDocument(slot.doc); g_pdfiumPoolClose.fetchAndAddOrdered(1);
            }
            PdfCloseTrace::docCloseDone(slot.doc, "PdfRenderer::trimIdlePool");
            slot.doc = nullptr;
        }
        m_handlePool.clear();   // rong => borrowPoolHandle() dung lai lazily
    }));
}

void PdfRenderer::releasePageImage(int pageIndex) {
    auto it = m_cache.find(pageIndex);
    if (it != m_cache.end()) {
        qint64 sz = static_cast<qint64>(it.value().sizeInBytes());
        m_cacheBytes -= sz;
        s_globalCacheBytes.fetch_sub(sz);
        m_cache.erase(it);
    }
}

void PdfRenderer::invalidatePage(int pageIndex) {
    releasePageImage(pageIndex);
    for (auto rit = m_regionCache.begin(); rit != m_regionCache.end(); ) {
        if (rit.key().page == pageIndex) {
            m_regionCacheBytes -= rit->img.sizeInBytes();
            m_regionOrder.removeAll(rit.key());
            rit = m_regionCache.erase(rit);
        } else ++rit;
    }
    { QMutexLocker lk(&m_pageObjectMx); m_pageObjectCount.remove(pageIndex); }
    m_generation->fetchAndAddOrdered(1);
    m_fullRenderGen->fetchAndAddOrdered(1);
    m_progressiveGen->fetchAndAddOrdered(1);
    // DE 25/12 muc 1 B2.6: yeu cau vung dang bay cua TRANG KHAC khong bi huy (chi tang gen khi dung trang nay).
    if (m_regionInFlightPage == pageIndex || m_regionInFlightPage < 0) {
        m_regionGeneration->fetchAndAddOrdered(1);
        m_regionInFlightPage = -1;
        m_regionPendingPage = -1;
    }
    m_tileGeneration->fetchAndAddOrdered(1);
    cancelContinuousPage(pageIndex);
    m_contPageGen.remove(pageIndex);
    // DE 25/12 muc 1 B2.6: chi bo yeu cau dang cho cua TRANG nay, khong xoa cua trang khac.
    m_pendingRequests.remove(pendingCacheKey(pageIndex, false));
    m_pendingRequests.remove(pendingCacheKey(pageIndex, true));
    m_fullRenderRunning = false;
    if (m_tileCache) m_tileCache->invalidatePage(pageIndex);
}

void PdfRenderer::markPageContentLive(int pageIndex) {
    setContentEditingPage(pageIndex);
    ++m_contentRevisions[pageIndex];
    m_contentPending.insert(pageIndex);
    m_contentChangedPages.insert(pageIndex);
    m_contentStale.insert(pageIndex);
    m_suppressedFullQuality.remove(pageIndex);
}

void PdfRenderer::setPageContent(int pageIndex,QByteArray pdf) {
    setContentEditingPage(pageIndex);
    m_contentStale.remove(pageIndex);
    ++m_contentRevisions[pageIndex];
    m_contentPending.insert(pageIndex);
    if(pdf.isEmpty())m_pageContents.remove(pageIndex);
    else m_pageContents.insert(pageIndex,RenderPageContent::create(std::move(pdf)));
    // B2 chan doan (TR_B2_STASH=1): ghi bang chung cho Undo ve trang goc — bytes co rong khong, bam bao nhieu.
    static const bool b2Log = qEnvironmentVariableIsSet("TR_B2_STASH");
    if (b2Log)
        qDebug().noquote() << "[b2] setPageContent page=" << pageIndex << "rong=" << !m_pageContents.contains(pageIndex)
                           << "hash=" << QString::number(pageContentHash(pageIndex), 16) << "rev=" << m_contentRevisions.value(pageIndex);
    m_contentChangedPages.insert(pageIndex);
    m_suppressedFullQuality.remove(pageIndex);
    invalidatePage(pageIndex);
}

bool PdfRenderer::deferStaleRequest(int pageIndex, std::function<void()> replay) {
    // Without a builder nothing would ever apply bytes: keep the old display path (no deferral).
    if (!m_pageContentBuilder || !m_contentStale.contains(pageIndex)) return false;
    m_staleReplay.insert(pageIndex, std::move(replay));
    requestPageContentBuild(pageIndex);
    return true;
}

void PdfRenderer::setPageContentBuilder(PageContentBuilder builder) {
    if (!builder) { m_pageContentBuilder = nullptr; return; }
    // Synchronous builders keep their contract: wrap them so the async path runs them inline on the pool.
    m_pageContentBuilder = [builder=std::move(builder)](int page, std::function<void(QByteArray)> done) {
        (void)QtConcurrent::run([builder,page,done]{ done(builder(page)); });
    };
}

static constexpr int kMaxContentBuildTries = 20;   // E6 2o: refused builds retried this many times
static constexpr int kContentBuildRetryMs = 50;

bool PdfRenderer::requestPageContentBuild(int pageIndex) {
    if (!m_pageContentBuilder) return false;
    if (m_contentBuildRunning.contains(pageIndex)) return true;
    m_contentBuildRunning.insert(pageIndex);
    // Builder runs on the global pool. The result comes back as a queued call on this renderer's thread;
    // a renderer destroyed meanwhile is detected by the QPointer and the bytes are dropped.
    QPointer<PdfRenderer> self(this);
    const auto builder = m_pageContentBuilder;
    auto finish = [self, pageIndex](QByteArray bytes) {
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, pageIndex, bytes] {
            if (!self) return;
            self->m_contentBuildRunning.remove(pageIndex);
            // E6 step 2o: an empty result is a refused/failed build (e.g. the edit worker was busy). Keep the
            // deferred request and retry a bounded number of times; only then give up (page stays stale).
            if (bytes.isEmpty()) {
                // DE 23/12 06h (muc 1, chan doan): moi lan builder tra rong (bi tu choi/that bai) duoc ghi lai, kem so lan da thu.
                tr::editphase::mark("content-build-empty",0,0,pageIndex,uint(self->m_contentBuildTries.value(pageIndex)));
                const int tries = ++self->m_contentBuildTries[pageIndex];
                if (tries < kMaxContentBuildTries && self->m_staleReplay.contains(pageIndex)) {
                    QTimer::singleShot(kContentBuildRetryMs, self.data(), [self, pageIndex] {
                        if (self && self->m_staleReplay.contains(pageIndex)) self->requestPageContentBuild(pageIndex);
                    });
                } else {
                    // T4: het luot thu thi tra trang ve duong hien thi cu; khong de m_contentStale ket mai.
                    self->m_staleReplay.remove(pageIndex);
                    self->m_contentBuildTries.remove(pageIndex);
                    self->m_contentStale.remove(pageIndex);
                    // DE 24/12 22h35 (B2): het luot ⇒ van bao UI de khong cho noi dung mai (m_contentAwait).
                    emit self->pageContentApplied(pageIndex);
                }
                return;
            }
            self->m_contentBuildTries.remove(pageIndex);
            self->setPageContent(pageIndex, bytes);
            // E6 step 3: bytes applied here synchronously; acknowledge the revision just set (as MainWindow does).
            self->acknowledgeContentBytes(pageIndex, self->contentRevision(pageIndex));
            emit self->pageContentApplied(pageIndex);
            if (auto replay = self->m_staleReplay.take(pageIndex)) replay();
        }, Qt::QueuedConnection);
    };
    // E6 step 2m: the async builder is started on this (UI) thread; it must return quickly and report via finish.
    builder(pageIndex, finish);
    return true;
}

void PdfRenderer::setCurrentPage(int page) {
    m_currentPage = page;
    // 0928: đánh dấu trang hiển thị — mọi việc PDFium của trang này được quyền
    // ưu tiên trên khoá chung, việc nền (thumbnail/OCR) phải nhường.
    m_urgentPage.store(page, std::memory_order_release);
    // 🔴 LƯỢT 31 (A3): Single — cửa sổ = đúng trang này (ContinuousView sẽ ghi đè
    // window thật khi ở chế độ Continuous).
    m_vpFirst.store(page, std::memory_order_relaxed);
    m_vpLast.store(page,  std::memory_order_relaxed);
}

void PdfRenderer::setViewportRange(int first, int last) {
    m_vpFirst.store(first, std::memory_order_relaxed);
    m_vpLast.store(last, std::memory_order_relaxed);
    evictCache();
    for (auto it = m_regionCache.begin(); it != m_regionCache.end();) {
        if (it.key().page >= first && it.key().page <= last) { ++it; continue; }
        m_regionCacheBytes -= it->img.sizeInBytes();
        m_regionOrder.removeAll(it.key());
        it = m_regionCache.erase(it);
    }
}

void PdfRenderer::setTileCache(std::shared_ptr<TileCacheFile> cache) { m_tileCache = std::move(cache); }
