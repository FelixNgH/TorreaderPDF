#include "core/RenderWorker.h"
#include "core/OwnAnnotHideGuard.h"
#include "core/WorkerJob.h"
#include "core/SharedPdfFile.h"   // DE 28/12 muc 3

#include <vector>
#include <fpdfview.h>
#include <fpdf_formfill.h>
#include <fpdf_edit.h>
#include <fpdf_progressive.h>

#include <QElapsedTimer>
#include <QSharedMemory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>

namespace {

int fail(const char* why) {
    std::fprintf(stdout, "ERR %s\n", why);
    std::fflush(stdout);
    return 1;
}

struct Job {
    int page = 0;
    int w = 0;
    int h = 0;
    bool hideOwn = false;
    QString key;
};

// Viec "T": ve MOT o cua TileView. Cong thuc khop core/TileRenderPdfium.cpp: BGRx, nen trang trang,
// FPDF_RenderPageBitmap_Start voi offset (-x,-y), co FPDF_ANNOT, khong FFLDraw, khong an annot.
struct TileJob {
    int page = 0;
    int scaleK = 0;   // ti le x 10000 (pixel/pt)
    int x = 0, y = 0, w = 0, h = 0;
    QString key;
};

// Mot tien trinh con giu tai lieu PDFium (va trang dang nap) suot phien. Moi viec ve la
// mot QSharedMemory rieng (khoa duy nhat); trang duoc nap lai chi khi khac trang truoc.
struct Worker {
    FPDF_DOCUMENT doc = nullptr;
    FPDF_FORMHANDLE form = nullptr;
    FPDF_FORMFILLINFO ffi{};
    FPDF_PAGE page = nullptr;
    int pageIndex = -1;
    std::unique_ptr<QSharedMemory> shm;
    bool timing = false;
    QElapsedTimer tm;

    void mark(const char* what) {
        if (timing) std::fprintf(stderr, "[worker-timing] %s ms=%lld\n", what, static_cast<long long>(tm.elapsed()));
    }

    // Trang da nap giu lai (CEO 26/12 04h25): khung nhin cham trang ke thi truoc day bo trang nang, quay lai mat 1,3 s nap.
    struct Kept { FPDF_PAGE page; int index; bool heavy; quint64 stamp; };
    std::vector<Kept> kept;
    quint64 stampSeq = 0;
    static constexpr size_t kKeepPages = 4;
    static constexpr int kKeepHeavy = 2;          // trang nang ton RAM: giu toi da 2
    static constexpr int kKeepHeavyObj = 100000;

    void dropKept(size_t k) {
        if (form) FORM_OnBeforeClosePage(kept[k].page, form);
        FPDF_ClosePage(kept[k].page);
        kept.erase(kept.begin() + std::ptrdiff_t(k));
    }

    void closePage() {
        while (!kept.empty()) dropKept(kept.size() - 1);
        page = nullptr;
        pageIndex = -1;
    }

    // Bo trang cu nhat (chi trong nhom nang neu heavyOnly).
    void evictOldest(bool heavyOnly) {
        size_t best = kept.size();
        for (size_t k = 0; k < kept.size(); ++k)
            if ((!heavyOnly || kept[k].heavy) && (best == kept.size() || kept[k].stamp < kept[best].stamp)) best = k;
        if (best < kept.size()) dropKept(best);
    }

    // So object dem cho phan loai trang nang — CUNG cong thuc voi PdfRenderer (TR_HEAVY_RECURSIVE).
    // Phai goi khi trang dang mo. DE 26/12 (muc 1): dung ca cho viec o (T) de cha biet trang nang.
    int countHeavy() const {
        const int nObj = FPDFPage_CountObjects(page);
        // DE 09h00+: mac dinh BAT (giong PdfRenderer::heavyRecursiveEnabled); TR_HEAVY_RECURSIVE=0 tat.
        const char* recEnv = std::getenv("TR_HEAVY_RECURSIVE");
        const bool heavyRecursive = !recEnv || *recEnv == '\0' || std::atoi(recEnv) != 0;
        int nHeavy = nObj;
        if (heavyRecursive) {
            for (int q = 0; q < nObj; ++q) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, q);
                if (o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_FORM) nHeavy += FPDFFormObj_CountObjects(o);
            }
        }
        return nHeavy;
    }

    // Nap trang (dung lai trang con giu). Tra ve nullptr neu thanh cong.
    const char* loadPage(int index) {
        for (Kept& k : kept) {
            if (k.index != index) continue;
            k.stamp = ++stampSeq;
            page = k.page;
            pageIndex = index;
            return nullptr;
        }
        page = nullptr;
        pageIndex = -1;
        if (kept.size() >= kKeepPages) evictOldest(false);
        FPDF_PAGE p = FPDF_LoadPage(doc, index);
        if (!p) return "load-page";
        const bool heavy = FPDFPage_CountObjects(p) > kKeepHeavyObj;
        int nHeavy = 0;
        for (const Kept& k : kept) nHeavy += k.heavy;
        if (heavy && nHeavy >= kKeepHeavy) evictOldest(true);
        // Bai kiem giu trang (DE 26/12 04h30 muc 1a/1b): chi khi that su nap lai; dem trang giu va trang nang sau khi nap.
        if (timing) {
            int heavyKept = heavy ? 1 : 0;
            for (const Kept& k : kept) heavyKept += k.heavy;
            std::fprintf(stderr, "[worker-load] %d kept=%zu heavy=%d\n", index, kept.size() + 1, heavyKept);
        }
        kept.push_back(Kept{p, index, heavy, ++stampSeq});
        page = p;
        pageIndex = index;
        if (form) FORM_OnAfterLoadPage(page, form);
        return nullptr;
    }

    // Ve mot o TileView. Tra nullptr neu thanh cong (pixel BGRx trong shm <key>, w*h*4 byte).
    const char* renderTile(const TileJob& t, int& nHeavy) {
        if (const char* err = loadPage(t.page)) return err;
        mark("load-page");
        nHeavy = countHeavy();
        const double scale = t.scaleK / 10000.0;
        const int fullW = qMax(1, qRound(FPDF_GetPageWidthF(page) * scale));
        const int fullH = qMax(1, qRound(FPDF_GetPageHeightF(page) * scale));
        shm.reset();
        shm = std::make_unique<QSharedMemory>(t.key);
        if (!shm->create(int(qsizetype(t.w) * t.h * 4))) {
            shm.reset();
            return "shm-create";
        }
        shm->lock();
        auto* pixels = static_cast<uchar*>(shm->data());
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(t.w, t.h, FPDFBitmap_BGRx, pixels, t.w * 4);
        if (!bmp) {
            shm->unlock();
            return "bitmap";
        }
        FPDFBitmap_FillRect(bmp, 0, 0, t.w, t.h, 0xFFFFFFFF);
        // Pause khong bao gio dung (TileView chi huy khi co cancel; worker khong co cancel).
        IFSDK_PAUSE noPause{};
        noPause.version = 1;
        noPause.NeedToPauseNow = [](IFSDK_PAUSE*) -> FPDF_BOOL { return 0; };
        // DE 26/12 13h32 (2): markup cua ta khong duoc in vao o nen (lop phu ve no).
        int st = FPDF_RENDER_FAILED;
        {
            OwnAnnotHideGuard hide(page, true, true);
            st = FPDF_RenderPageBitmap_Start(bmp, page, -t.x, -t.y, fullW, fullH, 0, FPDF_ANNOT, &noPause);
        }
        while (st == FPDF_RENDER_TOBECONTINUED) st = FPDF_RenderPage_Continue(page, &noPause);
        mark("render");
        FPDF_RenderPage_Close(page);
        FPDFBitmap_Destroy(bmp);
        shm->unlock();
        const bool done = st == FPDF_RENDER_DONE;
        if (!done) { shm.reset(); return "render"; }
        return nullptr;
    }

    // Tra ve nullptr neu thanh cong, nguoc lai la ly do loi (chuoi tinh).
    const char* render(const Job& job, int& nHeavy) {
        if (const char* err = loadPage(job.page)) return err;
        mark("load-page");
        nHeavy = countHeavy();
        mark("count");

        // Viec truoc da bao cha (OK/ERR) va cha da chep xong truoc khi gui viec moi ⇒ giai phong an toan.
        shm.reset();
        const qsizetype bytes = qsizetype(job.w) * job.h * 4;
        shm = std::make_unique<QSharedMemory>(job.key);
        if (!shm->create(int(bytes))) {
            shm.reset();
            return "shm-create";
        }
        shm->lock();
        auto* pixels = static_cast<uchar*>(shm->data());
        // Tai lieu nay la BAN RIENG cua tien trinh con: an annot chi trong bo nho, khong ghi file.
        std::optional<OwnAnnotHideGuard> hideGuard;
        hideGuard.emplace(page, job.hideOwn, true);
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(job.w, job.h, FPDFBitmap_BGRA, pixels, job.w * 4);
        if (!bmp) {
            hideGuard.reset();
            shm->unlock();
            return "bitmap";
        }
        FPDFBitmap_FillRect(bmp, 0, 0, job.w, job.h, 0xFFFFFFFF);
        mark("bitmap");
        FPDF_RenderPageBitmap(bmp, page, 0, 0, job.w, job.h, 0, FPDF_ANNOT);
        mark("render");
        // Lop form (AcroForm/XFA widgets) ve SAU, nhu PdfRenderer::FormEnv o tien trinh chinh.
        if (form) FPDF_FFLDraw(form, bmp, page, 0, 0, job.w, job.h, 0, FPDF_ANNOT);
        mark("form");
        FPDFBitmap_Destroy(bmp);
        shm->unlock();
        hideGuard.reset();   // truoc khi dong trang: guard con giu FPDF_PAGE
        return nullptr;
    }
};

bool parseServeLine(const char* line, Job& job) {
    char key[512] = {0};
    int hide = 0;
    if (std::sscanf(line, "%d %d %d %d %511s", &job.page, &job.w, &job.h, &hide, key) != 5) return false;
    job.hideOwn = hide != 0;
    job.key = QString::fromLocal8Bit(key);
    return true;
}

// Dong "T <trang> <scaleK> <x> <y> <w> <h> <shmKey>" (scaleK = ti le x 10000).
bool parseTileLine(const char* line, TileJob& t) {
    char key[512] = {0};
    if (std::sscanf(line, "T %d %d %d %d %d %d %511s", &t.page, &t.scaleK, &t.x, &t.y, &t.w, &t.h, key) != 7) return false;
    t.key = QString::fromLocal8Bit(key);
    return t.page >= 0 && t.scaleK > 0 && t.x >= 0 && t.y >= 0
        && t.w > 0 && t.h > 0 && t.w <= 20000 && t.h <= 20000 && !t.key.isEmpty();
}

} // namespace

int trRenderWorkerMain(int argc, char* argv[]) {
    // Do thoi gian tung pha (TR_WORKER_TIMING=1, mac dinh tat) ghi ra stderr cua tien trinh con.
    Worker wk;
    wk.timing = std::getenv("TR_WORKER_TIMING") != nullptr;
    wk.tm.start();
    // argv: [0] exe, [1] --render-worker <pdf> <page> <w> <h> <shmKey> [hideOwn]   (mot viec, cu)
    //       [1] --render-worker-serve <pdf>                                       (nhieu viec qua stdin)
    const bool serve = argc >= 3 && std::strcmp(argv[1], "--render-worker-serve") == 0;
    const bool oneShot = argc >= 7 && std::strcmp(argv[1], "--render-worker") == 0;
    if (!serve && !oneShot)
        return fail("usage: --render-worker <pdf> <page> <w> <h> <shmKey> | --render-worker-serve <pdf>");

    Job first;
    if (oneShot) {
        first.page = std::atoi(argv[3]);
        first.w = std::atoi(argv[4]);
        first.h = std::atoi(argv[5]);
        first.key = QString::fromLocal8Bit(argv[6]);
        first.hideOwn = argc >= 8 && std::strcmp(argv[7], "1") == 0;
        if (first.page < 0 || first.w <= 0 || first.h <= 0 || first.w > 20000 || first.h > 20000 || first.key.isEmpty())
            return fail("bad-args");
    }

    const QString pdfPath = QString::fromLocal8Bit(argv[2]);
    FPDF_LIBRARY_CONFIG config{};
    config.version = 2;
    FPDF_InitLibraryWithConfig(&config);

    // DE 28/12 muc 3: tep giu bang FILE_SHARE_DELETE (khong FPDF_LoadDocument) de Save khong bi win32=32.
    tr::core::SharedPdfFile sharedFile;   // phai song den sau FPDF_CloseDocument (cuoi ham)
    wk.doc = sharedFile.load(pdfPath, nullptr);
    if (!wk.doc) {
        FPDF_DestroyLibrary();
        return fail("load-doc");
    }
    if (FPDF_GetFormType(wk.doc) != FORMTYPE_NONE) {
        wk.ffi.version = 2;
        wk.form = FPDFDOC_InitFormFillEnvironment(wk.doc, &wk.ffi);
    }

    int rc = 0;
    if (oneShot) {
        int nHeavy = 0;
        const char* err = wk.render(first, nHeavy);
        if (err) {
            std::fprintf(stdout, "ERR %s\n", err);
            rc = 1;
        } else {
            std::fprintf(stdout, "OK %d %d heavy=%d\n", first.w, first.h, nHeavy);
        }
        std::fflush(stdout);
        if (rc == 0) {
            // Giữ shared memory cho tới khi cha đọc xong (dòng trên stdin hoặc EOF).
            int ch = 0;
            while ((ch = std::getchar()) != EOF && ch != '\n') {}
        }
    } else {
        // DE 26/12 01h52 muc 1: cha chet (pipe dong) ⇒ thoat ngay, ke ca khi dang ve.
        trStartParentWatch();
        // Che do phien: moi dong stdin la "<trang> <w> <h> <hideOwn 0|1> <shmKey>"; "bye" hoac EOF = thoat.
        // Cha gui viec moi chi SAU KHI da doc xong dong OK/ERR cua viec truoc (tuan tu).
        char line[1024];
        while (std::fgets(line, sizeof line, stdin)) {
            if (std::strncmp(line, "bye", 3) == 0) break;
            // DE 26/12 (muc 2): "P <trang>" chi nap trang (giu trong tien trinh), khong ve, khong shm. Tra "PD <trang> heavy=N".
            if (line[0] == 'P' && line[1] == ' ') {
                const int pg = std::atoi(line + 2);
                const char* err = nullptr;
                int nHeavy = 0;
                if (pg < 0) err = "bad-line";
                else if ((err = wk.loadPage(pg)) == nullptr) nHeavy = wk.countHeavy();
                if (err) std::fprintf(stdout, "ERR %s\n", err);
                else     std::fprintf(stdout, "PD %d heavy=%d\n", pg, nHeavy);
                std::fflush(stdout);
                continue;
            }
            if (line[0] == 'T' && line[1] == ' ') {
                TileJob t;
                const char* err = nullptr;
                int nHeavy = 0;
                if (!parseTileLine(line, t)) err = "bad-line";
                else err = wk.renderTile(t, nHeavy);
                if (err) std::fprintf(stdout, "ERR %s\n", err);
                else     std::fprintf(stdout, "OK %d %d tile heavy=%d\n", t.w, t.h, nHeavy);
                std::fflush(stdout);
                continue;
            }
            Job job;
            if (!parseServeLine(line, job) || job.page < 0 || job.w <= 0 || job.h <= 0
                || job.w > 20000 || job.h > 20000 || job.key.isEmpty()) {
                std::fprintf(stdout, "ERR bad-line\n");
                std::fflush(stdout);
                continue;
            }
            int nHeavy = 0;
            const char* err = wk.render(job, nHeavy);
            if (err) std::fprintf(stdout, "ERR %s\n", err);
            else     std::fprintf(stdout, "OK %d %d heavy=%d\n", job.w, job.h, nHeavy);
            std::fflush(stdout);
        }
    }

    wk.closePage();
    wk.shm.reset();
    if (wk.form) FPDFDOC_ExitFormFillEnvironment(wk.form);
    FPDF_CloseDocument(wk.doc);
    FPDF_DestroyLibrary();
    return rc;
}
