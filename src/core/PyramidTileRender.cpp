#include "core/PyramidTileRender.h"
#include "core/TileCachePyramid.h"
#include "core/WorkerJob.h"   // DE 26/12 01h52 muc 1
#include "core/SharedPdfFile.h"   // DE 28/12 muc 3: mo tep FILE_SHARE_DELETE

#include <QImage>
#include <QImageWriter>
#include <QCache>
#include <QMutex>
#include <QMutexLocker>
#include <QtConcurrent>
#include <QPainter>
#include <QFile>
#include <QFileInfo>
#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QList>
#include <QStringList>
#include <QPair>
#include <algorithm>
#include <climits>
#include <cstdio>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <fpdfview.h>
#include <fpdf_edit.h>
#include <fpdf_progressive.h>

namespace tr::core {

namespace {

void ensureLibrary() {
    static bool inited = false;
    if (!inited) { FPDF_LIBRARY_CONFIG cfg{}; cfg.version = 2; FPDF_InitLibraryWithConfig(&cfg); inited = true; }
}

// Ve mot o tu trang da nap (page), ghi PNG. Dung chung cho ca hai ham cong khai.
bool renderOne(FPDF_PAGE page, int dpi, int col, int row, const QString& outPngPath, QString* err) {
    auto fail = [&](const char* m) { if (err) *err = QString::fromLatin1(m); return false; };
    const double s = dpi / 72.0;
    const int fullW = qMax(1, qRound(FPDF_GetPageWidthF(page) * s));
    const int fullH = qMax(1, qRound(FPDF_GetPageHeightF(page) * s));
    const PyramidGrid g = pyramidGrid(QSize(fullW, fullH));
    if (col < 0 || row < 0 || col >= g.cols || row >= g.rows) return fail("tile out of grid");

    FPDF_BITMAP bmp = FPDFBitmap_Create(kTilePixels, kTilePixels, 1);
    if (!bmp) return fail("bitmap create failed");
    struct BmpGuard { FPDF_BITMAP b; ~BmpGuard() { FPDFBitmap_Destroy(b); } } bg{bmp};
    FPDFBitmap_FillRect(bmp, 0, 0, kTilePixels, kTilePixels, 0xFFFFFFFF);
    // Trang day du o fullW x fullH, lech de o (col,row) nam trong bitmap 512.
    FPDF_RenderPageBitmap(bmp, page, -col * kTilePixels, -row * kTilePixels, fullW, fullH, 0,
                          FPDF_ANNOT | FPDF_LCD_TEXT);
    const int stride = FPDFBitmap_GetStride(bmp);
    const auto* buf = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
    if (!buf) return fail("no buffer");
    QImage img(buf, kTilePixels, kTilePixels, stride, QImage::Format_ARGB32);
    if (!img.copy().save(outPngPath, "PNG")) return fail("save png failed");
    return true;
}

// Mo tai lieu + nap trang; tra false + err neu loi. Giu tay cam qua guard.
struct OpenPage {
    FPDF_DOCUMENT doc = nullptr;
    FPDF_PAGE page = nullptr;
    // DE 28/12 muc 3: tep giu bang FILE_SHARE_DELETE (khong FPDF_LoadDocument). Khai bao SAU doc/page
    // nen duoc huy SAU khi ~OpenPage da dong trang va tai lieu.
    SharedPdfFile file;
    ~OpenPage() {
        if (page) FPDF_ClosePage(page);
        if (doc) FPDF_CloseDocument(doc);
    }
};
bool openPage(const QString& pdfPath, int pageIndex, OpenPage& op, QString* err) {
    auto fail = [&](const char* m) { if (err) *err = QString::fromLatin1(m); return false; };
    if (pageIndex < 0) return fail("bad page");
    ensureLibrary();
    op.doc = op.file.load(pdfPath, nullptr);
    if (!op.doc) return fail("load document failed");
    if (pageIndex >= FPDF_GetPageCount(op.doc)) return fail("page out of range");
    op.page = FPDF_LoadPage(op.doc, pageIndex);
    if (!op.page) return fail("load page failed");
    return true;
}

} // namespace

bool renderPyramidTile(const QString& pdfPath, int pageIndex, int dpi, int col, int row,
                       const QString& outPngPath, QString* err) {
    if (dpi <= 0) { if (err) *err = QStringLiteral("bad dpi"); return false; }
    OpenPage op;
    if (!openPage(pdfPath, pageIndex, op, err)) return false;
    return renderOne(op.page, dpi, col, row, outPngPath, err);
}

int renderPyramidPage(const QString& pdfPath, int pageIndex, int dpi, const QString& outDir,
                      const QString& md5, QString* err) {
    if (dpi <= 0 || md5.isEmpty()) { if (err) *err = QStringLiteral("bad args"); return -1; }
    OpenPage op;
    if (!openPage(pdfPath, pageIndex, op, err)) return -1;
    const double s = dpi / 72.0;
    const PyramidGrid g = pyramidGrid(QSize(qMax(1, qRound(FPDF_GetPageWidthF(op.page) * s)),
                                            qMax(1, qRound(FPDF_GetPageHeightF(op.page) * s))));
    if (!QDir().mkpath(outDir)) { if (err) *err = QStringLiteral("mkpath failed"); return -1; }

    // Ve CA TRANG mot lan (khong ve lai ca trang cho moi o), roi cat tung o.
    const int fullW = g.cols * kTilePixels, fullH = g.rows * kTilePixels;
    const int pageW = qMax(1, qRound(FPDF_GetPageWidthF(op.page) * s));
    const int pageH = qMax(1, qRound(FPDF_GetPageHeightF(op.page) * s));
    FPDF_BITMAP bmp = nullptr;
    QImage whole;
    bool needRender = false;
    for (int r = 0; r < g.rows; ++r)
        for (int c = 0; c < g.cols; ++c)
            if (!QFileInfo::exists(QDir(outDir).filePath(pyramidTileFileName(md5, pageIndex, dpi, c, r))))
                needRender = true;
    if (!needRender) return g.rows * g.cols;   // tat ca da co
    bmp = FPDFBitmap_Create(fullW, fullH, 1);
    if (!bmp) { if (err) *err = QStringLiteral("bitmap create failed"); return -1; }
    FPDFBitmap_FillRect(bmp, 0, 0, fullW, fullH, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(bmp, op.page, 0, 0, pageW, pageH, 0, FPDF_ANNOT | FPDF_LCD_TEXT);
    const int stride = FPDFBitmap_GetStride(bmp);
    const auto* buf = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
    if (!buf) { FPDFBitmap_Destroy(bmp); if (err) *err = QStringLiteral("no buffer"); return -1; }
    // Sao chep ra QImage so huu (bitmap se bi huy).
    whole = QImage(buf, fullW, fullH, stride, QImage::Format_ARGB32).copy();
    FPDFBitmap_Destroy(bmp);

    int done = 0;
    for (int r = 0; r < g.rows; ++r)
        for (int c = 0; c < g.cols; ++c) {
            const QString out = QDir(outDir).filePath(pyramidTileFileName(md5, pageIndex, dpi, c, r));
            if (QFileInfo::exists(out)) { ++done; continue; }   // da co: khong ghi lai
            const QImage tile = whole.copy(c * kTilePixels, r * kTilePixels, kTilePixels, kTilePixels);
            if (!tile.save(out, "PNG")) { if (err) *err = QStringLiteral("save png failed"); return -1; }
            ++done;
        }
    return done;
}

namespace {

// DE 20/12 16h58: giu FPDF_PAGE da nap trong tien trinh --tile-server (LRU, toi da 3 trang).
// Moi o cung trang dung chung trang da nap ⇒ lan sau load ≈ 0 ms. Tien trinh gan voi MOT tep,
// nen dong het khi thoat (doi tep = tien trinh moi).
class PageLru {
public:
    static constexpr int kMax = 3;
    ~PageLru() { clear(); }
    void clear() {
        for (const Item& it : m_items) FPDF_ClosePage(it.page);
        m_items.clear();
    }
    // Tra trang (nap neu chua co); loadMs = 0 khi trung cache. Null neu FPDF_LoadPage loi.
    FPDF_PAGE get(FPDF_DOCUMENT doc, int index, qint64* loadMs, bool* fresh) {
        *loadMs = 0;
        *fresh = false;
        for (int i = 0; i < m_items.size(); ++i)
            if (m_items[i].index == index) {
                if (i) m_items.move(i, 0);
                return m_items[0].page;
            }
        QElapsedTimer t; t.start();
        FPDF_PAGE p = FPDF_LoadPage(doc, index);
        *loadMs = t.elapsed();
        *fresh = true;
        if (!p) return nullptr;
        m_items.prepend(Item{index, p});
        // DE 21/12 (cold zoom): trang HOT (vua duoc ve o) khong bi day ra boi lenh warm cua thumbnail.
        while (m_items.size() > kMax) {
            int victim = m_items.size() - 1;
            for (int i = m_items.size() - 1; i >= 0; --i)
                if (m_items[i].index != m_hot) { victim = i; break; }
            FPDF_ClosePage(m_items.takeAt(victim).page);
        }
        return p;
    }
    void setHot(int index) { m_hot = index; }
private:
    struct Item { int index; FPDF_PAGE page; };
    QList<Item> m_items;   // moi nhat o dau
    int m_hot = -1;        // trang dang duoc ve o (khong bi loai khi nap trang khac)
};

} // namespace

// DE 21/12 (muc 1): dem doi tuong trang vua nap, bao "CNT <trang> <so>" ra stdout cho UI.
static void printPageCount(FPDF_PAGE page, int pageIndex) {
    int total = FPDFPage_CountObjects(page);
    const int n0 = total;
    for (int q = 0; q < n0; ++q) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, q);
        if (o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_FORM) total += FPDFFormObj_CountObjects(o);
    }
    fprintf(stdout, "CNT %d %d\n", pageIndex, total);
    fflush(stdout);
}

// DE 22/12 (YEU_CAU_TILE_QUEUE muc 2): huy job dang ve. Client gui "X" khi o KHAN can lane dang ve o nen.
// Server doc stdin giua cac o (PeekNamedPipe, khong chan); "X" lam dung job va server tra "XOK" ngay.
// "X" den luc ranh cung tra "XOK" (client chi giao viec cho lane sau khi nhan XOK ⇒ khong nhiem job sau).
namespace {
bool g_tileCancel = false;
bool pollTileCancel() {
    if (g_tileCancel) return true;
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD avail = 0;
    if (h && h != INVALID_HANDLE_VALUE && PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
        char b[16] = {0};
        if (fgets(b, sizeof b, stdin) && b[0] == 'X') {
            g_tileCancel = true;
            fprintf(stdout, "XOK\n"); fflush(stdout);
        }
    }
#endif
    return g_tileCancel;
}
} // namespace

int renderPyramidRect(FPDF_DOCUMENT doc, PageLru& lru, int pageIndex, int dpi, int c0, int r0, int c1, int r1,
                      const QString& outDir, const QString& md5, QString* err) {
    auto fail = [&](const char* m) { if (err) *err = QString::fromLatin1(m); return -1; };
    if (!doc || dpi <= 0 || md5.isEmpty() || pageIndex < 0) return fail("bad args");
    if (pageIndex >= FPDF_GetPageCount(doc)) return fail("page out of range");
    if (!QDir().mkpath(outDir)) return fail("mkpath failed");
    // DE 20/12 18h45: neu MOI o cua yeu cau da co tren dia thi khong nap trang (FPDF_LoadPage ~3,2 s
    // tren trang 839.769 doi tuong). Kich thuoc lay bang FPDF_GetPageSizeByIndexF (khong nap trang).
    {
        FS_SIZEF sz{};
        if (FPDF_GetPageSizeByIndexF(doc, pageIndex, &sz) && sz.width > 0 && sz.height > 0) {
            const double s0 = dpi / 72.0;
            const PyramidGrid g0 = pyramidGrid(QSize(qMax(1, qRound(sz.width * s0)), qMax(1, qRound(sz.height * s0))));
            const int c0c = qMax(0, c0), r0c = qMax(0, r0);
            const int c1c = qMin(c1, g0.cols - 1), r1c = qMin(r1, g0.rows - 1);
            if (c0c > c1c || r0c > r1c) return 0;
            const QDir d0(outDir);
            bool anyMissing = false;
            for (int r = r0c; r <= r1c && !anyMissing; ++r)
                for (int c = c0c; c <= c1c && !anyMissing; ++c)
                    if (!QFileInfo::exists(d0.filePath(pyramidTileFileName(md5, pageIndex, dpi, c, r))))
                        anyMissing = true;
            if (!anyMissing) return (c1c - c0c + 1) * (r1c - r0c + 1);
        }
    }
    qint64 loadMs = 0;
    bool fresh = false;
    FPDF_PAGE page = lru.get(doc, pageIndex, &loadMs, &fresh);   // DE 22/12 (a2): chan doan load_ms
    if (!page) return fail("load page failed");
    lru.setHot(pageIndex);   // DE 21/12 (cold zoom): trang nay dang duoc ve o ⇒ khong bi warm thumbnail day ra
    // DE 20/12 16h58: vua nap trang ⇒ bao so doi tuong (CNT) de UI biet trang nang truoc khi xin o.
    // (fresh, khong dung loadMs>0: nap nhanh <1 ms van phai bao CNT.)
    if (fresh) printPageCount(page, pageIndex);

    const double s = dpi / 72.0;
    const int pageW = qMax(1, qRound(FPDF_GetPageWidthF(page) * s));
    const int pageH = qMax(1, qRound(FPDF_GetPageHeightF(page) * s));
    const PyramidGrid g = pyramidGrid(QSize(pageW, pageH));
    c0 = qMax(0, c0); r0 = qMax(0, r0);
    c1 = qMin(c1, g.cols - 1); r1 = qMin(r1, g.rows - 1);
    if (c0 > c1 || r0 > r1) return 0;

    const QDir dir(outDir);
    bool needRender = false;
    for (int r = r0; r <= r1; ++r)
        for (int c = c0; c <= c1; ++c)
            if (!QFileInfo::exists(dir.filePath(pyramidTileFileName(md5, pageIndex, dpi, c, r))))
                needRender = true;
    const int count = (c1 - c0 + 1) * (r1 - r0 + 1);
    if (!needRender) return count;

    // DE 21/12 04h45 (cache trong): VE TUNG O bang matrix+clip (khong ve ca vung nhin mot bitmap),
    // thu tu TAM hinh chu nhat ra ngoai, de o dau tien co net som. Moi o ~0,36 s tren trang nang.
    const double cc = (c0 + c1) / 2.0, rc = (r0 + r1) / 2.0;
    QList<QPair<int, int>> order;   // (c, r)
    for (int r = r0; r <= r1; ++r)
        for (int c = c0; c <= c1; ++c)
            order.append(qMakePair(c, r));
    std::stable_sort(order.begin(), order.end(), [cc, rc](const QPair<int, int>& a, const QPair<int, int>& b) {
        const double da = (a.first - cc) * (a.first - cc) + (a.second - rc) * (a.second - rc);
        const double db = (b.first - cc) * (b.first - cc) + (b.second - rc) * (b.second - rc);
        return da < db;
    });
    QElapsedTimer tRender; tRender.start();
    qint64 saveMs = 0;   // DE 21/12 05h50 (muc 2): tach thoi gian ghi PNG khoi render (chan doan)
    // DE 22/12 (gop o): moi lan FPDF_RenderPageBitmap* DUYET het doi tuong trang (840k) du clip nho. Nhieu o
    // thieu trong cung yeu cau ⇒ MOT bitmap cho ca khoi (matrix dich ve c0,r0) roi cat tung o. Gioi han 16 o,
    // canh <= 4096 px; vuot thi roi ve duong tung o ben duoi.
    const int nCols = c1 - c0 + 1, nRows = r1 - r0 + 1;
    const bool batch = count >= 2 && count <= 16 && nCols * kTilePixels <= 4096 && nRows * kTilePixels <= 4096;
    if (batch) {
        const int bw = nCols * kTilePixels, bh = nRows * kTilePixels;
        FPDF_BITMAP bmp = FPDFBitmap_Create(bw, bh, 1);
        if (!bmp) return fail("bitmap create failed");
        FPDFBitmap_FillRect(bmp, 0, 0, bw, bh, 0xFFFFFFFF);
        FS_MATRIX m{float(s), 0.0f, 0.0f, float(s), float(-c0 * kTilePixels), float(-r0 * kTilePixels)};
        FS_RECTF clip{0.0f, 0.0f, float(bw), float(bh)};
        FPDF_RenderPageBitmapWithMatrix(bmp, page, &m, &clip, FPDF_ANNOT | FPDF_LCD_TEXT);
        const int stride = FPDFBitmap_GetStride(bmp);
        const auto* buf = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
        if (!buf) { FPDFBitmap_Destroy(bmp); return fail("no buffer"); }
        const QImage big = QImage(buf, bw, bh, stride, QImage::Format_ARGB32).copy();
        FPDFBitmap_Destroy(bmp);
        for (const auto& cr : order) {
            const int c = cr.first, r = cr.second;
            const QString out = dir.filePath(pyramidTileFileName(md5, pageIndex, dpi, c, r));
            if (QFileInfo::exists(out)) continue;
            const QImage tile = big.copy((c - c0) * kTilePixels, (r - r0) * kTilePixels, kTilePixels, kTilePixels);
            QElapsedTimer tSave; tSave.start();
            QImageWriter w(out, "PNG");
            w.setCompression(1);
            if (!w.write(tile)) return fail("save png failed");
            saveMs += tSave.elapsed();
        }
        fprintf(stderr, "[tilesrv-batch] tiles=%d render_ms=%lld load_ms=%lld save_ms=%lld\n", count,
                static_cast<long long>(tRender.elapsed() - saveMs), static_cast<long long>(loadMs),
                static_cast<long long>(saveMs));
        fflush(stderr);
        return count;
    }
    for (const auto& cr : order) {
        const int c = cr.first, r = cr.second;
        if (pollTileCancel()) {   // DE 22/12: client huy job (o khan can lane) ⇒ dung, cac o con lai xep lai o client
            fprintf(stderr, "[tilesrv-cancel] bo tile c=%d r=%d (con lai chua ve) page=%d\n", c, r, pageIndex);
            fflush(stderr);
            break;
        }
        const QString out = dir.filePath(pyramidTileFileName(md5, pageIndex, dpi, c, r));
        if (QFileInfo::exists(out)) continue;
        FPDF_BITMAP bmp = FPDFBitmap_Create(kTilePixels, kTilePixels, 1);
        if (!bmp) return fail("bitmap create failed");
        FPDFBitmap_FillRect(bmp, 0, 0, kTilePixels, kTilePixels, 0xFFFFFFFF);
        FS_MATRIX m{float(s), 0.0f, 0.0f, float(s), float(-c * kTilePixels), float(-r * kTilePixels)};
        FS_RECTF clip{0.0f, 0.0f, float(kTilePixels), float(kTilePixels)};
        // DE 22/12: duong ve matrix (baseline tot hon). Ve Start/Continue co huy giua chung da thu: dung nhung
        // KHONG nhanh hon (control net p95 5001/6281/2273 ms, cancel tat) ⇒ khong dung cho o le.
        FPDF_RenderPageBitmapWithMatrix(bmp, page, &m, &clip, FPDF_ANNOT | FPDF_LCD_TEXT);
        const int stride = FPDFBitmap_GetStride(bmp);
        const auto* buf = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
        if (!buf) { FPDFBitmap_Destroy(bmp); return fail("no buffer"); }
        const QImage tile = QImage(buf, kTilePixels, kTilePixels, stride, QImage::Format_ARGB32).copy();
        FPDFBitmap_Destroy(bmp);
        QElapsedTimer tSave; tSave.start();
        {   // DE 21/12 05h50 (muc 2): PNG nen nhe (muc 1, khong mat du lieu) ⇒ ghi o nhanh hon ~74 ms/o.
            QImageWriter w(out, "PNG");
            w.setCompression(1);
            if (!w.write(tile)) return fail("save png failed");
        }
        saveMs += tSave.elapsed();
    }
    fprintf(stderr, "[tilesrv-split] tiles=%d render_ms=%lld load_ms=%lld save_ms=%lld\n", count,
            static_cast<long long>(tRender.elapsed() - saveMs), static_cast<long long>(loadMs),
            static_cast<long long>(saveMs));
    fflush(stderr);
    return count;
}

int runPyramidTileServer(const QString& pdfPath, const QString& outDir, const QString& md5) {
    ensureLibrary();
    // DE 28/12 muc 3: tep giu bang handle FILE_SHARE_DELETE (khong FPDF_LoadDocument) de Save khong bi win32=32.
    SharedPdfFile file;
    FPDF_DOCUMENT doc = file.load(pdfPath, nullptr);
    if (!doc) { fprintf(stdout, "ERR load document failed\n"); fflush(stdout); return 1; }
    // DE 26/12 01h52 muc 1: cha (app) chet ⇒ pipe stdin dong ⇒ tien trinh nay tu thoat (khong song sot).
    trStartParentWatch();
    fprintf(stdout, "READY\n"); fflush(stdout);
    PageLru lru;   // DE 20/12 16h58: trang da nap giu trong tien trinh (LRU 3)
    // Dong lenh: "<page> <dpi> <c0> <r0> <c1> <r1>" (mot dong). "QUIT" hoac EOF ⇒ thoat.
    char line[256];
    while (fgets(line, sizeof(line), stdin)) {
        const QString q = QString::fromLatin1(line).trimmed();
        if (q.isEmpty()) continue;
        if (q == QLatin1String("QUIT")) break;
        if (q == QLatin1String("X")) { g_tileCancel = false; fprintf(stdout, "XOK\n"); fflush(stdout); continue; }   // huy muon, lane ranh
        // DE 21/12 (muc 1): "W <trang>" = nap trang vao LRU va bao so doi tuong (CNT), KHONG ve o.
        // UI dung de biet trang nang ngay luc mo tep, truoc khi co yeu cau o nao.
        if (q.startsWith(QLatin1String("W "))) {
            qint64 wms = 0;
            bool fresh = false;
            const int wp = q.mid(2).trimmed().toInt();
            FPDF_PAGE wpage = (wp >= 0 && wp < FPDF_GetPageCount(doc)) ? lru.get(doc, wp, &wms, &fresh) : nullptr;
            if (!wpage) fprintf(stderr, "[tilesrv] warm page=%d: khong nap duoc (bo qua)\n", wp);
            else if (fresh) printPageCount(wpage, wp);
            // DE 21/12 (muc 1): kem kich thuoc trang (pt 72) "OK 0 <w> <h>" de UI biet luoi o tang 72 dpi.
            if (wpage) fprintf(stdout, "OK 0 %.3f %.3f\n", FPDF_GetPageWidthF(wpage), FPDF_GetPageHeightF(wpage));
            else fprintf(stdout, "OK 0\n");
            fflush(stdout);   // warm khong bao loi: trang hong chi bo qua
            continue;
        }
        const QStringList f = q.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (f.size() != 6) { fprintf(stdout, "ERR bad request\n"); fflush(stdout); continue; }
        QString err;
        g_tileCancel = false;   // DE 22/12: job moi bat dau sach (huy cua job truoc da duoc XOK)
        QElapsedTimer rt; rt.start();   // DE 22/12 (a): thoi gian moi yeu cau ra stderr (chi chan doan)
        const int n = renderPyramidRect(doc, lru, f[0].toInt(), f[1].toInt(), f[2].toInt(), f[3].toInt(),
                                        f[4].toInt(), f[5].toInt(), outDir, md5, &err);
        fprintf(stderr, "[tilesrv] page=%s dpi=%s rect=%s,%s-%s,%s tiles=%d ms=%lld\n",
                qPrintable(f[0]), qPrintable(f[1]), qPrintable(f[2]), qPrintable(f[3]),
                qPrintable(f[4]), qPrintable(f[5]), n, static_cast<long long>(rt.elapsed()));
        fflush(stderr);
        if (n < 0) fprintf(stdout, "ERR %s\n", qPrintable(err));
        else fprintf(stdout, "OK %d\n", n);
        fflush(stdout);
    }
    lru.clear();   // phai dong trang truoc khi dong tai lieu
    FPDF_CloseDocument(doc);   // SharedPdfFile dong handle tep khi ra khoi ham (sau khi tai lieu da dong)
    return 0;
}

} // namespace tr::core

namespace tr::core {

// DE 20/12 16h58 (cache day, nét p95): o da giai ma giu trong bo nho (LRU ~96 MB, moi o ~1 MB ARGB 512²).
// Zoom/cuon lap lai cung cac o ⇒ bo qua giai ma PNG. Khoa rieng vi ghep chay song song tren pool.
namespace {
QImage tileDecodedCached(const QString& path) {
    static QMutex mtx;
    static QCache<QString, QImage> cache(96);   // tong chi phi tinh bang MB
    {
        QMutexLocker lk(&mtx);
        if (const QImage* hit = cache.object(path)) return *hit;
    }
    QImage img(path);
    if (img.isNull()) return img;
    const int mb = qMax(1, img.sizeInBytes() / (1024 * 1024));
    QMutexLocker lk(&mtx);
    cache.insert(path, new QImage(img), mb);
    return img;
}
} // namespace

QImage pyramidComposeRegion(const QString& cacheRoot, const QString& md5, int page, int dpi,
                            QSizeF pagePts72, QRect regionPx) {
    if (dpi <= 0 || regionPx.isEmpty() || md5.isEmpty()) return QImage();
    const double s = dpi / 72.0;
    const PyramidGrid g = pyramidGrid(QSize(qMax(1, qRound(pagePts72.width() * s)),
                                            qMax(1, qRound(pagePts72.height() * s))));
    const int c0 = qMax(0, regionPx.left() / kTilePixels), c1 = qMin(g.cols - 1, regionPx.right() / kTilePixels);
    const int r0 = qMax(0, regionPx.top() / kTilePixels),  r1 = qMin(g.rows - 1, regionPx.bottom() / kTilePixels);
    if (c0 > c1 || r0 > r1) return QImage();
    // DE 20/12 17h: giai ma PNG cac o SONG SONG (moi o doc lap; truoc day tuan tu ~100-400 ms/vung).
    // blockingMapped dung QThreadPool toan cuc, khong dung tileComposePool (tranh long ghep tu chan).
    struct TileJob { int c, r; QString path; };
    QList<TileJob> jobs;
    for (int r = r0; r <= r1; ++r)
        for (int c = c0; c <= c1; ++c)
            jobs.append({c, r, QDir(cacheRoot).filePath(pyramidTileFileName(md5, page, dpi, c, r))});
    const QList<QImage> decoded = QtConcurrent::blockingMapped<QList<QImage>>(jobs,
        [](const TileJob& j) { return tileDecodedCached(j.path); });
    QImage canvas(regionPx.size(), QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::white);
    QPainter p(&canvas);
    for (int i = 0; i < jobs.size(); ++i) {
        const QImage& t = decoded[i];
        if (t.isNull()) { p.end(); return QImage(); }   // thieu o ⇒ khong ghep
        p.drawImage(jobs[i].c * kTilePixels - regionPx.left(), jobs[i].r * kTilePixels - regionPx.top(), t);
    }
    p.end();
    return canvas;
}

} // namespace tr::core

namespace tr::core {

// DE 20/12 (do chi phi): thoi gian 1 o 512 px (renderOne) so voi ca trang (1 FPDF_RenderPageBitmap).
// Dung chung PDFium/tien trinh voi renderPyramidTile. Tra false + err neu loi.
bool timePyramidTileVsPage(const QString& pdfPath, int pageIndex, int dpi, int col, int row,
                           double* tileMs, double* pageMs, QString* err) {
    if (dpi <= 0) { if (err) *err = QStringLiteral("bad dpi"); return false; }
    OpenPage op;
    if (!openPage(pdfPath, pageIndex, op, err)) return false;
    const QString tmp = QDir::tempPath() + QStringLiteral("/tr_tile_time_probe.png");
    QElapsedTimer t;
    t.start();
    if (!renderOne(op.page, dpi, col, row, tmp, err)) return false;
    if (tileMs) *tileMs = double(t.nsecsElapsed()) / 1e6;
    // Ca trang: bitmap day du, 1 lan FPDF_RenderPageBitmap (cung tham so nhu renderPyramidPage).
    const double s = dpi / 72.0;
    const int pw = qMax(1, qRound(FPDF_GetPageWidthF(op.page) * s));
    const int ph = qMax(1, qRound(FPDF_GetPageHeightF(op.page) * s));
    t.restart();
    FPDF_BITMAP bmp = FPDFBitmap_Create(pw, ph, 1);
    if (!bmp) { if (err) *err = QStringLiteral("bitmap create failed"); return false; }
    FPDFBitmap_FillRect(bmp, 0, 0, pw, ph, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(bmp, op.page, 0, 0, pw, ph, 0, FPDF_ANNOT | FPDF_LCD_TEXT);
    FPDFBitmap_Destroy(bmp);
    if (pageMs) *pageMs = double(t.nsecsElapsed()) / 1e6;
    return true;
}

} // namespace tr::core

namespace tr::core {

// DE 21/12 (YEU_CAU_ZOOM_COLD): dem object trang (cong object con cua form) trong tien trinh rieng.
// PDFium rieng cua tien trinh nay ⇒ khong giu s_pdfiumMutex cua UI.
bool countPageObjects(const QString& pdfPath, int pageIndex, int* count, QString* err) {
    OpenPage op;
    if (!openPage(pdfPath, pageIndex, op, err)) return false;
    int n = FPDFPage_CountObjects(op.page);
    int total = n;
    for (int q = 0; q < n; ++q) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(op.page, q);
        if (o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_FORM) total += FPDFFormObj_CountObjects(o);
    }
    if (count) *count = total;
    return true;
}

} // namespace tr::core

namespace tr::core {

// DE 21/12 (YEU_CAU_ZOOM_COLDCACHE a): do 1 o bang FPDF_RenderPageBitmapWithMatrix (matrix + clip) so voi
// renderOne (FPDF_RenderPageBitmap). Tra ms cua 2 duong va do lech trung binh (0-255) giua 2 o.
bool timePyramidTileClipVsFull(const QString& pdfPath, int pageIndex, int dpi, int col, int row,
                               double* clipMs, double* fullMs, double* meanDiff, QString* err) {
    if (dpi <= 0) { if (err) *err = QStringLiteral("bad dpi"); return false; }
    OpenPage op;
    if (!openPage(pdfPath, pageIndex, op, err)) return false;
    const double s = dpi / 72.0;
    const int pw = qMax(1, qRound(FPDF_GetPageWidthF(op.page) * s));
    const int ph = qMax(1, qRound(FPDF_GetPageHeightF(op.page) * s));
    const PyramidGrid g = pyramidGrid(QSize(pw, ph));
    if (col < 0 || row < 0 || col >= g.cols || row >= g.rows) { if (err) *err = QStringLiteral("tile out of grid"); return false; }

    // Duong 1: clip + matrix (page dang 1 : 1 voi device, dich ve goc o).
    QElapsedTimer t; t.start();
    FPDF_BITMAP bc = FPDFBitmap_Create(kTilePixels, kTilePixels, 1);
    if (!bc) { if (err) *err = QStringLiteral("bitmap create failed"); return false; }
    FPDFBitmap_FillRect(bc, 0, 0, kTilePixels, kTilePixels, 0xFFFFFFFF);
    FS_MATRIX m{float(s), 0.0f, 0.0f, float(s), float(-col * kTilePixels), float(-row * kTilePixels)};
    FS_RECTF clip{0.0f, 0.0f, float(kTilePixels), float(kTilePixels)};
    FPDF_RenderPageBitmapWithMatrix(bc, op.page, &m, &clip, FPDF_ANNOT | FPDF_LCD_TEXT);
    if (clipMs) *clipMs = double(t.nsecsElapsed()) / 1e6;

    // Duong 2: renderOne chuan (cung o) de doi chieu noi dung.
    const QString tmp = QDir::tempPath() + QStringLiteral("/tr_tile_clip_probe.png");
    t.restart();
    if (!renderOne(op.page, dpi, col, row, tmp, err)) { FPDFBitmap_Destroy(bc); return false; }
    if (fullMs) *fullMs = double(t.nsecsElapsed()) / 1e6;

    if (meanDiff) {
        const QImage a = QImage(static_cast<const uchar*>(FPDFBitmap_GetBuffer(bc)), kTilePixels, kTilePixels,
                                FPDFBitmap_GetStride(bc), QImage::Format_ARGB32).convertToFormat(QImage::Format_Grayscale8);
        const QImage b = QImage(tmp).convertToFormat(QImage::Format_Grayscale8);
        double sum = 0, sa = 0, sb = 0; long long n = 0;
        if (!b.isNull())
            for (int y = 0; y < kTilePixels; ++y)
                for (int x = 0; x < kTilePixels; ++x) {
                    const int va = a.constScanLine(y)[x], vb = b.constScanLine(y)[x];
                    sum += qAbs(va - vb); sa += va; sb += vb; ++n;
                }
        *meanDiff = n ? sum / n : -1.0;
        if (n) { fprintf(stderr, "[clipprobe] meanA=%.1f meanFull=%.1f\n", sa / n, sb / n); fflush(stderr); }
    }
    FPDFBitmap_Destroy(bc);
    return true;
}

} // namespace tr::core

namespace tr::core {

// DE 21/12 (YEU_CAU_ZOOM_COLDCACHE c): do render tien trinh co pause. Start voi pause luon yeu cau dung;
// moi lan dung ghi moc thoi gian; Continue den khi xong. Tra ms toi lan dung dau tien, so lan dung, tong ms,
// va trang thai cuoi (FPDF_RENDER_DONE = 2).
namespace {
struct ProbePause { IFSDK_PAUSE base; QElapsedTimer* clk; int* pauses; qint64* firstMs; };
FPDF_BOOL probeNeedPause(IFSDK_PAUSE* p) {
    auto* q = reinterpret_cast<ProbePause*>(p);
    ++*q->pauses;
    if (*q->firstMs < 0) *q->firstMs = q->clk->elapsed();
    return 1;
}
}

bool timePyramidProgressive(const QString& pdfPath, int pageIndex, int dpi, int* pauses, double* firstMs,
                            double* totalMs, int* status, QString* err) {
    if (dpi <= 0) { if (err) *err = QStringLiteral("bad dpi"); return false; }
    OpenPage op;
    if (!openPage(pdfPath, pageIndex, op, err)) return false;
    const double s = dpi / 72.0;
    const int pw = qMax(1, qRound(FPDF_GetPageWidthF(op.page) * s));
    const int ph = qMax(1, qRound(FPDF_GetPageHeightF(op.page) * s));
    FPDF_BITMAP bmp = FPDFBitmap_Create(pw, ph, 1);
    if (!bmp) { if (err) *err = QStringLiteral("bitmap create failed"); return false; }
    FPDFBitmap_FillRect(bmp, 0, 0, pw, ph, 0xFFFFFFFF);
    QElapsedTimer clk; clk.start();
    int np = 0; qint64 first = -1;
    ProbePause pp{};
    pp.base.version = 1; pp.base.NeedToPauseNow = probeNeedPause; pp.clk = &clk; pp.pauses = &np; pp.firstMs = &first;
    int st = FPDF_RenderPageBitmap_Start(bmp, op.page, 0, 0, pw, ph, 0, FPDF_ANNOT | FPDF_LCD_TEXT,
                                         reinterpret_cast<IFSDK_PAUSE*>(&pp));
    int guard = 0;
    while (st == 1 && guard++ < 100000)   // FPDF_RENDER_TOBECONTINUED = 1
        st = FPDF_RenderPage_Continue(op.page, reinterpret_cast<IFSDK_PAUSE*>(&pp));
    if (pauses) *pauses = np;
    if (firstMs) *firstMs = first < 0 ? -1.0 : double(first);
    if (totalMs) *totalMs = double(clk.elapsed());
    if (status) *status = st;
    FPDF_RenderPage_Close(op.page);
    FPDFBitmap_Destroy(bmp);
    return true;
}

} // namespace tr::core
