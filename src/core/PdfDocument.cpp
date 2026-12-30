#include "PdfDocument.h"
#include "PdfiumLock.h"
#include "StartupTiming.h"
#include "OcrTextLayer.h"
#include "PageCache.h"
#include "PdfRenderer.h"
#include "PdfiumLock.h"
#include "PdfViewRotate.h"
#include "TileCacheFile.h"
#include <QCoreApplication>
#include <QDir>
#include <QAtomicInteger>
#include "DocTaskGate.h"
#include <QMutex>
#include <QDebug>
#include <QThreadPool>
#include <utility>
#include <fpdf_text.h>
#include <fpdf_transformpage.h>

#ifndef _WIN32
#include <QFile>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#endif

// Serializes FPDF_LoadCustomDocument / FPDF_LoadDocument / FPDF_CloseDocument
// (PDFium document-level operations have internal global state).
QMutex s_pdfiumMutex;
QAtomicInteger<int> g_pdfiumDocOpen{0},  g_pdfiumDocClose{0};
QAtomicInteger<int> g_pdfiumPoolOpen{0}, g_pdfiumPoolClose{0};
QAtomicInteger<int> g_pdfiumPageOpen{0}, g_pdfiumPageClose{0};
QAtomicInteger<qint64> g_gpuTexBytes{0};
QAtomicInteger<int>    g_gpuTexAlive{0};

// ══════════════════════════════════════════════════════════════════════════════
// 🔴 TR-RC3 (mục 6.5) — HÂM NÓNG (read-ahead) VÙNG mmap NGAY SAU KHI MỞ TỆP.
// ══════════════════════════════════════════════════════════════════════════════
// ĐO ĐƯỢC: lượt vẽ ĐẦU TIÊN của một tệp vừa mở có lúc giữ khoá PDFium 7–8 s
// (`[lockhold] ms= 7834 / 8422 / 9744 at ProgressiveRenderTask::Start`), trong khi
// CÙNG bản dựng, CÙNG tệp ở lượt khác chỉ 0,5–2 s. Đối chứng quyết định: đặt
// TORREADER_SLICE_MS=1 (mọi lát 1 ms) thì lời gọi đó VẪN giữ 7 056 ms ⇒ không phải
// "lát quá dài" mà là MỘT pha KHÔNG CẮT ĐƯỢC của PDFium (parse nội dung + giải mã
// ảnh của lượt vẽ đầu).
// Trong pha đó PDFium đọc qua vùng mmap ⇒ mỗi trang bộ nhớ chưa nằm trong cache của
// OS là một page fault. Trên máy đang chạy AV/OneDrive, page fault đầu tiên của tệp
// có thể chặn vài giây — và nó nằm TRONG khoá PDFium toàn cục.
// Vì vậy: ngay sau khi mmap xong, yêu cầu OS ĐỌC TRƯỚC toàn bộ vùng (một lời gọi
// bất đồng bộ, KHÔNG giữ khoá nào). Page fault của PDFium sau đó là hit.
#ifdef _WIN32
typedef BOOL (WINAPI* TrPrefetchVirtualMemoryFn)(HANDLE, ULONG_PTR,
                                                 struct _WIN32_MEMORY_RANGE_ENTRY*, ULONG);
static void trPrefaultMmap(const void* view, qint64 size) {
    if (!view || size <= 0) return;
    static TrPrefetchVirtualMemoryFn fn = [] {
        return reinterpret_cast<TrPrefetchVirtualMemoryFn>(
            ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "PrefetchVirtualMemory"));
    }();
    if (!fn) return;                       // Win7: khong co API, bo qua (khong sao)
    struct _WIN32_MEMORY_RANGE_ENTRY e;
    e.VirtualAddress = const_cast<void*>(view);
    e.NumberOfBytes  = static_cast<SIZE_T>(size);
    fn(::GetCurrentProcess(), 1, &e, 0);
}
#else
static void trPrefaultMmap(const void* view, qint64 size) {
    if (!view || size <= 0) return;
    // POSIX: MADV_WILLNEED = " sap dung, nap truoc" (khong chan, khong khoa).
    ::madvise(const_cast<void*>(view), static_cast<size_t>(size), MADV_WILLNEED);
}
#endif

// PDFium requires one-time library init. Guard with static + mutex.
static QMutex s_initMutex;
static int s_refCount = 0;
static bool s_libInited = false;   // DE 28/12 muc 1: co the bo qua FPDF_DestroyLibrary ⇒ khong init lai

static void ensureInit() {
    QMutexLocker lock(&s_initMutex);
    if (s_refCount++ == 0 && !s_libInited) {
        trstartup::Scope timing("pdfium-library-init");
        FPDF_LIBRARY_CONFIG config{};
        config.version          = 2;
        config.m_pUserFontPaths = nullptr;
        config.m_pIsolate       = nullptr;
        config.m_v8EmbedderSlot = 0;
        FPDF_InitLibraryWithConfig(&config);
        s_libInited = true;
    }
}

QMutex& PdfDocument::pdfiumGlobalMutex() { return s_pdfiumMutex; }

static void ensureDestroy() {
    QMutexLocker lock(&s_initMutex);
    if (--s_refCount != 0) return;
    // 0927 LƯỢT 8: trả về gọi THẬT. Lượt 2 đã bỏ qua `FPDF_DestroyLibrary` khi còn
    // tài liệu sống để né CHECK — nhưng đó là giấu lỗi bằng cách không dọn: 12 doc của
    // pool cùng buffer mmap bị bỏ rơi mỗi lần đóng tab, và thư viện không bao giờ được
    // hủy. Nay thứ tự teardown đã đúng (MainWindow::shutdownTab → ~PdfRenderer đóng doc
    // pool → ~PdfDocument đóng doc chính → unmap) nên tới đây phải luôn là 0.
    // DE 28/12 (muc 1, sap pdfium.dll+0x252CF3): log cho thay FPDF_DestroyLibrary chay trong khi luong
    // khac van goi pdfium (crash xay ra SAU LIB-DESTROY-DONE). Nen chi huy khi (a) khong con tai lieu song
    // va (b) khong luong nao dang giu s_pdfiumMutex. Khong khoa cung: PdfT3 goi libRelease khi con giu
    // s_pdfiumMutex, khoa cung se deadlock. Bo qua huy = thu vien song den khi thoat app (an toan).
    const int live = PdfCloseTrace::liveDocs();
    if (live > 0) {
        PdfCloseTrace::note("LIB-DESTROY-CON",
            QStringLiteral("conTaiLieuSong=%1 — bo qua FPDF_DestroyLibrary").arg(live));
        return;
    }
    if (!s_pdfiumMutex.tryLock(0)) {
        PdfCloseTrace::note("LIB-DESTROY-SKIP", QStringLiteral("khoa PDFium dang ban — bo qua FPDF_DestroyLibrary"));
        return;
    }
    // DE 28/12 muc 1: KHONG huy thu vien giua doi app. Sap pdfium.dll+0x252CF3 xay ra SAU
    // LIB-DESTROY-DONE (luong nen van goi pdfium sau khi thu vien bi huy). Giu thu vien song
    // den khi thoat app; ensureInit thay s_libInited=true nen khong init lai.
    PdfCloseTrace::note("LIB-DESTROY-SKIP", QStringLiteral("refCount=0 — giu FPDF_DestroyLibrary den khi thoat app"));
    s_pdfiumMutex.unlock();
}

void PdfDocument::libAddRef()  { ensureInit(); }
void PdfDocument::libRelease() { ensureDestroy(); }
void PdfDocument::editUrgentBegin() { g_pdfiumUrgentCounter().fetch_add(1, std::memory_order_acq_rel); }
void PdfDocument::editUrgentEnd()   { g_pdfiumUrgentCounter().fetch_sub(1, std::memory_order_acq_rel); }

// 0928 LƯỢT 25 — THÍ NGHIỆM (TORREADER_REINIT_IDLE=1, mac dinh TAT):
// Hủy + khởi động lại PDFium khi khong con tai lieu nao mo, de do xem state toan
// cuc cua PDFium (CPDF_PageModule, font/glyph cache...) co phinh to qua cac lap
// khong (lap 2 docMo=0 RSS 444-624MB vs 106MB lap 1). Goi tren LUONG GIAO DIEN,
// duoi s_pdfiumMutex. An toan ve handle: PageCache::forgetDocument +
// OcrTextLayer::forgetDocument + pool docs dong theo tai lieu, nen khi
// refCount==1 khong con FPDF_DOCUMENT/FPDF_PAGE/FPDF_FONT song ngoai tru
// m_orphanPoolDocs (duoc ensureDestroy dong ho) — do la cung duong app thoat
// van chay hang ngay, nay chi la chay som khi rảnh.
bool PdfDocument::libReinitIdle() {
    // DE 28/12 muc 1: tat han — FPDF_DestroyLibrary khi tai lieu van song gay sap pdfium.
    // Thu nghiem cu (huy + init lai) bi bo; khong con duong nao goi FPDF_DestroyLibrary giua doi app.
    return false;
}

PdfDocument::PdfDocument() { ensureInit(); }

PdfDocument::~PdfDocument() {
    close();
    if (m_doc) {
        // The bounded close left borrowers alive. Transfer the document, its
        // mapped bytes and a library reference to a new owner; dropping only the
        // library reference here destroyed PDFium beneath those workers (LOI-21).
        auto pending = std::make_shared<PdfDocument>();
        pending->m_doc = std::exchange(m_doc, nullptr);
        pending->m_mapView = std::exchange(m_mapView, nullptr);
        pending->m_fileSize = std::exchange(m_fileSize, 0);
        pending->m_shadowPath = std::move(m_shadowPath);
#ifdef _WIN32
        pending->m_mapHandle = std::exchange(m_mapHandle, nullptr);
        pending->m_fileHandle = std::exchange(m_fileHandle, INVALID_HANDLE_VALUE);
#else
        pending->m_fileFd = std::exchange(m_fileFd, -1);
#endif
        PdfCloseTrace::note("DOC-CLOSE-DEFER",
            QStringLiteral("doc=%1 retained until its background tasks finish")
                .arg(reinterpret_cast<quintptr>(pending->m_doc), 0, 16));
        trdoc::whenIdle(pending->m_doc, [pending] {
            // No waiting worker, UI event loop or expired QObject is needed.
            // The ordinary destructor closes caches/doc, unmaps the file, then
            // releases PDFium after the final borrower has returned its page.
            QThreadPool::globalInstance()->start([pending] {});
        });
    }
    ensureDestroy();
}

// ── open ──────────────────────────────────────────────────────────────────────
bool PdfDocument::open(const QString& filePath, const QString& password) {
    close();
    static QAtomicInteger<int> s_shadowSeq{0};
    QElapsedTimer tOpenStep; tOpenStep.start();   // T3: do thoi gian mo tai lieu tren luong giao dien (log [opentime])
    QString src = filePath;
    QVector<int> orig;
    TileCacheFile::setRotationSalt(filePath, 0);
    const QString contentSrc = m_viewSrcOnce.isEmpty() ? filePath : m_viewSrcOnce;
    const bool needShadow = m_viewRot || !m_viewSrcOnce.isEmpty();
    m_viewSrcOnce.clear();
    if (needShadow) {
        // Xoay HIEN THI: mo tu ban sao tam co /Rotate cong them; luc luu se tra /Rotate ve nhu cu (xem AnnotationManager).
        const QString sh = QDir::tempPath() + QStringLiteral("/torreader_view_%1_%2.pdf")
                               .arg(QCoreApplication::applicationPid()).arg(s_shadowSeq.fetchAndAddOrdered(1));
        QString err;
        if (PdfViewRotate::makeRotatedCopy(contentSrc, sh, password.toUtf8(), m_viewRot, &orig, &err)) {
            src = sh;
            m_shadowPath = sh;
            TileCacheFile::setRotationSalt(filePath, m_viewRot);   // cache tren dia khong lan voi ban chua xoay
        } else {
            qWarning().noquote() << "[rotateview] khong tao duoc ban xoay:" << err << "- mo khong xoay";
            m_viewRot = 0;
            src = contentSrc;   // van mo noi dung hien tai (khong xoay)
        }
    }
    const bool ok = openFrom(src, password);
    qDebug().noquote() << "[opentime] openFrom ms=" << tOpenStep.elapsed() << "file=" << src;
    if (ok) {
        m_filePath = filePath;   // danh tinh tai lieu van la tep that, du noi dung lay tu ban sao tam
        m_password = password.toUtf8();
        BoundedPdfiumLock lock(__FILE__, __LINE__);
        m_contentEditingAllowed = FPDF_GetSecurityHandlerRevision(m_doc) < 0
            || (FPDF_GetDocPermissions(m_doc) & (1UL << 3)) != 0;
    }
    if (!m_shadowPath.isEmpty()) {
        if (ok) {
            if (m_viewRot) PdfViewRotate::setRestore(m_doc, {orig, password.toUtf8()});
        } else {
            QFile::remove(m_shadowPath);
            m_shadowPath.clear();
        }
    }
    m_openReady.store(ok, std::memory_order_release);
    return ok;
}

bool PdfDocument::openFrom(const QString& filePath, const QString& password) {
    m_needPassword = false;
    QByteArray pwd = password.toUtf8();

#ifdef _WIN32
    // Prefer memory-mapped loading: PDFium reads data through the OS page cache
    // rather than allocating the whole file in heap. Typical saving: 10-20x RAM.
    std::wstring wpath = filePath.toStdWString();
    // FILE_SHARE_WRITE is required so AnnotationManager can open the same file
    // for writing (FPDF_SaveAsCopy) while this read-only mmap is still active.
    // FILE_SHARE_DELETE only unlocks rename/move in Explorer; delete is still
    // blocked while the file stays memory-mapped.
    m_fileHandle = CreateFileW(wpath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_fileHandle != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz{};
        if (GetFileSizeEx(m_fileHandle, &sz) && sz.QuadPart > 0
            && sz.QuadPart <= static_cast<LONGLONG>(ULONG_MAX))
        {
            m_mapHandle = CreateFileMappingW(m_fileHandle, nullptr,
                                             PAGE_READONLY, 0, 0, nullptr);
            if (m_mapHandle) {
                m_mapView = MapViewOfFile(m_mapHandle, FILE_MAP_READ, 0, 0, 0);
                if (m_mapView) {
                    m_fileSize = sz.QuadPart;
                    {
                        BoundedPdfiumLock lock(__FILE__, __LINE__);
                        m_doc = FPDF_LoadMemDocument64(m_mapView, static_cast<size_t>(sz.QuadPart),   // T14: 64-bit (tep > 2 GB khong tran int)
                                                     pwd.isEmpty() ? nullptr : pwd.constData()); g_pdfiumDocOpen.fetchAndAddOrdered(1);
                        if (m_doc) PdfCloseTrace::docOpen(m_doc, "PdfDocument::open");
                        if (m_doc) {
                            m_pageCount = FPDF_GetPageCount(m_doc);
                            m_pageSizes.resize(m_pageCount);
                            for (int i = 0; i < m_pageCount; ++i) {
                                double w = 0, h = 0;
                                FPDF_GetPageSizeByIndex(m_doc, i, &w, &h);
                                m_pageSizes[i] = {w, h};
                            }
                            m_pageBoxOrigins.fill(QPointF(0.0, 0.0), m_pageCount);
                            m_pageBoxKnown.fill(false, m_pageCount);
                            m_pageRot.fill(-1, m_pageCount);
                        }
                    }
                    if (m_doc) {
                        m_filePath = filePath;
                        trPrefaultMmap(m_mapView, m_fileSize);   // TR-RC3 (6.5): doc truoc, KHONG giu khoa
                        return true;
                    }
                    // PDFium rejected the file; fall through to regular load
                    UnmapViewOfFile(m_mapView); m_mapView   = nullptr;
                }
                CloseHandle(m_mapHandle); m_mapHandle = nullptr;
            }
        }
        CloseHandle(m_fileHandle); m_fileHandle = INVALID_HANDLE_VALUE;
        m_fileSize = 0;
    }
#endif

#ifndef _WIN32
    // Linux mmap path: map the file, then open via FPDF_LoadMemDocument so
    // PdfRenderer's doc pool can create additional FPDF_DOCUMENT handles from
    // the same mapped memory — enabling true parallel rendering.
    m_fileFd = ::open(QFile::encodeName(filePath).constData(), O_RDONLY);
    if (m_fileFd >= 0) {
        struct stat st;
        if (::fstat(m_fileFd, &st) == 0 && st.st_size > 0) {
            m_mapView = ::mmap(nullptr, static_cast<size_t>(st.st_size),
                               PROT_READ, MAP_SHARED, m_fileFd, 0);
            if (m_mapView != MAP_FAILED) {
                m_fileSize = static_cast<unsigned long>(st.st_size);
                {
                    BoundedPdfiumLock lock(__FILE__, __LINE__);
                    m_doc = FPDF_LoadMemDocument64(m_mapView, static_cast<size_t>(st.st_size),   // T14: 64-bit (khong build tren Windows)
                                                 pwd.isEmpty() ? nullptr : pwd.constData()); g_pdfiumDocOpen.fetchAndAddOrdered(1);
                    if (m_doc) PdfCloseTrace::docOpen(m_doc, "PdfDocument::open");
                    if (m_doc) {
                        m_pageCount = FPDF_GetPageCount(m_doc);
                        m_pageSizes.resize(m_pageCount);
                        for (int i = 0; i < m_pageCount; ++i) {
                            double w = 0, h = 0;
                            FPDF_GetPageSizeByIndex(m_doc, i, &w, &h);
                            m_pageSizes[i] = {w, h};
                        }
                        m_pageBoxOrigins.fill(QPointF(0.0, 0.0), m_pageCount);
                        m_pageBoxKnown.fill(false, m_pageCount);
                        m_pageRot.fill(-1, m_pageCount);
                    }
                }
                if (m_doc) {
                    m_filePath = filePath;
                    m_password = pwd;
                    trPrefaultMmap(m_mapView, static_cast<qint64>(m_fileSize));   // TR-RC3 (6.5)
                    return true;
                }
                // PDFium rejected the file; fall through
                ::munmap(m_mapView, m_fileSize);
                m_mapView = nullptr;
                m_fileSize = 0;
            }
        }
        ::close(m_fileFd);
        m_fileFd = -1;
    }
#endif

    // Fallback: FPDF_LoadDocument (loads entire file into PDFium heap)
    QByteArray pathUtf8 = filePath.toUtf8();
    {
        BoundedPdfiumLock lock(__FILE__, __LINE__);
#ifdef _WIN32
        // DE 28/12 muc 3: FILE_SHARE_DELETE de Save (rename) khong bi win32=32 khi nhanh nay chay.
        m_doc = m_sharedFile.load(filePath, pwd.isEmpty() ? nullptr : pwd.constData()); g_pdfiumDocOpen.fetchAndAddOrdered(1);
#else
        m_doc = FPDF_LoadDocument(pathUtf8.constData(),
                                   pwd.isEmpty() ? nullptr : pwd.constData()); g_pdfiumDocOpen.fetchAndAddOrdered(1);
#endif
        if (!m_doc) m_needPassword = (FPDF_GetLastError() == FPDF_ERR_PASSWORD);
        if (m_doc) PdfCloseTrace::docOpen(m_doc, "PdfDocument::open");
        if (m_doc) m_pageCount = FPDF_GetPageCount(m_doc);
    }
    if (m_doc) {
        m_pageSizes.resize(m_pageCount);
        // T14 (GOP 18/12): khong giu s_pdfiumMutex suot ca tep; doc kich thuoc theo lat 256 trang, moi lat khoa rieng
        // de luong GUI xen duoc giua cac lat.
        constexpr int kPageSizeSlice = 256;
        for (int first = 0; first < m_pageCount; first += kPageSizeSlice) {
            BoundedPdfiumLock slice(__FILE__, __LINE__);
            const int end = qMin(first + kPageSizeSlice, m_pageCount);
            for (int i = first; i < end; ++i) {
                double w = 0, h = 0;
                FPDF_GetPageSizeByIndex(m_doc, i, &w, &h);
                m_pageSizes[i] = {w, h};
            }
        }
        m_pageBoxOrigins.fill(QPointF(0.0, 0.0), m_pageCount);
        m_pageBoxKnown.fill(false, m_pageCount);
        m_pageRot.fill(-1, m_pageCount);
    }
    if (!m_doc) return false;
    m_filePath = filePath;
    m_password = pwd;
    return true;
}

// ── close ─────────────────────────────────────────────────────────────────────
bool PdfDocument::adoptFrom(PdfDocument& src) {
    if (&src == this || m_doc || !src.m_doc) return false;
    m_viewRot = src.m_viewRot;
    m_viewSrcOnce = src.m_viewSrcOnce;
    m_shadowPath = src.m_shadowPath;
    m_doc = src.m_doc;
    m_openReady.store(src.m_openReady.exchange(false, std::memory_order_acq_rel), std::memory_order_release);
    m_filePath = src.m_filePath;
    m_password = src.m_password;
    m_needPassword = src.m_needPassword;
    m_contentEditingAllowed = src.m_contentEditingAllowed;
    m_pageCount = src.m_pageCount;
    m_pageSizes = src.m_pageSizes;
    m_pageBoxOrigins = src.m_pageBoxOrigins;
    m_pageBoxKnown = src.m_pageBoxKnown;
    m_pageRot = src.m_pageRot;
    m_mapView = src.m_mapView;
    m_fileSize = src.m_fileSize;
    m_fileAccess = src.m_fileAccess;
#ifdef _WIN32
    m_fileHandle = src.m_fileHandle;
    m_mapHandle = src.m_mapHandle;
    src.m_fileHandle = INVALID_HANDLE_VALUE;
    src.m_mapHandle = nullptr;
#else
    m_fileFd = src.m_fileFd;
    src.m_fileFd = -1;
#endif
    // src giữ lại vỏ rỗng: dtor/close của nó không còn tài nguyên nào để giải phóng.
    src.m_doc = nullptr;
    src.m_mapView = nullptr;
    src.m_fileSize = 0;
    src.m_shadowPath.clear();
    src.m_pageCount = 0;
    src.m_pageSizes.clear();
    src.m_pageBoxOrigins.clear();
    src.m_pageBoxKnown.clear();
    src.m_pageRot.clear();
    return true;
}

std::shared_ptr<PdfDocument> PdfDocument::detachForAsyncClose() {
    if (!m_doc) return nullptr;
    auto retired = std::make_shared<PdfDocument>();
    retired->adoptFrom(*this);   // src (this) rỗng: m_doc, mmap, handle đã chuyển
    m_openReady.store(false, std::memory_order_release);
    m_filePath.clear();
    return retired;
}

void PdfDocument::close() {
    // 🔴🔴 0928 LƯỢT 14 — CHỜ VIỆC NỀN XONG TRƯỚC KHI ĐÓNG (vá 4/4 minidump).
    // Bằng chứng: 4/4 minidump chết trên luồng QtConcurrent trong
    // `VectorLayer::build`, và log mọi lượt crash cho thấy
    //   `DOC-CLOSE-BEGIN … pages=1 texts=1 <<< CON SOT`  rồi SAU ĐÓ vẫn
    //   `[khoa] giu ms=… tai=VectorLayer::build`
    // ⇒ lúc FPDF_CloseDocument chạy, task nền vẫn còn giữ PageBorrow của doc.
    //
    // ⛔ GỌI TRƯỚC `BoundedPdfiumLock` — KHÔNG được giữ s_pdfiumMutex lúc chờ:
    //    task cần chính khoá đó để nhìn thấy cờ huỷ, giữ khoá = tự khoá chết.
    // (a) beginClose() bật cờ huỷ ⇒ task dừng ở ranh giới lát kế tiếp (≤ 40 ms).
    // (b) rồi chờ có trần (3 s). Quá trần ⇒ trả về, KHÔNG đóng doc: rò bộ nhớ
    //     còn hơn đọc vùng đã free (đây là 4/4 minidump).
    if (m_doc) {
        constexpr int kWaitMs = 3000;
        if (!trdoc::beginClose(m_doc, kWaitMs, "PdfDocument::close")) {
            // CỐ TÌNH KHÔNG đóng. Giữ m_doc, giữ mmap, giữ handle pool — tài liệu
            // vẫn sống, chỉ rò tới khi tiến trình thoát. KHÔNG quay lại FPDF_
            // _CloseDocument: đó chính là chỗ sinh crash.
            return;
        }
    }
    m_openReady.store(false, std::memory_order_release);
    BoundedPdfiumLock lock(__FILE__, __LINE__);
    if (m_doc) {
        OcrTextLayer::forgetDocument(m_doc);
        // 🔴 PageCache giu FPDF_PAGE cua doc — phai xoa TRUOC FPDF_CloseDocument
        //    neu khong con tro chet (SPEC_PAGECACHE_CORE muc 2).
        PageCache::forgetDocument(m_doc);
        // UX35-vang 01/11: env form dai han cua tai lieu — Exit DUNG 1 lan o day,
        // TRUOC FPDF_CloseDocument (hop dong PDFium "formInfo must remain valid until
        // the handle is closed"). Truoc day env sinh–huy moi lan ve (4 loi vang owner).
        formEnvForgetDocument(m_doc);
        // [closeorder] 0927: in con tro + so page/textpage/annot CON SOT cua doc nay ngay
        // TRUOC FPDF_CloseDocument. `pages=0 texts=0 annots=0` = sach (an toan). >0 =
        // tai lieu bi pha trong khi con handle muon => chinh la nguon CHECK 0x80000003.
        // LƯỢT 2: tach -BEGIN (truoc) va -DONE (sau) => biet chet O TRONG lenh hay sau.
        PdfCloseTrace::docCloseBegin(m_doc, "PdfDocument::close");
        // 🔴 LƯỢT 14: sau khi `forgetDocument` mà VẪN còn handle mượn ⇒ đã còn ai
        // đó giữ trang/textpage mà SỔ VIỆC NỀN không bắt được (task mở thô FPDF_LoadPage
        // ngoài PageCache, hoặc thread khác ngoài QtConcurrent). Ghi rõ tên lỗi thay
        // vì chỉ hy vọng ai đó đọc trường `pages=` trong log [closeorder].
        const int pLeft = PdfCloseTrace::pages(m_doc);
        const int tLeft = PdfCloseTrace::texts(m_doc);
        if (pLeft > 0 || tLeft > 0)
            qWarning().noquote() << "[dongdoc] LOI con muon trang pages=" << pLeft
                                 << " texts=" << tLeft << " tai=PdfDocument::close";
        PdfViewRotate::clearRestore(m_doc);
        FPDF_CloseDocument(m_doc); g_pdfiumDocClose.fetchAndAddOrdered(1);
        m_sharedFile.close();   // DE 28/12 muc 3: nhanh du phong — dong handle tep SAU FPDF_CloseDocument
        PdfCloseTrace::docCloseDone(m_doc, "PdfDocument::close");
        // 0928 LƯỢT 14: xoá sổ việc nền + CỜ HUỶ của doc vừa đóng. Bắt buộc: cùng
        // địa chỉ FPDF_DOCUMENT có thể được cấp lại ngay cho lần mở sau (open()
        // gọi close() rồi load lại), và cờ huỷ sót lại sẽ giết ngay mọi task của
        // lần mở mới.
        trdoc::forget(m_doc);
        m_doc = nullptr;
        m_filePath.clear();
        m_pageCount = 0;
        m_pageSizes.clear();
        m_pageBoxOrigins.clear();
        m_pageBoxKnown.clear();
        m_pageRot.clear();
    }
    // [closeorder] 0927: MMAP — bao nhieu FPDF_DOCUMENT con SONG (doc do pool cua
    // PdfRenderer mo bang FPDF_LoadMemDocument tren cung m_doc->mmapData()). Neu
    // con >0 thi bo dem o duoi se thanh vung ma pool doc chua FPDF_CloseDocument.
    if (m_mapView)
        PdfCloseTrace::note("MMAP-UNMAP",
            QStringLiteral("tai=PdfDocument::close taiLieuConSongChungBuffer=%1").arg(PdfCloseTrace::liveDocs()));
#ifdef _WIN32
    if (m_mapView)  { UnmapViewOfFile(m_mapView);  m_mapView  = nullptr; }
    if (m_mapHandle){ CloseHandle(m_mapHandle);    m_mapHandle = nullptr; }
    if (m_fileHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(m_fileHandle);
        m_fileHandle = INVALID_HANDLE_VALUE;
    }
#else
    if (m_mapView)  { ::munmap(m_mapView, m_fileSize); m_mapView  = nullptr; }
    if (m_fileFd >= 0) { ::close(m_fileFd); m_fileFd = -1; }
#endif
    m_fileSize = 0;
    m_password.clear();
    m_contentEditingAllowed = false;
    if (!m_shadowPath.isEmpty()) { QFile::remove(m_shadowPath); m_shadowPath.clear(); }   // ban sao xoay tam (da go anh xa)
}

// ── Metadata helpers ──────────────────────────────────────────────────────────

int PdfDocument::pageCount() const { return m_pageCount; }

QSizeF PdfDocument::pageSize(int pageIndex) const {
    QMutexLocker lk(&m_sizesMutex);
    if (pageIndex < 0 || pageIndex >= m_pageSizes.size()) {
        qDebug() << "[PdfDoc] pageSize(" << pageIndex << ") OUT OF RANGE, total=" << m_pageSizes.size();
        return {};
    }
    // T14 (GOP 18/12): duong nong (goi moi lan ve/chuot) — khong ghi log moi lan (flush dia dong bo).
    return m_pageSizes[pageIndex];
}

QPointF PdfDocument::pageBoxOriginCached(int pageIndex) const {
    QMutexLocker lk(&m_sizesMutex);
    if (pageIndex < 0 || pageIndex >= m_pageBoxKnown.size()) return QPointF(0.0, 0.0);
    if (m_pageBoxKnown[pageIndex]) return m_pageBoxOrigins[pageIndex];
    return QPointF(0.0, 0.0);
}

void PdfDocument::updatePageSize(int pageIndex, double w, double h) {
    QMutexLocker lk(&m_sizesMutex);
    if (pageIndex >= 0 && pageIndex < m_pageSizes.size() && w > 0 && h > 0)
        m_pageSizes[pageIndex] = {w, h};
}

void PdfDocument::updatePageBoxOrigin(int pageIndex, QPointF origin) {
    QMutexLocker lk(&m_sizesMutex);
    if (pageIndex >= 0 && pageIndex < m_pageBoxKnown.size()) {
        m_pageBoxOrigins[pageIndex] = origin;
        m_pageBoxKnown[pageIndex]   = true;
    }
}

bool PdfDocument::hasRasterPages() const {
    if (!m_doc) return false;
    // T17 (GOP 18/12): moi lenh goi PDFium phai giu s_pdfiumMutex.
    TimedPdfiumLock lock(__FILE__, __LINE__);
    for (int i = 0; i < pageCount(); ++i) {
        FPDF_PAGE page = FPDF_LoadPage(m_doc, i);
        FPDF_TEXTPAGE text = FPDFText_LoadPage(page);
        int charCount = FPDFText_CountChars(text);
        FPDFText_ClosePage(text);
        FPDF_ClosePage(page);
        if (charCount == 0) return true;
    }
    return false;
}

int PdfDocument::pageRotationCached(int pageIndex) const {
    QMutexLocker lk(&m_sizesMutex);
    if (pageIndex < 0 || pageIndex >= m_pageRot.size()) return -1;
    return m_pageRot[pageIndex];
}

void PdfDocument::updatePageRotation(int pageIndex, int rot) {
    QMutexLocker lk(&m_sizesMutex);
    if (pageIndex >= 0 && pageIndex < m_pageRot.size()) m_pageRot[pageIndex] = rot & 3;
}
