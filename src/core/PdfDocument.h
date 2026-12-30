#pragma once
#include <QObject>
#include <QString>
#include <QSizeF>
#include <QPointF>
#include <QVector>
#include <QMutex>
#include <QByteArray>
#include <fpdfview.h>
#include <atomic>
#include "core/SharedPdfFile.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

// Wraps a PDFium FPDF_DOCUMENT. Thread-safe for read (render) after open.
// On Windows, uses CreateFileMapping so PDFium reads directly from the OS
// page cache instead of copying the whole file into heap — dramatically
// reduces RAM (400 MB PDF = ~50-100 MB working set instead of 3 GB).
// On Linux, uses POSIX mmap for the same benefit.
//
// mmapData() and mmapSize() expose the mapped buffer so PdfRenderer can
// create additional FPDF_DOCUMENT handles from the same memory, enabling
// true parallel rendering (one FPDF_DOCUMENT per thread).
class PdfDocument {
public:
    PdfDocument();
    ~PdfDocument();

    bool open(const QString& filePath, const QString& password = {});
    // O8: nhận tài liệu đã mở NỀN (src) vào đối tượng này để giữ nguyên địa chỉ PdfDocument
    // (renderer/view/sidebar giữ con trỏ tới nó). Yêu cầu: đối tượng này đang đóng, src đang mở.
    // Sau khi nhận, src rỗng (dtor của src không đóng gì). Trả false nếu không đủ điều kiện.
    bool adoptFrom(PdfDocument& src);
    // O8 (đóng nền): chuyển TOÀN BỘ tay cầm PDFium đang mở sang một đối tượng mới rồi trả về.
    // Đối tượng này rỗng sau đó (địa chỉ không đổi). Đối tượng trả về đóng tài liệu khi bị
    // huỷ — gọi `QtConcurrent::run([p]{})` để việc đóng (FPDF_CloseDocument, chờ mượn) chạy
    // ở worker thay vì trên luồng UI. Trả nullptr nếu không có tài liệu mở.
    std::shared_ptr<PdfDocument> detachForAsyncClose();
    // Rotate View (lead 02/11): 0..3 = xoay hien thi them quarter*90 do, KHONG ghi vao tep goc.
    // Co hieu luc tu lan open() ke tiep (giu qua cac lan dong/mo lai cua cung doi tuong).
    // contentSrcOnce: tep tam chua noi dung HIEN TAI (kem chinh sua chua luu) dung thay cho tep tren dia o lan open() ke tiep.
    void setViewRotation(int quarter, const QString& contentSrcOnce = QString()) { m_viewRot = quarter & 3; m_viewSrcOnce = contentSrcOnce; }
    int  viewRotation() const { return m_viewRot; }
    void close();
    // EarlyOpen publishes this object before its worker finishes. A PDFium
    // handle alone does not make page geometry, identity or Edit access ready.
    bool isOpen() const { return m_openReady.load(std::memory_order_acquire); }
    bool needsPassword() const { return m_needPassword; }
    // Cached during open; the UI must never lock PDFium to refresh Edit access.
    bool contentEditingAllowed() const { return m_doc && m_contentEditingAllowed; }

    int pageCount() const;
    QSizeF pageSize(int pageIndex) const; // in points (1pt = 1/72 inch)
    // Called from render thread after LoadPage to correct /Rotate-aware dimensions.
    void updatePageSize(int pageIndex, double w, double h);
    // Nap san goc hop trang tu luong render (giong updatePageSize). Chi ghi cache, KHONG LoadPage.
    void updatePageBoxOrigin(int pageIndex, QPointF origin);

    // Goc hop trang (CropBox.left, CropBox.bottom) trong he PDF CHUA xoay.
    // Trang CAD/Revit thuong lay TAM trang lam goc => KHONG phai (0,0).
    // DE 22/12 (muc 2): ban chan (FPDF_LoadPage duoi khoa chung ~1,3 s/trang) da go, khong con caller.
    // Read cache only — NEVER locks pdfium, NEVER LoadPage.
    // Returns (0,0) if unknown; render thread fills via updatePageBoxOrigin().
    QPointF pageBoxOriginCached(int pageIndex) const;
    // Goc xoay trang (FPDFPage_GetRotation, 0..3), -1 neu chua biet. CHI cache, khong khoa PDFium.
    int pageRotationCached(int pageIndex) const;
    void updatePageRotation(int pageIndex, int rot);

    FPDF_DOCUMENT raw() const { return m_doc; }
    QString filePath() const { return m_filePath; }

    bool hasRasterPages() const;

    static QMutex& pdfiumGlobalMutex();

    // ── mmap access for pool creation ──────────────────────────────────────────
    const void* mmapData() const { return m_mapView; }
    unsigned long mmapSize() const { return m_fileSize; }
    bool hasMmap() const { return m_mapView != nullptr; }
    const char* password() const { return m_password.isEmpty() ? nullptr : m_password.constData(); }

    // New reference-counting helpers for library initialization
    static void libAddRef();
    static void libRelease();
    // BETA-128 step 9: edit worker (module DLL) announces urgent PDFium work through these.
    // The counter lives in the host, so background renders in this process see it.
    static void editUrgentBegin();
    static void editUrgentEnd();
    // 0928 LƯỢT 25 THÍ NGHIỆM (TORREADER_REINIT_IDLE): Destroy+Init lại PDFium khi
    // rảnh. CHI khi refCount==1 (khong con tai lieu/pool song). Tra ve false neu
    // refCount khong dung 1 — khong pha giua chung.
    static bool libReinitIdle();

private:
    bool openFrom(const QString& filePath, const QString& password);   // open() cu: mo thang tu duong dan nay
    int             m_viewRot = 0;
    QString         m_viewSrcOnce;
    QString         m_shadowPath;   // ban sao tam da xoay (xoa luc close)
    FPDF_DOCUMENT   m_doc       = nullptr;
    std::atomic<bool> m_openReady{false};
    QString         m_filePath;
    QByteArray      m_password;
    bool            m_needPassword = false;   // open() that bai vi can mat khau
    bool            m_contentEditingAllowed = false;
    int             m_pageCount = 0;
    QVector<QSizeF> m_pageSizes;
    mutable QVector<QPointF> m_pageBoxOrigins;   // song song m_pageSizes
    mutable QVector<bool>    m_pageBoxKnown;     // da tinh chua
    mutable QVector<int>     m_pageRot;          // /Rotate trang (0..3 quarter), -1 = chua biet; song song m_pageBoxKnown
    mutable QMutex  m_sizesMutex;

    // ── Cross-platform mmap state ──────────────────────────────────────────────
    void*           m_mapView    = nullptr;
    unsigned long   m_fileSize   = 0;
    FPDF_FILEACCESS m_fileAccess = {}; // callback struct for FPDF_LoadCustomDocument
    // DE 28/12 muc 3: nhanh du phong (mmap that bai) mo tep bang FILE_SHARE_DELETE; handle
    // giu toi FPDF_CloseDocument trong close(). Khong dung cho duong mmap.
    tr::core::SharedPdfFile m_sharedFile;

#ifdef _WIN32
    HANDLE          m_fileHandle = INVALID_HANDLE_VALUE;
    HANDLE          m_mapHandle  = nullptr;
#else
    int             m_fileFd     = -1;
#endif
};
