#include <QPainter>
#include <QRadialGradient>
#include "MainWindow.h"
#ifndef _WIN32
#include <cerrno>
#include <signal.h>
#endif
#include "edit/EditRoutes.h"
#include "ui/AnnotDeletePolicy.h"
#include "core/PyramidTileRender.h"
#include "core/PyramidTileClient.h"
#include "core/TileCachePyramid.h"
#include "core/AtomicFileReplace.h"
#include "core/BonUiTiming.h"
#include "core/StartupTiming.h"
#include "core/EditPhaseAudit.h"
#include "annotations/MarqueeSelect.h"
#include <QTimer>
#include <QOpenGLWidget>
#include <memory>
#include <vector>
#include <functional>
#include "core/EarlyOpen.h"
#include <QTabBar>
#include <QTabWidget>

namespace {
// Luna U1: thanh tien trinh mong chay lien tuc (CPU, khong qua GL) — hien ngay luc bam mo tep,
// tat khi trang dau hien (finishPageDisplay) hoac sau 60 s (an toan khi mo loi).
class OpenBusyBar : public QWidget {
public:
    explicit OpenBusyBar(QWidget* parent) : QWidget(parent) {
        setFixedHeight(3);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAccessibleName(QStringLiteral("Opening document"));
        m_tick.setInterval(33);
        QObject::connect(&m_tick, &QTimer::timeout, this, [this] { m_ph += 0.025; if (m_ph > 1.0) m_ph -= 1.0; update(); });
        m_guard.setSingleShot(true);
        m_guard.setInterval(60000);
        QObject::connect(&m_guard, &QTimer::timeout, this, [this] { stop(); });
        hide();
    }
    void start() { m_ph = 0.0; m_tick.start(); m_guard.start(); show(); raise(); }
    void stop() { m_tick.stop(); m_guard.stop(); hide(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        QColor ac = palette().color(QPalette::Highlight);
        QColor track = ac; track.setAlpha(40);
        p.fillRect(rect(), track);
        const int w = width(), seg = qMax(80, w / 5);
        const int x = int((w + seg) * m_ph) - seg;
        p.fillRect(QRect(x, 0, seg, height()), ac);
    }
private:
    QTimer m_tick, m_guard;
    double m_ph = 0.0;
};
}  // namespace

void MainWindow::setOpenBusy(bool on) {
    auto* bar = static_cast<OpenBusyBar*>(m_openBusy);
    QWidget* host = m_docTabs ? m_docTabs->parentWidget() : nullptr;   // ContinuousView la con cua m_docTabs va phu len moi widget anh em => bar phai o cap cha
    if (!bar) { if (!on || !host) return; bar = new OpenBusyBar(host); m_openBusy = bar; }
    if (!on) { qDebug().noquote() << "[openbusy] TAT t_ms=" << EarlyOpen::sinceProcessStartMs(); bar->stop(); return; }
    placeOpenBusy();
    bar->start();
    bar->repaint();   // ve ngay (openFile con chay dong bo ~100 ms truoc khi tro lai vong lap su kien)
    qDebug().noquote() << "[openbusy] BAT t_ms=" << EarlyOpen::sinceProcessStartMs();
}

void MainWindow::placeOpenBusy() {
    if (!m_openBusy || !m_docTabs || !m_docTabs->parentWidget()) return;
    const QPoint o = m_docTabs->mapTo(m_docTabs->parentWidget(), QPoint(0, m_docTabs->tabBar()->height()));
    m_openBusy->setGeometry(o.x(), o.y(), m_docTabs->width(), 3);
}
#include "core/EarlyOpen.h"
#include "core/ShellThumb.h"
#include "../core/PdfiumLock.h"
#include "ThemeTokens.h"
#include "BrandTheme.h"
#include <QDebug>
#include "PdfView.h"
#include "WelcomePage.h"
#include "PdfGpuView.h"
#include "ThumbnailPanel.h"
#include "ThumbKeepMap.h"
#include "ContinuousView.h"
#include "FindBar.h"
#include "ToastChip.h"
#include "OcrPanel.h"
#include "MergeDialog.h"
#include "ToolCatalog.h"
#include "ToolRunDialog.h"
#include "PrinterDialog.h"
#include "CompareDialog.h"
#include "CrossCheckDialog.h"
#include "../core/CrossCheckProject.h"
#include "InfoDialog.h"
#include "ConvertDialogs.h"
#include "AttachDialog.h"
#include "T3Dialogs.h"
#include "core/SpoolWatcher.h"
#include "core/VirtualPrinter.h"
#include "SignDialog.h"
#include "AboutDialog.h"
#include "FeedbackDialog.h"     // TR-A1
#include <QProgressDialog>
#include "ToolbarIcons.h"       // TR-AI1 — icon "ai"
#include <QStackedWidget>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QUuid>
#include <QDir>
#include "core/OcrEngine.h"
#include "core/OcrTextLayer.h"
#include "core/PdfiumLock.h"
#include "core/DocTaskGate.h"
#include "core/SheetCatalogText.h"
#include "core/AppVersion.h"           // TR-BETA1 — TR_DISPLAY_VERSION cho tiêu đề cửa sổ
#include "core/Bisect.h"
#include "core/FastExit.h"
#include "PrintDialog.h"
#include "core/PdfDocument.h"
#include "core/PdfRenderer.h"
#include "core/PdfEditor.h"
#include "PageOrderUtil.h"          // TR-TH1: pure page-order algebra
#include "core/PageOrderPdf.h"      // TR-TH1: one PDFium reorder implementation
#include <QDateTime>                // TR-TH1: unique temp path per transaction
#include "core/TextSearch.h"
#include "core/VectorLayer.h"
#include "core/ForeignAnnotLayer.h"
#include "core/OwnAnnotHideGuard.h"
#include "core/PdfCoords.h"
#include "core/PdfLinks.h"
#include "core/PageCache.h"
#include "core/ExtFeatures.h"
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QBuffer>
#include <QHostAddress>
#include "core/VectorCacheFile.h"
#include "annotations/AnnotationManager.h"
#include "core/GoogleAuth.h"
#include "core/Translator.h"
#include "TranslationPopup.h"
#include "NoteInputDialog.h"
#include "core/UpdateChecker.h"
#include "GateDialog.h"
#include "UiProbe.h"
#include "CommandRegistry.h"

#include <fpdf_text.h>
#include <fpdf_doc.h>
#include <fpdf_edit.h>
#include <fpdf_annot.h>
#include <fpdf_save.h>
#include <cmath>
// 0927 LƯỢT 8: trần chờ pool render khi đóng tab/thoát app — LƯỢT 26: trị số giờ nằm
// ở mặc định `renderWaitMs = 3000` của MainWindow::shutdownTab (MainWindow.h).
#include <algorithm>
#include <vector>
#include <QList>

extern QMutex s_pdfiumMutex;

#include <QApplication>
#include <QGraphicsDropShadowEffect>
#include <QSplitter>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <QToolBar>
#include <QLabel>
#include <QAction>
#include <QActionGroup>

#include <QStatusBar>
#include <QSettings>
#include <QStandardPaths>
#include "DialogDir.h"
#include "WinOpenDialog.h"
#include <QIntValidator>
#include <QSignalBlocker>
#include <QFileDialog>
#include <QFileInfo>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QCloseEvent>
#include <QTimer>
#include <QIcon>
#include <QElapsedTimer>
#include <QEventLoop>
#include <cstdio>
#include <QPixmap>
#include <QColorDialog>
#include <QComboBox>
#include <QInputDialog>
#include <QMenu>
#include <QMenuBar>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QMessageBox>
#include <QFile>
#ifndef Q_OS_WIN
#include <malloc.h>
#endif
#include <QPair>
#include <QTabBar>
#include <QShortcut>
#include <QInputDialog>
#include <QToolButton>
#include <QVBoxLayout>
#include <QDir>
#include <QDateTime>
#include <QHash>
#include <QUrl>
#include <QDesktopServices>
#include <QRegularExpression>
#include <QToolTip>
#include <QCursor>
#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QClipboard>
#include <QGuiApplication>
#include <QSpinBox>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QTextEdit>
#include <QPlainTextEdit>   // 0927 L6: probeEditAnnotViaGui tim QPlainTextEdit trong hop
#include <QPushButton>
#include <QCoreApplication>
#include <QFrame>
#include <QTextStream>
#include <QPointer>
#include <QMap>
#include <QSharedPointer>
#include <QScrollBar>
#include <QThread>
#ifdef Q_OS_WIN
#include <windows.h>   // 🔴 LƯỢT 28 (Thử A): GetProcessHeaps/HeapCompact
#include <heapapi.h>
#include <psapi.h>
#include <tlhelp32.h>

#endif

namespace {
// Nhan goi y thanh Comment: ve chu bi cat "…" khi hep thay vi ep thanh cong cu tran.
class ElidedHintLabel : public QLabel {
public:
    using QLabel::QLabel;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const QRect r = contentsRect().adjusted(0, 0, -8, 0);   // = padding-right cua QSS
        if (r.width() < 90) return;   // chi con vai chu "P…" thi bo han
        p.setPen(palette().color(QPalette::WindowText));
        p.setFont(font());
        p.drawText(r, int(alignment()), fontMetrics().elidedText(text(), Qt::ElideRight, r.width()));
    }
};
}

namespace {
struct MarkupDebugWriter {
    FPDF_FILEWRITE base;
    QFile file;
    static int writeBlock(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
        auto* ctx = reinterpret_cast<MarkupDebugWriter*>(self);
        return ctx->file.write(static_cast<const char*>(data), size) == static_cast<qint64>(size) ? 1 : 0;
    }
};
}

// ── Helpers ──────────────────────────────────────────────────────────────────

// 🔴 LƯỢT 28 (VIỆC 1c — Thử A): HeapCompact MỌI heap cua process. Sau dong tab
// nang, free-list khoi lon (>16 KB, ngoai LFH) dai ra ⇒ moi lan malloc lon cua
// PDFium pha do dai free-list (L26: CPU/ranh-gioi object tang don dieu). Chi goi
// tren luong UI, sau closeJob.finished — KHONG doi thu tu dong tab.
// Do: TORREADER_HEAPCOMPACT=1. Neu so ung ⇒ mac dinh bat (TORREADER_NO_HEAPCOMPACT tat).
// DE 26/12 10h34 (muc 3): Move undo/redo hien NGAY. Dich cac hinh cache cua uid theo delta
// hien thi (dxU,dyU la delta PDF chua xoay; cong thuc nghich dao pdfToDisp, PdfCoords.h).
// Tra true neu co hinh bi dich. Khong giu khoa PDFium.
static bool shiftCachedVisualsForMove(QList<AnnotVisual>& list, const QString& uid,
                                      double dxU, double dyU, int rot) {
    double ddx = dxU, ddy = -dyU;   // rot 0: disp = (xu, Hd - yu)
    switch (rot) {
        case 1: ddx = dyU;  ddy = dxU;  break;   // disp = (yu, xu)
        case 2: ddx = -dxU; ddy = dyU;  break;   // disp = (Wd - xu, yu)
        case 3: ddx = -dyU; ddy = -dxU; break;   // disp = (Wd - yu, Hd - xu)
        default: break;
    }
    bool changed = false;
    for (auto& v : list) {
        if (v.uid != uid) continue;
        v.rect.translate(ddx, ddy);
        for (auto& stroke : v.ink) for (auto& p : stroke) p += QPointF(ddx, ddy);
        for (auto& q : v.quads) q.translate(ddx, ddy);
        changed = true;
    }
    return changed;
}

// DE 26/12 10h34 (muc 3): Restyle undo/redo hien NGAY: doi mau net, do day,
// nen theo cung quy tac setAnnotStyle (nen = mau net, alpha = fillAlpha). FreeText van ghi truoc.
// FreeText: overlay ve tu av.text / av.fontSize / av.stroke (drawFreeTextOverlay), nen chi doi
// mau va co chu; khong co vien/nen.
static bool applyStyleToCachedVisuals(QList<AnnotVisual>& list, const QString& uid,
                                      const QColor& color, float width, bool fill, int fillAlpha,
                                      bool isFreeText, float fontSize) {
    bool changed = false;
    for (auto& v : list) {
        if (v.uid != uid) continue;
        v.stroke = color;
        v.hasColor = true;
        if (isFreeText) {
            if (fontSize > 0) v.fontSize = fontSize;
        } else {
            v.border = width;
            v.hasFill = fill;
            if (fill) v.fill = QColor(color.red(), color.green(), color.blue(), qBound(0, fillAlpha, 255));
        }
        changed = true;
    }
    return changed;
}

static void compactAllHeaps() {
#ifdef Q_OS_WIN
    const unsigned n = GetProcessHeaps(0, nullptr);
    if (n == 0 || n > 1024) return;
    std::vector<HANDLE> heaps(n);
    if (GetProcessHeaps(static_cast<DWORD>(n), heaps.data()))
        for (HANDLE h : heaps) HeapCompact(h, 0);
#endif
}
static bool heapCompactOnClose() {
    static const bool on = qEnvironmentVariableIsSet("TORREADER_HEAPCOMPACT")
        && !qEnvironmentVariableIsSet("TORREADER_NO_HEAPCOMPACT");
    return on;
}

// Write temp file to system temp dir (not next to PDF) to avoid permission issues
// on protected locations: Downloads, network shares, read-only USB, UAC folders.
// Ten ban nhap co khoa theo PID: <ten>_<ms>_p<pid>.tortmp. Tien trinh con song thi
// sweepOrphanTempDrafts() KHONG xoa ban nhap cua no (tab mo lau khong ghi van giu).
static QString makeTmpPath(const QString& pdfPath) {
    return QDir::temp().filePath(
        QFileInfo(pdfPath).baseName() + "_" +
        QString::number(QDateTime::currentMSecsSinceEpoch()) + "_p" +
        QString::number(QCoreApplication::applicationPid()) + ".tortmp");
}

#ifndef Q_OS_WIN
#include <unistd.h>
#include <cerrno>
#endif

// PID con song? Windows: OpenProcess + STILL_ACTIVE. Khac: kill(pid,0).
// Khoa song theo ten (DE 23h55 muc 5): moi tien trinh TorReader giu mutex "Local\TorReader-live-<pid>"
// suot doi song. Mutex nam trong kernel nen OS tu dong dong handle khi tien trinh chet (ke ca bi kill),
// va khong nham khi PID duoc tai dung cho tien trinh khac.
#ifdef Q_OS_WIN
static HANDLE s_liveMutex = nullptr;   // giu suot doi tien trinh, khong dong
static QString liveMutexName(qint64 pid) {
    return QStringLiteral("Local\\TorReader-live-%1").arg(pid);
}
static void holdLiveMutex() {
    if (s_liveMutex) return;
    const std::wstring name = liveMutexName(QCoreApplication::applicationPid()).toStdWString();
    s_liveMutex = CreateMutexW(nullptr, FALSE, name.c_str());
}
static bool liveMutexExists(qint64 pid) {
    const std::wstring name = liveMutexName(pid).toStdWString();
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
    if (!m) return false;
    CloseHandle(m);
    return true;
}
#endif

static bool processAlive(qint64 pid) {
    if (pid <= 0) return false;
#ifdef Q_OS_WIN
    if (liveMutexExists(pid)) return true;   // khoa ten: tien trinh TorReader con song
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;   // co tien trinh nhung khong mo duoc: coi la song
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    // PID có thể bị tái dùng bởi tiến trình khác (sau khi TorReader bị kill): chỉ coi là
    // "còn sống" khi tiến trình đó là TorReader; nếu không, bản nháp mồ côi vẫn được dọn.
    if (alive) {
        wchar_t image[MAX_PATH * 2] = {0};
        DWORD n = static_cast<DWORD>(sizeof(image) / sizeof(image[0]));
        if (QueryFullProcessImageNameW(h, 0, image, &n)) {
            const QString base = QFileInfo(QString::fromWCharArray(image, static_cast<int>(n))).fileName();
            alive = base.startsWith(QLatin1String("TorReader"), Qt::CaseInsensitive);
        }
    }
    CloseHandle(h);
    return alive;
#else
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

// Lay PID tu ten ban nhap "<...>_p<pid>.tortmp[...]"; -1 neu ten cu (khong co PID).
static qint64 draftOwnerPid(const QString& fileName) {
    const int dot = fileName.indexOf(QLatin1String(".tortmp"), 0, Qt::CaseInsensitive);
    if (dot < 0) return -1;
    const QString stem = fileName.left(dot);
    const int at = stem.lastIndexOf(QLatin1String("_p"));
    if (at < 0) return -1;
    bool ok = false;
    const qint64 pid = stem.mid(at + 2).toLongLong(&ok);
    return ok ? pid : -1;
}

bool removeWorkingCopy(const QString& path) {
    if (path.isEmpty()) return false;
    QFileInfo fi(path);
    const QString tmpDir = QDir::cleanPath(QDir::temp().absolutePath());
#ifdef Q_OS_WIN
    const auto pathCase = Qt::CaseInsensitive;
#else
    const auto pathCase = Qt::CaseSensitive;
#endif
    const bool inTmp = QDir::cleanPath(fi.absolutePath()).compare(tmpDir, pathCase) == 0;
    const bool isTort = (fi.suffix().compare("tortmp", Qt::CaseInsensitive) == 0);
    if (!inTmp || !isTort) {
        qWarning() << "[safety] TU CHOI xoa file khong phai ban nhap:" << path;
        return false;
    }
    return QFile::remove(path);
}

// Dọn bản nháp `.tortmp` mồ côi trong %TEMP% (app bị kill/_Exit không kịp xoá).
// Chỉ xoá tệp: đuôi .tortmp, nằm đúng thư mục temp, cũ > 10 phút, và xoá được
// (tệp đang bị tiến trình khác khoá thì QFile::remove thất bại ⇒ bỏ qua).
// 10 phút (CEO 17/12): mỗi lượt treo để lại bản 514 MB; 13 tệp = 6,6 GB đầy ổ C.
// Gồm cả tệp phụ `<ten>.tortmp.<hậu tố>` (vd `.ownaptmp`, QTemporaryFile) còn sót khi tiến trình bị giết.
// Ngưỡng tuổi của bản nháp mồ côi (ms). Đặt thành hằng số có tên để test/đọc mã thấy ngay.
static constexpr qint64 kOrphanDraftAgeMs = 10LL * 60 * 1000;

void sweepOrphanTempDrafts() {
    const QDir tmp = QDir::temp();
    const qint64 cutoff = QDateTime::currentMSecsSinceEpoch() - kOrphanDraftAgeMs;
    int removed = 0;
    for (const QFileInfo& fi : tmp.entryInfoList({QStringLiteral("*.tortmp*")}, QDir::Files)) {
        if (!fi.fileName().contains(QLatin1String(".tortmp"), Qt::CaseInsensitive)) continue;
        if (fi.lastModified().toMSecsSinceEpoch() > cutoff) continue;
        // Khoa PID: ban nhap cua tien trinh con song khong bao gio bi xoa (du da cu).
        if (processAlive(draftOwnerPid(fi.fileName()))) continue;
        // Bản chính .tortmp đi qua removeWorkingCopy (có kiểm tra an toàn); phụ thì QFile::remove
        // nhưng vẫn chỉ trong thư mục temp (entryInfoList đã giới hạn) và chỉ khi đã cũ.
        const bool ok = fi.suffix().compare(QLatin1String("tortmp"), Qt::CaseInsensitive) == 0
            ? removeWorkingCopy(fi.absoluteFilePath())
            : QFile::remove(fi.absoluteFilePath());
        if (ok) ++removed;
    }
    if (removed > 0)
        qInfo().noquote() << "[tortmp] don ban nhap mo coi:" << removed;
}

// ── Constructor / Destructor ─────────────────────────────────────────────────

// Ctrl+A / Ctrl+C la ApplicationShortcut: khi focus dang o o nhap chu (popup Comments, o trang, ...)
// phai tac dong len o do, khong duoc chon/copy chu PDF phia sau. true = da xu ly.
static bool textInputEdit(bool selectAll) {
    QWidget* fw = QApplication::focusWidget();
    if (auto* le = qobject_cast<QLineEdit*>(fw)) { selectAll ? le->selectAll() : le->copy(); return true; }
    if (auto* pe = qobject_cast<QPlainTextEdit*>(fw)) { selectAll ? pe->selectAll() : pe->copy(); return true; }
    if (auto* te = qobject_cast<QTextEdit*>(fw)) { selectAll ? te->selectAll() : te->copy(); return true; }
    return false;
}

// Bo nho RIENG (commit) cua tien trinh — cung nghia voi "RIENG(commit)" trong cac bai do.
static qint64 privateBytesNow() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return qint64(pmc.PrivateUsage);
    return 0;
#else
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    for (const QByteArray& l : f.readAll().split('\n'))
        if (l.startsWith("RssAnon:")) return l.mid(8).trimmed().split(' ').first().toLongLong() * 1024;
    return 0;
#endif
}
static qint64 g_privateBaseline = 0;   // RIENG luc cua so vua dung xong, chua mo tai lieu = "app rong"

// 1028 (7.4): hai khoan RIENG ngoai heap, DO truc tiep (khong uoc): ngan xep luong da commit (TEB StackBase-StackLimit
// cua moi luong) va vung ghi duoc cua DLL (VirtualQuery MEM_IMAGE, commit, co quyen ghi). Windows; Linux tra 0.
static void vmBreakdown(qint64& stacks, qint64& dllData, int& nThreads) {
    stacks = dllData = 0; nThreads = 0;
#ifdef Q_OS_WIN
    struct Tbi { LONG st; PVOID teb; PVOID pid; PVOID tid; ULONG_PTR aff; LONG pri; LONG bpri; };
    typedef LONG (NTAPI* NtQit)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static NtQit nq = reinterpret_cast<NtQit>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    HANDLE snap = nq ? CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0) : INVALID_HANDLE_VALUE;
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{}; te.dwSize = sizeof(te);
        const DWORD me = GetCurrentProcessId();
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != me) continue;
            ++nThreads;
            HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!h) continue;
            Tbi ti{};
            if (nq(h, 0, &ti, sizeof(ti), nullptr) == 0 && ti.teb) {
                const NT_TIB* tib = static_cast<const NT_TIB*>(ti.teb);   // dau TEB = NT_TIB, cung tien trinh nen doc truc tiep duoc
                const char* base = static_cast<const char*>(tib->StackBase);
                const char* lim  = static_cast<const char*>(tib->StackLimit);
                if (base > lim) stacks += qint64(base - lim);
            }
            CloseHandle(h);
        }
        CloseHandle(snap);
    }
    MEMORY_BASIC_INFORMATION mbi;
    for (const char* a = nullptr; VirtualQuery(a, &mbi, sizeof(mbi)) == sizeof(mbi); a = static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE
            && (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            dllData += qint64(mbi.RegionSize);
        if (static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize <= a) break;
    }
#endif
}
static qint64 g_stacksBaseline = 0, g_dllDataBaseline = 0;

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    trstartup::Scope startupTiming("window-constructor");
    {
        static bool s_orphanSweepDone = false;   // một lần mỗi tiến trình
#ifdef Q_OS_WIN
        holdLiveMutex();   // giữ khoá sống TRƯỚC khi quét: tiến trình khác không coi bản nháp của ta là mồ côi
#endif
        if (!s_orphanSweepDone) { s_orphanSweepDone = true; sweepOrphanTempDrafts(); }
    }
    m_editor     = std::make_unique<PdfEditor>(this);
    m_textSearch = new TextSearch(this);

    // Chan doan RAM (M10): TORREADER_MEMLOG=<giay> => ghi bang ke kho anh moi N giay vao nhat ky de biet kho nao tang dan. Tat mac dinh.
    if (const int memSec = qEnvironmentVariableIntValue("TORREADER_MEMLOG"); memSec > 0) {
        auto* tm = new QTimer(this);
        connect(tm, &QTimer::timeout, this, [this] {
            qDebug().noquote() << "[memlog] RIENG=" << (privateBytesNow() >> 20) << "MB\n" << probeMemBreakdown();
        });
        tm->start(memSec * 1000);
    }

    {
        trstartup::Scope timing("window-action-bars");
        setupActionBar();
        setupCommentBar();
    }
    auto* scDelete = new QAction(QStringLiteral("Delete"), this);
    scDelete->setShortcut(QKeySequence(Qt::Key_Delete));
    addAction(scDelete);
    connect(scDelete, &QAction::triggered, this, [this]{
        // CEO 14/12: Delete xoa duoc ca o Continuous (comment them duoc thi xoa duoc).
        if (groupActive()) deleteSelectedGroup();
        else if (m_selPage >= 0 && m_selIdx >= 0) deleteSelectedAnnot(m_selPage, m_selIdx);
    });
    TrCmd::declare("markup.delete.key", "Delete", "shortcut", "Delete");
    TrCmd::bindAction(scDelete, "markup.delete.key", "shortcut");
    // Ctrl+C trong che do Select → Copy vung chon vao clipboard (SPEC_TEXTSEL_ADOBE).
    {
        auto* a = new QAction(this);
        a->setShortcutContext(Qt::ApplicationShortcut);
        a->setShortcut(QKeySequence::Copy);
        connect(a, &QAction::triggered, this, [this]{
            if (textInputEdit(false)) return;
            auto* t = currentTab();
            if (!t || !t->textSel.active) return;
            copyTextSelectionToClipboard();
        });
        addAction(a);
        a->setText(QStringLiteral("Copy"));
        TrCmd::declare("edit.copytext", "Copy text", "shortcut", "Ctrl+C");   // giu nguyen dong declare cu
        TrCmd::bindAction(a, "edit.copytext", "shortcut");
    }
    // Ctrl+A trong che do Select → chon toan bo chu trang hien tai.
    {
        auto* a = new QAction(this);
        a->setShortcutContext(Qt::ApplicationShortcut);
        a->setShortcut(QKeySequence(QKeySequence::SelectAll));
        connect(a, &QAction::triggered, this, [this]{
            if (textInputEdit(true)) return;
            auto* t = currentTab();
            if (!t || !t->doc || !t->doc->isOpen()) return;
const int page = (m_fastMode && m_continuousView)
                                  ? m_continuousView->currentPage() : t->currentPage;
            // Trang chua nap = FPDF_LoadPage 250 ms+ (r9 q1 Select All 268 ms tren UI):
            // nap + dem chu o luong nen, ket qua tra ve UI.
            FPDF_DOCUMENT d = t->doc->raw();
            auto* w = new QFutureWatcher<int>(this);
            connect(w, &QFutureWatcher<int>::finished, this, [this, w, t, page, s = t->serial] {
                const int total = w->result();
                w->deleteLater();
                if (!tabAlive(t, s) || t != currentTab() || total <= 0) return;
                onTextSelectionChanged(page, 0, page, total - 1);
            });
            trdoc::Task task(d, "selectAll");   // token dang ky tren UI: doc khong dong khi task con chay
            w->setFuture(QtConcurrent::run([d, page, task = std::move(task)] {
                const TextSelection::PageInfo info = TextSelection::pageFor(d, page);
                if (!info.tp) return 0;
                TimedPdfiumLock lock(__FILE__, __LINE__);
                return FPDFText_CountChars(info.tp);
            }));
        });
        addAction(a);
        a->setText(QStringLiteral("Select All"));
        TrCmd::declare("edit.selectall", "Select all", "shortcut", "Ctrl+A");   // giu nguyen dong declare cu
        TrCmd::bindAction(a, "edit.selectall", "shortcut");
    }
    // Ctrl+Shift+F12: chup cua so + dump mau ra %TEMP% (SPEC_PROBE_LOG_SNAPSHOT muc 3).
    {
        auto* a = new QAction(this);
        a->setShortcutContext(Qt::ApplicationShortcut);
        a->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F12")));
        connect(a, &QAction::triggered, this, &MainWindow::captureUiSnapshot);
        addAction(a);
        TrCmd::declare("ui.snapshot", "Capture UI snapshot", "shortcut", "Ctrl+Shift+F12");
        a->setText(QStringLiteral("Capture UI snapshot"));
        TrCmd::bindAction(a, "ui.snapshot", "shortcut");
    }
    // ── Find bar shortcuts (application-level, don't let widgets eat them) ──
    { auto* a = new QAction(this); a->setShortcutContext(Qt::ApplicationShortcut);
      a->setShortcut(QKeySequence("Ctrl+F"));
      connect(a, &QAction::triggered, this, [this]{
          if (!m_findBar) return;
          placeFindBar();
          m_findBar->showAndFocus();
      }); addAction(a);
      a->setText(QStringLiteral("Find..."));
      TrCmd::declare("search.find", "Find", "shortcut", "Ctrl+F");   // giu nguyen dong declare cu
      TrCmd::bindAction(a, "search.find", "shortcut");
    }
    { auto* escAction = new QAction(this); escAction->setShortcutContext(Qt::ApplicationShortcut);
      escAction->setShortcut(QKeySequence(Qt::Key_Escape));
      connect(escAction, &QAction::triggered, this, [this]{
          if (m_findBar && m_findBar->isVisible()) {
              m_findBar->closeBar();
              return;
          }
          if (isFullScreen()) {   // Adobe: Esc thoat Full Screen
              if (auto* fs = findChild<QAction*>(QStringLiteral("cmd.view.fullscreen.menu"))) { fs->setChecked(false); return; }
          }
          clearTextSelection();
          pushToolToViews(PdfGpuView::ViewTool::Pan, 0);
          if (m_selectTextAct) m_selectTextAct->setChecked(false);
          m_selPage = -1; m_selIdx = -1;
      }); addAction(escAction);
      TrCmd::declare("edit.esc", "Escape", "shortcut", "Esc");
      escAction->setText(QStringLiteral("Escape"));
      TrCmd::bindAction(escAction, "edit.esc", "shortcut");
    }
    { auto* a = new QAction(this); a->setShortcutContext(Qt::ApplicationShortcut);
      a->setShortcut(QKeySequence(Qt::Key_F3));
      connect(a, &QAction::triggered, this, [this]{
          if (m_findBar && m_findBar->isVisible()) {
              // Simulate Enter for next match
              QMetaObject::invokeMethod(m_findBar, "onNext", Qt::QueuedConnection);
          } else if (m_findBar) {
              // Reopen and search with last query
              m_findBar->showAndFocus();
              QMetaObject::invokeMethod(m_findBar, "onReturnPressed", Qt::QueuedConnection);
          }
      }); addAction(a);
      a->setText(QStringLiteral("Find Next"));
      TrCmd::declare("search.findnext", "Find next", "shortcut", "F3");   // giu nguyen dong declare cu
      TrCmd::bindAction(a, "search.findnext", "shortcut");
    }
    { auto* a = new QAction(this); a->setShortcutContext(Qt::ApplicationShortcut);
      a->setShortcuts({QKeySequence("Shift+F3"), QKeySequence("Ctrl+Shift+F3")});
      connect(a, &QAction::triggered, this, [this]{
          if (m_findBar && m_findBar->isVisible())
              QMetaObject::invokeMethod(m_findBar, "onPrev", Qt::QueuedConnection);
      }); addAction(a);
      a->setText(QStringLiteral("Find Previous"));
      TrCmd::declare("search.findprev", "Find previous", "shortcut", "Shift+F3");   // giu nguyen dong declare cu
      TrCmd::bindAction(a, "search.findprev", "shortcut");
    }

    auto* scPageDown = new QShortcut(QKeySequence(Qt::Key_PageDown), this, [this]{
        if (auto* t = currentTab()) {
            int n = qMin(t->currentPage + 1, t->doc->pageCount() - 1);
            if (n != t->currentPage) onPageChanged(n);
        }
    });
    TrCmd::declare("nav.next", "Next page", "shortcut", "PageDown");
    scPageDown->setProperty("cmdId", "nav.next");
    auto* scPageUp = new QShortcut(QKeySequence(Qt::Key_PageUp), this, [this]{
        if (auto* t = currentTab()) {
            int n = qMax(t->currentPage - 1, 0);
            if (n != t->currentPage) onPageChanged(n);
        }
    });
    TrCmd::declare("nav.prev", "Previous page", "shortcut", "PageUp");
    scPageUp->setProperty("cmdId", "nav.prev");
    // Home/End are bound to the actual navigation actions in setupMenuBar().

    {
        trstartup::Scope timing("window-menu");
        setupMenuBar();
    }

    m_splitter = new QSplitter(Qt::Horizontal, this);
    // LOI_CHU_2510-3: tay cam 5px mac dinh qua mong de nguoc chuot keo co gian
    // sidebar — nang len 8px (QSS width tren ::handle KHONG doi duoc hinh hoc,
    // da do: dump van 5px khi QSS ghi 1px). QSS chi lo phan VE.
    m_splitter->setHandleWidth(8);

    trstartup::mark("window-thumbnails-begin");
    m_thumbPanel = new ThumbnailPanel(m_splitter);
    trstartup::mark("window-thumbnails-end");

    // TR-T1: bấm một tool trong sidebar trái (icon wrench) ⇒ chạy như menu Tools.
    connect(m_thumbPanel, &ThumbnailPanel::toolsToolActivated, this,
            [this](const QString& id) { runToolEntry(id); });

    // Anh thumbnail cua MOI trang duoc dung lam anh THO cho che do lien tuc:
    // pan/zoom co ngay hinh mo de ve, net dan sau khi khung hinh on dinh.
    connect(m_thumbPanel, &ThumbnailPanel::lowResPageAvailable, this,
            [this](int pg, const QImage& img) {
        // DE 24/12 13h25 (nét): thumbnail dung lam lowres lam mo trang dang co preview net ⇒ khong ghi de.
        // DE 24/12 14h45 (WD_B): tho dang co con dung (khong het han) va rong >= thumbnail moi ⇒ giu;
        // trang vua sua/Undo/Redo (het han) hoac chua co tho, hoac tho cu nho hon ⇒ thay.
        if (m_continuousView && !m_continuousView->hasPagePreview(pg)) {
            const int newW = qMin(320, img.width());
            if (m_continuousView->pageLowResStale(pg) || !m_continuousView->hasPageLowRes(pg)
                || m_continuousView->pageLowResWidth(pg) < newW)
                m_continuousView->setPageLowRes(pg, img);
        }
        offerPreview(pg, img);
    });


    m_thumbPanel->setMinimumWidth(150);  // rail 40px + noi dung panel

    m_docTabs = new QTabWidget;
    m_docTabs->setTabsClosable(true);
    m_docTabs->setMovable(true);
    // documentMode bat khong duoc: Fusion ve them vach trang o vien tab bar
    m_docTabs->setElideMode(Qt::ElideRight);
    m_docTabs->installEventFilter(this);
    m_docTabs->tabBar()->setAutoHide(false);  // always show tab bar, even with a single file
    {
        trstartup::Scope timing("window-welcome");
        addWelcomeTab();
    }

    m_continuousView = new ContinuousView;
    m_continuousView->installEventFilter(this);
    // DE 26/12 04h42 muc 3: vach "dang tai" chi can cho o DANG THAY; du thi tat ngay (khong doi 40 s).
    connect(m_continuousView, &ContinuousView::tilesVisibleReady, this, [this] {
        if (m_openBusy && m_openBusy->isVisible()) setOpenBusy(false);
    });
    // DE 25/12 22h32 (TR_TILEVIEW=1): cot thu nho xin anh qua TileView (cung hang doi/cache voi o chinh).
    connect(m_thumbPanel, &ThumbnailPanel::tileWishChanged, this,
            [this](const QVector<int>& pages, int widthPx) {
        if (m_continuousView) m_continuousView->setThumbWish(pages, widthPx);
    });
    connect(m_continuousView, &ContinuousView::thumbImageReady, this,
            [this](int pg, const QImage& img) {
        // DE 27/12 (muc 2): ảnh thumbnail của tài liệu CŨ (tab vừa đổi) không được vẽ lên tab mới.
        DocTab* tab = currentTab();
        const bool okDoc = tab && tab->doc && m_continuousView && m_continuousView->document() == tab->doc.get();
        qDebug().noquote() << QString("[thumbdiag] tileThumb pg=%1 okDoc=%2 w=%3").arg(pg).arg(okDoc).arg(img.width());
        if (!okDoc) return;
        m_thumbPanel->setTileThumb(pg, img);
    });
    // DE 22/12: prefetch gap trang CHUA BIET so doi tuong ⇒ xin tile-server nap (1 lan moi trang), khong nap trong UI.
    // Trang da co so doi tuong (nhe hoac nang) ⇒ tra false, duong cu. Khong giao lai cung trang (tranh xin lap).
    PageCache::setOffloadHook([this](FPDF_DOCUMENT raw, int page) -> bool {
        static QSet<QString> offloaded;   // "pdf|page" da giao tile-server
        static QSet<QString> tiled;       // "pdf|page|t": da xin o 72 dpi ca trang cho thumbnail (DE 21/12)
        DocTab* tab = currentTab();
        if (!tab || !tab->doc || !tab->renderer || tab->doc->raw() != raw) return false;
        const QString pdf = tab->doc->filePath();
        const QString key = pdf + QLatin1Char('|') + QString::number(page);
        if (pdf.isEmpty()) return false;
        // DE 21/12 (chan doan [slotms] QTimer ~260 ms): md5 tep KHONG bam tren luong UI (46 MB ~0,3 s).
        // Chi doc ban ghi nho; chua co ⇒ bam nen. Dang bam ⇒ giu trang (khong nap o UI), khong bam duoc ⇒ duong cu.
        const QString md5 = tr::core::pyramidFileMd5Peek(pdf);
        if (md5.isEmpty()) {
            if (tr::core::pyramidMd5Kick(pdf)) QtConcurrent::run([pdf] { tr::core::pyramidFileMd5(pdf); });
            return tr::core::pyramidMd5Busy(pdf);
        }
        if (tab->renderer->pageObjectCountKnown(page)) {
            // DE 21/12 (muc 1): trang da biet NANG ⇒ thumbnail lay o 72 dpi tu tile-server (ca trang, 1 lan/trang).
            if (!tr::core::isHeavyPage(tab->renderer->pageObjectCount(page))) return false;
            const QString tkey = key + QStringLiteral("|t");
            if (tiled.contains(tkey)) return true;
            const QSizeF pg = tab->renderer->pageSizePts(page);
            if (pg.isEmpty()) return false;   // chua co kich thuoc (tile-server chua bao): thumbnail thu lai sau
            const tr::core::PyramidGrid g = tr::core::pyramidGrid(QSize(qRound(pg.width()), qRound(pg.height())));
            if (g.cols <= 0 || g.rows <= 0) return false;
            auto* cli = tileClientFor(tab, tab->serial, pdf, md5);
            if (!cli || cli->isFailed()) return false;
            tiled.insert(tkey);
            cli->request(page, 72, 0, 0, g.cols - 1, g.rows - 1);
            return true;
        }
        if (offloaded.contains(key)) return false;
        auto* cli = tileClientFor(tab, tab->serial, pdf, md5);
        if (!cli || cli->isFailed()) return false;
        offloaded.insert(key);
        cli->warmPage(page);
        return true;
    });
    // DE 20/12 16h58: trang nang thieu o vung nhin ⇒ tile-server render dung vung (khong xin PDFium UI)
    connect(m_continuousView, &ContinuousView::tileRegionNeeded, this,
            [this](int page, int dpi, int c0, int r0, int c1, int r1, QString md5) {
        DocTab* tab = currentTab();
        if (!tab || !tab->doc) return;
        tileClientFor(tab, tab->serial, tab->doc->filePath(), md5)->requestUrgent(page, dpi, c0, r0, c1, r1);
    });

    // 🔴 SUA 2026-08-31: khoi connect nay TRUOC DAY nam o dong ~415, tuc TRUOC khi
    // m_continuousView duoc tao (dong 431) => Qt bao "connect(ContinuousView, MainWindow):
    // invalid nullptr parameter" va duong xin thumbnail CHUA BAO GIO chay. Do la ly do
    // Continuous van hien "Loading..." du da co co che bac 2.
    // VIỆC 3: ContinuousView xin thumbnail cho trang visible chua co noi dung.
    // Pool tu dedup boi m_queuedPrio nen khong spam; uu tien 0 = cao nhat.
    connect(m_continuousView, &ContinuousView::needThumbnail, this, [this](int page) {
        auto* t = currentTab();
        // DE 24/12 22h35 (B2): trang dang cho noi dung moi ⇒ khong chay thumbnail cua no (chen vao khoa PDFium).
        if (m_continuousView && m_continuousView->contentAwaiting(page)) return;
        if (t && t->thumbPool && t->thumbPool->isOpen())
            t->thumbPool->requestThumbnail(page, 0);
    });

    // Right panel: tab bar always visible; continuous view shown below when active.
    // B5 (Z4, spec Adobe DC): rightPanel = hang ngang [cot doc | dock Comments phai].
    // Dock chi mo khi che do Comment bat — them widget BEN TRONG rightPanel nen
    // khong doi chi so widget cua QSplitter (tranh dung do B1/B4/B6 cua Z2).
    auto* rightPanel = new QWidget(m_splitter);
    // LOI_CHU_2510-3: chot minimum nho cho cot giua de tay cam splitter ben phai
    // co khoi chay keo 2 chieu (min suy ra tu layout cua cac trang tab ~1100px lam
    // tay cam bi KET: panel Tools bi day ve min 180 va keo khong nhuc).
    rightPanel->setMinimumWidth(280);
    // DB-GD v7 (C3b): [cot doc | dock Comments] la QSplitter ngang — keo mep trai dock 220–480 px,
    // nho do rong (ui/commentsDockWidth), cung tay cam 7px nhu panel Tools.
    auto* rightRow = new QHBoxLayout(rightPanel);
    rightRow->setContentsMargins(0, 0, 0, 0);
    rightRow->setSpacing(0);
    m_rightSplit = new QSplitter(Qt::Horizontal, rightPanel);
    m_rightSplit->setObjectName(QStringLiteral("rightSplit"));
    m_rightSplit->setChildrenCollapsible(false);
    rightRow->addWidget(m_rightSplit);
    auto* rightCol = new QWidget(m_rightSplit);
    auto* rightLayout = new QVBoxLayout(rightCol);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);
    m_commentsDock = new QWidget(m_rightSplit);
    m_commentsDock->setObjectName(QStringLiteral("commentsDock"));
    m_commentsDock->setMinimumWidth(220);
    m_commentsDock->setMaximumWidth(480);
    m_commentsDockLay = new QVBoxLayout(m_commentsDock);
    m_commentsDockLay->setContentsMargins(0, 0, 0, 0);
    m_commentsDockLay->setSpacing(0);

    // Comments keeps the existing dock geometry and its single shared panel.
    m_dockTabs = new QTabBar(m_commentsDock);
    m_dockTabs->setObjectName(QStringLiteral("dockTabs"));
    m_dockTabs->setDrawBase(false);
    m_dockTabs->setExpanding(false);
    m_dockTabs->setDocumentMode(true);
    m_dockTabs->addTab(QStringLiteral("Comments"));
    m_dockTabs->setStyleSheet(QStringLiteral(
        "QTabBar#dockTabs { background:%1; border-bottom:1px solid %2; }"
        "QTabBar#dockTabs::tab { padding:4px 12px; font-size:9pt; color:%3; }"
        "QTabBar#dockTabs::tab:selected { color:%4; font-weight:600;"
        "  border-bottom:2px solid %4; }")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().bgAlt),
             BrandTheme::qssColor(BrandTheme::tokens().border),
             BrandTheme::qssColor(BrandTheme::tokens().fgDim),
             BrandTheme::qssColor(BrandTheme::tokens().accent)));
    m_commentsDockLay->addWidget(m_dockTabs);

    m_dockStack = new QStackedWidget(m_commentsDock);
    m_dockStack->setObjectName(QStringLiteral("dockStack"));
    m_commentsHost = new QWidget(m_dockStack);
    m_commentsHostLay = new QVBoxLayout(m_commentsHost);
    m_commentsHostLay->setContentsMargins(0, 0, 0, 0);
    m_commentsHostLay->setSpacing(0);
    m_dockStack->addWidget(m_commentsHost);
    m_commentsDockLay->addWidget(m_dockStack, 1);
    m_rightSplit->setStretchFactor(0, 1);
    m_rightSplit->setStretchFactor(1, 0);
    m_rightSplit->setCollapsible(0, false);
    m_rightSplit->setCollapsible(1, false);
    connect(m_rightSplit, &QSplitter::splitterMoved, this, [this](int, int) {
        const QList<int> sz = m_rightSplit->sizes();
        if (sz.size() == 2 && m_commentsDock->isVisible() && sz[1] >= 220) {
            QSettings().setValue(QStringLiteral("ui/commentsDockWidth"), sz[1]);
            QSettings().sync();
        }
    });
    m_commentsDock->hide();
    rightLayout->addWidget(m_docTabs);
    if (m_commentBar) rightLayout->addWidget(m_commentBar);
    rightLayout->addWidget(m_continuousView);
    m_continuousView->hide();

    {
        const int savedW = QSettings().value(QStringLiteral("ui/leftPanelWidth"), 280).toInt();
        const int leftW = savedW < 180 ? 260 : qBound(180, savedW, 600);
        m_splitter->setSizes({leftW, qMax(400, 1000 - leftW)});
        if (savedW < 180) {
            QSettings settings;
            settings.setValue(QStringLiteral("ui/leftPanelWidth"), leftW);
            settings.sync();
        }
    }
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    connect(m_splitter, &QSplitter::splitterMoved, this, [this](int, int) {
        const QList<int> s = m_splitter->sizes();
        if (s.isEmpty()) return;
        if (s.first() >= 180)
            QSettings().setValue(QStringLiteral("ui/leftPanelWidth"), s.first());
    });

    m_splitter->setCollapsible(0, false);
    m_splitter->setCollapsible(1, false);

    if (!QSettings().value(QStringLiteral("ui/navPaneOpen"), true).toBool()) {
        if (m_thumbPanel) m_thumbPanel->hide();
        for (const QPointer<QObject>& p : TrCmd::targetsOf(QStringLiteral("view.navpane"))) {
            if (auto* a = qobject_cast<QAction*>(p.data())) {
                QSignalBlocker blocker(a);
                a->setChecked(false);
            }
        }
    }

    setCentralWidget(m_splitter);

    // ── Find bar (floating over reading column) ─────────────────────
    m_findBar = new FindBar(rightCol);
    m_findBar->hide();
    // Reposition FindBar on parent resize
    rightCol->installEventFilter(this);

    // ── Toast chip (Spec DC-B3: thong bao thoáng, góc dưới-trái, tự ẩn) ──
    m_toast = new ToastChip(rightCol);
    m_toast->hide();

    // B5 (Z4, vong 16): moi lan DOI TAB (Home/Tools/tep) phai tinh lai thanh Comment
    // + dock phai. Truoc day placeCommentBar chi duoc goi gian tiep qua
    // updatePageIndicator (khong chay khi tab Home/Tools hien hanh) nen bar de ke
    // vi tri cu (roi xuong day khi docTabs keo dai o trang Home). QueuedConnection
    // de chay SAU khi onTabChanged ap dung xong bo cuc tab.
    connect(m_docTabs, &QTabWidget::currentChanged, this, [this](int) { placeCommentBar(); },
            Qt::QueuedConnection);
    connect(m_docTabs, &QTabWidget::currentChanged,    this, &MainWindow::onTabChanged);
    connect(m_docTabs, &QTabWidget::tabCloseRequested, this, &MainWindow::onTabClose);
    updateWelcomeChrome();
    connect(m_thumbPanel, &ThumbnailPanel::requestComments, this, &MainWindow::onCommentsRequested);
    // C1b: rail Comments dong/mo dock phai khi Comment Toolbar dang bat.
    connect(m_thumbPanel, &ThumbnailPanel::commentsDockToggleRequested, this, [this] {
        if (!m_commentsDock || !m_commentToggleAct) return;
        auto* t = currentTab();
        if (m_commentsDock->isVisible()) {
            setCommentsDockOpen(false);
            m_thumbPanel->syncRailCommentsDock(false);
        } else if (t && t->doc && t->doc->isOpen() && m_commentToggleAct->isChecked()) {
            setCommentsDockOpen(true);
            m_thumbPanel->syncRailCommentsDock(true);
        } else {
            m_thumbPanel->syncRailCommentsDock(false);
        }
    });
    connect(m_thumbPanel, &ThumbnailPanel::pageClicked,
            this, &MainWindow::onPageChanged);
    connect(m_thumbPanel, &ThumbnailPanel::pageContextMenu,
            this, &MainWindow::showThumbnailContextMenu);
    // B6 (SPEC_DC): nut ⋯ cua panel Page Thumbnails -> menu thao tac trang hien co
    connect(m_thumbPanel, &ThumbnailPanel::pageMenuRequested, this, [this] {
        auto* t = currentTab();
        if (!t || !t->doc || !t->doc->isOpen()) return;
        showThumbnailContextMenu(t->currentPage, QCursor::pos());
    });
    connect(m_thumbPanel, &ThumbnailPanel::annotToolSelected, this, [this](int id){
        // Dong bo 2 chieu (SPEC_FIX_PICK_TOOL): bam tool khac Select (id != 10)
        // thi tat nut toolbar Select; bam Select o sidebar thi nut toolbar sang.
        // setChecked TRUOC khi pushToolToViews de signal toggled cua nut toolbar
        // (day Pan khi tat) khong ghi de len tool vua chon — vi du bam Rect khi
        // Select dang ON phai ra Rect, khong ra Pan.
        if (m_selectTextAct) m_selectTextAct->setChecked(id == 10);
        pushToolToViews(static_cast<PdfGpuView::ViewTool>(id), id);
    });
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): nut Insert trong tab Comments.
    connect(m_thumbPanel, &ThumbnailPanel::insertImageRequested,
            this, &MainWindow::onInsertImage);
    // ── OCR tab trong sidebar (SPEC_OCR_TAB phan 1b) ────────────────────
    // Panel chi phat lenh + hien trang thai; chinh runOcr lo chay nhan dang.
    if (auto* ocrP = m_thumbPanel->ocrPanel()) {
        connect(ocrP, &OcrPanel::recognizeWholeRequested,
                this, &MainWindow::onOcrWholeFromTab);
        connect(ocrP, &OcrPanel::recognizeCurrentPageRequested,
                this, &MainWindow::onOcrPageFromTab);
        connect(ocrP, &OcrPanel::cancelRequested, this, [this] {
            if (m_ocrCancel) m_ocrCancel->storeRelaxed(1);
        });
        connect(this, &MainWindow::ocrProgress, ocrP, &OcrPanel::setProgress);
        connect(this, &MainWindow::ocrPageFinished, ocrP,
                [ocrP](int page, int words) {
            ocrP->setPageWords(page, words);
            ocrP->refresh();
        });
    }
    connect(m_thumbPanel, &ThumbnailPanel::commentActivated, this, &MainWindow::onCommentActivated);
    // CEO 14/12: Delete tu hang Comments (chuot phai / phim Delete) ⇒ cung duong xoa markup.
    connect(m_thumbPanel, &ThumbnailPanel::commentDeleteRequested, this, [this](int page, int idx) {
        deleteSelectedAnnot(page, idx);
    });
    connect(m_thumbPanel, &ThumbnailPanel::commentTextEdited, this,
            [this](int page, int idx, const QString& text) {
        auto* t = currentTab();
        if (!t || !t->annotMgr) return;
        const auto& lst = annotsForPage(t, page);
        if (idx < 0 || idx >= lst.size()) return;
        const QString oldText = lst[idx].text;
        if (oldText == text) return;
        const QString uid = lst[idx].uid;
        if (!t->annotMgr->setAnnotContents(page, idx, text)) return;
        MarkupUndoEntry ue;
        ue.kind = MarkupUndoEntry::ContentsEdit;
        ue.page = page; ue.uid = uid;
        ue.oldText = oldText; ue.newText = text;
        if (!ue.uid.isEmpty()) pushUndo(t, ue);
        t->dirty = true; updateTabDirty(t);
        invalidateAnnotPage(t, page);
        refreshAnnotVisuals(t, page);
        refreshCommentsForPage(t, page);
        if (t->view) t->view->update();
    });
    connect(m_thumbPanel, &ThumbnailPanel::annotStyleChanged, this,
            [this](QColor color, double width, bool fill, int fillOpacityPct, double fontSize){
        m_annotStyle.strokeColor = color;
        m_annotStyle.strokeWidth = static_cast<float>(width);
        m_annotStyle.fontSize    = static_cast<float>(fontSize);
        m_annotStyle.opacity     = 1.0f;
        QColor fc = color;
        fc.setAlpha(qBound(0, qRound(255.0 * fillOpacityPct / 100.0), 255));
        m_annotStyle.fillColor = fill ? fc : QColor(Qt::transparent);  // bb-ok: mau du lieu chu thich
        // vong 42: thanh Comment inline soi theo khoi "Markup style" (1 nguon chan ly)
        syncCommentInlineFromPanel();
    });

    // Text search — shared state between FindBar and SearchPanel
    connect(m_thumbPanel, &ThumbnailPanel::searchRequested,
            this, [this](const QString& query, bool matchDiacritics) {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen() || query.trimmed().isEmpty()) return;
        handleSearchRequest(query, Qt::CaseInsensitive, matchDiacritics);
    });
    // Found results go to both SearchPanel and FindBar's result tracking
    connect(m_textSearch, &TextSearch::found,
            m_thumbPanel, &ThumbnailPanel::addSearchResult);
    connect(m_textSearch, &TextSearch::progress,
            m_thumbPanel, &ThumbnailPanel::setSearchProgress);
    connect(m_thumbPanel, &ThumbnailPanel::searchResultSelected,
            this, [this](int page, QList<QRectF> rects) {
        auto* t = currentTab();
        if (!t) return;
        m_textSearch->cancel();
        t->searchCurrentIdx = -1;
        if (rects.isEmpty()) return;
        const QRectF firstRect = rects.first();

        // Tim chi so cua ket qua vua bam trong ket qua cua tab (so theo page + rect dau).
        for (int i = 0; i < t->searchResults.size(); ++i) {
            const SearchResult& r = t->searchResults[i];
            if (r.pageIndex != page || r.rects.isEmpty()) continue;
            if (r.rects.first() == firstRect) { t->searchCurrentIdx = i; break; }
        }

        onPageChanged(page);

        // Cuon toi DUNG VI TRI: tam ket qua vao giua vung nhin. GiU NGUYEN zoom.
        QPoint scrollBefore(0, 0), scrollAfter(0, 0);
        QPointF rectCenterVp(1e9, 1e9);
        if (m_fastMode && m_continuousView) {
            auto* hb = m_continuousView->horizontalScrollBar();
            auto* vb = m_continuousView->verticalScrollBar();
            scrollBefore = QPoint(hb->value(), vb->value());
            m_continuousView->scrollToPageRect(page, firstRect);
            scrollAfter = QPoint(hb->value(), vb->value());
            rectCenterVp = m_continuousView->probeRectCenterInViewport(page, firstRect);
        } else if (auto* t = currentTab()) {
            if (auto* view = t->view) {
                rectCenterVp = view->pdfToWidget(firstRect.center());
                scrollBefore = rectCenterVp.toPoint();
                view->centerOnPageRect(firstRect);
                rectCenterVp = view->pdfToWidget(firstRect.center());
                scrollAfter = rectCenterVp.toPoint();
            }
        }

        applySearchHighlights(t->searchResults, t->searchCurrentIdx);
        if (m_findBar) m_findBar->setCurrentMatch(t->searchCurrentIdx);

        // Nghiem thu bang so: rect co trong vung nhin va tam cach tam vung nhin
        // khong qua 10% chieu cao vung nhin?
        bool rectTrongVungNhin = false;
        int vpW = 0, vpH = 0;
        if (m_fastMode && m_continuousView) {
            vpW = m_continuousView->viewport()->width();
            vpH = m_continuousView->viewport()->height();
        } else if (auto* t = currentTab()) {
            if (auto* view = t->view) { vpW = view->width(); vpH = view->height(); }
        }
        if (vpW > 0 && vpH > 0)
            rectTrongVungNhin = (rectCenterVp.x() >= 0 && rectCenterVp.x() <= vpW
                                 && rectCenterVp.y() >= 0 && rectCenterVp.y() <= vpH
                                 && qAbs(rectCenterVp.y() - vpH / 2.0) <= 0.1 * vpH);
// Chi tiet de doi chieu: vi tri tam rect trong viewport va gioi han cuon.
        QString diag;
        if (m_fastMode && m_continuousView) {
            diag = QStringLiteral(" rectCenterVp=%1,%2 rangeYMax=%3")
                        .arg(rectCenterVp.x(), 0, 'f', 1).arg(rectCenterVp.y(), 0, 'f', 1)
                        .arg(m_continuousView->verticalScrollBar()->maximum());
        } else {
            diag = QStringLiteral(" rectCenterVp=%1,%2 vpH=%3")
                        .arg(rectCenterVp.x(), 0, 'f', 1).arg(rectCenterVp.y(), 0, 'f', 1)
                        .arg(vpH);
        }
        qInfo().noquote() << QString("[searchnav] page=%1 rectPdf=%2,%3,%4,%5 scrollBefore=%6,%7 scrollAfter=%8,%9 rectTrongVungNhin=%10%11")
            .arg(page)
            .arg(QString::number(firstRect.x(), 'f', 1))
            .arg(QString::number(firstRect.y(), 'f', 1))
            .arg(QString::number(firstRect.width(), 'f', 1))
            .arg(QString::number(firstRect.height(), 'f', 1))
            .arg(scrollBefore.x()).arg(scrollBefore.y())
            .arg(scrollAfter.x()).arg(scrollAfter.y())
            .arg(rectTrongVungNhin ? 1 : 0)
            .arg(diag);
    });

    // FindBar connections
    // Vong 16 (Z4): moi lan MOI thanh tim (Ctrl+F / kính lúp) phai dat lai vi tri +
    // be rong — truoc day chi Resize cua cot doc moi goi placeFindBar nen bar co
    // the hien o vi tri/du rong cu.
    connect(m_findBar, &FindBar::findBarOpened, this, [this] { placeFindBar(); });
    // Vong 16 (Z4): bo dem "n / N" hien/an lam doi be rong noi dung — tinh lai.
    connect(m_findBar, &FindBar::layoutChanged, this, [this] { placeFindBar(); });
    connect(m_findBar, &FindBar::searchRequested,
            this, [this](const QString& query, Qt::CaseSensitivity cs, bool matchDiacritics) {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen() || query.trimmed().isEmpty()) return;
        handleSearchRequest(query, cs, matchDiacritics);
    });
    connect(m_textSearch, &TextSearch::found,
            this, [this](const SearchResult& r) {
        DocTab* t = m_searchTab;
        if (!t || !m_openDocs.contains(t)) t = currentTab();
        if (!t) return;
        t->searchResults.append(r);
        if (m_findBar) m_findBar->onFound();
    });
    connect(m_textSearch, &TextSearch::searchComplete,
            this, [this](int total) {
        DocTab* t = m_searchTab;
        m_searchTab = nullptr;
        if (!t || !m_openDocs.contains(t)) t = currentTab();
        if (!t) return;
        t->searchCurrentIdx = total > 0 ? 0 : -1;
        if (m_findBar) {
            m_findBar->onSearchComplete(total);
            if (total > 0) m_findBar->setCurrentMatch(0);
        }
        // Chi ap highlight neu tab so huu lan tim kiem con la tab dang xem.
        if (total > 0 && t == currentTab())
            applySearchHighlights(t->searchResults, 0);
    });
    connect(m_findBar, &FindBar::navigateNext,
            this, [this]() {
        auto* t = currentTab();
        if (!t || t->searchResults.isEmpty()) return;
        m_textSearch->cancel();
        int prevIdx = t->searchCurrentIdx;
        t->searchCurrentIdx = (t->searchCurrentIdx + 1) % t->searchResults.size();
        if (prevIdx > t->searchCurrentIdx)
            showToast("Reached end of document, continued from top", 3000);
        const auto& r = t->searchResults[t->searchCurrentIdx];
        onPageChanged(r.pageIndex);
        if (m_fastMode && m_continuousView)
            m_continuousView->scrollToPage(r.pageIndex, "findNext");
        applySearchHighlights(t->searchResults, t->searchCurrentIdx);
        if (m_findBar) m_findBar->setCurrentMatch(t->searchCurrentIdx);
    });
    connect(m_findBar, &FindBar::navigatePrev,
            this, [this]() {
        auto* t = currentTab();
        if (!t || t->searchResults.isEmpty()) return;
        m_textSearch->cancel();
        int prevIdx = t->searchCurrentIdx;
        t->searchCurrentIdx = (t->searchCurrentIdx - 1 + t->searchResults.size()) % t->searchResults.size();
        if (prevIdx < t->searchCurrentIdx)
            showToast("Reached beginning of document, continued from end", 3000);
        const auto& r = t->searchResults[t->searchCurrentIdx];
        onPageChanged(r.pageIndex);
        if (m_fastMode && m_continuousView)
            m_continuousView->scrollToPage(r.pageIndex, "findNext");
        applySearchHighlights(t->searchResults, t->searchCurrentIdx);
        if (m_findBar) m_findBar->setCurrentMatch(t->searchCurrentIdx);
    });
    connect(m_findBar, &FindBar::clearSearchHighlights,
            this, &MainWindow::clearAllSearchHighlights);
    connect(m_thumbPanel, &ThumbnailPanel::searchCleared, this, [this] {
        m_textSearch->cancel();
        if (auto* t = currentTab()) {
            t->searchResults.clear();
            t->searchCurrentIdx = -1;
            t->searchQuery.clear();
        }
        clearAllSearchHighlights();
        if (m_findBar) m_findBar->reset();
        qDebug() << "[find] search cleared";
    });

    // Continuous view page/zoom sync
    // QUICK-SCROLL: cuon do nguoi dung (wheel/keo/phim) khi hang 2 mo → khong khoi phuc cuon cu.
    connect(m_continuousView->verticalScrollBar(), &QAbstractSlider::actionTriggered, this,
            [this] { if (m_preBarValid) m_preBarUserScrolled = true; });
    connect(m_continuousView, &ContinuousView::userPanned, this,
            [this] { if (m_preBarValid) m_preBarUserScrolled = true; });   // QUICK-PAN: Hand-drag
    connect(m_continuousView, &ContinuousView::pageChanged,
            this, [this](int page) {
        // 🔴 LƯỢT 33b (L): su kien nay cua ContinuousView DUNG — khi o che do Single
        // (view an) hen gio 80 ms cuoi cung cua lan doi tab cu van no va ghi de
        // currentPage cua tab dang xem ve 0 ⇒ mat vi tri. Single co duong rieng
        // (PdfGpuView::scrolledToPage → onPageChanged). Chi x ly khi o Continuous.
        if (!m_fastMode) return;
        if (auto* t = currentTab()) {
            t->currentPage = page;
            // 🔴 LƯỢT 33b (L): luu offset cuon THAT de quay lai tab khong nhay ve dinh.
            if (m_continuousView) { t->contScrollY = m_continuousView->scrollY(); t->contPosSaved = true; }
            // 🔴🔴 2026-09-01: bao cho bo render biet trang HIEN TAI la trang nao.
            // Thieu buoc nay thi m_currentPage mai la 0, va MOI anh chat luong day du cua
            // trang khac 0 deu bi vut o cua cuoi voi "drop reason=notCurrent" — day la ly do
            // "tao Text o trang 3 khong bao gio hien" (bat duoc trong log cua owner).
            if (t->renderer) t->renderer->setCurrentPage(page);
            t->fgnDeferred.clear();   // moi lan hien duoc hoan lop bu toi da 1 lan
            m_thumbPanel->setCurrentPage(page);
            // Vong 42: "Page n / N" vao o PERMANENT cua status bar (khong con showMessage thoang)
            updatePageIndicator();   // UI3-01: cuon/keo thanh cuon cap nhat o trang + Prev/Next (giu draft khi dang go)
            refreshAnnotVisuals(t, page);
            schedulePagePrefetch();
        }
    });
    connect(m_continuousView, &ContinuousView::zoomChanged,
            this, [this](double z) {
        if (auto* t = currentTab()) {
            t->zoom = z;
            if (m_zoomCombo) {
                QSignalBlocker zb(m_zoomCombo);
                m_zoomCombo->setCurrentText(QString::number(qRound(z * 100)) + "%");
            }
        }
    });

    // ── Chú thích của phần mềm khác: VÙNG SẮC NÉT theo zoom cho chế độ CUỘN (2026-09-21) ──
    // Single (PdfGpuView) đã có đường này qua `tilesNeeded → buildRegion` (§2.2.2). Continuous
    // KHÔNG có ⇒ lớp bù toàn trang dựng MỘT lần ở zoom nhỏ (maxPx=900/1103) rồi bị kéo giãn khi
    // zoom lên ⇒ chú thích đối tác NHÒE (owner báo). Nay nối vào CÙNG hàm buildRegion, chỉ khác
    // view nhận ảnh. `m_fgnRegionBuilding` nằm trong ContinuousView (chốt chống-chồng-việc): nó
    // chỉ phát một yêu cầu tại một thời điểm; `setForeignAnnotRegion` mở chốt ở MỌI nhánh.
    connect(m_continuousView, &ContinuousView::foreignAnnotRegionNeeded, this,
            [this](int page, double scale, QRect regionPx) {
        auto resetLatch = [this, page, scale, regionPx]() {
            if (m_continuousView)
                m_continuousView->setForeignAnnotRegion(page, scale, regionPx, QImage());
        };
        DocTab* t = currentTab();
        if (!m_fastMode || !t || !m_openDocs.contains(t) || !t->doc || !t->doc->isOpen()) {
            resetLatch(); return;
        }
        // Dùng ĐÚNG lớp mà ContinuousView đang vẽ cho trang này — không phải t->fgnLayer (bản
        // Single) vốn có thể đã trỏ sang trang khác sau khi cuộn.
        auto fl = m_continuousView->foreignAnnotLayer(page);
        if (!fl || !fl->isReady()) { resetLatch(); return; }
        FPDF_DOCUMENT d = t->doc->raw();
        auto* wr = new QFutureWatcher<bool>(this);
        connect(wr, &QFutureWatcher<bool>::finished, this, [this, wr, page, scale, regionPx, fl]{
            wr->deleteLater();
            if (!m_continuousView) return;
            m_continuousView->setForeignAnnotRegion(page, scale, regionPx,
                wr->result() ? fl->regionImage() : QImage());
        });
        // Ghi vào fgnRegionFuture của tab ⇒ cancelForeignAnnotTasks() chờ xong trước khi
        // giải phóng tài liệu (buildRegion cầm con trỏ FPDF_DOCUMENT).
        // 🔴 LƯỢT 22: token ĐĂNG KÝ LÚC SPAWN (UI thread) — beginClose thấy cả task
        // còn xếp hàng; RAII move vào lambda.
        trdoc::Task task(d, "fgnlayer/buildRegion");
        t->fgnRegionFuture = QtConcurrent::run([fl, d, page, scale, regionPx,
                                                task = std::move(task)]{
            return fl->buildRegion(d, page, scale, regionPx);
        });
        wr->setFuture(t->fgnRegionFuture);
        t->addBgWait(t->fgnRegionFuture);    // L22: chờ HẾT — L22b: addBgWait dọn mục đã xong
    });

    // ── Link (SPEC_PDF_LINKS): hover hien URI/Page N, click xu ly ──
    connect(m_continuousView, &ContinuousView::linkHovered,
            this, [this](const QString& txt) {
        showToast(txt, 4000);
    });
    connect(m_continuousView, &ContinuousView::linkActivated,
            this, [this](int page, const PdfLink& link) {
        if (auto* t = currentTab()) onLinkActivated(t, page, link);
    });

    // Extract selected pages (multi-select from thumbnails or bookmarks)
    connect(m_thumbPanel, &ThumbnailPanel::extractPagesRequested,
            this, [this](QList<int> pageIndices) {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen() || pageIndices.isEmpty()) return;
        QString out = QFileDialog::getSaveFileName(
            this, "Extract Pages to New File", dialogStartDir(), "PDF Files (*.pdf)");
        rememberDialogDir(out);
        if (out.isEmpty()) return;
        if (!out.endsWith(".pdf", Qt::CaseInsensitive)) out += ".pdf";
        QApplication::setOverrideCursor(Qt::WaitCursor);
        PdfEditor* editor = m_editor.get();
        QString srcPath   = t->doc->filePath();
        auto* watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this,
                [this, watcher, out]() {
            watcher->deleteLater();
            QApplication::restoreOverrideCursor();
            if (watcher->result())
                openFile(out);
            else
                QMessageBox::warning(this, "Extract Error", m_editor->lastError());
        });
        watcher->setFuture(QtConcurrent::run([editor, srcPath, pageIndices, out]() -> bool {
            return editor->extractPageList(srcPath, pageIndices, out);
        }));
    });

    // TR-TH1 — Pages drag-reorder. Everything (PDFium write, working-copy swap,
    // current-page tracking, undo entry, overlap guard) lives in
    // MainWindow::onPagesReordered / MainWindow::commitPageOrder. The old inline
    // handler mutated currentPage BEFORE knowing whether the write succeeded,
    // had no undo entry and allowed unlimited overlapping background jobs.
    connect(m_thumbPanel, &ThumbnailPanel::pagesReordered,
            this, &MainWindow::onPagesReordered);

    // Bookmark drag-reorder
    connect(m_thumbPanel, &ThumbnailPanel::bookmarksReordered,
            this, [this](QList<int> newOrder) {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen()) return;
        QString path = t->doc->filePath();
        QString tmp  = makeTmpPath(path);
        QApplication::setOverrideCursor(Qt::WaitCursor);
        PdfEditor* editor = m_editor.get();
        auto* watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this,
                [this, watcher, t, path, tmp, s = t->serial]() {
            watcher->deleteLater();
            QApplication::restoreOverrideCursor();
            if (!tabAlive(t, s)) return;   // 🔴 L20: tab đóng giữa lúc reorder — đừng chạm reloadTab
            if (watcher->result())
                reloadTab(t, path, tmp);
            else
                QMessageBox::warning(this, "Reorder Error", m_editor->lastError());
        });
        watcher->setFuture(QtConcurrent::run([editor, path, newOrder, tmp]() -> bool {
            return editor->reorderBookmarks(path, newOrder, tmp);
        }));
    });

    // Dung logo thuong hieu (tor.svg) cho ca cua so — About da dung logo nay (DB-01: mot nhan dien)
    setWindowIcon(QIcon(":/brand/logo/tor.svg"));
    setAcceptDrops(true);

    // Start in light mode; TORREADER_FORCE_THEME=dark|light ep theme cho viec
    // nghiem thu bang anh (khong phai bam chuot).
    BrandTheme::Mode initMode = BrandTheme::Mode::Light;      // MAC DINH SANG khi chay lan dau
    bool persistInit = true;
    const QByteArray forceTheme = qgetenv("TORREADER_FORCE_THEME");
    if (!forceTheme.isEmpty()) { initMode = BrandTheme::modeFromName(QString::fromLatin1(forceTheme)); persistInit = false; }
    else initMode = BrandTheme::modeFromName(QSettings().value(QStringLiteral("ui/theme"), QStringLiteral("light")).toString());
    {
        trstartup::Scope timing("window-theme");
        applyThemeMode(initMode, persistInit);
    }

    // SPEC_PDF_UI_ADOBE §2 status bar: thông báo · trang n/N · kích thước trang · chế độ xem
    // (vong 42: "Page n / N" la o PERMANENT — lan truoc chi showMessage 2-5,5 s roi mat)
    auto* pageLbl = new QLabel(QString());
    m_statusPage = pageLbl;
    pageLbl->setStyleSheet(QStringLiteral("color:%1; font-size:12px; padding:0 10px;")
                             .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    auto* paperLbl = new QLabel(QString());
    m_statusPaper = paperLbl;
    paperLbl->setStyleSheet(QStringLiteral("color:%1; font-size:12px; padding:0 10px;")
                             .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    auto* modeLbl = new QLabel(QString());
    m_statusMode = modeLbl;
    modeLbl->setStyleSheet(QStringLiteral("color:%1; font-size:12px; padding:0 10px;")
                           .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    statusBar()->addPermanentWidget(pageLbl);
    statusBar()->addPermanentWidget(paperLbl);
    statusBar()->addPermanentWidget(modeLbl);
    // Spec DC-B3: MAC DINH khong co thanh trang thai co dinh — thong bao qua
    // toast chip; kich thuoc trang hien o góc duoi-trai khung trang (hover).
    // Bat lai qua View ▸ Show Status Bar.
    statusBar()->hide();
    modeLbl->setText(m_fastMode ? QStringLiteral("View: Fast") : QStringLiteral("View: Quality"));

    // B3 (SPEC_DC): bo hang goi y phim o status bar (phim tắt da co trong tooltip
    // va Help ▸ Keyboard Shortcuts). Status bar an MAC DINH; bat lai bang
    // View ▸ Show Status Bar. Thong bao thoang di qua chip m_statusChip.
    statusBar()->setVisible(QSettings().value(QStringLiteral("ui/showStatusBar"), false).toBool());
    // ⚠️ PHAI la con CUA SO (khong phai centralWidget): centralWidget la QSplitter —
    // QSplitter tu them moi widget con vao lam PANEL MOI (chip bi day thanh cot
    // 339px ben phai — loi "panel phai bung 190px khi Ctrl+S", verifier vong 14).
    m_statusChip = new QLabel(this);
    m_statusChip->setObjectName(QStringLiteral("statusChip"));
    m_statusChip->setTextFormat(Qt::PlainText);
    m_statusChip->setStyleSheet(QStringLiteral(
        "QLabel#statusChip { background:%1; color:%2; border:1px solid %3; border-radius:12px; padding:3px 14px; font-size:12px; }")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().bgAlt),
             BrandTheme::qssColor(BrandTheme::tokens().fg),
             BrandTheme::qssColor(BrandTheme::tokens().border)));
    m_statusChip->hide();
    m_statusChipTimer = new QTimer(this);
    m_statusChipTimer->setSingleShot(true);
    connect(m_statusChipTimer, &QTimer::timeout, m_statusChip, &QWidget::hide);
    connect(statusBar(), &QStatusBar::messageChanged, this, [this](const QString& msg){
        if (!m_statusChip) return;
        if (statusBar()->isVisible()) { m_statusChip->hide(); return; }   // bar hien -> thong bao o bar
        if (msg.isEmpty()) { m_statusChip->hide(); m_statusChipTimer->stop(); return; }
        m_statusChip->setText(msg);
        m_statusChip->adjustSize();
        m_statusChip->move(12, qMax(4, height() - m_statusChip->height() - 12));
        m_statusChip->show();
        m_statusChip->raise();
        m_statusChipTimer->start(4000);
    });
    updateWelcomeChrome();
    statusBar()->setSizeGripEnabled(false);   // DB-01: tay nam he thong lo o goc phai-duoi, lech theme Toi

    showToast("Open a PDF to get started");

    // ── Translation feature ───────────────────────────────────────────────────
    {
        trstartup::Scope timing("window-translation");
        m_googleAuth = new GoogleAuth(this);
        m_translator = new Translator(this);
        m_transPopup = new TranslationPopup(nullptr); // top-level floating window
    }

    connect(m_translator, &Translator::finished,
            this, [this](const QString& orig, const QString& trans) {
        m_transPopup->showTranslation(orig, trans, m_lastTransPos);
    });
    connect(m_translator, &Translator::failed,
            this, [this](const QString& err) {
        showToast("Translation failed: " + err, 4000);
    });

    connect(m_continuousView, &ContinuousView::shapeCommitRequested, this,
            [this](int page, AnnotTool tool, QPointF a, QPointF b) {
        if (auto* tab = currentTab()) queueMarkup(tab, page, tool, a, b);
    });
    connect(m_continuousView, &ContinuousView::freehandCommitRequested, this,
            [this](int page, const QVector<QPointF>& points) {
        if (auto* tab = currentTab()) queueMarkup(tab, page, AnnotTool::Freehand, {}, {}, points);
    });
    connect(m_continuousView, &ContinuousView::textBoxRequested, this, [this](int page, QRectF rect) {
        if (auto* tab = currentTab(); tab && tab->view) emit tab->view->textBoxRequested(page, rect);
    });
    connect(m_continuousView, &ContinuousView::noteRequested, this, [this](int page, QPointF point) {
        if (auto* tab = currentTab(); tab && tab->view) emit tab->view->noteRequested(page, point);
    });
    connect(m_continuousView, &ContinuousView::textRegionSelected,
            this, &MainWindow::onTextRegionSelected);

    // Markup pick/context/move (SPEC_CONTINUOUS_MARKUP_EDIT_2026-08-16): dung
    // chung handler voi PdfGpuView — cung AnnotationManager + undo path.
    connect(m_continuousView, &ContinuousView::annotationPickRequested,
            this, [this](int page, QPointF pt) {
        if (auto* t = currentTab()) onAnnotPick(t, page, pt);
    });
    connect(m_continuousView, &ContinuousView::annotationMarqueeRequested,
            this, [this](int page, QRectF r, int mods) {
        if (auto* t = currentTab()) onAnnotMarquee(t, page, r, mods);
    });
    m_continuousView->setMarkupHitTester([this](int page, const QPointF& pt) { return markupHitAt(currentTab(), page, pt); });
    connect(m_continuousView, &ContinuousView::annotationContextRequested,
            this, [this](int page, QPointF pt, QPoint gpos) {
        if (auto* t = currentTab()) onAnnotContext(t, page, pt, gpos);
    });
    connect(m_continuousView, &ContinuousView::annotationMoveRequested,
            this, [this](int page, double dx, double dy) {
        // LUOT 41 (30/09): Continuous chi-xem markup — lop phong thu thu hai.
        // ContinuousView khong con phat tin hieu nay (mousePressEvent da bo
        // nhanh khoi dong keo), nhung chan them o day phong khi con duong khac.
        if (probeContinuousVisible()) {
            qDebug().noquote() << "[continuous-readonly] chan move/resize";
            return;
        }
        if (auto* t = currentTab()) onAnnotMove(t, page, dx, dy);
    });
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): co gian Stamp bang tay nam goc.
    // LUOT 41 (30/09): KHONG con hieu luc trong Continuous (chi con CHON).
    connect(m_continuousView, &ContinuousView::annotationResizeRequested,
            this, [this](int page, QRectF newRectDisp) {
        if (probeContinuousVisible()) {
            qDebug().noquote() << "[continuous-readonly] chan move/resize";
            return;
        }
        if (auto* t = currentTab()) onAnnotResize(t, page, newRectDisp);
    });

    connect(m_continuousView, &ContinuousView::textSelectionChanged,
            this, &MainWindow::onTextSelectionChanged);
    connect(m_continuousView, &ContinuousView::textSelectionCleared,
            this, &MainWindow::onTextSelectionCleared);

    connect(m_continuousView, &ContinuousView::pageContextRequested,
            this, [this](int page, QPoint gpos) {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen()) return;
        QMenu menu(this);
        // Muc copy chu la muc DAU TIEN khi dang co vung chon (SPEC_TEXTSEL_ADOBE).
        if (t->textSel.active) {
            QAction* copyAct = menu.addAction("Copy text");
            copyAct->setShortcut(QKeySequence::Copy);
            connect(copyAct, &QAction::triggered, this, [this]{
                copyTextSelectionToClipboard();
            });
            menu.addSeparator();
        }
        // Chi kiem TRANG HIEN TAI (nap 1 trang, re). Muc "all pages" LUON bat:
        // runOcr tu bo qua trang da OCR, bam nham khi da xong cung vo hai.
        // Khong tinh truoc docNeedsOcr — duyet toan bo trang = treo tren file lon.
        const bool canPage = pageNeedsOcr(t->doc->raw(), page);
        QAction* pageAct = menu.addAction("Recognize text on this page");
        QAction* allAct  = menu.addAction("Recognize text on all pages");
        pageAct->setEnabled(canPage);
        if (!canPage) pageAct->setToolTip("Already recognized");
        QAction* chosen = menu.exec(gpos);
        if (chosen == pageAct) onOcrPageRequested(page);
        else if (chosen == allAct) onOcrAllRequested();
    });

    connect(m_continuousView, &ContinuousView::needAnnotVisuals, this, [this](int page) {
        auto* t = currentTab();
        if (!t || !t->annotMgr || !t->doc || !t->doc->isOpen()) return;
        if (t->visualsScanning.contains(page)) {
            // Rescan loadPageVisuals dang chay nen — apply-back se tu day visuals +
            // ensureForeignAnnotLayer. Chi lay lai lop bu neu trang bi DEFER lan 1.
            if (t == currentTab()) ensureForeignAnnotLayer(t, page);
            return;
        }
        if (t->visualsCache.contains(page) && t->visualsRev.contains(page)) {
            const QList<AnnotVisual> vis = t->visualsCache.value(page);
            m_continuousView->setAnnotVisualsForPage(page, vis);
            if (t == currentTab()) ensureForeignAnnotLayer(t, page);
            return;
        }
        // 🔴 VIỆC 1 (SPEC_SMOOTH_123 31/08): cache miss KHONG goi loadPageVisuals
        // DONG BO tren GUI (site da cho 58s khi khoa ban). Day viec that sang luong
        // nen: refreshAnnotVisuals chay QtConcurrent, nhan ket qua qua signal
        // (applyAnnotVisuals) roi cap nhat giao dien. Khong tra rong lam markup mat.
        refreshAnnotVisuals(t, page);
    });

    m_updateChecker = new UpdateChecker(this);
#if !defined(TORREADER_STORE_BUILD)
    // ── Gate: update check (fires once after window is shown) ─────────────────
    connect(m_updateChecker, &UpdateChecker::updateAvailable,
            this, [this](const QString& ver, const QString& title,
                         const QString& body, bool blocking) {
        m_manualUpdateCheck = false;
        qDebug().noquote()
            << "[gate] local=" << FELIXPDF_VERSION
            << "remote=" << ver
            << "blocking=" << (blocking ? 1 : 0);
        qDebug().noquote() << "[gate] showing dialog blocking=" << (blocking ? 1 : 0);
        GateDialog dlg(title, body, blocking, this);
        dlg.exec();
    });
    connect(m_updateChecker, &UpdateChecker::checkFailed,
            this, [this](const QString& reason) {
        qDebug().noquote() << "[gate] check failed — fail-open, app continues:" << reason;
        if (m_manualUpdateCheck) {
            m_manualUpdateCheck = false;
            QMessageBox::warning(this, QStringLiteral("Check for Updates"), QStringLiteral("Could not check for updates right now.\n") + reason);
        }
    });
    connect(m_updateChecker, &UpdateChecker::upToDate,
            this, [this]() {
        qDebug().noquote() << "[gate] up to date — no dialog";
        if (m_manualUpdateCheck) {
            m_manualUpdateCheck = false;
            QMessageBox::information(this, QStringLiteral("Check for Updates"), QStringLiteral("You are using the latest version of TorReader PDF."));
        }
    });
#endif
    QTimer::singleShot(0, this, [this]() { if (!qEnvironmentVariableIsSet("TR_TEST_INSTANCE")) m_updateChecker->checkForUpdates(); });
    // 🔴🔴 TR-AG4 (08/11/2026) — WARM-UP MÁY IN KHÔNG ĐƯỢC RƠI VÀO CỬA SỔ MỞ TÀI LIỆU.
    // Bản cũ: `singleShot(4000, …)` ⇒ đúng 4 s sau khi khởi động, tức đúng lúc người
    // dùng mở tệp đầu tiên. Đo `--perf-open-probe` (log_ab_after_5, 13:53): spooler
    // treo ⇒ `[print] warmUp ms= 15576` và cả tiến trình đứng theo từng nhịp 4–5 s
    // (mở trang 23 783 ms dù `open_call_ms` chỉ 75 ms). Đây là API hệ thống, không
    // phải việc của app, nhưng app KHÔNG được gọi nó giữa lúc mở trang.
    // Nay: hoãn tới khi KHÔNG còn tài liệu nào mở; thử lại mỗi 3 s, tối đa 20 lần
    // (60 s) rồi thôi — hộp Print tự warm khi người dùng bấm in (chỉ chậm lần đầu).
    {
        auto* warmTimer = new QTimer(this);
        warmTimer->setInterval(4000);
        connect(warmTimer, &QTimer::timeout, this, [this, warmTimer] {
            if (!m_openDocs.isEmpty()) {                 // đang mở/đang có tài liệu ⇒ nhường
                const int tries = warmTimer->property("tries").toInt() + 1;
                warmTimer->setProperty("tries", tries);
                if (tries >= 20) { warmTimer->stop(); qDebug() << "[print] warmUp BO (ban may)"; }
                return;
            }
            warmTimer->stop();
            qDebug() << "[print] warmUp bat dau (khong co tai lieu mo)";
            (void)PrintDialog::warmUp();
        });
        warmTimer->start();
    }

    // Settle timer: defers full-quality render until 400ms after last page change.
    // During fast scrolling, no renders start — avoids mutex contention.
    // When the user stops on a page, the timer fires and starts the render.
    // Caps total deferral at ~600ms so continuous scrolling doesn't starve rendering forever.
    m_settleTimer = new QTimer(this);
    m_settleTimer->setSingleShot(true);
    m_settleTimer->setInterval(400);
    connect(m_settleTimer, &QTimer::timeout, this, [this]() {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen()) return;
        qint64 elapsed = m_settleStartMs > 0 ? QDateTime::currentMSecsSinceEpoch() - m_settleStartMs : 0;
        if (elapsed > 600) {
            qDebug() << "[Main] settle FORCED after" << elapsed << "ms of continuous scrolling page=" << t->currentPage;
        } else {
            qDebug() << "[Main] settle timeout — starting render for page" << t->currentPage;
        }
        m_settleStartMs = 0;
        if (!m_fastMode)
            t->renderer->requestPage(t->currentPage, t->zoom);
        // Fast (lien tuc) tu ve trang -> khong co tin hieu "xong" de xoa dong Loading => khong hien Loading o day.
        // Vong 42: "Page n / N" la o permanent — khong ghép vao showMessage nua (truoc day
        // chu "Page 1 / 11" hien thoang 5,5 s roi mat, verifier vong 8 chua khang dinh).
        updateStatusPaper();
    });

    // Debounce OCR-status (SPEC_PERF_DESK_ABOUT phan 1.3): lat nhanh qua nhieu
    // trang chi land gia DINH mot lan o trang dung lai (250ms). Kiem that su
    // chay o QtConcurrent, khong block UI.
    m_ocrNotifyTimer = new QTimer(this);
    m_ocrNotifyTimer->setSingleShot(true);
    m_ocrNotifyTimer->setInterval(250);
    connect(m_ocrNotifyTimer, &QTimer::timeout, this, &MainWindow::onOcrNotifyTimeout);

    // Nav instant (SPEC_NAV_INSTANT_2026-08-16): placeholder len dau, việc nặng
    // (refreshAnnotVisuals + ensureForeignAnnotLayer) hoan 120ms dung chung. Moi
    // lan doi trang thi start() lai — lat nhanh chi lam viec nang cho trang dung.
    m_navDeferTimer = new QTimer(this);
    m_navDeferTimer->setSingleShot(true);
    m_navDeferTimer->setInterval(120);
    connect(m_navDeferTimer, &QTimer::timeout, this, &MainWindow::onNavDeferred);

    m_warmTimer = new QTimer(this);
    m_warmTimer->setSingleShot(true);
    m_warmTimer->setInterval(800);
    connect(m_warmTimer, &QTimer::timeout, this, [this]() {
        DocTab* t = currentTab();
        if (!t || !t->doc || !t->doc->isOpen() || !t->annotMgr) return;
        const int pg = t->currentPage;
        if (t->warmingPage == pg) return;
        if (t->vecBuilding.contains(pg)) { m_warmTimer->start(); return; }
        t->warmingPage = pg;
        auto* w = new QFutureWatcher<void>(this);
        connect(w, &QFutureWatcher<void>::finished, this, [this, w, t, pg, s = t->serial] {
            w->deleteLater();
            if (!tabAlive(t, s)) return;
            t->warmingPage = -1;
            if (t->currentPage != pg) return;
            QElapsedTimer _t; _t.start();
            refreshAnnotVisuals(t, pg);
            annotsForPage(t, pg);
            qDebug().noquote() << "[perf] markup WARM done page=" << pg << "ms=" << _t.elapsed();
        });
        FPDF_DOCUMENT d = t->doc ? t->doc->raw() : nullptr;
        // 🔴 0928 LƯỢT 22 (reviewer mục 2): token ĐĂNG KÝ LÚC SPAWN trên luồng UI,
        // RAII move vào lambda — markupWarm future KHÔNG lưu ở tab, trước đây
        // beginClose thấy 0 việc khi task còn xếp hàng ⇒ doc đóng, task chạy với
        // `d` đã free. Thân task chỉ chạm `d` (không đọc t->) ⇒ token là đủ.
        trdoc::Task task(d, "markupWarm");
        w->setFuture(QtConcurrent::run([d, pg, task = std::move(task)] {
            // Nap trang hien tai vao PageCache (luong nen) — markup overlay duoc am.
            // DE 30/12 (paste 3,4 s): dang sua ma trang chua co trong PageCache thi KHONG nap (FPDF_LoadPage
            // trang 833 nghin vat giu khoa PDFium 3-5 s, lam job dan/chep cho). Lan sau co cache thi chay binh thuong.
            if (backgroundLoadBlocked(pg) && !PageCache::tryAcquire(d, pg)) return;
            TimedPdfiumLock lk(__FILE__, __LINE__);
            if (d) {
                PageCache::acquire(d, pg);
                PageCache::PageBorrow _b(d, pg);   // R1: cap doi acquire()
            }
        }));
    });

    // SPEC_PAGECACHE_CORE muc 4: khi trang on dinh 300 ms → prefetch trang lien ke
    // (trang truoc + sau). User lat di noi khac thi timer duoc start lai (huy prefetch cu).
    m_preloadTimer = new QTimer(this);
    m_preloadTimer->setSingleShot(true);
    m_preloadTimer->setInterval(300);
    connect(m_preloadTimer, &QTimer::timeout, this, [this]() {
        DocTab* t = currentTab();
        if (!t || !t->doc || !t->doc->isOpen()) return;
        const int pg = (m_fastMode && m_continuousView)
                           ? m_continuousView->currentPage() : t->currentPage;
        if (t->currentPage != pg) return;   // da lat di noi khac
        FPDF_DOCUMENT d = t->doc->raw();
        const int total = t->doc->pageCount();
        if (pg >= 0 && pg < total) PageCache::prefetch(d, pg, "MainWindow:1622");
    });

    connect(qApp, &QApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState st) {
        if (st != Qt::ApplicationActive) hideNotePopup();
    });

    // Probe-only (SPEC_OCR_TAB muc NGHIEM THU 4): TORREADER_PROBE_TOOL=10 bat
    // nut Select tren toolbar SAU khi mo file de log "[tool] set id=10 view=gpu|
    // continuous" — chung minh CA HAI view deu nhan cong cu. Binh thuong khong
    // dat bien nay nen khong anh huong gi.
    // TORREADER_PROBE_TOOL=seq (SPEC_FIX_PICK_TOOL muc NGHIEM THU 3): chay 3
    // kich ban chon cong cu de nghiem thu trang thai nut: Select toolbar
    // (id 10) → Pick luoi (id 0) → Rect (id 4). Khong dung chuot that — goi
    // dung luong dien tu khi bam nut, nen log "[tool] state" la bang chung.
    if (qEnvironmentVariableIsSet("TORREADER_PROBE_TOOL")) {
        const QString pt = QString::fromLocal8Bit(qgetenv("TORREADER_PROBE_TOOL"));
        QTimer::singleShot(3000, this, [this, pt] {
            qInfo().noquote() << "[toolprobe] tabs=" << m_openDocs.size()
                              << "cur=" << (m_docTabs ? m_docTabs->currentIndex() : -1);
            if (pt == QLatin1String("10")) {
                if (m_selectTextAct) m_selectTextAct->setChecked(true);
            } else if (pt == QLatin1String("seq") && m_thumbPanel) {
                if (m_selectTextAct) m_selectTextAct->setChecked(true);
                QTimer::singleShot(500, this, [this]{ m_thumbPanel->activateToolFromGrid(0); });
                QTimer::singleShot(1000, this, [this]{ m_thumbPanel->activateToolFromGrid(4); });
            }
        });
    }
    cleanupOrphanTorcache();
    {
        trstartup::Scope timing("window-spool-watcher");
        initSpoolWatcher();
    }
#ifndef TORREADER_NO_PDFIUM
    {
        trstartup::Scope timing("window-edit-install");
        setupContentEditing();
    }
#endif
}
// DE 20/12 16h58: MOT tien trinh tile-server cho tep dang mo, dung chung cho luoi 3 muc DPI va o vung nhin
// (requestUrgent). Doi tep/tab ⇒ tien trinh moi. Het hang doi ⇒ tien trinh thoat (khong giu tep mo tren dia).
tr::core::PyramidTileClient* MainWindow::tileClientFor(DocTab* tab, quint64 serial, const QString& pdf, const QString& md5)
{
    // DE 21/12 (muc 1): tile-server dang dung cho tep ⇒ renderer biet md5 (thumbnail trang nang ve tu o 72 dpi).
    if (tab && tab->renderer && tab->renderer->pyramidMd5() != md5) tab->renderer->setPyramidMd5(md5);
    if (m_tileCli && m_tileCliPdf == pdf && m_tileCliSerial == serial && !m_tileCli->isFailed())
        return m_tileCli;
    if (m_tileCli) m_tileCli->deleteLater();
    const QString exe = QCoreApplication::applicationFilePath();
    auto* cli = new tr::core::PyramidTileClient(exe, pdf, tr::core::pyramidCacheRoot(), md5, nullptr);
    m_tileCli = cli;
    m_tileCliPdf = pdf;
    m_tileCliSerial = serial;
    connect(cli, &tr::core::PyramidTileClient::objectCounted, cli, [this, tab, serial](int p, int n) {
        if (tabAlive(tab, serial) && tab->renderer) tab->renderer->notePageObjectCount(p, n);
    });
    // DE 21/12 (muc 1): kich thuoc trang tu tien trinh tile-server ⇒ thumbnail trang nang dung luoi 72 dpi.
    connect(cli, &tr::core::PyramidTileClient::pageSized, cli, [this, cli, tab, serial](int p, double w, double h) {
        if (!tabAlive(tab, serial) || !tab->renderer) return;
        tab->renderer->setPageSizePts(p, QSizeF(w, h));
        // DE 21/12 (muc 1, nap am): trang DANG XEM dung luoi 72 dpi cua ca trang ngay khi biet kich thuoc,
        // de lan zoom dau co anh tho tu tile-server thay vi cho o 288 dpi.
        if (p == tab->currentPage && w > 0 && h > 0) {
            const tr::core::PyramidGrid g = tr::core::pyramidGrid(QSize(qRound(w), qRound(h)));
            if (g.cols > 0 && g.rows > 0) cli->request(p, 72, 0, 0, g.cols - 1, g.rows - 1);
        }
    });
    connect(cli, &tr::core::PyramidTileClient::tilesReady, cli, [this, cli](int page, int, bool urgent) {
        if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[regiondiag] tilesReady page=" << page << "urgent=" << urgent << "pending=" << cli->pending();
        // DE 20/12 16h58: o vung nhin vua co ⇒ hen lai duong net ngay. Dai luoi (khong uu tien) chi hen lai
        // khi het hang doi, tranh vai chuc lan ve lai net trong luc zoom.
        if (urgent || cli->pending() == 0)
            if (m_continuousView) m_continuousView->onPyramidTilesReady(page);
        // DE 21/12 04h45: hang doi TRONG giua hai o (3 tien trinh, moi o xong la tra ve) khong duoc huy tien
        // trinh: moi lan huy lai nap trang nang (3–5 s moi lane). Chi huy khi van rong sau 3 s.
        if (cli->pending() == 0) {
            QTimer::singleShot(3000, cli, [this, cli]() {
                if (cli->pending() != 0 || m_tileCli != cli) return;
                m_tileCli = nullptr;
                cli->deleteLater();
            });
        }
    });
    connect(cli, &tr::core::PyramidTileClient::failed, cli, [this, cli, tab, serial](const QString& why) {
        qWarning().noquote() << "[tilesrv] tat xin o, ve duong cu:" << why;
        if (m_tileCli == cli) m_tileCli = nullptr;
        if (tabAlive(tab, serial) && tab->renderer) {
            tab->renderer->setPyramidMd5(QString());   // DE 21/12: ve duong cu
            tab->renderer->setPyramidPending(false);
        }

        if (m_continuousView) m_continuousView->setTileServerAvailable(false);   // tu ve lai duong cu
        cli->deleteLater();
    });
    // DE 21/12 (muc 1): warm xong. Trang nhe (khong nang) khong co o nao xin ⇒ tien trinh thoat sau 3 s.
    // Trang nang: heavyPageDetected xin o ngay, tilesReady se don tien trinh khi het hang doi.
    connect(cli, &tr::core::PyramidTileClient::warmDone, cli, [this, cli, tab, serial](int page) {
        if (tabAlive(tab, serial) && tab->renderer && tr::core::isHeavyPage(tab->renderer->pageObjectCount(page))) return;
        QTimer::singleShot(3000, cli, [this, cli]() {
            if (cli->pending() != 0 || m_tileCli != cli) return;
            m_tileCli = nullptr;
            cli->deleteLater();
        });
    });
    return cli;
}

void MainWindow::warmPyramidAtOpen(DocTab* tab)
{
    if (!tab || !tab->doc || !tab->doc->isOpen()) return;
    const QString pdf = tab->doc->filePath();
    const int n = tab->doc->pageCount();
    if (pdf.isEmpty() || n <= 0) {   // DE 21/12 (sua): khong co gi de nap ⇒ khong duoc de co pending treo
        if (tab->renderer) tab->renderer->setPyramidPending(false);
        return;
    }
    const int cur = qBound(0, tab->currentPage, n - 1);
    QList<int> pages{cur};
    if (cur + 1 < n) pages.append(cur + 1);
    if (cur > 0) pages.append(cur - 1);
    const quint64 s = tab->serial;
    // DE 21/12 05h50 (muc 1): tu luc nay den khi md5 xong, thumbnail cho doi (o xam), khong mo trang trong UI.
    if (tab->renderer) tab->renderer->setPyramidPending(true);
    // md5 tep ⇒ luong nen; tien trinh tile-server nap trang (CNT) roi bao UI; UI khong cho.
    // DE 29/12 E12 (audit): việc nền không được chạm `this` sau khi cửa sổ đã huỷ.
    auto alive = m_uiAlive;
    QtConcurrent::run([this, pdf, pages, tab, s, alive]() {
        const QString md5 = tr::core::pyramidFileMd5(pdf);
        if (!alive->load(std::memory_order_acquire)) return;
        QMetaObject::invokeMethod(this, [this, pdf, pages, md5, tab, s]() {
            if (!tabAlive(tab, s)) return;
            if (md5.isEmpty()) {   // khong co md5 ⇒ khong co tile-server: thumbnail ve duong cu
                if (tab->renderer) tab->renderer->setPyramidPending(false);
                return;
            }
            auto* cli = tileClientFor(tab, s, pdf, md5);
            if (tab->renderer) {   // DE 21/12: thumbnail trang nang dung o tile-server
                tab->renderer->setPyramidMd5(md5);
                tab->renderer->setPyramidPending(false);
            }
            // DE 21/12 (muc 1, cold zoom): warmPage chen LEN DAU hang doi ⇒ goi nguoc de trang dang xem
            // (pages[0]) nam dau hang, truoc hai trang ke. Goi xuoi cu ⇒ trang dang xem nap sau 2 trang ke.
            for (int i = pages.size() - 1; i >= 0; --i) cli->warmPage(pages.at(i));
        }, Qt::QueuedConnection);
    });

}

// DE 22/12 (textsel-probe): hop chu that (PDF pt, goc Y-up) cua trang, toi da maxCount hop, tu PageCache.
QVector<QRectF> MainWindow::probeCharBoxesPdf(int page, int maxCount) const
{
    QVector<QRectF> out;
    DocTab* t = const_cast<MainWindow*>(this)->currentTab();
    if (!t || !t->doc || page < 0 || maxCount <= 0) return out;
    FPDF_DOCUMENT d = t->doc->raw();
    if (!d) return out;
    // DE 22/12 (muc 2): luong UI khong cho s_pdfiumMutex — khong lay duoc ⇒ tra rong (probe, khong phai duong ve).
    TryPdfiumLock lk(__FILE__, __LINE__, page);
    if (!lk.held()) return out;
    FPDF_TEXTPAGE tp = PageCache::textPage(d, page);
    if (!tp) return out;
    const int n = FPDFText_CountChars(tp);
    for (int i = 0; i < n && out.size() < maxCount; ++i) {
        double l = 0, r = 0, b = 0, tt = 0;
        if (!FPDFText_GetCharBox(tp, i, &l, &r, &b, &tt)) continue;
        if (r - l <= 0 || tt - b <= 0) continue;   // bo ky tu khong co hinh (khoang trang)
        out.append(QRectF(l, b, r - l, tt - b));
    }
    return out;
}

void MainWindow::cleanupOrphanTorcache() {
    // Startup cleanup: remove leftover .torcache files from temp directory
    QDir tempDir = QDir::temp();
    QStringList filters;
    filters << "*.torcache";
    tempDir.setNameFilters(filters);
    QFileInfoList fileInfoList = tempDir.entryInfoList(QDir::Files);

    qint64 totalSize = 0;
    int count = 0;
    for (const QFileInfo& fi : fileInfoList) {
        const QString filePath = fi.absoluteFilePath();
        const qint64 fileSize = fi.size();
        // 0927 M1: KHONG xoa thang nua. File .torcache con QLockFile banh sat
        // (`<cache>.lock`, giu suot phien) ⇒ chi xoa khi `tryLock(0)` THANH CONG,
        // tuc la khong con instance nao chu. Khong co khoa nay: instance 2 khoi
        // dong se xoa dem dang chay cua instance 1 (Linux unlink LUON thanh cong
        // nen khong the trong vao he dieu hanh).
        QString err;
        const auto r = TileCacheRegistry::removeIfUnlocked(filePath, &err);
        const bool removed = (r == TileCacheRegistry::RemoveResult::Removed
                           || r == TileCacheRegistry::RemoveResult::NotFound);
        const QString why = (r == TileCacheRegistry::RemoveResult::Locked) ? QStringLiteral("lockInstanceKhac")
                          : (r == TileCacheRegistry::RemoveResult::NotFound) ? QStringLiteral("khongCon")
                                                                             : err;
        // 0927: log ca THAT BAI (truoc day bo qua im lang — do do la lý do file
        // .torcache con sot ma khong ai thay). File con lai se duoc don o lan sau.
        qDebug().noquote() << QString("[torcache] XOA ok=%1 %2 ly do=moCoi loi=%3")
                                 .arg(removed ? 1 : 0).arg(filePath).arg(why);
        if (removed) { totalSize += fileSize; count++; }
    }
    if (count > 0) {
        double totalSizeMB = static_cast<double>(totalSize) / (1024 * 1024);
        qDebug().noquote() << QString("[torcache] Startup cleanup: removed %1 files (%2 MB)").arg(count).arg(totalSizeMB, 0, 'f', 2);
    }

    // 0927 LƯỢT 6: don `.torvec` / `.torvec.tmp` mồ côi. App chết giữa chừng
    // (crash, kill) thì vong doi trong phiên bi cat ⇒ file con lai %TEMP%. CHI
    // don khi `.lock` cua `.torcache` cung key khong con instance sống giữ
    // (removeIfUnlocked tra Locked = con nguoi dung). Cac ban ghi tam cua task
    // chua xong cua app vua chet cung di (`.torvec.tmp`).
    const QStringList vecNames = tempDir.entryList(
        QStringList() << "*.torvec" << "*.torvec.tmp", QDir::Files);
    QSet<QString> doneKeys;
    for (const QString& name : vecNames) {
        const QString key = VectorCache::keyFromVecFileName(name);
        if (key.isEmpty() || doneKeys.contains(key)) continue;
        doneKeys.insert(key);
        // `.torcache` cua cung key — neu no con bi instance khac giu thi CHUA
        // duoc don .torvec (tai lieu do dang chay).
        QString err;
        const auto r = TileCacheRegistry::removeIfUnlocked(tempDir.filePath(key + ".torcache"), &err);
        if (r == TileCacheRegistry::RemoveResult::Locked) {
            qDebug().noquote() << QString("[torvec] XOA ok=0 %1 ly do=moCoi loi=lockInstanceKhac")
                                     .arg(tempDir.filePath(key + "_p*.torvec"));
            continue;
        }
        VectorCache::purgeKey(key, "moCoi");
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// 0927 LƯỢT 8 — ĐƯỜNG THOÁT DUY NHẤT CHO MỘT TAB
//
// Ba đường trước đây tự chế thứ tự riêng và lệch nhau (thoát app / đóng tab /
// lưu-rồi-nạp-lại) ⇒ đó là lý do "bản GỐC không crash, bản có sửa thì crash":
//   • ~MainWindow KHÔNG gọi cancelPending()  → task render chạy tiếp 14 s TRONG khi
//     luồng UI đã bắt đầu phá tài liệu. crash8_quaivat.log: no.000032 FORGET-DOC lúc
//     00:24:11.028 rồi no.000035 RENDER-CLOSE + no.000036 PAGE-CLOSE (tid=1ef8) lúc
//     00:24:11.716 — chết trong FPDF_ClosePage của task nền, không có PAGE-CLOSE-XONG.
//   • ~MainWindow KHÔNG đóng `heavyPrivPage` (FPDF_LoadPage thô ở :2448, chỉ
//     closeHeavyPriv() đóng, mà hàm đó không có caller nào ở đường thoát).
//   • ~MainWindow KHÔNG xoá `t->view` (con của m_docTabs) và `m_continuousView` —
//     chúng bị Qt huỷ SAU ~MainWindow, tức SAU khi ~PdfDocument đã FPDF_CloseDocument
//     + unmap. ~ContinuousView lại còn `m_vecPool.waitForDone()` vô hạn (ContinuousView.cpp:317).
//
// THỨ TỰ (đúng thứ tự này, đổi là hỏng):
//   ① ngắt watcher + dừng worker .torcache
//   ② dừng + CHỜ quét annot (stopScan làm hết trong ~1 trang)
//   ③ huỷ lớp bu ngoài / vùng nặng  (đã có sẵn, chờ future)
//   ④ 🔴 HUỶ RENDER + CHỜ pool CÓ HẠN  ← bản sửa hồi quy quaivat
//   ⑤ đóng handle riêng của tab: heavyPrivPage, TextSelection
// (sau đó: `delete t` ⇒ ~ThumbnailRenderPool → ~AnnotationManager → ~PdfRenderer
//  (đóng 12 doc pool) → ~PdfDocument (đóng trang PageCache, FPDF_CloseDocument, unmap);
//  hoặc với `loadTabFile` thì `setDocument()` mở lại pool trên tài liệu mới)
//
// KHÔNG đụng `m_openDocs` ở đây — tab còn sống sau khi gọi (đường lưu-rồi-nạp-lại).
// Hai đường xoá tab (đóng tab, thoát app) tự gỡ khỏi `m_openDocs`.
// ═══════════════════════════════════════════════════════════════════════════════
void MainWindow::shutdownTab(DocTab* t, const char* why, int renderWaitMs, bool pdfiumTailOnUi, bool waitBgOnUi) {
    if (!t) return;
    disconnect(t->pageReadyConn);
    disconnect(t->scrollConn);
    // 🔴🔴 0928 LƯỢT 14 — BƯỚC 0: TĂNG THẾ HỆ HUỶ TRƯỚC KHI CHỜ BẤT CỨ THỨ GÌ.
    // Đây là đường CHUNG cho thoát app (why="thoatApp"), đóng tab ("dongTab") và
    // nạp lại ("naiLai") — cả ba đều đi qua đây.
    //   (a) `t->vecGen` tăng ⇒ các `VectorLayer::build` của tab dừng ở ranh giới
    //       lát kế tiếp (≤ 40 ms, xem kVecSliceMs trong VectorLayer.cpp).
    //   (b) `trdoc::cancelAll` bật cờ chung ⇒ MỌI task nền còn lại (có/không vết
    //       huỷ riêng) cũng biết là tài liệu sắp đóng.
    // Trước đây bước này KHÔNG có: mọi task nền cứ chạy tiếp tới khi
    // `FPDF_CloseDocument` xoá sạch vùng nhớ dưới chân nó ⇒ 4/4 minidump LƯỢT 13
    // chết ở `VectorLayer::build` trên luồng QtConcurrent.
    // 🔴 0928 LƯỢT 26 (VIỆC 2, DO): [dongtab] in thoi gian MOI pha BLOCK tren UI —
    // r25 freeze step-A/I KHONG phai waitIdle (0 lan WAIT-POOL-HO); thu phạm là pha
    // nao thi do sang closeJob nen, khong doan. 1 dong/pha, chi no khi dong tab.
    QElapsedTimer _swT; _swT.start(); qint64 _swPrev = 0;
    auto _phase = [why, &_swT, &_swPrev](const char* mark) {
        const qint64 el = _swT.elapsed();
        qDebug().noquote() << "[dongtab]" << why << mark << "ms=" << (el - _swPrev);
        _swPrev = el;
    };
    t->vecGen->fetch_add(1, std::memory_order_acq_rel);
    // DE 29/12 E12 (a): bật cờ "đang đóng" của TAB trước mọi việc chờ bên dưới.
    t->closing->store(true, std::memory_order_release);
    if (t->doc) trdoc::cancelAll(t->doc->raw());
    // TileView (L2): luong ve con giu raw cua tai lieu — huy TRUOC FPDF_CloseDocument.
    // Chi co hieu luc khi view dang gan dung renderer cua tab nay; khong giu s_pdfiumMutex o day.
    if (m_continuousView && t->doc) m_continuousView->releaseTileView(t->doc->raw());
    // Stop render submissions before waiting for thumbnail workers, which share
    // the PDFium lock with rendering. Otherwise queued renders delay shutdown.
    if (t->renderer) t->renderer->cancelPending();
    // TR-AG11 — bộ đệm lớp chữ của tài liệu này không dùng lại được nữa; xoá ngay
    // để tài liệu 23 trang không giữ vài chục MB vô ích sau khi đóng tab.
    // UX_THAT (dong tab 214-543 ms): dongTab (waitBgOnUi=false) chi XIN worker thumbnail dung; closeJob nen
    // cho ho thoat (waitStopped) roi finished-handler goi stopThumbPool (tuc thi). Quit/reload van chan nhu cu.
    if (waitBgOnUi) stopThumbPool(t);   // 0903: worker ghi nền .torcache phai het truoc khi UI cham PDFium
    else if (t->thumbPool) t->thumbPool->requestStop();
    PdfLinks::clearCache();
    _phase("huy+stopThumb");

    if (t->annotMgr) t->annotMgr->stopScan();
    PdfCloseTrace::note("WAIT-ANNOT",
        QStringLiteral("tab=%1 stopScan xong — cho annotScan/annotVisuals/annotPage ve het")
            .arg(why));
    // LƯỢT 37 (mục C): annotVisualsFuture = loadPageVisuals trang QUÁI VẬT, giữ khoá
    // pdfium ~1,7 s (FPDF_LoadPage 2,18M object). Ba future NÀY cũng nằm trong bgWaits ⇒
    // đường đóng tab (waitBgOnUi=false) KHÔNG chờ trên UI; closeJob chờ ở nền. quit/reload
    // vẫn chờ (đúng thứ tự cũ).
    if (waitBgOnUi) {
        if (t->annotScanFuture.isValid())    t->annotScanFuture.waitForFinished();
        if (t->annotVisualsFuture.isValid()) t->annotVisualsFuture.waitForFinished();
        if (t->annotPageFuture.isValid())    t->annotPageFuture.waitForFinished();
    }
    _phase("cho-annot");
    // 🔴🔴 0928 LƯỢT 22 (reviewer mục 3): các SLOT future (annotVisualsFuture,
    // annotPageFuture, fgnFuture, fgnRegionFuture, heavyRegionFuture) bị ghi đè
    // theo trang — waitForFinished ở trên chỉ chờ CÁI CUỐI. bgSync là DANH SÁCH:
    // MỌI QtConcurrent::run của tab (fgn/visuals/page/scan/region/heavy/translate)
    // đã addFuture — chờ HẾT rồi mới tới `delete t`.
    // KHÔNG gom vec build/OCR vào bgSync: chúng không đọc t-> (token + shared_ptr
    // vecGen che), chờ build CAD 14 s / OCR phút trên UI là đứng hình.
    // THỨ TỰ: HỦY TRƯỚC — CHỜ SAU. ForeignAnnotLayer::build chỉ kiểm m_cancel TRƯỚC
    // khi lấy khoá (không cắt giữa được, CAD 14 s) ⇒ phải gọi cancel của
    // cancelForeignAnnotTasks NGAY Ở ĐÂY, nếu không bgSync.waitForFinished chờ
    // nguyên trang quái vật thay vì cắt lát (heavyRegion) — đứng hình UI.
    if (t->fgnPending) t->fgnPending->cancel();
    if (t->fgnLayer) t->fgnLayer->cancel();
    if (t->heavyRegionCancel) t->heavyRegionCancel->storeRelease(1);
    // LƯỢT 37 (mục C): ĐÓNG TAB không chờ HẾT danh sách future trên UI nữa — đo r37
    // [BLOCK] probeCloseTab=2191ms, trong đó cho-bgsync=1684ms (loadPageVisuals trang
    // QUÁI VẬT 2,18M object giữ khoá pdfium đang FPDF_LoadPage). Các task này CHỈ đọc
    // doc/annotMgr (sống tới `delete t`), KHÔNG đụng t->view (đã xoá trên UI trước đó),
    // và lambda watcher đã chốt m_openDocs.contains(tab). ⇒ caller (onTabClose) dời
    // đúng vòng chờ này xuống closeJob NỀN, trước shutdownHeavy + doc->close. quit/reload
    // vẫn chờ trên UI (waitBgOnUi=true).
    if (waitBgOnUi) {
        for (auto& w : t->bgWaits) w.wait();   // 🔴 L22: chờ HẾT danh sách future của tab
    }
    _phase("cho-bgsync");
    PdfCloseTrace::note("WAIT-BGSYNC", QStringLiteral("tab=%1 — het danh sach future nen").arg(why));
    PdfCloseTrace::note("WAIT-ANNOT-DONE", QStringLiteral("tab=%1 — moi dung t->doc").arg(why));

    cancelForeignAnnotTasks(t);   // lop bu dang build + buildRegion trang nang, cho xong het
    _phase("cho-fgn");

    // ④ 🔴 ĐÚNG THỨ TỰ: HUỶ TRƯỚC, CHỜ SAU. Task render kiểm tra generation ở đầu
    // mỗi slice (~50 ms) nên cancelPending() cắt được cả trang CAD 14 s. Trước đây
    // ~MainWindow bỏ qua bước này: bump generation chỉ xảy ra trong ~PdfRenderer, tức
    // SAU ~AnnotationManager đã đóng trang của doc chính.
    if (t->renderer) {
        t->renderer->cancelPending();
        // TR-AG2 (CHI DO, khong doi hanh vi): tach "huy + quet hang doi" (cancelPending)
        // khoi "cho pool" (waitIdle). Truoc day ca hai nam chung mot pha "cho-render"
        // nen khong biet 34,9 s cua owner roi vao ve nao. 1 dong log/pha, chi khi dong tab.
        _phase("huy-render");
        // 🔴 0928 LƯỢT 26 (VIỆC 2): đóng tab ("dongTab") chỉ chờ 300 ms trên UI.
        // ĐO r25: freeze 3549ms step-A lap2 KHÔNG phải waitIdle (0 lần WAIT-POOL-HO
        // trong cả 2 run) — mà là UI chặn xin s_pdfiumMutex tại AnnotationManager
        // :1175 (2615ms) + :1569 (665ms) và fallback PdfRenderer.cpp:1300. Trần ở
        // đây vẫn hạ xuống 300 để UI không BAO GIỜ chờ render quá mức đó (chỉ thị
        // L26). Chờ còn lại ĐÃ CÓ dưới nền: closeJob `delete t` → ~PdfRenderer::
        // waitIdle(kPoolWaitMs) + PdfDocument::close → beginClose theo token; quá
        // trần UI thì task chạy nốt rồi tự trả handle/page — lưới an toàn không đổi.
        t->renderer->waitIdle(renderWaitMs);
    }
    _phase("cho-render");

    // ⑤ heavyPrivPage: FPDF_LoadPage thô ngoài PageCache, chỉ closeHeavyPriv() đóng,
    // mà hàm đó chưa bao giờ được gọi ở đường thoát ⇒ rò handle trang đang mở tới
    // lúc FPDF_CloseDocument. Cần cancelForeignAnnotTasks() xong trước (nó chờ
    // heavyRegionFuture — tác vụ duy nhất đọc handle này).
    // 🔴 0928 LƯỢT 26 (VIỆC 2): đường "dongTab" (pdfiumTailOnUi=false) dời hai lệnh
    // này xuống closeJob nền — đo r26: pha này chặn UI tới 576 ms chờ s_pdfiumMutex
    // sau lát vẽ nền. cancelForeignAnnotTasks đã chạy xong TRÊN UI trước khi closeJob
    // được xếp hàng ⇒ thứ tự "huỷ-trước-chờ-sau, đóng-trước ~PdfDocument" giữ nguyên.
    if (pdfiumTailOnUi) {
        closeHeavyPriv(t);
        if (t->doc) TextSelection::closeDocument(t->doc->raw());
    }
    _phase("dong-heavy+text");
}

MainWindow::~MainWindow() {
    // DE 29/12 E12 (c): hạ cờ TRƯỚC: mọi lời gọi về nền còn tới sau này bỏ qua, không chạm `this`.
    if (m_uiAlive) m_uiAlive->store(false, std::memory_order_release);
    PageCache::setOffloadHook(nullptr);   // DE 22/12: hook giu this — go truoc khi huy
    PrintDialog::waitForWarmUp();
    // DE 29/12 E12 (b): chờ HẾT các closeJob nền của tab đã đóng (kể cả fgnCount còn đang
    // đếm trong bgWaits của chúng) trước khi huỷ MainWindow. Cờ huỷ đã bật ở shutdownTab.
    for (auto& f : m_closeJobFutures)
        if (f.isValid()) f.waitForFinished();
    m_closeJobFutures.clear();
    // Cancel Edit UI; its independent worker owns its PDFium library reference.
    delete findChild<QObject*>(QStringLiteral("contentEditController"), Qt::FindDirectChildrenOnly);
    // 0927 LƯỢT 8: thứ tự teardown DUY NHẤT — xem shutdownTab() để đọc lý do.
    // ⓪ `m_continuousView` là con của centralWidget: ~ContinuousView có
    //    `m_vecPool.waitForDone()` VÔ HẠN và các task đó đọc FPDF_DOCUMENT qua
    //    `m_doc`. Để Qt tự huỷ nó thì nó chết SAU ~PdfDocument (đã CloseDocument +
    //    unmap). Xoá ở đây = nó chết khi mọi tài liệu còn sống.
    delete m_continuousView;
    m_continuousView = nullptr;

    const auto docs = m_openDocs;
    for (auto* t : docs) {
        if (!t) continue;
        shutdownTab(t, "thoatApp");
        m_openDocs.removeAll(t);  // watcher con treo se thay "tab da chet" va bo qua
        delete t->view;    // con của m_docTabs — xoá ở đây để nó chết TRƯỚC tài liệu
        t->view = nullptr;
        // 0927 LƯỢT 6: bản nháp `.tortmp` trong %TEMP% (mở ở `onTabClose` khi
        // user đóng tab, KHÔNG có ở đường thoát app) ⇒ app tắt cửa sổ là để
        // lại file PDF trong %TEMP%. `delete t` đã đóng ~PdfDocument nên handle
        // trên file đã nhả ⇒ xoá được (trên Windows xoá file còn handle là
        // ERROR_SHARING_VIOLATION). Đúng luật app: user trả lời "không lưu" ở
        // hộp thoát = bỏ bản nháp, y như `onTabClose` vốn vậy.
         // 🔴 0928 LƯỢT 21: thoát app lúc open() còn chạy ⇒ cùng crash dump 32832.
         // Chờ ở đây là chính đáng (app đang tắt, future chỉ còn vài giây).
         if (t->openFuture.isValid()) t->openFuture.waitForFinished();
         const QString working = (t->doc->filePath() != t->originalPath) ? t->doc->filePath()
                                                                        : QString();
        delete t;
        if (!working.isEmpty() && !removeWorkingCopy(working))
            qWarning().noquote() << "[safety] ban nhap con lai:" << working;
    }
    m_openDocs.clear();
}

// ── Theme ────────────────────────────────────────────────────────────────────

void MainWindow::probeSetZoomSingle(double z) {
    if (auto* t = currentTab()) { t->zoom = z; if (t->view) t->view->setZoom(z); }
}

void MainWindow::probeSetZoom(double z) {
    if (m_continuousView) m_continuousView->setZoom(z);
}

void MainWindow::probeScrollToPdfPoint(int page0Based, double xPt, double yPt) {
    if (m_continuousView) m_continuousView->scrollToPageRect(page0Based, QRectF(xPt - 1.0, yPt - 1.0, 2.0, 2.0));
    QCoreApplication::processEvents();
}

// DE 29/12 (do v4): anh chup tra ve den (black=148282) khi framebuffer GL chua co noi dung.
// Kiem tra mau mau tren luoi thua; neu den thi thu duong chup ke tiep thay vi tra anh den.
static bool probeImageMostlyBlack(const QImage& im) {
    if (im.isNull()) return true;
    int dark = 0, total = 0;
    for (int y = 0; y < im.height(); y += qMax(1, im.height() / 16))
        for (int x = 0; x < im.width(); x += qMax(1, im.width() / 16)) {
            const QRgb c = im.pixel(x, y);
            if (qGray(c) < 8) ++dark;
            ++total;
        }
    return total > 0 && dark * 10 >= total * 9;
}

QImage MainWindow::probeGrabView() {
    // DE 29/12 (do v4 z200): sau lenh sua, cac o TileView cua revision moi chua duoc ve (drawn 0),
    // nen ghep trang khong co gi. Cho toi da 4 s de o rev moi co anh (chi dung trong probe).
    if (m_continuousView) {
        QElapsedTimer tw; tw.start();
        while (!m_continuousView->probeRevTilesReady() && tw.elapsed() < 4000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        qDebug().noquote() << "[probegrab] cho o rev moi ms=" << tw.elapsed()
                           << "co=" << m_continuousView->probeRevTilesReady();
    }
    QImage first = probeGrabViewRaw();
    // DE 29/12 (do v4 z200): framebuffer den khi chup ngay sau lenh sua/zoom, chua ve lai. Cho vong ve
    // (toi da 3 lan, moi lan ~300 ms xu ly su kien) roi chup lai truoc khi chon duong du phong.
    for (int tryN = 0; tryN < 3 && probeImageMostlyBlack(first); ++tryN) {
        if (m_continuousView) m_continuousView->viewport()->update();
        QElapsedTimer w; w.start();
        while (w.elapsed() < 300) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        first = probeGrabViewRaw();
        qDebug().noquote() << "[probegrab] thu lai lan" << (tryN + 1) << "den=" << probeImageMostlyBlack(first);
    }
    // DE 29/12 chan doan: ghi kich thuoc, do sang trung binh, co GL context hay khong.
    if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) {
        qint64 sum = 0; int n = 0;
        for (int y = 0; y < first.height(); y += qMax(1, first.height() / 8))
            for (int x = 0; x < first.width(); x += qMax(1, first.width() / 8)) { sum += qGray(first.pixel(x, y)); ++n; }
        const auto* gl = m_continuousView ? qobject_cast<QOpenGLWidget*>(m_continuousView->viewport()) : nullptr;
        qDebug().noquote() << "[probegrab-diag] size" << first.width() << "x" << first.height()
                           << "meanGray" << (n ? sum / n : -1)
                           << "fastMode" << m_fastMode << "glCtx" << (gl && gl->context() ? 1 : 0);
    }
    if (!probeImageMostlyBlack(first)) return first;
    qDebug().noquote() << "[probegrab] anh den, thu duong khac (ContinuousView::grab)";
    const QImage tiles = m_continuousView ? m_continuousView->grabPageFromTiles() : QImage();
    if (!tiles.isNull()) return tiles;
    if (m_continuousView) {
        const QImage cv = m_continuousView->grab().toImage();
        if (!probeImageMostlyBlack(cv)) return cv;
    }
    return first;
}

QImage MainWindow::probeGrabViewRaw() {
    if (m_fastMode && m_continuousView) {
        // Read the rendered framebuffer without repainting its empty paintGL path.
        auto* gl = qobject_cast<QOpenGLWidget*>(m_continuousView->viewport());
        // Khong co GL context (may ao/headless): roi xuong nhanh chup widget ben duoi thay vi tra anh rong.
        if (gl && gl->context()) {
            // grabFramebuffer() chay paintGL truoc khi doc, nen khong tra khung cu (repaint() roi doc
            // default FBO co the doc lai khung truoc khi ve xong - nghi nguyen nhan md5 trung nhau).
            const QImage fb = gl->grabFramebuffer();
            if (!fb.isNull()) return fb;
        }
    }
    if (auto* t = currentTab()) {
        if (auto* gl = qobject_cast<QOpenGLWidget*>(t->view)) {
            const QImage fb = gl->context() ? gl->grabFramebuffer() : QImage();
            if (!fb.isNull()) return fb;
        }
        if (t->view) { const QImage tv = t->view->grab().toImage(); if (!tv.isNull()) return tv; }
    }
    // Offscreen/headless: tab chua co view hien thi; chup truc tiep khung ContinuousView (chi doc).
    if (m_continuousView) {
        const QImage cv = m_continuousView->grab().toImage();
        if (!cv.isNull()) return cv;
    }
    return QImage();
}

QImage MainWindow::probeGrabGl() {
    if (m_continuousView) {
        if (auto* gl = qobject_cast<QOpenGLWidget*>(m_continuousView->viewport()))
            return gl->grabFramebuffer();
    }
    if (auto* t = currentTab()) {
        if (auto* gl = qobject_cast<QOpenGLWidget*>(t->view))
            return gl->grabFramebuffer();
    }
    // Dự phòng: QOpenGLWidget đầu tiên trong cửa sổ (vùng xem trang).
    if (auto* gl = findChild<QOpenGLWidget*>())
        return gl->grabFramebuffer();
    return QImage();
}

bool MainWindow::probeCreateNote(int page, double xPt, double yPt) {
    auto* tb = currentTab();
    if (!tb || !tb->annotMgr) return false;
    return tb->annotMgr->createPopupNote(page, QPointF(xPt, yPt), "probe note", "probe");
}

bool MainWindow::probeCreateText(int page, double xPt, double yPt, double wPt, double hPt) {
    auto* tb = currentTab();
    if (!tb || !tb->annotMgr) return false;
    return tb->annotMgr->createInlineNote(page, QRectF(xPt, yPt, wPt, hPt),
                                          "PROBE TEXT", "probe");
}


// T12 (DE 19/12 muc 5): probe-only. Di DUNG duong UI (textBoxRequested): queueNoteMarkup day muc AddNote
// vao undo stack. probeCreateText cu goi createInlineNote truc tiep ⇒ KHONG co muc undo.
bool MainWindow::probeCreateTextUndoable(int page, double xPt, double yPt, double wPt, double hPt, const QString& text) {
    auto* tb = currentTab();
    if (!tb || !tb->annotMgr || !tb->annotLayer) return false;
    const QRectF rectPdf(xPt, yPt, wPt, hPt);
    MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::AddNote; ue.page = page;
    ue.noteRect = rectPdf; ue.noteText = text; ue.noteAuthor = QStringLiteral("probe");
    ue.noteColor = m_annotStyle.strokeColor; ue.noteFontSize = m_annotStyle.fontSize;
    ue.noteWithBackground = false; ue.noteIsPopup = false;
    const QColor textColor = m_annotStyle.strokeColor;
    const float fontSize = m_annotStyle.fontSize;
    queueNoteMarkup(tb, page, [tb, page, rectPdf, text, textColor, fontSize] {
        return tb->annotMgr->tryCreateInlineNote(page, rectPdf, text, QStringLiteral("probe"),
                                                  false, textColor, fontSize);
    }, ue, true);
    return true;
}
void MainWindow::probeScrollToPage(int p) {
    if (m_continuousView) m_continuousView->scrollToPage(p, "probeScrollToPage");
}

// Probe-only (--owner3tab-probe LƯỢT 17): chi-doc, khong doi trang thai gi.
int MainWindow::probeTabCount() const {
    int n = 0;   // chi dem tab tai lieu (Home/Tools co dinh khong tinh)
    if (m_docTabs) for (int i = 0; i < m_docTabs->count(); ++i) if (probeDocTabIndex(n) == i) ++n;
    return n;
}
int MainWindow::probeDocTabIndex(int ord) const {
    if (!m_docTabs || ord < 0) return -1;
    for (int i = 0; i < m_docTabs->count(); ++i) {
        bool isDoc = false;
        for (const DocTab* d : m_openDocs) if (d->view == m_docTabs->widget(i)) { isDoc = true; break; }
        if (isDoc && ord-- == 0) return i;
    }
    return -1;
}
void MainWindow::probeCloseTab(int idx) {
    const int real = probeDocTabIndex(idx);
    if (real >= 0) onTabClose(real);
}
// LƯỢT 37 muc B: man chao la man chao khi ContinuousView BI AN (applyWelcomeVisibility).
bool MainWindow::probeContinuousVisible() const {
    return m_continuousView && m_continuousView->isVisible();
}
bool MainWindow::probePageHasImage(int p) const {
    // DE 26/12 05h08 (A): TileView bat ⇒ hasPageImage luon false; trang da ve bang o thi coi nhu co hinh (dong bo voi cac cho khac).
    return m_continuousView && (m_continuousView->hasPageImage(p) || m_continuousView->pageShownByTiles(p));
}
// 🔴 LƯỢT 31b (probe zoomsharp): scale THAT cua anh trang p trong ContinuousView.
double MainWindow::probePageImageScale(int p) const {
    return m_continuousView ? m_continuousView->pageImageScale(p) : -1.0;
}
// 🔴 LƯỢT 37 (bước O): bằng chứng "thu nhỏ nền đang bay" + "guard đã bỏ bao nhiêu bản cũ".
int MainWindow::probeContDownscaleInFlight() const {
    return m_continuousView ? m_continuousView->probeDownscaleInFlight() : 0;
}
qint64 MainWindow::probeContStaleDrops() const {
    return m_continuousView ? m_continuousView->probeStaleDrops() : 0;
}
// 🔴 LƯỢT 33a (bai do J/K/L): trang view Single cua tab dang THUC VE (m_pageIndex
// cua PdfGpuView — khong phai gia tri tab tu LUU), va tam viewport cua Continuous.
int MainWindow::probeTabShownPage(int idx) const {
    auto* t = m_openDocs.value(idx);
    return (t && t->view) ? t->view->currentPage() : -1;
}
bool MainWindow::probeContCenter(int* page, QPointF* c) const {
    return m_continuousView && m_continuousView->probeViewportCenter(page, c);
}
// 🔴 LƯỢT 33f (muc 5): offset cuon THAT cua Continuous — tab dang load dung o DINH
// thi scrollY()==0; khong dung "trang o tam viewport" (trang thap hon khung nhin
// thi tam roi trang ke tiep du view dung dinh — L f2 "page=2" ban 33e/f dau).
int MainWindow::probeContScrollY() const {
    return m_continuousView ? m_continuousView->scrollY() : -1;
}
// 🔴 LƯỢT 33e (muc 4): so dong comment THUC co trong panel (CHI-DOC).
int MainWindow::probePanelCommentRows() const {
    return m_thumbPanel ? m_thumbPanel->probeCommentRowCount() : -1;
}
// 🔴 LƯỢT 22b (reviewer mục 1): đếm chú thích bằng API THẬT — loadPage đọc thẳng
// tài liệu qua AnnotationManager, không đi qua các lambda scan có `tabAlive`. Đây
// là chuẩn để phân biệt "file không có annot" (0 hợp lệ) với "panel báo 0 dù file
// có annot" (thiếu `!` ⇒ FAIL).
int MainWindow::probeRealAnnotCount(int idx) {
    auto* t = m_openDocs.value(idx);
    if (!t || !t->annotMgr || !t->doc || !t->doc->isOpen()) return -1;
    int n = 0;
    for (int p = 0, e = t->doc->pageCount(); p < e; ++p)
        n += int(t->annotMgr->loadPage(p).size());
    return n;
}

QString MainWindow::probeZoomAnchor(int page, double zFrom, double zTo, double fx, double fy) {
    if (!m_continuousView) return QStringLiteral("ZOOMANCHOR_SKIP no continuous view\n");
    return m_continuousView->probeZoomAnchor(page, zFrom, zTo, fx, fy);
}

void MainWindow::applyTheme(bool dark) {
    applyThemeMode(dark ? BrandTheme::Mode::Dark : BrandTheme::Mode::Light);
}

namespace {
// UX gate 28/10: thao tac dong bo > 100 ms phai co chi bao. setOverrideCursor ap ngay (khong can vong lap su kien).
// Rotate View: Ctrl+Shift+Plus / Ctrl+Shift+Minus (ke ca phim "=" cung vi tri dau + va numpad). Tren ban phim My, Ctrl+Shift+=
// trung "Ctrl++"/"Ctrl+=" cua Zoom In => Qt bao "Ambiguous shortcut overload". Khong doi phim zoom: chiem phim o muc ShortcutOverride.
struct RotateKeyFilter : QObject {
    MainWindow* win = nullptr;
    static int dirOf(const QKeyEvent* k) {
        if ((k->modifiers() & ~Qt::KeypadModifier) != (Qt::ControlModifier | Qt::ShiftModifier)) return 0;
        switch (k->key()) {
            case Qt::Key_Plus: case Qt::Key_Equal: return +1;
            case Qt::Key_Minus: case Qt::Key_Underscore: return -1;
            default: return 0;
        }
    }
    bool eventFilter(QObject*, QEvent* e) override {
        if (e->type() != QEvent::ShortcutOverride && e->type() != QEvent::KeyPress) return false;
        auto* k = static_cast<QKeyEvent*>(e);
        const int d = dirOf(k);
        if (!d || QApplication::activeModalWidget() || QApplication::activeWindow() != win) return false;
        if (e->type() == QEvent::ShortcutOverride) { k->accept(); return false; }
        if (!k->isAutoRepeat()) win->rotateView(d);
        return true;
    }
};

struct BusyCursor { BusyCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); } ~BusyCursor() { QApplication::restoreOverrideCursor(); } };
}

// UX_THAT u7 (28/10): doi theme chia buoc; moi buoc la mot lan chay cua luong UI (Windows u7: 1 lan doi = 300-470 ms dung UI, 30 lan/10 phut).
// Buoc nang nhat la QSS toan app: Qt repolish de quy qua moi widget da polish (O(widget x do sau)); go QSS roi dat lai la 2 luot
// qua widget, moi luot 1 lan (Linux 117 ms -> 2 x 30 ms). Cac phan con lai tach tiep de moi buoc ngan; ve lai tat tu dau den cuoi.
void MainWindow::applyThemeMode(BrandTheme::Mode m, bool persist) {
    flushThemeSteps();   // dang doi theme chia buoc: cho xong roi moi doi tiep (probe, khoi dong)
    queueThemeSteps(m, persist);
    flushThemeSteps();
}

void MainWindow::applyThemeModeAsync(BrandTheme::Mode m) {
    if (m_themeRunning) { m_themePending = m; m_themeHasPending = true; return; }   // nguoi dung bam don: chi giu lan cuoi
    queueThemeSteps(m, true);
    runThemeStep();   // buoc dau (con tro cho, tat ve lai, bang mau, trang thai nut) chay ngay; cac buoc sau moi buoc mot vong lap
}

bool MainWindow::runOneThemeStep() {
    if (m_themeSteps.empty()) return false;
    auto step = std::move(m_themeSteps.front());
    m_themeSteps.pop_front();
    char phase[64];
    std::snprintf(phase, sizeof(phase), "window-theme-step-%d", m_themeStepNo);
    trstartup::Scope timing(phase);
    QElapsedTimer t; t.start();
    step();
    if (t.elapsed() > 40 || qEnvironmentVariableIsSet("TR_THEME_STEPS")) qInfo("[theme] buoc %d: %lld ms", m_themeStepNo, (long long)t.elapsed());
    ++m_themeStepNo;
    return true;
}

void MainWindow::runThemeStep() {
    if (runOneThemeStep() && !m_themeSteps.empty()) QTimer::singleShot(0, this, &MainWindow::runThemeStep);
}

void MainWindow::flushThemeSteps() {
    while (runOneThemeStep()) {}
}

void MainWindow::themeLazyPass(bool unpolish) {
    QElapsedTimer t; t.start();
    while (!m_themeTodo.empty() && t.elapsed() < 20) {
        const QPointer<QWidget> w = m_themeTodo.back();
        m_themeTodo.pop_back();
        if (!w) continue;
        if (unpolish) {
            w->style()->unpolish(w);
            w->setAttribute(Qt::WA_WState_Polished, false);   // Qt bo qua widget nay trong gỡ/đặt QSS toan app
        } else {
            QEvent pol(QEvent::Polish), chg(QEvent::StyleChange);   // dung nhu ensurePolished + vong StyleChange cua QApplication::setStyle
            QCoreApplication::sendEvent(w, &pol);
            QCoreApplication::sendEvent(w, &chg);
        }
    }
    if (!m_themeTodo.empty()) m_themeSteps.push_front([this, unpolish] { themeLazyPass(unpolish); });
}

void MainWindow::queueThemeSteps(BrandTheme::Mode m, bool persist) {
    m_themeStepNo = 0;
    m_themeSteps.clear();
    // 1) con tro cho + tat ve lai + bang mau + trang thai nut
    m_themeSteps.push_back([this, m] {
        m_themeRunning = true;
        m_themeTimer.start();
        QApplication::setOverrideCursor(Qt::WaitCursor);
        m_themeMuted.clear();
        for (auto* w : QApplication::topLevelWidgets()) if (w->updatesEnabled()) { w->setUpdatesEnabled(false); m_themeMuted << w; }
        BrandTheme::beginApply(m);   // che do + palette
        m_darkMode = (m != BrandTheme::Mode::Light);   // HC cung coi la "toi"
        if (m_darkAct) { QSignalBlocker b(m_darkAct); m_darkAct->setChecked(m == BrandTheme::Mode::Dark); }
        if (m_hcAct) { QSignalBlocker b(m_hcAct); m_hcAct->setChecked(m == BrandTheme::Mode::HighContrast); }
        if (m_lightAct) { QSignalBlocker b(m_lightAct); m_lightAct->setChecked(m == BrandTheme::Mode::Light); }
    });
    // Widget DANG AN (~80% so widget: tab/panel khong thay, thanh cuon, the Tools...) tach khoi vong lap setStyle cua Qt:
    // gỡ QSS (truoc khi tha) va dat lai (sau khi cai) rieng, moi buoc <= ~20 ms. Qt chi gỡ/dat cho widget co WA_WState_Polished.
    m_themeSteps.push_back([this] {
        m_themeLazy.clear();
        for (QWidget* w : QApplication::allWidgets())
            if (!w->isWindow() && !w->isVisible() && w->testAttribute(Qt::WA_WState_Polished)) m_themeLazy.emplace_back(w);
        m_themeTodo = m_themeLazy;
        themeLazyPass(true);
    });
    m_themeSteps.push_back([] { BrandTheme::releaseSheet(); });
    m_themeSteps.push_back([m] { BrandTheme::installSheet(m); });
    m_themeSteps.push_back([this] { m_themeTodo = m_themeLazy; themeLazyPass(false); });
    // 2) nhan, icon, o zoom
    m_themeSteps.push_back([this] {
        const ThemeTokens& t = BrandTheme::tokens();
        if (m_commentHintLabel)
            m_commentHintLabel->setStyleSheet(QStringLiteral("background:transparent; color:%1; font-size:12px; padding-right:8px;")
                .arg(BrandTheme::qssColor(t.fgDim)));   // vong 42: bo mono
        // Vong 16 (Z4): icon FindBar (chevron-up/down, x) to lai theo mode moi —
        // khong thi ✕ den-tren-den o Toi/HC (verifier vong 15 muc 8c).
        if (m_findBar) m_findBar->refreshIcons();
        // DB-GD v7 (HC1/Toi): nut Close thanh Comment tao luc khoi dong voi icon mau theme cu → to lai theo mode.
        if (m_commentBar)
            if (auto* cb = m_commentBar->findChild<QToolButton*>(QStringLiteral("commentClose")))
                cb->setIcon(BrandTheme::icon(QStringLiteral("x")));
        // Vong 16 (Z4, viec 4): tab Home phai co icon THAY THEO theme (icon to mau luc tao; doi Toi/HC thi icon cu mat tren nen toi).
        if (m_docTabs && m_homePage) {
            const int i = m_docTabs->indexOf(m_homePage);
            if (i >= 0) m_docTabs->setTabIcon(i, BrandTheme::icon(QStringLiteral("house")));
        }
        if (m_zoomCombo)
            m_zoomCombo->setStyleSheet(
                QStringLiteral("QComboBox, QComboBox QLineEdit { font-family:\"@MONO@\"; background:%1; color:%2; border:1px solid %3; border-radius:14px; "
                               "padding:1px 4px; min-height:24px; font-size:12px; }"
                               "QComboBox:disabled, QComboBox QLineEdit:disabled { background:transparent; color:%4; border-color:transparent; }"
                               "QComboBox:focus, QComboBox QLineEdit:focus { border:2px solid %5; padding:1px 3px; }"
                               // Vong 16 (verifier vong 15): popup theo khuon Maketo — item cao
                               // 28px, chu 13px, dong chon nen cTint + chu selFg (KHONG xanh choi).
                               "QComboBox QAbstractItemView { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:4px; outline:none; selection-background-color:%7; selection-color:%8; }"
                               "QComboBox QAbstractItemView::item { min-height:28px; padding:2px 10px; border-radius:8px; font-size:13px; }"
                               "QComboBox QAbstractItemView::item:selected { background:%7; color:%8; }"
                               "QComboBox QAbstractItemView::item:hover { background:%7; color:%8; }")
                    .arg(BrandTheme::qssColor(t.bg), BrandTheme::qssColor(t.fg), BrandTheme::qssColor(t.border),
                         BrandTheme::qssColor(t.fgDim), BrandTheme::qssColor(t.focus), BrandTheme::qssColor(t.cTint),
                         BrandTheme::qssColor(t.selFg)).replace(QLatin1String("@MONO@"), BrandTheme::monoFamily()));   // 1 ten that (QSS khong co danh sach ho font)
    });
    // 3) cac khung xem
    m_themeSteps.push_back([this] {
        for (auto* tab : m_openDocs)
            if (tab->view) tab->view->setDarkMode(m_darkMode);
        // LƯỢT 35: tab "Welcome" (PdfView) KHONG nam trong m_openDocs → phai cap nhat
        // rieng, neu khong man chao van o sang khi Dark Mode bat (owner test 4 ca).
        if (m_docTabs)
            for (int i = 0; i < m_docTabs->count(); ++i)
                if (auto* wp = qobject_cast<WelcomePage*>(m_docTabs->widget(i))) wp->applyTheme();
        if (m_continuousView) m_continuousView->setDarkMode(m_darkMode);
        if (m_toast) m_toast->applyTheme();
    });
    // 5) panel, icon thanh cong cu, luu
    m_themeSteps.push_back([this, m, persist] {
        if (m_thumbPanel) m_thumbPanel->setDarkMode(m_darkMode);
        if (persist) QSettings().setValue(QStringLiteral("ui/theme"), BrandTheme::modeName(m));
        syncCommentInlineFromPanel();   // vong 42: swatch mau theo border/focus cua theme moi
    });
    m_themeSteps.push_back([this] { applyToolbarIcons(); });
    // 6) bat ve lai, bo con tro cho, ghi nhat ky; neu nguoi dung bam them trong luc doi thi doi tiep lan cuoi
    m_themeSteps.push_back([this] {
        // setUpdatesEnabled(true) khong tu ve lai phan bi bo qua luc tat: tab Home/Tools (khong co khung GL) giu khung cu toi khi di chuot
        // (M10 HC chu ky 4/12/16; Linux xvfb tai hien) => ve dong bo mot lan. Tab tai lieu da tu ve qua khung GL, khong them viec o do.
        const bool coKhungGl = m_continuousView && m_continuousView->isVisible();
        for (const QPointer<QWidget>& w : m_themeMuted) if (w) { w->setUpdatesEnabled(true); w->update(); if (!coKhungGl) w->repaint(); }
        m_themeMuted.clear();
        QApplication::restoreOverrideCursor();
        m_themeRunning = false;
        qInfo("[theme] applyThemeMode %lld ms (chia buoc; tong thoi gian tu luc bam)", (long long)m_themeTimer.elapsed());
        if (m_themeHasPending) {
            m_themeHasPending = false;
            QTimer::singleShot(0, this, [this] { applyThemeModeAsync(m_themePending); });
        }
    });
}

// ── Toolbar icons (Lucide) ─────────────────────────────────────────────────────

void MainWindow::applyToolbarIcons() {
    static const struct { const char* id; const char* icon; } kMap[] = {
        {"file.open","folder-open"}, {"file.save","save"}, {"file.saveas","save-all"},
        {"edit.undo","undo-2"}, {"edit.redo","redo-2"},
        {"nav.prev","chevron-left"}, {"nav.next","chevron-right"},
        {"view.hand","hand"}, {"search.find","search"},
        {"org.merge","combine"}, {"org.extractall","file-output"},
        {"sign.place","signature"}, {"sign.finalize","file-check"}, {"sign.cancel","x"},
        {"file.print","printer"},
        {"view.mode.quality","file-text"}, {"view.mode.fast","zap"},
        {"view.rotate.ccw","rotate-ccw"}, {"view.rotate.cw","rotate-cw"},
        {"view.zoom.fit","maximize"}, {"view.zoom.out","zoom-out"}, {"view.zoom.in","zoom-in"},
        {"view.select","text-cursor-input"}, {"view.theme.dark","contrast"},
        {"markup.text","type"}, {"markup.line","minus"}, {"markup.arrow","arrow-up-right"},
        {"markup.rect","square"}, {"markup.ellipse","circle"}, {"markup.cloud","cloud"},
        {"markup.freehand","pencil"}, {"markup.highlight","highlighter"}, {"markup.image","image"},
        {"view.commentbar","message-square"},
        {"help.about","info"}, {"tools.translate","languages"},
        {"help.feedback","message-square"},   // TR-A1: bubble icon
        // TR-AG3: 3 nút tính năng — thanh công cụ chạy chế độ ICON-ONLY (BrandTheme
        // gọi setToolButtonStyle(IconOnly) cho MỌI thanh), nên nút không có icon sẽ
        // thành ô RỖNG. Phải khai báo icon ở đây mới thấy được.
        // TR-AG5 (owner 08/11): đổi 2 icon cho ĐÚNG VIỆC — nút chụp vùng là chữ MD
        // trong khung, nút cổng AI là chữ AI trong khung (bỏ hình móc xích). Nút
        // "không ghi đè bản gốc" GIỮ khiên. Hai icon mới vẽ theo cùng lưới 24×24,
        // cùng nét 1.9 như bộ Lucide ⇒ đứng cạnh nhau không lệch nét.
        {"ext.protect","shield-check"}, {"ext.capture","badge-md"},
        {"help.share","share-2"},
    };
    for (const auto& e : kMap) {
        const QString id = QString::fromLatin1(e.id);
        const QString name = QString::fromLatin1(e.icon);
        const QIcon ic = BrandTheme::icon(name);
        for (const QPointer<QObject>& p : TrCmd::targetsOf(id)) {
            if (p.isNull()) continue;
            if (QAction* a = qobject_cast<QAction*>(p)) {
                a->setIcon(ic);
                a->setProperty("brandIcon", name);
                if (a->toolTip().isEmpty()) a->setToolTip(a->text());
            } else if (QToolButton* b = qobject_cast<QToolButton*>(p)) {
                b->setIcon(ic);
                b->setProperty("brandIcon", name);
                b->setText(QString());
                b->setToolButtonStyle(Qt::ToolButtonIconOnly);
            }
        }
    }
    auto styleToolbar = [this](QToolBar* tb) {
        tb->setToolButtonStyle(Qt::ToolButtonIconOnly);
        tb->setIconSize(QSize(20, 20));
        // LOI_CHU_2510-2 (Z2): ghep chieu cao thanh cong cu ve kieu Acrobat —
        // 42px @100% DPI (do --ui-dump: truoc khi sua la 59px). Cac thanh phan
        // trong (nut ~35px, o so trang/o zoom 28px, icon 20px) deu vua, khong bi
        // cat; bo cuc app la px-based nen 125/150% DPI giu nguyen, khong tran.
        if (tb->minimumHeight() != 42 || tb->maximumHeight() != 42)
            tb->setFixedHeight(42);
        if (auto* ext = tb->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"))) {
            ext->setIcon(BrandTheme::icon(QStringLiteral("chevron-right")));
            ext->setIconSize(QSize(16, 16));
            ext->setToolButtonStyle(Qt::ToolButtonIconOnly);
            ext->setAutoRaise(true);
            ext->setToolTip(tr("More tools"));
            ext->setMinimumWidth(24);
            ext->setObjectName(QStringLiteral("qt_toolbar_ext_button"));
        }
    };
    // TR-A1: "Feedback" is the ONE button that must keep icon + TEXT (spec §1).
    // styleToolbar() forces IconOnly on every toolbar on every theme pass, so
    // re-apply it right after each pass (including the deferred one).
    auto fixFeedbackButton = [this]() {
        for (QToolButton* b : findChildren<QToolButton*>(QStringLiteral("contentEditEntryButton"))) {
            b->setText(QStringLiteral("Edit PDF Pro"));
            b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            // DE 28/12 muc 2: giu du chieu rong chu — neu thanh cong cu het cho thi Qt day
            // nut khac vao "»", khong cat chu "Edit PDF Pro" thanh "Edi…Pro".
            b->setMinimumWidth(b->sizeHint().width());
        }
        for (QToolButton* b : findChildren<QToolButton*>(QStringLiteral("feedbackButton"))) {
            b->setIcon(BrandTheme::icon(QStringLiteral("message-square")));
            b->setText(QStringLiteral("Feedback"));
            b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            b->setToolTip(QStringLiteral(
                "Feedback — help us improve the experience, quality and features of TorReader"));
        }
    };
    for (QToolBar* tb : findChildren<QToolBar*>()) {
        styleToolbar(tb);
    }
    fixFeedbackButton();
    QTimer::singleShot(0, this, [this, styleToolbar, fixFeedbackButton] {
        for (QToolBar* tb : findChildren<QToolBar*>()) {
            styleToolbar(tb);
        }
        fixFeedbackButton();
    });
    if (m_thumbPanel) m_thumbPanel->refreshRailIcons();
}

// ── Action bar ───────────────────────────────────────────────────────────────

// DB-01: Qt tu day focus vao nut/o dau tien cua toolbar (vong focus xanh o nut zoom-out luc moi
// mo). Neu focus dang nam trong toolbar ma chuot khong bam, tra ve vung xem de doc/cuon ngay.
void MainWindow::restoreViewFocus() {
    if (QApplication::mouseButtons() != Qt::NoButton) return;
    QWidget* fw = QApplication::focusWidget();
    if (!fw || !isActiveWindow()) return;
    for (QWidget* w = fw; w; w = w->parentWidget())
        if (qobject_cast<QToolBar*>(w)) {
            auto* t = m_docTabs ? currentTab() : nullptr;
            if (t && t->doc && t->doc->isOpen() && m_continuousView && m_continuousView->isVisible())
                m_continuousView->setFocus(Qt::OtherFocusReason);
            else
                fw->clearFocus();
            return;
        }
}

// DB-01: trang con o zoom "vua khung" do app tu chon (nguoi dung chua doi) thi tu can lai khi
// khung xem doi kich thuoc (bat/tat thanh Comment, doi kich thuoc cua so) -> khong bao gio bi cat mep.
void MainWindow::refitAutoZoom() {
    auto* tab = currentTab();
    if (!tab || !tab->doc || !tab->doc->isOpen() || !m_fastMode || !m_continuousView
        || !m_continuousView->isVisible() || tab->autoFitZoom <= 0
        || qAbs(tab->zoom - tab->autoFitZoom) > 1e-6)
        return;
    const auto sz = tab->doc->pageSize(qBound(0, tab->currentPage, tab->doc->pageCount() - 1));
    if (sz.isEmpty()) return;
    QWidget* vp = m_continuousView->viewport();
    const double fit = qMin((vp->width() - 48.0) / sz.width(), (vp->height() - 44.0) / sz.height());
    if (fit > 0.05 && qAbs(fit - tab->zoom) > 0.004) {
        const auto top = m_continuousView->captureTopAlign();
        onZoomChanged(fit);
        m_continuousView->restoreTopAlign(top);   // R1b: dinh trang khong truot len khi refit
        tab->autoFitZoom = tab->zoom;
    }
}

// DB-01: zoom mo dau "vua trang" theo viewport that cua ContinuousView. Neu luc do khung chua hien/chua
// co kich thuoc dung thi thu lai (toi da ~2s) thay vi bo — truoc day thinh thoang trang giu zoom sai (cat mep).
void MainWindow::tryInitialFit(quint64 serial, double zAtOpen, int tries) {
    auto* tab = currentTab();
    if (qEnvironmentVariableIsSet("TR_IFIT_LOG"))
        qDebug() << "[ifit] try" << tries << "tab=" << (tab != nullptr) << "ser=" << (tab ? int(tab->serial == serial) : -1)
                 << "fast=" << m_fastMode << "zoom=" << (tab ? tab->zoom : -1) << "z0=" << zAtOpen
                 << "open=" << (tab && tab->doc && tab->doc->isOpen());
    if (!tab || tab->serial != serial || !m_fastMode || !m_continuousView
        || qAbs(tab->zoom - zAtOpen) > 1e-6 || !tab->doc || !tab->doc->isOpen())
        return;
    QWidget* vp = m_continuousView->viewport();
    if (!m_continuousView->isVisible() || vp->height() < 200) {
        if (tries < 20) QTimer::singleShot(100, this, [this, serial, zAtOpen, tries] { tryInitialFit(serial, zAtOpen, tries + 1); });
        return;
    }
    const auto sz = tab->doc->pageSize(0);
    if (sz.isEmpty()) return;
    const double fit = qMin((vp->width() - 48.0) / sz.width(), (vp->height() - 44.0) / sz.height());
    if (fit > 0.05 && qAbs(fit - tab->zoom) > 0.004) {
        const auto top = m_continuousView->captureTopAlign();
        onZoomChanged(fit);
        m_continuousView->restoreTopAlign(top);   // R1b
    }
    tab->autoFitZoom = tab->zoom;
}

void MainWindow::prewarmGl() { if (m_continuousView) m_continuousView->prewarmGl(); }   // DB-ZOOMNET2

bool MainWindow::event(QEvent* e) {
    const bool r = QMainWindow::event(e);
    if (e->type() == QEvent::Resize && m_continuousView) {
        if (!m_refitTimer) {
            m_refitTimer = new QTimer(this);
            m_refitTimer->setSingleShot(true);
            m_refitTimer->setInterval(150);
            connect(m_refitTimer, &QTimer::timeout, this, &MainWindow::refitAutoZoom);
        }
        m_refitTimer->start();
    }
    if (e->type() == QEvent::WindowActivate && !m_initFocusDone) {
        m_initFocusDone = true;
        QTimer::singleShot(0, this, [this] { restoreViewFocus(); });
    }
    return r;
}

// TR-T2 — Ctrl+K: bảng lệnh tìm mọi lệnh/tool trong app.
void MainWindow::showCommandPalette() {
    CommandPalette dlg(this);
    connect(&dlg, &CommandPalette::runRequested, this,
            [this](const QString& id) { runToolEntry(id); },
            Qt::QueuedConnection);
    dlg.exec();
}

// B2 (SPEC_PDF_UI_ADOBE_BOSUNG_DC): File ▸ Properties… (Ctrl+D) — thong tin tai lieu
// (truoc day nam o khoi "Document" goc trai duoi panel thumbnail — da bo).
void MainWindow::onFileProperties() {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) {
        showToast("Open a PDF first, then choose File ▸ Properties", 4000);
        return;
    }
    const QString path = t->originalPath.isEmpty() ? t->doc->filePath() : t->originalPath;
    // TR-T1: hộp thoại mới đọc đầy đủ /Info + khổ trang + phiên bản PDF + phông nhúng.
    InfoDialog dlg(path, this);
    dlg.exec();
}

// SPEC_PDF_UI_ADOBE §2: o "kich thuoc trang" + "Page n / N" tren status bar — thuan hien thi
void MainWindow::updateStatusPaper() {
    if (!m_statusPaper) return;
    auto* t = currentTab();
    const bool open = t && t->doc && t->doc->isOpen();
    const int total = open ? t->doc->pageCount() : 0;
    if (m_statusPage)
        m_statusPage->setText(open
            ? QStringLiteral("Page %1 / %2").arg(qBound(0, t->currentPage, qMax(0, total - 1)) + 1).arg(total)
            : QString());
    if (!open) { m_statusPaper->setText(QString()); return; }
    const QSizeF pt = t->doc->pageSize(qBound(0, t->currentPage, qMax(0, total - 1)));
    if (pt.isEmpty()) { m_statusPaper->setText(QString()); return; }
    m_statusPaper->setText(QStringLiteral("%1 × %2 mm")
        .arg(qRound(pt.width() * 25.4 / 72.0)).arg(qRound(pt.height() * 25.4 / 72.0)));
}

void MainWindow::updatePageIndicator() {
    if (!m_pageEdit || !m_pageTotalLbl) return;
    auto* t = m_docTabs ? currentTab() : nullptr;
    const bool open = t && t->doc && t->doc->isOpen();
    const int total = open ? t->doc->pageCount() : 0;
    // UI6-01: chi giu nguyen khi nguoi dung dang go do; Enter/mat focus da xoa co 'modified'.
    if (!(m_pageEdit->hasFocus() && m_pageEdit->isModified()))
        m_pageEdit->setText(open ? QString::number(t->currentPage + 1) : QStringLiteral("\u2013"));   // DB-01: "– / –" doi xung voi o zoom "–", het "/ –" mo coi
    m_pageTotalLbl->setText(open ? QStringLiteral("/ %1").arg(total) : QStringLiteral("/ \u2013"));
    const bool wasEnabled = m_pageEdit->isEnabled();
    m_pageEdit->setEnabled(open);
    // DB-01: Qt tu day focus vao o so trang khi no vua duoc bat -> vong focus xanh o toolbar.
    // Tra focus ve vung xem (nguoi dung chua cham o so trang thi khong ai muon no giu focus).
    if (open && !wasEnabled)
        QTimer::singleShot(0, this, [this] { restoreViewFocus(); });
    if (m_prevPageAct) m_prevPageAct->setEnabled(open && t->currentPage > 0);
    if (m_nextPageAct) m_nextPageAct->setEnabled(open && t->currentPage < total - 1);
    updateStatusPaper();
    placeCommentBar();
    for (QAction* a : m_commentActs) a->setEnabled(open);
    for (QAction* a : m_needDocActs) if (a) a->setEnabled(open);
}

void MainWindow::setupActionBar() {
    auto* tb = addToolBar("Actions");
    tb->setObjectName(QStringLiteral("mainActionToolbar"));
    tb->setMovable(false);
    tb->setFloatable(false);
    tb->setIconSize({20, 20});
    tb->setToolButtonStyle(Qt::ToolButtonTextOnly);

    // File
    auto* openAct = tb->addAction("Open",    this, &MainWindow::onOpenFile);
    openAct->setToolTip("Open  (Ctrl+O)");
    openAct->setShortcut(QKeySequence::Open);
    openAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(openAct, "file.open", "toolbar");
    auto* saveAct = tb->addAction("Save",    this, &MainWindow::onSaveFile);
    saveAct->setToolTip("Save  (Ctrl+S)");
    saveAct->setShortcut(QKeySequence::Save);
    saveAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(saveAct, "file.save", "toolbar");
    auto* saveAsAct = new QAction("Save As", this);
    connect(saveAsAct, &QAction::triggered, this, &MainWindow::onSaveAsFile);
    addAction(saveAsAct);   // giu phim tat Ctrl+Shift+S, khong hien tren toolbar
    saveAsAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+S")));
    saveAsAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(saveAsAct, "file.saveas", "toolbar");
    // Print
    auto* printAct = tb->addAction("Print", this, &MainWindow::onPrintFile);
    printAct->setToolTip("Print  (Ctrl+P)");
    printAct->setShortcut(QKeySequence::Print);
    printAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(printAct, "file.print", "toolbar");
    tb->addSeparator();

    // Undo / Redo markup
    m_undoAct = tb->addAction(QString::fromUtf8("\xE2\x86\xB6"), this, &MainWindow::doUndo);
    m_undoAct->setToolTip("Undo markup (Ctrl+Z)");
    m_undoAct->setIconText(m_undoAct->text());
    m_undoAct->setText(QStringLiteral("Undo"));
    m_undoAct->setShortcut(QKeySequence::Undo);
    m_undoAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(m_undoAct, "edit.undo", "toolbar");
    m_redoAct = tb->addAction(QString::fromUtf8("\xE2\x86\xB7"), this, &MainWindow::doRedo);
    m_redoAct->setToolTip("Redo markup (Ctrl+Y)");
    m_redoAct->setIconText(m_redoAct->text());
    m_redoAct->setText(QStringLiteral("Redo"));
    QList<QKeySequence> redoKeys{ QKeySequence(QKeySequence::Redo) };
    for (const QKeySequence& k : { QKeySequence("Ctrl+Y"), QKeySequence("Ctrl+Shift+Z") })
        if (!redoKeys.contains(k)) redoKeys.append(k);
    m_redoAct->setShortcuts(redoKeys);
    m_redoAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(m_redoAct, "edit.redo", "toolbar");
    m_undoAct->setEnabled(false);
    m_redoAct->setEnabled(false);
    tb->addSeparator();

    // Select — nut chon chu tren TOOLBAR CHINH (dong bo 2 chieu voi nut
    // "Select" id 10 trong sidebar, SPEC_TEXT_UX_SELECT_COPY muc 1).
    // Dat CANH cum dieu huong (zoom/Continuous/Fit Page), KHONG de cuoi toolbar
    // vi de bi tran vao menu overflow, nguoi dung khong nhin thay.
    m_selectTextAct = new QAction("Select", this);
    m_selectTextAct->setCheckable(true);
    m_selectTextAct->setToolTip("Select text (drag to select, Ctrl+C to copy)  (V)");
    m_selectTextAct->setShortcut(QKeySequence(Qt::Key_V));
    m_selectTextAct->setShortcutContext(Qt::ApplicationShortcut);
    connect(m_selectTextAct, &QAction::toggled, this, [this](bool on) {
        pushToolToViews(on ? PdfGpuView::ViewTool::SelectText : PdfGpuView::ViewTool::Pan,
                        on ? 10 : 0);
    });
    tb->addAction(m_selectTextAct);
    TrCmd::bindAction(m_selectTextAct, "view.select", "toolbar");
    // Ten de bo do giao dien (UiProbe) tim duoc nut nay (chi doc, khong co quy
    // tac QSS nao dung ten nay nen khong doi ve ngoai) — cung kieu m_toolButtons.
    if (QWidget* w = tb->widgetForAction(m_selectTextAct))
        w->setObjectName(QStringLiteral("actionSelectText"));
    tb->addSeparator();

    // Hand tool — pan (mac dinh), exclusive voi Select text
    m_handAct = tb->addAction("Hand");
    m_handAct->setCheckable(true);
    m_handAct->setToolTip("Hand tool — drag to pan  (H)");
    m_handAct->setShortcut(QKeySequence(Qt::Key_H));
    m_handAct->setShortcutContext(Qt::ApplicationShortcut);
    m_handAct->setChecked(true);
    connect(m_handAct, &QAction::toggled, this, [this](bool on) {
        if (on) {
            if (m_selectTextAct) m_selectTextAct->setChecked(false);
            pushToolToViews(PdfGpuView::ViewTool::Pan, 0);
        }
    });
    tb->addAction(m_handAct);
    TrCmd::bindAction(m_handAct, "view.hand", "toolbar");
    {
        auto* handGroup = new QActionGroup(this);
        handGroup->setExclusive(true);
        handGroup->addAction(m_handAct);
        handGroup->addAction(m_selectTextAct);
    }
    tb->addSeparator();
    // Trang: Previous / go-to / total / Next
    m_prevPageAct = tb->addAction("Previous Page");
    m_prevPageAct->setToolTip("Previous page  (PgUp)");
    connect(m_prevPageAct, &QAction::triggered, this, [this] {
        if (auto* t = currentTab()) {
            int n = qMax(t->currentPage - 1, 0);
            if (n != t->currentPage) onPageChanged(n);
        }
    });
    TrCmd::bindAction(m_prevPageAct, "nav.prev", "toolbar");

    m_pageEdit = new QLineEdit;
    // my thuat vong 42: so do dung phong mono
    { QFont mf(BrandTheme::monoFamily()); mf.setPixelSize(12); m_pageEdit->setFont(mf); }
    m_pageEdit->setFixedWidth(46);
    m_pageEdit->setAlignment(Qt::AlignCenter);
    // UI7-01: o trong phai coi la Acceptable, neu khong Qt khong phat editingFinished khi mat focus
    // (o trong mai) ⇒ khong hoan ve so trang hien tai.
    struct PageValidator : QIntValidator {
        using QIntValidator::QIntValidator;
        State validate(QString& in, int& pos) const override {
            return in.isEmpty() ? Acceptable : QIntValidator::validate(in, pos);
        }
    };
    m_pageEdit->setValidator(new PageValidator(0, 999999, m_pageEdit));
    m_pageEdit->setToolTip("Go to page — type a number and press Enter");
    m_pageEdit->setObjectName(QStringLiteral("cmd.nav.goto"));
    tb->addWidget(m_pageEdit);
    TrCmd::bindWidget(m_pageEdit, "view.page.edit", "Go to page", "toolbar");
    connect(m_pageEdit, &QLineEdit::returnPressed, this, [this] {
        auto* t = currentTab();
        if (!t || !t->doc->isOpen()) return;
        bool ok = false;
        int pg = m_pageEdit->text().toInt(&ok);
        if (!ok) pg = t->currentPage + 1;
        pg = qBound(1, pg, t->doc->pageCount());
        int idx = pg - 1;
        m_pageEdit->setModified(false);
        if (idx != t->currentPage) onPageChanged(idx);
        updatePageIndicator();
        m_pageEdit->selectAll();
    });
    connect(m_pageEdit, &QLineEdit::editingFinished, this, [this] {
        m_pageEdit->setModified(false);
        updatePageIndicator();
    });

    m_pageTotalLbl = new QLabel(QStringLiteral("/ 0"));
    // Vong 42 (my thuat: toolbar xservice dich ngang giua tệp "/1" va "/11"): cot cho rong
    // toi thieu de tong be rong nhom trang khong doi khi so trang tang chu so.
    m_pageTotalLbl->setMinimumWidth(36);   // vong 16: gom 6px cho het » 1280
    m_pageTotalLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    { QFont mf(BrandTheme::monoFamily()); mf.setPixelSize(12); m_pageTotalLbl->setFont(mf); }
    tb->addWidget(m_pageTotalLbl);

    m_nextPageAct = tb->addAction("Next Page");
    m_nextPageAct->setToolTip("Next page  (PgDown)");
    connect(m_nextPageAct, &QAction::triggered, this, [this] {
        if (auto* t = currentTab()) {
            int n = qMin(t->currentPage + 1, t->doc->pageCount() - 1);
            if (n != t->currentPage) onPageChanged(n);
        }
    });
    TrCmd::bindAction(m_nextPageAct, "nav.next", "toolbar");

    updatePageIndicator();
    tb->addSeparator();

    // Zoom − [%] +
    auto* zoomOutBtn = new QToolButton;
    zoomOutBtn->setText("−");
    zoomOutBtn->setToolTip("Zoom out  (Ctrl+−)");
    m_needDocActs << tb->addWidget(zoomOutBtn);
    TrCmd::bindWidget(zoomOutBtn, "view.zoom.out", "Zoom out", "toolbar");

    // B4 (SPEC_DC): ô zoom là combobox gõ được với danh sách Fit Page/Fit Width/50…400%.
    m_zoomCombo = new QComboBox;
    m_zoomCombo->setEditable(true);
    m_zoomCombo->setInsertPolicy(QComboBox::NoInsert);
    m_zoomCombo->addItems({"Fit Page", "Fit Width", "50%", "75%", "100%", "125%", "150%", "200%", "400%"});
    m_zoomCombo->setFixedWidth(78);   // vong 16: gom 6px cho het » 1280
    { QFont mf(BrandTheme::monoFamily()); mf.setPixelSize(12); m_zoomCombo->setFont(mf);
      if (m_zoomCombo->lineEdit()) m_zoomCombo->lineEdit()->setFont(mf); }
    m_zoomCombo->setToolTip("Zoom level — Fit Page, Fit Width, or type a value (50–400%)");
    m_zoomCombo->view()->setFixedWidth(150);   // vong 16: popup rong hon ô — "Fit Page/Width" khong bi cat
    m_needDocActs << tb->addWidget(m_zoomCombo);
    TrCmd::bindWidget(m_zoomCombo, "view.zoom.edit", "Zoom level", "toolbar");

    auto* zoomInBtn = new QToolButton;
    zoomInBtn->setText("+");
    zoomInBtn->setToolTip("Zoom in  (Ctrl+=)");
    m_needDocActs << tb->addWidget(zoomInBtn);
    TrCmd::bindWidget(zoomInBtn, "view.zoom.in", "Zoom in", "toolbar");

    // Fit Page — fits page to the smaller of width/height (width-only in Continuous mode)
    auto* fitAct = tb->addAction("Fit Page", this, [this] {
         auto* t = currentTab();
         if (!t || !t->doc->isOpen()) return;
         auto sz = t->doc->pageSize(t->currentPage);
         if (sz.isEmpty()) return;
         if (m_fastMode && m_continuousView) {
             double z = (m_continuousView->viewport()->width() - 40.0) / sz.width();
             m_continuousView->setZoom(qBound(0.1, z, 10.0));
         } else if (t->view) {
            onZoomChanged(qMin(static_cast<double>(t->view->width())  / sz.width(),
                               static_cast<double>(t->view->height()) / sz.height()));
            t->view->centerPage();
        }
    });
    fitAct->setShortcuts({QKeySequence("Ctrl+0"), QKeySequence("Ctrl+Shift+F")});
    fitAct->setShortcutContext(Qt::ApplicationShortcut);
    fitAct->setIconVisibleInMenu(false);   // UX gate: menu View chi con moi Fit Page co icon (Zoom In/Out khong) => bo icon, dong nhat voi cac muc khac
    TrCmd::bindAction(fitAct, "view.zoom.fit", "toolbar");

    // Rotate View (lead 02/11): xoay hien thi 90 do, khong ghi vao tep. Phim: Ctrl+Shift+Plus / Ctrl+Shift+Minus.
    auto* rotCcwAct = tb->addAction("Rotate View Counterclockwise", this, [this] { rotateView(-1); });
    rotCcwAct->setToolTip("Rotate view counterclockwise  (Ctrl+Shift+Minus) — display only, the file is not changed");
    rotCcwAct->setShortcuts({QKeySequence("Ctrl+Shift+-"), QKeySequence("Ctrl+Shift+_")});
    rotCcwAct->setShortcutContext(Qt::ApplicationShortcut);
    rotCcwAct->setIconVisibleInMenu(false);
    TrCmd::bindAction(rotCcwAct, "view.rotate.ccw", "toolbar");
    auto* rotCwAct = tb->addAction("Rotate View Clockwise", this, [this] { rotateView(+1); });
    rotCwAct->setToolTip("Rotate view clockwise  (Ctrl+Shift+Plus) — display only, the file is not changed");
    rotCwAct->setShortcuts({QKeySequence("Ctrl+Shift++"), QKeySequence("Ctrl+Shift+=")});
    rotCwAct->setShortcutContext(Qt::ApplicationShortcut);
    rotCwAct->setIconVisibleInMenu(false);
    TrCmd::bindAction(rotCwAct, "view.rotate.cw", "toolbar");
    // Owner 30/11: BO tinh nang xoay khoi ban phat hanh 2.5.0 (xoay ket tren may co GPU that) - an nut, bo phim, khong cai bo loc phim.
    for (QAction* a : {rotCcwAct, rotCwAct}) { a->setVisible(false); a->setEnabled(false); a->setShortcuts({}); }

    // T16 (GOP 18/12 muc 3): buoc zoom nhan cap so (x1.25) thay vi cong tuyen tinh ±0.15 (25% nhay qua 60%, 400% gan nhu khong doi).
    connect(zoomOutBtn, &QToolButton::clicked, this, [this] {
        if (auto* t = currentTab()) onZoomChanged(t->zoom / 1.25);
    });
    connect(zoomInBtn,  &QToolButton::clicked, this, [this] {
        if (auto* t = currentTab()) onZoomChanged(t->zoom * 1.25);
    });
    // Gõ tay số % trong ô zoom (B4)
    connect(m_zoomCombo->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        QString txt = m_zoomCombo->lineEdit()->text().remove('%').trimmed();
        bool ok;
        double pct = txt.toDouble(&ok);
        if (ok && pct >= 10.0 && pct <= 1000.0) onZoomChanged(pct / 100.0);
        // DE 28/12: sau khi go % xong, tra tieu diem ve vung ve. Neu o % giu tieu diem,
        // QComboBox nuot phim Delete (sua text) va QAction scDelete khong chay.
        if (QWidget* cv = probeCurrentView()) cv->setFocus(Qt::OtherFocusReason);
    });
    // Chọn mục đặt sẵn: Fit Page / Fit Width / 50…400% (B4) — activated = chỉ khi NGƯỜI chọn
    connect(m_zoomCombo, &QComboBox::activated, this, [this](int i) {
        switch (i) {
        case 0: TrCmd::run(QStringLiteral("view.zoom.fit")); return;
        case 1: TrCmd::run(QStringLiteral("view.zoom.fitwidth")); return;
        default: {
            bool ok = false;
            double pct = m_zoomCombo->itemText(i).remove('%').toDouble(&ok);
            if (ok) onZoomChanged(pct / 100.0);
        }
        }
    });
    tb->addSeparator();




     // Tien ich: Edit + Sign (1 nhom)
    // Edit
    auto* mergeAct = tb->addAction("Merge PDFs", this, &MainWindow::onMergeFiles);
    mergeAct->setShortcut(QKeySequence("Ctrl+M"));
    mergeAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(mergeAct, "org.merge", "toolbar");
    auto* extractAct = tb->addAction("Extract All", this, &MainWindow::onExtractAll);
    extractAct->setShortcut(QKeySequence("Ctrl+Shift+E"));
    extractAct->setShortcutContext(Qt::ApplicationShortcut);
    TrCmd::bindAction(extractAct, "org.extractall", "toolbar");
    // DB-01: Merge/Extract/Sign remain available from the Tools sidebar and menu.
    // Hanh dong van ton tai (menu File / Sign, phim tat, sidebar); thay bang nut Comment bat/tat thanh markup.
    tb->removeAction(mergeAct);
    tb->removeAction(extractAct);
    m_commentToggleAct = tb->addAction("Comment Toolbar");   // GIAO-DIEN-ADOBE §3: ten muc View ▸ Side Panels
    m_commentToggleAct->setCheckable(true);
    m_commentToggleAct->setToolTip("Comment tools \u2014 show/hide the markup toolbar");
    // Vong 15 (verifier vong 14): Comment la CONG TAC bat/tat hang 2 (nhu Fast/Dark)
    // — khong to nen nhu cong cu dang chon → het "Hand + Comment + Tia set cung sang".
    if (auto* cb = qobject_cast<QToolButton*>(tb->widgetForAction(m_commentToggleAct)))
        cb->setProperty("plainToggle", true);
    TrCmd::bindAction(m_commentToggleAct, "view.commentbar", "toolbar");
    connect(m_commentToggleAct, &QAction::toggled, this, [this](bool on) {
        if (!m_commentBar) return;
        auto* t = m_docTabs ? currentTab() : nullptr;
        Q_UNUSED(t);
        // Vong 18 (Z4, loi 3): luu zoom + vi tri cuon TRUOC khi bat hang 2; tat
        // hang 2 thi khoi phuc DUNG lai — refit sau tat lam zoom doi vai phan tram
        // → trang cuon lech ~33px va lo dai trang 2 (f_comment_closed.png).
        if (on) {
            m_preBarValid = false;
            m_preBarUserScrolled = false;
            if (t && t->doc && t->doc->isOpen() && m_fastMode && m_continuousView
                && m_continuousView->isVisible()) {
                m_preBarZoom = t->zoom;
                m_preBarScrollY = m_continuousView->scrollY();
                m_preBarPage = m_continuousView->currentPage();
                m_preBarTab = t;
                m_preBarValid = true;
                // UI1-03: sau khi layout/refit lang xuong, chup lai zoom+cuon; luc tat ma
                // khac chup nay = nguoi dung da zoom/cuon khi hang 2 mo → khong khoi phuc.
                m_preBarSettledValid = false;
                const void* tk = t;
                QTimer::singleShot(900, this, [this, tk] {
                    auto* t2 = currentTab();
                    if (!m_preBarValid || t2 != tk || !m_continuousView) return;
                    m_preBarSettledZoom = t2->zoom;
                    m_preBarSettledScrollY = m_continuousView->scrollY();
                    m_preBarSettledValid = true;
                });
            }
        }
        placeCommentBar();
        // Vong 16 (Z4): hang 2 bat/tat lam doi vi tri thanh tim — dat lai neu dang mo.
        if (m_findBar && m_findBar->isVisible()) placeFindBar();
        // B5 (SPEC_DC) — Z4: danh sach Comments mo o DOCK PHAI (spec Adobe DC),
        // khong con switch panel trai sang trang Comments (phan Z2 giu nguyen).
        m_thumbPanel->setCommentsDockMode(on);
        if (t && t->doc && t->doc->isOpen()) {
            // UX31-04 ca2: hang 2 + dock phai doi bo cuc cung mot nhip ve (UpdateRequest 226 ms tren
            // Windows #2). Hang 2 hien truoc, dock mo nhip sau de moi nhip ve < 200 ms.
            // shortcut: 1 lan giu co, bam bat/tat nhanh 2 lan van dung vi doc lai isChecked luc chay.
            QTimer::singleShot(30, this, [this] {
                const bool want = m_commentToggleAct && m_commentToggleAct->isChecked();
                auto* t3 = currentTab();
                if (!t3 || !t3->doc || !t3->doc->isOpen()) return;
                setCommentsDockOpen(want);
                m_thumbPanel->syncRailCommentsDock(want);
            });
        }
        // Vong 18 (Z4, loi 3): tat hang 2 → khoi phuc zoom + cuon sau khi layout
        // ap dung (cac nhip refit 120/320/620 ben duoi co the doi zoom truoc do).
        // UI1-03: nguoi dung da chuyen sang trang khac (hoac tab khac) khi hang 2 mo
        // → vi tri luc BAT da cu, khong duoc khoi phuc (se keo ve trang cu).
        if (!on && m_preBarValid
            && (t != m_preBarTab || !m_continuousView
                || m_continuousView->currentPage() != m_preBarPage))
            m_preBarValid = false;
        // UI1-03-QUICK: zoom doi bang tay (Ctrl+1...) truoc moc "settled" 900ms: zoom khac
        // zoom luc bat va khong con la zoom tu can vua → tinh theo nguoi dung, khong khoi phuc.
        if (!on && m_preBarValid && t
            && qAbs(t->zoom - m_preBarZoom) > 1e-6
            && !(t->autoFitZoom > 0 && qAbs(t->zoom - t->autoFitZoom) < 1e-6))
            m_preBarValid = false;
        if (!on && m_preBarUserScrolled) m_preBarValid = false;
        if (!on && m_preBarValid && m_preBarSettledValid && t
            && (qAbs(t->zoom - m_preBarSettledZoom) > 1e-6
                || qAbs(m_continuousView->scrollY() - m_preBarSettledScrollY) > 2))
            m_preBarValid = false;
        if (!on && m_preBarValid) {
            const double z = m_preBarZoom;
            const int sy = m_preBarScrollY;
            QTimer::singleShot(700, this, [this, z, sy] {
                auto* t2 = currentTab();
                if (!t2 || !t2->doc || !t2->doc->isOpen() || !m_continuousView) return;
                if (qAbs(t2->zoom - z) > 1e-6) onZoomChanged(z);
                m_continuousView->restoreScrollY(sy);
            });
        }
        // GOP_Y vong 1 (24/10): thanh Comment lam viewport thap ~45px nhung trang
        // khong duoc vua lai (37% tran day). Refit o 1 nhip 120ms co the chay
        // TRUOC khi layout ap dung kich thuoc moi — thu lai them 2 nhip.
        QTimer::singleShot(120, this, [this] { refitAutoZoom(); });
        QTimer::singleShot(320, this, [this] { refitAutoZoom(); });
        QTimer::singleShot(620, this, [this] { refitAutoZoom(); });
    });
    // B4 (SPEC_DC): nhom [Comment · Sign] — Comment bat/tat hang cong cu thu 2,
    // Sign mo hop ky so; hai nut cung nhom, khong co vach o giua.
    auto* signAct = tb->addAction("Sign PDF…", this, &MainWindow::onSignPdf);
    signAct->setToolTip("Sign PDF…  (digitally sign with a .pfx/.p12 certificate)");
    TrCmd::bindAction(signAct, "sign.place", "toolbar");
    m_finalizeSigAct = tb->addAction("✔ Finalize Signature", this, &MainWindow::onFinalizeSignature);
    m_cancelSigAct   = tb->addAction("✖ Cancel Signature",   this, &MainWindow::onCancelSignature);
    m_finalizeSigAct->setVisible(false);
    m_cancelSigAct->setVisible(false);
    TrCmd::bindAction(m_finalizeSigAct, "sign.finalize", "toolbar");
    TrCmd::bindAction(m_cancelSigAct, "sign.cancel", "toolbar");
    tb->addSeparator();

    // View mode actions
     QActionGroup* viewModeGroup = new QActionGroup(this);
     viewModeGroup->setExclusive(true);
     m_viewQualityAct = viewModeGroup->addAction("View Quality && Edit Comments");   // 0903 owner: ro nghia hon
     m_viewQualityAct->setCheckable(true);
     m_viewQualityAct->setToolTip("High Quality Single Page and Editable");
     TrCmd::bindAction(m_viewQualityAct, "view.mode.quality", "toolbar");
     m_viewFastAct = viewModeGroup->addAction("View Fast");
     m_viewFastAct->setObjectName(QStringLiteral("viewFastAction"));
     m_viewFastAct->setCheckable(true);
     m_viewFastAct->setToolTip("Continuous scroll — all pages in one strip  (Ctrl+Shift+C)");
     m_viewFastAct->setShortcut(QKeySequence("Ctrl+Shift+C"));
     TrCmd::bindAction(m_viewFastAct, "view.mode.fast", "toolbar");
     // 🔴 2026-08-31 owner chot: MAC DINH la View Fast (Continuous). Quality chi de xem net 1 to.
     // Truoc day 3 cho mac dinh MAU THUAN nhau: nut sang Quality, MainWindow::m_fastMode=false,
     // nhung ContinuousView::m_fastMode=true => co luc app dang o Continuous ma nut lai la Quality.
     m_viewFastAct->setChecked(true);
     connect(viewModeGroup, &QActionGroup::triggered, this, [this](QAction *act) {
         if (act == m_viewQualityAct) {
             setViewMode(false); // false for Quality (single page)
         } else if (act == m_viewFastAct) {
             setViewMode(true); // true for Fast (continuous)
         }
     });
     tb->addAction(m_viewQualityAct);
     tb->addAction(m_viewFastAct);
     // NGHIEM THU 1.2/1.3 (muc khoa): nut che do dang chay PHAI sang. Vong 16 tung dat plainToggle cho
     // hai nut nay => khong nut nao sang, nguoi dung khong biet dang o che do nao. Dung :checked chung
     // (token toolChkBg, ca 3 theme); chi Comment/Dark con plainToggle.
     tb->addSeparator();

     // B4 (SPEC_DC): day cac nut phu sang PHAI (Search · … · Share) nhu Adobe
     {
         auto* rightSpacer = new QWidget;
         rightSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
         rightSpacer->setStyleSheet(QStringLiteral("background:transparent;"));
         tb->addWidget(rightSpacer);
     }
     // Vong 16: khong them vach phan cach truoc nhom phai (bo sung 7px — het » 1280)

     // Find toolbar
     m_findTbAct = tb->addAction("Find");
     m_findTbAct->setToolTip("Find in document  (Ctrl+F)");
     connect(m_findTbAct, &QAction::triggered, this, [this] {
         if (m_findBar) m_findBar->showAndFocus();
     });
     tb->addAction(m_findTbAct);
     TrCmd::bindAction(m_findTbAct, "search.find", "toolbar");
     tb->addSeparator();


    // Translate — nut tren toolbar (giua About va Share app).
    m_translateAct = new QAction("Translate", this);
    m_translateAct->setToolTip(
        "Enable Google Translate — hold Ctrl and drag over text to select & translate\n"
        "Works in both Single and Continuous modes\n"
        "Right-click to reset consent");
    m_translateAct->setShortcut(QKeySequence("Ctrl+Shift+T"));
    TrCmd::bindAction(m_translateAct, "tools.translate", "toolbar");
    connect(m_translateAct, &QAction::triggered, this, [this]() {
        if (GoogleAuth::checkAndRequest(this)) {
            QMessageBox mb(this);
            mb.setWindowTitle("Google Translate Enabled");
            mb.setText(
                "<b>Translation is enabled.</b><br><br>"
                "Hold <b>Ctrl</b> and drag over text to select it.<br>"
                "Works in both <b>Single page</b> and <b>Continuous</b> modes.<br>"
                "Release to automatically translate the selected text to Vietnamese.<br><br>"
                "<i>To disable/reset: right-click the Translate button.</i>");
            mb.setIcon(QMessageBox::Information);
            mb.setStandardButtons(QMessageBox::Ok);
            mb.setWindowModality(Qt::ApplicationModal);
            mb.exec();
        }
    });
    tb->addAction(m_translateAct);

    auto* resetTranslation = new QAction(QStringLiteral("Reset Translation Consent"), this);
    TrCmd::bindAction(resetTranslation, "tools.translate.reset", "contextmenu.translate");
    connect(resetTranslation, &QAction::triggered, this, [this] {
        GoogleAuth::resetConsent();
        QMessageBox::information(this, "Translation Reset",
            "Translation consent has been reset.\nClick Translate again to re-enable.");
    });
    // Chuot phai nut Translate → Reset Translation Consent (vi tri cu).
    if (auto* translateBtn = qobject_cast<QToolButton*>(tb->widgetForAction(m_translateAct))) {
        translateBtn->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(translateBtn, &QToolButton::customContextMenuRequested,
                this, [this, resetTranslation](const QPoint& pos) {
            QMenu m(this);
            m.addAction(resetTranslation);
            m.exec(qobject_cast<QWidget*>(sender())->mapToGlobal(pos));
        });
    }

    // ── TR-AG3: 3 tính năng = 3 NÚT, mỗi nút "xin đồng ý" y như nút Translate ──
    // Thay hộp Settings của TR-AG1 (owner: "Bỏ công tắc trong Settings … Mỗi tính
    // năng là 1 nút trên giao diện"). Chưa đồng ý ⇒ nút nằm phẳng, không cổng,
    // không tệp cấu hình, không chấm trạng thái.
    tb->addSeparator();
    makeExtButton(tb, ExtProtectOriginal);   // #4 — không ghi đè bản gốc
    // Dark mode
    // DE 28/12 muc 2: Dark Mode va About KHONG nam tren thanh cong cu nua (o 1280/1366 chung
    // lam "Edit PDF Pro" bi cat va roi vao "»"). Van la QAction dung chung qua TrCmd:
    // View ▸ Theme ▸ Dark va Help ▸ About.
    auto* darkAct = new QAction(QStringLiteral("Dark Mode"), this);
    darkAct->setCheckable(true);
    m_darkAct = darkAct;
    TrCmd::bindAction(darkAct, "view.theme.dark", "toolbar");
    connect(darkAct, &QAction::toggled, this, [this](bool on) {
        applyThemeModeAsync(on ? BrandTheme::Mode::Dark : BrandTheme::Mode::Light);
    });
    // Light (GIAO-DIEN-ADOBE §3: View ▸ Theme ▸ Light/Dark/High Contrast — khong dua len toolbar)
    TrCmd::declare("view.theme.light", "Light theme", "menu");
    m_lightAct = new QAction(QStringLiteral("Light"), this);
    m_lightAct->setCheckable(true);
    TrCmd::bindAction(m_lightAct, "view.theme.light", "menu");
    connect(m_lightAct, &QAction::toggled, this, [this](bool on) {
        if (on) applyThemeModeAsync(BrandTheme::Mode::Light);
    });

    // High Contrast (khong dua len toolbar)
    TrCmd::declare("view.theme.hc", "High Contrast theme", "menu");
    m_hcAct = new QAction(QStringLiteral("High Contrast"), this);
    m_hcAct->setCheckable(true);
    TrCmd::bindAction(m_hcAct, "view.theme.hc", "menu");
    connect(m_hcAct, &QAction::toggled, this, [this](bool on) {
        applyThemeModeAsync(on ? BrandTheme::Mode::HighContrast : BrandTheme::Mode::Light);
    });

    // About (DE 28/12 muc 2: khong con tren thanh cong cu, xem Help ▸ About)
    auto* aboutAct = new QAction(QStringLiteral("About"), this);
    connect(aboutAct, &QAction::triggered, this, [this] {
        AboutDialog dlg(m_darkMode, this);
        dlg.exec();
    });
    TrCmd::bindAction(aboutAct, "help.about", "toolbar");

    // Owner 28/12: bo nut Feedback khoi giao dien.
    tb->addSeparator();

    // Vong 18 (Z4 nhan viec Z2, loi 7/B4): Join + Share KHONG con nam tren thanh
    // cong cu — o 1280 chung roi vao "»" (k_overflow.png: 2 bieu tuong nguoi/chia se).
    // Tinh nang giu nguyen qua Help ▸ Join TorReader / Share TorReader (menu da co
    // san, dung chung QAction qua TrCmd) — khong mat tinh nang 2.4.3.
    QAction* shareAct = new QAction("Share app", this);
    connect(shareAct, &QAction::triggered, this, [this] {
        const QString url = QStringLiteral("https://torreader.cloud/#download");
        QDialog dlg(this);
        dlg.setWindowTitle("Share TorReader PDF");
        auto* lay = new QVBoxLayout(&dlg);
        lay->addWidget(new QLabel("Send this link to download TorReader PDF (free, portable):", &dlg));
        auto* edit = new QLineEdit(url, &dlg);
        edit->setReadOnly(true);
        edit->selectAll();
        edit->setMinimumWidth(340);
        lay->addWidget(edit);
        auto* row = new QHBoxLayout();
        auto* copyBtn = new QPushButton("Copy link", &dlg);
        auto* openBtn = new QPushButton("Open in browser", &dlg);
        auto* closeBtn = new QPushButton("Close", &dlg);
        row->addWidget(copyBtn); row->addWidget(openBtn); row->addStretch(); row->addWidget(closeBtn);
        lay->addLayout(row);

        // ── Ung ho du an ──────────────────────────────────────────────
        auto* line = new QFrame(&dlg);
        line->setObjectName("sidebarSep");
        line->setFrameShape(QFrame::HLine);
        line->setFrameShadow(QFrame::Plain);
        lay->addWidget(line);

        lay->addWidget(new QLabel("Support the project:", &dlg));
        auto* row2 = new QHBoxLayout();
        auto* xBtn  = new QPushButton("Follow on X", &dlg);
        auto* ghBtn = new QPushButton("Star on GitHub", &dlg);
        xBtn->setToolTip("Follow @FelixNgHuy on X (Twitter)");
        ghBtn->setToolTip("Give the project a star on GitHub — helps others find it");
        row2->addWidget(xBtn); row2->addWidget(ghBtn); row2->addStretch();
        lay->addLayout(row2);

        connect(xBtn, &QPushButton::clicked, &dlg, [] {
            QDesktopServices::openUrl(QUrl(QStringLiteral("https://x.com/FelixNgHuy")));
        });
        connect(ghBtn, &QPushButton::clicked, &dlg, [] {
            QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/FelixNgH/TorreaderPDF")));
        });

        connect(copyBtn, &QPushButton::clicked, &dlg, [this, url, copyBtn] {
            QGuiApplication::clipboard()->setText(url);
            copyBtn->setText("Copied!");
            if (statusBar()) showToast("Link copied to clipboard", 3000);
        });
        connect(openBtn, &QPushButton::clicked, &dlg, [url] { QDesktopServices::openUrl(QUrl(url)); });
        connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
        dlg.exec();
    });
    TrCmd::bindAction(shareAct, "help.share", "toolbar");

    // LOI_CHU_2510-2 (Z1): QToolBar het padding-ngang QSS (le vao margin doc) nen
    // lề PHAI phải tự lo — spacer 6px chốt mép, pill hover của nút cuối không dính cạnh.
    {
        auto* trailPad = new QWidget;
        trailPad->setFixedWidth(6);
        trailPad->setStyleSheet(QStringLiteral("background:transparent;"));
        tb->addWidget(trailPad);
    }

    // F1 opens AboutDialog → Shortcuts tab
    auto* f1Act = new QAction(this);
    f1Act->setShortcut(QKeySequence("F1"));
    connect(f1Act, &QAction::triggered, this, [this] {
        AboutDialog dlg(m_darkMode, this);
        dlg.showShortcutsTab();
        dlg.exec();
    });
    addAction(f1Act);
    f1Act->setText(QStringLiteral("Keyboard Shortcuts"));
    TrCmd::declare("help.about.f1", "About / Shortcuts", "shortcut", "F1");   // giu nguyen dong declare cu
    TrCmd::bindAction(f1Act, "help.about.f1", "shortcut");

    // ── UI-00: khai báo command ngữ cảnh (menu chuột phải dựng lúc bấm) ──
    // declare an toàn khi gọi nhiều lần (id trùng chỉ bổ sung where, không ghi đè Info đầu tiên).
    TrCmd::declare("edit.copytext", "Copy text", "contextmenu.page");
    TrCmd::declare("ocr.page", "Recognize text on this page", "contextmenu.page");
    TrCmd::declare("ocr.all", "Recognize text on all pages", "contextmenu.page");
    TrCmd::declare("markup.edittext", "Edit text…", "contextmenu.page");
    TrCmd::declare("markup.properties", "Properties…", "contextmenu.page");
    TrCmd::declare("markup.delete", "Delete", "contextmenu.page");
    TrCmd::declare("page.insert_before", "Insert Pages from File… > Before This Page", "contextmenu.thumbnail");
    TrCmd::declare("page.insert_after", "Insert Pages from File… > After This Page", "contextmenu.thumbnail");
    TrCmd::declare("page.delete", "Delete Page…", "contextmenu.thumbnail");
    TrCmd::declare("page.extract", "Extract to New File…", "contextmenu.thumbnail");
    TrCmd::declare("page.sendtab", "Send to Tab ▸", "contextmenu.thumbnail");
    TrCmd::declare("tools.translate.reset", "Reset Translation Consent", "contextmenu.translate");

    // DB-01: chua mo tep thi cac nut can tai lieu bi lam mo (khong co nut "bam duoc ma khong lam gi").
    m_needDocActs << saveAct << printAct << fitAct << m_selectTextAct << m_handAct
                  << m_viewQualityAct << m_viewFastAct << m_findTbAct << extractAct << signAct
                  << m_commentToggleAct;
    for (QAction* a : m_needDocActs) if (a) a->setEnabled(false);
}

// ── TR-A1 — Feedback dialog ────────────────────────────────────────────────
// Non-blocking show() (no nested exec loop): the main window stays responsive
// while the user records it, and hidden acceptance probes can drive the dialog.
// Nothing network-related happens until this is called — i.e. until the user
// actually clicks the Feedback button.
void MainWindow::openFeedbackDialog()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral(
        "https://discord.com/channels/1571703423479320606/1571704630105342013")));
}

void MainWindow::setupCommentBar() {
    // DB-01: thanh Comment nam TRONG vung noi dung (rightPanel), khong chiem ngang rail trai/phai.
    m_commentBar = new QToolBar("Comment", this);
    m_commentBar->setObjectName("commentBar");
    m_commentBar->setMovable(false);
    m_commentBar->setFloatable(false);
    m_commentBar->setIconSize(QSize(20, 20));
    m_commentBar->setToolButtonStyle(Qt::ToolButtonIconOnly);

    m_commentGroup = new QActionGroup(this);
    m_commentGroup->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);

    struct CmdDef { int id; const char* cmdId; const char* text; const char* tooltip; const char* key; };
    static const CmdDef kCmds[] = {
        {7, "markup.text",  "Text",  "Add text  (T)",  "T"},
        {2, "markup.line",  "Line",  "Line  (L)",      "L"},
        {3, "markup.arrow", "Arrow", "Arrow",          ""},
        {4, "markup.rect",  "Rectangle", "Rectangle  (R)", "R"},
        {5, "markup.ellipse","Ellipse","Ellipse  (E)",  "E"},
        {6, "markup.cloud", "Cloud", "Cloud  (C)",     "C"},
        {8, "markup.freehand","Draw", "Draw freehand  (D)", "D"},
        {9, "markup.highlight","Highlight","Highlight  (K)", "K"},
    };
    for (const auto& d : kCmds) {
        QAction* a = m_commentBar->addAction(QString::fromLatin1(d.text));
        a->setCheckable(true);
        a->setToolTip(QString::fromLatin1(d.tooltip));
        if (d.key && d.key[0] != '\0') {
            a->setShortcut(QKeySequence(QString::fromLatin1(d.key)));
            a->setShortcutContext(Qt::ApplicationShortcut);
        }
        m_commentGroup->addAction(a);
        m_commentActs.insert(d.id, a);
        TrCmd::bindAction(a, QString::fromLatin1(d.cmdId), "commentbar");
        connect(a, &QAction::triggered, this, [this, d, a] {
            if (m_thumbPanel) m_thumbPanel->activateToolFromGrid(a->isChecked() ? d.id : 0);
        });
    }
    m_commentBar->addSeparator();
    QAction* img = m_commentBar->addAction("Image");
    img->setToolTip("Insert image");
    TrCmd::bindAction(img, "markup.image", "commentbar");
    connect(img, &QAction::triggered, this, &MainWindow::onInsertImage);
    m_commentActs.insert(100, img);

    // GIAO-DIEN-ADOBE §4.3 (vong 42): mau · day · mo NGAY TREN thanh Comment — keo
    // dung trang thai voi khoi "Markup style" cua panel trai (mot nguon chan ly,
    // khong them state thu 2). Chua sync gia tri dau o day vi setupCommentBar chay
    // TRUOC khi tao ThumbnailPanel — syncCommentInlineFromPanel lam viec do khi bar mo.
    m_commentBar->addSeparator();
    m_commentColorBtn = new QPushButton(m_commentBar);
    m_commentColorBtn->setObjectName("commentSwatch");
    m_commentColorBtn->setFixedSize(20, 20);
    m_commentColorBtn->setToolTip(QStringLiteral("Markup color"));
    m_commentBar->addWidget(m_commentColorBtn);
    connect(m_commentColorBtn, &QPushButton::clicked, this, [this]{
        if (!m_thumbPanel) return;
        const QColor c = QColorDialog::getColor(m_thumbPanel->annotColor(), this, "Markup color");
        if (c.isValid()) m_thumbPanel->setAnnotColor(c);
    });

    m_commentWidthCombo = new QComboBox(m_commentBar);
    m_commentWidthCombo->setObjectName("commentWidth");
    m_commentWidthCombo->addItems({"1 px", "2 px", "3 px", "4 px", "5 px", "6 px",
                                   "8 px", "10 px", "12 px", "16 px", "20 px", "24 px"});
    m_commentWidthCombo->setToolTip(QStringLiteral("Line width"));
    { QFont mf(BrandTheme::monoFamily()); mf.setPixelSize(12);
      m_commentWidthCombo->setFont(mf);
      if (m_commentWidthCombo->lineEdit()) m_commentWidthCombo->lineEdit()->setFont(mf); }
    m_commentBar->addWidget(m_commentWidthCombo);
    connect(m_commentWidthCombo, &QComboBox::currentIndexChanged, this, [this](int i){
        if (!m_thumbPanel || i < 0) return;
        static const double kVals[] = { 1,2,3,4,5,6,8,10,12,16,20,24 };
        m_thumbPanel->setAnnotWidth(kVals[qBound(0, i, 11)]);
    });

    m_commentOpacityCombo = new QComboBox(m_commentBar);
    m_commentOpacityCombo->setObjectName("commentOpacity");
    m_commentOpacityCombo->addItems({"25%", "50%", "75%", "100%"});
    m_commentOpacityCombo->setToolTip(QStringLiteral("Fill opacity"));
    { QFont mf(BrandTheme::monoFamily()); mf.setPixelSize(12);
      m_commentOpacityCombo->setFont(mf);
      if (m_commentOpacityCombo->lineEdit()) m_commentOpacityCombo->lineEdit()->setFont(mf); }
    m_commentBar->addWidget(m_commentOpacityCombo);
    connect(m_commentOpacityCombo, &QComboBox::currentIndexChanged, this, [this](int i){
        if (!m_thumbPanel || i < 0) return;
        static const int kPct[] = {25, 50, 75, 100};
        m_thumbPanel->setAnnotFillOpacity(kPct[qBound(0, i, 3)]);
    });

    // Goi y theo cong cu dang chon (can phai) + nut Close nam CHUNG mot widget gian no:
    // goi y co the thu hep/cat bot (Ignored + elide) nen Close luon hien, khong bi
    // dau `>` cua QToolBar nuot khi dock Comments keo rong (B5-CLOSE-OVERFLOW).
    auto* tail = new QWidget(m_commentBar);
    tail->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    // Selector theo ID: khai bao tran "background:transparent;" lan xuong con VA vao tooltip cua nut Close
    // (QToolTip ke thua stylesheet cua widget) => nen tooltip den thui, chu khong doc duoc (UX_THAT r16).
    tail->setObjectName(QStringLiteral("commentTail"));
    tail->setStyleSheet(QStringLiteral("QWidget#commentTail { background:transparent; }"));
    auto* tl = new QHBoxLayout(tail);
    tl->setContentsMargins(0, 0, 0, 0);
    tl->setSpacing(0);
    m_commentHintLabel = new ElidedHintLabel(tail);
    m_commentHintLabel->setObjectName("commentHint");
    m_commentHintLabel->setStyleSheet(QStringLiteral("background:transparent; color:%1; font-size:12px; padding-right:8px;")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    m_commentHintLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_commentHintLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    tl->addWidget(m_commentHintLabel, 1);

    // B5 (SPEC_DC): nut Close ben phai thanh Comment — an hang thu 2 + panel
    // Comments, ve che do doc.
    auto* closeBtn = new QToolButton(tail);
    closeBtn->setObjectName(QStringLiteral("commentClose"));
    closeBtn->setIcon(BrandTheme::icon(QStringLiteral("x")));
    closeBtn->setIconSize(QSize(18, 18));
    closeBtn->setFixedSize(28, 28);
    closeBtn->setAutoRaise(true);
    closeBtn->setToolTip(QStringLiteral("Close comment tools"));
    tl->addWidget(closeBtn);
    m_commentBar->addWidget(tail);
    connect(closeBtn, &QToolButton::clicked, this, [this] {
        if (m_commentToggleAct) m_commentToggleAct->setChecked(false);
    });

    m_commentBar->setVisible(false);
}

// GIAO-DIEN-ADOBE §4.3: do swatch/cỡ/mo tren thanh Comment theo khoi "Markup style"
// (panel trai). QSignalBlocker de khong quay lai setter cua panel (vo han).
void MainWindow::syncCommentInlineFromPanel() {
    if (!m_thumbPanel) return;
    if (m_commentColorBtn) {
        const QColor c = m_thumbPanel->annotColor();
        m_commentColorBtn->setStyleSheet(
            QStringLiteral("QPushButton { background:%1; border:1px solid %2; border-radius:10px; padding:0; min-width:20px; max-width:20px; min-height:20px; max-height:20px; }"
                           "QPushButton:hover { border:1px solid %3; }")
                .arg(c.name(), BrandTheme::qssColor(BrandTheme::tokens().border),
                     BrandTheme::qssColor(BrandTheme::tokens().focus)));
    }
    if (m_commentWidthCombo && m_thumbPanel->sizeCombo()) {
        QSignalBlocker b(m_commentWidthCombo);
        m_commentWidthCombo->setCurrentIndex(m_thumbPanel->sizeCombo()->currentIndex());
    }
    if (m_commentOpacityCombo) {
        QSignalBlocker b(m_commentOpacityCombo);
        const int pct = m_thumbPanel->annotFillOpacity();
        m_commentOpacityCombo->setCurrentIndex(pct <= 25 ? 0 : pct <= 50 ? 1 : pct <= 75 ? 2 : 3);
    }
}

// DB-01: thanh Comment dung vi tri theo che do xem.
//  - Fast: nam giua thanh tab va khung xem lien tuc (trong rightLayout).
//  - Quality: trang nam TRONG QTabWidget nen thanh phai nam ngay duoi thanh tab, trong
//    chinh m_docTabs, va vung trang bi day xuong bang `pane margin-top`.
void MainWindow::placeCommentBar() {
    if (!m_commentBar || !m_docTabs) return;
    syncCommentInlineFromPanel();   // vong 42: gia tri dau cua mau·day·mo theo panel
    auto* t = currentTab();
    const bool open = t && t->doc && t->doc->isOpen();
    const bool wantVis = open && m_commentToggleAct && m_commentToggleAct->isChecked();
    // B5 (Z4): dong DOCK PHAI khi tat che do Comment hoac het tai lieu mo. Con o
    // tab Home/Tools (con tep, che do con bat) thi GIU dock — quay lai tab tep la dung vi tri cu.
    // TR-AI1: khi sidebar AI đang mở thì khung bên phải thuộc về AI — không đóng.
    if (m_commentsDock && m_commentsDock->isVisible()
        && (m_openDocs.isEmpty() || !m_commentToggleAct->isChecked()))
        setCommentsDockOpen(false);
    auto* hostLayout = qobject_cast<QVBoxLayout*>(m_docTabs->parentWidget() ? m_docTabs->parentWidget()->layout() : nullptr);
    const bool inQuality = wantVis && !m_fastMode;
    if (inQuality) {
        if (m_commentBar->parentWidget() != m_docTabs) {
            if (hostLayout) hostLayout->removeWidget(m_commentBar);
            m_commentBar->setParent(m_docTabs);
        }
        const int bh = qMax(40, m_commentBar->sizeHint().height());
        const QString qss = QStringLiteral("QTabWidget::pane { margin-top:%1px; }").arg(bh);
        if (m_docTabs->styleSheet() != qss) m_docTabs->setStyleSheet(qss);
        const int y = m_docTabs->tabBar()->geometry().bottom() + 1;
        m_commentBar->setGeometry(0, y, m_docTabs->width(), bh);
        m_commentBar->show();
        m_commentBar->raise();
    } else {
        if (m_commentBar->parentWidget() == m_docTabs) {
            m_commentBar->setParent(m_docTabs->parentWidget());
            if (hostLayout) hostLayout->insertWidget(hostLayout->indexOf(m_docTabs) + 1, m_commentBar);
        }
        if (!m_docTabs->styleSheet().isEmpty()) m_docTabs->setStyleSheet(QString());
        m_commentBar->setVisible(wantVis);
        // B5 (Z4, vong 16): khi hang Comment HIEN o che do Fast ma docTabs van giu
        // chieu dai toan phan (vua roi khoi tab Home/Tools — applyWelcomeVisibility
        // cua vong 17b bi gate chua chay) thi bar bi day xuong day. Khoi phuc chieu
        // cao thanh tab (idempotent) — CHI khi bar thuc su hien va tab tep hien hanh.
        if (wantVis && m_fastMode && open
            && m_docTabs->maximumHeight() > m_docTabs->tabBar()->sizeHint().height() + 8)
            applyWelcomeVisibility();
    }
}

// ── B5 (Z4, spec Adobe DC): mo/dong DOCK PHAI chua danh sach Comments ────────
// ON  : widget Comments cua ThumbnailPanel doi cha sang dock phai (280px) — moi
//       ket noi/su kien giu nguyen vi no van la cung mot widget, khong nhan ban.
// OFF : tra ve panel trai (o stack idx 2), dong dock.
void MainWindow::setCommentsDockOpen(bool on) {
    if (!m_thumbPanel || !m_commentsDock || !m_commentsDockLay) return;
    QWidget* panel = m_thumbPanel->commentsPanelWidget();
    if (!panel) return;
    QWidget* host = m_commentsHost ? static_cast<QWidget*>(m_commentsHost)
                                   : static_cast<QWidget*>(m_commentsDock);
    QLayout* hostLay = m_commentsHostLay ? static_cast<QLayout*>(m_commentsHostLay)
                                         : static_cast<QLayout*>(m_commentsDockLay);
    if (on) {
        if (panel->parentWidget() != host) {
            panel->setParent(nullptr);
            hostLay->addWidget(panel);             // reparent + hien trong dock
        }
        panel->show();   // B5: panel dang an tu luc tra ve panel trai — phai show
        m_thumbPanel->setCommentsDetached(true);
        m_commentsDock->show();
        // TR-AI1: tab Comments là trang 0 của stack; mở dock ⇒ hiện đúng tab đó.
        if (m_dockStack && m_commentsHost)
            m_dockStack->setCurrentWidget(m_commentsHost);
        if (m_dockTabs && m_dockTabs->currentIndex() != 0) {
            QSignalBlocker b(m_dockTabs);
            m_dockTabs->setCurrentIndex(0);
        }
        if (m_rightSplit) {   // DB-GD v7: ap lai do rong da keo (mac dinh 280)
            const int dw = qBound(220, QSettings().value(QStringLiteral("ui/commentsDockWidth"), 280).toInt(), 480);
            const int tot = m_rightSplit->width();
            if (tot > 440) m_rightSplit->setSizes({tot - dw, dw});
        }
        // Duong nap LAZY cua danh sach Comments truoc day chay khi rail chuyen sang
        // trang idx 2 — bay gio rail khong con chuyen nua, nen tu goi o day.
        onCommentsRequested();
    } else {
        if (panel->parentWidget() != m_thumbPanel) {
            panel->setParent(m_thumbPanel);
            panel->hide();
        }
        m_thumbPanel->setCommentsDetached(false);
        m_commentsDock->hide();
        // Rail trai khong duoc de o trang Comments (bay gio la o trong).
        m_thumbPanel->ensureCommentsHome();
    }
}

void MainWindow::syncCommentBar(int toolId) {
    if (!m_commentGroup) return;
    // DB-01: chon cong cu markup (phim tat T/L/R... hoac luoi) -> tu mo thanh Comment.
    if (toolId >= 2 && toolId <= 9 && m_commentToggleAct && !m_commentToggleAct->isChecked())
        m_commentToggleAct->setChecked(true);
    {
        QSignalBlocker bg(m_commentGroup);
        if (auto* c = m_commentGroup->checkedAction()) c->setChecked(false);
    }
    for (auto it = m_commentActs.constBegin(); it != m_commentActs.constEnd(); ++it) {
        if (it.key() == 100) continue;
        QAction* a = it.value();
        QSignalBlocker b(a);
        a->setChecked(it.key() == toolId);
    }
    if (m_handAct) {
        QSignalBlocker b(m_handAct);
        m_handAct->setChecked(toolId == 0);
    }
    if (m_commentHintLabel) {
        QString h;
        switch (toolId) {
        case 2: case 3: h = QStringLiteral("Drag to draw  \u00B7  Shift: constrain angle  \u00B7  Esc: done"); break;
        case 4: case 5: h = QStringLiteral("Drag to draw  \u00B7  Shift: square / circle  \u00B7  Esc: done"); break;
        case 6: h = QStringLiteral("Drag to draw a cloud  \u00B7  Esc: done"); break;
        case 7: h = QStringLiteral("Click to place text  \u00B7  Esc: done"); break;
        case 8: h = QStringLiteral("Hold and drag to draw  \u00B7  Esc: done"); break;
        case 9: h = QStringLiteral("Drag across text to highlight  \u00B7  Esc: done"); break;
        default: h = QStringLiteral("Pick a tool, then click or drag on the page"); break;
        }
        m_commentHintLabel->setText(h);
    }
}

void MainWindow::setupMenuBar() {
    auto act = [](const char* id) -> QAction* {
        for (const QPointer<QObject>& p : TrCmd::targetsOf(QString::fromLatin1(id)))
            if (auto* a = qobject_cast<QAction*>(p.data())) return a;
        return nullptr;
    };
    auto addShared = [&](QMenu* m, const char* id) {   // dung CHUNG QAction voi toolbar / phim tat
        if (QAction* a = act(id)) m->addAction(a);
    };

    QMenuBar* mb = menuBar();
    mb->setNativeMenuBar(false);
    mb->show();

    // File
    {
        QMenu* m = mb->addMenu(QStringLiteral("&File"));
        // SPEC_PDF_UI_ADOBE §3: tim action theo id de doi ten/ghim lai (menu dung chung object voi toolbar)
        auto act_for = [](const char* id) -> QAction* {
            for (const QPointer<QObject>& p : TrCmd::targetsOf(QString::fromLatin1(id)))
                if (auto* a = qobject_cast<QAction*>(p.data())) return a;
            return nullptr;
        };
        addShared(m, "file.open");
        addShared(m, "file.save");
        addShared(m, "file.saveas");
        m->addSeparator();
        addShared(m, "file.print");
        m->addSeparator();
        // SPEC_PDF_UI_ADOBE §3: File ▸ Combine Files… · File ▸ Export ▸ Extract All Pages…
        // Vong 42 (verifier vong 8): phai addAction(aMerge) — lan truoc chi doi TEN action
        // ma khong gim vao menu nen "Combine Files…" khong hien, Ctrl+M khong co moc menu.
        if (QAction* aMerge = act_for("org.merge")) {
            aMerge->setText(QStringLiteral("Combine Files…"));
            m->addAction(aMerge);
        } else {
            addShared(m, "org.merge");
        }
        if (QAction* aEx = act_for("org.extractall")) aEx->setText(QStringLiteral("Extract All Pages…"));
        if (QAction* aEx2 = act_for("org.extractall")) {
            QMenu* ex = m->addMenu(QStringLiteral("Export"));
            ex->addAction(aEx2);
        } else {
            addShared(m, "org.extractall");
        }
        // B2 (SPEC_DC 24/10): File ▸ Properties… (Ctrl+D) — thay khoi "Document" panel trai
        TrCmd::declare("file.properties", "Properties", "menu", "Ctrl+D");
        auto* propAct = new QAction(QStringLiteral("Properties…"), this);
        connect(propAct, &QAction::triggered, this, &MainWindow::onFileProperties);
        TrCmd::bindAction(propAct, "file.properties", "menu");
        propAct->setShortcut(QKeySequence("Ctrl+D"));
        propAct->setShortcutContext(Qt::ApplicationShortcut);
        m->addAction(propAct);
        m->addSeparator();

        TrCmd::declare("file.close", "Close Tab", "menu");
        auto* closeAct = new QAction(QStringLiteral("Close Tab"), this);
        connect(closeAct, &QAction::triggered, this, [this]{
            if (m_docTabs && m_docTabs->count() > 0) onTabClose(m_docTabs->currentIndex());
        });
        TrCmd::bindAction(closeAct, "file.close", "menu");
        closeAct->setShortcut(QKeySequence("Ctrl+W"));
        closeAct->setShortcutContext(Qt::ApplicationShortcut);
        m->addAction(closeAct);

        TrCmd::declare("file.exit", "Exit", "menu");
        auto* exitAct = new QAction(QStringLiteral("Exit"), this);
        connect(exitAct, &QAction::triggered, this, [this]{ close(); });
        TrCmd::bindAction(exitAct, "file.exit", "menu");
        m->addAction(exitAct);
    }

    // Edit
    {
        QMenu* m = mb->addMenu(QStringLiteral("&Edit"));
        m->setObjectName(QStringLiteral("mainEditMenu"));
        addShared(m, "edit.undo");
        addShared(m, "edit.redo");
        m->addSeparator();
        addShared(m, "edit.copytext");
        addShared(m, "edit.selectall");
        QMenu* markupMenu = m->addMenu(QStringLiteral("Markup"));
        auto addMarkup = [this, markupMenu](const char* id, const QString& title,
                                          std::function<void(int, int)> run) {
            auto* a = new QAction(title, this);
            TrCmd::bindAction(a, QString::fromLatin1(id), "menu, contextmenu.page");
            connect(a, &QAction::triggered, this, [this, run] {
                if (!AnnotDeletePolicy::actionAllowed(probeContinuousVisible(),
                        property("contentEditActive").toBool(), m_selPage >= 0 && m_selIdx >= 0)) return;
                run(m_selPage, m_selIdx);
            });
            a->setEnabled(false);
            markupMenu->addAction(a);
            return a;
        };
        auto* editMarkup = addMarkup("markup.edittext", QStringLiteral("Edit text…"),
            [this](int page, int idx) { editSelectedAnnot(page, idx); });
        auto* propertiesMarkup = addMarkup("markup.properties", QStringLiteral("Properties…"),
            [this](int page, int idx) { showAnnotProperties(page, idx); });
        auto* deleteMarkup = addMarkup("markup.delete", QStringLiteral("Delete"),
            [this](int page, int idx) { deleteSelectedAnnot(page, idx); });
        connect(markupMenu, &QMenu::aboutToShow, this, [this, editMarkup, propertiesMarkup, deleteMarkup] {
            bool selected = false;
            QString type;
            const bool markupActionOk = AnnotDeletePolicy::actionAllowed(probeContinuousVisible(),
                property("contentEditActive").toBool(), m_selPage >= 0 && m_selIdx >= 0);
            if (auto* t = currentTab(); t && t->annotMgr && markupActionOk) {
                bool ok = false;
                const auto& list = annotsForPage(t, m_selPage, &ok);
                selected = ok && m_selIdx < list.size();
                if (selected) type = list[m_selIdx].type;
            }
            // CEO 14/12: Continuous chi cho Delete; Edit text/Properties van chi o Single.
            const bool cont = probeContinuousVisible();
            propertiesMarkup->setEnabled(selected && !cont);
            deleteMarkup->setEnabled(selected);
            editMarkup->setEnabled(selected && !cont && (type == QLatin1String("FreeText") || type == QLatin1String("Note")));
        });
        m->addSeparator();
        // SPEC_PDF_UI_ADOBE §3: Edit ▸ Pages (loi vao page.* hien co — khong tinh nang moi)
        // Vong 42 (verifier vong 8): 4 muc menu truoc day cmd="" — gim vao id page.* da
        // declare o tren (A1: moi control = mot command, parity khong con lo hong).
        {
            QMenu* pg = m->addMenu(QStringLiteral("Pages"));
            QMenu* insMenu = pg->addMenu(QStringLiteral("Insert Pages from File…"));
            auto* insBefore = new QAction(QStringLiteral("Before Current Page"), this);
            connect(insBefore, &QAction::triggered, this, [this]{
                auto* t = currentTab(); if (!t || !t->doc || !t->doc->isOpen()) return;
                pageInsertFromFile(t->currentPage);
            });
            TrCmd::bindAction(insBefore, "page.insert_before", "menu");
            insMenu->addAction(insBefore);
            auto* insAfter = new QAction(QStringLiteral("After Current Page"), this);
            connect(insAfter, &QAction::triggered, this, [this]{
                auto* t = currentTab(); if (!t || !t->doc || !t->doc->isOpen()) return;
                pageInsertFromFile(t->currentPage + 1);
            });
            TrCmd::bindAction(insAfter, "page.insert_after", "menu");
            insMenu->addAction(insAfter);
            auto* delAct = new QAction(QStringLiteral("Delete Page…"), this);
            connect(delAct, &QAction::triggered, this, [this]{
                auto* t = currentTab(); if (!t || !t->doc || !t->doc->isOpen()) return; pageDeleteAt(t->currentPage);
            });
            TrCmd::bindAction(delAct, "page.delete", "menu");
            pg->addAction(delAct);
            auto* extAct = new QAction(QStringLiteral("Extract to New File…"), this);
            connect(extAct, &QAction::triggered, this, [this]{
                auto* t = currentTab(); if (!t || !t->doc || !t->doc->isOpen()) return; pageExtractAt(t->currentPage);
            });
            TrCmd::bindAction(extAct, "page.extract", "menu");
            pg->addAction(extAct);
            auto* sendAct = new QAction(QStringLiteral("Send to Tab ▸"), this);
            connect(sendAct, &QAction::triggered, this, [this]{
                auto* t = currentTab(); if (!t || !t->doc || !t->doc->isOpen()) return; showThumbnailContextMenu(t->currentPage, QCursor::pos());
            });
            TrCmd::bindAction(sendAct, "page.sendtab", "menu");
            pg->addAction(sendAct);
        }
        addShared(m, "view.select");
        m->addSeparator();
        addShared(m, "search.find");
        // Vong 42 (verifier vong 8): muc Find trong menu khong hien Ctrl+F — action
        // duoc gim vao menu (addShared lay target dau cua search.find) chua co shortcut.
        // Z4-fix: KHONG gan Ctrl+F khi da co action khac cua cung lenh mang phim nay
        // (2 action cung Ctrl+F => "Ambiguous shortcut overload" => Ctrl+F khong chay).
        if (QAction* fa = act("search.find")) {
            bool taken = false;
            for (const auto& p2 : TrCmd::targetsOf(QStringLiteral("search.find")))
                if (auto* a2 = qobject_cast<QAction*>(p2.data()); a2 && a2 != fa
                    && a2->shortcut() == QKeySequence("Ctrl+F")) { taken = true; break; }
            if (!taken && fa->shortcut().isEmpty())
                fa->setShortcut(QKeySequence("Ctrl+F"));
        }
        addShared(m, "search.findnext");
        addShared(m, "search.findprev");
        m->addSeparator();
        addShared(m, "tools.translate");
    }

    // View
    {
        QMenu* m = mb->addMenu(QStringLiteral("&View"));
        QMenu* vm = m->addMenu(QStringLiteral("Viewing Mode"));
        addShared(vm, "view.mode.fast");
        addShared(vm, "view.mode.quality");
        m->addSeparator();
        addShared(m, "view.zoom.fit");
        {
            QMenu* rm = m->addMenu(QStringLiteral("Rotate View"));
            addShared(rm, "view.rotate.cw");
            addShared(rm, "view.rotate.ccw");
            rm->menuAction()->setVisible(false);   // owner 30/11: bo tinh nang xoay
        }

        // ── TR-T2: hai trang canh nhau ──────────────────────────────────────
        m->addSeparator();
        m_twoUpAct = new QAction(QStringLiteral("Two Pages Side by Side"), this);
        m_twoUpAct->setCheckable(true);
        m_twoUpAct->setToolTip(QStringLiteral(
            "Show pages 1+2, 3+4, … on one row (fast viewing mode only)"));
        connect(m_twoUpAct, &QAction::toggled, this, [this](bool on) {
            if (on && !m_fastMode) TrCmd::run(QStringLiteral("view.mode.fast"));
            if (m_continuousView) m_continuousView->setTwoUp(on);
            showToast(on ? QStringLiteral("Two pages side by side.")
                         : QStringLiteral("One page at a time."),
                      2500);
        });
        m->addAction(m_twoUpAct);

        // ── TR-T2: bảng lệnh Ctrl+K ─────────────────────────────────────────
        auto* palAct = new QAction(QStringLiteral("Command Palette…"), this);
        palAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
        palAct->setShortcutContext(Qt::ApplicationShortcut);
        connect(palAct, &QAction::triggered, this, [this] { showCommandPalette(); });
        m->addAction(palAct);

        auto* zoomInAct = new QAction(QStringLiteral("Zoom In"), this);
        connect(zoomInAct, &QAction::triggered, this, []{
            TrCmd::run(QStringLiteral("view.zoom.in"));
        });
        zoomInAct->setProperty("cmdId", "view.zoom.in");
        zoomInAct->setObjectName("cmd.view.zoom.in.menu");
        zoomInAct->setShortcuts({QKeySequence("Ctrl+="), QKeySequence("Ctrl++")});
        zoomInAct->setShortcutContext(Qt::ApplicationShortcut);
        m->addAction(zoomInAct);

        auto* zoomOutAct = new QAction(QStringLiteral("Zoom Out"), this);
        connect(zoomOutAct, &QAction::triggered, this, []{
            TrCmd::run(QStringLiteral("view.zoom.out"));
        });
        zoomOutAct->setProperty("cmdId", "view.zoom.out");
        zoomOutAct->setObjectName("cmd.view.zoom.out.menu");
        zoomOutAct->setShortcut(QKeySequence("Ctrl+-"));
        zoomOutAct->setShortcutContext(Qt::ApplicationShortcut);
        m->addAction(zoomOutAct);

        TrCmd::declare("view.zoom.actual", "Actual Size", "menu");
        auto* actualSizeAct = new QAction(QStringLiteral("Actual Size"), this);
        connect(actualSizeAct, &QAction::triggered, this, [this]{
            if (auto* t = currentTab()) {
                if (t->doc && t->doc->isOpen()) onZoomChanged(1.0);
            }
        });
        actualSizeAct->setProperty("cmdId", "view.zoom.actual");
        actualSizeAct->setObjectName("cmd.view.zoom.actual.menu");
        actualSizeAct->setShortcut(QKeySequence("Ctrl+1"));
        actualSizeAct->setShortcutContext(Qt::ApplicationShortcut);
        TrCmd::bindAction(actualSizeAct, "view.zoom.actual", "menu");
        m->addAction(actualSizeAct);

        TrCmd::declare("view.zoom.fitwidth", "Fit Width", "menu");
        auto* fitWidthAct = new QAction(QStringLiteral("Fit Width"), this);
        connect(fitWidthAct, &QAction::triggered, this, [this]{
            auto* t = currentTab();
            if (!t || !t->doc || !t->doc->isOpen()) return;
            auto sz = t->doc->pageSize(t->currentPage);
            if (sz.isEmpty()) return;
            if (m_fastMode && m_continuousView) {
                m_continuousView->setZoom(qBound(0.1, (m_continuousView->viewport()->width() - 40.0) / sz.width(), 10.0));
                m_continuousView->centerPageHorizontally(t->currentPage);
            } else if (t->view) {
                onZoomChanged(static_cast<double>(t->view->width()) / sz.width());
                t->view->centerPage();
            }
        });
        fitWidthAct->setProperty("cmdId", "view.zoom.fitwidth");
        fitWidthAct->setObjectName("cmd.view.zoom.fitwidth.menu");
        fitWidthAct->setShortcut(QKeySequence("Ctrl+2"));
        fitWidthAct->setShortcutContext(Qt::ApplicationShortcut);
        TrCmd::bindAction(fitWidthAct, "view.zoom.fitwidth", "menu");
        m->addAction(fitWidthAct);

        m->addSeparator();
        {   // Go To: gom 4 lenh nav.* (cac QShortcut van giu phim tat; day la ban menu goi cung ham onPageChanged)
            QMenu* gm = m->addMenu(QStringLiteral("Go To"));
            auto addNav = [&](const char* id, const QString& text, std::function<int(DocTab*)> target, const QKeySequence& key = QKeySequence()) {
                auto* a = new QAction(text, this);
                connect(a, &QAction::triggered, this, [this, target]{
                    if (auto* t = currentTab()) {
                        if (!t->doc || t->doc->pageCount() <= 0) return;
                        const int n = target(t);
                        if (n != t->currentPage) onPageChanged(n);
                    }
                });
                if (!key.isEmpty()) {
                    a->setShortcut(key);
                    a->setShortcutContext(Qt::ApplicationShortcut);
                }
                a->setProperty("cmdId", QString::fromLatin1(id));
                a->setObjectName(QStringLiteral("cmd.%1.menu").arg(QString::fromLatin1(id)));
                TrCmd::bindAction(a, QString::fromLatin1(id), QStringLiteral("menu"));
                gm->addAction(a);
            };
            addNav("nav.first", QStringLiteral("First Page"),    [](DocTab*)   { return 0; }, QKeySequence(Qt::Key_Home));
            addNav("nav.prev",  QStringLiteral("Previous Page"), [](DocTab* t) { return qMax(t->currentPage - 1, 0); });
            addNav("nav.next",  QStringLiteral("Next Page"),     [](DocTab* t) { return qMin(t->currentPage + 1, t->doc->pageCount() - 1); });
            addNav("nav.last",  QStringLiteral("Last Page"),     [](DocTab* t) { return t->doc->pageCount() - 1; }, QKeySequence(Qt::Key_End));

            TrCmd::declare("nav.gotopage", "Go to Page…", "menu");
            auto* goPageAct = new QAction(QStringLiteral("Go to Page…"), this);
            connect(goPageAct, &QAction::triggered, this, [this]{
                if (m_pageEdit && m_pageEdit->isEnabled()) {
                    m_pageEdit->setFocus();
                    m_pageEdit->selectAll();
                }
            });
            goPageAct->setProperty("cmdId", "nav.gotopage");
            goPageAct->setObjectName("cmd.nav.gotopage.menu");
            goPageAct->setShortcut(QKeySequence("Ctrl+Shift+N"));
            goPageAct->setShortcutContext(Qt::ApplicationShortcut);
            TrCmd::bindAction(goPageAct, "nav.gotopage", "menu");
            gm->addAction(goPageAct);
        }
        {   // Side Panels: moi muc bam vao nut tab sidebar da dang ky (TrCmd::run luc bam, nen khong can nut ton tai luc dung menu)
            QMenu* pm = m->addMenu(QStringLiteral("Side Panels"));
            struct P { const char* id; const char* text; };
            const P panels[] = {
                {"sidebar.tab.thumbnails", "Page Thumbnails"}, {"sidebar.tab.bookmarks", "Bookmarks"},
                {"sidebar.tab.comments", "Comments"}, {"sidebar.tab.properties", "Properties"},
                {"sidebar.tab.search", "Search"}, {"sidebar.tab.ocr", "OCR"},
                {"sidebar.tab.signatures", "Signatures"},
            };
            for (const P& p : panels) {
                auto* a = new QAction(QString::fromLatin1(p.text), this);
                const QString id = QString::fromLatin1(p.id);
                connect(a, &QAction::triggered, this, [id]{ TrCmd::run(id); });
                a->setProperty("cmdId", id);
                a->setObjectName(QStringLiteral("cmd.%1.menu").arg(id));
                pm->addAction(a);
            }
            // SPEC_PDF_UI_ADOBE §3: Show/Hide ▸ Comment Toolbar (toggle da co tren toolbar)
            if (m_commentToggleAct) pm->addAction(m_commentToggleAct);
        }
        {   // F4: Navigation Pane (panel trai: rail + thumbnail...) - nho trang thai trong ui/navPaneOpen
            TrCmd::declare("view.navpane", "Navigation Pane", "menu", "F4");
            auto* navPaneAct = new QAction(QStringLiteral("Navigation Pane"), this);
            navPaneAct->setCheckable(true);
            navPaneAct->setChecked(true);
            navPaneAct->setShortcut(QKeySequence(Qt::Key_F4));
            navPaneAct->setShortcutContext(Qt::ApplicationShortcut);
            TrCmd::bindAction(navPaneAct, "view.navpane", "menu");
            connect(navPaneAct, &QAction::toggled, this, [this](bool on) {
                if (!m_thumbPanel) return;
                m_thumbPanel->setVisible(on);
                QSettings().setValue(QStringLiteral("ui/navPaneOpen"), on);
                if (on && m_splitter) {
                    QList<int> s = m_splitter->sizes();
                    if (!s.isEmpty() && s.first() < 180) {
                        const int w = 260;
                        const int diff = w - s.first();
                        s[0] = w;
                        if (s.size() > 1) s[1] = qMax(200, s[1] - diff);
                        m_splitter->setSizes(s);
                        QSettings settings;
                        settings.setValue(QStringLiteral("ui/leftPanelWidth"), w);
                        settings.sync();
                    }
                }
            });
            m->addAction(navPaneAct);
        }
        {   // Ctrl+L: Full Screen Mode
            TrCmd::declare("view.fullscreen", "Full Screen Mode", "menu", "Ctrl+L");
            auto* fsAct = new QAction(QStringLiteral("Full Screen Mode"), this);
            fsAct->setCheckable(true);
            fsAct->setShortcut(QKeySequence("Ctrl+L"));
            fsAct->setShortcutContext(Qt::ApplicationShortcut);
            TrCmd::bindAction(fsAct, "view.fullscreen", "menu");
            fsAct->setObjectName(QStringLiteral("cmd.view.fullscreen.menu"));   // Esc thoat Full Screen (escAction)
            connect(fsAct, &QAction::toggled, this, [this](bool on) {
                // Windows T4: showNormal() sau Ctrl+L bo trang thai phong to => nho lai truoc khi vao
                if (on) { setProperty("trFsWasMax", isMaximized()); showFullScreen(); }
                else if (property("trFsWasMax").toBool()) showMaximized();
                else showNormal();
            });
            m->addAction(fsAct);
        }
        QAction* toolsPaneAct = new QAction(tr("Tools Sidebar"), this);
        toolsPaneAct->setShortcut(QKeySequence(Qt::Key_F9));
        toolsPaneAct->setShortcutContext(Qt::ApplicationShortcut);
        TrCmd::bindAction(toolsPaneAct, QStringLiteral("view.toolspane"), QStringLiteral("menu"));
        connect(toolsPaneAct, &QAction::triggered, this, [this]{
            if (m_thumbPanel) m_thumbPanel->selectTab(7);
        });
        m->addAction(toolsPaneAct);
        m->addSeparator();
        {   // B3 (SPEC_DC): View ▸ Show Status Bar — bat/tat thanh trang thai (an mac dinh)
            TrCmd::declare("view.showstatusbar", "Show Status Bar", "menu");
            auto* sbAct = new QAction(QStringLiteral("Show Status Bar"), this);
            sbAct->setCheckable(true);
            sbAct->setChecked(QSettings().value(QStringLiteral("ui/showStatusBar"), false).toBool());
            TrCmd::bindAction(sbAct, "view.showstatusbar", "menu");
            connect(sbAct, &QAction::toggled, this, [this](bool on) {
                statusBar()->setVisible(on);
                QSettings().setValue(QStringLiteral("ui/showStatusBar"), on);
                if (m_statusChip) { m_statusChip->hide(); m_statusChipTimer->stop(); }
                forceViewRepaint();   // dai GL duoi cung bi sot khi layout doi
            });
            m->addAction(sbAct);
        }
        {   // GIAO-DIEN-ADOBE §3: View ▸ Theme ▸ Light / Dark / High Contrast
            QMenu* tm = m->addMenu(QStringLiteral("Theme"));
            if (m_lightAct) tm->addAction(m_lightAct);
            addShared(tm, "view.theme.dark");
            addShared(tm, "view.theme.hc");
        }
    }

    {
        QMenu* m = mb->addMenu(QStringLiteral("&Sign"));
        addShared(m, "sign.place");
        addShared(m, "sign.finalize");
        addShared(m, "sign.cancel");
    }

    // Tools. Moi muc chay DUNG lenh cua the Tools cu
    // (quay ve tab tep truoc, roi TrCmd::run) — muc can tai lieu thi mo di khi chua co tep, nhu the cu.
    // Finalize/Cancel Signature la hai muc cua menu Sign cu (dung chung QAction nhu truoc).
    {
        QMenu* m = mb->addMenu(QStringLiteral("&Tools"));
        m->setObjectName(QStringLiteral("toolsMenu"));
        auto needDocActs = std::make_shared<QList<QAction*>>();
        auto item = [this, m, needDocActs](const QString& key, const QString& text, bool needDoc, std::function<void()> fn) {
            auto* a = new QAction(text, this);
            a->setObjectName(QStringLiteral("cmd.tools.%1.menu").arg(key));
            connect(a, &QAction::triggered, this, [this, fn] {
                if (!m_openDocs.isEmpty()) ensureFileTabActive();   // lenh phia sau do currentTab() quyet
                fn();
            });
            if (needDoc) needDocActs->append(a);
            m->addAction(a);
        };
        const auto cmd = [](const char* id) { return [id] { TrCmd::run(QString::fromLatin1(id)); }; };
        m->addSection(QStringLiteral("Pages && Files"));
        item(QStringLiteral("organize"), QStringLiteral("Organize Pages…"), true, [this] {
            auto* t = currentTab();
            if (t && t->doc && t->doc->isOpen()) showThumbnailContextMenu(t->currentPage, QCursor::pos());
        });
        item(QStringLiteral("combine"), QStringLiteral("Combine Files…"), false, cmd("org.merge"));
        item(QStringLiteral("export"), QStringLiteral("Export — Extract All Pages…"), true, cmd("org.extractall"));
        item(QStringLiteral("print"), QStringLiteral("Print…"), true, cmd("file.print"));
        m->addSection(QStringLiteral("Review && Sign"));
        item(QStringLiteral("comment"), QStringLiteral("Comment"), true, [this] { if (m_commentToggleAct) m_commentToggleAct->setChecked(true); });
        item(QStringLiteral("sign"), QStringLiteral("Sign / Certify…"), true, cmd("sign.place"));
        addShared(m, "sign.finalize");
        addShared(m, "sign.cancel");
        item(QStringLiteral("ocr"), QStringLiteral("Recognize Text"), true, cmd("ocr.page"));
        item(QStringLiteral("translate"), QStringLiteral("Translate"), true, cmd("tools.translate"));
        // ── TR-T1: 10 nhóm theo SPEC_TOOLS_MENU_250 §1 (cấp 1 = nhóm, cấp 2 = tool).
        // Chỉ nhóm ĐÃ CÓ tool mới được dựng ⇒ không có mục chết.
        m->addSeparator();
        for (const toolcat::Group& g : toolcat::groups()) {
            QMenu* sub = m->addMenu(g.label);
            sub->setObjectName(QStringLiteral("toolsGroup.%1").arg(g.id));
            sub->setIcon(BrandTheme::icon(g.icon));
            for (const toolcat::Entry& e : g.tools) {
                auto* a = new QAction(e.label, this);
                a->setObjectName(QStringLiteral("cmd.tool.%1").arg(e.id));
                a->setStatusTip(e.hint);
                a->setToolTip(e.hint);
                const QString id = e.id;
                connect(a, &QAction::triggered, this, [this, id] { runToolEntry(id); });
                if (e.needsDoc) needDocActs->append(a);
                sub->addAction(a);
            }
        }
        // TR-AG3: KHÔNG còn mục "Settings…" — 3 tính năng mở rộng nay là 3 nút
        // trên thanh công cụ (xem makeExtButton trong setupToolBar).
        connect(m, &QMenu::aboutToShow, this, [this, needDocActs] {
            const bool haveDoc = !m_openDocs.isEmpty();
            for (QAction* a : *needDocActs) a->setEnabled(haveDoc);
        });
    }

    // Window
    {
        QMenu* m = mb->addMenu(QStringLiteral("&Window"));

        TrCmd::declare("window.nexttab", "Next Tab", "menu");
        auto* nextAct = new QAction(QStringLiteral("Next Tab"), this);
        connect(nextAct, &QAction::triggered, this, [this]{
            if (!m_docTabs || m_docTabs->count() < 2) return;
            m_docTabs->setCurrentIndex((m_docTabs->currentIndex() + 1) % m_docTabs->count());
        });
        nextAct->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Tab)});
        TrCmd::bindAction(nextAct, "window.nexttab", "menu");
        m->addAction(nextAct);

        TrCmd::declare("window.prevtab", "Previous Tab", "menu");
        auto* prevAct = new QAction(QStringLiteral("Previous Tab"), this);
        connect(prevAct, &QAction::triggered, this, [this]{
            if (!m_docTabs || m_docTabs->count() < 2) return;
            const int n = m_docTabs->count();
            m_docTabs->setCurrentIndex((m_docTabs->currentIndex() - 1 + n) % n);
        });
        prevAct->setShortcuts({QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab)});
        TrCmd::bindAction(prevAct, "window.prevtab", "menu");
        m->addAction(prevAct);
    }

    // Help
    {
        QMenu* m = mb->addMenu(QStringLiteral("&Help"));
        addShared(m, "help.about.f1");
        addShared(m, "help.about");
#if !defined(TORREADER_STORE_BUILD)
        m->addSeparator();
        TrCmd::declare("help.update", "Check for Updates...", "menu");
        auto* updAct = new QAction(QStringLiteral("Check for Updates…"), this);
        connect(updAct, &QAction::triggered, this, [this]{
            if (!m_updateChecker) return;
            m_manualUpdateCheck = true;
            m_updateChecker->checkForUpdates();
        });
        TrCmd::bindAction(updAct, "help.update", "menu");
        m->addAction(updAct);
#endif
        m->addSeparator();
        addShared(m, "help.share");
    }
}

// ── File operations ──────────────────────────────────────────────────────────

// 0927 M6 (--torcache-probe): nap lai tai lieu cua tab `docIdx` bang DUNG duong
// `taiLai` cua nguoi dung (giong dong 3106: `loadTabFile(t, t->pdfPath, true)`).
// Khong viet lai logic trong harness — neu kiem chung duoc log `ly do=taiLai` thi
// chinh day la duong app that su chay.
bool MainWindow::probeLoadTabFile(int docIdx) {
    if (docIdx < 0 || docIdx >= m_openDocs.size()) return false;
    DocTab* t = m_openDocs[docIdx];
    if (!t || t->pdfPath.isEmpty()) return false;
    loadTabFile(t, t->pdfPath, true);
    return true;
}

void MainWindow::probeCloseOpenDoc(int docIdx) {
    if (docIdx < 0 || docIdx >= m_openDocs.size()) return;
    const int ti = m_docTabs->indexOf(m_openDocs[docIdx]->view);
    if (ti >= 0) onTabClose(ti);
}

qint64 MainWindow::probePrivateBytes() { return privateBytesNow(); }

void MainWindow::probeHeapStats(qint64& allocated, qint64& committed) {
    allocated = committed = 0;
#ifdef Q_OS_WIN
    const unsigned n = GetProcessHeaps(0, nullptr);
    if (n == 0 || n > 1024) return;
    std::vector<HANDLE> heaps(n);
    if (!GetProcessHeaps(static_cast<DWORD>(n), heaps.data())) return;
    for (HANDLE h : heaps) {
        HEAP_SUMMARY hs{}; hs.cb = sizeof(hs);
        if (HeapSummary(h, 0, &hs)) { allocated += qint64(hs.cbAllocated); committed += qint64(hs.cbCommitted); }
    }
#else
    const struct mallinfo2 mi = mallinfo2();
    allocated = qint64(mi.uordblks) + qint64(mi.hblkhd);
    committed = qint64(mi.arena) + qint64(mi.hblkhd);
#endif
}

void MainWindow::probeReleaseGlAll() {
    for (DocTab* t : m_openDocs) if (t && t->view) t->view->probeReleaseGl();
    if (m_continuousView) m_continuousView->probeReleaseGl();
}

int MainWindow::probeEvictPageCacheAll() {
    int n = 0;
    // DE 22/12 (muc 2): luong UI khong cho s_pdfiumMutex (probe-only) — khong lay duoc ⇒ 0.
    TryPdfiumLock lock(__FILE__, __LINE__);
    if (!lock.held()) return 0;
    const int before = PageCache::entryCount();
    for (DocTab* t : m_openDocs) {
        if (!t || !t->doc) continue;
        const int pc = t->doc->pageCount();
        for (int p = 0; p < pc; ++p) PageCache::invalidate(t->doc->raw(), p);
    }
    n = before - PageCache::entryCount();
    return n;
}

qint64 MainWindow::probeGlContextBytes() {
    QOffscreenSurface surf; surf.create();
    QOpenGLContext ctx; ctx.setFormat(QSurfaceFormat::defaultFormat());
    if (!ctx.create() || !ctx.makeCurrent(&surf)) return 0;
    const qint64 a = privateBytesNow();
    QOpenGLContext* c2 = new QOpenGLContext; c2->setFormat(QSurfaceFormat::defaultFormat()); c2->setShareContext(&ctx);
    qint64 d = 0;
    if (c2->create() && c2->makeCurrent(&surf)) {
        QOpenGLFramebufferObject fbo(16, 16);
        c2->functions()->glClear(GL_COLOR_BUFFER_BIT); c2->functions()->glFinish();
        d = privateBytesNow() - a;
        c2->doneCurrent();
    }
    delete c2;
    ctx.doneCurrent();
    return qMax<qint64>(0, d);
}

QString MainWindow::probeBangKe(qint64 r0, qint64 r1, int nPoolClosed, qint64 r2, qint64 r3, int nPagesEvicted, qint64 pageCacheBytes,
                                qint64 glFreed, qint64 heapAlloc, qint64 heapCommit, qint64 glCtxOne,
                                const std::function<qint64()>& closeAll) const {
    auto MB = [](qint64 b){ return double(b) / 1048576.0; };
    // Tung khoan DEM TRUC TIEP (bo nho ma app tu cap phat va biet kich thuoc).
    qint64 tabCache = 0, regionCache = 0, gpuImg = 0, gpuVec = 0, vecCpu = 0, previewB = 0;
    int nDocMain = 0;
    for (DocTab* t : m_openDocs) {
        if (!t) continue;
        ++nDocMain;
        if (t->renderer) { tabCache += t->renderer->tabCacheBytes(); regionCache += t->renderer->regionCacheBytes(); }
        if (t->view) { gpuImg += t->view->bytesHeldImages(); gpuVec += t->view->bytesVectorLayer(); }
        for (const QImage& pi : t->previewImgs) previewB += pi.sizeInBytes();   // 1.6 (C/D): anh xem truoc giu trong DocTab
        for (const auto& vl : t->vecLayers) if (vl) vecCpu += vl->approxBytes();
    }
    const qint64 contImg = m_continuousView ? m_continuousView->bytesPageImages() : 0;
    const qint64 contLow = m_continuousView ? m_continuousView->bytesPageLowRes() : 0;
    const qint64 overlays = m_continuousView ? m_continuousView->bytesOverlays() : 0;
    int nThumb = 0;
    const qint64 thumbB = m_thumbPanel ? m_thumbPanel->bytesThumbs(&nThumb) : 0;
    const qint64 pageCache = pageCacheBytes;   // chup TRUOC khi quy khoan 2 dong het trang
    const qint64 gpuTex = g_gpuTexBytes.loadRelaxed();
    // Khoan DO GIAN TIEP (quy khoan): dong cac pool doc ranh roi do RIENG tut bao nhieu = bo nho noi bo
    // PDFium (cay doi tuong, xref, font, anh giai nen) cua cac doc do. Tai lieu chinh cung la FPDF_DOCUMENT
    // cung tep ⇒ UOC bang cung muc MB/doc (ghi ro la uoc).
    const qint64 poolFreed   = qMax<qint64>(0, r0 - r1);
    const double perDoc      = nPoolClosed > 0 ? double(poolFreed) / nPoolClosed : 0.0;
    const qint64 mainDocsEst = qint64(perDoc * nDocMain);
    const qint64 pagesFreed  = qMax<qint64>(0, r2 - r3);   // FPDF_PAGE da parse trong PageCache (khong nam trong "anh trang")
    const qint64 nen         = g_privateBaseline;
    int nViews = 0; for (DocTab* t : m_openDocs) if (t && t->view) ++nViews;
    const qint64 glCtxEst = glCtxOne * nViews;   // moi tab = mot QOpenGLWidget = mot context GL (driver cap bo nho rieng cho no)
    // 1028: pageCache la UOC LUONG (w*h*4) cua chinh cac FPDF_PAGE ma quy khoan 2 da DO (pagesFreed) -> KHONG cong hai lan.
    const qint64 tabCounted = tabCache + regionCache + contImg + contLow + overlays + gpuImg + gpuVec + vecCpu + thumbB + previewB;
    const qint64 direct = tabCounted + gpuTex;
    // Heap da commit nhung dang TRONG (phan manh / bo dem cua bo cap phat) — DO truc tiep (HeapSummary | mallinfo2)
    // o CUOI quy khoan (sau khi r3 da tra phan tra duoc) nen khong trung voi phan RIENG tut (poolFreed/pagesFreed).
    // Khong phai ro ri: bo nho nay chua duoc tra ve he dieu hanh nhung khong thuoc doi tuong nao.
    const qint64 heapFree = qMax<qint64>(0, heapCommit - heapAlloc);
    qint64 stacksNow = 0, dllNow = 0; int nThr = 0; vmBreakdown(stacksNow, dllNow, nThr);
    const qint64 stackGrow = qMax<qint64>(0, stacksNow - g_stacksBaseline);   // phan tang them so voi "nen"
    const qint64 dllGrow   = qMax<qint64>(0, dllNow - g_dllDataBaseline);
    // 1028: quy khoan 4 — dong HET tab roi do RIENG tut. Phan tut tru cac khoan da dem rieng cua tab va context GL
    // = tai lieu chinh + moi doi tuong khac cua tab (annot, widget, vung lam viec...) — DO, thay cho UOC "so doc x MB/doc".
    // Phan RIENG con lai sau khi dong het tab (so voi nen) KHONG thuoc tab nao = cap tien trinh.
    const qint64 rBefore = r3 - glFreed;   // = RIENG ngay sau quy khoan 3 (khong tinh phan do probeGlContextBytes de lai)
    const qint64 rClosed = closeAll ? closeAll() : -1;
    const bool measuredClose = rClosed >= 0;
    const qint64 closeDrop = measuredClose ? qMax<qint64>(0, rBefore - rClosed) : 0;
    const qint64 mainDocs = measuredClose ? qMax<qint64>(0, closeDrop - tabCounted - gpuTex - glCtxEst) : mainDocsEst;
    const qint64 conLai = r0 - nen - direct - poolFreed - mainDocs - pagesFreed - glFreed - heapFree - glCtxEst
                        - stackGrow - dllGrow;
    const double pct = r0 > 0 ? 100.0 * double(conLai) / double(r0) : 0.0;
    auto row = [&](const QString& ten, qint64 b, const QString& ghiChu = QString()) {
        return QStringLiteral("BANGKE | %1 | %2 MB%3\n").arg(ten, -62).arg(MB(b), 7, 'f', 0)
                   .arg(ghiChu.isEmpty() ? QString() : QStringLiteral("  (") + ghiChu + QLatin1Char(')'));
    };
    QString o;
    o += row(QStringLiteral("RIENG (commit) truoc quy khoan"), r0);
    o += row(QStringLiteral("nen app rong (RIENG luc mo tep dau)"), nen, QStringLiteral("do"));
    o += row(QStringLiteral("anh raster theo tab (kho anh renderer)"), tabCache, QStringLiteral("dem"));
    o += row(QStringLiteral("cache vung/tile trong RAM (renderer)"), regionCache, QStringLiteral("dem"));
    o += row(QStringLiteral("ContinuousView anh day du + anh tho"), contImg + contLow, QStringLiteral("dem"));
    o += row(QStringLiteral("ContinuousView lop chu thich ngoai/vung net/ban ve do"), overlays, QStringLiteral("dem"));
    o += row(QStringLiteral("PdfGpuView (Single) anh + lop vector"), gpuImg + gpuVec, QStringLiteral("dem"));
    o += row(QStringLiteral("lop vector CPU (Continuous)"), vecCpu, QStringLiteral("dem"));
    o += row(QStringLiteral("thumbnail (%1 o)").arg(nThumb), thumbB, QStringLiteral("dem"));
    o += row(QStringLiteral("anh xem truoc tu cache dia (DocTab::previewImgs; ban trong view da nam o dong tren)"), previewB, QStringLiteral("dem"));
    {   // 1.6: cache tren DIA va handle mo som — KHONG tinh vao RAM (de ban ke minh bach)
        qint64 diskB = 0; int diskN = 0;
        const QDir pd(PreviewCache::dir());
        for (const QFileInfo& fi : pd.entryInfoList({QStringLiteral("*.trpv")}, QDir::Files)) { diskB += fi.size(); ++diskN; }
        o += QStringLiteral("BANGKE | bo dem anh xem truoc TREN DIA (%1 tep, tran %2 MB) | %3 MB  (dia, khong phai RAM; khong cong)\n")
                 .arg(diskN).arg(PreviewCache::kMaxBytes / 1048576).arg(MB(diskB), 7, 'f', 1);
        o += QStringLiteral("BANGKE | handle PDFium mo som (EarlyOpen) | 0 MB  (CHINH la tai lieu cua tab dau: khong them handle, da tinh trong 'tai lieu chinh')\n");
    }
    o += row(QStringLiteral("PageCache (UOC w*h*4, KHONG cong: da nam trong dong FPDF_PAGE ben duoi)"), pageCache, QStringLiteral("dem, khong cong"));
    o += row(QStringLiteral("GPU texture"), gpuTex, QStringLiteral("dem"));
    o += row(QStringLiteral("PDFium noi bo: %1 pool doc ranh").arg(nPoolClosed), poolFreed,
             QStringLiteral("DO bang quy khoan %1 MB/doc").arg(perDoc / 1048576.0, 0, 'f', 0));
    o += row(QStringLiteral("tai lieu chinh + doi tuong khac cua %1 tab").arg(nDocMain), mainDocs,
             measuredClose ? QStringLiteral("DO bang quy khoan 4: dong het tab tut %1 MB, tru cac khoan dem rieng cua tab").arg(MB(closeDrop), 0, 'f', 0)
                           : QStringLiteral("UOC = so doc x MB/doc o tren"));
    o += row(QStringLiteral("PDFium noi bo: %1 FPDF_PAGE da parse trong PageCache").arg(nPagesEvicted), pagesFreed,
             QStringLiteral("DO bang quy khoan: dong trang roi do RIENG"));
    o += row(QStringLiteral("bo nho phia driver GL (FBO, texture, VBO cua cac view)"), glFreed,
             QStringLiteral("DO bang quy khoan: tra tai nguyen GL roi do RIENG"));
    o += row(QStringLiteral("context GL cua %1 tab (driver)").arg(nViews), glCtxEst,
             QStringLiteral("DO: tao them 1 context GL = %1 MB, nhan so tab").arg(MB(glCtxOne), 0, 'f', 0));
    o += row(QStringLiteral("heap con TRONG sau thu hoi (phan manh / dem cap phat)"), heapFree,
             QStringLiteral("DO cuoi: commit %1 MB - dang cap phat %2 MB").arg(MB(heapCommit), 0, 'f', 0).arg(MB(heapAlloc), 0, 'f', 0));
    o += row(QStringLiteral("ngan xep %1 luong da commit (tang them so voi nen)").arg(nThr), stackGrow,
             QStringLiteral("DO: tong StackBase-StackLimit moi luong = %1 MB, nen = %2 MB").arg(MB(stacksNow), 0, 'f', 1).arg(MB(g_stacksBaseline), 0, 'f', 1));
    o += row(QStringLiteral("vung ghi duoc cua DLL (tang them so voi nen)"), dllGrow,
             QStringLiteral("DO: VirtualQuery MEM_IMAGE ghi duoc = %1 MB, nen = %2 MB").arg(MB(dllNow), 0, 'f', 1).arg(MB(g_dllDataBaseline), 0, 'f', 1));
    o += row(QStringLiteral("CON LAI chua giai thich (cap tien trinh, khong thuoc tab nao)"), conLai,
             measuredClose ? QStringLiteral("RIENG sau khi dong het tab = %1 MB, nen = %2 MB, ngoai heap luc cuoi quy khoan = %3 MB")
                                 .arg(MB(rClosed), 0, 'f', 0).arg(MB(nen), 0, 'f', 0).arg(MB(r3 - glFreed - heapCommit), 0, 'f', 0)
                           : QStringLiteral("cuoi quy khoan: ngoai heap = RIENG - heap commit = %1 MB").arg(MB(r3 - glFreed - heapCommit), 0, 'f', 0));
    o += QStringLiteral("BANGKE: CON LAI = %1 MB = %2% RIENG (muc an toan <= 10%) => %3\n")
             .arg(MB(conLai), 0, 'f', 0).arg(pct, 0, 'f', 1).arg(qAbs(pct) <= 10.0 ? QStringLiteral("DAT") : QStringLiteral("CHUA"));
    return o;
}

QString MainWindow::probeMemBreakdown() const {
    // Bai do 31/08: liet ke TUNG kho anh dang giu, de biet 95% RAM nam o dau.
    auto MB = [](qint64 b){ return double(b) / 1048576.0; };
    qint64 tabCache = 0;
    int nTab = 0;
    for (DocTab* t : m_openDocs) {
        if (!t) continue;
        ++nTab;
        if (t->renderer) tabCache += t->renderer->tabCacheBytes();
    }
    qint64 gpuImg = 0, gpuVec = 0;
    for (DocTab* t : m_openDocs) {
        if (!t || !t->view) continue;
        gpuImg += t->view->bytesHeldImages();
        gpuVec += t->view->bytesVectorLayer();
    }
    qint64 contImg = m_continuousView ? m_continuousView->bytesPageImages() : 0;
    qint64 contLow = m_continuousView ? m_continuousView->bytesPageLowRes() : 0;
    int    nImg    = m_continuousView ? m_continuousView->countPageImages() : 0;
    int    nLow    = m_continuousView ? m_continuousView->countPageLowRes() : 0;
    // Cac khoan khac: vector CPU cua cac tab (Continuous), thumbnail, thumbnail pixmap.
    qint64 vecCpu = 0; int nVec = 0;
    for (DocTab* t : m_openDocs) {
        if (!t) continue;
        for (const auto& vl : t->vecLayers) if (vl) { vecCpu += vl->approxBytes(); ++nVec; }
    }
    int nThumb = 0;
    const qint64 thumbB = m_thumbPanel ? m_thumbPanel->bytesThumbs(&nThumb) : 0;
    // 🔴 1027 (CHECKLIST 7.4): globalCacheBytes() = TONG cua tabCacheBytes() tung tab (cung kho anh)
    // nen KHONG cong lan nua — ban cu cong ca hai => "dem duoc" phong len 164 MB va che mat khoang
    // chua giai thich. Them thumbnail + lop vector CPU; con lai ghi rieng, ro rang, o dong "CON LAI".
    const qint64 tong = tabCache + contImg + contLow + PageCache::totalBytes() + vecCpu + thumbB;
    const qint64 tongAll = tong + gpuImg + gpuVec;
    const qint64 riengNow = privateBytesNow();
    const qint64 nen = g_privateBaseline;
    const qint64 conLai = riengNow - nen - tongAll;
    const int nDocLive = PdfCloseTrace::liveDocs();
    const QString extra = QStringLiteral(
        "  Thumbnail=%1MB (%2 o) | lop vector CPU (Continuous)=%3MB (%4 lop)\n"
        "  RIENG hien tai=%5MB | nen app rong (luc mo tep dau)=%6MB | dem duoc=%7MB\n"
        "  CON LAI chua dem truc tiep=%8MB = bo nho noi bo PDFium cua %9 doc dang mo (tai lieu chinh + pool handle:"
        " cay doi tuong, xref, font, anh giai nen cache) + heap Qt/GL/driver\n")
        .arg(MB(thumbB), 0, 'f', 0).arg(nThumb).arg(MB(vecCpu), 0, 'f', 0).arg(nVec)
        .arg(MB(riengNow), 0, 'f', 0).arg(MB(nen), 0, 'f', 0).arg(MB(tongAll), 0, 'f', 0)
        .arg(MB(conLai), 0, 'f', 0).arg(nDocLive);
    return QString("  so tab=%1 | anh raster theo tab=%2MB | globalCache=%3MB | PageCache=%4MB (%5 trang)\n"
                   "  ContinuousView: anh day du=%6MB (%7 trang) | anh tho=%8MB (%9 trang)\n"
                   "  PdfGpuView (view Single, MOI TAB mot bo, giu ca khi an):"
                   " 6 QImage=%11MB | lop vector=%12MB\n"
                    "  GPU texture: %13MB (%14 cai)\n"
                    // 🔴 LƯỢT 27 (săn rò): CÂN BẰNG handle PDFium TOÀN CỤC — đọc được
                    // cả khi tab đã đóng (m_openDocs rong). docMo/poolMo=0 ⇒ moi
                    // FPDF_DOCUMENT/pool doc da FPDF_CloseDocument. pageMo AM (da sua 1027:
                    // mo dem o PdfCloseTrace::openPage, dong o closePage). doomed/
                    // orphan>0 luc docMo=0 moi la ro FPDF_PAGE that; liveDocs=0 ⇒
                    // PdfCloseTrace khong con doc nao.
                    "  SO HANDLER: docMo=%15 poolMo=%16 pageMo=%17 | liveDocs=%18 PageCache doomed=%19 orphan=%20 deadDocs=%21\n"
                    "  => TONG app dem duoc = %10 MB")
        .arg(nTab).arg(MB(tabCache), 0, 'f', 0)
        .arg(MB(PdfRenderer::globalCacheBytes()), 0, 'f', 0)
        .arg(MB(PageCache::totalBytes()), 0, 'f', 0).arg(PageCache::entryCount())
        .arg(MB(contImg), 0, 'f', 0).arg(nImg)
        .arg(MB(contLow), 0, 'f', 0).arg(nLow)
        .arg(MB(tongAll), 0, 'f', 0)
        .arg(MB(gpuImg), 0, 'f', 0).arg(MB(gpuVec), 0, 'f', 0)
        .arg(MB(g_gpuTexBytes.loadRelaxed()), 0, 'f', 0).arg(g_gpuTexAlive.loadRelaxed())
        .arg(g_pdfiumDocOpen.loadRelaxed()  - g_pdfiumDocClose.loadRelaxed())
        .arg(g_pdfiumPoolOpen.loadRelaxed() - g_pdfiumPoolClose.loadRelaxed())
        .arg(g_pdfiumPageOpen.loadRelaxed() - g_pdfiumPageClose.loadRelaxed())
        .arg(PdfCloseTrace::liveDocs())
        .arg(PageCache::doomedCount()).arg(PageCache::orphanCount()).arg(PageCache::deadDocCount())
        + QLatin1Char('\n') + extra.trimmed();
}

// 🔴 LƯỢT 30 (VIỆC 1 — DO RAM): các hàm soi kho bo nho cho --ram-probe.
QString MainWindow::probePoolInfoAll() const {
    QString s;
    int i = 0;
    for (DocTab* t : m_openDocs) {
        if (!t || !t->renderer) { ++i; continue; }
        s += QStringLiteral("tab%1[%2] ").arg(i)
                 .arg(t->renderer->probePoolInfo());
        ++i;
    }
    return s;
}
int MainWindow::probeIdlePoolDocsAll() const {
    int n = 0;
    for (DocTab* t : m_openDocs)
        if (t && t->renderer) n += t->renderer->probeIdlePoolCount();
    return n;
}
bool MainWindow::probeCloseOneIdlePoolDocTab(int docIdx) {
    DocTab* t = m_openDocs.value(docIdx);
    return t && t->renderer && t->renderer->probeCloseOneIdlePoolDoc();
}
QString MainWindow::probeRamBreakdown() const {
    auto MB = [](qint64 b){ return double(b) / 1048576.0; };
    // Pool doc: tong so doc TUNG VE (nghi phạm A) — moi cai giu object cache cua no.
    int poolEver = 0, poolSlots = 0;
    for (DocTab* t : m_openDocs) {
        if (!t || !t->renderer) continue;
        const QString pi = t->renderer->probePoolInfo();
        poolEver  += pi.section(QLatin1String("everUsed="), 1).section(QLatin1Char(' '), 0, 0).toInt();
        poolSlots += pi.section(QLatin1String("slots="), 1).section(QLatin1Char(' '), 0, 0).toInt();
    }
    // Anh raster: globalCache (PdfRenderer dem theo tab) + PageCache + Continuous + vector.
    qint64 gpuVec = 0;
    for (DocTab* t : m_openDocs) {
        if (!t) continue;
        for (const auto& vl : t->vecLayers)
            if (vl) gpuVec += vl->approxBytes();
    }
    const qint64 contImg = m_continuousView ? m_continuousView->bytesPageImages() : 0;
    const qint64 contLow = m_continuousView ? m_continuousView->bytesPageLowRes() : 0;
    // Thumbnails (chi tab hien hanh co trong panel) — tong QImage dang giu.
    qint64 thumb = 0; int thumbN = 0;
    if (m_thumbPanel && currentTab() && currentTab()->doc && currentTab()->doc->isOpen()) {
        const int pg = currentTab()->doc->pageCount();
        for (int i = 0; i < pg; ++i) {
            QImage im = m_thumbPanel->thumbnailForPage(i);
            if (!im.isNull()) { thumb += im.sizeInBytes(); ++thumbN; }
        }
    }
    return QStringLiteral(
        "RAMBREAK poolSlots=%1 poolEverUsed=%2 | globalCache=%3MB | PageCache=%4MB(%5tr) "
        "| contDayDu=%6MB contTho=%7MB | vecLayers=%8MB | thumbs=%9MB(%10)")
        .arg(poolSlots).arg(poolEver)
        .arg(MB(PdfRenderer::globalCacheBytes()), 0, 'f', 0)
        .arg(MB(PageCache::totalBytes()), 0, 'f', 0).arg(PageCache::entryCount())
        .arg(MB(contImg), 0, 'f', 0).arg(MB(contLow), 0, 'f', 0)
        .arg(MB(gpuVec), 0, 'f', 0)
        .arg(MB(thumb), 0, 'f', 0).arg(thumbN);
}

void MainWindow::setViewMode(bool fastMode) {
    m_fastMode = fastMode;
    // SPEC_ADOBE §2: ô chế độ xem trên status bar
    if (m_statusMode) m_statusMode->setText(fastMode ? QStringLiteral("View: Fast") : QStringLiteral("View: Quality"));
    placeCommentBar();
    // 🔴 Dong bo NUT theo mode THUC TE. setChecked() khong phat triggered() nen khong lap vo tan.
    // Thieu buoc nay thi moi duong doi mode KHONG qua thanh cong cu (khoi dong, phim tat, phuc hoi
    // phien cu) deu lam nut lech voi trang thai that.
    if (m_viewFastAct && m_viewFastAct->isChecked() != fastMode)
        m_viewFastAct->setChecked(fastMode);
    if (m_viewQualityAct && m_viewQualityAct->isChecked() == fastMode)
        m_viewQualityAct->setChecked(!fastMode);
    auto* t = currentTab();
    if (fastMode) {
        // Fast mode: show continuous view, hide tab widget (set fixed height)
        m_docTabs->setFixedHeight(m_docTabs->tabBar()->sizeHint().height());
        m_continuousView->show();
        if (t && t->doc->isOpen()) {
            // 🔴 SUA 2026-08-31: KHONG goi cancelPending() o day nua.
            // Do duoc trong log owner khi bam nut View Fast:
            //   cont enter fast mode zoom= 0.3
            //   slice ms= 1514 page= 0                    <- trang dang xem da render 1,5 giay
            //   drop page= 0 reason=genMismatchMid        <- BI VUT
            //   cont drop page= 0 reason=nullResult       <- trang thanh RONG, phai lam lai
            // cancelPending() la lenh huy TOAN DIEN (tang ca 5 bo dem the he + clear ca 2 pool),
            // nen no giet luon luot render cua chinh trang nguoi dung dang nhin.
            //
            // Viec do la PHI, vi Single va Continuous dung CHUNG mot PdfRenderer va CHUNG bo dem:
            // de luot render ay chay xong thi Continuous huong luon (log cung phien:
            // "cache-only-for-cont hit mem page= 1" -> hien TUC THI).
            // Ly do cu ("giu khoa pdfium lam dung giao dien") khong con: luong giao dien nay
            // dung TryPdfiumLock, khong bao gio cho khoa nua.
            // Lenh render Single MOI da bi chan bang cac chot `if (!m_fastMode)`.
            // GOC1: pass user's zoom to continuous view. PdfRenderer handles
            // render resolution — no longer hardcodes kFullRenderMaxPx.
            qDebug() << "[perf] cont enter fast mode zoom=" << t->zoom;
            { QElapsedTimer _e; _e.start(); m_continuousView->setZoom(t->zoom); const qint64 _m=_e.elapsed(); if(_m>30) qDebug().noquote()<<"[conttoggle] setZoom ms="<<_m; }
            { QElapsedTimer _e; _e.start(); m_continuousView->setDocument(t->doc.get(), t->renderer.get(), &t->visualsCache, &t->vecLayers); const qint64 _m=_e.elapsed(); if(_m>30) qDebug().noquote()<<"[conttoggle] setDocument ms="<<_m; }
            // Enter continuous mode: clear any raster suppression commands set when in single mode,
            // because ContinuousView draws using its own separate vector layer.
            if (t->renderer) t->renderer->setSuppressFullQuality(t->currentPage, false);
            m_continuousView->setVectorCacheKey(t->pdfPath.isEmpty() ? t->doc->filePath() : t->pdfPath, t->pdfHash);
            // Push annot visuals for current page to continuous view
            if (t->annotMgr)
                { QElapsedTimer _e; _e.start(); refreshAnnotVisuals(t, t->currentPage); const qint64 _m=_e.elapsed(); if(_m>30) qDebug().noquote()<<"[conttoggle] refreshAnnotVisuals ms="<<_m; }
            // Scroll continuous view to the current page so position is preserved
            // when switching from Quality mode (VIỆC 3).
            // 🔴 LƯỢT 33b (L): dung offset THAT da luu (contScrollY), khong phai
            // scrollToPage(currentPage) — currentPage la trang o TAM, scrollToPage no
            // keo DINH trang do len dau ⇒ tam lech, vi tri bi troi dan moi lan doi che do.
            m_continuousView->restoreScrollY(t->contPosSaved ? t->contScrollY : 0);
            // L4: dam bao ContinuousView co ngay ban mo cho trang hien tai tu cache muc thap
            if (!m_continuousView->hasPageImage(t->currentPage) && !m_continuousView->pageShownByTiles(t->currentPage)) {
                QImage ph = t->renderer ? t->renderer->bestCachedForPage(t->currentPage) : QImage();
                if (ph.isNull() && m_thumbPanel)
                    ph = m_thumbPanel->thumbnailForPage(t->currentPage);
                if (!ph.isNull())
                    m_continuousView->setPageLowRes(t->currentPage, ph);
            }
            // Checklist 3.3: o Quality nguoi dung da doi trang (contScrollY chi cap nhat khi o Fast) ⇒ offset da
            // luu la cua trang CU. Neu trang giua khung khac trang hien hanh thi dua ve dung trang do; khi da
            // khop thi khong dong vao (giu nguyen chong troi vi tri cua 33b).
            if (m_continuousView->currentPage() != t->currentPage)
                m_continuousView->scrollToPage(t->currentPage, "setViewMode-sync");
        }
    } else {
        // Quality mode: show tab widget normally, hide continuous view
        m_docTabs->setMinimumHeight(0);
        m_docTabs->setMaximumHeight(QWIDGETSIZE_MAX);
        m_continuousView->hide();
        // Sync GPU view state on returning to single mode
        if (t && t->doc->isOpen()) {
            t->view->setZoom(t->zoom);
            t->renderer->cancelPending();
            // L4: Nap ngay placeholder tu cache muc thap de khong bi trang man hinh trong luc cho render
            QImage ph = t->renderer ? t->renderer->bestCachedForPage(t->currentPage) : QImage();
            if (ph.isNull() && m_thumbPanel)
                ph = m_thumbPanel->thumbnailForPage(t->currentPage);
            if (!ph.isNull())
                t->view->setPlaceholder(ph);
            t->renderer->setSuppressFullQuality(t->currentPage, false);
            t->renderer->requestPage(t->currentPage, t->zoom);
            PageCache::pin(t->doc->raw(), t->currentPage);
            PageCache::prefetch(t->doc->raw(), t->currentPage, "MainWindow:4392");
            schedulePagePrefetch();
        }
    }
    // 🔴 LƯỢT 37 (reviewer lỗi 2): setViewMode(true) ở trên LUÔN show ContinuousView + ép
    // m_docTabs về chiều cao thanh tab, vô điều kiện. KHÔNG có tab nào ⇒ bật lại View Fast (hoặc
    // Quality) sẽ cho ContinuousView trống hiện ra và bóp tab Welcome ⇒ MẤT màn chào. Đây là MỌI
    // đường show/hide ContinuousView, nên chốt lại bằng đúng hàm đã dùng ở onTabChanged:
    // rỗng ⇒ ẩn ContinuousView + trả chiều cao cho Welcome; có tab + fast ⇒ khôi phục layout.
    applyWelcomeVisibility();
}
// ── File operations ──────────────────────────────────────────────────────────

void MainWindow::onOpenFile() {
#ifdef Q_OS_WIN
    // UX_THAT u7: hop thoai cua he thong chay o luong rieng (xem WinOpenDialog.h); UI khong dung 220-350 ms luc mo/dong hop thoai.
    if (m_openDlgBusy) return;
    m_openDlgBusy = true;
    const QString start = dialogStartDir();
    const quintptr owner = quintptr(winId());
    QPointer<MainWindow> self(this);
    QtConcurrent::run([self, start, owner] {
        bool ok = false;
        const QString path = winPickPdfOpen(owner, QStringLiteral("Open PDF"), start, &ok);
        QMetaObject::invokeMethod(qApp, [self, path, ok] {
            if (!self) return;
            self->m_openDlgBusy = false;
            QString p = path;
            if (!ok) p = QFileDialog::getOpenFileName(self, "Open PDF", dialogStartDir(), "PDF Files (*.pdf)");   // khong tao duoc hop thoai: dung QFileDialog
            rememberDialogDir(p);
            if (!p.isEmpty()) self->openFile(p);
        }, Qt::QueuedConnection);
    });
    return;
#else
    QString path = QFileDialog::getOpenFileName(
        this, "Open PDF", dialogStartDir(), "PDF Files (*.pdf)");
    rememberDialogDir(path);
    if (!path.isEmpty()) openFile(path);
#endif
}

void MainWindow::showNotePopup(const QString& text, const QString& author) {
    if (text.isEmpty()) { hideNotePopup(); return; }
    if (!m_notePopup) {
        m_notePopup = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint);
        m_notePopup->setWordWrap(true);
        m_notePopup->setMargin(8);
        m_notePopup->setMaximumWidth(360);
    }
    const ThemeTokens& t = m_darkMode ? darkHC() : lightHC();
    m_notePopup->setStyleSheet(QStringLiteral("QLabel{ background:%1; border:1px solid %2; color:%3; }")
                                   .arg(t.warnBg, t.border, t.fg));
    m_notePopup->setText(author.isEmpty() ? text : (author + ":\n" + text));
    m_notePopup->adjustSize();
    m_notePopup->move(QCursor::pos() + QPoint(14, 14));
    m_notePopup->show();
}

void MainWindow::hideNotePopup() {
    if (m_notePopup) m_notePopup->hide();
}

void MainWindow::onSaveFile() {
    saveFile(currentTab());
}

void MainWindow::saveFile(DocTab* t) {
    if (!t) return;
    if(m_contentEditSaveHandler && m_contentEditSaveHandler(t->serial,false))return;
    if (deferForMarkup(t, [this, t] { saveFile(t); })) return;
    if (!t->dirty) {
        showToast("No unsaved changes", 2000);
        return;
    }
    // T1 (DE 18/12): noi dung Edit da ghi ra tep nhung t->doc chua nap lai ⇒ ghi chu thich tu doc nay se de noi dung.
    // DE 19/12: nhanh chu thich cua saveFile di qua planSaveFlow (cung ham da co test saveFlowKeepsAnnotDirty).
    // Luc toi day: handler Edit da tra false ⇒ chi con chu thich dirty ⇒ planSaveFlow(true,false,stale) la
    // AnnotRefusedStale hoac AnnotWrite. Khong doi hanh vi so voi decideAnnotSave.
    if (tr::edit::planSaveFlow(true, false, t->contentWrittenStale) == tr::edit::SaveFlowStep::AnnotRefusedStale) {
        // T1: KHÔNG bảo người dùng mở lại tệp — nạp lại tab làm MẤT chú thích chưa lưu (YEU_CAU_T1.md).
        showToast(QStringLiteral("Nội dung Edit đã lưu; chú thích chưa lưu để tránh ghi đè nội dung. Đừng đóng hoặc mở lại tệp lúc này: chú thích chưa lưu sẽ mất."), 5000);
        return;
    }
    BusyCursor busy;   // UX gate 28/10: luu dong bo 0,5-0,6 s tren tai lieu nhieu binh luan => con tro cho
    // ── TR-AG1 #4 (SPEC_AGENTIC §3): "Không bao giờ ghi đè bản gốc" ──────────
    // Bật công tắc ⇒ ĐỔI ĐÍCH GHI sang "<tên> (TorReader).pdf" / "(TorReader 2).pdf"
    // cạnh tệp gốc; mọi bước còn lại (ghi tmp, thay tệp, mở lại, xoá bản nháp) dùng
    // CHUNG đường cũ nên không có đường ghi thứ hai. Tắt ⇒ đi tiếp y nguyên.
    QString original = t->originalPath;
    if (t->bgSaveBusy || t->saveInFlight) {   // T3: luu ghi nen truoc chua xong ⇒ khong chong lan (tep tam dung chung)
        showToast(QStringLiteral("Save already in progress…"), 1500);
        return;
    }
    if (!m_pendingCopyDest.isEmpty()) {
        // Lần lưu trước CHƯA xong (đường lưu của 2.5.0 chia nhiều nhịp). Không
        // được tính lại đích giữa chừng — sẽ ghi đè đúng bản sao vừa tạo.
        showToast(QStringLiteral("Save already in progress…"), 1500);
        return;
    }
    t->saveInFlight = true;   // DE 24/12 20h22 (1): tu day den saveCommit/saveFileFail la "dang luu"
    if (extfeat::protectOriginal() && !t->pristinePath.isEmpty()) {
        const QString dest = nextCopyPath(t->pristinePath);
        if (!dest.isEmpty()) {
            original = dest;
            m_pendingCopyDest = dest;
            qWarning().noquote() << "[ext4] Ctrl+S -> ban sao:" << dest
                                 << "(goc giu nguyen:" << t->pristinePath << ")";
        }
    }
    const QString prevFile = t->doc->filePath();
    const QString tmp      = makeTmpPath(original);

    // 1. Materialize deferred page content before saving
    //    (annotations in /Annots are preserved by FPDF_SaveAsCopy only after GenerateContent).
    const QSet<int> dirtyPages = t->pagesNeedGenerate;
    for (int pg : t->pagesNeedGenerate)
        t->annotMgr->generateContentForPage(pg);
    t->pagesNeedGenerate.clear();

    // 2. Flush the in-memory document (page edits + annotations) to a temp file
    //    (the document is still open, so FPDF_SaveAsCopy can read it).
    auto saveFailed = [this, t, tmp]() { saveFileFail(t, tmp); };
    if (t->annotMgr) {
        t->annotMgr->setDocument(t->doc->raw(), tmp);
        if (m_saveSync) {
            if (!t->annotMgr->saveDocument()) { saveFailed(); return; }
        } else if (qEnvironmentVariableIntValue("TR_SAVE_WRITE_BG") > 0) {
            // T3 (DE 19/12, co flag TR_SAVE_WRITE_BG=1, mac dinh TAT): ghi chu thich tren luong nen, cong chan input
            // cai TRUOC khi ghi. Khi ghi xong, tiep tuc dung nhu duong dong bo (saveFileAfterWrite).
            struct BgWriteGate : QObject {
                bool eventFilter(QObject*, QEvent* e) override {
                    switch (e->type()) {
                    case QEvent::KeyPress: case QEvent::KeyRelease: case QEvent::ShortcutOverride: case QEvent::Shortcut:
                    case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseButtonDblClick:
                    case QEvent::Wheel: case QEvent::ContextMenu: case QEvent::Close:
                    case QEvent::TabletPress: case QEvent::TouchBegin: case QEvent::TouchUpdate: case QEvent::TouchEnd:
                        return true;
                    default: return false;
                    }
                }
            };
            auto* bgGate = new BgWriteGate;
            qApp->installEventFilter(bgGate);
            auto* ww = new QFutureWatcher<bool>(this);
            AnnotationManager* wmgr = t->annotMgr.get();
            connect(ww, &QFutureWatcher<bool>::finished, this,
                    [this, ww, bgGate, t, original, prevFile, tmp, dirtyPages]() {
                const bool ok = ww->result();
                // T3: bgSaveBusy GIU den het chuoi vá (patch); xoa o watcher vá, hoac som hon neu khong co vá.
                ww->deleteLater();
                qApp->removeEventFilter(bgGate); delete bgGate;
                if (!m_openDocs.contains(t)) { t->bgSaveBusy = false; return; }   // tab da dong: khong con chuoi vá
                if (!ok) { t->bgSaveBusy = false; saveFileFail(t, tmp); return; }   // ghi nen loi: nha co
                saveFileAfterWrite(t, original, prevFile, tmp, dirtyPages);
            });
            t->bgSaveBusy = true;   // T3: danh dau dang ghi nen (luu moi se doi)
            // T3 (DE 19/12): dang ky viec luu nen voi tai lieu TRUOC khi xep hang (moi trdoc::Task), de PdfDocument::close
            // cho luu xong roi moi FPDF_CloseDocument. Khong co dang ky nay: dong tab giua chung ⇒ sap (xem KET 19/12).
            trdoc::Task saveTask(t->doc->raw(), "saveFile/bgWrite");
            ww->setFuture(QtConcurrent::run([wmgr, saveTask = std::move(saveTask)]() { return wmgr->saveDocumentWrite(); }));
            return;   // phan con lai o completion
        } else if (!t->annotMgr->saveDocumentWrite()) { saveFailed(); return; }
    }

    // UX_THAT 6.3: ghi tmp xong (~70 ms) thi tra vong lap 1 nhip roi moi dong+mo lai (~170 ms), de
    // khong chan UI >200 ms lien. Trong nhip do chan chuot/phim/dong cua so (tai lieu van mo, tmp da
    // ghi: thao tac chen vao se mat khi mo lai). Probe dong bo (m_saveSync) chay lien nhu cu.
    // v139: va /AP bang QPDF (~180 ms voi FreeText cua ta) cung tach thanh nhip rieng sau khi ghi tmp.
    if (m_saveSync) { finishSave(t, original, prevFile, tmp, dirtyPages); return; }
    saveFileAfterWrite(t, original, prevFile, tmp, dirtyPages);   // T3 buoc tach 2: phan sau ghi (noi dung cu, khong doi)
}

// 1029 (checklist 6.1): TimedPdfiumLock o day tung cho 1-11 ms tren luong GUI khi luong nen dang giu khoa
// (log [guilock] cho= N ms, MainWindow.cpp:7917 o moi luot do 27-29/10); neu luong nen giu khoa lau thi GUI dung theo.
// Lay duoc khoa thi dung lai ngay; khong lay duoc thi thu lai sau 8 ms (toi da ~5 s, qua thi bo + ghi log).
void MainWindow::rebuildNoteTilesNonBlocking(DocTab* t, quint64 serial, int page, int tries) {
    if (!tabAlive(t, serial) || !t->doc || !t->vecLayers.contains(page)) return;
    int rebuilt = -1;
    {
        TryPdfiumLock lk(__FILE__, __LINE__);
        if (lk.held()) {
            FPDF_PAGE pg = PageCache::acquire(t->doc->raw(), page);
            if (pg) {
                PageCache::PageBorrow _b(t->doc->raw(), page);   // R1: cap doi acquire()
                rebuilt = t->vecLayers.value(page)->rebuildNoteTiles(t->doc->raw(), pg);
            }
        }
    }
    if (rebuilt < 0) {
        if (tries < 600)
            QTimer::singleShot(8, this, [=]() { rebuildNoteTilesNonBlocking(t, serial, page, tries + 1); });
        else
            qDebug().noquote() << "[notetiles] bo sau" << tries << "lan cho render/khoa page=" << page;
        return;
    }
    if (t->view) t->view->invalidateTileTextures();
    if (tries > 0 && t == currentTab() && t->view) t->view->update();
}

// UX_THAT 6.3: dong+mo lai chia nhieu nhip (moi nhip < ~100 ms): huy viec nen -> cho viec nen nha doc
// (khong chan UI) -> dong bot trang theo ngan sach 40 ms -> dong doc + ghi de + mo lai.
void MainWindow::saveStage(DocTab* t, const QString& original, const QString& prevFile, const QString& tmp,
                           const QSet<int>& dirtyPages, QObject* gate, int stage, int waitedMs) {
    auto endGate = [&]() { qApp->removeEventFilter(gate); delete gate; };
    if (!m_openDocs.contains(t)) { endGate(); return; }
    auto next = [=](int st, int delayMs, int w) {
        QTimer::singleShot(delayMs, this, [=]() { saveStage(t, original, prevFile, tmp, dirtyPages, gate, st, w); });
    };
    FPDF_DOCUMENT raw = t->doc->raw();
    switch (stage) {
    case 0:
        PdfLinks::clearCache();
        cancelForeignAnnotTasks(t);
        stopThumbPool(t);
        trdoc::cancelAll(raw);           // khong cho: viec nen dung o ranh gioi lat
        next(1, 0, 0);
        return;
    case 1:
        if (trdoc::inflight(raw) > 0 && waitedMs < 2500) { next(1, 10, waitedMs + 10); return; }
        next(2, 0, 0);
        return;
    case 2: {
        // DE 21/12 (muc 2): luong UI khong cho s_pdfiumMutex. Khong lay duoc khoa ⇒ hen lai 10 ms;
        // qua 2,5 s thi bo qua buoc don cache (chi tiet kiem tra, khong anh huong noi dung).
        int left = 0;
        bool got = false;
        { TryPdfiumLock lock(__FILE__, __LINE__); if (lock.held()) { got = true; left = PageCache::trimDocument(raw, 40); } }
        if (!got && waitedMs < 2500) { next(2, 10, waitedMs + 10); return; }
        if (left > 0) { next(2, 0, 0); return; }
        break;
    }
    }
    endGate();   // truoc khi co the hien hop thoai loi trong saveCommit
    BusyCursor busy;
    saveCommit(t, original, prevFile, tmp, dirtyPages);
}

void MainWindow::finishSave(DocTab* t, const QString& original, const QString& prevFile,
                            const QString& tmp, const QSet<int>& dirtyPages) {
    BusyCursor busy;
    PdfLinks::clearCache();
    cancelForeignAnnotTasks(t);
    stopThumbPool(t);
    saveCommit(t, original, prevFile, tmp, dirtyPages);
}

// T3 (DE 19/12, buoc tach saveFile 2): phan sau ghi tmp (cong chan input + ghi /AP) - noi dung cu cua saveFile, khong doi hanh vi.
void MainWindow::saveFileAfterWrite(DocTab* t, const QString& original, const QString& prevFile, const QString& tmp, const QSet<int>& dirtyPages) {
struct Gate : QObject {
    bool eventFilter(QObject*, QEvent* e) override {
        switch (e->type()) {
        case QEvent::KeyPress: case QEvent::KeyRelease: case QEvent::ShortcutOverride: case QEvent::Shortcut:
        case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseButtonDblClick:
        case QEvent::Wheel: case QEvent::ContextMenu: case QEvent::Close:
        case QEvent::TabletPress: case QEvent::TouchBegin: case QEvent::TouchUpdate: case QEvent::TouchEnd:
            return true;
        default: return false;
        }
    }
};
auto* gate = new Gate;
qApp->installEventFilter(gate);
QTimer::singleShot(0, this, [=]() {
    if (!m_openDocs.contains(t)) { qApp->removeEventFilter(gate); delete gate; return; }
    if (!t->annotMgr) { saveStage(t, original, prevFile, tmp, dirtyPages, gate, 0, 0); return; }
    // UX_THAT 6.3: va /AP bang QPDF (mo+va+ghi+thay tep ~205-215 ms voi 1 FreeText cua ta) chay o luong nen —
    // chi doc/ghi tep tmp bang QPDF, khong cham PDFium/Qt; cong chan input van giu, UI chi ve lai.
    auto* w = new QFutureWatcher<bool>(this);
    AnnotationManager* mgr = t->annotMgr.get();
    connect(w, &QFutureWatcher<bool>::finished, this, [=]() {
        if (t) t->bgSaveBusy = false;   // T3: het chuoi luu nen (vá xong, thanh cong hoac loi)
        const bool ok = w->result();
        w->deleteLater();
        if (!ok) {
            qApp->removeEventFilter(gate); delete gate;
            if (m_openDocs.contains(t)) saveFileFail(t, tmp);
            return;
        }
        saveStage(t, original, prevFile, tmp, dirtyPages, gate, 0, 0);   // tu kiem tra m_openDocs
    });
    w->setFuture(QtConcurrent::run([mgr]() { return mgr->saveDocumentPatch(); }));
});
}

// T3 (DE 19/12, buoc tach saveFile): noi dung cu cua lambda saveFailed, khong doi hanh vi.
void MainWindow::saveFileFail(DocTab* t, const QString& tmp) {
    t->saveInFlight = false;   // DE 24/12 20h22 (1): het luu (that bai)
    // P1b (0921): bao RO ly do — nhat la khi /AP FreeText ngoai khong va duoc.
    // tmp la ban nhap, KHONG duoc thay the tep goc ⇒ don no di.
    QFile::remove(tmp);
    qWarning().noquote() << "[save] saveFailed userError=" << t->annotMgr->userError();   // T12 chan doan
    QMessageBox::warning(this, "Save",
        "Couldn't save — your original file has not been changed.\n\n" + t->annotMgr->userError());
    onSaveAsFile();
}

void MainWindow::saveCommit(DocTab* t, const QString& original, const QString& prevFile,
                            const QString& tmp, const QSet<int>& dirtyPages) {
    t->saveInFlight = false;   // DE 24/12 20h22 (1): het luu (thanh cong hoac loi, xem ben duoi)
    // 2. Release our own handles on the original so it can be overwritten
    //    (the open PDFium document + thumbnail pool lock the file on Windows).
    //    Huy ca request link dang bay truoc khi doc bi dong (SPEC_NO_SYNC_PAGELOAD).
    TextSelection::closeDocument(t->doc->raw());
    t->doc->close();
    if (t->renderer) t->renderer->setTileCache(nullptr);
    qWarning() << "[probeSave] step6 doc closed";

    // 3. Replace the original atomically (không xoá trước — xem báo cáo SAFESAVE).
    QString err;
    if (replaceFileAtomically(tmp, original, &err)) {
        QFile::remove(tmp);
        loadTabFile(t, original, /*structureChanged=*/false);    // reopen from the saved original
        if (t->thumbPool)
            for (int pg : dirtyPages)
                t->thumbPool->requestThumbnail(pg, /*priority=*/2);
        if (prevFile != original) removeWorkingCopy(prevFile);   // discard any page-edit working copy
        // TR-AG1 #4: ghi ra BẢN SAO ⇒ tab nhận bản mới làm tệp của mình + nhãn "⧉".
        if (!m_pendingCopyDest.isEmpty() && m_pendingCopyDest == original) {
            t->originalPath = original;
            t->isCopy = true;
            m_pendingCopyDest.clear();
        }
        t->dirty = false;
        updateTabDirty(t);
        showToast(t->isCopy ? "Saved a copy: " + QFileInfo(original).fileName().normalized(QString::NormalizationForm_C)
                              + " — original file untouched"
                            : "Saved: " + QFileInfo(original).fileName().normalized(QString::NormalizationForm_C), 3000);
        return;
    }
    qWarning() << "[save] replaceFileAtomically failed:" << err;

    // 4. Couldn't overwrite — reopen from the temp so the tab keeps its edits, then offer Save As.
    loadTabFile(t, tmp);
    QMessageBox::information(this, "Save",
        "Couldn't overwrite the original file — it may be open in another program, read-only, "
        "or locked by OneDrive while syncing.\n"
        "Your original file is untouched and nothing was lost.\n"
        "Your changes are kept — please choose a new place to save.\n\n"
        "Details: " + err);
    onSaveAsFile();
}

// Z2 vong 38 — probe-only: mo MergeDialog voi 2 tep gia de chup trang thai nut
// khi n>=2 (Add files phai xam, Merge xanh). KHONG dung ngoai harness.
void MainWindow::probeMergeShot(const QString& pngPath, bool withFiles) {
    MergeDialog dlg(m_editor.get(), this);
    if (withFiles) {
        dlg.probeAddFile(QStringLiteral("/tmp/z2mgdir/m1.pdf"));
        dlg.probeAddFile(QStringLiteral("/tmp/z2mgdir/m2.pdf"));
    }
    dlg.show();
    for (int i = 0; i < 8; ++i) {
        QApplication::processEvents(QEventLoop::AllEvents, 80);
        QThread::msleep(60);
    }
    dlg.grab().save(pngPath);
    dlg.close();
}

// 0927 LƯỢT 2 — probe hook. KHÔNG dùng ngoài harness.
QString MainWindow::probeSaveViaGui(QString* errOut) {
    auto* t = currentTab();
    if (!t) { if (errOut) *errOut = "khong co tab"; return QString(); }
    const QString target = t->originalPath;
    if (target.isEmpty()) { if (errOut) *errOut = "tab chua co originalPath"; return QString(); }
    // onSaveFile() sớm thoát nếu !dirty ⇒ đánh dấu như người dùng vừa sửa.
    t->dirty = true;
    updateTabDirty(t);
    qWarning().noquote() << "[probeSave] goi onSaveFile, target=" << target
                         << " annotMgr=" << (t->annotMgr ? "co" : "khong")
                         << " pagesNeedGenerate=" << t->pagesNeedGenerate.size();
    m_saveSync = qEnvironmentVariableIntValue("TR_PROBE_ASYNC_SAVE") <= 0;   // TR_PROBE_ASYNC_SAVE=1 ⇒ luu duong that (khong dong bo)
    onSaveFile();
    m_saveSync = false;
    qWarning().noquote() << "[probeSave] onSaveFile xong, size="
                         << QFileInfo(target).size();
    // onSaveFile() báo lỗi bằng QMessageBox (modal) — probe không bấm được.
    // Ta chỉ cần biết tệp có đổi mã không: so checksum trước/sau.
    QFileInfo fi(target);
    if (!fi.exists()) { if (errOut) *errOut = "tep khong con sau save"; return QString(); }
    return target;
}

// 0927 LƯỢT 2 — probe: onSaveFile trong event loop + timeout. Bản đồng bộ
// (probeSaveViaGui) treo vì các bước trong onSaveFile chờ việc nền (dừng pool
// thumbnail, hủy task ngoài) còn event loop thì không quay. Ở đây ta bơm
// processEvents trong khi chờ, và CÓ ĐỦNG thời gian ⇒ treo thì báo chứ không
// treo cả tiến trình.
bool MainWindow::probeSaveViaGuiAsync(QString* errOut) {
    auto* t = currentTab();
    if (!t) { if (errOut) *errOut = "khong co tab"; return false; }
    const QString target = t->originalPath;
    if (target.isEmpty()) { if (errOut) *errOut = "tab chua co originalPath"; return false; }
    t->dirty = true;
    updateTabDirty(t);

    // DE 24/12 20h22 (1): "xong" = onSaveFile da chay (started) VA het luu dang chay
    // (saveInFlight tat). Khong dung hen gio 1 s nua: ghi dia co the tre sau do.
    auto started = std::make_shared<bool>(false);
    QTimer::singleShot(0, this, [this, started]() {
        onSaveFile();
        *started = true;
    });
    QElapsedTimer el; el.start();
    // 🔴 0927 LƯỢT 3: đóng mọi hộp thoại MODAL phát sinh trong lúc chờ.
    // onSaveFile() (và onSaveAsFile khi trượt) báo lỗi bằng QMessageBox — hộp
    // modal đó chặn vòng lặp cho tới khi có người bấm, mà probe không có ai ⇒
    // treo tới hết 20 s rồi báo sai nguyên nhân. Đo 27/09: đúng lỗi này làm
    // --ftmulti-probe treo 60 s, không in dòng FTMULTI.
    auto closeModals = []() {
        for (int guard = 0; guard < 8; ++guard) {
            QWidget* w = QApplication::activeModalWidget();
            if (!w) break;
            if (auto* mb = qobject_cast<QMessageBox*>(w)) {
                qWarning().noquote() << "[probeSave] dong hop bao loi:" << mb->text();
            }
            w->close();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
    };
    auto finished = [&]() { return *started && !anySaveInFlight(); };
    while (!finished() && el.elapsed() < 20000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QCoreApplication::sendPostedEvents();
        closeModals();
        if (finished()) break;
        QThread::msleep(5);
    }
    // onSaveFile có thể báo lỗi rồi bật onSaveAsFile (QFileDialog) — đóng nốt
    // cho sạch để không treo ở hộp chọn tệp.
    closeModals();
    // Cho them mot nhip de cac viec nen gan (cap nhat tab, ve lai) ket thuc truoc khi doc tep.
    for (int i = 0; i < 4; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 25); QThread::msleep(5); }
    if (!finished()) {
        if (errOut) *errOut = "onSaveFile chua xong sau 20s (treo) — xem log [probeSave]";
        return false;
    }
    if (!QFileInfo(target).exists()) {
        if (errOut) *errOut = "tep khong con sau save";
        return false;
    }
    return true;
}

void MainWindow::onSaveAsFile() {
    auto* t = currentTab();
    if (!t) return;
    // DE 25/12 10h37 m2: probe (TR_PROBE_NO_SAVEAS=1) khong bao gio mo hop chon tep that; chi ghi dau vet roi tra ve.
    if (qEnvironmentVariableIsSet("TR_PROBE_NO_SAVEAS")) {
        fprintf(stdout, "[probe] can hop Save As\n");
        fflush(stdout);
        qWarning() << "[probe] can hop Save As";
        return;
    }
    if(m_contentEditSaveHandler && m_contentEditSaveHandler(t->serial,true))return;
#ifdef Q_OS_WIN
    // UX_THAT: hop thoai Save As cua he thong ton ~400 ms de tao tren luong UI (J7, 2/2 lan 384-402 ms) => chay o luong rieng nhu Open.
    if (m_openDlgBusy) return;
    m_openDlgBusy = true;
    const QString init = t->originalPath;
    const quintptr owner = quintptr(winId());
    const quint64 serial = t->serial;
    QPointer<MainWindow> self(this);
    QtConcurrent::run([self, init, owner, t, serial] {
        bool ok = false;
        const QString p = winPickPdfSave(owner, QStringLiteral("Save As"), init, &ok);
        QMetaObject::invokeMethod(qApp, [self, p, ok, init, t, serial] {
            if (!self) return;
            self->m_openDlgBusy = false;
            QString dest = p;
            if (!ok) dest = QFileDialog::getSaveFileName(self, "Save As", init, "PDF Files (*.pdf)");   // khong tao duoc hop thoai: QFileDialog
            if (dest.isEmpty()) return;
            if (!self->tabAlive(t, serial)) return;   // tab da dong trong luc hop thoai mo
            self->saveAsContinue(t, dest);
        }, Qt::QueuedConnection);
    });
#else
    QString dest = QFileDialog::getSaveFileName(
        this, "Save As",
        t->originalPath.isEmpty() ? QString() : t->originalPath,
        "PDF Files (*.pdf)");
    if (dest.isEmpty()) return;
    saveAsContinue(t, dest);
#endif
}

void MainWindow::saveAsContinue(DocTab* t, QString dest) {
    if (deferForMarkup(t, [this, t, dest] { saveAsContinue(t, dest); })) return;
    if (!dest.endsWith(".pdf", Qt::CaseInsensitive)) dest += ".pdf";

    const QString srcOriginal = t->originalPath;
    const QString prevFile    = t->doc->filePath();
    const QString tmp         = makeTmpPath(dest);

    if (t->annotMgr) {
        // Materialize deferred page content before saving
        for (int pg : t->pagesNeedGenerate)
            t->annotMgr->generateContentForPage(pg);
        t->pagesNeedGenerate.clear();
        t->annotMgr->setDocument(t->doc->raw(), tmp);
        if (!t->annotMgr->saveDocument()) {
            QMessageBox::warning(this, "Save As",
                "Could not write to:\n" + dest + "\n\n" + t->annotMgr->userError());
            QFile::remove(tmp);
            return;
        }
    }

    QString err;
    if (replaceFileAtomically(tmp, dest, &err)) {
        QFile::remove(tmp);
    } else {
        QMessageBox::warning(this, "Save As",
            "Could not write to:\n" + dest + "\n\n" + err);
        QFile::remove(tmp);
        return;
    }

    t->originalPath = dest;      // the tab now belongs to the new file
    saveAsReload(t, dest, prevFile, srcOriginal, 0, 0);
}

// UX_THAT: Save As gom ghi tep + dong 11 trang + mo lai trong 1 nhip (266 ms > 200). Chia nhip nhu saveStage
// (dong bot trang theo ngan sach 40 ms/nhip) roi moi loadTabFile.
void MainWindow::saveAsReload(DocTab* t, const QString& dest, const QString& prevFile, const QString& srcOriginal,
                              int stage, int waitedMs) {
    if (!m_openDocs.contains(t) || !t->doc) return;   // tab da dong giua chung
    FPDF_DOCUMENT raw = t->doc->raw();
    auto next = [=](int st, int delayMs, int w) {
        QTimer::singleShot(delayMs, this, [=]() { saveAsReload(t, dest, prevFile, srcOriginal, st, w); });
    };
    if (stage == 0) {
        PdfLinks::clearCache();
        cancelForeignAnnotTasks(t);
        stopThumbPool(t);
        trdoc::cancelAll(raw);
        next(1, 0, 0);
        return;
    }
    if (stage == 1) {
        if (trdoc::inflight(raw) > 0 && waitedMs < 2500) { next(1, 10, waitedMs + 10); return; }
        next(2, 0, 0);
        return;
    }
    if (stage == 2) {
        // DE 21/12 (muc 2): cung cach saveStage — khong cho khoa PDFium tren luong UI.
        int left = 0;
        bool got = false;
        { TryPdfiumLock lock(__FILE__, __LINE__); if (lock.held()) { got = true; left = PageCache::trimDocument(raw, 40); } }
        if (!got && waitedMs < 2500) { next(2, 10, waitedMs + 10); return; }
        if (left > 0) { next(2, 0, 0); return; }
    }
    loadTabFile(t, dest);
    if (prevFile != srcOriginal && prevFile != dest)
        removeWorkingCopy(prevFile); // discard a page-edit working copy, never the source original
    t->dirty = false;
    updateTabDirty(t);
    showToast("Saved as: " + QFileInfo(dest).fileName().normalized(QString::NormalizationForm_C), 4000);
}

const QList<AnnotInfo>& MainWindow::annotsForPage(DocTab* t, int page, bool* outOk) {
    // 0927 LƯỢT 10 (--no-annotscan): day la noi DUY NHAT doc danh sach chu thich
    // 1 trang (AnnotationManager::loadPage, :1992 va :2006) cho sidebar comment +
    // chon doi tuong. Tra rong, bao "khong ok" de ben goi giu du lieu cu.
    if (trNoAnnotScan()) {
        if (outOk) *outOk = false;
        static const QList<AnnotInfo> kEmpty;
        return kEmpty;
    }
    if (t->annotPageCache.contains(page)) {
        qDebug().noquote() << "[perf] annotsForPage page=" << page
                 << "cache=HIT count=" << t->annotPageCache[page].size();
        if (outOk) *outOk = true;
        return t->annotPageCache[page];
    }
    // 🔴 TUYET DOI khong chan luong giao dien: loadPage nhan outOk, neu khoa ban
    //    thi tra ve !ok va ben goi GIU NGUYEN du lieu cu, hen lai. Khong tra rong
    //    nhu the that su khong co annot (CRASH 01:52 30/08 + Cloud mat).
    bool ok = true;
    QList<AnnotInfo> list;
    if (t->annotMgr)
        list = t->annotMgr->loadPage(page, &ok);
    if (!ok) {
        // 🔴 VIỆC 1 (SPEC_SMOOTH_123 31/08): khoa ban → GIU NGUYEN du lieu cu dang hien,
        // KHONG xoa cache. DUONG THOAT BAT BUOC la day viec that sang LUONG NEN (loadPage
        // block hop le o QtConcurrent), KHONG phai hen lai bang GUI timer (livelock).
        qDebug().noquote() << "[annot] loadPage SKIP — khoa ban, day sang luong nen page=" << page;
        if (outOk) *outOk = false;
        if (!t->annotRetryPending.contains(page)) {
            t->annotRetryPending.insert(page);
            AnnotationManager* mgr = t->annotMgr.get();
            const int pg = page;
            auto res = std::make_shared<QList<AnnotInfo>>();
            // 🔴 LƯỢT 22: token đăng ký LÚC SPAWN (UI thread) — `mgr->document()`
            // được chốt NGAY tại đây, không đọc `mgr` trên luồng nền lúc tab chết.
            // mgr vẫn sống an toàn tới `delete t` vì shutdownTab chờ bgSync (dưới).
            trdoc::Task task(mgr ? mgr->document() : nullptr, "annotPage");
            auto fut = QtConcurrent::run([mgr, pg, res, task = std::move(task)] {
                if (!mgr) return;
                *res = mgr->loadPage(pg);   // blocking OK o luong nen
            });
            t->annotPageFuture = fut;
            t->addBgWait(fut);   // L22: chờ HẾT, slot bị đè theo trang — L22b: có dọn mục xong
            auto* w = new QFutureWatcher<void>(this);
            w->setFuture(fut);
            connect(w, &QFutureWatcher<void>::finished, this,
                    [this, w, t, pg, res, s = t->serial]() {
                w->deleteLater();
                if (!tabAlive(t, s)) return;   // tab dong — bo qua
                t->annotRetryPending.remove(pg);
                t->annotPageCache[pg] = *res;
                if (t == currentTab()) {
                    refreshCommentsForPage(t, pg);
                    refreshAnnotVisuals(t, pg);
                }
                auto cb = t->annotWaiters.take(pg);   // bam chon dang doi trang nay
                if (t->annotWaiters.isEmpty() && t->annotMgr) t->annotMgr->setUserBusy(false);
                if (cb) cb();
            });
        }
        if (t->annotPageCache.contains(page))
            return t->annotPageCache[page];   // tra du lieu cu (neu co)
        static const QList<AnnotInfo> kEmpty;
        return kEmpty;
    }
    QElapsedTimer _perf;
    _perf.start();
    t->annotPageCache[page] = list;
    qint64 ms = _perf.elapsed();
    qDebug().noquote() << "[perf] annotsForPage page=" << page
             << "cache=MISS count=" << list.size() << "ms=" << ms;
    if (outOk) *outOk = true;
    return t->annotPageCache[page];
}

void MainWindow::invalidateAnnotPage(DocTab* t, int page) {
    t->annotPageCache.remove(page);
    // 🔴 LÁT C 0902: visualsCache GIU LAI — no la nen de duong CẬP NHẬT CÓ CHỌN LỌC
    // (mergeAnnotVisuals) tron delta vao, thay vi pha no di de roi nap lai ca trang
    // phai xep hang 1–2,4 giay sau bo dung trang. An toan: moi lan su dung van kiem
    // `visualsRev == pageRevision` (moi mutation deu bump revision), va moi thay doi
    // KHONG co delta (vd annot ngoai bi xoa) se truh thanh cache-miss → nap lai.
    if (t->heavyRegionPage == page)
        t->heavyRegionPage = -1;   // LAT C: noi dung doi — anh region cu het han
    // LAT G: noi dung trang doi => handle rieng (danh sach annot da cu) phai NAP LAI,
    // va danh dien vung nhin phai reset de lan goi theo su kien dung lai BAT KE vung
    // nhin co doi khong (neu khong, chot vung-nhin-seen chan luon viec ve chu thich moi).
    if (t->heavyRegionPages.contains(page)) {
        t->heavySeenPage = -1;
        if (t->heavyPrivIndex == page) {
            if (t->heavyRegionBuilding) t->heavyPrivStale = true;   // dang render: cho tac vu nap lai
            else closeHeavyPriv(t);                                  // re: dong ngay
        }
    }
    // LAT E 09/02 (UU TIEN 2): trang nang nen vector ve chu thich TU ANH VUNG, khong
    // tu lop vector (lop vector KHONG chua annot). Chu thich vua tao/xoa phai duoc
    // dung lai NGAY — goi thang updateHeavyRegion tu su kien chu thich doi (giu nguyen
    // nhu ban tham chiếu latABCDEFG, chi bo dong ho polling 1s); no tu guard (khong
    // phai trang hien hanh / khong heavy / dang dung thi no return), nen goi vo hai.
    if (t->heavyRegionPages.contains(page) && t == currentTab()
        && t->currentPage == page && t->view)
        updateHeavyRegion(t);
    t->fgnDeferred.remove(page);   // noi dung doi — duoc hoan lai toi da 1 lan cho lan hien moi
    if (t->fgnLayer && t->fgnLayer->pageIndex() == page) {
        t->fgnLayer.reset();
        if (t->view) t->view->setForeignAnnotLayer(nullptr);
    }
    // 🔴 LƯỢT 39: chu thich doi (tao/xoa) => reset dang ky xep hang cho trang nay
    // de refreshAnnotVisuals lan toi bao gio co yeu cau LUON dung lai, khong de
    // retry counter canh trang vĩnh viễn invisible.
    t->visualsRetry.remove(page);
    t->visualsHeavyDue.remove(page);
}

void MainWindow::buildVectorLayer(DocTab* t, int pageIndex, bool force) {
    // LÁT B 09/02: "da co lop cho trang nay chua" doc tu KHO CHUNG (vecLayers), khong con
    // lop rieng mot nua. Continuous co the da nap san trang nay -> Single khoi dung lai.
    if (t->vecBuilding.contains(pageIndex)
        || (!force && t->vecLayers.contains(pageIndex)))
        return;
    int pg = pageIndex;
    // force = "noi dung trang DA DOI, dung lai di". Tu day tro di trang nay KHONG duoc lay
    // tu cache .torvec nua (cache khoa theo hash file tren dia, khong thay doi trong bo nho).
    if (force) t->torvecDirty.insert(pg);
    t->vecBuilding.insert(pg);
    auto layer = std::make_shared<VectorLayer>();
    auto* w = new QFutureWatcher<bool>(this);
    connect(w, &QFutureWatcher<bool>::finished, this, [this, w, t, pg, layer, s = t->serial]{
        w->deleteLater();
        if (!tabAlive(t, s)) return;   // 🔴 L20: chốt TRƯỚC khi dereference (t có thể đã bị closeJob delete)
        t->vecBuilding.remove(pg);
        if (t->currentPage != pg) return;
        if (t != currentTab()) return;
        if (w->result()) {
            setTabVectorLayer(t, layer, pg);
        } else {
            setTabVectorLayer(t, nullptr, pg);
        }
    });
    FPDF_DOCUMENT d = t->doc->raw();
    const QString pdfPath = t->pdfPath;
    const quint64 pdfHash = t->pdfHash;
    const QString docPath = t->doc->filePath();
    const bool allowCache = !t->torvecDirty.contains(pg);
    // 🔴 LƯỢT 22: token đăng ký LÚC SPAWN, RAII move vào lambda (beginClose thấy
    // cả task xếp hàng). Vec build KHÔNG vào bgSync — build CAD tới 14 s, chờ trên
    // UI là đứng hình; thân task không đọc `t->` (chỉ layer/d), token + shared_ptr
    // vecGen bảo vệ đủ.
    trdoc::Task task(d, "VectorLayer::build/markup");
    w->setFuture(QtConcurrent::run([layer, d, pg, pdfPath, pdfHash, docPath, allowCache,
                                    task = std::move(task)]{
        // Thu cache .torvec truoc — nap nhanh gap 45 lan so voi dung lai tu PDF.
        // Khoa cache co the chua kip dat (initWatcher chay bat dong bo). Tu bu: hashFile chi
        // doc 128 KB (64 KB dau + 64 KB cuoi) nen re, an toan goi o luong nen.
        const QString keyPath = pdfPath.isEmpty() ? docPath : pdfPath;
        const quint64 keyHash = pdfHash ? pdfHash : (quint64)TileCacheFile::hashFile(keyPath);
        if (allowCache && VectorCache::tryLoad(*layer, keyPath, keyHash, pg)) return true;
        // Đường MARKUP (ghi chú vừa thêm/xoá) vẫn dựng lại dù người dùng có đang
        // nhìn hay không — nhưng tài liệu đang đóng thì dừng ngay.
        if (task.cancelled()) return false;
        // `[&task]`: Task KHONG copy được (giữ số đếm trong sổ) — bắt buộc bắt tham chiếu.
        if (!layer->build(d, pg, [&task]() { return task.cancelled(); })) return false;
        if (allowCache) VectorCache::trySave(*layer, keyPath, keyHash, pg);
        return true;
    }));
}

void MainWindow::ensureForeignAnnotLayer(DocTab* t, int pageIndex) {
    if (!t || !t->doc || !t->doc->isOpen() || !m_openDocs.contains(t)) return;
    // 0927 LƯỢT 10 (--no-fgn): KHONG dung lop bu chu thich ngoai. Chan O DAY
    // (truoc ca ca logic DEFER/CountObjects/canFastPath) ⇒ khong schedule task nao,
    // khong render trang, khong giu khoa pdfium. ForeignAnnotLayer::build /
    // ::buildRegion cung chan rieng (core/ForeignAnnotLayer.cpp) cho duong goi
    // truc tiep tu MainWindow.cpp:757 (vung bù zoom cao) va tu harness headless.
    if (trNoFgn()) return;
    // (2026-08-30): Khoi dem FPDFPage_CountObjects o day la CHET — bien `objs` tinh roi
    // khong ai dung (chot C3 ngay duoi). Nhung no van lay TimedPdfiumLock TREN LUONG GIAO
    // DIEN: tren trang 2,54 trieu path moi lan dem la vai giay dung app (da do 34s). Da xoa.
    // C3 (owner chot 2026-08-30): BO nhanh "trang nang => SKIP" — no chan markup VINH
    // VIEN tren trang quai vat, Owner khong chap nhan. Thay bang: chi dung lop bu SAU
    // KHI trang da co noi dung de ve. Trang chua co noi dung (chua co lop vector san
    // sang VA chua co anh raster) => HOAN lai, lan goi sau se dung. Khi da co noi dung
    // roi (trang da hien ra) thi dung lop bu binh thuong: chay o luong nen, do phan giai
    // maxPx da thich ung theo zoom. Muc tieu: trang quai vat HIEN NGAY bang lop vector,
    // markup xuat hien sau vai giay — thay vi khong bao gio co markup.
    const bool hasRaster = (m_fastMode && m_continuousView)
                              ? m_continuousView->pageHasContent(pageIndex)
                              : (t->view && t->view->hasImage());
    if (!pageBaseIsVector(t, pageIndex) && !hasRaster) {
        // Trang CHUA co gi de ve thuc su: moi hoan 1 lan. Lan goi sau BUOC PHAI dung —
        // neu khong trang khong bao gio co lop vector thi markup mat VINH VIEN (30/08:
        // trang 110 objects bi hoan vo han vi baseVector=false). Xoa danh dau khi doi trang.
        if (t->fgnDeferred.contains(pageIndex)) {
            qDebug().noquote() << "[fgnlayer] dung sau DEFER page=" << pageIndex
                               << "baseVector=" << pageBaseIsVector(t, pageIndex);
        } else {
            t->fgnDeferred.insert(pageIndex);
            qDebug().noquote() << "[fgnlayer] DEFER lan 1 page=" << pageIndex
                               << "baseVector=" << pageBaseIsVector(t, pageIndex);
            return;
        }
    }
    // MUC 3 (SPEC_PERF_FGNLAYER_ADAPTIVE 2026-08-30): trang nang >400K object thi
    // KHONG duoc dung lop bu. FPDF_RenderPageBitmap trong ForeignAnnotLayer::build
    // giu khoa 14s+ va m_cancel chi kiem TRUOC khi lay khoa — PDFium khong cho huy
    // giua chung. Thay bang: ep trang ve RASTER (forceRasterPage) — da co FPDF_ANNOT.
    // So object lay tu PdfRenderer::pageObjectCount (da cache, KHONG lay khoa pdfium).
    if (t->renderer) {
        int objCount = t->renderer->pageObjectCount(pageIndex);
        if (!t->renderer->pageObjectCountKnown(pageIndex) && t->renderer->countByPool()) {
            // DE 30/12 06h20: tien trinh phu dang dem ⇒ chua co so: HOAN (DEFER), KHONG mo trang o day
            // (PageCache::acquire giu khoa PDFium ~4 s). Khong ep raster: trang dang nhin se trang cho
            // raster ve xong. Khi pool gui so, objectCountReady goi lai ensureForeignAnnotLayer.
            t->fgnDeferred.insert(pageIndex);
            qDebug().noquote() << "[fgnlayer] DEFER - pool dang dem, cho so object page=" << pageIndex;
            return;
        }
        if (!t->renderer->pageObjectCountKnown(pageIndex)) {
            // SAI THU TU khoi dong (do 02/09): so object den muon 2,7 gi (heavycap pre-count)
            // trong khi ensureForeignAnnotLayer can ngay => 2 trang hien tai bi DEFER.
            // Phep dem FPDFPage_CountObjects chi ton 0 ms, NHUNG PageCache::acquire PHAI
            // phan tich CA TRANG (do 2 giay tren trang 2,54 trieu object). Khoa CHAN o day
            // da dung luong giao dien 7,1 gi (log 02/09, ke om khoa: GiuSuot 2,9 gi).
            // LUONG GIAO DIEN khong duoc di cho khoa pdfium — TryPdfiumLock y het
            // AnnotationManager::loadPage: lay duoc thi dem; khong lay duoc thi HOAN va
            // de luong nen lam (luot ve nen xong phat objectCountReady -> goi lai, noi 4324).
            // DE 21/12 05h50 (cold_first_zoom, [zsblock] 4758 ms): luong UI KHONG nap trang de dem object nua.
            // PageCache::acquire tren trang 840k object = ~4,7 s giu s_pdfiumMutex tren luong chinh.
            // Hoan lai; dem o luong nen (token + addBgWait); xong moi goi lai tren luong chinh (noi objectCountReady).
            t->fgnDeferred.insert(pageIndex);
            qDebug().noquote() << "[fgnlayer] DEFER - chua biet so object, dem o luong nen page=" << pageIndex;
            if (!t->fgnCountInFlight.contains(pageIndex)) {
                t->fgnCountInFlight.insert(pageIndex);
                PdfRenderer* rend = t->renderer.get();
                FPDF_DOCUMENT raw = t->doc->raw();
                const quint64 serial = t->serial;
                trdoc::Task task(raw, "fgnCount");
                // DE 29/12 E12 (c): lời gọi về KHÔNG giữ `this` trần — giữ cờ sống + context qApp.
                auto alive = m_uiAlive;
                auto closing = t->closing;
                auto fut = QtConcurrent::run([this, t, serial, rend, raw, pageIndex, task = std::move(task), alive, closing] {
                    int n = -1;
                    // DE 25/12 muc 2: dem object (nen) cho vung dang nhin co hinh truoc.
                    // DE 29/12 E12 (a): cho vung nhin co hinh CUNG thoat khi tab/app dang dong
                    // (waitVisibleRegionFirst cu chan 30 s khong xem cờ dong ⇒ bgWait treo ⇒ closeJob pending).
                    if (!m2Off()) {
                        QElapsedTimer wv; wv.start();
                        while (visibleRegionWaiting() && wv.elapsed() < 30000
                               && !rend->isClosing() && !closing->load(std::memory_order_acquire)
                               && alive->load(std::memory_order_acquire))
                            QThread::msleep(20);
                    }
                    // DE 29/12 muc 1: dem object giu khoa PDFium 170 ms ⇒ UI cho khoa khi dang sua/chuot/phim.
                    // Luong nen nhuong toi khi het cua so 2 s (co chan tren de khong treo vo han).
                    {
                        QElapsedTimer wq; wq.start();
                        // DE 29/12 muc A: FPDF_LoadPage khong ngat duoc ⇒ KHONG bat dau nap khi con sua/chuot trong 2 s.
                        // Tran 60 s chi de khong treo vo han khi nguoi dung thao tac lien tuc.
                        // DE 29/12 E12 (a): tab/app dang dong (co closing do shutdownTab, alive=false khi ~MainWindow) ⇒ thoat ngay.
                        while ((editRecentNow() || inputRecentNow()) && wq.elapsed() < 60000
                               && !rend->isClosing() && !closing->load(std::memory_order_acquire)
                               && alive->load(std::memory_order_acquire))
                            QThread::msleep(50);
                    }
                    // DE 22/12 (muc 1b): dang huy/thoat ⇒ KHONG mo trang nang (khong lay khoa, khong FPDF_LoadPage).
                    // DE 29/12 muc 1 (Do lockhold MainWindow:5447 ~175 ms): khong giu khoa suot viec dem.
                    // Nap trang giu khoa ngan; dem object theo lat ~2000, nha khoa giua cac lat
                    // (PageBorrow giu trang khong bi duoi; release() an toan khi khong giu khoa).
                    // DE 30/12 03h40 luat 2 / 29/12 muc A: nguoi dung vua sua thi KHONG mo trang nua
                    // (FPDF_LoadPage giu khoa, copy/paste phai doi). Bo luot dem, lan sau xep lai.
                    // DE 30/12 06h20: pool dang bat (countByPool) thi KHONG mo trang o day (PageCache::acquire giu khoa);
                    // duong nay chi con cho khi pool tat hoac chet.
                    if (!rend->isClosing() && !closing->load(std::memory_order_acquire)
                        && alive->load(std::memory_order_acquire) && !editRecentNow()
                        && !rend->countByPool()) {
                        FPDF_PAGE pg = nullptr;
                        {
                            TimedPdfiumLock lk(__FILE__, __LINE__, pageIndex);
                            pg = PageCache::acquire(raw, pageIndex);
                        }
                        if (pg) {
                            PageCache::PageBorrow b(raw, pageIndex);   // RAII — cap doi acquire
                            int nObj = 0;
                            {
                                TimedPdfiumLock lk(__FILE__, __LINE__, pageIndex);
                                nObj = FPDFPage_CountObjects(pg);
                            }
                            n = nObj;
                            if (PdfRenderer::heavyRecursiveEnabled()) {
                                constexpr int kSlice = 2000;
                                for (int from = 0; from < nObj; from += kSlice) {
                                    // Nguoi dung bat dau sua giua chung ⇒ bo dem, tra khoa ngay.
                                    if (editRecentNow()) { n = -1; break; }
                                    TimedPdfiumLock lk(__FILE__, __LINE__, pageIndex);
                                    n += PdfRenderer::heavyObjectCountSlice(pg, from, std::min(from + kSlice, nObj));
                                }
                            }
                        }
                    }
                    if (n >= 0) rend->setPageObjectCount(pageIndex, n);
                    // DE 29/12 E12 (c): cửa sổ đã đóng ⇒ không gọi về UI (không đụng QObject::thread của `this`).
                    if (!alive->load(std::memory_order_acquire)) return;
                    QMetaObject::invokeMethod(this, [this, t, serial, pageIndex] {
                        if (!m_openDocs.contains(t)) return;   // tab da dong: khong dong vao t nua
                        t->fgnCountInFlight.remove(pageIndex);
                        if (t->serial != serial) return;
                        ensureForeignAnnotLayer(t, pageIndex);
                    }, Qt::QueuedConnection);
                });
                t->addBgWait(fut);
            }
            return;
        }
        if (objCount > 400000) {
            qDebug().noquote() << "[fgnlayer] SKIP - trang nang objects=" << objCount << "page=" << pageIndex;
            // LAT C 09/02: tran 400000 chan LOP BU TOAN TRANG (ForeignAnnotLayer::build —
            // 87,8 giay/trang, giu khoa 14s+ khong huy duoc) — KHONG giết nen vector nua.
            // Trang ma overlay ve duoc het chu thich (canFastPath) thi khong can gi ca.
            // Trang can bo: chu thich ve theo VUNG NHIN bang o clip tung annot
            // (renderAnnotRegion — 18,6 ms/o do tren chinh trang nay), nen vector van la
            // nen. Nen vector dung duoc ⇒ du ca hai; nen vector KHONG dung duoc thi
            // updateHeavyRegion khong cho ra dau, view tu o lai raster (raster da co
            // FPDF_ANNOT) ⇒ thà cham con hon mat chu thich.
            // TORREADER_NOHEAVYROI=1: ve lenh cu (vat nen vector) — dung cho A/B nghiem thu.
            if (!canFastPath(t, pageIndex)
                && !qEnvironmentVariableIsSet("TORREADER_NOHEAVYROI")) {
                t->heavyRegionPages.insert(pageIndex);
                if (t->view) t->view->setVectorAnnotSafe(pageIndex, true);
                updateHeavyRegion(t);
            } else {
                forceRasterPage(t, pageIndex);
            }
            return;
        }
    }
    // 🔴 CHI dung lop nay khi trang THUC SU ve bang lop vector. Nen raster von da co san
    //    chu thich (co FPDF_ANNOT) nen khong can bu. Thieu chot nay => dung lop vo ich,
    //    ton 9 giay giu khoa pdfium tren trang nang (do that 2026-08-09).
    // 🔴 CHOT MOI (2026-08-19): `overlayCapable` = lop overlay QPainter ve duoc MOI annot
    //    tren trang — va `loadPageVisuals` append visual cho MOI annot, KHONG loc TRUID,
    //    tuc annot NGOAI cung da duoc overlay ve. Vay dung them lop bu la THUA HOAN TOAN.
    //    Do that: lop bu nay ton 1,4s (ranh) den 87,8s (ket) MOI TRANG, render ca trang
    //    3999x2828 HAI LAN chi de tim ~3.700 pixel. Chi dung no khi overlay BO TAY.
    // MUC 1 (SPEC_PERF_FGNLAYER_ADAPTIVE 2026-08-30): lop bu chi de HIEN THI o zoom hien tai.
    // Zoom cao sau do da co buildRegion() lo vung net. Render 4000px khi man hinh chi ve
    // ~1300px la thua >9 lan dien tich (do 30/08: 7,5 s/trang giu khoa pdfium).
    const double zoomNow = t->view ? t->view->zoom() : 1.0;
    const QSizeF pagePt  = t->vecLayers.contains(pageIndex)
                             ? t->vecLayers.value(pageIndex)->pageSizePt()
                             : ((m_fastMode && m_continuousView)
                                 ? m_continuousView->pageSizePt(pageIndex) : QSizeF());
    const double longSidePt = (std::max)(pagePt.width(), pagePt.height());
    const double dpr = t->view ? t->view->devicePixelRatioF() : 1.0;
    int maxPx = int(std::ceil(longSidePt * zoomNow * dpr * 1.15));
    maxPx = std::clamp(maxPx, 900, int(PdfRenderer::kFullRenderMaxPx));

    const bool hasLayer = t->fgnLayer && t->fgnLayer->pageIndex() == pageIndex;
    // MUC 2 (SPEC_PERF_FGNLAYER_ADAPTIVE 2026-08-30): lop bu gan voi mot muc zoom.
    // Chi dung lai khi PHONG TO dang ke (zoomNow > m_builtZoom * 1.6) — thu nho dung
    // lai anh cu van net, tranh bom viec moi nac zoom.
    const bool needRebuild = hasLayer && zoomNow > t->fgnLayer->builtZoom() * 1.6;

    // 🔴 QUAY LUI 2026-09-01: da thu bo dieu kien "nen phai la vector" de pha vong luan quan.
    // Ket qua: lop bu VAN dung ra ANH RONG (diffPx=0) ngay ca tren tep co Note vang ro rang
    // (da dem duoc 76 pixel vang trong anh PDFium cua chinh tep do) ⇒ loi nam SAU HON, o chinh
    // phep so sanh hai luot ve cua ForeignAnnotLayer, khong phai o dieu kien goi.
    // ⇒ Khong dung lop bu nhieu hon vo ich. Giu nguyen dieu kien cu cho toi khi sua duoc phep so sanh.
    if (!canFastPath(t, pageIndex)
        && t->visualsHasForeign.value(pageIndex, false)
        && pageBaseIsVector(t, pageIndex)
        && !t->fgnBuilding.contains(pageIndex)
        && (!hasLayer || needRebuild)) {
        int pgF = pageIndex;
        t->fgnBuilding.insert(pgF);
        // LỖI 3 0902 (GIU LOP): ghi noi dung trang luc bat dau dung. pageRevision chi la
        // QHash lookup (khong lay khoa pdfium) — lay o luong giao dien truoc khi chay nen.
        const quint32 revAtStart = t->annotMgr ? t->annotMgr->pageRevision(pgF) : 0;
        auto fl = std::make_shared<ForeignAnnotLayer>();
        fl->setBuiltZoom(zoomNow);
        qDebug().noquote() << "[fgnlayer] maxPx=" << maxPx
                           << " zoom=" << zoomNow
                           << " page=" << pgF
                           << " rebuild=" << needRebuild;
        auto* wf = new QFutureWatcher<bool>(this);
        connect(wf, &QFutureWatcher<bool>::finished, this, [this, wf, t, pgF, fl, revAtStart, s = t->serial]{
            wf->deleteLater();
            // 🔴 Guard PHIEN DAU TIEN: tab co the da dong va t da bi xoa (closeJob chay
            //    o luong nen). Chi so sanh con tro, KHONG duoc lay gi cua t khi chua soat.
            if (!tabAlive(t, s)) return;
            t->fgnBuilding.remove(pgF);
            if (t->fgnFuture.isValid()) t->fgnFuture = QFuture<bool>();
            t->fgnPending.reset();
            // LỖI 1 0902: `t->currentPage` la trang o TAM man hinh (pageAtCenter), KHONG
            // phai trang vua thao tac chu thich. Continuous luu lop bu THEO TRANG
            // (setForeignAnnotLayer(pgF,...)) va nhieu trang cung song → dung tam de
            // quyet discard se VUT layer cua trang vua chu thich khi tam lech trang
            // (cung ho pageAtCenter 31/08: "trang dang xem khong ai ve"). Single van
            // discard khi doi trang (chi mot trang hien thoi).
            if (t->currentPage != pgF && !(m_fastMode && m_continuousView)) return;
            if (t != currentTab()) return;
            if (wf->result()) {
                t->fgnLayer = fl;
                if (t->view) t->view->setForeignAnnotLayer(fl);
                // C2 (owner chot 2026-08-30): day lop bu xuong ContinuousView — Single
                // chi ve markup qua lop bu, Continuous phai lam DUNG NHU vay.
                if (m_fastMode && m_continuousView && t == currentTab())
                    m_continuousView->setForeignAnnotLayer(pgF, fl);
            } else {
                // LỖI 3 0902 (GIU LOP — owner): "KHONG tao duoc gia tri moi" ≠ "gia tri cu SAI".
                // Luot dung that bai do tranh chap/huy (build() tra false) o day truoc day VUT
                // luon lop dang hien thi tot va khong ai dat lenh dung lai → chu thich bien
                // mat den khi su kien khac vo tinh kich (do: 4/23 luot bi vat, "[fgnlayer]
                // set page= -1"). Phan biet hai ca bang pageRevision (moi mutation cua annot
                // deu bump — AnnotationManager::bumpPageRevision):
                //   • NOI DUNG KHONG DOI → lop cu van DUNG (cham nhat la thieu net o zoom
                //     moi — thà cũ còn hơn mất) → GIU NGUYEN, khong cham vao view.
                //   • NOI DUNG DA DOI giua luot dung (rev khac) → lop cu SAI → BAT BUOC vat
                //     (rang buoc 4). invalidateAnnotPage da vat t->fgnLayer + Single view
                //     khi no bump rev, con lop THEO TRANG cua Continuous thi no khong cham
                //     → vat tai day, hep dung trang pgF.
                // Ca hai ca deu danh dau fgnDeferred ( cung co che voi DEFER khoa ban o
                // 1867) de SU KIEN KE TIEP nhet len: continuousPageReady (~4694) dut qua
                // fgnDeferred goi lai ensureForeignAnnotLayer; Single co zoomChanged (6016)
                // va doi trang (5858) goi truc tiep — dieu kien "!hasLayer || needRebuild"
                // van con dung nen se dung lai. KHONG timer, KHONG polling.
                const bool contentChanged =
                    t->annotMgr && t->annotMgr->pageRevision(pgF) != revAtStart;
                t->fgnDeferred.insert(pgF);
                if (contentChanged) {
                    if (t->fgnLayer && t->fgnLayer->pageIndex() == pgF) {
                        t->fgnLayer.reset();
                        if (t->view) t->view->setForeignAnnotLayer(nullptr);
                    }
                    if (m_fastMode && m_continuousView && t == currentTab())
                        m_continuousView->setForeignAnnotLayer(pgF, nullptr);
                    qDebug().noquote() << "[fgnlayer] build FAIL page=" << pgF
                                       << "- noi dung doi → vat lop cu, DEFER dung lai";
                } else {
                    qDebug().noquote() << "[fgnlayer] build FAIL page=" << pgF
                                       << "- GIU lop cu, DEFER cho su kien ke tiep dung lai";
                }
            }
        });
        FPDF_DOCUMENT df = t->doc->raw();
        t->fgnPending = fl;
        // 🔴 LƯỢT 22: token lúc SPAWN + bgSync — fgnFuture là SLOT, hai trang build
        // song song thì cái cũ bị ghi đè và cancelForeignAnnotTasks không chờ nó.
        trdoc::Task task(df, "fgnlayer/build");
        t->fgnFuture = QtConcurrent::run([fl, df, pgF, maxPx, task = std::move(task)]{
            return fl->build(df, pgF, maxPx);
        });
        wf->setFuture(t->fgnFuture);
        t->addBgWait(t->fgnFuture);   // L22/L22b
    }
}

// Huy + cho xong moi tac vu lop bu (ForeignAnnotLayer) DANG THAM CHIEU toi
// FPDF_DOCUMENT sap bi dong/giai phong. Phai goi TRUOC khi dong doc — neu khong tac vu
// nen con so huu df chet, pdfium ghi vao vung da giai phong => CRASH (30/08 16:53:21,
// pdfium.dll 0xc0000005). Co co huy nen cho xong rat nhanh, khong dong bang UI.
void MainWindow::cancelForeignAnnotTasks(DocTab* t) {
    if (!t) return;
    if (t->fgnPending) {
        const int pg = t->fgnPending->pageIndex();
        t->fgnPending->cancel();
        qDebug().noquote() << "[fgnlayer] CANCEL page=" << pg
                           << "(huy vi tai lieu dang dong)";
    }
    if (t->fgnLayer) t->fgnLayer->cancel();
    if (t->fgnFuture.isValid()) t->fgnFuture.waitForFinished();
    if (t->fgnRegionFuture.isValid()) t->fgnRegionFuture.waitForFinished();
    // LAT C: tac vu buildRegion cua che do trang nang cung nam con tro FPDF_DOCUMENT —
    // phai huy + cho xong TRUOC khi doc bi dong (ngu crash 30/08 nhu lop bu toan trang).
    if (t->heavyRegionCancel) t->heavyRegionCancel->storeRelease(1);
    if (t->heavyRegionFuture.isValid()) t->heavyRegionFuture.waitForFinished();
    t->heavyRegionCancel.reset();
    t->heavyRegionFuture = QFuture<bool>();
    t->heavyRegionBuilding = false;  // watcher co the chua kip chay khi UI thread busy
    t->heavyRegionPage = -1;
    // LAT G: tac vu da xong (waitForFinished) => main thread nam handle rieng, dong an toan
    // TRUOC khi doc bi dong/giai phong (neu khong handle tro toi doc da chet = crash/ro ri).
    closeHeavyPriv(t);
    t->heavySeenPage = -1; t->heavySeenZoom = 0.0; t->heavySeenVis = QRect();
    t->fgnPending.reset();
}

// 0903 — VĂNG APP KHI ĐÓNG TAB. Worker cua ThumbnailRenderPool render bang CUNG
// FPDF_DOCUMENT voi doc va xuong PDFium tren luong rieng. Chung cua with net PDFium
// tren UI thread (dong view, mo tab Welcome, clearCache) = STATUS_BREAKPOINT trong
// pdfium.dll. close() = stop() + wait() → worker thoat HAN truoc khi tiep tuc don doc.
// Chong song giua worker va cac net PDFium tren UI thread chinh la nguyen nhan crash.
// wait() CO BUOC (~<=100ms): stop() don hang doi va run() break ngay khi m_stop,
// khong drain pending; worker chi con xong 1 slice render (~50ms) dang chay.
void MainWindow::stopThumbPool(DocTab* t) {
    if (t && t->thumbPool) t->thumbPool->close();
}

bool MainWindow::deferForMarkup(DocTab* t, std::function<void()> action) {
    if (t->markupCommits.isEmpty()) return false;
    // DE 28/12 04h50 (muc 4): Save/Close/Undo... cho hang doi markup (ghi PDFium) trong truoc khi chay.
    static int deferLogCount = 0;
    if (deferLogCount++ < 50)
        qDebug().noquote() << "[defer] cho hang doi markup n=" << t->markupCommits.size();
    QTimer::singleShot(8, this, [this, t, serial = t->serial, action] {
        if (tabAlive(t, serial) && !deferForMarkup(t, action)) action();
    });
    return true;
}

void MainWindow::queueMarkup(DocTab* t, int page, AnnotTool tool, QPointF start, QPointF end,
                             const QVector<QPointF>& points) {
    if (!t->annotLayer) {
        // YEU_CAU_LINE_STICKY: net ve khi lop chu thich chua tai xong bi bo am tham. Bao cho nguoi dung.
        qWarning() << "[markup] stroke dropped: annotation layer not ready, page" << page;
        showToast("Annotations are still loading. Please draw again in a moment.", 3000);
        return;
    }

    const bool wasEmpty = t->markupCommits.isEmpty();
    t->markupCommits.append({page, tool, m_annotStyle, start, end, points});
    if (wasEmpty) t->markupUrgency = std::make_shared<UrgentPdfiumScope>(true);
    if (t->annotMgr) t->annotMgr->setUserBusy(true);
    // The idle trimmer must preserve a page while its accepted strokes are queued.
    if (t->renderer) t->renderer->markAnnotDirty(page);
    t->dirty = true;
    updateTabDirty(t);
    updateUndoActions();
    // Owner 15/12: cong cu ve (Line/Arrow/Rect/Ellipse/Cloud/Freehand/Highlight) GIU NGUYEN sau moi net
    // nhu Bluebeam/AutoCAD — ve tiep khong phai bam lai lenh; Esc / H moi ve Hand.
    if (wasEmpty) processMarkupCommits(t, t->serial);
}

void MainWindow::queueMarkupAction(DocTab* t, int page, std::function<bool()> tryRun) {
    if (!t || !t->annotLayer) return;
    const bool wasEmpty = t->markupCommits.isEmpty();
    DocTab::MarkupCommit request{};
    request.page = page;
    request.enqueuedMs = QDateTime::currentMSecsSinceEpoch();
    // DE 28/12: lenh sua cho trong hang giu EditPendingScope; go khoi hang (xong/huy) thi tu nha.
    // Tile ve o thay co nay se nhuong khoa, de lenh markup chay duoc (xem TileRenderPdfium.cpp).
    auto editHold = std::make_shared<EditPendingScope>();
    request.tryRun = [editHold, f = std::move(tryRun)]() { return f(); };
    t->markupCommits.append(std::move(request));
    if (wasEmpty) t->markupUrgency = std::make_shared<UrgentPdfiumScope>(true);
    if (t->annotMgr) t->annotMgr->setUserBusy(true);
    if (t->renderer) t->renderer->markAnnotDirty(page);
    updateUndoActions();
    if (wasEmpty) QTimer::singleShot(0, this, [this, t, serial = t->serial] {
        processMarkupCommits(t, serial);
    });
}

void MainWindow::queueNoteMarkup(DocTab* t, int page,
                                 std::function<AnnotationManager::TryCreateResult()> tryCreate,
                                 MarkupUndoEntry undo, bool returnToPan) {
    if (!t || !t->annotLayer) return;
    queueMarkupAction(t, page, [this, t, page, serial = t->serial,
                                tryCreate = std::move(tryCreate), undo = std::move(undo),
                                returnToPan]() mutable {
        if (!tabAlive(t, serial)) return true;
        const auto result = tryCreate();
        if (result == AnnotationManager::TryCreateResult::Busy) return false;
        if (result == AnnotationManager::TryCreateResult::Failed) {
            showToast("Couldn't create the annotation. Please try again.", 5000);
            return true;
        }
        undo.uid = t->annotMgr->lastCreatedUid();
        if (!undo.uid.isEmpty()) pushUndo(t, undo);
        t->dirty = true;
        updateTabDirty(t);
        invalidateAnnotPage(t, page);
        t->pagesNeedGenerate.insert(page);
        refreshAnnotVisuals(t, page);
        const bool vector = baseIsVector(t, page);
        if (undo.noteIsPopup) {
            qDebug().noquote() << "[notetool] tao Note page=" << page
                               << "zoom=" << t->zoom << "nenLaVector=" << vector
                               << "cheDoFast=" << m_fastMode;
        } else {
            qDebug().noquote() << "[textool] tao Text page=" << page
                               << "zoom=" << t->zoom << "nenLaVector=" << vector
                               << "cheDoFast=" << m_fastMode
                               << "veChuThichVaoAnh=" << (t->renderer ? t->renderer->pageAnnotRenderOf(page) : -1)
                               << "giauMarkupCuaTa=" << (t->renderer ? t->renderer->pageAnnotOverlayOf(page) : -1);
        }
        if (t->renderer) {
            if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
            t->renderer->invalidatePage(page);
            if (!m_fastMode && t == currentTab()) t->renderer->requestPage(page, t->zoom);
        }
        if (t->view) t->view->update();
        refreshCommentsForPage(t, page);
        if (returnToPan) {
            if (m_selectTextAct) m_selectTextAct->setChecked(false);
            pushToolToViews(PdfGpuView::ViewTool::Pan, 0);
        }
        return true;
    });
}

void MainWindow::processMarkupCommits(DocTab* t, quint64 serial) {
    if (!tabAlive(t, serial) || t->markupCommits.isEmpty()) return;
    const auto request = t->markupCommits.first();
    if (request.tryRun) {
        // DE 28/12 (YEU_CAU_ghi_nen): do pha tryRun tren luong giao dien; >100 ms in [mkrun].
        QElapsedTimer runTimer; runTimer.start();
        const bool ran = request.tryRun();
        if (runTimer.elapsed() > 100)
            qDebug().noquote() << "[mkrun] tryRun ms=" << runTimer.elapsed() << "ran=" << ran << "page=" << request.page;
        if (!ran) {
            t->markupCommits[0].busyTries++;
            // DE 28/12 (YEU_CAU_ghi_nen): lenh ghi bi Busy lau ⇒ in nhan nguoi giu khoa (chi chan doan, moi 500 lan).
            if (t->markupCommits[0].busyTries % 500 == 0)
                qDebug().noquote() << "[mkbusy] tries=" << t->markupCommits[0].busyTries
                                   << "holder=" << g_pdfiumHolderTag().load(std::memory_order_acquire) << "page=" << request.page;
            QTimer::singleShot(1, this, [this, t, serial] { processMarkupCommits(t, serial); });
            return;
        }
        qDebug().noquote() << "[mkwait] queued->done ms=" << (QDateTime::currentMSecsSinceEpoch() - request.enqueuedMs)
                           << "busyTries=" << request.busyTries << "page=" << request.page;
        t->markupCommits.removeFirst();
        if (t->markupCommits.isEmpty()) {
            t->markupUrgency.reset();
            if (t->annotWaiters.isEmpty() && t->annotMgr) t->annotMgr->setUserBusy(false);
        } else {
            QTimer::singleShot(0, this, [this, t, serial] { processMarkupCommits(t, serial); });
        }
        return;
    }
    const int page = request.page;
    const bool byOverlay = request.tool == AnnotTool::Rectangle || request.tool == AnnotTool::Ellipse
        || request.tool == AnnotTool::Line || request.tool == AnnotTool::Arrow
        || request.tool == AnnotTool::Cloud || request.tool == AnnotTool::Freehand;
    t->skipRasterPage = byOverlay ? page : -1;
    QElapsedTimer timer; timer.start();
    if (!t->annotLayer->tryCommitAnnotation(page, request.tool, request.style,
                                           request.start, request.end, request.points)) {
        t->skipRasterPage = -1;
        // DE 28/12 04h50 (buoc 2): khoa PDFium ban (tile Start giu 6,5 s) ⇒ markup HIEN NGAY bang overlay
        // app cho lan dau; ghi PDFium van xep hang va thu lai o luong nen/vong ngan. Lan thu lai khong ve them.
        if (t->markupCommits[0].busyTries == 0 && t->view) {
            t->view->addPendingMarkup(request.tool, request.style, request.start, request.end, request.points);
            t->view->update();
            qDebug().noquote() << "[markup] overlay hien ngay (PDFium ban) page=" << page;
        }
        t->markupCommits[0].busyTries++;
        // Keep every stroke in order; a busy renderer must neither block the GUI nor drop edits.
        QTimer::singleShot(1, this, [this, t, serial] { processMarkupCommits(t, serial); });
        return;
    }
    clearSkipRasterAfterQueued(t);
    qDebug().noquote() << "[perf] markup commit ms=" << timer.elapsed();
    if (request.busyTries > 0 && t->view) t->view->clearPendingMarkups();   // ghi PDFium xong: overlay tam nhuong ban that
    const QString uid = t->annotLayer->lastCreatedUid();
    if (uid.isEmpty()) {
        qWarning() << "[markup] annotation creation failed page=" << page;
        showToast("Couldn't create the annotation. Please try again.", 5000);
    } else {
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::AddShape; ue.page = page;
        ue.uid = uid;
        ue.snap = t->annotLayer->lastCreatedSnapshot();
        if (ue.snap.valid) pushUndo(t, ue);
        invalidateAnnotPage(t, page);
        refreshAnnotVisuals(t, page);
        if (qEnvironmentVariableIsSet("TORREADER_DUMP")) {
            // DE 22/12 (muc 2): chi debug, nhung chay tren luong UI giu s_pdfiumMutex ⇒ day sang luong nen
            // (cung mau closeHeavyPriv). trdoc::Task giu doc song den khi xong.
            FPDF_DOCUMENT d = t->doc->raw();
            const QString outPath = QCoreApplication::applicationDirPath() + "/markup_debug.pdf";
            trdoc::Task dumpTask(d, "markup/dump");
            QtConcurrent::run([dumpTask = std::move(dumpTask), d, page, outPath]() mutable {
                TimedPdfiumLock lock(__FILE__, __LINE__);
                MarkupDebugWriter fw;
                fw.base.version = 1;
                fw.base.WriteBlock = MarkupDebugWriter::writeBlock;
                fw.file.setFileName(outPath);
                const bool saveOk = fw.file.open(QIODevice::WriteOnly)
                    && FPDF_SaveAsCopy(d, &fw.base, FPDF_NO_INCREMENTAL);
                fw.file.close();
                FPDF_PAGE fpage = FPDF_LoadPage(d, page);
                const int annotCount = fpage ? FPDFPage_GetAnnotCount(fpage) : -1;
                if (fpage) FPDF_ClosePage(fpage);
                qDebug().noquote() << "[dump] saved markup_debug.pdf ok=" << saveOk << "annots=" << annotCount;
            });
        }
        t->pagesNeedGenerate.insert(page);
        QElapsedTimer refresh; refresh.start();
        if (canFastPath(t, page) || newMarkupByOverlay(t, page, uid)) {
            if (t->view) t->view->update();
            qDebug().noquote() << "[perf] markup FAST path page=" << page << "ms=" << refresh.elapsed();
        } else {
            forceRasterPage(t, page);
            if (t->view) t->view->addPendingMarkup(request.tool, request.style,
                                                  request.start, request.end, request.points);
            qDebug().noquote() << "[perf] markup SLOW path (overlay incapable) page=" << page;
            if (t->renderer) {
                if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
                t->renderer->markAnnotDirty(page);
                t->renderer->invalidatePage(page);
                if (!m_fastMode && t == currentTab()) t->renderer->requestPage(page, t->zoom);
                if (m_continuousView && t == currentTab()) m_continuousView->invalidatePage(page);
            }
        }
        if (t == currentTab()) refreshCommentsForPage(t, page);
    }
    t->markupCommits.removeFirst();
    if (t->markupCommits.isEmpty()) {
        t->markupUrgency.reset();
        if (t->annotWaiters.isEmpty() && t->annotMgr) t->annotMgr->setUserBusy(false);
    } else {
        QTimer::singleShot(0, this, [this, t, serial] { processMarkupCommits(t, serial); });
    }
}

// pageContentChanged ket noi QueuedConnection toi `this` ⇒ handler chay SAU khi lambda commit tra ve.
// Su kien xoa co duoc dang CUNG doi tuong, sau handler (FIFO) ⇒ co con hieu luc dung luc handler doc.
void MainWindow::clearSkipRasterAfterQueued(DocTab* tab) {
    QMetaObject::invokeMethod(this, [this, tab, s = tab->serial]() {
        if (tabAlive(tab, s)) tab->skipRasterPage = -1;
    }, Qt::QueuedConnection);
}

bool MainWindow::canFastPath(DocTab* t, int page) const {
    // 🔴 2026-09-01: dung co RIENG, KHONG dung `overlayCapablePage` (co do con phuc vu
    // viec khac). "Duong tat" chi hop le khi overlay ve HET — con mot annot khong ve duoc
    // thi van phai dung LOP BU, neu khong chu thich ngoai se khong ai ve tren nen vector.
    return t->overlayVeHetPage.value(page, t->overlayCapablePage.value(page, false));
}

// 🔴 1027 (CHECKLIST 4.5/4.6): trang co chu thich NGOAI ⇒ overlayVeHetPage = false ⇒ moi markup moi
// bi day sang "SLOW path" (dat lai nen raster, ~700 ms). Nhung markup CUA TA (TRUID) luon do overlay
// ve va nen raster van GIAU no (TACH DOI, setPageAnnotOverlay), con chu thich ngoai da nam san trong
// nen do PDFium dung ⇒ nen khong doi. Hoi dung cau: "markup vua tao co duoc overlay ve khong?".
bool MainWindow::newMarkupByOverlay(DocTab* t, int page, const QString& uid) const {
    if (!t || uid.isEmpty()) return false;
    for (const AnnotVisual& av : t->visualsCache.value(page))
        if (av.uid == uid) return av.paintByOverlay;
    if (t->annotMgr)
        for (const VisualDelta& delta : t->annotMgr->visualDeltas(page))
            if (!delta.removed && delta.av.uid == uid) return delta.av.paintByOverlay;
    return false;
}

bool MainWindow::baseIsVector(DocTab* t, int page) const {
    // LÁT B 09/02: kho chung khoa theo trang, nen "layer->pageIndex()==page" la THUA —
    // lay dung value(page) la ra lop cua trang do (neu co).
    const auto L = t ? t->vecLayers.value(page) : nullptr;
    return L && L->isReady() && L->isComplete();
}

// NEN lop vector cua trang dang xet. LÁT B 09/02: Single va Continuous CUNG doc mot kho
// DocTab::vecLayers nen baseIsVector(da doc kho) la du; chot Continuous duoi day chi con
// la mao hiem (doc dung cai hash ay qua con tro cua view), giu lai cho an toan.
// Thieu chot nay tung la goc lo "Comment mat" (30/08): Continuous DEFER vo han vi
// baseVector=false, mac du lop vector cua no da san sang de ve.
bool MainWindow::pageBaseIsVector(DocTab* t, int page) const {
    if (baseIsVector(t, page)) return true;
    if (m_fastMode && m_continuousView)
        return m_continuousView->pageHasVector(page);
    return false;
}

// Trang co markup khong overlay duoc (canFastPath false) thi phai ve bang raster: lop
// vector dung tu page object KHONG chua annotation, nen giu lop vector lam nen => raster
// bi chan (drop reason=vectorReady) va markup VO HINH. Danh dau + go lop vector ra ngay.
void MainWindow::forceRasterPage(DocTab* t, int pg) {
    if (!t) return;
    if (canFastPath(t, pg)) return;   // overlay capable: lop vector van dung duoc
    // LAT C 09/02: trang nang dang o che do "nen vector + chu thich region" (lop bu toan
    // trang van BI CAM vi tran 400000 o ensureForeignAnnotLayer) — chu thich do duong
    // buildRegion ve, nen KHONG duoc vat bo nen vector nua.
    if (t->heavyRegionPages.contains(pg)) return;
    t->forceRasterPages.insert(pg);
    if (baseIsVector(t, pg))
        setTabVectorLayer(t, nullptr, pg);
}

// LÁT C 09/02 — lop chu thich TRONG SUOT cho VUNG NHIN cua trang nang nen vector.
// O VUONG TUNG annot, clip dung o — cong thuc --annotroi-bench (do tren chinh
// trang 2,54M object: 18,6 ms/o): clip khien PDFium chi duyet noi dung trong o
// chu thich, khong phai toan trang. Gao nen trang (white-key nhu
// ForeignAnnotLayer::build) va blit vao anh trong suot theo vung region.
// OwnAnnotHideGuard(overlayOnly=true) an cac annot mà overlay tu ve ⇒ khong
// ve trung. KHONG dung buildRegion: no render CA VUNG NHIN — trang CAD chen
// duc net ⇒ do 4s+7s giu khoa. KHONG goi build(): lop bu toan trang van bi
// tran 400000 cam. Khoa tha giua cac o (moi o <25ms) de UI xen vao duoc.
static QImage renderAnnotRegion(FPDF_PAGE priv, int n, int pageIndex, double scale,
                                const QRect& regionPx, QAtomicInt& cancel)
{
    QImage out(regionPx.size(), QImage::Format_ARGB32);
    if (out.isNull()) return QImage();
    out.fill(Qt::transparent);
    const int margin = 4;   // px le quanh o chu thich — khop build()/--annotroi-bench
    // LAT E 09/02 — handle RIENG, KHONG dung handle CHIA SE cua PageCache (chong crash
    // 0x80000003: render dong bo de len handle PageCache dang tam dung giua slice).
    // LAT G 09/02 — handle nay duoc GOI VAO DA NAP SAN va duoc DocTab GIU LAI (xem
    // heavyPrivPage): FPDF_LoadPage tren trang 2,54M object ton 2,0-2,1 giay MOI LAN,
    // nen nap mot lan roi dung lai. Ham nay chi ve, khong nap, khong dong handle.
    if (!priv || n < 0) return QImage();
    qint64 inkPx = 0;
    int drawn = 0;
    QElapsedTimer tAll; tAll.start();
    bool abort = false;
    for (int i = 0; i < n; ++i) {
        if (cancel.loadAcquire()) { abort = true; break; }
        QImage patch;
        int dx = 0, dy = 0;
        {
            TimedPdfiumLock lk(__FILE__, __LINE__);
            OwnAnnotHideGuard hide(priv, true, /*overlayOnly=*/true);
            FS_RECTF r{};
            FPDF_ANNOTATION a = FPDFPage_GetAnnot(priv, i);
            if (!a) continue;
            const bool keep = !(FPDFAnnot_GetFlags(a) & FPDF_ANNOT_FLAG_HIDDEN)
                           && FPDFAnnot_GetSubtype(a) != FPDF_ANNOT_POPUP
                           && FPDFAnnot_GetRect(a, &r);
            FPDFPage_CloseAnnot(a);
            if (!keep) continue;
            const int rot   = FPDFPage_GetRotation(priv) & 3;
            const int fullW = qMax(1, int(FPDF_GetPageWidth(priv)  * scale));
            const int fullH = qMax(1, int(FPDF_GetPageHeight(priv) * scale));
            int cx1, cy1, cx2, cy2;
            FPDF_PageToDevice(priv, 0, 0, fullW, fullH, rot, r.left,  r.top,    &cx1, &cy1);
            FPDF_PageToDevice(priv, 0, 0, fullW, fullH, rot, r.right, r.bottom, &cx2, &cy2);
            const int ax = qMin(cx1, cx2), ay = qMin(cy1, cy2);
            const int aw = qMax(1, qAbs(cx2 - cx1)), ah = qMax(1, qAbs(cy2 - cy1));
            if (QRect(ax, ay, aw, ah).intersected(regionPx).isEmpty()) continue;  // ngoai vung nhin
            patch = QImage(aw + 2 * margin, ah + 2 * margin, QImage::Format_ARGB32);
            if (patch.isNull()) { abort = true; break; }
            patch.fill(Qt::white);   // PDFium se ve de len nen trang + chu thich — bb-ok: nen giay trang cua trang PDF
            FPDF_BITMAP bmp = FPDFBitmap_CreateEx(patch.width(), patch.height(), FPDFBitmap_BGRA,
                                                  patch.bits(), patch.bytesPerLine());
            if (!bmp) continue;
            FPDF_RenderPageBitmap(bmp, priv, margin - ax, margin - ay,
                                  fullW, fullH, rot, FPDF_ANNOT | FPDF_RENDER_LIMITEDIMAGECACHE);
            FPDFBitmap_Destroy(bmp);
            dx = ax - margin - regionPx.left();
            dy = ay - margin - regionPx.top();
        }
        // Blit ngoai khoa: gao nen trang tinh, giu muc chu thich (nhu blitWhiteKey).
        for (int y = 0; y < patch.height(); ++y) {
            const int ty = dy + y;
            if (ty < 0 || ty >= out.height()) continue;
            const QRgb* rs = reinterpret_cast<const QRgb*>(patch.constScanLine(y));
            QRgb*       dr = reinterpret_cast<QRgb*>(out.scanLine(ty));
            for (int x = 0; x < patch.width(); ++x) {
                const int tx = dx + x;
                if (tx < 0 || tx >= out.width()) continue;
                const QRgb p = rs[x];
                if (qRed(p) >= 250 && qGreen(p) >= 250 && qBlue(p) >= 250) continue;
                dr[tx] = qRgba(qRed(p), qGreen(p), qBlue(p), 255);  // bb-ok: pixel du lieu
                ++inkPx;
            }
        }
        ++drawn;
    }
    // LAT G 09/02: KHONG dong handle o day — handle rieng do DocTab giu lai de dung
    // lai (dong khi doi trang / dong tab / dong tai lieu / noi dung doi).
    qDebug().noquote() << "[heavyroi] REGION page=" << pageIndex
                       << "rect=" << regionPx << "scale=" << scale
                       << "annots=" << n << "drawn=" << drawn << "inkPx=" << inkPx
                       << "ms=" << tAll.elapsed();
    if (inkPx == 0 || abort) return QImage();   // khong co gi de chong — tra rong de lan sau dung lai
    return out;
}

// LAT G 09/02 — dong handle rieng cua heavy region. CHI goi khi KHONG co tac vu build
// dang chay (heavyRegionBuilding == false) hoac sau waitForFinished, vi luc do main
// thread la chu duyet duy nhat cua heavyPrivPage.
void MainWindow::closeHeavyPriv(DocTab* t) {
    if (!t || !t->heavyPrivPage) return;
    // DE 21/12 05h50 (muc 2): luong UI KHONG cho s_pdfiumMutex. Handle duoc tach khoi tab ngay,
    // viec FPDF_ClosePage chay o luong nen (giu token trdoc::Task de beginClose van cho no).
    FPDF_PAGE page = t->heavyPrivPage;
    FPDF_DOCUMENT d = t->doc ? t->doc->raw() : nullptr;
    t->heavyPrivPage  = nullptr;
    t->heavyPrivIndex = -1;
    t->heavyPrivStale = false;
    trdoc::Task task(d, "heavyPriv/close");
    QtConcurrent::run([task = std::move(task), d, page]() mutable {
        TimedPdfiumLock lk(__FILE__, __LINE__);
        // [closeorder] LƯỢT 7: đi qua sổ khai thác — heavyPrivPage là handle thứ HAI của
        // cùng (doc,trang) ngoài PageCache, nên phải được tính vào sổ.
        PdfCloseTrace::closePage(d, page, "MainWindow::closeHeavyPriv");
    });
}

// LÁT C 09/02 — chu thich cho trang nang nen vector, ve theo VUNG NHIN.
// PdfGpuView setVectorAnnotSafe(true) da bat nen vector; con chu thich do
// setForeignAnnotRegion() chong len: anh TRONG SUOT do renderAnnotRegion() sinh
// (pixel THAT do PDFium ve — dung phông, dung nền), khong phai QPainter phang.
// GOI THEO SU KIEN (khong con dong ho polling 1s — no gay vang app tren may owner):
// UpdateRequest (pan/repaint), zoomChanged, doi trang, invalidateAnnotPage.
void MainWindow::updateHeavyRegion(DocTab* t) {
    if (!t || !t->view || !t->doc || !t->doc->isOpen()) return;
    if (!m_openDocs.contains(t) || t != currentTab()) return;
    const int pg = t->currentPage;
    if (!t->heavyRegionPages.contains(pg)) return;
    if (t->heavyRegionBuilding) return;
    const auto L = t->vecLayers.value(pg);
    if (!L || !L->isReady() || !L->isComplete()) return;  // chua co nen: raster dang lo, co chu thich san
    const double zoom = t->view->zoom();
    const QSizeF szPt = L->pageSizePt();
    if (zoom <= 0.01 || szPt.isEmpty()) return;
    // Vung nhin ∩ trang quy theo px cua trang tai scale=zoom — cung thu tuc voi
    // PdfGpuView::requestTiles (widgetToPdf = (wp - pageOrigin()) / zoom).
    const QPointF a = t->view->widgetToPdf(QPointF(0, 0));
    const QPointF b = t->view->widgetToPdf(QPointF(t->view->width(), t->view->height()));
    QRectF visPt(QPointF(qMin(a.x(), b.x()), qMin(a.y(), b.y())),
                 QPointF(qMax(a.x(), b.x()), qMax(a.y(), b.y())));
    visPt = visPt.intersected(QRectF(QPointF(0, 0), szPt));
    if (visPt.isEmpty()) return;
    QRect vis(qRound(visPt.left() * zoom), qRound(visPt.top() * zoom),
              qMax(1, qRound(visPt.width() * zoom)), qMax(1, qRound(visPt.height() * zoom)));
    // LAT G 0902 — CHOT VUNG NHIN THAT SU: su kien (UpdateRequest/zoom) co the den
    // lien tuc. Neu vung nhin KHONG doi va KHONG bi invalidate (invalidateAnnotPage
    // reset heavySeenPage=-1) thi thoat NGAY — khong lay khoa, khong mo handle, khong
    // dung region. Do: 9 lan dung region/4 phut khi khong ai dong vao. Danh dien nay
    // moc truc tiep vung nhin hien tai.
    if (t->heavySeenPage == pg && qAbs(t->heavySeenZoom - zoom) < 1e-9
        && t->heavySeenVis == vis) return;
    t->heavySeenPage = pg; t->heavySeenZoom = zoom; t->heavySeenVis = vis;
    // Da co anh o DUNG zoom nay phu vung nhin ⇒ giu, khong dung lai.
    if (t->heavyRegionPage == pg && qAbs(t->heavyRegionScale - zoom) < 1e-6
        && t->heavyRegionPx.contains(vis)) return;
    // Dung thua 1/4 moi be: pan nhe khong khoi dung lai tu dau.
    const QRect pagePx(0, 0, int(szPt.width() * zoom), int(szPt.height() * zoom));
    QRect build = vis.adjusted(-vis.width() / 4, -vis.height() / 4,
                                vis.width() / 4, vis.height() / 4)
                      .intersected(pagePx);
    if (build.isEmpty()) build = vis;
    t->heavyRegionBuilding = true;
    if (!t->heavyRegionCancel) t->heavyRegionCancel = std::make_shared<QAtomicInt>(0);
    auto cancel = t->heavyRegionCancel;
    cancel->storeRelease(0);
    FPDF_DOCUMENT d = t->doc->raw();
    qDebug().noquote() << "[heavyroi] dung region page=" << pg << "scale=" << zoom
                       << "rect=" << build;
    auto img = std::make_shared<QImage>();
    auto* w = new QFutureWatcher<bool>(this);
    connect(w, &QFutureWatcher<bool>::finished, this, [this, w, t, img, pg, zoom, build, s = t->serial]{
        w->deleteLater();
        if (!tabAlive(t, s)) return;   // 🔴 L20: chốt TRƯỚC khi dereference (tab đã đóng)
        t->heavyRegionBuilding = false;
        if (t->heavyRegionFuture.isValid()) t->heavyRegionFuture = QFuture<bool>();
        if (t->currentPage != pg || !t->view) {
            // LAT G: da roi trang nay trong luc dang dung — handle rieng khong con can,
            // dong ngay (main thread, tac vu da xong => khong con tranh chap).
            closeHeavyPriv(t);
            return;
        }
        // LAT E 09/02 (UU TIEN 3): anh rong = trong vung KHONG con chu thich nao (da xoa
        // het). Ban cu `return` o day ⇒ anh vung CU (chua chu thich da xoa) van nam trong
        // view, nen vector van pureVector ⇒ "xoa text/Note thi anh van luu lai". Phai XOA.
        // Van gan heavyRegionPage = pg de lan goi ke tiep dung han (khong dung lai rong);
        // moi lan noi dung doi, invalidateAnnotPage dat no ve -1 ⇒ dung lai.
        const bool empty = !w->result() || img->isNull();
        t->heavyRegionPage  = pg;
        t->heavyRegionScale = zoom;
        t->heavyRegionPx    = build;
        if (empty) {
            // ponytail: PdfGpuView::clearForeignAnnotRegion (ban latABCDEFG) khong nam
            // trong pham vi sua (chi MainWindow) — anh TRONG SUOT 1px tuong minh:
            // setForeignAnnotRegion tu choi anh null, paint khong in hong nao.
            QImage blank(1, 1, QImage::Format_ARGB32);
            blank.fill(Qt::transparent);
            t->view->setForeignAnnotRegion(pg, zoom, QRect(), blank);
        } else {
            t->view->setForeignAnnotRegion(pg, zoom, build, *img);
        }
    });
    // LAT G 09/02 — handle rieng NAP MOT LAN, dung lai. Chi FPDF_LoadPage khi chua co
    // handle cho dung trang nay va chua bi danh dau stale. Do: 2,0-2,1 giay LAN DAU TIEN
    // cho trang 2,54M object; cac lan sau TAI SU DUNG => 0 lan LoadPage.
    // 🔴 LƯỢT 22: token lúc SPAWN + bgSync (heavyRegionFuture là slot — watcher ở
    // 2623 clear nó, spawn mới đè lên). Thân task VẪN đọc/ghi t->heavyPriv* — an
    // toàn vì `delete t` (closeJob) chạy SAU shutdownTab, mà shutdownTab chờ bgSync
    // HẾT — không còn cảnh "chờ cái mới nhất, task cũ chạm t đã free".
    trdoc::Task task(d, "heavyRegion");
    // DE 29/12 E12 (c): việc nền không giữ `this` (thân lambda không dùng cửa sổ).
    t->heavyRegionFuture = QtConcurrent::run([t, img, d, pg, zoom, build, cancel,
                                              task = std::move(task)]{
        FPDF_PAGE priv = nullptr;
        int n = -1;
        {
            TimedPdfiumLock lk(__FILE__, __LINE__);
            if (t->heavyPrivStale || t->heavyPrivIndex != pg || !t->heavyPrivPage) {
                if (t->heavyPrivPage) {
                    PdfCloseTrace::closePage(d, t->heavyPrivPage, "MainWindow::updateHeavyPriv");
                    t->heavyPrivPage = nullptr;
                }
                QElapsedTimer lt; lt.start();
                t->heavyPrivPage = FPDF_LoadPage(d, pg);
                t->heavyPrivIndex = pg;
                t->heavyPrivStale = false;
                // 0927 LƯỢT 8: handle thứ HAI của cùng (doc, trang) ngoài PageCache —
                // phải có cả MỞ lẫn ĐÓNG trong sổ khai thác, nếu không thì sổ vẫn
                // lệch và không phân biệt được "còn ai giữ" với "đã đóng hai lần".
                if (t->heavyPrivPage)
                    PdfCloseTrace::openPage(d, t->heavyPrivPage, pg, "MainWindow::updateHeavyPriv");
                qDebug().noquote() << "[heavyroi] NAP handle rieng page=" << pg
                                   << "ms=" << lt.elapsed();
            }
            priv = t->heavyPrivPage;
            if (priv) n = FPDFPage_GetAnnotCount(priv);
        }
        *img = renderAnnotRegion(priv, n, pg, zoom, build, *cancel);
        return !img->isNull();
    });
    w->setFuture(t->heavyRegionFuture);
    t->addBgWait(t->heavyRegionFuture);   // L22: mọi lần spawn, không chỉ cái cuối — L22b: có dọn
}

// R2 (SPEC_PERF_HEAVYPAGE): lop vector san sang cho trang hien tai thi raster full-quality
// la viec vo ich (drawPageBase se bo qua khi pureVector). Cac vi tri gan lop vector cho view
// phai di qua ham nay de: (1) huy lenh full-quality dang chay, (2) chan lenh moi cho trang do.
// Trang khong dung duoc vector / lop bi bo / trang doi => bo chan, raster lam viec binh thuong.
void MainWindow::setTabVectorLayer(DocTab* t, std::shared_ptr<VectorLayer> layer, int pg) {
    // Trang buoc dung raster (co markup khong overlay duoc) thi KHONG duoc lay lop vector
    // lam nen — se che mat markup. Ep ve duong raster: lop rong => baseIsVector false
    // => bo chan raster va go setSuppressFullQuality(pg, false) o duoi.
    if (t && t->forceRasterPages.contains(pg))
        layer.reset();
    // LÁT B 09/02: ghi vao KHO CHUNG theo trang — khong con mot slot bi ghi de.
    // layer rong = XOÁ trang do khoi kho (baseIsVector pg se false).
    if (layer) t->vecLayers.insert(pg, layer);
    else       t->vecLayers.remove(pg);
    if (layer) {
        qDebug().noquote() << "[vecdiag] page=" << layer->pageIndex()
                           << "ready=" << layer->isReady()
                           << "complete=" << layer->isComplete()
                           << "verts=" << layer->verts().size()
                           << "colors=" << layer->colors().size()
                           << "widths=" << layer->widths().size()
                           << "depths=" << layer->depths().size()
                           << "clipIdx=" << layer->clipIdx().size()
                           << "fillVerts=" << layer->fillVerts().size()
                           << "fillColors=" << layer->fillColors().size()
                           << "fillDepths=" << layer->fillDepths().size()
                           << "fillClipIdx=" << layer->fillClipIdx().size()
                           << "fillOpaqueFloats=" << layer->fillOpaqueFloats()
                           << "clips=" << layer->clips().size()
                           << "texts=" << layer->textTiles().size()
                           << "images=" << layer->imageTiles().size()
                           << "pageSizePt=" << layer->pageSizePt()
                           << "rotation=" << layer->rotation()
                           << "uid=" << layer->uid();
    } else {
        qDebug().noquote() << "[vecdiag] page=" << pg << "layer=NULL";
    }
    if (t->view) t->view->setVectorLayer(layer);
    if (!t->renderer) return;
    // EVICT (LÁT B 09/02) — chinh sach cua ContinuousView nay danh thang vao kho chung,
    // nen Single cung phai duoi: giu toi da 3 trang quanh trang chinh (ban kinh 1),
    // bo trang vua gan ra ngoai le. Thieu chot nay la kho phinh RAM (mot trang ~201 MB).
    for (auto it = t->vecLayers.begin(); it != t->vecLayers.end(); ) {
        if (it.key() != pg && qAbs(it.key() - t->currentPage) > 1) {
            t->renderer->setSuppressFullQuality(it.key(), false);
            it = t->vecLayers.erase(it);
        } else {
            ++it;
        }
    }
    if (!m_fastMode && baseIsVector(t, pg)) {
        qDebug().noquote() << "[perf] drop page=" << pg << "reason=vectorReady (single)";
        t->renderer->cancelFullQuality();
        t->renderer->setSuppressFullQuality(pg, true);
    } else {
        t->renderer->setSuppressFullQuality(pg, false);
    }
    // R3 (SPEC_PERF_HEAVYPAGE muc R3.2): ban dung trang hien tai da nga ngu xong
    // (lop vector thanh cong HOAC bo cuoc) — thumbnail co the chay lai PDFium.
    if (t->thumbPool && t == currentTab()) t->thumbPool->setRenderPaused(false);
    // Trang hien ra bang LOP VECTOR (khong co pageReady vi R2 chan raster). Van phai
    // lam day du viec "trang da hien": link center, visuals, to ket qua tim, thanh
    // trang thai. Thieu no la nguon goc cua 3 loi ngay 2026-08-19.
    if (baseIsVector(t, pg) && pg == t->currentPage) {
        finishPageDisplay(t, pg);
        // 1028 (6.3): renderVectorThumbnail chay tren luong giao dien luon >= 214 ms tren T4 (44 lan do tren Windows #2: 214–729 ms,
        // bat ke so net: PHANNGAM p1 15 nghin net = 390 ms) ⇒ moi lan la mot [stall]. Thumbnail trang hien lay tu worker
        // (PDFium, luong nen; trang nang dung anh trang chinh da ve — bestCachedForPage), UI khong ve nua.
        if (t->view && t->thumbPool && t == currentTab()) {
            qDebug().noquote() << "[thumb] SKIP GPU thumbnail — worker lo (khong ve tren UI) page=" << pg;
        } else if (t != currentTab()) {
            qDebug().noquote() << "[thumb] SKIP GPU thumbnail — tab KHONG hien hanh page=" << pg;
        }
    }
}

// Cac viec phai lam KHI TRANG DA HIEN RA, bat ke no hien bang raster hay bang lop
// vector. Duong raster goi tu handler pageReady; duong vector goi tu setTabVectorLayer.
// U2 (Sol vong 2): continuousPageReady chi bao anh da ve xong o nen; QOpenGLWidget con 100-350 ms moi
// swap khung co anh => tat thanh ngay luc do de lai trang trang khong chi bao. Doi swap co anh, tran 800 ms.
void MainWindow::stopOpenBusyAfterPaint(int idx) {
    if (!m_openBusy || !m_openBusy->isVisible()) return;   // thanh da tat: trang lang gieng ve xong khong can gi
    auto* glw = m_continuousView ? qobject_cast<QOpenGLWidget*>(m_continuousView->viewport()) : nullptr;
    if (!glw) { setOpenBusy(false); return; }
    auto done = std::make_shared<bool>(false);
    auto conn = std::make_shared<QMetaObject::Connection>();
    auto finish = [this, done, conn] { if (*done) return; *done = true; QObject::disconnect(*conn); setOpenBusy(false); };
    *conn = connect(glw, &QOpenGLWidget::frameSwapped, this, [this, idx, finish] {
        // DE 26/12 05h08 (A): TileView bat ⇒ hasPageImage luon false; trang da ve bang o thi coi nhu co hinh.
        if (m_continuousView && (m_continuousView->hasPageImage(idx) || m_continuousView->pageShownByTiles(idx))) finish();
    });
    glw->update();
    QTimer::singleShot(800, this, finish);
}

void MainWindow::finishPageDisplay(DocTab* t, int idx) {
    if (!t || !m_openDocs.contains(t) || !t->doc || !t->doc->isOpen()) return;
    if (idx != t->currentPage) return;
    if (t->view) t->view->setPageBoxOrigin(t->doc->pageBoxOriginCached(idx));
    if (t->pendingLinkCenterActive && t->pendingLinkCenterPage == idx)
        applyPendingLinkCenter(t);
    refreshAnnotVisuals(t, t->currentPage);
    if (!t->searchResults.isEmpty())
        applySearchHighlights(t->searchResults, t->searchCurrentIdx);
    // Vong 42: Page n / N la o permanent (updateStatusPaper) — bo showMessage thoang 5 s
    updateStatusPaper();
    if (t == currentTab()) setOpenBusy(false);
    emit pageDisplayed(idx);
}

// Chi tab DANG HIEN moi duoc render thumbnail. Do that 2026-08-19 tren phien 2 tai lieu:
// 269 thumbnail, TONG 94.019 ms render, 30 cai render xong roi VUT (`DROPPED-EARLY
// reason=listNotReady`), va CA HAI doc deu bi thumbnail cung luc ke ca tab dang AN.
// Hau qua do duoc: `[lockwait] ms= 4306 at AnnotationManager.cpp:199 main= 1` — luong
// chinh xep hang sau thumbnail cua tab khong ai nhin.
void MainWindow::syncThumbnailPoolsToActiveTab() {
    DocTab* cur = currentTab();
    // 🔴🔴 0928 LƯỢT 16 — THUMBNAIL CHỈ CHO TAB ĐANG XEM. Log r8 (28/09) đo được:
    // tab3 "Phan ngam" đang hiện mà worker thumbnail của MEP (tab nền) vẫn bốc
    // trang 84–87, giữ khoá chung 1,2–2,6 s/trang ([lockhold] ThumbnailRenderPool.cpp
    // :261/:399) ⇒ trang chính tab3 `cont settle timeout` lặp 15 s và đóng tab3 phải
    // chờ 2,9 s mới lấy được khoá để FPDF_CloseDocument ⇒ cửa sổ văng mở toang.
    // Bản 08-31 bỏ tạm-dừng tab nền vì PAUSE làm mất thumbnail (RESUME 0 lần) —
    // ở đây hàng đợi KHÔNG bị xoá, bỏ băng là bốc tiếp, nên tab nền đứng lại mà
    // không mất ô nào. `m_thumbCloseJobs > 0` (LƯỢT 16b: bộ đếm, không phải bool):
    // đang đóng tab ⇒ giữ băng cả tab hiện hành cho tới khi MỌI `delete t` chạy
    // xong (closeJob.finished gọi lại hàm này).
    for (DocTab* t : m_openDocs) {
        if (!t || !t->thumbPool) continue;
        const bool frozen = (t != cur) || m_thumbCloseJobs > 0;
        if (t->thumbPool->setFrozen(frozen) && frozen)
            qDebug().noquote() << "[thumbq] doi tab dong bang tab=" << m_openDocs.indexOf(t);
        if (!frozen && t->thumbPool->isRenderPaused()) {
            t->thumbPool->setRenderPaused(false);
            qDebug().noquote() << "[perf] thumb pool RESUME tab=" << m_openDocs.indexOf(t);
        }
    }
    // Tab nen: huy render TRANG (dat, lam lai duoc).
    for (DocTab* t : m_openDocs) {
        if (!t || t == cur || !t->renderer) continue;
        t->renderer->cancelPending();
        // 🔴 LƯỢT 33b (J): tab nền cũng phải DỪNG annot scan (giữ khoá ~1,7 s/trang
        // nặng) — loadAllStreaming tự chặn ở ranh giới trang, stopScan cắt sớm vòng lặp.
        if (t->annotMgr) t->annotMgr->stopScan();
        qDebug().noquote() << "[perf] huy render tab NEN tab=" << m_openDocs.indexOf(t);
    }
}

// R3 (SPEC_PERF_HEAVYPAGE muc R3.2): tam dung thumbnail khi mo file de trang dang
// xem duoc uu tien dung s_pdfiumMutex. Dong ho an toan tu go tam dung sau 10s bat
// ke ban dung vector co chay/xong hay khong — khong dua vao mot loi goi duy nhat.
// 10s chu khong 3s: da do duoc canh dong ho nha SOM hon luc trang xong (3,0s so voi 5,3s)
// lam thumbnail quay lai giành khoa, ban dung vector cham them ~1,3 giay.
void MainWindow::pauseThumbnails(DocTab* t) {
    if (!t->thumbPool) return;
    // 🔴 SUA 2026-08-31 — GOC CUA "mo tab thu 2, thumbnail cho rat lau".
    // Cu dung 10 giay nay co ly do CHINH DANG khi thumbnail con tranh s_pdfiumMutex voi
    // trang dang xem. Nhung tu khi thumbnail render bang POOL HANDLE chi-doc rieng, no
    // KHONG con tranh o khoa nao ca => tam dung chi con HAI, khong con loi.
    if (t->renderer && t->renderer->hasPoolHandles()) {
        qDebug().noquote() << "[thumb] KHONG tam dung — da co pool handle rieng";
        return;
    }
    t->thumbPool->setRenderPaused(true);
    DocTab* pt = t;
    QTimer::singleShot(10000, this, [this, pt, s = pt->serial]{
        if (!tabAlive(pt, s)) return; // tab da dong — khong cham
        if (pt != currentTab()) return;        // tab an: cu de tam dung, khong ai nhin
        if (pt->thumbPool) pt->thumbPool->setRenderPaused(false);
    });
}

namespace {
struct AnnotVisualsRes {
    QList<AnnotVisual> visuals;
    bool overlayCapable = false;
    bool hasForeign = false;
    bool aborted = false;   // 🔴 LƯỢT 33e (mục 1): BO vì tab nền/khoá bận — danh sách
                            // rỗng này KHÔNG phải dữ liệu của trang, cấm ghi cache.
    bool unloadable = false; // 🔴 LƯỢT 33f (mục 3): fpage null — trang doc hong,
                            // danh dau + DUNG thu lai (hong phai tam thoi).
};
}

// DE 26/12 10h34: bo cac uid dang cho xoa (Ctrl+Z AddShape) khoi danh sach ve.
static QList<AnnotVisual> dropPendingRemoves(const DocTab* t, int page, const QList<AnnotVisual>& in) {
    if (!t) return in;
    const auto it = t->pendingRemoveUids.constFind(page);
    if (it == t->pendingRemoveUids.constEnd() || it.value().isEmpty()) return in;
    QList<AnnotVisual> out;
    out.reserve(in.size());
    for (const AnnotVisual& av : in) if (!it.value().contains(av.uid)) out.append(av);
    return out;
}

void MainWindow::applyAnnotVisuals(DocTab* t, int page,
                                   const QList<AnnotVisual>& visualsIn,
                                   bool overlayCapable, bool hasForeign) {
    struct _SlotMs {
        QElapsedTimer t; const char* name; int pg;
        _SlotMs(const char* n, int p) : name(n), pg(p) { t.start(); }
        ~_SlotMs() { if (t.elapsed() > 50) qDebug().noquote() << "[slotms]" << name << "ms=" << t.elapsed() << "page=" << pg; }
    };
    _SlotMs _sm("applyAnnotVisuals", page);
    if (!t) return;
    const QList<AnnotVisual> visuals = dropPendingRemoves(t, page, visualsIn);
    // 🔴 CHOT TAB (SPEC_CONT_MARKUP_TAB_SAFE muc 2): callback bat dong bo cua tab khong
    // hien hanh KHONG duoc dong vao view dung chung. `m_continuousView` la MOT instance
    // cho MỌI tab — onclickback cua tab 1 ve muon ghi trang cua tailieu 1 vao view dang
    // phuc vu tailieu 2 ⇒ trắng màn hình + trắng thumbnail (owner đã gặp).
    const bool tabIsCurrent = (t == currentTab());
    if (!overlayCapable)
        t->pagesNeedGenerate.insert(page);  // fallback path relies on renderer having annots
    if (t->renderer) {
        // 🔴🔴 NGUYEN TAC 2026-09-01 (owner chot): "MARKUP LA LOP RIENG, HOAT DONG DOC LAP".
        //
        // Benh cu: `overlayCapable` la mot phan xet cho CA TRANG — no false khi co BAT KY annot
        // nao overlay khong ve duoc (thuong la annot NGOAI cua phan mem khac). Khi false, thiet
        // ke cu bat MARKUP CUA TA di nho ANH RASTER ve ho. Tuc so phan markup cua ta bi buoc vao
        // annot cua nguoi khac. Ma nen VECTOR khong chua annotation nao ⇒ lop vector dung xong
        // luc nao la markup bay luc do; zoom la thu kich hoat dung vector ⇒ "mat markup khi zoom",
        // o CA Single lan Continuous vi hai ben dung chung co nay.
        //
        // Sua dung goc: TACH DOI TRACH NHIEM, bo phan xet chung cho ca trang.
        //   • markup CUA TA (co TRUID, overlay ve duoc) → LUON do overlay ve, LUON giau o nen.
        //   • annot NGOAI                                → van do nen raster / lop bu lo.
        // Nho vay markup cua ta khong con phu thuoc nen la raster hay vector.
        int nOwnDrawable = 0;
        for (const AnnotVisual& av : visuals) if (av.paintByOverlay) ++nOwnDrawable;
        const bool ownByOverlay = (nOwnDrawable > 0);
        if (ownByOverlay != overlayCapable)
            qDebug().noquote() << "[overlay] TACH DOI page=" << page
                               << "markupCuaTa=" << nOwnDrawable
                               << "overlayCapable(cu)=" << overlayCapable
                               << "hasForeign=" << hasForeign;
        // 🔴🔴 GOC CUA "tao Note/Text xong khong hien gi" — do bang PIXEL, 2026-09-01.
        // `setPageAnnotRender(page, false)` bao bo render: DUNG VE CHU THICH NAO CA.
        // Ban cu dat dieu kien la `hasForeign || !ownByOverlay`: trang co markup cua ta va
        // KHONG co chu thich ngoai ⇒ ca hai ve deu false ⇒ TAT ve chu thich. Nhung Text/Note
        // KHONG do overlay ve — tat di la khong ai ve chung. Do duoc: visuals tang 7→9, trang
        // render lai, ma so pixel doi = 0.
        // ⇒ Dieu kien dung: chi duoc tat khi overlay ve HET. Con MOT thu overlay khong ve thi
        //   nen van phai ve chu thich.
        bool overlayVeHetTrang = overlayCapable;
        for (const AnnotVisual& av : visuals)
            if (!av.paintByOverlay) { overlayVeHetTrang = false; break; }
        t->renderer->setPageAnnotRender(page, hasForeign || !overlayVeHetTrang);
        t->renderer->setPageAnnotOverlay(page, ownByOverlay);
        // DE 26/12 13h32 (3): cung co cho duong o (TileView) de khong giau markup khi overlay tat.
        if (m_continuousView && t == currentTab()) m_continuousView->setPageOverlayDrawn(page, true);   // CEO: luon giau loai lop phu ve duoc; truoc day trang 0 markup => co tat/bat, o phai ve lai
        // 🔴 GO BO 2026-09-01 (owner bac bo, dung): ban truoc ep CA TRANG ve raster khi co chu
        // thich ngoai ⇒ vut mat ban ve vector ⇒ "Continuous mo cam". Single van net VA van hien
        // comment, chung to KHONG can hy sinh nen vector. Comment chi la LOP MONG DE LEN.
        // Duong dung: lop bu `fgnLayer` ve rieng annot ngoai tren nen vector — no truoc gio khong
        // dung duoc chi vi THIEU MOT SOI DAY bao so object (da noi lai o PdfRenderer.cpp).
        // 🔴🔴 2026-09-01, ban CUOI: trang co chu thich NGOAI phai o lai nen RASTER.
        // Ly do: chi PDFium ve dung chu thich (dung /AP: phong chu, nen, vien). Moi ban ve
        // "gan dung" bang QPainter deu ra sai font/sai nen — owner da bat ngay.
        // Lan truoc luat nay bi bo vi Continuous MO CAM, nhung goc cua mo la bo lam net vung
        // nhin bi bo cuoc sau moi lan zoom (m_primaryPage = -1) — DA SUA cung ngay. Nay raster
        // van net vi vung dang nhin duoc render lai o dung muc zoom, dung nhu Single.
        // 🔴 GO BO ban "mo rong" 2026-09-01: tung siet vecSafe thanh "overlay ve HET moi annot".
        // Hau qua: MOI trang co du chi MOT FreeText deu bi tuoc nen vector ⇒ Single mat che do
        // render toan trang bang vector (owner bao ngay). Cai gia qua lon so voi cai duoc.
        // ⇒ Tro ve dieu kien hep: CHI chu thich NGOAI moi buoc trang o lai raster.
        //   Text/Note cua app duoc lo bang duong khac: Note do overlay ve (huy hieu), con
        //   FreeText hien khi trang ve bang raster — va sua markup xong nay DA ep ve lai ngay.
        // 🔴🔴 CHOT 2026-09-01 — LUAT NAY CHI AP CHO CONTINUOUS.
        // Do duoc: heavy.pdf co 9 chu thich ngoai ⇒ luat "co annot ngoai thi bo nen vector"
        // TUOC LUON nen vector cua Single tren chinh tep owner hay dung ⇒ "hu che do render
        // toan trang cua Single". Single truoc gio VAN ON, khong duoc dong vao no.
        // Continuous thi can, vi chinh no la ben owner bao mat comment.
        // Continuous: trang co BAT KY annot nao overlay khong ve (FreeText, Note, chu thich
        // ngoai) thi phai o lai nen raster — vi chi PDFium ve dung chung. Khong con khoa vao
        // rieng `hasForeign`: Text/Note do CHINH APP tao cung can raster y het.
        // 🔴🔴 2026-09-01: AP CUNG LUAT CHO SINGLE (owner: "Single, zoom 75 khong hien markup").
        // O 75% nen Single chuyen sang VECTOR — ma lop vector KHONG chua annotation, con overlay
        // chi ve duoc vai loai. Tep cua owner co 41 chu thich, phan lon overlay khong ve
        // ⇒ trang trang markup. Continuous da co luat nay va owner xac nhan chay tot; Single
        // thieu no.
        // ⚠️ Khac lan truoc (da that bai): lan do toi khoa vao `!hasForeign` — QUA RONG, tuoc
        //    nen vector cua MOI trang co chu thich ngoai ke ca khi overlay ve duoc het. Nay khoa
        //    vao dung cau hoi: "overlay co ve HET moi chu thich cua trang khong?".
        // Single mat nen vector tren trang co chu thich, nhung KHONG mo: Single co duong ve lai
        // vung dang nhin theo dung muc zoom, nen van net.
        // LAT C 09/02: `|| heavyRegionPages` — trang nang den che do "nen vector + chu
        // thich region" thi chu thich do renderAnnotRegion ve, khong phai overlay; giu nen vector.
        // Continuous (dong duoi) KHONG doi: no chua co duong region nen van theo luat cu.
        if (t->view) t->view->setVectorAnnotSafe(page, overlayVeHetTrang || t->heavyRegionPages.contains(page));
        if (m_continuousView && tabIsCurrent)
            m_continuousView->setVectorAnnotSafe(page, overlayVeHetTrang);
    }
qDebug().noquote() << "[overlay] page=" << page << "overlayCapable=" << overlayCapable << "hasForeign=" << hasForeign << "visuals=" << visuals.size();
     if (tabIsCurrent) ensureForeignAnnotLayer(t, page);
     else qDebug().noquote() << "[fgnlayer] SKIP — tab KHONG hien hanh page=" << page;
     if (m_fastMode && m_continuousView) {
         if (!tabIsCurrent) {
             qDebug().noquote() << "[overlay] SKIP continuousView — callback cua tab KHONG hien hanh page=" << page;
         } else {
             // Continuous lam dung nhu Single: lop vector lam NEN + lop bu ve markup DE LEN
             // (SPEC_BO_RASTERONLY 2026-08-30). Khong con ai bat rasterOnly — moi trang deu
             // duoc dung lop vector. 🔴 LUON day DAY DU visuals du xuong — day danh sach RONG
             // khi overlayCapable=false lam mat CA Stamp anh cua TorReader (paintByOverlay=true,
             // le ra ve duoc) lan markup ngoai tren tap markup NGOAI (goc chung cua "Comment
             // mat" + "anh chen khong hien"). ContinuousView tu loc `!av.paintByOverlay` khi ve.
             if (m_fastMode && m_continuousView && tabIsCurrent)
                 m_continuousView->setAnnotVisualsForPage(page, visuals);
         }
     }
     if (overlayCapable) {
        if (t->view) { t->view->setAnnotVisuals(visuals); t->view->clearPendingMarkups(); }
    } else {
        if (t->view) t->view->clearAnnotVisuals();
    }
}

// 🔴🔴 LÁT C 0902 — CẬP NHẬT CÓ CHỌN LỌC (owner: "no bi ai do chiem quyen va phai cho
// xong moi hien"). Chu thich KHONG bao gio hong — no chi LUON THUA: loadPageVisuals
// phai xep hang sau bo dung trang (1–2,4 giay/luot) roi TU om khoa them 2 giay nua de
// phan tich ca trang. Nhung du lieu do DA NAM SAN trong visualsCache (lat A), va cai
// vua tao/xoa da duoc AnnotationManager dung AnnotVisual luc DANH GIU KHOA (µs).
// O day chi tron delta do vao nen — KHONG lay s_pdfiumMutex, KHONG xep hang.
// Phat lai delta theo thu tu la idempotent (thay/xoa theo uid) → ap 2 lan vo hai.
bool MainWindow::mergeAnnotVisuals(DocTab* t, int page, QList<AnnotVisual>* out) {
    if (!t || !t->annotMgr) return false;
    const QList<VisualDelta> deltas = t->annotMgr->visualDeltas(page);
    if (deltas.isEmpty()) return false;
    const bool complete = t->visualsCache.contains(page) && t->visualsRev.contains(page);
    QList<AnnotVisual> list = t->visualsCache.value(page);
    for (const VisualDelta& d : deltas) {
        int i = -1;
        for (int k = 0; k < list.size(); ++k)
            if (list[k].uid == d.av.uid) { i = k; break; }
        if (d.removed) { if (i >= 0) list.removeAt(i); }
        else if (i >= 0) list[i] = d.av;
        else list.append(d.av);
    }
    list = dropPendingRemoves(t, page, list);   // markup dang cho xoa that: khong de no hien lai
    t->visualsCache.insert(page, list);
    if (complete) t->visualsRev[page] = t->annotMgr->pageRevision(page);
    // co veHet/overlayCapable tinh lai TREN DANH SACH (dung dinh nghia cu o 2189/2308);
    // capable chi duoc ha xuong, khong bao gio nang len khi chua nap lai ca trang —
    // false la duong AN TOAN (cua bu ve lo), khong lam mat chu thich.
    bool veHet = complete;
    for (const AnnotVisual& av : list) if (!av.paintByOverlay) { veHet = false; break; }
    const bool capable = t->overlayCapablePage.value(page, false) && veHet;
    t->overlayVeHetPage[page] = veHet;
    t->overlayCapablePage[page] = capable;
    if (out) *out = list;
    qDebug().noquote() << "[annot] visuals MERGE page=" << page << "deltas=" << deltas.size()
                       << "n=" << list.size() << "— khong lay khoa, khong cho bo dung trang";
    return true;
}

void MainWindow::refreshAnnotVisuals(DocTab* t, int page) {
    // 0927 LƯỢT 10 (--no-annotscan): KHONG quet chu thich de ve. `loadPageVisuals`
    // (:2970) la noi duy nhat, no FPDFPage_GetAnnot/FORM* tren TAI LIEU CHINH.
    if (trNoAnnotScan()) return;
    if (!t || !t->annotMgr || !t->doc || !t->doc->isOpen()) {
        if (t && t->view) t->view->clearAnnotVisuals();
        return;
    }
    // 🔴 LÁT C 0902: co delta + co nen → tron, ap ngay, KHONG nap lai ca trang.
    QList<AnnotVisual> merged;
    if (mergeAnnotVisuals(t, page, &merged)) {
        if (t->visualsRev.contains(page)) {
            applyAnnotVisuals(t, page, merged, t->overlayCapablePage.value(page, false),
                              t->visualsHasForeign.value(page, false));
            return;
        }
        // Draw accepted edits now; only a full scan may certify the page cache as complete.
        const QList<AnnotVisual> shown = dropPendingRemoves(t, page, merged);
        if (t->view && t->currentPage == page) t->view->setAnnotVisuals(shown);
        if (m_fastMode && m_continuousView && t == currentTab())
            m_continuousView->setAnnotVisualsForPage(page, shown);
    }
    const quint32 rev = t->annotMgr->pageRevision(page);
    if (t->visualsCache.contains(page) && t->visualsRev.value(page, 0xFFFFFFFFu) == rev) {
        // CACHE HIT — giu nguyen dong bo (re, da do tot).
        const QList<AnnotVisual> visuals = t->visualsCache.value(page);
        const bool overlayCapable = t->overlayCapablePage.value(page, false);
        const bool hasForeign     = t->visualsHasForeign.value(page, false);
        qDebug().noquote() << "[perf] visuals CACHE HIT page=" << page
                           << "n=" << visuals.size();
        applyAnnotVisuals(t, page, visuals, overlayCapable, hasForeign);
        return;
    }
    // CACHE MISS — loadPageVisuals NANG chay o QtConcurrent (SPEC_NAV_INSTANT).
    // 🔴 LƯỢT 33e (mục 5 — J, đo r33e): trang CHƯA CÓ ẢNH ⇒ overlay chưa có gì để
    // vẽ đè lên — HOAN việc quét visuals đến khi ảnh tới. Đường báo lại đã có sẵn
    // cho cả hai chế độ: Continuous ACCEPT ⇒ needAnnotVisuals ⇒ refresh
    // (~:989-1004); Single pageReady ⇒ finishPageDisplay ⇒ refresh (~:2963).
    // Đo r33e J: loadPageVisuals(3) chen FPDF_LoadPage trang quái vật (1701 ms)
    // vào đúng cửa sổ tab mới đang mở — tại thời điểm trang 3 còn CHƯA có ảnh nào.
    // 🔴 LƯỢT 39b: cổng cũ áp dụng TOT CẢ trang => normal pages (< 100k obj)
    // mà raster cache bị evict VẪN bị defer vô hạn nếu không có vector layer.
    // [zoomms] TR_HEAVY_WORKER=1: trang lan can CHUA dem object va chua co anh ⇒ khong quet chu thich
    // (FPDF_LoadPage trang nang giu khoa PDFium chinh ~4 s). Hoan toi khi trang hien thi (refresh lai).
    static const bool heavyWorkerOn = PdfRenderer::heavyWorkerEnabled();
    if (heavyWorkerOn && t->renderer && page != t->currentPage
        && !t->renderer->pageObjectCountKnown(page)
        && t->renderer->bestCachedForPage(page).isNull()) {
        qDebug().noquote() << "[zoomms] visuals SKIP uncounted lan can page=" << page;
        return;
    }
    // [zoomms] TR_HEAVY_WORKER=1 (DE 08h00 + 08h30): trang NANG khong phai trang dang xem ⇒ KHONG
    // bao gio FPDF_LoadPage o tien trinh chinh (pdfium load ~3,4 s giu khoa PDFium; do: zoom ra bi
    // khung hinh trong 4 s). Anh cua trang nang do tien trinh con ve; chu thich quet khi trang thanh trang hien tai.
    // DE 09h00+: TRONG LUC ZOOM khong nap chu thich cua trang nang ngay ca khi la trang dang xem (prefetch
    // FPDF_LoadPage ~3,4 s giu khoa PDFium o tien trinh chinh); xong zoom thi quet lai khi refresh.
    // DE 25/12 (B1.1): trang CHUA DEM object (chua biet so net) coi la NANG toi khi dem xong.
    if (heavyWorkerOn && t->renderer
        && (t->renderer->pageIsHeavy(page) || !t->renderer->pageObjectCountKnown(page))
        && (page != t->currentPage || contZoomPendingNow())) {
        qDebug().noquote() << "[zoomms] visuals SKIP heavy page=" << page << "zoom=" << contZoomPendingNow();
        return;
    }
    // Fix: Chỉ defer nếu trang là MONSTER (≥100k obj). Regular pages: rebuild ngay.
    const bool isMonster = t->renderer && t->renderer->pageObjectCount(page) >= 100000;
    const bool pageIsCurrentAndVecReady = (page == t->currentPage && t->vecLayers.contains(page));
    const bool rasterCached = t->renderer && !t->renderer->bestCachedForPage(page).isNull();
    const bool continuousImage = m_fastMode && m_continuousView
        && (m_continuousView->hasPageImage(page) || m_continuousView->pageShownByTiles(page));

    // Regular pages (< 100k): rebuild ngay khi displayed (vector/raster/Continuous)
    // Monster pages (≥100k): chỉ defer để tránh khoá lâu khi đang render
    const bool coAnh = rasterCached || continuousImage || pageIsCurrentAndVecReady || !isMonster;
    if (!coAnh) {
        qDebug().noquote() << "[perf] visuals HOAN page=" << page
                           << "— MONSTER trang chua co anh, quet khi anh toi";
        return;
    }
    // 🔴 LƯỢT 33f (mục 3 — reviewer): trang đã chốt KHÔNG ĐỌC ĐƯỢC (fpage null) —
    // đừng spawn nữa; vòng hẹn 33e lặp vô hạn trên trang hỏng.
    if (t->visualsUnreadable.contains(page)) {
        qDebug().noquote() << "[perf] visuals BO page=" << page << "— trang khong doc duoc";
        return;
    }
    // 🔴 LƯỢT 33f (muc 1 — do full probe r33f): trang NANG (≥100k object — cung
    // nguong kHeavyObjectThreshold cua PdfRenderer) parse MAIN-DOC den 1,65 s DEM
    // KHOA — do: `[annot] AnnotationManager.cpp:1582 giu ms= 1651` (page 3, count= 0
    // — KHONG co chu thich nao!) dung luc flip trang ke `lockwait ms= 1651` ⇒ page 4
    // tu 1135 (r33d) len 2695-3101 ms; page 5/6 (300k obj, scan 285 ms) cung lech
    // 1500. GOC: duong HOAN 33e danh thuc luot quet DUNG LUC ANH TOI = dung luc user
    // flip ⇒ scan va flip tranh nhau MOT khoa. Trang nang: HOAN THEM 2 s — user con
    // o trang thi quet (khong con flip tranh); flip roi thi bo (quay lai se quet
    // tiep). Trang nhe (f1 cua M: 1-10k obj) giu nguyen duong 33e — overlay den ngay.
    if (t->renderer && t->renderer->pageObjectCount(page) >= 100000
        && !t->visualsHeavyDue.contains(page)) {
        t->visualsHeavyDue.insert(page);
        qDebug().noquote() << "[perf] visuals HOAN 2s page=" << page
                           << "— trang quai vat, de flip xong moi quet";
        QTimer::singleShot(2000, this, [this, t, s = t->serial, page] {
            if (!tabAlive(t, s)) return;
            // Keep the elapsed-delay marker, or this retry schedules another delay forever.
            if (t == currentTab() && t->currentPage == page)
                refreshAnnotVisuals(t, page);
            else
                t->visualsHeavyDue.remove(page);
        });
        return;
    }
    // DE 29/12 muc 2 (4): dang sua ma trang nay ngoai khung nhin va chua co trong PageCache
    // thi KHONG nap (FPDF_LoadPage trang nang ~8 s, khong ngat duoc). Hoan toi khi thoat sua.
    if (backgroundLoadBlocked(page)
        && !PageCache::tryAcquire(t->doc->raw(), page)) {
        qDebug().noquote() << "[perf] visuals HOAN edit-busy page=" << page;
        return;
    }
    // Trang dang co rescan chay roi thi khong bam them lan nua.
    if (t->visualsScanning.contains(page)) {
        qDebug().noquote() << "[perf] visuals rescan in-flight page=" << page << "— skip duplicate";
        return;
    }
    t->visualsScanning.insert(page);
    QElapsedTimer _rescanTimer; _rescanTimer.start();
    AnnotationManager* mgr = t->annotMgr.get();
    // 🔴 LƯỢT 33f (muc 1): trang NANG (≥100k obj — cung nguong tren) scan dem khoa
    // 0,3-1,65 s — loadPageVisuals se BO CO CO khi co render dang giu bo dem (chan
    // flip ke tiep; do r33f page 4: 1135→2695 ms, page 5/6: 285 ms, count= 0!).
    const bool heavyPage = t->renderer && t->renderer->pageObjectCount(page) >= 100000;
    auto res = std::make_shared<AnnotVisualsRes>();
    // 🔴 LƯỢT 22: token lúc SPAWN — `mgr->document()` chốt trên luồng UI, không đọc
    // mgr đã free trên nền. annotVisualsFuture là SLOT bị ghi đè theo trang
    // (visualsScanning chặn trùng theo từng trang) ⇒ bgSync giữ HẾT để shutdownTab chờ.
    trdoc::Task task(mgr ? mgr->document() : nullptr, "annotVisuals");
    t->annotVisualsFuture = QtConcurrent::run([mgr, page, res, heavyPage, task = std::move(task)] {
        res->visuals = mgr->loadPageVisuals(page, &res->overlayCapable, &res->hasForeign,
                                            &res->aborted, &res->unloadable, heavyPage);
    });
    t->addBgWait(t->annotVisualsFuture);   // L22/L22b
    auto* w = new QFutureWatcher<void>(this);
    w->setFuture(t->annotVisualsFuture);
    connect(w, &QFutureWatcher<void>::finished, this,
            [this, w, t, page, rev, res, _rescanTimer, s = t->serial]() mutable {
        w->deleteLater();
        if (!tabAlive(t, s)) return;   // tab dong — khong dong vao bo nho da xoa
        t->visualsScanning.remove(page);
        const AnnotVisualsRes r = *res;
        // 🔴 LƯỢT 33e (mục 1 — reviewer lỗi 1): kết quả ABORTED (tab nền / khoá bận /
        // đọc trang hỏng) KHÔNG được ghi visualsCache/visualsRev. Bản 33d ghi danh sách
        // rỗng kèm rev hiện tại ⇒ tab quay lại thành hiện hành gặp CACHE HIT, áp danh
        // sách rỗng ⇒ markup + chú thích ngoại của trang biến mất vĩnh viễn.
        // Nếu trang này vẫn là thứ người dùng đang xem ⇒ hẹn giờ thử lại (khi đó tab
        // đã thành hiện hành hoặc khoá đã rảnh). Nếu không ⇒ lần đổi tab
        // (onTabChanged → refreshAnnotVisuals) sẽ quét lại.
        if (r.aborted) {
            qDebug().noquote() << "[perf] visuals RESCAN ABORTED page=" << page
                               << "— khong ghi cache";
            // 🔴 LƯỢT 33f (mục 3 — reviewer): vòng hẹn 500 ms của 33e KHÔNG có trần ⇒
            // lặp vô hạn khi trang hỏng (fpage null) hoặc khoá bị giữ lâu. Nay:
            //  • fpage null ⇒ đánh dấu trang KHÔNG ĐỌC ĐƯỢC, dừng thử (trang không
            //    mở nổi thì annot cũng không ghi được — không có gì để quét lại).
            //  • ABORT tạm thời (tab nền / khoá bận): tối đa 5 lần, backoff
            //    500→8000 ms; dem theo trang, xoa dem khi quet thanh cong.
            if (r.unloadable) {
                t->visualsUnreadable.insert(page);
                qDebug().noquote() << "[perf] visuals TRANG KHONG DOC DUOC page=" << page
                                   << "— dung thu lai";
            } else if (t == currentTab() && t->currentPage == page) {
                const int n = t->visualsRetry.value(page, 0);
                if (n < 5) {
                    t->visualsRetry[page] = n + 1;
                    QTimer::singleShot(500 * (1 << qMin(n, 4)), this, [this, t, s, page] {
                        if (tabAlive(t, s) && t == currentTab() && t->currentPage == page)
                            refreshAnnotVisuals(t, page);
                    });
                }
            }
            return;
        }
        t->visualsRetry.remove(page);
        t->visualsUnreadable.remove(page);
        const qint64 rescanMs = _rescanTimer.elapsed();
        qDebug().noquote() << "[perf] visuals RESCAN page=" << page << "ms=" << rescanMs;
        // Ket qua nao cung ghi vao dem (du trang da doi).
        t->visualsCache.insert(page, dropPendingRemoves(t, page, r.visuals));
        t->visualsRev[page] = rev;
        tlMark("visuals-rescan-applied", QStringLiteral("page=%1").arg(page));
        // 🔴 GO BO 2026-09-01: ban truoc ha `overlayCapablePage` xuong false khi co visual
        // paintByOverlay=false. Y dinh la de lop bu duoc dung, NHUNG co nay con duoc dung o
        // cho khac (dong ~2132) nen ha no xuong lam SINGLE MAT MARKUP. Owner bao ngay.
        // ⇒ Tra co ve nguyen ban. Muon lop bu dung thi phai dung MOT co RIENG, khong duoc
        //   muon co dang phuc vu viec khac — bai hoc dung cua ca ngay hom nay.
        t->overlayCapablePage[page] = r.overlayCapable;
        // Co RIENG: overlay chi thuc su ve HET khi MOI visual deu paintByOverlay.
        // Do duoc tren file that cua owner: overlayCapable=TRUE ma overlay ve 0/1 ⇒ neu tin
        // co cu thi `canFastPath` bao "khong can lop bu" ⇒ chu thich ngoai khong ai ve.
        bool veHet = r.overlayCapable;
        for (const AnnotVisual& av : r.visuals)
            if (!av.paintByOverlay) { veHet = false; break; }
        t->overlayVeHetPage[page] = veHet;
        if (veHet != r.overlayCapable)
            qDebug().noquote() << "[overlay] can LOP BU page=" << page
                               << "— co visual overlay khong ve (paintByOverlay=false)";
        t->visualsHasForeign[page]  = r.hasForeign;
        // 🔴 LÁT C 0902: tao/xoá xay ra TRONG LUC scan chay (luong tao phai cho
        // scan nhả khoa) → anh cat tren day CHUA co chu thich moi. Delta ghi sau
        // luc loadPageVisuals don sach van con trong hang → tron de len anh cat,
        // khong duoc de no ghi de mat chu thich vua tao.
        QList<AnnotVisual> mergedNow;
        const bool mergedNowOk = mergeAnnotVisuals(t, page, &mergedNow);
        // Trang da doi / tab dong → VUT, khong day vao view.
        if (t->currentPage != page) {
            qDebug().noquote() << "[overlay] page=" << page
                               << "stale result — cached, view untouched";
            // [nav] dong cua lan lat nay (rescan xong nhung trang da doi) → stale=1.
            if (m_navLogArmed && m_navDeferTab == t && m_navDeferPage == page) {
                const qint64 visualsMs = QDateTime::currentMSecsSinceEpoch() - m_navVisualsStartMs;
                qDebug().noquote() << QString("[nav] flip from=%1 to=%2 placeholderMs=%3 deferredStartMs=%4 visualsMs=%5 stale=1")
                    .arg(m_navFlipFrom).arg(page).arg(m_navPlaceholderMs)
                    .arg(m_navDeferredStartMs).arg(visualsMs);
                m_navLogArmed = false;
                m_navDeferTab = nullptr;
                m_navDeferPage = -1;
            }
            return;
        }
        if (mergedNowOk)
            applyAnnotVisuals(t, page, mergedNow, t->overlayCapablePage.value(page, false),
                              r.hasForeign);   // LÁT C 0902: day danh sach DA TRON delta, khong phai anh cat cu
        else
            applyAnnotVisuals(t, page, r.visuals, r.overlayCapable, r.hasForeign);
        // [nav] dong cua lan lat nay (rescan xong, trang van hien tai) → stale=0.
        if (m_navLogArmed && m_navDeferTab == t && m_navDeferPage == page) {
            const qint64 visualsMs = QDateTime::currentMSecsSinceEpoch() - m_navVisualsStartMs;
            qDebug().noquote() << QString("[nav] flip from=%1 to=%2 placeholderMs=%3 deferredStartMs=%4 visualsMs=%5 stale=0")
                .arg(m_navFlipFrom).arg(page).arg(m_navPlaceholderMs)
                .arg(m_navDeferredStartMs).arg(visualsMs);
            m_navLogArmed = false;
            m_navDeferTab = nullptr;
            m_navDeferPage = -1;
        }
    });
}

void MainWindow::refreshCommentsForPage(DocTab* t, int page) {
    // 0927 LƯỢT 10 (--no-annotscan): KHONG quet danh sach chu thich trang.
    if (trNoAnnotScan()) return;
    if (!t) return;
    invalidateAnnotPage(t, page);
    if (!t->annotCacheValid) {
        qDebug().noquote() << "[comments] cache build requested (was invalid)";
        if (t == currentTab() && m_thumbPanel && m_thumbPanel->isCommentsTabVisible())
            onCommentsRequested();
        return;
    }
    QElapsedTimer _perf;
    _perf.start();
    bool ok = false;
    // Copy by value — `fresh` khong duoc giu reference qua cac buoc cap nhat ben duoi.
    const QList<AnnotInfo> fresh = annotsForPage(t, page, &ok);
    if (!ok) {
        // Khoa ban: GIU NGUYEN du lieu cu dang hien, KHONG xoa annotCache, KHONG
        // setComments (khong duoc bien mat markup dang hien). annotsForPage da hen lai.
        qDebug().noquote() << "[comments] incremental SKIP — khoa ban, giu du lieu cu page=" << page;
        return;
    }
    applyCommentsForPage(t, page, fresh);
}

void MainWindow::applyCommentsForPage(DocTab* t, int page, const QList<AnnotInfo>& fresh) {
    QElapsedTimer _perf;
    _perf.start();
    for (int i = t->annotCache.size() - 1; i >= 0; --i) {
        if (t->annotCache[i].pageIndex == page)
            t->annotCache.removeAt(i);
    }
    int insertPos = 0;
    for (int i = 0; i < t->annotCache.size(); ++i) {
        if (t->annotCache[i].pageIndex >= page) {
            insertPos = i;
            break;
        }
        insertPos = i + 1;
    }
    for (const auto& info : fresh)
        t->annotCache.insert(insertPos++, info);
    qint64 ms = _perf.elapsed();
    qDebug().noquote() << "[perf] comments incremental page=" << page
             << "entries=" << fresh.size() << "ms=" << ms;
    if (t == currentTab() && m_thumbPanel && m_thumbPanel->isCommentsTabVisible())
        m_thumbPanel->setComments(t->annotCache);
}

// ── Undo/Redo ────────────────────────────────────────────────────────────

// 🔴 P3 (0921): sidecar "backup rồi xoá" chỉ còn cần khi còn một mục undo/redo tham
// chiếu tới nó. Khi mục bị loại khỏi stack (pushUndo cắt trần 100, xoá redoStack) hoặc
// khi đóng tab, phải XOÁ sidecar — nếu không mỗi lần xoá annot ngoài lại bỏ lại một bản
// sao CẢ TỆP (13 MB) không ai dọn.
static void dropUndoSidecar(const MarkupUndoEntry& e) {
    if (e.kind == MarkupUndoEntry::DeleteForeign && !e.trashPath.isEmpty())
        QFile::remove(e.trashPath);
}

void MainWindow::pushUndo(DocTab* t, const MarkupUndoEntry& e) {
    for (const auto& old : t->redoStack) dropUndoSidecar(old);   // P3: sidecar mồ côi
    t->redoStack.clear();
    t->undoStack.append(markupUndoStamp(e));   // T12: hanh dong MOI ⇒ gan seq dong thoi gian
    while (t->undoStack.size() > 100) {
        dropUndoSidecar(t->undoStack.first());                   // P3: mục bị cắt → dọn sidecar
        t->undoStack.removeFirst();
    }
    qDebug().noquote() << "[undo] push kind=" << static_cast<int>(e.kind)
                       << "page=" << e.page << "uid=" << e.uid
                       << "stack=" << t->undoStack.size();
    updateUndoActions();
}

// TR-AA1: hoàn tác MỘT mục (tách từ doUndo cũ) — doUndo mới bọc lại để hỗ trợ
// TurnBoundary (một lượt của Bon Agent = MỘT nhóm undo).
// DE 26/12: markup lop phu (ve duoc tren overlay) khi undo/redo KHONG duoc bo anh nen cua trang.
// Cung tap voi nhanh commit (byOverlay): Rectangle/Ellipse/Line/Arrow/Cloud/Freehand.
static bool undoIsOverlayKindSubtype(int sub) {
    return sub == FPDF_ANNOT_INK || sub == FPDF_ANNOT_SQUARE || sub == FPDF_ANNOT_CIRCLE
        || sub == FPDF_ANNOT_LINE || sub == FPDF_ANNOT_POLYGON;
}

bool MainWindow::undoOneEntry() {
    auto* t = currentTab();
    qDebug().noquote() << "[undo] undoOneEntry goi: undoStack=" << (t ? t->undoStack.size() : -1)
                       << "redoStack=" << (t ? t->redoStack.size() : -1);
    if (!t) { qDebug().noquote() << "[undo] undoOneEntry BO QUA: khong co tab"; return false; }
    // TR-TH1: a page-order transaction rewrites/reloads the whole document in
    // the background; do not consume another undo entry while it is in flight.
    if (t->pageReorderBusy) { qDebug().noquote() << "[undo] undoOneEntry BO QUA: reorder busy"; return false; }
    if (!t->annotMgr) { qDebug().noquote() << "[undo] undoOneEntry BO QUA: annotMgr null"; return false; }
    if (t->undoStack.isEmpty()) { qDebug().noquote() << "[undo] undoOneEntry BO QUA: undoStack rong"; return false; }
    MarkupUndoEntry e = t->undoStack.takeLast();
    qDebug().noquote() << "[undo] apply kind=" << static_cast<int>(e.kind)
                       << "page=" << e.page << "uid=" << e.uid
                       << "ms=" << QDateTime::currentMSecsSinceEpoch();   // DE 26/12: do khoang Z -> apply -> repaint
    bool touchedPO = false;
    bool foreignMove = false;
    bool asyncReorder = false;   // TR-TH1: stacks are owned by the completion callback
    bool queuedWrite = false;    // DE 26/12 10h34: ghi PDFium di qua markupCommits; refresh nam trong tryRun
    bool opOk = true;   // 🔴 P0 (0921): chỉ đẩy sang redoStack khi thao tác THẬT SỰ xong
    switch (e.kind) {
    // TR-TH1: undo a page drag by restoring the FULL stable order that was in
    // effect BEFORE the drag. On failure the callback puts `e` back on the
    // undo stack so Ctrl+Z can be retried (P0 rule: never redo an op that
    // did not actually happen).
    case MarkupUndoEntry::PageReorder: {
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        commitPageOrder(t, e.orderBefore, /*recordUndo=*/false,
            [this, t, s, saved](bool ok) {
                if (!tabAlive(t, s)) return;
                if (ok) t->redoStack.append(saved);
                else    t->undoStack.append(saved);
                updateUndoActions();
            });
        asyncReorder = true;
        break;
    }
    case MarkupUndoEntry::AddShape: {
        // DE 26/12 10h34 (VIEC 1): HIEN NGAY, GHI SAU. Go uid khoi visuals lop overlay ngay
        // (khong lay khoa PDFium); viec xoa that vao PDFium di theo markupCommits.tryRun.
        t->pendingRemoveUids[e.page].insert(e.uid);
        queuedWrite = true;
        // CEO 26/12 14h05: hai view VE tu kho visualsCache (khong tu danh sach truyen vao) => phai go khoi KHO,
        // neu khong net con tren man hinh toi khi PDFium xoa xong (~2 s tren Site Plan).
        t->visualsCache[e.page] = dropPendingRemoves(t, e.page, t->visualsCache.value(e.page));
        applyAnnotVisuals(t, e.page, t->visualsCache.value(e.page),
                          t->overlayCapablePage.value(e.page, false),
                          t->visualsHasForeign.value(e.page, false));
        if (t->view) t->view->update();
        const bool undoOv = undoIsOverlayKindSubtype(e.snap.subtype);
        queueMarkupAction(t, e.page, [this, t, s = t->serial, page = e.page, uid = e.uid, undoOv]() -> bool {
            if (!tabAlive(t, s)) return true;
            {
                // Chi thu khoa KHONG cho: khoa dang bi giu thi tra false de xep hang lai, GUI khong bi chan.
                TryPdfiumLock probe(__FILE__, __LINE__, page);
                if (!probe.held()) return false;
            }
            if (!t->annotMgr) return true;
            const int ai = t->annotMgr->findAnnotIndexByAnyUid(page, uid);
            if (ai >= 0) {
                // removeAnnot phat pageContentChanged (queued); xoa co chan sau khi su kien do da xu ly.
                if (undoOv) t->skipRasterPage = page;
                t->annotMgr->removeAnnot(page, ai);
                if (undoOv) clearSkipRasterAfterQueued(t);
            }
            auto it = t->pendingRemoveUids.find(page);
            if (it != t->pendingRemoveUids.end()) {
                it->remove(uid);
                if (it->isEmpty()) t->pendingRemoveUids.erase(it);
            }
            applyMarkupRefresh(t, page, true);
            return true;
        });
        break;
    }
    case MarkupUndoEntry::DeleteShape: {
        // DE 26/12 14h08: hoan tac xoa hinh di qua markupCommits (FIFO) nhu AddShape. Neu goi
        // addSnapshot dong bo o day thi hinh co the duoc them TRUOC khi lenh xoa (redo) dang cho
        // trong hang doi chay, va lenh do se xoa nham chinh hinh vua khoi phuc.
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        const bool undoOv = undoIsOverlayKindSubtype(e.snap.subtype);
        queueMarkupAction(t, e.page, [this, t, s, saved, undoOv]() -> bool {
            if (!tabAlive(t, s)) return true;
            {
                TryPdfiumLock probe(__FILE__, __LINE__, saved.page);
                if (!probe.held()) return false;
            }
            if (!t->annotMgr) return true;
            if (undoOv) t->skipRasterPage = saved.page;
            bool snapOk = t->annotMgr->addSnapshot(saved.page, saved.snap);
            // 🔴 P2 (0921): addSnapshot co the that bai (subtype PDFium khong tao lai duoc…).
            // Neu van setAnnotUid(nc-1) thi uid gan len annot CUOI TRANG — co the la annot
            // NGOAI ⇒ annot doi tac bong thanh "cua ta" va qua mat chot P0. Giong nhanh Note.
            if (snapOk) {
                int nc = t->annotMgr->annotCount(saved.page);
                if (nc > 0) t->annotMgr->setAnnotUid(saved.page, nc - 1, saved.uid);
            } else {
                qWarning().noquote() << "[undo] addSnapshot that bai — KHONG gan uid page=" << saved.page;
            }
            if (undoOv) clearSkipRasterAfterQueued(t);
            applyMarkupRefresh(t, saved.page, true);
            return true;
        });
        queuedWrite = true;
        break;
    }
    case MarkupUndoEntry::MoveAnnot: {
        // DE 26/12 10h34 (muc 3): Move di qua markupCommits.tryRun (khong giu khoa o GUI).
        // Hinh dich NGAY theo cache (undo = -delta), ghi PDFium sau trong tryRun.
        if (t->doc && t->annotMgr) {
            const int rot = t->doc->pageRotationCached(e.page);
            QList<AnnotVisual> list = t->visualsCache.value(e.page);
            if (rot >= 0 && shiftCachedVisualsForMove(list, e.uid, -e.dxU, -e.dyU, rot)) {
                t->visualsCache[e.page] = list;
                applyAnnotVisuals(t, e.page, list,
                                  t->overlayCapablePage.value(e.page, false),
                                  t->visualsHasForeign.value(e.page, false));
                if (t->view) t->view->update();
            }
        }
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        queueMarkupAction(t, e.page, [this, t, s, saved]() -> bool {
            if (!tabAlive(t, s)) return true;
            { TryPdfiumLock probe(__FILE__, __LINE__, saved.page); if (!probe.held()) return false; }
            int ai = t->annotMgr->findAnnotIndexByAnyUid(saved.page, saved.uid);
            bool fm = false;
            if (ai >= 0) {
                t->annotMgr->moveAnnot(saved.page, ai, -saved.dxU, -saved.dyU);
                fm = !t->annotMgr->isOwnAnnot(saved.page, ai);
            }
            applyMarkupRefresh(t, saved.page, true);
            if (fm && t->renderer) { t->renderer->invalidatePage(saved.page); if (!m_fastMode) t->renderer->requestPage(saved.page, t->zoom); }
            return true;
        });
        queuedWrite = true;
        break;
    }
    case MarkupUndoEntry::RetextAnnot: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->retextNote(e.page, ai, e.oldText);
        touchedPO = true;
        break;
    }
    case MarkupUndoEntry::RestyleAnnot: {
        // DE 26/12 10h34 (muc 3): Restyle di qua markupCommits.tryRun.
        // Hien NGAY (undo = gia tri cu), ca FreeText (mau + co chu).
        if (t->doc && t->annotMgr) {
            QList<AnnotVisual> list = t->visualsCache.value(e.page);
            if (applyStyleToCachedVisuals(list, e.uid, e.oldColor, e.oldWidth, e.oldFill, e.oldFillAlpha, e.isFreeText, e.oldFontSize)) {
                t->visualsCache[e.page] = list;
                applyAnnotVisuals(t, e.page, list,
                                  t->overlayCapablePage.value(e.page, false),
                                  t->visualsHasForeign.value(e.page, false));
                if (t->view) t->view->update();
            }
        }
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        queueMarkupAction(t, e.page, [this, t, s, saved]() -> bool {
            if (!tabAlive(t, s)) return true;
            { TryPdfiumLock probe(__FILE__, __LINE__, saved.page); if (!probe.held()) return false; }
            int ai = t->annotMgr->findAnnotIndexByAnyUid(saved.page, saved.uid);
            if (ai >= 0) {
                if (saved.isFreeText) t->annotMgr->rebuildTextNote(saved.page, ai, saved.oldColor, saved.oldFontSize);
                else                  t->annotMgr->setAnnotStyle(saved.page, ai, saved.oldColor, saved.oldWidth, saved.oldFill, saved.oldFillAlpha);
            }
            applyMarkupRefresh(t, saved.page, saved.isFreeText);
            return true;
        });
        queuedWrite = true;
        break;
    }
    case MarkupUndoEntry::AddNote: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->removeAnnot(e.page, ai);
        buildVectorLayer(t, e.page, true);
        qDebug().noquote() << "[perf] note icon -> rebuild vector layer page=" << e.page;
        touchedPO = true;
        break;
    }
    case MarkupUndoEntry::DeleteNote: {
        bool ok = e.noteIsPopup
            ? t->annotMgr->createPopupNote(e.page, e.noteRect.topLeft(), e.noteText, e.noteAuthor)
            : t->annotMgr->createInlineNote(e.page, e.noteRect, e.noteText, e.noteAuthor,
                                            e.noteWithBackground, e.noteColor, e.noteFontSize);
        if (ok) {
            int nc = t->annotMgr->annotCount(e.page);
            if (nc > 0) t->annotMgr->setAnnotUid(e.page, nc - 1, e.uid);
        }
        buildVectorLayer(t, e.page, true);
        qDebug().noquote() << "[perf] note icon -> rebuild vector layer page=" << e.page;
        touchedPO = true;
        break;
    }
    case MarkupUndoEntry::ContentsEdit: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->setAnnotContents(e.page, ai, e.oldText);
        break;
    }
    case MarkupUndoEntry::ResizeStamp: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->setAnnotRectDisplay(e.page, ai, e.rectOld);
        break;
    }
    case MarkupUndoEntry::DeleteForeign: {
        // VIỆC 3-A3 (0921): dựng lại annot NGOÀI từ sidecar (byte-bằng), rồi nạp lại tab
        // vì tệp đã đổi ở tầng QPDF (mô hình in-memory cũ đã hết hiệu lực).
        if (t->annotMgr->restoreAnnotFromBackup(e.page, e.trashIndex, e.trashPath)) {
            loadTabFile(t, t->pdfPath, true);
            touchedPO = true;
            showToast("Deletion undone — annotation restored", 4000);
        } else {
            showToast("Couldn't undo: " + t->annotMgr->userError(), 5000);
            opOk = false;   // 🔴 P0: thất bại thì giữ ở undoStack, không cho redo "xoá" bừa
        }
        break;
    }
    }
    // TR-TH1: PageReorder finished asynchronously — the completion callback
    // has (or will have) moved `e` between undoStack/redoStack. Do NOT run the
    // generic markup refresh or the synchronous stack bookkeeping below.
    if (asyncReorder) { updateUndoActions(); return true; }
    if (queuedWrite && opOk) {
        // DE 26/12 10h34: AddShape da hien tren overlay; ghi PDFium + refresh nam trong tryRun.
        t->redoStack.append(e);
        m_selPage = -1; m_selIdx = -1;
        if (t->view) t->view->clearSelectedAnnot();
        if (m_continuousView) m_continuousView->clearSelectedAnnot();
        updateUndoActions();
        return true;
    }
    if (!opOk) {
        t->undoStack.append(e);
        updateUndoActions();
        return false;
    }
    t->redoStack.append(e);
    m_selPage = -1; m_selIdx = -1;
    if (t->view) t->view->clearSelectedAnnot();
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
    applyMarkupRefresh(t, e.page, touchedPO);
    if (foreignMove) {
        if (t->renderer) { t->renderer->invalidatePage(e.page); if (!m_fastMode) t->renderer->requestPage(e.page, t->zoom); }
        if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
        qDebug().noquote() << "[undo] foreignMove -> ep render lai trang" << e.page;
    }
    if (e.kind == MarkupUndoEntry::ContentsEdit)
        refreshCommentsForPage(t, e.page);
    updateUndoActions();
    return true;
}

// TR-AA1 — Ctrl+Z / nút ↶: nếu đỉnh stack là TurnBoundary (một lượt của Bon
// Agent) thì gỡ TRỌN N thay đổi của lượt bằng ĐÚNG MỘT lần undo.
void MainWindow::doUndo() {
    // T12 (DE 18/12, CEO 20h00): Edit BAT ⇒ dong thoi gian chung: muc MOI HON duoc hoan tac truoc (noi dung vs chu thich).
    auto* t = currentTab();
    if(auto* edit=findChild<QAction*>("contentEditEntry")){
        auto* undo=findChild<QAction*>("contentEditUndo");
        const unsigned long long markupSeq=t?tr::edit::markupTopUndoSeq<MarkupUndoEntry>(t->undoStack):0;
        const unsigned long long contentSeq=t?t->contentSeqs.undoTop():0;
        if(tr::edit::decideUndoTimeline(edit->isChecked(),undo && undo->isEnabled(),contentSeq,markupSeq)==tr::edit::UndoRoute::Content){undo->trigger();return;}
        // Job noi dung dang chay (action tat tam): thao tac noi dung moi hon ⇒ bo qua phim, khong hoan tac chu thich.
        const bool contentIsNext=tr::edit::decideUndoTimeline(true,true,contentSeq,markupSeq)==tr::edit::UndoRoute::Content;
        if(tr::edit::contentBusyBlocks(edit->isChecked(),undo && undo->isEnabled(),contentIsNext,contentSeq>0)) return;
    }
    // DE 28/12 04h50 (muc 2): Ctrl+Z go overlay markup NGAY, khong doi hang doi PDFium.
    if (t && t->view && t->view->pendingMarkupCount() > 0) {
        t->view->clearPendingMarkups();
        qDebug().noquote() << "[undo] overlay go ngay";
    }
    if (t && deferForMarkup(t, [this, t] { if (currentTab() == t) doUndo(); })) return;
    qDebug().noquote() << "[undo] doUndo goi: hasTab=" << (t != nullptr)
                       << "undoStack=" << (t ? t->undoStack.size() : -1)
                       << "redoStack=" << (t ? t->redoStack.size() : -1)
                       << "ms=" << QDateTime::currentMSecsSinceEpoch();
    if (!t || t->pageReorderBusy || !t->annotMgr) return;
    int n = 1;
    if (!t->undoStack.isEmpty()
        && t->undoStack.last().kind == MarkupUndoEntry::TurnBoundary) {
        n = qMax(1, t->undoStack.last().turnCount);
        t->undoStack.removeLast();       // boundary không vào redo (lượt đã xong)
        qDebug().noquote() << "[undo] TURN BOUNDARY — hoan tac tron luot N=" << n;
    }
    int undone = 0;
    for (int i = 0; i < n; ++i) {
        const int before = t->redoStack.size();
        if (!undoOneEntry()) break;      // mục hỏng giữ nguyên để thử lại
        if (t->redoStack.size() > before) ++undone;
    }
    if (undone > 1) {
        MarkupUndoEntry boundary;
        boundary.kind = MarkupUndoEntry::TurnBoundary;
        boundary.page = -1;
        boundary.turnCount = undone;
        t->redoStack.append(boundary);
        qDebug().noquote() << "[redo] push TURN BOUNDARY count=" << undone;
    }
    updateUndoActions();
}

// TR-AA1 — đẩy ranh giới MỘT LƯỢT ghi của Bon Agent (gọi ở turnFinished).
void MainWindow::pushTurnBoundary(DocTab* t, int count) {
    if (!t || count <= 0) return;
    MarkupUndoEntry ue;
    ue.kind = MarkupUndoEntry::TurnBoundary;
    ue.page = -1;
    ue.turnCount = count;
    pushUndo(t, ue);
    qDebug().noquote() << "[undo] pushTurnBoundary N=" << count;
}

void MainWindow::doRedo() {
    // T12 (DE 18/12, CEO 20h00): doi xung doUndo — muc lam lai la muc hoan tac SAU CUNG trong ca hai ngan.
    auto* t = currentTab();
    if(auto* edit=findChild<QAction*>("contentEditEntry")){
        auto* redo=findChild<QAction*>("contentEditRedo");
        const unsigned long long markupSeq=t?tr::edit::markupTopUndoSeq<MarkupUndoEntry>(t->redoStack):0;
        const unsigned long long contentSeq=t?t->contentSeqs.redoTop():0;
        if(tr::edit::decideRedoTimeline(edit->isChecked(),redo && redo->isEnabled(),contentSeq,markupSeq)==tr::edit::UndoRoute::Content){redo->trigger();return;}
        const bool contentIsNext=tr::edit::decideRedoTimeline(true,true,contentSeq,markupSeq)==tr::edit::UndoRoute::Content;
        if(tr::edit::contentBusyBlocks(edit->isChecked(),redo && redo->isEnabled(),contentIsNext,contentSeq>0)) return;
    }
    if (t && deferForMarkup(t, [this, t] { if (currentTab() == t) doRedo(); })) return;
    if (!t || t->pageReorderBusy || !t->annotMgr || t->redoStack.isEmpty()) return;
    int count = 1;
    const bool grouped = t->redoStack.last().kind == MarkupUndoEntry::TurnBoundary;
    if (grouped) {
        count = qMax(1, t->redoStack.takeLast().turnCount);
        qDebug().noquote() << "[redo] TURN BOUNDARY — lam lai tron luot N=" << count;
    }
    int redone = 0;
    for (int i = 0; i < count; ++i) {
        if (!redoOneEntry()) break;
        ++redone;
    }
    if (grouped && redone > 1) {
        MarkupUndoEntry boundary;
        boundary.kind = MarkupUndoEntry::TurnBoundary;
        boundary.page = -1;
        boundary.turnCount = redone;
        t->undoStack.append(boundary);
        qDebug().noquote() << "[undo] push TURN BOUNDARY after redo count=" << redone;
    }
    updateUndoActions();
}

bool MainWindow::redoOneEntry() {
    auto* t = currentTab();
    qDebug().noquote() << "[redo] doRedo goi: hasTab=" << (t != nullptr)
                       << "undoStack=" << (t ? t->undoStack.size() : -1)
                       << "redoStack=" << (t ? t->redoStack.size() : -1);
    if (!t) { qDebug().noquote() << "[redo] doRedo BO QUA: khong co tab"; return false; }
    // TR-TH1: see doUndo — one page-order transaction at a time.
    if (t->pageReorderBusy) { qDebug().noquote() << "[redo] doRedo BO QUA: reorder busy"; return false; }
    if (!t->annotMgr) { qDebug().noquote() << "[redo] doRedo BO QUA: annotMgr null"; return false; }
    if (t->redoStack.isEmpty() || t->redoStack.last().kind == MarkupUndoEntry::TurnBoundary) {
        qDebug().noquote() << "[redo] doRedo BO QUA: redoStack rong/ranh gioi"; return false;
    }
    MarkupUndoEntry e = t->redoStack.takeLast();
    qDebug().noquote() << "[redo] apply kind=" << static_cast<int>(e.kind)
                       << "page=" << e.page << "uid=" << e.uid;
    bool touchedPO = false;
    bool foreignMove = false;
    bool asyncReorder = false;   // TR-TH1: stacks are owned by the completion callback
    bool queuedWrite = false;    // DE 26/12 10h34: ghi PDFium di qua markupCommits; refresh nam trong tryRun
    bool opOk = true;   // 🔴 P0 (0921): chỉ đẩy sang undoStack khi thao tác THẬT SỰ xong
    switch (e.kind) {
    // TR-TH1: redo re-applies the order that was in effect AFTER the drag.
    case MarkupUndoEntry::PageReorder: {
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        commitPageOrder(t, e.orderAfter, /*recordUndo=*/false,
            [this, t, s, saved](bool ok) {
                if (!tabAlive(t, s)) return;
                if (ok) t->undoStack.append(saved);
                else    t->redoStack.append(saved);
                updateUndoActions();
            });
        asyncReorder = true;
        break;
    }
    case MarkupUndoEntry::DeleteShape: {
        // DE 26/12 14h08: giong chieu AddShape: go hinh NGAY khoi kho ve (khong doi PDFium),
        // ghi xoa that trong tryRun cua markupCommits; FIFO giu thu tu voi cac lenh khac.
        const quint64 s = t->serial;
        t->pendingRemoveUids[e.page].insert(e.uid);
        t->visualsCache[e.page] = dropPendingRemoves(t, e.page, t->visualsCache.value(e.page));
        applyAnnotVisuals(t, e.page, t->visualsCache.value(e.page),
                          t->overlayCapablePage.value(e.page, false),
                          t->visualsHasForeign.value(e.page, false));
        if (t->view) t->view->update();
        const bool redoOv = undoIsOverlayKindSubtype(e.snap.subtype);
        queueMarkupAction(t, e.page, [this, t, s, page = e.page, uid = e.uid, redoOv]() -> bool {
            if (!tabAlive(t, s)) return true;
            {
                TryPdfiumLock probe(__FILE__, __LINE__, page);
                if (!probe.held()) return false;
            }
            if (!t->annotMgr) return true;
            const int ai = t->annotMgr->findAnnotIndexByAnyUid(page, uid);
            if (ai >= 0) {
                if (redoOv) t->skipRasterPage = page;
                t->annotMgr->removeAnnot(page, ai);
                if (redoOv) clearSkipRasterAfterQueued(t);
            }
            auto it = t->pendingRemoveUids.find(page);
            if (it != t->pendingRemoveUids.end()) {
                it->remove(uid);
                if (it->isEmpty()) t->pendingRemoveUids.erase(it);
            }
            applyMarkupRefresh(t, page, true);
            return true;
        });
        queuedWrite = true;
        break;
    }
    case MarkupUndoEntry::AddShape: {
        // DE 26/12 10h34 (muc 3): redo AddShape di cung duong markupCommits.tryRun.
        // Khong giu khoa PDFium o luong GUI; FIFO giu thu tu Ctrl+Z / Ctrl+Y.
        // Hinh hien NGAY tu snapshot (cache trang, khong giu khoa); ghi PDFium sau trong tryRun.
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        if (t->doc) {
            const QSizeF ps = t->doc->pageSize(e.page);
            const int rot = t->doc->pageRotationCached(e.page);
            const QPointF bo = t->doc->pageBoxOriginCached(e.page);
            if (ps.width() > 0 && ps.height() > 0 && rot >= 0) {
                const AnnotSnapshot& sn = e.snap;
                AnnotVisual av;
                av.page = e.page; av.uid = e.uid; av.subtype = sn.subtype;
                av.rect = pdfSnapRectToDisp(sn.rl, sn.rt, sn.rr, sn.rb, ps.width(), ps.height(), rot, bo.x(), bo.y());
                if (sn.hasColor) av.stroke = QColor(int(sn.r), int(sn.g), int(sn.b));
                av.hasColor = sn.hasColor;
                av.hasFill = sn.hasFill;
                if (sn.hasFill) av.fill = QColor(int(sn.fr), int(sn.fg), int(sn.fb), int(sn.fa));
                av.border = sn.border;
                av.text = sn.contents;
                av.hasAP = false;
                // Ink/Quad: snapshot luu toa do PDF goc; doi tung diem sang hien thi (cung cong thuc buildVisual).
                for (const auto& stroke : sn.ink) {
                    QVector<QPointF> d;
                    d.reserve(stroke.size());
                    for (const QPointF& p : stroke)
                        d.append(pdfToDisp(p.x(), p.y(), ps.width(), ps.height(), rot, bo.x(), bo.y()));
                    av.ink.append(d);
                }
                for (int q = 0; q + 3 < sn.quadPoints.size(); q += 4) {
                    QPointF pts[4];
                    for (int k = 0; k < 4; ++k)
                        pts[k] = pdfToDisp(sn.quadPoints[q + k].x(), sn.quadPoints[q + k].y(),
                                           ps.width(), ps.height(), rot, bo.x(), bo.y());
                    double l = pts[0].x(), r = pts[0].x(), tp = pts[0].y(), b = pts[0].y();
                    for (int k = 1; k < 4; ++k) {
                        l = qMin(l, pts[k].x()); r = qMax(r, pts[k].x());
                        tp = qMin(tp, pts[k].y()); b = qMax(b, pts[k].y());
                    }
                    av.quads.append(QRectF(l, tp, r - l, b - tp));
                }
                {
                    QList<AnnotVisual> list = t->visualsCache.value(e.page);
                    list.append(av);
                    t->visualsCache[e.page] = list;
                    applyAnnotVisuals(t, e.page, list,
                                      t->overlayCapablePage.value(e.page, false),
                                      t->visualsHasForeign.value(e.page, false));
                    if (t->view) t->view->update();
                }
            }
        }
        const bool redoOv = undoIsOverlayKindSubtype(saved.snap.subtype);
        queueMarkupAction(t, e.page, [this, t, s, saved, redoOv]() -> bool {
            if (!tabAlive(t, s)) return true;
            {
                TryPdfiumLock probe(__FILE__, __LINE__, saved.page);
                if (!probe.held()) return false;
            }
            if (redoOv) t->skipRasterPage = saved.page;   // addSnapshot/setAnnotUid phat pageContentChanged (queued)
            bool snapOk = t->annotMgr->addSnapshot(saved.page, saved.snap);
            if (snapOk) {
                int nc = t->annotMgr->annotCount(saved.page);
                if (nc > 0) t->annotMgr->setAnnotUid(saved.page, nc - 1, saved.uid);
            } else {
                qWarning().noquote() << "[undo] addSnapshot that bai — KHONG gan uid page=" << saved.page;
            }
            if (redoOv) clearSkipRasterAfterQueued(t);
            applyMarkupRefresh(t, saved.page, true);
            return true;
        });
        queuedWrite = true;
        break;
    }
    case MarkupUndoEntry::MoveAnnot: {
        // DE 26/12 10h34 (muc 3): redo Move di qua markupCommits.tryRun.
        // Hinh dich NGAY theo cache (redo = +delta), ghi PDFium sau trong tryRun.
        if (t->doc && t->annotMgr) {
            const int rot = t->doc->pageRotationCached(e.page);
            QList<AnnotVisual> list = t->visualsCache.value(e.page);
            if (rot >= 0 && shiftCachedVisualsForMove(list, e.uid, e.dxU, e.dyU, rot)) {
                t->visualsCache[e.page] = list;
                applyAnnotVisuals(t, e.page, list,
                                  t->overlayCapablePage.value(e.page, false),
                                  t->visualsHasForeign.value(e.page, false));
                if (t->view) t->view->update();
            }
        }
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        queueMarkupAction(t, e.page, [this, t, s, saved]() -> bool {
            if (!tabAlive(t, s)) return true;
            { TryPdfiumLock probe(__FILE__, __LINE__, saved.page); if (!probe.held()) return false; }
            int ai = t->annotMgr->findAnnotIndexByAnyUid(saved.page, saved.uid);
            bool fm = false;
            if (ai >= 0) {
                t->annotMgr->moveAnnot(saved.page, ai, saved.dxU, saved.dyU);
                fm = !t->annotMgr->isOwnAnnot(saved.page, ai);
            }
            applyMarkupRefresh(t, saved.page, true);
            if (fm && t->renderer) { t->renderer->invalidatePage(saved.page); if (!m_fastMode) t->renderer->requestPage(saved.page, t->zoom); }
            return true;
        });
        queuedWrite = true;
        break;
    }

    case MarkupUndoEntry::RetextAnnot: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->retextNote(e.page, ai, e.newText);
        touchedPO = true;
        break;
    }
    case MarkupUndoEntry::RestyleAnnot: {
        // DE 26/12 10h34 (muc 3): redo Restyle di qua markupCommits.tryRun.
        // Hien NGAY (redo = gia tri moi), ca FreeText (mau + co chu).
        if (t->doc && t->annotMgr) {
            QList<AnnotVisual> list = t->visualsCache.value(e.page);
            if (applyStyleToCachedVisuals(list, e.uid, e.newColor, e.newWidth, e.newFill, e.newFillAlpha, e.isFreeText, e.newFontSize)) {
                t->visualsCache[e.page] = list;
                applyAnnotVisuals(t, e.page, list,
                                  t->overlayCapablePage.value(e.page, false),
                                  t->visualsHasForeign.value(e.page, false));
                if (t->view) t->view->update();
            }
        }
        const quint64 s = t->serial;
        const MarkupUndoEntry saved = e;
        queueMarkupAction(t, e.page, [this, t, s, saved]() -> bool {
            if (!tabAlive(t, s)) return true;
            { TryPdfiumLock probe(__FILE__, __LINE__, saved.page); if (!probe.held()) return false; }
            int ai = t->annotMgr->findAnnotIndexByAnyUid(saved.page, saved.uid);
            if (ai >= 0) {
                if (saved.isFreeText) t->annotMgr->rebuildTextNote(saved.page, ai, saved.newColor, saved.newFontSize);
                else                  t->annotMgr->setAnnotStyle(saved.page, ai, saved.newColor, saved.newWidth, saved.newFill, saved.newFillAlpha);
            }
            applyMarkupRefresh(t, saved.page, saved.isFreeText);
            return true;
        });
        queuedWrite = true;
        break;
    }
    case MarkupUndoEntry::AddNote: {
        bool ok = e.noteIsPopup
            ? t->annotMgr->createPopupNote(e.page, e.noteRect.topLeft(), e.noteText, e.noteAuthor)
            : t->annotMgr->createInlineNote(e.page, e.noteRect, e.noteText, e.noteAuthor,
                                            e.noteWithBackground, e.noteColor, e.noteFontSize);
        if (ok) {
            int nc = t->annotMgr->annotCount(e.page);
            if (nc > 0) t->annotMgr->setAnnotUid(e.page, nc - 1, e.uid);
        }
        buildVectorLayer(t, e.page, true);
        qDebug().noquote() << "[perf] note icon -> rebuild vector layer page=" << e.page;
        touchedPO = true;
        break;
    }
    case MarkupUndoEntry::DeleteNote: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->removeAnnot(e.page, ai);
        buildVectorLayer(t, e.page, true);
        qDebug().noquote() << "[perf] note icon -> rebuild vector layer page=" << e.page;
        touchedPO = true;
        break;
    }
    case MarkupUndoEntry::ContentsEdit: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->setAnnotContents(e.page, ai, e.newText);
        break;
    }
    case MarkupUndoEntry::ResizeStamp: {
        int ai = t->annotMgr->findAnnotIndexByAnyUid(e.page, e.uid);
        if (ai >= 0) t->annotMgr->setAnnotRectDisplay(e.page, ai, e.rectNew);
        break;
    }
    case MarkupUndoEntry::DeleteForeign: {
        // VIỆC 3-A3 (0921): redo = xoá lại (sidecar vẫn còn để hoàn tác tiếp).
        // 🔴 P0 (0921): BẮT BUỘC saveDocument() TRƯỚC loadTabFile. loadTabFile đóng rồi
        // mở lại tệp TỪ ĐĨA (t->doc->close(); t->doc->open(path)) ⇒ nếu chỉ xoá trong bộ
        // nhớ thì việc xoá bị ĐÈ MẤT: redo báo "đã xoá" mà annot vẫn còn, trong khi e vẫn
        // được append vào undoStack ⇒ Ctrl+Z kế tiếp CHÈN THÊM một bản ⇒ annot đối tác
        // bị NHÂN ĐÔI. Theo đúng khuôn nhánh Undo (restoreAnnotFromBackup tự ghi tệp).
        if (!t->annotMgr->removeAnnot(e.page, e.trashIndex)) { opOk = false; break; }
        if (!t->annotMgr->saveDocument()) {
            loadTabFile(t, t->pdfPath, true);   // nạp lại từ đĩa để bộ nhớ khớp tệp
            showToast("Couldn't save, so the redo was skipped: "
                                     + t->annotMgr->userError(), 5000);
            opOk = false;
            break;
        }
        loadTabFile(t, t->pdfPath, true);
        touchedPO = true;
        break;
    }
    }
    // TR-TH1: PageReorder is asynchronous — see doUndo.
    if (asyncReorder) { updateUndoActions(); return true; }
    if (queuedWrite && opOk) {
        // DE 26/12 10h34: AddShape redo — ghi PDFium + refresh nam trong tryRun.
        t->undoStack.append(e);
        m_selPage = -1; m_selIdx = -1;
        if (t->view) t->view->clearSelectedAnnot();
        if (m_continuousView) m_continuousView->clearSelectedAnnot();
        updateUndoActions();
        return true;
    }
    if (!opOk) {
        // Thao tác chưa thành công: giữ nguyên mục để làm lại, TUYỆT ĐỐI không đẩy sang
        // undoStack (nếu đẩy, Ctrl+Z sẽ "hoàn tác" một việc chưa từng xảy ra ⇒ nhân bản).
        t->redoStack.append(e);
        updateUndoActions();
        return false;
    }
    t->undoStack.append(e);
    m_selPage = -1; m_selIdx = -1;
    if (t->view) t->view->clearSelectedAnnot();
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
    applyMarkupRefresh(t, e.page, touchedPO);
    if (foreignMove) {
        if (t->renderer) { t->renderer->invalidatePage(e.page); if (!m_fastMode) t->renderer->requestPage(e.page, t->zoom); }
        if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
        qDebug().noquote() << "[redo] foreignMove -> ep render lai trang" << e.page;
    }
    if (e.kind == MarkupUndoEntry::ContentsEdit)
        refreshCommentsForPage(t, e.page);
    updateUndoActions();
    return true;
}

void MainWindow::applyMarkupRefresh(DocTab* t, int page, bool touchedPageObjects) {
    t->dirty = true; updateTabDirty(t);
    invalidateAnnotPage(t, page);
    if (touchedPageObjects)
        t->pagesNeedGenerate.insert(page);
    refreshAnnotVisuals(t, page);
    // Trang khong overlay duoc ma dang lay lop vector thi go lop ra truoc khi ve lai
    // raster, neu khong re-render bi chan (drop reason=vectorReady) va markup vo hinh.
    forceRasterPage(t, page);
    if (canFastPath(t, page)) { if (t->view) t->view->update(); }
    else if (baseIsVector(t, page)) {
        if (t->renderer) t->renderer->invalidatePage(page);
        if (t->view) t->view->update();
        qDebug() << "[perf] skip full render (nen la vector) page=" << page;
    } else {
        if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
        if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
    }
    // Undo/redo: chi refresh comments neu bang dang hien
    if (touchedPageObjects || (m_thumbPanel && m_thumbPanel->isCommentsTabVisible()))
        refreshCommentsForPage(t, page);
    if (touchedPageObjects && baseIsVector(t, page) && t->annotMgr && t->doc) {
        rebuildNoteTilesNonBlocking(t, t->serial, page, 0);
        if (t->view) { t->view->invalidateTileTextures(); t->view->update(); }
    }
}

void MainWindow::updateUndoActions() {
    if(auto* edit=findChild<QAction*>("contentEditEntry");edit && edit->isChecked()){
        auto* undo=findChild<QAction*>("contentEditUndo");auto* redo=findChild<QAction*>("contentEditRedo");
        // T12 (DE 19/12): nut Undo cung bat khi con muc CHU THICH de hoan tac (doUndo chon ngan theo thoi gian).
        // Truoc day chi phu thuoc hoan tac noi dung ⇒ chu thich cuoi cung khong go duoc bang nut khi Edit BAT.
        auto* tUndo = currentTab();
        const bool markupUndo = tUndo && !tUndo->undoStack.isEmpty();
        if(m_undoAct)m_undoAct->setEnabled((undo && undo->isEnabled()) || markupUndo);
        if(m_redoAct)m_redoAct->setEnabled(redo && redo->isEnabled());
        return;
    }
    auto* t = currentTab();
    if (m_undoAct) m_undoAct->setEnabled(t && (!t->undoStack.isEmpty() || !t->markupCommits.isEmpty()));
    if (m_redoAct) m_redoAct->setEnabled(t && !t->redoStack.isEmpty());
    qDebug().noquote() << "[undo] actions undo=" << (m_undoAct ? m_undoAct->isEnabled() : false)
                       << "redo=" << (m_redoAct ? m_redoAct->isEnabled() : false)
                       << "undoStack=" << (t ? t->undoStack.size() : -1)
                       << "redoStack=" << (t ? t->redoStack.size() : -1);
}

// ── Chon/keo markup — DUNG CHUNG cho PdfGpuView + ContinuousView ─────────────
// (SPEC_CONTINUOUS_MARKUP_EDIT_2026-08-16). Ba ham nay giu nguyen DUONG undo
// san co (pushUndo + MarkupUndoEntry::MoveAnnot) va AnnotationManager::moveAnnot
// (tinh tien, khong xoa-dung-lai). View nao goi thi dung chung mot noi.

void MainWindow::setMarkupSelectionViews(DocTab* t, int page, const QRectF& rectPdf,
                                         const QString& uid, const QString& type, bool isOwn) {
    // 🔴 VIỆC 3-A1 (0921): tay nắm gốc (co giãn) CHỈ hiện cho annot CỦA TA. Annot phần
    // mềm khác mà hiện tay nắm = hứa suông: kéo sẽ đổi /Rect mà /AP giữ nguyên (hình
    // méo) và backend guardWrite từ chối. Chặn ngay ở tầng hiển thị.
    const bool canResize = isOwn && (type == QLatin1String("Stamp")
                                  || type == QLatin1String("FreeText"));
    m_selGroup.clear();
    if (t->view) {
        t->view->setSelectedAnnot(rectPdf);
        t->view->setSelectedGroup({}, {});
        // Insert Image: Stamp cua TorReader co 4 tay nam goc de co gian.
        // 🔴 0903 owner chot: FreeText CUNG phai keo goc duoc — khung quyet dinh cho
        // xuong dong, co chu GIU NGUYEN (owner: "nam goc khung keo, text xuong dong theo").
        // Duong ghi la CHUNG (annotationResizeRequested -> onAnnotResize ->
        // setAnnotRectDisplay), khong rieng cho Stamp, nen chi can mo cong nay.
        t->view->setSelectResizable(canResize);
        if (type == QLatin1String("FreeText") && isOwn) {
            t->view->setDragNote(rectPdf.normalized());
        } else {
            t->view->setDragTarget(uid, QString(), 0.0f, QColor());  // bb-ok: mau rong = khong co
        }
    }
    if (m_continuousView) {
        m_continuousView->setSelectedAnnot(page, rectPdf);
        m_continuousView->setSelectedGroup({});
        m_continuousView->setSelectResizable(canResize);
        if (type == QLatin1String("FreeText") && isOwn)
            m_continuousView->setDragNote(rectPdf.normalized());
        else
            m_continuousView->setDragTarget(uid, QString(), 0.0f, QColor());  // bb-ok: mau rong = khong co
    }
}

void MainWindow::clearMarkupSelectionViews(DocTab* t) {
    m_selGroup.clear();
    if (t->view) t->view->clearSelectedAnnot();
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
}

int MainWindow::currentViewRotation() const {
    auto* t = const_cast<MainWindow*>(this)->currentTab();
    return (t && t->doc) ? t->doc->viewRotation() : 0;
}

void MainWindow::rotateView(int deltaQuarter) {
    if (!qEnvironmentVariableIsSet("TORREADER_ENABLE_ROTATE_VIEW")) return;   // owner 30/11: tinh nang xoay da bo khoi ban phat hanh
    QElapsedTimer rotationTimer;
    rotationTimer.start();
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen() || !t->annotMgr) return;
    if (deferForMarkup(t, [this, t, deltaQuarter] { if (currentTab() == t) rotateView(deltaQuarter); })) return;
    if (!m_rotationReady) {
        if (m_rotationPreparing) return;
        m_rotationPreparing = true;
        // Let in-flight PDFium calls finish without blocking the event loop.
        // The document remains alive throughout this preparation stage.
        if (m_continuousView) m_continuousView->clearDocument();
        t->renderer->cancelPending();
        if (t->thumbPool) t->thumbPool->requestStop();
        t->annotMgr->stopScan();
        t->vecGen->fetch_add(1, std::memory_order_acq_rel);
        trdoc::cancelAll(t->doc->raw());
        if (t->fgnPending) t->fgnPending->cancel();
        if (t->fgnLayer) t->fgnLayer->cancel();
        if (t->heavyRegionCancel) t->heavyRegionCancel->storeRelease(1);
        auto* ready = new QTimer(this);
        ready->setInterval(10);
        connect(ready, &QTimer::timeout, this, [this, t, serial = t->serial, deltaQuarter, ready,
                                              cacheClosing = false]() mutable {
            if (!tabAlive(t, serial)) {
                ready->stop(); ready->deleteLater(); m_rotationPreparing = false; return;
            }
            if (t->thumbPool && !t->thumbPool->workersStopped()) return;
            if (!t->renderer->waitIdle(0)) return;
            for (const auto& work : t->bgWaits) if (!work.done()) return;
            if (trdoc::inflight(t->doc->raw()) > 0) return;
            if (!cacheClosing) {
                // Closing cached PDFium text/page handles can take hundreds of
                // milliseconds on CAD sheets. Drain them off the event thread,
                // after all readers finish and before the document is reopened.
                cacheClosing = true;
                const auto doc = t->doc->raw();
                auto cleanup = QtConcurrent::run([doc] {
                    TimedPdfiumLock lock(__FILE__, __LINE__);
                    PageCache::forgetDocument(doc);
                });
                t->addBgWait(cleanup);
                return;
            }
            ready->stop(); ready->deleteLater();
            m_rotationPreparing = false;
            m_rotationReady = true;
            if (currentTab() == t) rotateView(deltaQuarter);
            else { t->annotMgr->resetScan(); loadTabFile(t, t->pdfPath, true); }
            m_rotationReady = false;
        });
        ready->start();
        return;
    }
    BusyCursor busy;   // dung lai ban sao xoay bang QPDF: vai tram ms - vai giay voi tep rat lon
    QString snap;
    if (t->dirty || !t->pagesNeedGenerate.isEmpty()) {
        // Chinh sua chua luu van phai con sau khi dung lai ban xoay: ghi tai lieu DANG MO ra tep tam (khong dong vao tep that).
        for (int pg : t->pagesNeedGenerate) t->annotMgr->generateContentForPage(pg);
        t->pagesNeedGenerate.clear();
        snap = QDir::tempPath() + QStringLiteral("/torreader_snap_%1.pdf").arg(QCoreApplication::applicationPid());
        t->annotMgr->setDocument(t->doc->raw(), snap);
        if (!t->annotMgr->saveDocument()) {
            QFile::remove(snap);
            t->annotMgr->setDocument(t->doc->raw(), t->pdfPath);
            showToast("Couldn't rotate the view: " + t->annotMgr->userError(), 5000);
            return;
        }
    }
    const int before = t->doc->viewRotation();
    const int target = (before + deltaQuarter) & 3;
    m_selPage = -1; m_selIdx = -1; m_selGroup.clear();
    clearMarkupSelectionViews(t);
    t->doc->setViewRotation(target, snap);
    const qint64 prepareMs = rotationTimer.elapsed();
    if (m_continuousView) m_continuousView->clearDocument();   // khung trang doi chieu: bo anh/bo cuc cu (nhanh "cung tai lieu" se giu lai)
    const bool previousSuppress = m_suppressFullThumbPrefetch;
    m_suppressFullThumbPrefetch = true;
    loadTabFile(t, t->pdfPath.isEmpty() ? t->doc->filePath() : t->pdfPath, true);
    m_suppressFullThumbPrefetch = previousSuppress;
    qDebug() << "[rotateview-timing] prepare=" << prepareMs
             << "reload=" << rotationTimer.elapsed() - prepareMs;
    if (!snap.isEmpty()) QFile::remove(snap);
    if (t->view && t->doc->isOpen()) {   // khung trang Quality doi chieu (view giu kich thuoc/anh/tile cua huong cu)
        t->view->setPendingPage(t->currentPage, t->doc->pageSize(t->currentPage));
        t->view->invalidateTiles();
        t->view->invalidateSharp();
        t->view->centerPage();
    }
    if (t->doc->viewRotation() != target) { showToast("Couldn't rotate the view of this document", 4000); return; }
    qDebug().noquote() << "[rotateview] goc" << target * 90 << "do (hien thi, khong ghi tep) dirty=" << t->dirty;
    showToast(target == 0 ? QStringLiteral("View rotation reset  (file not changed)")
                          : QStringLiteral("View rotated %1°  (file not changed)").arg(target * 90), 2500);
}

int MainWindow::indexOfUid(DocTab* t, int page, const QString& uid) {
    bool ok = true;
    const auto& list = annotsForPage(t, page, &ok);
    if (!ok || uid.isEmpty()) return -1;
    for (int i = 0; i < list.size(); ++i)
        if (list[i].uid == uid) return i;
    return -1;
}

// Select tool: bam xuong markup (tru Highlight — de van boi chon chu duoc tren chu da to) thi uu tien markup.
bool MainWindow::markupHitAt(DocTab* t, int page, const QPointF& pt) {
    if (!t || !t->annotMgr) return false;
    bool ok = true;
    const auto& list = annotsForPage(t, page, &ok);
    if (!ok) return false;
    for (int i = list.size() - 1; i >= 0; --i) {
        if (list[i].type == QLatin1String("Widget") || list[i].type == QLatin1String("Highlight")) continue;
        if (list[i].rect.normalized().adjusted(-3, -3, 3, 3).contains(pt)) return true;
    }
    return false;
}

// Chon (lai) nhom theo uid: dung khung moi tu danh sach hien tai; 1 cai => chon don nhu click.
void MainWindow::applyGroupSelection(DocTab* t, int page, const QStringList& uids) {
    bool ok = true;
    const auto& list = annotsForPage(t, page, &ok);
    if (!ok) {   // luong nen dang nap lai trang (sau di chuyen/doi mau): lam lai khi xong, neu khong khung tung markup o lai vi tri cu
        qDebug().noquote() << "[marquee] chon lai nhom: trang dang nap nen, hen lai";
        t->annotWaiters[page] = [this, t, page, uids] { if (t->currentPage == page) applyGroupSelection(t, page, uids); };
        t->annotMgr->setUserBusy(true);
        return;
    }
    QStringList keep; QList<QRectF> rects; QRectF u; int first = -1;
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].uid.isEmpty() || !uids.contains(list[i].uid)) continue;
        keep << list[i].uid; rects << list[i].rect.normalized();
        u = u.isNull() ? rects.last() : u.united(rects.last());
        if (first < 0) first = i;
    }
    qDebug().noquote() << "[marquee] chon nhom n=" << keep.size() << "union=" << u << "r0=" << (rects.isEmpty() ? QRectF() : rects.first());
    if (keep.isEmpty()) { m_selPage = -1; m_selIdx = -1; clearMarkupSelectionViews(t); m_thumbPanel->selectCommentFor(-1, -1); return; }
    m_selPage = page; m_selIdx = first;
    if (keep.size() == 1) {
        setMarkupSelectionViews(t, page, rects[0], keep[0], list[first].type, list[first].isOwn);
    } else {
        m_selGroup = keep;
        if (t->view) {
            t->view->setSelectedAnnot(u);
            t->view->setSelectResizable(false);
            t->view->setDragTarget(QString(), QString(), 0.0f, QColor());  // bb-ok: mau rong = khong co
            t->view->setSelectedGroup(rects, keep);
        }
        if (m_continuousView) {
            m_continuousView->setSelectedAnnot(page, u);
            m_continuousView->setSelectResizable(false);
            m_continuousView->setSelectedGroup(rects);
        }
    }
    m_thumbPanel->selectCommentFor(page, first);
}

void MainWindow::onAnnotMarquee(DocTab* t, int page, const QRectF& rectDisp, int mods) {
    if (!t || !t->annotMgr) return;
    bool ok = true;
    const auto& list = annotsForPage(t, page, &ok);
    if (!ok) {   // luong nen dang nap trang: lam lai khi xong (nhu onAnnotPick)
        t->annotWaiters[page] = [this, t, page, rectDisp, mods] { if (t->currentPage == page) onAnnotMarquee(t, page, rectDisp, mods); };
        t->annotMgr->setUserBusy(true);
        return;
    }
    QList<QRectF> rects; QList<bool> eligible;
    for (const AnnotInfo& a : list) {
        rects << a.rect;
        // Chi markup CUA TA (co uid): chu thich ngoai, o chu ky/form khong vao nhom.
        eligible << (a.isOwn && !a.uid.isEmpty() && a.type != QLatin1String("Widget"));
    }
    QStringList uids;
    for (int i : Marquee::pick(rects, eligible, rectDisp, mods)) uids << list[i].uid;
    if ((mods & Marquee::Add) && m_selPage == page) {
        if (m_selGroup.isEmpty() && m_selIdx >= 0 && m_selIdx < list.size() && !list[m_selIdx].uid.isEmpty())
            uids << list[m_selIdx].uid;
        else
            uids << m_selGroup;
        uids.removeDuplicates();
    }
    qDebug().noquote() << "[marquee] page=" << page << "khung=" << rectDisp << "mods=" << mods << "chon=" << uids.size();
    if (uids.isEmpty()) {
        if (!(mods & Marquee::Add)) { m_selPage = -1; m_selIdx = -1; clearMarkupSelectionViews(t); m_thumbPanel->selectCommentFor(-1, -1); }
        return;
    }
    applyGroupSelection(t, page, uids);
}

void MainWindow::moveSelectedGroup(DocTab* t, int page, double dx, double dy) {
    const QStringList uids = m_selGroup;
    m_inGroupOp = true;
    for (const QString& uid : uids) {
        const int idx = indexOfUid(t, page, uid);
        if (idx < 0) continue;
        m_selIdx = idx;
        onAnnotMove(t, page, dx, dy);
    }
    m_inGroupOp = false;
    applyGroupSelection(t, page, uids);
}

void MainWindow::deleteSelectedGroup() {
    auto* t = currentTab();
    if (!t || !groupActive()) return;
    const int page = m_selPage;
    const QStringList uids = m_selGroup;
    for (const QString& uid : uids) {
        const int idx = indexOfUid(t, page, uid);
        if (idx >= 0) deleteSelectedAnnot(page, idx);   // moi cai mot muc Undo (Ctrl+Z tung cai)
    }
    m_selGroup.clear();
    m_selPage = -1; m_selIdx = -1;
    clearMarkupSelectionViews(t);
    m_thumbPanel->selectCommentFor(-1, -1);
}

// Doi mau ca nhom. Loai khong co mau (anh Stamp...) hoac bi tu choi thi bo qua, khong bao loi.
void MainWindow::recolorSelectedGroup(DocTab* t, int page) {
    if (!t || !t->annotMgr || !groupActive()) return;
    // TORREADER_RECOLOR_HEX: kiem thu tu dong bo qua hop mau (chi dung khi do).
    const QColor c = qEnvironmentVariableIsSet("TORREADER_RECOLOR_HEX")
        ? QColor(qEnvironmentVariable("TORREADER_RECOLOR_HEX"))
        : QColorDialog::getColor(m_annotStyle.strokeColor, this, "Markup colour");
    if (!c.isValid()) return;
    const QStringList uids = m_selGroup;
    int done = 0;
    for (const QString& uid : uids) {
        const int real = t->annotMgr->findAnnotIndexByUid(page, uid);
        if (real < 0) continue;
        QString type; QColor oc; float w = 1, fs = 11; bool hasFill = false; int fa = 255;
        if (!t->annotMgr->getAnnotEditState(page, real, type, oc, w, fs, &hasFill, &fa)) continue;
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::RestyleAnnot; ue.page = page; ue.uid = uid;
        ue.oldColor = oc; ue.newColor = c;
        if (type == QLatin1String("FreeText")) {
            if (!t->annotMgr->rebuildTextNote(page, real, c, fs)) continue;
            ue.oldFontSize = fs; ue.newFontSize = fs; ue.isFreeText = true;
        } else {
            if (!t->annotMgr->setAnnotStyle(page, real, c, w, hasFill, fa)) continue;
            ue.oldWidth = w; ue.newWidth = w; ue.oldFill = hasFill; ue.newFill = hasFill;
            ue.oldFillAlpha = fa; ue.newFillAlpha = fa; ue.isFreeText = false;
        }
        pushUndo(t, ue);
        ++done;
    }
    qDebug().noquote() << "[marquee] doi mau nhom" << done << "/" << uids.size();
    if (!done) { showToast("None of the selected markups has a colour to change", 3000); return; }
    t->dirty = true; updateTabDirty(t);
    invalidateAnnotPage(t, page);
    t->pagesNeedGenerate.insert(page);
    refreshAnnotVisuals(t, page);
    forceRasterPage(t, page);
    if (canFastPath(t, page)) {
        if (t->view) t->view->update();
    } else if (baseIsVector(t, page)) {
        if (t->renderer) t->renderer->invalidatePage(page);
        if (t->view) t->view->update();
    } else {
        if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
        if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
    }
    refreshCommentsForPage(t, page);
    applyGroupSelection(t, page, uids);
}

void MainWindow::groupContextMenu(DocTab* t, int page, const QPoint& gpos) {
    QMenu menu(this);
    QAction* col = menu.addAction(QString("Change colour of %1 markups…").arg(m_selGroup.size()));
    QAction* del = menu.addAction(QString("Delete %1 markups").arg(m_selGroup.size()));
    QAction* chosen = menu.exec(gpos);
    if (chosen == del) deleteSelectedGroup();
    else if (chosen == col) recolorSelectedGroup(t, page);
}

void MainWindow::onAnnotPick(DocTab* t, int page, const QPointF& pt) {
    // 🔴 LOG-ONLY 2026-09-01: owner bao "Note/Text khong select duoc trong Continuous".
    // Duong chon KHONG he loc bo chung, nen phai do moi biet chet o dau: khong toi day,
    // hay toi ma khong trung o nao.
    // 🔴 LƯỢT 40b: thêm retry khi lock bận, không dùng visual fallback (rủi ro index)
    qDebug().noquote() << "[pick] onAnnotPick page=" << page << "diem=" << pt
                       << "cheDo=" << (m_fastMode ? "FAST" : "SINGLE");

    if (!t->annotMgr) return;
    bool ok = true;
    const auto& list = annotsForPage(t, page, &ok);

    // Khoa ban: luong nen dang nap trang (annotsForPage). Doi no xong roi chay lai; KHONG bo cuoc
    // (truoc day 10 lan x 40 ms ~2 s roi bo => tren tep nhieu annot, bam net vua ve khong chon duoc).
    if (!ok) {
        qDebug().noquote() << "[pick] lock ban, doi luong nen nap xong trang" << page;
        t->annotWaiters[page] = [this, t, page, pt] { if (t->currentPage == page) onAnnotPick(t, page, pt); };
        t->annotMgr->setUserBusy(true);   // quet Comments nhuong khoa cho luong nen
        return;
    }
    t->pickRetryAttempt = 0;   // reset khi ok=true

    m_selPage = -1; m_selIdx = -1;
    for (int i = list.size() - 1; i >= 0; --i) {
        if (list[i].type == QLatin1String("Widget")) continue;
        QRectF hitRect = list[i].rect.normalized().adjusted(-3, -3, 3, 3);
        if (i >= list.size() - 12)
            qDebug().noquote() << "[pick]   ung vien" << i << list[i].type
                               << "o=" << hitRect << "trung=" << hitRect.contains(pt);
        if (hitRect.contains(pt)) {
            m_selPage = page; m_selIdx = i;
            qDebug().noquote() << "[markup] picked annot page=" << page << "idx=" << i << "type=" << list[i].type;
            setMarkupSelectionViews(t, page, list[i].rect.normalized(),
                                    list[i].uid, list[i].type, list[i].isOwn);
            m_thumbPanel->selectCommentFor(page, i);
            if (!list[i].text.isEmpty()) {
                showNotePopup(list[i].text, list[i].author);
            }
            return;
        }
    }
    clearMarkupSelectionViews(t);
    m_thumbPanel->selectCommentFor(-1, -1);
    hideNotePopup();
}

void MainWindow::onAnnotContext(DocTab* t, int page, const QPointF& pt, const QPoint& gpos) {
    if (!t->annotMgr) return;

    bool ok = true;
    const auto& list = annotsForPage(t, page, &ok);

    if (!ok) {
        qDebug().noquote() << "[pick] context: lock ban, doi luong nen nap xong trang" << page;
        t->annotWaiters[page] = [this, t, page, pt, gpos] { if (t->currentPage == page) onAnnotContext(t, page, pt, gpos); };
        t->annotMgr->setUserBusy(true);
        return;
    }
    t->ctxRetryAttempt = 0;   // reset khi ok=true

    QElapsedTimer _perfRC;
    _perfRC.start();
    int idx = -1;
    QString ctxType, ctxUid;
    bool ctxOwn = false;
    QRectF ctxRect;
    {
        for (int i = list.size() - 1; i >= 0; --i) {
            if (list[i].type == QLatin1String("Widget")) continue;
            QRectF hitRect = list[i].rect.normalized().adjusted(-3, -3, 3, 3);
            if (hitRect.contains(pt)) { idx = i; break; }
        }
        if (idx < 0) {
            // Chuot phai tren vung trang trong → menu OCR (SPEC_OCR_4 muc 2b)
            clearMarkupSelectionViews(t);
            m_thumbPanel->selectCommentFor(-1, -1);
            QMenu pageMenu(this);
            if (t->textSel.active) {
                QAction* copyAct = pageMenu.addAction("Copy text");
                copyAct->setShortcut(QKeySequence::Copy);
                connect(copyAct, &QAction::triggered, this, [this]{
                    copyTextSelectionToClipboard();
                });
                pageMenu.addSeparator();
            }
            const bool canPage = pageNeedsOcr(t->doc->raw(), page);
            QAction* pageAct = pageMenu.addAction("Recognize text on this page");
            QAction* allAct  = pageMenu.addAction("Recognize text on all pages");
            pageAct->setEnabled(canPage);
            if (!canPage) pageAct->setToolTip("Already recognized");
            QAction* chosen = pageMenu.exec(gpos);
            if (chosen == pageAct) onOcrPageRequested(page);
            else if (chosen == allAct) onOcrAllRequested();
            return;
        }
        ctxType = list[idx].type;
        ctxUid  = list[idx].uid;
        ctxOwn  = list[idx].isOwn;
        ctxRect = list[idx].rect.normalized();
    }
    if (groupActive() && m_selPage == page && !ctxUid.isEmpty() && m_selGroup.contains(ctxUid)) {
        if (probeContinuousVisible()) {
            showToast("Continuous mode is view-only — switch to Single page to edit markups", 2500);
            return;
        }
        groupContextMenu(t, page, gpos);   // chuot phai len thanh vien nhom: thao tac ca nhom
        return;
    }
    m_selPage = page; m_selIdx = idx;
    setMarkupSelectionViews(t, page, ctxRect, ctxUid, ctxType, ctxOwn);
    m_thumbPanel->selectCommentFor(page, idx);
    // CEO 14/12: o Continuous menu chuot phai markup chi con Delete (Edit text/Properties
    // van cho Single page). Vung trong van la menu OCR nhu cu.
    const bool contReadOnly = probeContinuousVisible();
    QMenu menu(this);
    // Muc copy chu la muc DAU TIEN khi dang co vung chon (SPEC_TEXTSEL_ADOBE).
    if (t->textSel.active) {
        QAction* copyAct = menu.addAction("Copy text");
        copyAct->setShortcut(QKeySequence::Copy);
        connect(copyAct, &QAction::triggered, this, [this]{
            copyTextSelectionToClipboard();
        });
        menu.addSeparator();
    }
    const bool canEditText = !contReadOnly && (ctxType == QLatin1String("FreeText") || ctxType == QLatin1String("Note"));
    for (const char* id : {"markup.edittext", "markup.properties", "markup.delete"}) {
        auto* a = findChild<QAction*>(QStringLiteral("cmd.") + QString::fromLatin1(id));
        if (!a || (qstrcmp(id, "markup.edittext") == 0 && !canEditText)) continue;
        if (contReadOnly && qstrcmp(id, "markup.properties") == 0) continue;
        a->setEnabled(true);
        menu.addAction(a);
    }
    menu.addSeparator();
    // Chen 2 muc OCR vao menu chuot phai san co (SPEC_OCR_4 muc 2b)
    const bool canPage = pageNeedsOcr(t->doc->raw(), page);
    QAction* ocrPageAct = menu.addAction("Recognize text on this page");
    QAction* ocrAllAct  = menu.addAction("Recognize text on all pages");
    ocrPageAct->setEnabled(canPage);
    if (!canPage) ocrPageAct->setToolTip("Already recognized");
    qDebug().noquote() << "[perf] rightclick handled ms=" << _perfRC.elapsed();
    QAction* chosen  = menu.exec(gpos);
    if (chosen == ocrPageAct) {
        onOcrPageRequested(page);
    } else if (chosen == ocrAllAct) {
        onOcrAllRequested();
    }
}

void MainWindow::showAnnotProperties(int page, int idx) {
    auto* t = currentTab();
    if (!t || !t->annotMgr || probeContinuousVisible()) return;
    bool ok = false;
    const auto& list = annotsForPage(t, page, &ok);
    if (!ok || idx < 0 || idx >= list.size()) return;
    const QString ctxUid = list[idx].uid;
    const QString ctxType = list[idx].type;
    {
        int realIdxProp = idx;
        if (!ctxUid.isEmpty()) {
            int rp = t->annotMgr->findAnnotIndexByUid(page, ctxUid);
            if (rp >= 0) realIdxProp = rp;
        }
        QDialog dlg(this);
        dlg.setWindowTitle("Markup properties");
        auto* form = new QFormLayout(&dlg);
        QString realType; QColor realColor = m_annotStyle.strokeColor; float realWidth = m_annotStyle.strokeWidth; float realFont = 11.0f;
        bool curHasFill = false; int curFillAlpha = 255;
        t->annotMgr->getAnnotEditState(page, realIdxProp, realType, realColor, realWidth, realFont, &curHasFill, &curFillAlpha);
        QColor curColor = realColor;
        const char* btnFg = m_darkMode ? darkHC().fg : lightHC().fg;
        auto* colorBtn = new QPushButton("Choose…");
        colorBtn->setStyleSheet(QString("background:%1;color:%2;").arg(curColor.name()).arg(btnFg));
        connect(colorBtn, &QPushButton::clicked, &dlg, [&]{
            QColor c = QColorDialog::getColor(curColor, &dlg, "Markup color");
            if (c.isValid()) { curColor = c; colorBtn->setStyleSheet(QString("background:%1;color:%2;").arg(c.name()).arg(btnFg)); }
        });
        form->addRow("Color", colorBtn);
        const bool isText = (ctxType == QLatin1String("FreeText"));
        QSpinBox* widthSpin = nullptr;
        QCheckBox* fillChk = nullptr;
        QSpinBox* fontSpin = nullptr;
        QSpinBox* fillOpacitySpin = nullptr;
        if (isText) {
            fontSpin = new QSpinBox; fontSpin->setRange(6, 96);
            fontSpin->setValue(qRound(realFont));
            form->addRow("Font size (pt)", fontSpin);
        } else {
            widthSpin = new QSpinBox; widthSpin->setRange(1, 24);
            widthSpin->setValue(qMax(1, qRound(realWidth)));
            fillChk = new QCheckBox;
            fillChk->setChecked(curHasFill);
            form->addRow("Width (px)", widthSpin);
            form->addRow("Fill", fillChk);
            fillOpacitySpin = new QSpinBox;
            fillOpacitySpin->setRange(0, 100);
            fillOpacitySpin->setSuffix("%");
            fillOpacitySpin->setValue(qBound(0, qRound(curFillAlpha * 100.0 / 255.0), 100));
            form->addRow("Fill opacity", fillOpacitySpin);
        }
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        form->addRow(bb);
        connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        if (dlg.exec() != QDialog::Accepted) return;
        if (isText) {
            if (t->annotMgr->rebuildTextNote(page, realIdxProp, curColor,
                                               static_cast<float>(fontSpin->value()))) {
                {
                    MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::RestyleAnnot; ue.page = page;
                    ue.uid = ctxUid;
                    ue.oldColor = realColor; ue.newColor = curColor;
                    ue.oldFontSize = realFont; ue.newFontSize = static_cast<float>(fontSpin->value());
                    ue.isFreeText = true;
                    if (!ctxUid.isEmpty()) pushUndo(t, ue);
                }
                t->dirty = true; updateTabDirty(t);
                invalidateAnnotPage(t, page);
                t->pagesNeedGenerate.insert(page);
                refreshAnnotVisuals(t, page);
                if (baseIsVector(t, page)) {
                    if (t->renderer) t->renderer->invalidatePage(page);
                    if (t->view) t->view->update();
                } else {
                    if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
                    if (t->view) t->view->invalidateTiles();
                    if (t->view) t->view->invalidateSharp();
                }
                m_selPage = -1; m_selIdx = -1;
                clearMarkupSelectionViews(t);
                refreshCommentsForPage(t, page);
            } else {
                showToast(
                    "This annotation comes from other software — changing colour or font size would lose its formatting, so it was skipped", 5000);
            }
        } else {
            if (t->annotMgr->setAnnotStyle(page, realIdxProp, curColor,
                                             static_cast<float>(widthSpin->value()),
                                             fillChk->isChecked(),
                                             qBound(0, qRound(fillOpacitySpin->value() * 255.0 / 100.0), 255))) {
                {
                    MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::RestyleAnnot; ue.page = page;
                    ue.uid = ctxUid;
                    ue.oldColor = realColor; ue.newColor = curColor;
                    ue.oldWidth = realWidth; ue.newWidth = static_cast<float>(widthSpin->value());
                    ue.oldFill = curHasFill; ue.newFill = fillChk->isChecked();
                    ue.oldFillAlpha = curFillAlpha; ue.newFillAlpha = qBound(0, qRound(fillOpacitySpin->value() * 255.0 / 100.0), 255);
                    ue.isFreeText = false;
                    if (!ctxUid.isEmpty()) pushUndo(t, ue);
                }
                t->dirty = true; updateTabDirty(t);
                invalidateAnnotPage(t, page);
                t->pagesNeedGenerate.insert(page);
                refreshAnnotVisuals(t, page);
                forceRasterPage(t, page);
                if (canFastPath(t, page)) {
                    if (t->view) t->view->update();
                } else if (baseIsVector(t, page)) {
                    if (t->renderer) t->renderer->invalidatePage(page);
                    if (t->view) t->view->update();
                } else {
                    if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
                    if (t->view) t->view->invalidateTiles();
                    if (t->view) t->view->invalidateSharp();
                }
                refreshCommentsForPage(t, page);
            }
        }
    }
}

void MainWindow::onAnnotMove(DocTab* t, int page, double dx, double dy) {
    if (groupActive() && m_selPage == page && !m_inGroupOp) { moveSelectedGroup(t, page, dx, dy); return; }
    QElapsedTimer _totalT; _totalT.start();
    QElapsedTimer _stepT; _stepT.start();
    qDebug().noquote() << "[markup] move BAT DAU page=" << page
                       << "selIdx=" << m_selIdx << "dx=" << dx << "dy=" << dy;
    if (m_selPage != page || m_selIdx < 0 || !t->annotMgr) {
        qDebug().noquote() << "[markup] move BO QUA: khong co annot dang chon";
        qDebug().noquote() << "[perf] MOVE handler total ms=" << _totalT.elapsed();
        return;
    }
    QString moveType, moveUid;
    {
        _stepT.restart();
        const auto& annots = annotsForPage(t, page);
        qDebug().noquote() << "[perf] MOVE step annotsForPage ms=" << _stepT.elapsed();
        if (m_selIdx < 0 || m_selIdx >= annots.size()) {
            qDebug().noquote() << "[markup] move BO QUA: khong co annot dang chon";
            qDebug().noquote() << "[perf] MOVE handler total ms=" << _totalT.elapsed();
            return;
        }
        _stepT.restart();
        moveType = annots[m_selIdx].type;
        moveUid  = annots[m_selIdx].uid;
        qDebug().noquote() << "[perf] MOVE step readTypeUid ms=" << _stepT.elapsed();
    }
    int realMoveIdx = m_selIdx;
    if (!moveUid.isEmpty()) {
        _stepT.restart();
        int r = t->annotMgr->findAnnotIndexByUid(page, moveUid);
        qDebug().noquote() << "[perf] MOVE step findAnnotIndexByUid ms=" << _stepT.elapsed();
        if (r >= 0) realMoveIdx = r;
    }
    _stepT.restart();
    bool isForeign = !t->annotMgr->isOwnAnnot(page, realMoveIdx);
    qDebug().noquote() << "[perf] MOVE step isOwnAnnot ms=" << _stepT.elapsed();
    bool isPageObjNote = (moveType == "FreeText" || moveType == "Note");
    qDebug().noquote() << "[markup] move isForeign=" << isForeign
                       << "type=" << moveType << "uid=" << moveUid;

    double dxU = dx, dyU = dy;
    {
        _stepT.restart();
        // DE 21/12 muc 2: luong UI KHONG cho s_pdfiumMutex (TimedPdfiumLock chan toi 469+ ms tren trang nang).
        // Khong giu duoc ngay ⇒ hen lai 10 ms roi goi lai chinh ham nay. Delta dich chuyen la phep cong
        // (giao hoan), nen tre vai ms khong doi ket qua; doi chon annot thi kiem tra lai o dau ham.
        TryPdfiumLock lock(__FILE__, __LINE__, page);
        if (!lock.held()) {
            qDebug().noquote() << "[markup] move hen lai: s_pdfiumMutex dang ban page=" << page;
            QTimer::singleShot(10, this, [this, t, serial = t->serial, page, dx, dy] {
                if (tabAlive(t, serial)) onAnnotMove(t, page, dx, dy);
            });
            return;
        }
        qDebug().noquote() << "[perf] MOVE step pdfiumMutex lock ms=" << _stepT.elapsed();
        _stepT.restart();
        FPDF_PAGE mp = PageCache::acquire(t->doc->raw(), page);
        qDebug().noquote() << "[perf] MOVE step acquireSharedPage ms=" << _stepT.elapsed();
        if (mp) {
            PageCache::PageBorrow _b(t->doc->raw(), page);   // R1: cap doi acquire()
            _stepT.restart();
            switch (FPDFPage_GetRotation(mp)) {
                case 1: dxU = -dy; dyU = dx;  break;
                case 2: dxU = -dx; dyU = -dy; break;
                case 3: dxU =  dy; dyU = -dx; break;
                default: break;
            }
            qDebug().noquote() << "[perf] MOVE step GetRotation+switch ms=" << _stepT.elapsed();
        }
    }
    MarkupUndoEntry moveUndo;   // 🔴 P1 (0921): chỉ đẩy vào stack SAU khi moveAnnot trả true
    {
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::MoveAnnot; ue.page = page;
        ue.uid = moveUid;
        // 🔴 VIỆC 3-A5 (0921): BỎ ensureExternalUid. Trước đây với annot NGOÀI (uid rỗng)
        // nó ghi /TRXUID vào annot đối tác TRƯỚC khi moveAnnot kịp từ chối ⇒ lời hứa
        // "không chạm gì" chỉ đúng ở tầng moveAnnot. Nay annot ngoài bị từ chối di chuyển
        // (A2) nên không có gì để hoàn tác; không ghi /TRXUID vào annot ngoài nữa.
        ue.dxU = dxU; ue.dyU = dyU;
        moveUndo = ue;
        if (ue.uid.isEmpty())
            qDebug() << "[undo] move KHONG ghi duoc: annot khong co uid page=" << page;
    }
    qDebug().noquote() << "[perf] MOVE pre-phase ms=" << _totalT.elapsed();
    bool ok = t->annotMgr->moveAnnot(page, realMoveIdx, dxU, dyU);
    if (!ok) {
        qDebug().noquote() << "[markup] move THAT BAI (moveAnnot tra false)";
        showToast("This annotation comes from other software — it can't be moved without damaging it", 4000);
        qDebug().noquote() << "[perf] MOVE handler total ms=" << _totalT.elapsed();
        return;                     // KHÔNG đẩy undo khi moveAnnot thất bại
    }
    if (!moveUndo.uid.isEmpty()) {
        _stepT.restart();
        pushUndo(t, moveUndo);
        qDebug().noquote() << "[perf] MOVE step pushUndo ms=" << _stepT.elapsed();
    }
    t->annotPageCache.remove(page);
    t->visualsCache.remove(page);
    t->visualsRev.remove(page);
    if (baseIsVector(t, page) && t->vecLayers.contains(page) && t->annotMgr && t->doc) {
        rebuildNoteTilesNonBlocking(t, t->serial, page, 0);
    }
    if (t->view) t->view->invalidateTileTextures();
    refreshAnnotVisuals(t, page);
    int newIdx = moveUid.isEmpty() ? -1 : t->annotMgr->findAnnotIndexByAnyUid(page, moveUid);
    if (newIdx >= 0 && !m_inGroupOp) {
        const auto& nl = annotsForPage(t, page);
        if (newIdx < nl.size())
            setMarkupSelectionViews(t, page, nl[newIdx].rect.normalized(),
                                    nl[newIdx].uid, nl[newIdx].type, nl[newIdx].isOwn);
    }
    if (t->view) t->view->update();
    if (isPageObjNote) {
        qDebug().noquote() << "[perf] note icon -> rebuild vector layer page=" << page;
        buildVectorLayer(t, page, true);
    }
    qDebug().noquote() << "[perf] MOVE handler total ms=" << _totalT.elapsed();
}

// ── Insert Image (SPEC_INSERT_IMAGE_2026-08-30) ───────────────────────────────
void MainWindow::onInsertImage() {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen() || !t->annotMgr || !t->annotLayer) {
        showToast("Open a PDF first, then insert an image", 4000);
        return;
    }
    if (!t->view) { showToast("There is no view to insert into", 4000); return; }

    const QString path = QFileDialog::getOpenFileName(
        this, "Insert image into PDF", dialogStartDir(), "Images (*.png *.jpg *.jpeg *.bmp)");
    rememberDialogDir(path);
    if (path.isEmpty()) return;
    QImage img(path);
    if (img.isNull()) { showToast("Couldn't read that image", 4000); return; }
    if (img.width() < 4 || img.height() < 4) { showToast("That image is too small", 4000); return; }

// Vi tri giua vung dang xem cua trang hien tai (point hien thi, Y-down).
        const int page = t->currentPage;
        QPointF center;
        QSizeF pageSizePt;
        double viewWpt = 0.0, viewHpt = 0.0;
        if (m_fastMode && m_continuousView) {
            int pg = -1;
            if (!m_continuousView->probeViewportCenter(&pg, &center)) {
                showToast("Couldn't work out where to insert", 4000);
                return;
            }
            pageSizePt = m_continuousView->pageSizePt(pg);
            viewWpt = double(m_continuousView->viewport()->width()) / m_continuousView->zoom();
            viewHpt = double(m_continuousView->viewport()->height()) / m_continuousView->zoom();
        } else {
            center = t->view->widgetToPdf(t->view->rect().center());
            pageSizePt = t->view->pageSizePt();
            viewWpt = double(t->view->width()) / t->view->zoom();
            viewHpt = double(t->view->height()) / t->view->zoom();
        }

    // Kich thuoc ban dau: vua khung nhin, toi da 1/3 chieu rong trang, giu ty le anh.
    double w = qMin(viewWpt * 0.5, pageSizePt.width() / 3.0);
    double h = w * double(img.height()) / double(qMax(1, img.width()));
    if (h > viewHpt * 0.5) { h = viewHpt * 0.5; w = h * double(img.width()) / double(qMax(1, img.height())); }
    if (w <= 1.0 || h <= 1.0) { showToast("The view is too small to insert an image", 4000); return; }

    QRectF rectDisp(center.x() - w / 2.0, center.y() - h / 2.0, w, h);
    const QString uid = t->annotLayer->insertStampImage(page, img, rectDisp);
    if (uid.isEmpty()) {
        showToast("Couldn't insert the image: " + t->annotMgr->userError(), 4000);
        return;
    }
    qDebug().noquote() << "[imgstamp] inserted page=" << page << "uid=" << uid
                       << "rect=" << rectDisp;
    {
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::AddShape; ue.page = page; ue.uid = uid;
        ue.snap = t->annotMgr->lastCreatedSnapshot();
        pushUndo(t, ue);
    }
    t->dirty = true;
    updateTabDirty(t);
    invalidateAnnotPage(t, page);
    refreshAnnotVisuals(t, page);
    refreshCommentsForPage(t, page);
    // Trang khong chay duong overlay nhanh (co annot ngoai) thi phai render lai
    // raster de Stamp hien (AP da sinh san trong insertStampImage).
    if (canFastPath(t, page)) {
        if (t->view) t->view->update();
    } else {
        forceRasterPage(t, page);
        if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
        if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
    }
    // Chon ngay Stamp moi (co tay nam goc de keo/co gian).
    const int newIdx = t->annotMgr->findAnnotIndexByAnyUid(page, uid);
    if (newIdx >= 0) {
        const auto& nl = annotsForPage(t, page);
        if (newIdx < nl.size()) {
            m_selPage = page; m_selIdx = newIdx;
            setMarkupSelectionViews(t, page, nl[newIdx].rect.normalized(), nl[newIdx].uid, nl[newIdx].type, nl[newIdx].isOwn);
            m_thumbPanel->selectCommentFor(page, newIdx);
        }
    }
    showToast("Image inserted — drag to move, drag a corner to resize (Shift: free)", 4000);
}

void MainWindow::onAnnotResize(DocTab* t, int page, QRectF newRectDisp) {
    if (!t || !t->annotMgr) return;
    if (m_selPage != page || m_selIdx < 0) {
        qDebug().noquote() << "[imgstamp] resize BO QUA: khong co annot dang chon";
        return;
    }
    const auto& list = annotsForPage(t, page);
    if (m_selIdx >= list.size()) return;
    const QString uid = list[m_selIdx].uid;
    const QRectF oldRectDisp = list[m_selIdx].rect.normalized();
    if (oldRectDisp == newRectDisp) return;   // khong doi — bo qua
    int realIdx = m_selIdx;
    if (!uid.isEmpty()) {
        const int r = t->annotMgr->findAnnotIndexByUid(page, uid);
        if (r >= 0) realIdx = r;
    }
    if (!t->annotMgr->setAnnotRectDisplay(page, realIdx, newRectDisp)) {
        showToast("Couldn't resize", 4000);
        qDebug().noquote() << "[imgstamp] resize THAT BAI page=" << page << "rect=" << newRectDisp;
        return;
    }
    {
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::ResizeStamp; ue.page = page; ue.uid = uid;
        ue.rectOld = oldRectDisp; ue.rectNew = newRectDisp;
        pushUndo(t, ue);
    }
    qDebug().noquote() << "[imgstamp] resized page=" << page << "old=" << oldRectDisp
                       << "new=" << newRectDisp;
    t->dirty = true;
    updateTabDirty(t);
    invalidateAnnotPage(t, page);
    // Day lai khung chon theo rect moi (uid khong doi sau co gian).
    const int newIdx = uid.isEmpty() ? -1 : t->annotMgr->findAnnotIndexByAnyUid(page, uid);
    if (newIdx >= 0) {
        const auto& nl = annotsForPage(t, page);
        if (newIdx < nl.size())
            setMarkupSelectionViews(t, page, nl[newIdx].rect.normalized(), nl[newIdx].uid, nl[newIdx].type, nl[newIdx].isOwn);
    }
    refreshAnnotVisuals(t, page);     // overlap cache het han (bumpPageRevision ben trong)
    refreshCommentsForPage(t, page);
    if (canFastPath(t, page)) {
        if (t->view) t->view->update();
    } else {
        forceRasterPage(t, page);
        if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
        if (t->view) { t->view->invalidateTiles(); t->view->invalidateSharp(); }
    }
}

QMenu* MainWindow::selftestBuildCommentRowMenu(int row) {
    return m_thumbPanel ? m_thumbPanel->buildCommentRowMenu(row) : nullptr;
}

QWidget* MainWindow::selftestCommentsList() const {
    return m_thumbPanel ? m_thumbPanel->findChild<QWidget*>(QStringLiteral("commentsList")) : nullptr;
}

QPointF MainWindow::selftestCmtCenterInViewport(int page, int idx) const {
    auto* t = const_cast<MainWindow*>(this)->currentTab();
    if (!t || !t->doc) return QPointF(1e9, 1e9);
    bool ok = false;
    const auto& list = const_cast<MainWindow*>(this)->annotsForPage(t, page, &ok);
    if (!ok || idx < 0 || idx >= list.size()) return QPointF(1e9, 1e9);
    if (m_fastMode && m_continuousView)
        return m_continuousView->probeRectCenterInViewport(page, list[idx].rect);
    // Single: PdfGpuView chi co 1 trang hien thi; tam khung doi ra toa do viewport.
    if (!t->view || page != t->currentPage) return QPointF(1e9, 1e9);
    // Toa do widget cua PdfGpuView (trung voi selftestViewport()->rect()).
    return t->view->pdfToWidget(list[idx].rect.normalized().center());
}

QWidget* MainWindow::selftestViewport() {
    if (m_fastMode && m_continuousView) return m_continuousView->viewport();
    auto* t = currentTab();
    return (t && t->view) ? static_cast<QWidget*>(t->view) : nullptr;   // PdfGpuView tu ve: khong co viewport()
}
int MainWindow::selftestToolId() const {
    if (m_fastMode && m_continuousView) return int(m_continuousView->tool());
    auto* t = const_cast<MainWindow*>(this)->currentTab();
    return (t && t->view) ? int(t->view->tool()) : -1;
}
int MainWindow::selftestSidebarToolId() const {
    return m_thumbPanel ? m_thumbPanel->activeTool() : -1;
}
// Continuous: ContinuousView chi nhan net khi trang co noi dung (probeHasPageContent). Single: luon san sang.
bool MainWindow::selftestPageReady(int page) const {
    if (m_fastMode && m_continuousView) return m_continuousView->probeHasPageContent(page);
    return true;
}
// Zoom that (doc tu view dang hien, khong doc o zoom combo/yeu cau).
double MainWindow::selftestZoomPct() const {
    if (m_fastMode && m_continuousView) return m_continuousView->zoom() * 100.0;
    auto* t = const_cast<MainWindow*>(this)->currentTab();
    return (t && t->view) ? t->view->zoom() * 100.0 : -1.0;
}
// Trang nao nhan diem chuot (viewport) — chan doan: -1 neu khong trung trang.
int MainWindow::selftestPageAt(const QPoint& p) const {
    if (!(m_fastMode && m_continuousView)) return 0;
    int page = -1; QPointF d;
    return m_continuousView->contentEditPosition(p, &page, &d) ? page : -1;
}
void MainWindow::selftestSetTool(int sidebarId) {
    if (m_selectTextAct) m_selectTextAct->setChecked(sidebarId == 10);
    pushToolToViews(static_cast<PdfGpuView::ViewTool>(sidebarId), sidebarId);
}

int MainWindow::selftestAnnotCount(int page) {
    auto* t = currentTab();
    if (!t || !t->annotMgr) return -1;
    bool ok = false;
    const auto& list = annotsForPage(t, page, &ok);
    return ok ? static_cast<int>(list.size()) : -1;
}

quint64 MainWindow::selftestPaintSerial() {
    auto* t = currentTab();
    return (t && t->view) ? t->view->paintSerial() : 0;
}

int MainWindow::selftestPendingOverlay() {
    auto* t = currentTab();
    return (t && t->view) ? t->view->pendingMarkupCount() : -1;
}

bool MainWindow::selftestAddComment(int page, QPointF pdfPoint) {
    auto* t = currentTab();
    if (!t || !t->annotLayer) return false;
    // DE 26/12 10h: cuon view toi trang truoc khi dat ghi chu (neu khong, ghi chu o trang khong hien thi).
    if (m_continuousView) m_continuousView->scrollToPage(page, "selftest-comment");
    queueMarkup(t, page, AnnotTool::TextComment, pdfPoint, pdfPoint, {});
    return true;
}

bool MainWindow::selftestAddRect(int page, QPointF a, QPointF b) {
    auto* t = currentTab();
    if (!t || !t->annotLayer) return false;
    // DE 27/12 (do muc 8): cuon toi trang truoc, giong nguoi dung dang o trang do.
    if (m_continuousView) m_continuousView->scrollToPage(page, "selftest-rect");
    queueMarkup(t, page, AnnotTool::Rectangle, a, b, {});
    return true;
}

QString MainWindow::selftestAnnotUid(int page, int idx) {
    auto* t = currentTab();
    if (!t || !t->annotMgr) return {};
    bool ok = false;
    const auto& list = annotsForPage(t, page, &ok);
    return (ok && idx >= 0 && idx < list.size()) ? list[idx].uid : QString();
}

QString MainWindow::selftestAnnotType(int page, int idx) {
    auto* t = currentTab();
    if (!t || !t->annotMgr) return {};
    bool ok = false;
    const auto& list = annotsForPage(t, page, &ok);
    return (ok && idx >= 0 && idx < list.size()) ? list[idx].type : QString();
}

bool MainWindow::selftestPick(int page, QPointF pdfPoint) {
    auto* t = currentTab();
    if (!t) return false;
    onAnnotPick(t, page, pdfPoint);
    return true;
}

void MainWindow::deleteSelectedAnnot(int page, int index) {
    QElapsedTimer diagT; diagT.start();   // TR-DIAG: do tung buoc xoa (log [perf] DELETE)
    auto* t = currentTab();
    if (!t || !t->annotMgr || index < 0) return;
    // Bản sao (không tham chiếu): cache trang có thể bị thay trong lúc xoá (signal/invalidate).
    const QList<AnnotInfo> list = annotsForPage(t, page);
    if (index >= list.size()) return;
    QList<AnnotInfo> patchedPage = list;   // danh sách còn lại sau khi bỏ đúng 1 dòng
    patchedPage.removeAt(index);
    const QString annotType = list[index].type;
    const QString annotUid  = list[index].uid;
    int realIdx = index;
    if (!annotUid.isEmpty()) {
        int r = t->annotMgr->findAnnotIndexByUid(page, annotUid);
        if (r >= 0) realIdx = r;
    }
    bool isOwn = !annotUid.isEmpty();
    if (!isOwn) isOwn = t->annotMgr->isOwnAnnot(page, realIdx);
    bool isNoteOrFT = (annotType == QLatin1String("Note") || annotType == QLatin1String("FreeText"));

    if (isOwn && isNoteOrFT) {
        // DeleteNote — capture all data before deletion, then undoable
        QColor noteColor = list[index].color;
        float noteFontSize = 11.0f;
        if (annotUid.isEmpty()) {
            QString esType; QColor esColor; float esW, esFs;
            if (t->annotMgr->getAnnotEditState(page, realIdx, esType, esColor, esW, esFs) && esFs > 0)
                noteFontSize = esFs;
        }
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::DeleteNote; ue.page = page; ue.uid = annotUid;
        ue.noteRect = list[index].rect;
        ue.noteText = list[index].text;
        ue.noteAuthor = list[index].author;
        ue.noteColor = noteColor;
        ue.noteFontSize = noteFontSize;
        ue.noteWithBackground = (annotType == QLatin1String("FreeText"));
        ue.noteIsPopup = (annotType == QLatin1String("Note"));
        if (!t->annotMgr->removeAnnot(page, realIdx)) return;
        if (!annotUid.isEmpty()) pushUndo(t, ue);
        else showToast("Deleted — this can't be undone", 4000);
        buildVectorLayer(t, page, true);
        qDebug().noquote() << "[perf] note icon -> rebuild vector layer page=" << page;
    } else if (isOwn) {
        // DeleteShape (existing behavior for shapes)
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::DeleteShape; ue.page = page; ue.uid = annotUid;
        ue.snap = t->annotMgr->snapshotAnnot(page, realIdx);
        const bool canUndoThis = ue.snap.valid && !ue.uid.isEmpty();
        if (!t->annotMgr->removeAnnot(page, realIdx)) return;
        if (canUndoThis) pushUndo(t, ue);
        else showToast("Deleted — this can't be undone", 4000);
    } else {
        // 🔴 VIỆC 3-A3 (0921): annot NGOÀI — owner chốt "backup rồi xoá". Sao lưu NGUYÊN
        // VẸN xuống sidecar trước; Ctrl+Z sẽ trích đúng object đó dựng lại byte-bằng.
        // Không sao lưu được thì TỪ CHỐI xoá (không được xoá thứ không thể hoàn tác).
        const QString side = t->annotMgr->backupAnnotForDelete(page, realIdx);
        if (side.isEmpty()) {
            showToast("Couldn't back up the annotation, so the deletion was skipped", 5000);
            return;
        }
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::DeleteForeign;
        ue.page = page; ue.uid = annotUid; ue.trashPath = side; ue.trashIndex = realIdx;
        if (!t->annotMgr->removeAnnot(page, realIdx)) {
            t->annotMgr->discardAnnotBackup(side);
            return;
        }
        pushUndo(t, ue);
        showToast("Deleted an annotation from other software — Ctrl+Z to undo", 4000);
        // 🔴 LÁT C 0902: annot NGOAI khong co uid → khong co delta xoa → nen cu
        // trong cache la ma SOI. Huy nen ep nap lai ca trang cho duong nay (hiem).
        t->visualsCache.remove(page);
        t->visualsRev.remove(page);
        t->visualsHasForeign.remove(page);
    }
    invalidateAnnotPage(t, page);
    // TR-FIX xoa cham: danh sach chu thich trang con lai = danh sach cu BO DUNG 1 dong vua xoa.
    // Dat lai vao cache thay vi de trong: lan doc ke tiep (sidebar/selftest) khong phai nap lai ca
    // trang qua loadPage (bi khoa PDFium/render chan 100–900 ms).
    t->annotPageCache[page] = patchedPage;
    qDebug().noquote() << "[perf] DELETE invalidateAnnotPage ms=" << diagT.elapsed();
    t->dirty = true; updateTabDirty(t);
    if (t->view) t->view->clearSelectedAnnot();
    // O2 (14/12): Continuous giu khung chon rieng; xoa markup o Continuous phai bo ca khung do.
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
    m_selPage = -1; m_selIdx = -1;
    refreshAnnotVisuals(t, page);
    t->pagesNeedGenerate.insert(page);
    forceRasterPage(t, page);
    bool isPageObjectAnnot = (annotType == QLatin1String("FreeText") ||
                              annotType == QLatin1String("Note"));
    if (canFastPath(t, page) && !isPageObjectAnnot) {
        if (t->view) t->view->update();
    } else if (baseIsVector(t, page)) {
        if (t->renderer) t->renderer->invalidatePage(page);
        if (t->view) t->view->update();
    } else {
        if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
        if (t->view) t->view->invalidateTiles();
        if (t->view) t->view->invalidateSharp();
    }
    // CEO 14/12: Continuous ve lai trang tu anh rieng cua ContinuousView — bo anh cu de thay ngay.
    if (m_continuousView && t == currentTab()) m_continuousView->invalidatePage(page);
    qDebug().noquote() << "[perf] DELETE total ms=" << diagT.elapsed() << "page=" << page;
    // TR-FIX: sidebar chi go dung dong da xoa (patchedPage), khong nap lai ca trang.
    if (t->annotCacheValid) applyCommentsForPage(t, page, patchedPage);
    else if (t == currentTab() && m_thumbPanel && m_thumbPanel->isCommentsTabVisible()) onCommentsRequested();
}

void MainWindow::editSelectedAnnot(int page, int index) {
    auto* t = currentTab();
    if (!t || !t->annotMgr || index < 0) return;
    const auto& list = annotsForPage(t, page);
    if (index >= list.size()) return;
    const QString annotText = list[index].text;
    const QString annotType = list[index].type;
    const QString annotUid  = list[index].uid;
    int realIdx = index;
    if (!annotUid.isEmpty()) {
        int r = t->annotMgr->findAnnotIndexByUid(page, annotUid);
        if (r >= 0) realIdx = r;
    }
    // 0927 BƯỚC 1 đề 2: FreeText dùng hộp NHIỀU DÒNG (Enter = xuống
    // dòng) → bỏ cờ singleLine. Chỉ đổi 2 cờ duy nhất để ghép an toàn.
    // 🔴 0927 LƯỢT 6 / VIỆC 2: truyền theme ĐANG CHẠY của app (không
    // hard-code) ⇒ hộp "Edit text…" sáng khi app sáng, tối khi bật Dark Mode.
    NoteInputDialog dlg(annotText, this, /*singleLine=*/false, m_darkMode);
    dlg.setWindowTitle("Edit text");
    if (dlg.exec() != QDialog::Accepted) return;
    QString newText = dlg.text();
    QString oldText = annotText;
    if (!t->annotMgr->retextNote(page, realIdx, newText)) {
        // 🔴 0927 LƯỢT 6: FreeText NGOÀI giờ SỬA ĐƯỢC (SPEC 0927 BƯỚC 2), nên
        // nhánh này gần như chỉ còn chạy cho chú thích KHÔNG phải FreeText
        // (Text/note popup) — in lý do THẬT từ guardWrite thay vì đoán.
        const QString why = t->annotMgr->userError();
        showToast(
            why.isEmpty()
                ? QStringLiteral("Couldn't edit this annotation — skipped")
                : QStringLiteral("Couldn't edit: %1").arg(why), 6000);
        return;
    }
    {
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::RetextAnnot; ue.page = page;
        ue.uid = annotUid;
        ue.oldText = oldText;
        ue.newText = newText;
        if (!ue.uid.isEmpty()) pushUndo(t, ue);
    }
    invalidateAnnotPage(t, page);
    t->dirty = true; updateTabDirty(t);
    if (t->view) t->view->clearSelectedAnnot();
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
    m_selPage = -1; m_selIdx = -1;
    refreshAnnotVisuals(t, page);
    t->pagesNeedGenerate.insert(page);
    // editSelectedAnnot is always FreeText path → keep slow (page objects)
                if (baseIsVector(t, page)) {
                    if (t->renderer) t->renderer->invalidatePage(page);
                    if (t->view) t->view->update();
                } else {
                    if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
                    if (t->view) t->view->invalidateTiles();
                    if (t->view) t->view->invalidateSharp();
                }
                m_selPage = -1; m_selIdx = -1;
                clearMarkupSelectionViews(t);
                refreshCommentsForPage(t, page);
}

// 0927 LUOT 6 (VIEC 1) --ftngoai-edit-probe: chay DUNG editSelectedAnnot()
// (ham cua muc "Edit text…" tren menu chuot phai) nhung tu dong dien text vao
// hop nhap nhieu dong va bam OK. VY TRONG: mot QTimer::singleShot chay TRUOC
// khi goi editSelectedAnnot() no; den luc NoteInputDialog::exec() mo len, timer
// da san sang va tim thay hop bang cach so cac cua so con dang MO (khong dua
// vao activeModalWidget() — do tren Windows trong exec() long no co the NULL,
// chinh la nguyen do --textdlg-probe bi treo 27/09). Sau khi accept(),
// editSelectedAnnot() chay tiep binh thuong: retextNote + invalidate + undo.
// 0927 LUOT 6 (VIEC 2): bat/tat Dark Mode qua CHINH QAction tren toolbar
// (m_darkAct) bang trigger() — dung nhu nguoi dung bam nut. Khong goi thang
// applyTheme() de bo qua buoc check()/sync cua QAction va de harness do duong
// that cua nguoi dung, dung nhu --sidebar-edit-probe goi QPushButton::click().
bool MainWindow::probeSetDarkMode(bool dark) {
    if (!m_darkAct) return false;
    if (m_darkAct->isChecked() != dark) m_darkAct->trigger();
    flushThemeSteps();   // probe can ket qua day du ngay khi tra ve
    // QAction::trigger() tren QAction co checked la toggle nen da doi; dam bao
    // trang thai cuoi dung (phong trong hoi trigger bi bo qua).
    if (m_darkAct->isChecked() != dark) {
        m_darkAct->setChecked(dark);
        applyTheme(dark);
    }
    return m_darkMode == dark;
}

QString MainWindow::probeEditAnnotViaGui(int page, int indexInList, const QString& text,
                                         QString* errOut) {
    auto fail = [errOut](const QString& m) {
        if (errOut) *errOut = m;
        return m;
    };
    auto* t = currentTab();
    if (!t || !t->annotMgr) return fail(QStringLiteral("khong mo duoc tab"));
    const auto& list = annotsForPage(t, page);
    if (indexInList < 0 || indexInList >= list.size())
        return fail(QStringLiteral("chi so %1 ngoai danh sach (%2)")
                        .arg(indexInList).arg(list.size()));
    const QString kind = list[indexInList].type;
    if (kind != QLatin1String("FreeText") && kind != QLatin1String("Note"))
        return fail(QStringLiteral("khong phai chu thich chu (loai=%1)").arg(kind));

    bool filled = false, accepted = false, sawDialog = false;
    // 🔴 0927 LUOT 6 (theo y reviewer): dem so vong poll. Truoc day, neu
    // tim thay hop nhung khong tim duoc QDialogButtonBox (hoac OK bi khoa), thi
    // `filled=true` nen poll tro ve ngay — TRONG KHI dlg.exec() van chay vo
    // hanh ⇒ treo vo han. Gio co tran: het 150 vong (80 ms x 150 = 12 s) thi
    // tu dong dong hop bang reject() de exec() thoat va probe bao loi.
    int polls = 0;
    QTimer poll;
    poll.setInterval(80);
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        if (++polls > 150) {
            // Đặng đóng để đóng: activeModalWidget() đã dừ uổng
            // NULL (chính lý do --textdlg-probe treo 27/09) ⇒ quét cợ cợ sổ
            // đã mữ, ép kiểu QDialog rồi mối gọi reject() để exec() thoát.
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) d->reject();
            for (QWidget* w : QApplication::topLevelWidgets())
                if (auto* d = qobject_cast<QDialog*>(w))
                    if (d->isWindow() && d->isVisible() && d->findChild<QPlainTextEdit*>()
                        && d->windowTitle().contains(QStringLiteral("text"), Qt::CaseInsensitive)) {
                        d->reject(); break;
                    }
            poll.stop();
            return;
        }
        QWidget* dlgNow = nullptr;
        for (QWidget* w : QApplication::topLevelWidgets()) {
            if (!w->isWindow() || !w->isVisible()) continue;
            if (!w->findChild<QPlainTextEdit*>()) continue;
            if (!w->windowTitle().contains(QStringLiteral("text"), Qt::CaseInsensitive)) continue;
            dlgNow = w; break;
        }
        if (!dlgNow) return;
        sawDialog = true;
        if (filled) return;
        // Dien text QUA QPlainTextEdit::setPlainText: day la duong duy nhat
        // NoteInputDialog::text() doc (khong phai QLineEdit cua author) — nen
        // gia tri vao day CHINH LA gia tri ma retextNote() se nhan.
        if (auto* ed = dlgNow->findChild<QPlainTextEdit*>()) {
            ed->setPlainText(text);
            filled = true;
            // Bam OK bang chinh QPushButton cua QDialogButtonBox.
            if (auto* bb = dlgNow->findChild<QDialogButtonBox*>())
                if (auto* ok = bb->button(QDialogButtonBox::Ok))
                    if (ok->isEnabled()) { ok->click(); accepted = true; }
        }
    });
    poll.start();
    editSelectedAnnot(page, indexInList);   // <- ĐÚNG đường GUI
    poll.stop();
    if (!sawDialog) return fail(QStringLiteral("hop nhap khong mo"));
    if (!filled)   return fail(QStringLiteral("khong tim thay o nhieu dong trong hop"));
    if (!accepted) return fail(QStringLiteral("nut OK khong bam duoc"));
    return QString();
}

void MainWindow::onMergeFiles() {
    MergeDialog dlg(m_editor.get(), this);
    dlg.exec();
    if (dlg.openRequested() && !dlg.mergedPath().isEmpty()) openFile(dlg.mergedPath());
}

void MainWindow::onSignPdf() {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) {
        QMessageBox::information(this, "Sign PDF", "Please open a PDF file first.");
        return;
    }

    // Chu ky ky len TEP TREN DIA: chinh sua chua luu se khong nam trong tep da ky => luu truoc.
    if (t->dirty) {
        QMessageBox box(QMessageBox::Question, "Sign PDF",
            "You have unsaved changes. The signature is applied to the saved file, so your changes "
            "need to be saved first.", QMessageBox::NoButton, this);
        QPushButton* saveBtn = box.addButton("Save and continue", QMessageBox::AcceptRole);
        box.addButton("Cancel", QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() != saveBtn) return;
        onSaveFile();
        t = currentTab();
        if (!t || t->dirty || !t->doc->isOpen()) return;   // luu that bai / bi huy
    }

    SignDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted) return;
    SignParams sp = dlg.params();

    if (!dlg.visibleSignature()) { performSign(t, sp); return; }

    // Chon vung chu ky chi lam duoc o che do Quality (PdfGpuView) => doi mode that su, khong chi bo tick nut.
    if (m_fastMode) setViewMode(false);

    showToast("Drag a rectangle where the signature should appear…");
    QObject::disconnect(m_sigPickConn);
    m_sigPickConn = connect(t->view, &PdfGpuView::signatureRectPicked, this,
        [this, t, sp](int page, QRectF rectPt) {
            QObject::disconnect(m_sigPickConn);
            statusBar()->clearMessage();
            t->annotMgr->createSignatureDraft(page, rectPt, QStringLiteral("[ Signature ]\nMove to position,\nthen Finalize"));
            m_pendSp = sp;
            m_pendPage = page;
            m_pendActive = true;
            if (m_finalizeSigAct) m_finalizeSigAct->setVisible(true);
            if (m_cancelSigAct)   m_cancelSigAct->setVisible(true);
            showToast("Move the signature to position, then click 'Finalize Signature'");
            refreshAnnotVisuals(t, page);
            t->pagesNeedGenerate.insert(page);
            forceRasterPage(t, page);
            if (t->renderer) { t->renderer->invalidatePage(page); if (!m_fastMode) t->renderer->requestPage(page, t->zoom); }
            if (t->view) t->view->invalidateTiles();
        });
    t->view->beginSignaturePick();
}

void MainWindow::performSign(DocTab* t, SignParams sp) {
    const bool rc7Probe = qEnvironmentVariableIsSet("TORREADER_HEADLESS")
        && qEnvironmentVariableIsSet("RC7_SIGN_OUTPUT");
    QString outPath = rc7Probe ? qEnvironmentVariable("RC7_SIGN_OUTPUT") : QFileDialog::getSaveFileName(
        this, "Save Signed PDF As",
        (t->originalPath.isEmpty() ? QFileInfo(t->doc->filePath()).absolutePath()
                                   : QFileInfo(t->originalPath).absolutePath())
            + "/" + QFileInfo(t->originalPath.isEmpty() ? t->doc->filePath() : t->originalPath).completeBaseName()
            + "_signed.pdf",
        "PDF Files (*.pdf)");
    if (outPath.isEmpty()) return;
    if (!outPath.endsWith(".pdf", Qt::CaseInsensitive)) outPath += ".pdf";

    QString srcPath = t->doc->filePath();
    auto* progress = new QProgressDialog(QStringLiteral("Signing…"), QString(), 0, 0, this);
    progress->setWindowTitle(QStringLiteral("Signing…"));
    progress->setWindowModality(Qt::WindowModal);
    progress->setCancelButton(nullptr);
    progress->setMinimumDuration(0);
    progress->show();

    auto* watcher = new QFutureWatcher<QPair<bool,QString>>(this);
    connect(watcher, &QFutureWatcher<QPair<bool,QString>>::finished, this,
            [this, watcher, outPath, progress, rc7Probe]() {
        progress->close();
        progress->deleteLater();
        auto result = watcher->result();
        bool ok = result.first;
        QString err = result.second;
        watcher->deleteLater();

        if (rc7Probe) {
            setProperty("rc7SignOk", ok);
            setProperty("rc7SignError", err);
            setProperty("rc7SignDone", true);
            return;
        }

        if (ok) {
            auto reply = QMessageBox::question(this, "Signing Successful",
                "Document signed successfully.\nOpen the signed file?",
                QMessageBox::Yes | QMessageBox::No);
            if (reply == QMessageBox::Yes)
                openFile(outPath);
        } else {
            QMessageBox::warning(this, "Signing Failed", err);
        }
    });
    watcher->setFuture(QtConcurrent::run([srcPath, outPath, sp]() -> QPair<bool,QString> {
        QString errorMsg;
        bool ok = PdfSigner::signDocument(srcPath, outPath, sp, errorMsg);
        return {ok, errorMsg};
    }));
}

void MainWindow::onFinalizeSignature() {
    auto* t = currentTab();
    if (!t || !m_pendActive) return;
    int idx = -1;
    QRectF rect = t->annotMgr->findSignatureDraftRect(m_pendPage, &idx);
    if (idx < 0) { QMessageBox::warning(this, "Sign", "Signature draft not found."); return; }
    t->annotMgr->removeAnnot(m_pendPage, idx);
    t->pagesNeedGenerate.insert(m_pendPage);
    refreshAnnotVisuals(t, m_pendPage);
    SignParams sp = m_pendSp;
    sp.pageIndex = m_pendPage;
    sp.rectPt = rect;
    m_pendActive = false; m_pendPage = -1;
    if (m_finalizeSigAct) m_finalizeSigAct->setVisible(false);
    if (m_cancelSigAct)   m_cancelSigAct->setVisible(false);
    statusBar()->clearMessage();
    if (t->renderer) { t->renderer->invalidatePage(t->currentPage); if (!m_fastMode) t->renderer->requestPage(t->currentPage, t->zoom); }
    if (t->view) t->view->invalidateTiles();
    performSign(t, sp);
}

bool MainWindow::probeRc7Finalize(const QString& certificate, const QString& password) {
    auto* tab = currentTab();
    if (!tab || !tab->doc || !tab->annotMgr || tab->doc->pageCount() <= 0) return false;
    m_pendSp = SignParams();
    m_pendSp.pfxPath = certificate;
    m_pendSp.password = password;
    m_pendSp.reason = QStringLiteral("RC7 signing acceptance");
    m_pendPage = 0;
    tab->annotMgr->createSignatureDraft(0, QRectF(30, 30, 180, 60), QStringLiteral("Signature"));
    m_pendActive = true;
    if (m_finalizeSigAct) { m_finalizeSigAct->setEnabled(true); m_finalizeSigAct->trigger(); }
    else onFinalizeSignature();
    return true;
}

void MainWindow::onCancelSignature() {
    auto* t = currentTab();
    if (t && m_pendActive) {
        int idx = -1;
        t->annotMgr->findSignatureDraftRect(m_pendPage, &idx);
        if (idx >= 0) {
            t->annotMgr->removeAnnot(m_pendPage, idx);
            t->pagesNeedGenerate.insert(m_pendPage);
        }
        refreshAnnotVisuals(t, m_pendPage);
        if (t->renderer) { t->renderer->invalidatePage(m_pendPage); if (!m_fastMode) t->renderer->requestPage(t->currentPage, t->zoom); }
        if (t->view) t->view->invalidateTiles();
    }
    m_pendActive = false; m_pendPage = -1;
    if (m_finalizeSigAct) m_finalizeSigAct->setVisible(false);
    if (m_cancelSigAct)   m_cancelSigAct->setVisible(false);
    statusBar()->clearMessage();
}

// Split the open PDF into single-page files named:
//   "<base> - <bookmark title> - <NNN>.pdf"  (or "<base> - <NNN>.pdf" if no bookmark)
// into a "<base> - pages" subfolder next to the source.
void MainWindow::onExtractAll() {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) {
        QMessageBox::information(this, "Extract All", "Please open a PDF first.");
        return;
    }

    const QString srcPath = t->doc->filePath();
    QFileInfo fi(srcPath);
    const int total = t->doc->pageCount();
    if (total <= 0) return;

    // Sanitize: strip illegal filename chars, collapse spaces, cap length.
    auto sanitize = [](QString s) -> QString {
        s.replace(QRegularExpression("[\\\\/:*?\"<>|\\r\\n\\t]"), " ");
        s = s.simplified();
        if (s.size() > 80) s = s.left(80).trimmed();
        return s;
    };

    // DE 22/12 (muc 2): luong UI KHONG cho s_pdfiumMutex. Duyet cay muc luc (TimedPdfiumLock tung nut),
    // dat ten file va tao thu muc chay HOAN TOAN o luong nen; UI chi dat con tro cho va nhan ket qua.
    FPDF_DOCUMENT doc = t->doc->raw();
    const QString base = sanitize(fi.completeBaseName());
    const QString outDir = fi.absolutePath() + "/" + base + " - pages";
    QApplication::setOverrideCursor(Qt::WaitCursor);
    PdfEditor* editor = m_editor.get();
    trdoc::Task task(doc, "extractAll/bookmarks");   // token: doc khong dong khi task nen con chay
    auto* watcher = new QFutureWatcher<int>(this);
    connect(watcher, &QFutureWatcher<int>::finished, this,
            [this, watcher, outDir]() {
        watcher->deleteLater();
        QApplication::restoreOverrideCursor();
        int n = watcher->result();
        if (n >= 0) {
            QMessageBox::information(this, "Extract All",
                QString("Extracted %1 pages to:\n%2")
                    .arg(n).arg(QDir::toNativeSeparators(outDir)));
            QDesktopServices::openUrl(QUrl::fromLocalFile(outDir));
        } else {
            QMessageBox::warning(this, "Extract All", m_editor->lastError());
        }
    });
    watcher->setFuture(QtConcurrent::run([editor, srcPath, doc, total, base, outDir,
                                          task = std::move(task)]() -> int {
        auto sanitize = [](QString s) -> QString {
        s.replace(QRegularExpression("[\\\\/:*?\"<>|\\r\\n\\t]"), " ");
            s = s.simplified();
            if (s.size() > 80) s = s.left(80).trimmed();
            return s;
        };
        // Map page index -> tieu de muc luc dau tien tro toi trang do (PDFium outline walk).
        QHash<int, QString> pageTitle;
        // T14/T17 (GOP 18/12): moi lenh FPDF_* duyet cay muc luc giu s_pdfiumMutex (QMutex KHONG de quy).
        std::function<void(FPDF_BOOKMARK)> walk = [&](FPDF_BOOKMARK bm) {
            while (bm) {
                FPDF_BOOKMARK child = nullptr;
                FPDF_BOOKMARK next = nullptr;
                {
                    TimedPdfiumLock lock(__FILE__, __LINE__);
                    unsigned long len = FPDFBookmark_GetTitle(bm, nullptr, 0);
                    std::vector<char> buf(len + 2, 0);
                    FPDFBookmark_GetTitle(bm, buf.data(), len);
                    QString title = QString::fromUtf16(
                        reinterpret_cast<const char16_t*>(buf.data())).trimmed();
                    FPDF_DEST dest = FPDFBookmark_GetDest(doc, bm);
                    if (!dest) {
                        FPDF_ACTION a = FPDFBookmark_GetAction(bm);
                        if (a && FPDFAction_GetType(a) == PDFACTION_GOTO)
                            dest = FPDFAction_GetDest(doc, a);
                    }
                    int page = dest ? FPDFDest_GetDestPageIndex(doc, dest) : -1;
                    if (page >= 0 && !title.isEmpty() && !pageTitle.contains(page))
                        pageTitle.insert(page, title);
                    child = FPDFBookmark_GetFirstChild(doc, bm);
                    next = FPDFBookmark_GetNextSibling(doc, bm);
                }
                if (child) walk(child);
                bm = next;
            }
        };
        {
            TimedPdfiumLock lock(__FILE__, __LINE__);
            const FPDF_BOOKMARK first = FPDFBookmark_GetFirstChild(doc, nullptr);
            lock.unlock();
            walk(first);
        }

        const int     width = QString::number(total).size();
        QStringList names;
        for (int i = 0; i < total; ++i) {
            QString num   = QString("%1").arg(i + 1, width, 10, QChar('0'));
            QString title = sanitize(pageTitle.value(i));
            // So thu tu o DAU ten file (zero-pad theo tong so trang: >100 -> 001, >1000 -> 0001).
            names << (title.isEmpty() ? QString("%1 - %2").arg(num, base)
                                      : QString("%1 - %2 - %3").arg(num, base, title));
        }

        QDir().mkpath(outDir);
        return editor->extractAllPages(srcPath, names, outDir);
    }));
}

void MainWindow::onPrintFile() {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;
    PrintDialog::print(t->doc.get(), this);
}

// ── Sidebar sync ─────────────────────────────────────────────────────────────

void MainWindow::syncSidebarToTab(int docIdx, bool forceRebuild, const QList<int>& keepMap) {
    if (docIdx < 0 || docIdx >= m_openDocs.size()) {
        m_thumbPanel->clearThumbnails();
        return;
    }
    auto* t = m_openDocs[docIdx];
    m_thumbPanel->setDocument(t->doc.get(), t->renderer.get(),
                              t->thumbPool.get(), forceRebuild, keepMap);
    m_thumbPanel->setCurrentPage(t->currentPage);
    if (t->annotMgr && t->doc && t->doc->isOpen()) {
        m_thumbPanel->setAnnotMgr(t->annotMgr.get(), t->doc->pageCount());
        if (t->annotCacheValid)
            m_thumbPanel->setComments(t->annotCache);
        else {
            m_thumbPanel->setComments({});
            if (m_thumbPanel->isCommentsTabVisible())
                onCommentsRequested();
        }
    }
}

// ── Tab helpers ───────────────────────────────────────────────────────────────

DocTab* MainWindow::currentTab() const {
    QWidget* w = m_docTabs->currentWidget();
    for (auto* t : m_openDocs)
        if (t->view == w) return t;
    return nullptr;
}

// Vong 18 (Z4 nhan viec Z2, loi 1): bam the Tools khi tai lieu van mo — quay ve
// tab tep gan nhat de currentTab() dung cho moi lenh phia sau (Organize/OCR/Sign/
// Print/Extract... deu do currentTab() quyet). Tra nullptr neu khong co tep mo.
DocTab* MainWindow::ensureFileTabActive() {
    if (m_openDocs.isEmpty() || !m_docTabs) return nullptr;
    if (fixedTabActive())
        m_docTabs->setCurrentWidget(m_openDocs.last()->view);
    return currentTab();
}

// LƯỢT 35 — man chao MOT NGUON DUY NHAT: tab "Welcome" la PdfView (widget thuong,
// ve chu bang CPU). An ContinuousView khi khong con tai lieu nao (ve chu cua no len
// viewport QOpenGLWidget bi vo sau khi GL resource cua cac tab bi huy). KHONG doi
// m_fastMode — mo lai tai lieu thi setViewMode(true) tu khoi phuc layout.
bool MainWindow::fixedTabActive() const {
    // B1 (SPEC_DC): tab Home/Tools la tab CO DINH — khong phai tab tai lieu.
    return m_docTabs && m_homePage && m_docTabs->currentWidget() == m_homePage;
}

// B1 (verifier vong 14): bam tab Home/Tools khi CO tai lieu thi trang co dinh phai
// CHIEM TOAN BO vung doc (truoc day docTabs bi ep ve thanh tab nen noi dung TRANG)
// va panel trai/phai GIU NGUYEN trang thai tai lieu (khong reset thanh man chao).
void MainWindow::applyWelcomeVisibility() {
    // 🔍 Z2-TAMTHOI (go truoc khi chot): do ai dang giu docTabs cao / ai dang ve.
    qDebug().noquote() << "[z2dbg] applyWelcomeVisibility fixed=" << fixedTabActive()
                       << "fast=" << m_fastMode << "docs=" << m_openDocs.size()
                       << "tabH=" << m_docTabs->height() << "tabMax=" << m_docTabs->maximumHeight()
                       << "cvVis=" << (m_continuousView ? m_continuousView->isVisible() : false)
                       << "cvZoom=" << (m_continuousView ? m_continuousView->zoom() : -1.0);
    QTimer::singleShot(120, this, [this] { forceViewRepaint(); });
    const bool fixedActive = fixedTabActive();
    if (m_openDocs.isEmpty() || fixedActive) {
        m_docTabs->setMinimumHeight(0);
        m_docTabs->setMaximumHeight(QWIDGETSIZE_MAX);   // bo setFixedHeight cua fast mode
        if (m_continuousView) m_continuousView->hide();
    } else if (m_fastMode) {
        m_docTabs->setFixedHeight(m_docTabs->tabBar()->sizeHint().height());
        if (m_continuousView) m_continuousView->show();
    }
    qDebug().noquote() << "[z2dbg] applyWelcomeVisibility XONG tabH=" << m_docTabs->height()
                       << "cvVis=" << (m_continuousView ? m_continuousView->isVisible() : false);
}

// DB-01: man chao gon — chua co tai lieu thi an thanh tab, panel trai va thanh cong cu phai
// (toan bo deu vo nghia khi chua co tep). Co tai lieu thi tra lai (panel trai theo ui/navPaneOpen).
void MainWindow::updateWelcomeChrome() {
    const bool empty = m_openDocs.isEmpty();
    // B1 (SPEC_DC): hang tab Home | Tools | [tep] LUON hien — ngay khi khong co tep
    // (nguoi quen Acrobat van phai thay/nhan tab Home, Tools).
    if (m_docTabs && m_docTabs->tabBar()) m_docTabs->tabBar()->setVisible(true);
    // B1 (DC): Home/Tools la trang toan khung — panel trai (Thumbnails) va dock Comments phai
    // chi thuoc ve tab tep; ve tab tep thi tra lai dung trang thai (nut Comment van bat).
    const bool fixedTab = fixedTabActive();
    if (m_thumbPanel)
        m_thumbPanel->setVisible(!empty && !fixedTab && QSettings().value(QStringLiteral("ui/navPaneOpen"), true).toBool());
    if (m_commentsDock) {
        if (fixedTab) {
            if (m_commentsDock->isVisible()) { m_dockHeldByFixedTab = true; m_commentsDock->hide(); }
        } else if (m_dockHeldByFixedTab) {
            m_dockHeldByFixedTab = false;
            setCommentsDockOpen(!empty && m_commentToggleAct && m_commentToggleAct->isChecked());
        }
    }
    if (m_zoomCombo) {
        const QString dash = QStringLiteral("\u2013");
        QSignalBlocker zb(m_zoomCombo);
        if (empty) m_zoomCombo->setCurrentText(dash);
        else if (m_zoomCombo->currentText() == dash) m_zoomCombo->setCurrentText(QStringLiteral("100%"));
    }
    // Thanh cong cu chinh: chua co tai lieu thi chi giu nut dung duoc (Open, Merge, Translate, theme, About...).
    // Nut can tai lieu + nhom trang/zoom/undo bi AN han (khong de nut mo bam duoc ma khong lam gi).
    for (QToolBar* tb : findChildren<QToolBar*>()) {
        if (tb->windowTitle() != QLatin1String("Actions")) continue;
        QSet<QAction*> hideSet(m_needDocActs.begin(), m_needDocActs.end());
        for (QAction* a : {m_prevPageAct, m_nextPageAct, m_undoAct, m_redoAct}) if (a) hideSet.insert(a);
        QAction* pendingSep = nullptr;
        bool prevVisibleItem = false;
        for (QAction* a : tb->actions()) {
            QWidget* w = tb->widgetForAction(a);
            if (a->isSeparator()) {
                a->setVisible(!empty);        // khi co tai lieu: tra lai het
                if (empty) { a->setVisible(false); pendingSep = a; }
                continue;
            }
            if (hideSet.contains(a) || (w && (w == m_pageEdit || w == m_pageTotalLbl)))
                a->setVisible(!empty);
            if (!empty) continue;
            if (a->isVisible()) {
                if (pendingSep && prevVisibleItem) pendingSep->setVisible(true);
                pendingSep = nullptr;
                prevVisibleItem = true;
            }
        }
        if (empty && pendingSep) pendingSep->setVisible(false);
    }
}

QWidget* MainWindow::addWelcomeTab() {
    // B1 (SPEC_PDF_UI_ADOBE_BOSUNG_DC): hang tab dau = Home | Tools | [cac tab tep].
    // "Home" giu NGUYEN man chao Welcome (recent + Open); "Tools" la trang the cong cu.
    // Hai tab nay CO DINH: khong co nut dong, khong bi thieu khi dong het tep.
    if (m_homePage) return m_homePage;
    m_homePage = new WelcomePage(m_docTabs);
    // Open/recent: QueuedConnection vi openFile() co the do hang voi tab Home.
    connect(m_homePage, &WelcomePage::openRequested, this, &MainWindow::onOpenFile, Qt::QueuedConnection);
    connect(m_homePage, &WelcomePage::openPathRequested, this,
            [this](const QString& p) { openFile(p); }, Qt::QueuedConnection);
    const int idx = m_docTabs->addTab(m_homePage, BrandTheme::icon(QStringLiteral("house")), QStringLiteral("Home"));
    m_docTabs->tabBar()->setTabButton(idx, QTabBar::RightSide, nullptr);   // tab co dinh khong co nut dong
    updateWelcomeChrome();
    return m_homePage;
}

// B3 (my thuat vong 42): 15px cuoi viewport GL thuong o trang thai FBO cu sau khi
// layout doi (status bar an, panel mo/dong) — ep ve lai toan bo khung xem.
void MainWindow::forceViewRepaint() {
    if (m_continuousView) { m_continuousView->viewport()->update(); m_continuousView->update(); }
    for (auto* t : m_openDocs)
        if (t->view) { t->view->update(); }
}

// Reload after in-place file modification (delete page, reorder, etc.)
// Reopen a tab's viewer/renderer/thumbnails on `path` (no file swap).
// Shared by edit (working copy) and Save/Save As (original). The thumbnail pool
// keeps its OWN FPDF_LoadDocument handles that LOCK the file on Windows, so it is
// closed before and reopened after — otherwise a later overwrite would fail.
// Rotate View / nap lai tai lieu: shutdownTab() ngat 2 ket noi nay; loadTabFile phai noi lai neu khong Single view khong nhan trang nao nua.
void MainWindow::connectTabScroll(DocTab* tab) {
    tab->scrollConn = connect(
        tab->view, &PdfGpuView::scrolledToPage,
        this, [this, tab](int pageIdx) {
            if (tab == currentTab()) onPageChanged(pageIdx);
        });
}

void MainWindow::connectTabPageReady(DocTab* tab) {
    tab->pageReadyConn = connect(
        tab->renderer.get(), &PdfRenderer::pageReady,
        this, [this, tab, s = tab->serial](int idx, QImage img) {
            // 🔴 0928 LƯỢT 20: pageReadyConn đã disconnect trong shutdownTab NHƯNG
            // event queued trước đó vẫn tới — lưới cuối trước khi dereference
            // tab->currentPage / tab->view bên dưới.
            if (!tabAlive(tab, s) || !tab->view) return;
            if (img.isNull()) return;
            if (idx != tab->currentPage) {
                qDebug() << "[Main] pageReady stale: got" << idx << "but current=" << tab->currentPage;
                return;
            }
            // 🔴 2026-08-31: anh trang DAY DU vua xong — dung luon lam thumbnail,
            // khoi bat PDFium doc lai noi dung trang mot lan nua.
            // DE 26/12 05h35 (B2): KHONG thu anh lon xuong thumbnail nua (nét mảnh, nhạt); thumbnail chi
            // lay tu duong render thang o co nho (onPageReady). Chi giu MOT duong.
            qDebug() << "[Main] pageReady idx=" << idx
                     << "imgSize=" << img.size()
                     << "hasImage=" << tab->view->hasImage();
            tab->view->setPage(idx, img, tab->doc->pageSize(idx));
            finishPageDisplay(tab, idx);
        });
}

void MainWindow::loadTabFile(DocTab* t, const QString& path, bool structureChanged, int insertAt,
                             std::function<void()> done) {
    // O8 (phương án A/B/C): chỉ đường CHÈN (insertAt>=0) mới nạp nền. Tài liệu cũ VẪN mở trong lúc
    // chờ (tab còn hiển thị, không có con trỏ treo); PdfDocument::open (~270 ms PDFium) chạy ở
    // QtConcurrent; khi xong, UI mới shutdown tab + gắn tài liệu đã nạp (adoptFrom).
    // Đường khác giữ nguyên đồng bộ (nhiều chỗ gọi cần trạng thái tab ngay sau khi trả về).
    // TR_O8_SYNC=1 tắt nạp nền để đối chiếu.
    const bool async = insertAt >= 0 && t && t->doc && t->doc->isOpen() && t->doc->viewRotation() == 0
                       && !qEnvironmentVariableIsSet("TR_O8_SYNC");
    if (!async) {
        loadTabFileNow(t, path, structureChanged, insertAt, nullptr, false, std::move(done));
        return;
    }
    const quint64 serial = t->serial;
    QPointer<MainWindow> self(this);
    auto* watcher = new QFutureWatcher<std::shared_ptr<PdfDocument>>(this);
    connect(watcher, &QFutureWatcher<std::shared_ptr<PdfDocument>>::finished, this,
            [self, t, serial, path, structureChanged, insertAt, done, watcher] {
        std::shared_ptr<PdfDocument> fresh = watcher->result();
        watcher->deleteLater();
        if (!self) return;
        if (!self->tabAlive(t, serial)) {          // tab đóng khi đang nạp: bỏ bản nạp
            if (done) done();
            return;
        }
        // fresh == nullptr (mở lỗi) ⇒ đường đồng bộ mở lại và báo lỗi như trước.
        self->loadTabFileNow(t, path, structureChanged, insertAt, fresh, true, done);
    });
    watcher->setFuture(QtConcurrent::run([path] {
        auto d = std::make_shared<PdfDocument>();
        if (!d->open(path)) return std::shared_ptr<PdfDocument>();
        // O8 (DE 00h35, bước nạp sẵn): LoadPage trang 0 (trang quái vật ~500 ms, 111k object) làm
        // NGAY trên luồng nền, để UI sau khi gắn tài liệu chỉ nhận PageCache HIT. Cùng cách với
        // EarlyOpen. TR_O8_NO_PREWARM=1 tắt để lùi.
        if (!qEnvironmentVariableIsSet("TR_O8_NO_PREWARM")) {
            trdoc::Task task(d->raw(), "o8/prewarm0");
            if (!task.cancelled()) {
                QMutexLocker lk(&PdfDocument::pdfiumGlobalMutex());
                TR_HOLDER_TAG();
                FPDF_PAGE pg = PageCache::acquire(d->raw(), 0);
                if (pg) PageCache::release(d->raw(), 0, pg);
            }
        }
        return d;
    }));
}

void MainWindow::loadTabFileNow(DocTab* t, const QString& path, bool structureChanged, int insertAt,
                                std::shared_ptr<PdfDocument> pre, bool deferTail, std::function<void()> done) {
    // O8: số trang trước khi nạp lại (để biết trang nào còn ảnh nhỏ sau khi chèn).
    const bool o8tr = qEnvironmentVariableIsSet("TR_O8_TRACE");
    QElapsedTimer o8t; o8t.start();
    auto o8p = [&](const char* n){ if (o8tr) std::fprintf(stderr, "[o8] %s %lld ms\n", n, (long long)o8t.restart()); };
    const int oldPageCount = (t->doc && t->doc->isOpen()) ? t->doc->pageCount() : 0;
    t->contentWrittenStale = false;   // T1: tep vua nap la nguon su that moi cho t->doc
    t->annotPendingAfterSave = false; // T1b: cờ "chờ ghi chú thích sau saved" thuộc tài liệu CŨ
    // 0927 LƯỢT 8: đường "LƯU RỒI NẠP LẠI" dùng CHUNG `shutdownTab()` — trước đây nó
    // tự chế thứ tự riêng và SAI theo đúng kiểu đã gặp: `t->doc->close()` (PageCache
    // forgetDocument + FPDF_CloseDocument + UnmapViewOfFile) chạy TRƯỚC
    // `renderer->setDocument()` (cancel + chờ + đóng 12 doc pool) ⇒ 12 doc pool còn
    // sống trên buffer đã unmap, và task render có thể đang giữ FPDF_PAGE của chúng.
    // Cũng thiếu luôn `closeHeavyPriv` + chờ quét annot.
    o8p("pre0");
    shutdownTab(t, "naiLai");
    o8p("pre1a-shutdown");   // O8 trace: tách shutdownTab khỏi doc->close (chỉ đo, không đổi hành vi)
    if (t->view && t->renderer) { connectTabScroll(t); connectTabPageReady(t); }
    t->annotMgr->resetScan();   // stopScan() là then chốt MỘT CHIỀU — phải mở lại cho tài liệu mới
    // Doc sap dong/mo lai: cache link theo trang cu phai xoa (SPEC_PDF_LINKS).
    PdfLinks::clearCache();
    // O8: đóng tài liệu cũ ở nền để bỏ ~120 ms FPDF_CloseDocument khỏi UI (mặc định BẬT sau khi
    // trang 0 được nạp nền; H: ui_khoa 149 ms bật / 161–167 ms tắt, 2 lần mỗi bên).
    // TR_O8_SYNC_CLOSE=1 quay lại đường đóng đồng bộ cũ.
    if (!qEnvironmentVariableIsSet("TR_O8_SYNC_CLOSE")) {
        // O8 (DE 00h35, bước 3): việc đóng nền GIỮ khoá PDFium ~119 ms — để nó chạy đúng lúc UI
        // cần khoá nhất là chặn UI. Hoãn tới pageReady đầu tiên của tài liệu mới (trang hiện đã
        // vẽ), có chốt dự phòng 1,5 s. TR_O8_CLOSE_NOW=1 đóng ngay như trước.
        if (auto retired = t->doc->detachForAsyncClose()) {
            if (qEnvironmentVariableIsSet("TR_O8_CLOSE_NOW")) {
                QtConcurrent::run([retired] {});
            } else {
                auto fired = std::make_shared<bool>(false);
                auto kick = [retired, fired, o8tr] {
                    if (*fired) return;
                    *fired = true;
                    if (o8tr) std::fprintf(stderr, "[o8gap] kickClose=%lld\n", (long long)QDateTime::currentMSecsSinceEpoch());
                    QtConcurrent::run([retired] {});
                };
                connect(t->renderer.get(), &PdfRenderer::pageReady, this,
                        [kick](int, QImage) { QTimer::singleShot(0, kick); },
                        Qt::SingleShotConnection);
                QTimer::singleShot(1500, this, kick);
            }
        }
    } else {
        t->doc->close();
    }
    t->renderer->setTileCache(nullptr);

    o8p("pre1b-close");
    // O8: bản đã nạp nền (pre) ⇒ nhận nguyên vẹn, không parse lại trên UI.
    if (!(pre && t->doc->adoptFrom(*pre)))
        t->doc->open(path);
    // TR-TH1: a reload of the SAME document (Ctrl+S, undo of a content edit,
    // "reload from disk") must NOT re-base the stable page ids. Resetting to
    // identity here made PageReorder undo entries meaningless: Ctrl+Z after a
    // save computed an identity permutation and silently did nothing. Only a
    // fresh/empty tab or a changed page count falls back to identity. After a
    // real reorder commitPageOrder() sets the new stable order explicitly.
    const int loadedPages = t->doc->pageCount();
    if (!PageOrderUtil::isPermutation(t->pageOrder, loadedPages))
        t->pageOrder = PageOrderUtil::identity(loadedPages);
    // doc moi (con tro FPDF_DOCUMENT moi) => PageCache phai biet doc dang xem, neu khong renderer coi la tab nen va bo moi luot ve.
    if (t == currentTab()) PageCache::setActiveDoc(t->doc->raw());
    t->annotCacheValid = false;
    t->annotPageCache.clear();
    t->overlayCapablePage.clear();
    t->visualsCache.clear();
    t->visualsUnreadable.clear();   // 33g: danh dau unreadable/retry/heavyDue la cua tai lieu CU
    t->visualsRetry.clear();
    t->visualsHeavyDue.clear();
    t->visualsRev.clear();
    t->visualsHasForeign.clear();
    t->pagesNeedGenerate.clear();
    t->vecLayers.clear();   // KHO CHUNG: moi tai lieu = kho rong
    t->vecBuilding.clear();
    t->forceRasterPages.clear();   // dieu kien "bat buoc raster" la cua tai lieu CU
    t->torvecDirty.clear();        // co "trang da sua" cung la cua tai lieu CU
    t->heavyRegionPages.clear();   // LÁT C: che do region cung thuoc tai lieu CU
    t->heavyRegionCancel.reset();
    t->heavyRegionBuilding = false;
    t->heavyRegionPage = -1;
    t->heavyRegionScale = 0.0;
    t->heavyRegionPx = QRect();
    // Lop bu cua tai lieu CU vo nghia voi doc moi — reset de du lieu sau khong dung nham.
    t->fgnLayer.reset();
    t->fgnBuilding.clear();
    t->fgnRegionBuilding = false;
    o8p("pre2");
    t->renderer->setDocument(t->doc.get());
    t->annotMgr->setDocument(t->doc->raw(), path);
    if (t->annotLayer) {
        t->annotLayer->setDocument(t->doc->raw());
        t->annotLayer->setAnnotationManager(t->annotMgr.get());
    }

    // DE 21/12 (muc 1): tep vua mo ⇒ nap am trang dang xem + ke (chay nen, tien trinh rieng).
    warmPyramidAtOpen(t);

    // 0927 M2: cache .torcache phai co TRUOC pool thumbnail (pool muon CHUNG doi
    // tuong cua tab) va truoc khi doi hash sang tai lieu moi.
    {
        uint64_t hash = TileCacheFile::hashFile(path);
        uint64_t sz   = static_cast<uint64_t>(QFileInfo(path).size());
        // Luu hash de 4 cho build .torvec dung lai (SPEC_PERF_HEAVYPAGE buoc B).
        t->pdfHash = hash;
        t->pdfPath = path;
        // 0927 M3: cache CU (hash cua tai lieu CU) chi "chet nhe" trong bo dem —
        // `make_shared` moi ghi de `t->tileCache` nen file .torcache cu KHONG BAO
        // GIO duoc xoa, chi con lai tren dia cho tới lan khoi dong sau. Phai nha +
        // xoa TRUOC khi acquire moi (duong dan moi doi vi hash doi).
        if (t->tileCache) {
            const auto rel = TileCacheRegistry::release(t->tileCache, "taiLai");
            if (rel.kept)
                qDebug().noquote() << QString("[torcache] GIU ok=1 %1 ly do=taiLai (giu file)").arg(rel.path);
            else if (rel.removed)
                qDebug().noquote() << QString("[torcache] XOA ok=1 %1 ly do=taiLai loi=").arg(rel.path);
            else
                qDebug().noquote() << QString("[torcache] XOA ok=0 %1 ly do=taiLai loi=%2")
                                         .arg(rel.path)
                                         .arg(rel.stillUsed > 0
                                              ? QStringLiteral("conTab=%1").arg(rel.stillUsed)
                                              : (rel.error.isEmpty() ? QStringLiteral("khongCoTrongRegistry")
                                                                    : rel.error));
        }
        t->tileCache = TileCacheRegistry::acquire(path, hash, sz, t->doc->pageCount());
        if (t->tileCache->isOpen())
            t->renderer->setTileCache(t->tileCache);
    }

    // 0927 M2: tra `t->tileCache` cho pool de ca hai ghi cung MOT doi tuong
    // (truoc day pool tu mo them 1 doi tuong rieng tren cung duong dan .torcache).
    // O8: thumbnail pool (~50 ms) — khi nạp nền thì chạy ở lượt sự kiện kế tiếp (deferTail).
    auto thumbPart = [this, t, path] {
        if (t->thumbPool && !t->thumbPool->open(path, t->doc->raw(), 0, 0, t->doc->pageCount(), t->tileCache))
            t->thumbPool.reset(); // fallback: thumbnail panel uses PdfRenderer
        else {
            pauseThumbnails(t);
        }
    };
    // O8 (DE 23h40, bước 2): thumbnail + sidebar có thể chờ trang đầu vẽ xong (pageReady đầu tiên)
    // thay vì chạy song song bước nạp. MẶC ĐỊNH BẬT từ 17/12 (6 lần H: ui_khoa 81–153 ms, median 125; TR_O8_NO_THUMB_GATE=1 để tắt): đo H không
    // thấy giảm ui_khoa (588/591 vs 676/585/965 ms); chế độ nhanh không gọi requestPage nên bị trễ.
    const bool gateThumb = !deferTail && !done && t->renderer && t->view && !m_fastMode
                           && !qEnvironmentVariableIsSet("TR_O8_NO_THUMB_GATE");
    if (!deferTail && !gateThumb) thumbPart();

    o8p("pre3");
    // 🔴 2026-08-31: AP DUNG chinh che do dang chon khi mo tai lieu.
    // Truoc day setViewMode() CHI duoc goi tu thanh cong cu (dong ~1164). setChecked() luc
    // khoi tao KHONG phat triggered(), nen nut sang "View Fast" ma chua ai bat che do do —
    // mo PDF len van la Single. Day la cho lam nut lech voi thuc te.
    if (m_fastMode)
        setViewMode(true);

    o8p("pre4");
    refreshAnnotVisuals(t, t->currentPage);
    if (!m_fastMode)
        t->renderer->requestPage(t->currentPage, t->zoom);
    // R1: pin lai trang hien tai +-1 sau reload.
    const int pg0 = t->currentPage;
    if (pg0 - 1 >= 0) PageCache::pin(t->doc->raw(), pg0 - 1);
    PageCache::pin(t->doc->raw(), pg0);
    if (pg0 + 1 < t->doc->pageCount()) PageCache::pin(t->doc->raw(), pg0 + 1);

    // Prefetch trang lien ke sau khi mo/mo lai (SPEC_PAGECACHE_CORE muc 4).
    schedulePagePrefetch();

    o8p("pre5");
    // ── Vector overlay: rebuild for current page after reload ──
    {
        int pg = t->currentPage;
        t->vecBuilding.insert(pg);
        auto layer = std::make_shared<VectorLayer>();
        auto* vw = new QFutureWatcher<bool>(this);
        connect(vw, &QFutureWatcher<bool>::finished, this, [this, vw, t, pg, layer, s = t->serial]{
            vw->deleteLater();
            if (!tabAlive(t, s)) return;   // 🔴 L20: chốt TRƯỚC khi dereference
            t->vecBuilding.remove(pg);
            if (t->currentPage != pg) return;
            if (t != currentTab()) return;
            if (vw->result()) {
                setTabVectorLayer(t, layer, pg);
            } else {
                setTabVectorLayer(t, nullptr, pg);
            }
        });
        FPDF_DOCUMENT d = t->doc->raw();
        const QString pdfPath = t->pdfPath;
        const quint64 pdfHash = t->pdfHash;
        const QString docPath = path;
        const bool allowCache = !t->torvecDirty.contains(pg);
        // 0928: vet huy theo lat — trang da bi bo roi trong khi build thi dung viec.
        const quint32 myGen = t->vecGen->load(std::memory_order_acquire);
        auto gen = t->vecGen;   // 🔴 L22: shared_ptr — sống cùng lambda, tab chết không kéo theo
        // 🔴 LƯỢT 22: token lúc SPAWN + RAII move; lambda KHÔNG còn cầm `t`
        // (bản cũ đọc t->vecGen/t->currentPage trên luồng nền — reviewer mục 2:
        // `delete t` nền chạy lúc task còn xếp hàng ⇒ UAF). vecGen qua shared_ptr;
        // `currentPage != pg` BỎ: vecGen đã tăng MỖI LẦN đổi trang (6455) — check
        // đó thừa mà lại là deref `t`; task.close có token + cancelled() che.
        trdoc::Task task(d, "VectorLayer::build/naiLai");
        vw->setFuture(QtConcurrent::run([layer, d, pg, pdfPath, pdfHash, docPath, allowCache,
                                        gen, myGen, task = std::move(task)]{
            // Thu cache .torvec truoc — nap nhanh gap 45 lan so voi dung lai tu PDF.
            // Khoa cache co the chua kip dat (initWatcher chay bat dong bo). Tu bu: hashFile chi
            // doc 128 KB (64 KB dau + 64 KB cuoi) nen re, an toan goi o luong nen.
            const QString keyPath = pdfPath.isEmpty() ? docPath : pdfPath;
            const quint64 keyHash = pdfHash ? pdfHash : (quint64)TileCacheFile::hashFile(keyPath);
            if (allowCache && VectorCache::tryLoad(*layer, keyPath, keyHash, pg)) return true;
            const auto huy = [gen, myGen, &task] {
                return gen->load(std::memory_order_acquire) != myGen
                    || task.cancelled();
            };
            if (!layer->build(d, pg, huy)) return false;
            if (allowCache) VectorCache::trySave(*layer, keyPath, keyHash, pg);
            return true;
        }));
    }
    o8p("pre6");
    // O8: phần sidebar (đồng bộ thumbnail/bookmark) — chạy ngay (đồng bộ) hoặc ở lượt kế tiếp (nạp nền).
    auto sidebarPart = [this, t, oldPageCount, insertAt, structureChanged, done] {
    if (t == currentTab()) {
        // File vừa được mở lại (edit/save) trên cùng con trỏ doc → ép sidebar
        // dựng lại thumbnail + bookmark, nếu không panel giữ nội dung cũ.
        // O8: chèn trang ⇒ giữ ảnh nhỏ trang cũ, chỉ vẽ trang mới (không dựng lại cả sidebar).
        QList<int> keep;
        const int newPageCount = t->doc->pageCount();
        // Test seam (O8 đỏ-thật): TR_O8_DISABLE_KEEPMAP tắt giữ ảnh nhỏ để kiểm chứng ctest đỏ.
        if (insertAt >= 0 && oldPageCount > 0 && newPageCount > oldPageCount
            && !qEnvironmentVariableIsSet("TR_O8_DISABLE_KEEPMAP"))
            keep = thumbKeepMapAfterInsert(oldPageCount, insertAt, newPageCount - oldPageCount);
        syncSidebarToTab(m_openDocs.indexOf(t), /*forceRebuild=*/structureChanged, keep);
        updatePageIndicator();
        if (m_thumbPanel && m_thumbPanel->isCommentsTabVisible())
            onCommentsRequested();
if (m_fastMode && m_continuousView) {
             // GOC1: use user's zoom, not kFullRenderMaxPx
             qDebug() << "[perf] cont reload fast mode zoom=" << t->zoom;
             m_continuousView->setZoom(t->zoom);
              m_continuousView->setDocument(t->doc.get(), t->renderer.get(), &t->visualsCache, &t->vecLayers);
              m_continuousView->setVectorCacheKey(t->pdfPath.isEmpty() ? t->doc->filePath() : t->pdfPath, t->pdfHash);
         }
    }
        if (done) done();
    };
    if (gateThumb) {
        QPointer<MainWindow> self(this);
        const quint64 serial = t->serial;
        auto fired = std::make_shared<bool>(false);
        auto start = [self, t, serial, thumbPart, sidebarPart, fired, o8tr] {
            if (*fired || !self) return;
            *fired = true;
            QTimer::singleShot(0, self, [self, t, serial, thumbPart, sidebarPart, o8tr] {
                if (!self || !self->tabAlive(t, serial)) return;
                QElapsedTimer tt; tt.start();
                thumbPart();
                if (o8tr) std::fprintf(stderr, "[o8] gate-thumb %lld ms\n", (long long)tt.restart());
                sidebarPart();
                if (o8tr) std::fprintf(stderr, "[o8] gate-sidebar %lld ms\n", (long long)tt.elapsed());
            });
        };
        connect(t->renderer.get(), &PdfRenderer::pageReady, this,
                [start](int, QImage) { start(); }, Qt::SingleShotConnection);
        QTimer::singleShot(1500, this, [start] { start(); });
        return;
    }
    if (!deferTail) { sidebarPart(); return; }
    // Nạp nền: thumbnail + sidebar chạy ở lượt sự kiện kế tiếp (mỗi phần UI ≤ ~70 ms).
    QPointer<MainWindow> self(this);
    const quint64 serial = t->serial;
    QTimer::singleShot(0, this, [self, t, serial, thumbPart, sidebarPart, done, o8tr] {
        if (!self) return;
        if (!self->tabAlive(t, serial)) { if (done) done(); return; }
        QElapsedTimer tt; tt.start();
        thumbPart();
        if (o8tr) std::fprintf(stderr, "[o8] thumb %lld ms\n", (long long)tt.restart());
        sidebarPart();
        if (o8tr) std::fprintf(stderr, "[o8] sidebar %lld ms\n", (long long)tt.restart());
    });
}

// Update the tab label + window title to reflect the dirty (unsaved) state.
void MainWindow::updateTabDirty(DocTab* t) {
    if (!t || !t->view) return;
    int idx = m_docTabs->indexOf(t->view);
    if (idx < 0) return;
    QString name  = QFileInfo(t->originalPath).fileName().normalized(QString::NormalizationForm_C);
    QString label = (t->dirty ? "● " : "") + name;   // ● prefix when unsaved
    // TR-AG1 #4: đang sửa trên BẢN SAO ⇒ dấu nhỏ "⧉" (spec §3).
    if (t->isCopy) label += QString::fromUtf8(" \xE2\xA7\x89");
    m_docTabs->setTabText(idx, label);
    m_docTabs->setTabToolTip(idx, t->isCopy
        ? QStringLiteral("Editing a copy — the original file is untouched")
        : t->originalPath);
    if (t == currentTab())
        setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION) + trBuildStamp() + " — " + label);
}

// Apply an edit result (`tmpPath`) as the tab's in-memory WORKING COPY.
// The original file on disk is NOT touched — the user must Save to overwrite it.
// (filePath = the edited input; unused now that we no longer overwrite in place.)
void MainWindow::reloadTab(DocTab* t, const QString& filePath, const QString& tmpPath, int insertAt,
                           std::function<void()> done) {
    Q_UNUSED(filePath);
    if (t->originalPath.isEmpty()) t->originalPath = t->doc->filePath();

    const QString curPath = t->doc->filePath();
    QString oldWorking;
    if (t->dirty) {
        QFileInfo cfi(curPath);
        QFileInfo ofi(t->originalPath);
        QString c = cfi.canonicalFilePath();
        QString o = ofi.canonicalFilePath();
        if (c.isEmpty()) c = cfi.absoluteFilePath();
        if (o.isEmpty()) o = ofi.absoluteFilePath();
        if (c != o)
            oldWorking = curPath;
    }

    QString working = makeTmpPath(t->originalPath);
    QFile::remove(working);
    if (!QFile::rename(tmpPath, working) && QFile::exists(tmpPath)) {
        QFile::copy(tmpPath, working);
        QFile::remove(tmpPath);
    }

    const quint64 serial = t->serial;
    QPointer<MainWindow> self(this);
    loadTabFile(t, working, /*structureChanged=*/true, insertAt, [self, t, serial, oldWorking, working, done] {
        // O8: có thể chạy muộn (nạp nền) ⇒ mọi thứ phải kiểm tab còn sống trước.
        if (!self) return;
        if (!oldWorking.isEmpty() && oldWorking != working)
            removeWorkingCopy(oldWorking);
        if (self->tabAlive(t, serial)) {
            t->dirty = true;
            self->updateTabDirty(t);
            self->showToast("Edited — press Ctrl+S to save (or Save As)", 4000);
        } else {
            QFile::remove(working);   // tab đóng khi đang nạp: bản làm việc mới không còn ai giữ
        }
        if (done) done();
    });
}

// ── TR-TH1: ONE page drag-reorder transaction ────────────────────────────────
//
// `visualPerm` comes from PageThumbListWidget: visualPerm[j] = the CURRENT page
// index that must become new page j. `t->pageOrder[j]` is the stable id (assigned
// when the file was first opened) of the page currently at physical index j.
// Every successful transaction reloads the working copy, so the physical order
// of the loaded file is ALWAYS t->pageOrder. Undo/redo store full stable orders,
// not deltas, so several consecutive drags can be unwound one by one.
void MainWindow::onPagesReordered(QList<int> visualPerm) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    const int n = t->doc->pageCount();
    if (!PageOrderUtil::isPermutation(visualPerm, n)) {
        // The "Contents" tree also emits ThumbnailPanel::pagesReordered, but its
        // list is a partial list of heading pages. The old handler silently
        // rejected it with a size check; keep exactly that behaviour.
        qDebug().noquote() << "[TR-TH1] ignored non-permutation order size="
                           << visualPerm.size() << "pages=" << n;
        return;
    }
    if (PageOrderUtil::isIdentity(visualPerm, n)) return;   // dropped in place
    if (t->pageOrder.size() != n) t->pageOrder = PageOrderUtil::identity(n);
    const QList<int> target = PageOrderUtil::compose(t->pageOrder, visualPerm);
    if (target.isEmpty()) return;
    commitPageOrder(t, target, /*recordUndo=*/true);
}

bool MainWindow::commitPageOrder(DocTab* t, const QList<int>& targetStable,
                                 bool recordUndo,
                                 std::function<void(bool)> onFinished) {
    const auto done = [&onFinished](bool ok) { if (onFinished) onFinished(ok); };
    if (!t || !t->doc || !t->doc->isOpen()) { done(false); return false; }
    if (deferForMarkup(t, [this, t, targetStable, recordUndo, onFinished] {
        commitPageOrder(t, targetStable, recordUndo, onFinished);
    })) return true;
    const int n = t->doc->pageCount();
    if (t->pageReorderBusy) {
        qDebug().noquote() << "[TR-TH1] busy: ignored overlapping page-order transaction";
        // Undo the widget's optimistic item move so view and document agree.
        syncSidebarToTab(m_openDocs.indexOf(t), /*forceRebuild=*/true);
        done(false);
        return false;
    }
    if (t->pageOrder.size() != n) t->pageOrder = PageOrderUtil::identity(n);
    const QList<int> beforeStable = t->pageOrder;
    if (!PageOrderUtil::isPermutation(targetStable, n)
        || !PageOrderUtil::isPermutation(beforeStable, n)) {
        qWarning().noquote() << "[TR-TH1] invalid stable page order, aborted";
        done(false);
        return false;
    }

    // Permutation of CURRENT PHYSICAL page indices for FPDF_MovePages.
    const QList<int> physical = PageOrderUtil::permutationToTarget(beforeStable, targetStable);
    if (!PageOrderUtil::isPermutation(physical, n)) { done(false); return false; }
    if (PageOrderUtil::isIdentity(physical, n)) {
        qDebug().noquote() << "[TR-TH1] target equals current order, nothing to write";
        done(true);
        return true;
    }

    const QString seq   = QString::number(++m_reorderSeq);
    const QString stamp = QString::number(QDateTime::currentMSecsSinceEpoch());
    const QString base  = QFileInfo(t->doc->filePath()).baseName();
    const QString tmp   = QDir::temp().filePath(base + "_trth1_" + stamp + "_" + seq + "_out.tortmp");
    const QString flushTmp = QDir::temp().filePath(base + "_trth1_" + stamp + "_" + seq + "_in.tortmp");
    QString input = t->doc->filePath();

    // Keep unsaved IN-MEMORY annotation edits. FPDF_SaveAsCopy the LIVE document
    // into a fresh temp file first (never truncate the mmap'ed working copy),
    // then reorder that file. Same redirection saveCommit() already uses.
    if (t->annotMgr && t->dirty) {
        for (int pg : t->pagesNeedGenerate)
            t->annotMgr->generateContentForPage(pg);
        t->pagesNeedGenerate.clear();
        t->annotMgr->setDocument(t->doc->raw(), flushTmp);
        if (t->annotMgr->saveDocumentWrite() && QFileInfo(flushTmp).size() > 0) {
            input = flushTmp;
        } else {
            qWarning().noquote() << "[TR-TH1] could not flush in-memory edits:"
                                 << t->annotMgr->userError();
            QFile::remove(flushTmp);
        }
        t->annotMgr->setDocument(t->doc->raw(), t->doc->filePath());
    }

    // Follow the SAME physical page (stable id) instead of the same row: the
    // user must not be thrown onto an unrelated page after a drag.
    const int oldCur   = t->currentPage;
    const int stableId = (oldCur >= 0 && oldCur < n) ? beforeStable.at(oldCur) : -1;
    int newCur = (stableId >= 0) ? targetStable.indexOf(stableId) : -1;
    if (newCur < 0) newCur = qBound(0, oldCur, n - 1);

    const quint64 serial = t->serial;
    t->pageReorderBusy = true;
    PdfEditor* editor = m_editor.get();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto* watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this,
            [this, watcher, t, serial, tmp, input, flushTmp, targetStable,
             beforeStable, newCur, recordUndo, onFinished]() {
        watcher->deleteLater();
        QApplication::restoreOverrideCursor();
        const bool ok = watcher->result();
        QFile::remove(flushTmp);

        // `t` is a raw pointer — NEVER dereference it if the tab was closed
        // while the background job ran (L20 tab-generation guard).
        if (!tabAlive(t, serial)) {
            QFile::remove(tmp);
            if (onFinished) onFinished(false);
            return;
        }
        t->pageReorderBusy = false;

        if (!ok) {
            QFile::remove(tmp);
            syncSidebarToTab(m_openDocs.indexOf(t), /*forceRebuild=*/true);
            QMessageBox::warning(this, "Reorder Error", m_editor->lastError());
            if (onFinished) onFinished(false);
            return;
        }

        // reloadTab() -> loadTabFile() reopens the working copy. Suppress the
        // full-document 300-page thumbnail prefetch for THIS reload only;
        // loadTabFile() still prefetches a small window around the current page.
        struct ScopedSuppress {
            bool* flag;
            explicit ScopedSuppress(bool* f) : flag(f) { *flag = true; }
            ~ScopedSuppress() { *flag = false; }
        } suppress(&m_suppressFullThumbPrefetch);

        t->currentPage = newCur;
        if (t->renderer) t->renderer->setCurrentPage(newCur);
        reloadTab(t, input, tmp);
        t->pageOrder = targetStable;   // physical order of the newly loaded file

        if (t->renderer) t->renderer->setCurrentPage(newCur);
        if (m_thumbPanel) m_thumbPanel->setCurrentPage(newCur);
        updatePageIndicator();
        if (t->view) t->view->update();
        if (recordUndo) {
            MarkupUndoEntry ue;
            ue.kind = MarkupUndoEntry::PageReorder;
            ue.page = -1;
            ue.orderBefore = beforeStable;
            ue.orderAfter  = targetStable;
            pushUndo(t, ue);
        }
        qDebug().noquote() << "[TR-TH1] committed pages=" << targetStable.size()
                           << "current=" << newCur << "undo=" << int(recordUndo);
        if (onFinished) onFinished(true);
    });
    watcher->setFuture(QtConcurrent::run([editor, input, physical, tmp]() -> bool {
        return editor->reorderPages(input, physical, tmp);
    }));
    return true;
}

// ── Open file (async — loads PDF in background, UI stays responsive) ──────────

// 1.6 (C): thumbnail that (khong phai ban nhap) cua trang 0..2 => luu xuong bo dem anh tren dia (luong nen).
// Chi khi: tab hien hanh, thumbnail thuoc DUNG tai lieu cua tab, khong co chinh sua chua luu, tep khong mat khau/ma hoa.
void MainWindow::offerPreview(int page, const QImage& img) {
    if (page < 0 || page >= PreviewCache::kMaxPages || img.isNull()) return;
    DocTab* t = currentTab();
    if (!t || !t->doc || !t->previewStore || t->dirty || !t->previewKey.valid()) return;
    if (t->doc->viewRotation()) return;   // Rotate View: anh xem truoc luu theo tep goc, khong luu ban da xoay
    if (!m_thumbPanel || m_thumbPanel->currentDocument() != t->doc.get()) return;
    if (t->previewStored.contains(page)) return;
    t->previewStored.insert(page);
    const PreviewCache::Key key = t->previewKey;
    (void)QtConcurrent::run([key, page, img] {
        QElapsedTimer st; st.start();
        const bool ok = PreviewCache::store(key, page, img);
        qDebug().noquote() << "[preview] luu cache dia trang=" << page << "ok=" << ok << "ms=" << st.elapsed();
    });
}

void MainWindow::openFile(const QString& path, bool interactiveErrors) {
    if (path.endsWith(QLatin1String(".pdft"), Qt::CaseInsensitive)) {
        auto* dialog = new CrossCheckDialog({}, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
        dialog->openProject(path);
        return;
    }
    if (!g_privateBaseline) {   // lan mo dau: app con rong
        trstartup::Scope timing("open-memory-baseline");
        g_privateBaseline = privateBytesNow();
        // The full address-space/thread scan is only consumed by probeBangKe
        // in --twotab-probe. Keep its empty-app baseline for that diagnostic,
        // without adding a 150+ ms scan to every ordinary first PDF open.
        if (QCoreApplication::arguments().contains(QStringLiteral("--twotab-probe"))) {
            int nt = 0;
            vmBreakdown(g_stacksBaseline, g_dllDataBaseline, nt);
        }
    }
    {
        trstartup::Scope timing("open-recent");
        // Headless validation probes must not mutate the user's Recent list;
        // normal interactive launches keep the existing Recent behavior.
        if (interactiveErrors) WelcomePage::addRecent(path);
    }
    // B1 (SPEC_DC): tab Home/Tools co dinh — khong con xoa tab chao khi mo tep.

    QString name = QFileInfo(path).fileName().normalized(QString::NormalizationForm_C);

    auto* tab     = new DocTab;
    tab->originalPath = path;   // real file on disk; edits keep it untouched until Save
    tab->pristinePath = path;   // TR-AG1 #4: gốc thật sự — đặt tên bản sao từ đây
    // 1.6 (A): app khoi dong kem duong dan ⇒ tai lieu + trang 0 da duoc mo/nap tu truoc khi cua so dung (main.cpp).
    // Nhan lai CHINH handle do (chi dong mot lan, boi DocTab nay) thay vi mo lan nua.
    qDebug().noquote() << "[startup] openFile vao luc t_ms=" << EarlyOpen::sinceProcessStartMs();
    setOpenBusy(true);   // Luna U1: bat ngay dau openFile (truoc khi dung tab/view ~100 ms tren Windows) de chi bao <=100 ms
    EarlyOpen::Taken early;
    if (m_nextOpenPassword.isEmpty()) EarlyOpen::start(path);
    const bool laMoSom = m_nextOpenPassword.isEmpty() && EarlyOpen::take(path, early);
    tab->doc      = laMoSom ? std::move(early.doc) : std::make_unique<PdfDocument>();
    // 🔴 0928 LƯỢT 22 (reviewer mục 4): KHÔNG parent = MainWindow. Ba object này
    // chết trong `delete t` ở closeJob — LUỒNG NỀN. Là con của MainWindow thì
    // ~QObject sẽ gỡ chúng khỏi danh sách children của MainWindow từ luồng nền,
    // đúng lúc luồng UI đang new QFutureWatcher(this) (thêm vào cùng danh sách)
    // ⇒ data race. unique_ptr trong DocTab ĐÃ sở hữu chúng — parent chỉ thừa.
    // An toàn khi delete nền: mọi kết nối 2 chiều của chúng bị ngắt TRÊN UI THREAD
    // ở onTabClose (disconnect nullptr-trước-sau) trước khi closeJob chạy; phần
    // nặng (12 handle pool pdfium) vẫn xuống nền như LƯỢT 16 — không gì chạy
    // QTimer/event trên các object này nên không cần deleteLater.
    trstartup::mark("open-view-begin");
    tab->renderer = std::make_unique<PdfRenderer>(nullptr);
    installPageBytesBuilder(tab->serial, tab->renderer.get());
    tab->annotMgr = std::make_unique<AnnotationManager>(nullptr);
    tab->view     = new PdfGpuView(m_docTabs);
    // LÁT A 09/02: Single view đọc kho chú thích duy nhất của CHÍNH tab này.
    tab->view->setVisualsStore(&tab->visualsCache);
    // LÁT B 09/02: tương tự cho kho lớp vector — view per-tab, gắn &tab->vecLayers
    // một lần lúc tạo, chết cùng tab (PdfGpuView chỉ đọc qua con trỏ này).
    tab->view->setVectorStore(&tab->vecLayers);
    tab->view->setDarkMode(m_darkMode);
    tab->view->setViewMode(PdfGpuView::ViewMode::Single);
    tab->view->beginLoading();
    trstartup::mark("open-view-end");
    // 1.6 (C): anh xem truoc tu cache tren dia (khop duong dan chuan hoa + size + mtime) — hien ngay, truoc khi PDFium parse xong.
    tab->previewKey = PreviewCache::keyFor(path);
    {
        QElapsedTimer pt; pt.start();
        tab->previewImgs = PreviewCache::load(tab->previewKey);
        if (!tab->previewImgs.isEmpty()) {
            tab->previewSource = "disk";
            for (auto it = tab->previewImgs.constBegin(); it != tab->previewImgs.constEnd(); ++it) tab->previewStored.insert(it.key());   // da co tren dia: khong ghi lai
            tab->view->setLoadPreview(tab->previewImgs.contains(0) ? tab->previewImgs.value(0) : tab->previewImgs.constBegin().value());
        }
        qDebug().noquote() << "[preview] tim cache dia:" << (tab->previewImgs.isEmpty() ? "TRUOT" : "TRUNG")
                           << "trang=" << tab->previewImgs.size() << "ms=" << pt.elapsed()
                           << "dir=" << PreviewCache::dir();
    }
    // 1.6 (D): khong co anh cache dia ⇒ hoi thumbnail he thong, CHI neu he thong da co san (INCACHEONLY, tra ve ngay; luong nen).
    if (tab->previewImgs.isEmpty()) {
        QPointer<MainWindow> self(this);
        const quint64 ser = tab->serial;
        DocTab* tp = tab;
        (void)QtConcurrent::run([self, tp, ser, path] {
            QElapsedTimer st; st.start();
            const QImage th = ShellThumb::cachedOnly(path, 400);
            const qint64 ms = st.elapsed();
            if (!self) return;
            QMetaObject::invokeMethod(self.data(), [self, tp, ser, th, ms] {
                if (!self || !self->tabAlive(tp, ser)) return;
                qDebug().noquote() << "[preview] thumbnail he thong:" << (th.isNull() ? "KHONG CO TRONG CACHE" : "CO") << "ms=" << ms
                                   << (qEnvironmentVariableIsEmpty("TORREADER_SHELLTHUMB_FAKE") ? "" : "(GIA LAP tu TORREADER_SHELLTHUMB_FAKE, khong phai shell that)");
                if (th.isNull() || !tp->previewImgs.isEmpty() || !tp->view) return;   // da co anh cache dia hoac anh that: khong de len
                tp->previewSource = "shell";
                tp->previewImgs.insert(0, th);
                tp->view->setLoadPreview(th);
                // tai lieu da mo xong va Fast dang hien ⇒ day sang ContinuousView luon (neu chua co hinh that)
                if (self->m_fastMode && self->m_continuousView && tp == self->currentTab() && tp->doc && tp->doc->isOpen())
                    self->m_continuousView->setCachedPagePreview(0, th);
            }, Qt::QueuedConnection);
        });
    }
    // 1.6 (anh tam, may sach): khong co cache dia ⇒ doi anh tam tu EarlyPreview (ban trich vai luong dau cua trang 0, ~1 s),
    // hien ngay khi co, truoc khi PDFium parse day du. Khong ghi cache dia (chi anh that moi duoc luu).
    if (laMoSom && tab->previewImgs.isEmpty() && early.previewFuture.isValid()) {
        auto* w = new QFutureWatcher<QImage>(this);
        QPointer<MainWindow> self(this);
        const quint64 ser = tab->serial;
        DocTab* tp = tab;
        connect(w, &QFutureWatcher<QImage>::finished, this, [self, tp, ser, w] {
            const QImage im = w->result();
            w->deleteLater();
            if (!self || !self->tabAlive(tp, ser) || im.isNull() || !tp->previewImgs.isEmpty() || !tp->view) return;
            qDebug().noquote() << "[preview] anh tam (ban trich) t_ms=" << EarlyOpen::sinceProcessStartMs() << im.width() << "x" << im.height();
            tp->previewSource = "early";
            tp->previewImgs.insert(0, im);
            tp->view->setLoadPreview(im);
            if (self->m_fastMode && self->m_continuousView && tp == self->currentTab() && tp->doc && tp->doc->isOpen())
                self->m_continuousView->setCachedPagePreview(0, im);
        });
        w->setFuture(early.previewFuture);
    }
    connect(tab->view, &PdfGpuView::textRegionSelected,
            this, &MainWindow::onTextRegionSelected);
    connect(tab->view, &PdfGpuView::textSelectionChanged,
            this, &MainWindow::onTextSelectionChanged);
    connect(tab->view, &PdfGpuView::textSelectionCleared,
            this, &MainWindow::onTextSelectionCleared);
    connect(tab->view, &PdfGpuView::copySelectionRequested,
            this, &MainWindow::onCopySelectionRequested);
    // Link (SPEC_PDF_LINKS): doc link tu PdfDocument cua tab nay.
    tab->view->setLinksDocument(tab->doc.get());
    connect(tab->view, &PdfGpuView::linkHovered,
            this, [this](const QString& txt) {
        showToast(txt, 4000);
    });
    connect(tab->view, &PdfGpuView::linkActivated,
            this, [this, tab](int page, const PdfLink& link) {
        onLinkActivated(tab, page, link);
    });

    m_openDocs.append(tab);
    {
        trstartup::Scope timing("open-switch-tab");
        m_docTabs->addTab(tab->view, name + "…");
        m_docTabs->setCurrentWidget(tab->view);
    }
    showToast("Opening: " + name + "  (large files may take a moment…)");
    // 🔴 LƯỢT 33b (J): đánh dấu trang 0 của tab ĐANG MỞ là khẩn NGAY lúc này (trước
    // khi doc mở xong) để thumbnail/annot-visuals của tab nền VÀ của chính tab mới
    // NHƯỜNG s_pdfiumMutex cho lượt vẽ trang đầu — tránh 3 lượt FPDF_LoadPage trang
    // nặng xếp hàng sau nhau. ContinuousView xoá khi nhận ảnh (ACCEPT); trần 1,5 s
    // (đủ cho trang đầu nhẹ về; trang quái vật quá trần thì nền vẽ bình thường trở
    // lại — KHÔNG được giữ khẩn lâu vì nó chặn annot/thumbnail của bước khác, xem step C/K).
    g_pdfiumUrgentPage().store(0, std::memory_order_release);
    g_pdfiumUrgentPageDeadline().store(QDateTime::currentMSecsSinceEpoch() + 1500,
                                       std::memory_order_release);
    // 🔴 LƯỢT 33f (mục 2): doc chưa mở xong ⇒ token 0 = "tab đang mở" — mọi tab đã
    // load coi là KHÁC doc ⇒ trang hiển thị của chúng nhường (giữ nguyên đường J).
    g_pdfiumUrgentDoc().store(0, std::memory_order_release);

    // ── Connect per-tab signals (before async load, safe — renderer not yet set) ──
    connectTabScroll(tab);

    connect(tab->view, &PdfGpuView::zoomChanged, this, [this, tab](double z) {
        tab->zoom = z;
        if (tab == currentTab())
            onZoomChanged(z);
        // SU KIEN 0902 (thay dong ho polling 1s gay vang app): zoom doi → vung nhin
        // trang nang co the vuot anh region cu. updateHeavyRegion tu guard day du.
        updateHeavyRegion(tab);
    });
    // SU KIEN 0902 — PAN TRONG TRANG khong phat tin hieu nao cua PdfGpuView
    // (wheelEvent chi update(); tilesNeeded bi chan early-return khi nen vector).
    // QEvent::Paint la han noi cua Qt: den DUNG MOT LAN moi dam repaint, SAU khi
    // pan offset da cap nhat — bo dem "vung nhin co the doi" khong poll, khong
    // dong ho. Gia mot so sanh danh dien vung nhin trong updateHeavyRegion.
    tab->view->installEventFilter(this);

    // ── Tile wiring ───────────────────────────────────────────────────────────
    connect(tab->view, &PdfGpuView::tilesNeeded,
            tab->renderer.get(), &PdfRenderer::requestRegion);
    connect(tab->renderer.get(), &PdfRenderer::regionReady,
            tab->view, [tab](int page, double scale, QRect regionPx, QImage img) {
        if (tab->view) tab->view->setRegion(page, scale, regionPx, img);
    });

    // ── Lop annot phan mem khac: dung vung sac net theo zoom ──
    connect(tab->view, &PdfGpuView::tilesNeeded, this,
            [this, tab, s = tab->serial](int page, double scale, QRect regionPx) {
        if (!tabAlive(tab, s) || !tab->doc || !tab->doc->isOpen()) return;
        if (!tab->visualsHasForeign.value(page, false)) return;
        if (!baseIsVector(tab, page)) return;
        if (!(tab->fgnLayer && tab->fgnLayer->pageIndex() == page)) return;
        if (tab->fgnRegionBuilding) return;
        tab->fgnRegionBuilding = true;
        auto fl = tab->fgnLayer;
        FPDF_DOCUMENT d = tab->doc->raw();
        auto* wr = new QFutureWatcher<bool>(this);
        connect(wr, &QFutureWatcher<bool>::finished, this,
                [this, wr, tab, fl, page, scale, regionPx, s = tab->serial]{
            wr->deleteLater();
            if (!tabAlive(tab, s)) return;   // tab da dong — t co the da bi xoa
            tab->fgnRegionBuilding = false;
            if (tab->fgnRegionFuture.isValid()) tab->fgnRegionFuture = QFuture<bool>();
            if (wr->result() && tab->view)
                tab->view->setForeignAnnotRegion(page, scale, regionPx, fl->regionImage());
        });
        // 🔴 LƯỢT 22: token lúc SPAWN + bgSync (slot fgnRegionFuture còn bị lệnh ở
        // 760 — đường Continuous — ghi đè song song với đường này).
        trdoc::Task task(d, "fgnlayer/buildRegion");
        tab->fgnRegionFuture = QtConcurrent::run([fl, d, page, scale, regionPx,
                                                  task = std::move(task)]{
            return fl->buildRegion(d, page, scale, regionPx);
        });
        wr->setFuture(tab->fgnRegionFuture);
        tab->addBgWait(tab->fgnRegionFuture);   // L22/L22b
    });

    // ── Annotation signals ────────────────────────────────────────────────────
    // 🔴🔴 GOC THAT 2026-09-01 — "tao Note/Text xong khong hien gi".
    // `createPopupNote` / `createInlineNote` phat `annotationAdded`, KHONG phat
    // `pageContentChanged`. Ma trong MainWindow **KHONG AI LANG NGHE** `annotationAdded`
    // ⇒ tao xong thi giao dien khong he duoc bao ⇒ khong quet lai visuals, khong ve lai anh
    //   trang ⇒ tren man hinh khong co gi doi. Phai cho toi khi mot su kien khac (lat trang,
    //   doi che do) tinh co ep ve lai thi Text moi hien; con Note thi khong bao gio.
    // Do bang PIXEL (--newannot-probe): tao Note ok=1 nhung so pixel doi = 0 o CA HAI che do.
    // ⚠️ Truoc do tôi vá vào `pageContentChanged` — DUNG CO CHE nhung SAI TIN HIEU, nen vo hieu.
    connect(tab->annotMgr.get(), &AnnotationManager::annotationAdded, this,
            [this, tab, s = tab->serial](int page, AnnotInfo) {
        if (!tabAlive(tab, s)) return;
        qDebug().noquote() << "[annot] annotationAdded page=" << page << "— quet lai + ve lai";
        refreshAnnotVisuals(tab, page);   // LÁT C 0902: duong nay gio la TRON DELTA — hien ngay, khong cho khoa
        if (m_thumbPanel && m_thumbPanel->isCommentsTabVisible()) refreshCommentsForPage(tab, page);
        // 🔴 LÁT C 0902 — goc cua "Note thi khong hien": Note/FreeText khong do overlay
        // ve, chung song trong ANH RASTER. Nen dang la vector thi lenh ve lai o duong
        // duoi bi chan (drop reason=vectorReady) va chu thich VO HINH VINH VIEN.
        // Cung cach ma applyMarkupRefresh (undo/redo) van dung — o day thieu no.
        forceRasterPage(tab, page);
        if (tab->renderer) {
            tab->renderer->markAnnotDirty(page);
            // 🔴 GO BO 2026-09-01: da thu goi reloadHandlePool() o day de ban sao co chu thich moi.
            // KEM ON DINH HON: nap lai se DONG cac ban sao ma cac luong ve DANG MUON ⇒ sap ngay
            // trong luot do (do duoc: 2/4 lan chay probe khong hoan tat).
            // Muon lam dung thi phai nap lai theo kieu HOAN LAI: cho moi ban sao duoc tra ve roi
            // moi thay, khong duoc dong khi con nguoi muon.   // xem PdfRenderer::markAnnotDirty
            tab->renderer->invalidatePage(page);
            if (!m_fastMode && tab->view) tab->renderer->requestPage(page, tab->zoom);
            // 🔴🔴 2026-09-01 — GOC CUA "tao ben Single, sang Continuous khong thay dau".
            // Ban cu chi bao cho Continuous khi DANG o che do Fast. Tao chu thich o Single thi
            // nhanh nay bi bo qua ⇒ ContinuousView van giu ANH CU (chup tu truoc khi co chu
            // thich) ⇒ chuyen sang View Fast la thay trang thieu chu thich.
            // ContinuousView la MOT widget dung chung cho moi tab; bo anh cu cua no luon AN TOAN
            // ke ca khi dang an — lan sau hien len se tu ve lai.
            if (m_continuousView && tab == currentTab()) {
                m_continuousView->invalidatePage(page);
                if (m_fastMode) m_continuousView->datLaiLenhVeTrang(page);
            }
        }
        if (tab->view) tab->view->update();
        if (m_fastMode && m_continuousView) m_continuousView->viewport()->update();
    });

    connect(tab->annotMgr.get(), &AnnotationManager::pageContentChanged, this,
            [this, tab, s = tab->serial](int page) {
        if (!tabAlive(tab, s)) return;
        // B2 (N5/N6): MOI lan AnnotationManager doi chu thich cua trang (bumpPageRevision) deu tang phien ban
        // chu thich o renderer, ke ca nhanh skipRaster ben duoi (markup do overlay ve).
        if (tab->renderer) tab->renderer->bumpAnnotRevision(page);
        // 1027 (6.3): lambda commit (shape/freehand do overlay ve) da quet visuals + dung lai Comments cho trang nay
        // NGAY TRUOC do (skipRasterPage chua bi xoa vi lenh xoa xep SAU handler nay). Lam lai o day = setComments
        // lan hai (88–158 ms Windows) => dung hinh ~235 ms moi lan ve markup.
        const bool daLamTrongCommit = (tab->skipRasterPage == page);
        if (!daLamTrongCommit) {
            refreshAnnotVisuals(tab, page);
            if (m_thumbPanel && m_thumbPanel->isCommentsTabVisible()) refreshCommentsForPage(tab, page);
        }
        // 1027 (4.5/4.6): markup do overlay ve ⇒ anh nen (da giau markup cua ta) khong doi ⇒ KHONG bo/ve lai.
        // Neu hoa ra overlay khong ve duoc, nhanh SLOW trong lambda commit tu bo anh + dat ve lai.
        const bool skipRaster = (tab->skipRasterPage == page);
        // 🔴🔴 2026-09-01 — GOC CUA "new Text phai nhay trang qua lai moi hien".
        // Text/Note KHONG do overlay ve, chung nam trong ANH do PDFium dung. Tao moi mot cai
        // ma khong ve lai anh trang thi khong co gi thay doi tren man hinh — phai doi mot su
        // kien khac (lat trang / doi che do) tinh co ep ve lai thi no moi hien.
        // ⇒ Sua markup xong: LUON bo anh cu va dat ve lai, ke ca khi nen dang la vector.
        if (tab->renderer && !skipRaster) {
            tab->renderer->markAnnotDirty(page);
            // 🔴 GO BO 2026-09-01: da thu goi reloadHandlePool() o day de ban sao co chu thich moi.
            // KEM ON DINH HON: nap lai se DONG cac ban sao ma cac luong ve DANG MUON ⇒ sap ngay
            // trong luot do (do duoc: 2/4 lan chay probe khong hoan tat).
            // Muon lam dung thi phai nap lai theo kieu HOAN LAI: cho moi ban sao duoc tra ve roi
            // moi thay, khong duoc dong khi con nguoi muon.   // xem PdfRenderer::markAnnotDirty
            tab->renderer->invalidatePage(page);
            if (!m_fastMode && tab->view) tab->renderer->requestPage(page, tab->zoom);
            // 🔴🔴 2026-09-01 — GOC CUA "tao ben Single, sang Continuous khong thay dau".
            // Ban cu chi bao cho Continuous khi DANG o che do Fast. Tao chu thich o Single thi
            // nhanh nay bi bo qua ⇒ ContinuousView van giu ANH CU (chup tu truoc khi co chu
            // thich) ⇒ chuyen sang View Fast la thay trang thieu chu thich.
            // ContinuousView la MOT widget dung chung cho moi tab; bo anh cu cua no luon AN TOAN
            // ke ca khi dang an — lan sau hien len se tu ve lai.
            if (m_continuousView && tab == currentTab()) {
                m_continuousView->invalidatePage(page);
                if (m_fastMode) m_continuousView->datLaiLenhVeTrang(page);
            }
        }
        if (baseIsVector(tab, page) && tab->vecLayers.contains(page) && tab->annotMgr && tab->doc)
            rebuildNoteTilesNonBlocking(tab, tab->serial, page, 0);
        if (tab == currentTab() && tab->view) tab->view->update();
        // 🔴 CHE DO CONTINUOUS: annot NGOAI co overlayCapable=false, markup nam TRONG
        //    ANH RASTER => chi update() khong du, phai bo raster cu di roi ve lai.
        if (!skipRaster && m_fastMode && m_continuousView && tab == currentTab()) {
            if (baseIsVector(tab, page)) {
                // 🔴 CUNG LOI voi nhanh cong cu Text (xem chu thich o ham tao Text): "chi update"
                // ma khong dat lenh ve lai ⇒ man hinh con moi lop vector, khong co chu thich.
                m_continuousView->invalidatePage(page);
                m_continuousView->datLaiLenhVeTrang(page);
                m_continuousView->viewport()->update();
                qDebug().noquote() << "[annot] pageContentChanged -> ve lai (vector) page=" << page;
            } else {
                m_continuousView->invalidatePage(page);
                // 🔴🔴 2026-09-01 — GOC CUA "Continuous khong hien, doi tab roi quay lai moi hien".
                // Nhanh nay BO anh cu roi chi ve lai man hinh, KHONG dat lenh render moi. No chay
                // NGAY SAU handler annotationAdded (vua render xong anh co chu thich) nen xoa
                // luon thanh qua do ⇒ tren man hinh trong tron, phai cho toi khi doi tab moi co
                // ai render lai. Them mot dong dat lenh, dung nhu ben annotationAdded.
                m_continuousView->datLaiLenhVeTrang(page);
                m_continuousView->viewport()->update();
                qDebug().noquote() << "[annot] pageContentChanged -> invalidate raster page=" << page;
            }
        }
    }, Qt::QueuedConnection);

    connect(tab->view, &PdfGpuView::shapeCommitRequested,
            this, [this, tab](int pageIdx, AnnotTool tool, QPointF start, QPointF end) {
        queueMarkup(tab, pageIdx, tool, start, end);
    });

    connect(tab->view, &PdfGpuView::freehandCommitRequested,
            this, [this, tab](int pageIdx, const QVector<QPointF>& pts) {
        queueMarkup(tab, pageIdx, AnnotTool::Freehand, {}, {}, pts);
    });

    connect(tab->view, &PdfGpuView::noteRequested,
            this, [this, tab](int pageIndex, QPointF pdfPoint) {
        if (!tab) return;
        qDebug().noquote() << "[markup] signal=noteRequested page=" << pageIndex
                 << "point=(" << pdfPoint.x() << "," << pdfPoint.y() << ")";
        // giu nguyen singleLine mac dinh (false) — chi them tham so theme
        NoteInputDialog dlg({}, this, /*singleLine=*/false, m_darkMode);
        if (dlg.exec() != QDialog::Accepted) return;
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::AddNote; ue.page = pageIndex;
        ue.noteRect = QRectF(pdfPoint, QSizeF(1, 1));
        ue.noteText = dlg.text();
        ue.noteAuthor = dlg.author();
        ue.noteColor = m_annotStyle.strokeColor;
        ue.noteFontSize = m_annotStyle.fontSize;
        ue.noteWithBackground = false;
        ue.noteIsPopup = true;
        const QString text = dlg.text(), author = dlg.author();
        queueNoteMarkup(tab, pageIndex, [tab, pageIndex, pdfPoint, text, author] {
            return tab->annotMgr->tryCreatePopupNote(pageIndex, pdfPoint, text, author);
        }, ue, false);
    });

    connect(tab->view, &PdfGpuView::textBoxRequested, this,
            [this, tab](int page, QRectF rectPdf) {
        qDebug().noquote() << "[markup] signal=textBoxRequested page=" << page
                 << "rect=(" << rectPdf.x() << "," << rectPdf.y() << ","
                 << rectPdf.width() << "," << rectPdf.height() << ")";
        // 0927 BƯỚC 1 đề 2: ô Text của ta nhận dòng (Enter = xuống
        // dòng) → bỏ cờ singleLine. Chỉ đổi 2 cờ duy nhất để ghép an toàn.
        NoteInputDialog dlg({}, this, /*singleLine=*/false, m_darkMode);
        dlg.setWindowTitle("Add text");
        qWarning() << "[textdlg] truoc exec, visible=" << dlg.isVisible();
        if (dlg.exec() != QDialog::Accepted) return;
        qWarning() << "[textdlg] exec Accepted, text=" << dlg.text();
        const QString txt = dlg.text(), author = dlg.author();
        // 🔴 FT-SIZE 0902: KHONG ghep o co dinh (w=length*5.5, h=18) nua — do chinh
        // la nguyen nhan chu 24pt bi cat cuth trong o 18pt. Giu nguyen o user keo
        // (lam chieu toi thieu); createInlineNote tu nong theo advance/chieu cao THAT.
        MarkupUndoEntry ue; ue.kind = MarkupUndoEntry::AddNote; ue.page = page;
        ue.noteRect = rectPdf;   // o keo ban dau; createInlineNote tu nong vua chu khi redo
        ue.noteText = txt;
        ue.noteAuthor = author;
        ue.noteColor = m_annotStyle.strokeColor;
        ue.noteFontSize = m_annotStyle.fontSize;
        ue.noteWithBackground = false;
        ue.noteIsPopup = false;
        const QColor textColor = m_annotStyle.strokeColor;
        const float fontSize = m_annotStyle.fontSize;
        queueNoteMarkup(tab, page, [tab, page, rectPdf, txt, author, textColor, fontSize] {
            return tab->annotMgr->tryCreateInlineNote(page, rectPdf, txt, author,
                                                       false, textColor, fontSize);
        }, ue, true);
    });

    connect(tab->view, &PdfGpuView::annotationPickRequested, this,
            [this, tab](int page, QPointF pt) {
        onAnnotPick(tab, page, pt);
    });

    connect(tab->view, &PdfGpuView::annotationMarqueeRequested, this,
            [this, tab](int page, QRectF r, int mods) {
        onAnnotMarquee(tab, page, r, mods);
    });
    tab->view->setMarkupHitTester([this, tab](int page, const QPointF& pt) { return markupHitAt(tab, page, pt); });

    connect(tab->view, &PdfGpuView::annotationContextRequested, this,
            [this, tab](int page, QPointF pt, QPoint gpos) {
        onAnnotContext(tab, page, pt, gpos);
    });

    connect(tab->view, &PdfGpuView::annotationMoveRequested, this,
            [this, tab](int page, double dx, double dy) {
        onAnnotMove(tab, page, dx, dy);
    });
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): co gian Stamp bang tay nam goc.
    connect(tab->view, &PdfGpuView::annotationResizeRequested, this,
            [this, tab](int page, QRectF newRectDisp) {
        onAnnotResize(tab, page, newRectDisp);
    });

    // ── Load PDF in background thread ─────────────────────────────────────────
    PdfDocument* docPtr = tab->doc.get();
    auto* watcher = new QFutureWatcher<bool>(this);

    connect(watcher, &QFutureWatcher<bool>::finished, this,
            [this, watcher, tab, path, name, interactiveErrors, s = tab->serial]() mutable {
        trstartup::Scope timing("open-document-ready");
        watcher->deleteLater();
        int tabIdx = m_openDocs.indexOf(tab);
        if (tabIdx < 0 || tab->serial != s) return; // closed during load

        if (!watcher->result()) {
            // Failed — remove tab
            setOpenBusy(false);
            disconnect(tab->scrollConn);
            stopThumbPool(tab);       // no-op hom nay (pool chua tao) — giu bat-bien moi duong don tab
            const bool needPw = tab->doc && tab->doc->needsPassword();
            if (!needPw) WelcomePage::removeRecent(path);   // tep hong: bo khoi "Recent"
            m_docTabs->removeTab(m_docTabs->indexOf(tab->view));
            m_openDocs.removeAt(tabIdx);
            delete tab->view;
            delete tab;
            if (m_openDocs.isEmpty()) {
                if (m_homePage) { m_docTabs->setCurrentWidget(m_homePage); updateWelcomeChrome(); }
                else addWelcomeTab();
                applyWelcomeVisibility();
            }
            // CLI probes must receive the failed-open result without entering a
            // modal event loop that waits for someone to dismiss the error.
            if (!interactiveErrors) {
                m_lastTriedPassword.clear();
                qWarning().noquote() << "[open] Failed to open:" << path
                                    << (needPw ? "(password required)" : "");
                showToast("Failed to open: " + name, 6000);
                return;
            }
            // Nguoi dung phai THAY ly do (truoc day chi 1 dong trang thai bi thanh "Open a PDF" de mat).
            QTimer::singleShot(0, this, [this, path, name, needPw, tried = m_lastTriedPassword]() {
                m_lastTriedPassword.clear();
                if (needPw) {
                    bool ok = false;
                    const QString msg = tried.isEmpty()
                        ? QStringLiteral("\"%1\" is password-protected.\nEnter the password to open it:").arg(name)
                        : QStringLiteral("That password is not correct.\nEnter the password for \"%1\":").arg(name);
                    QDialog dlg(this);
                    dlg.setWindowTitle(QStringLiteral("Password required"));
                    auto* vl = new QVBoxLayout(&dlg);
                    vl->setContentsMargins(24, 20, 24, 20);
                    vl->setSpacing(12);
                    auto* lbl = new QLabel(msg, &dlg);
                    lbl->setWordWrap(true);
                    auto* edit = new QLineEdit(&dlg);
                    edit->setEchoMode(QLineEdit::Password);
                    edit->setMinimumHeight(32);
                    auto* bb = new QDialogButtonBox(&dlg);
                    auto* bOpen = bb->addButton(QStringLiteral("Open"), QDialogButtonBox::AcceptRole);
                    bb->addButton(QStringLiteral("Cancel"), QDialogButtonBox::RejectRole);
                    bOpen->setDefault(true);
                    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                    vl->addWidget(lbl);
                    vl->addWidget(edit);
                    vl->addWidget(bb);
                    dlg.setMinimumWidth(440);
                    edit->setFocus();
                    ok = (dlg.exec() == QDialog::Accepted);
                    const QString pw = edit->text();
                    if (ok && !pw.isEmpty()) {
                        m_nextOpenPassword = pw;
                        m_lastTriedPassword = pw;
                        openFile(path);
                    } else {
                        showToast("Not opened: " + name + " needs a password", 6000);
                    }
                    return;
                }
                QMessageBox::warning(this, QStringLiteral("Can't open file"),
                    QStringLiteral("\"%1\" could not be opened.\n\nThe file may be damaged, incomplete, or not a PDF. "
                                   "If it came from e-mail or a download, try getting it again.").arg(name));
                showToast("Failed to open: " + name, 6000);
            });
            return;
        }

        // Success — finish setup on main thread
        // 1.6 (C): chi luu anh xem truoc khi tep KHONG mat khau / ma hoa.
        // T17 (GOP 18/12): FPDF_* phai giu s_pdfiumMutex.
        bool previewOk = false;
        // DE 21/12 05h50 (muc 2): luong UI khong cho khoa PDFium. Khong lay duoc khoa ⇒ previewOk=false
        // (khong luu anh xem truoc lan nay — thieu anh cache chi cham, khong mat du lieu).
        if (tab->doc) { TryPdfiumLock lock(__FILE__, __LINE__); if (lock.held()) previewOk = FPDF_GetSecurityHandlerRevision(tab->doc->raw()) < 0; }
        tab->previewStore = tab->doc->password() == nullptr && previewOk;
        // Anh cache lech ti le so voi trang 0 that (hiem: khoa khop ma noi dung la) ⇒ bo, dung ve de len sai ti le.
        if (!tab->previewImgs.isEmpty() && tab->doc->pageCount() > 0) {
            const QSizeF ps = tab->doc->pageSize(0);
            const QImage& i0 = tab->previewImgs.contains(0) ? tab->previewImgs[0] : tab->previewImgs.constBegin().value();
            const int pg0 = tab->previewImgs.contains(0) ? 0 : tab->previewImgs.constBegin().key();
            const QSizeF pg = tab->doc->pageSize(pg0);
            if (pg.width() > 0 && pg.height() > 0 && i0.height() > 0
                && qAbs((double(i0.width()) / i0.height()) / (pg.width() / pg.height()) - 1.0) > 0.08) {
                qDebug().noquote() << "[preview] bo anh: lech ti le so voi trang that nguon=" << tab->previewSource;
                tab->previewImgs.clear();
                if (tab->view) tab->view->setLoadPreview(QImage());
            }
            Q_UNUSED(ps);
        }
        tab->renderer->setDocument(tab->doc.get());
        if (tab == currentTab()) updatePageIndicator();
        tab->annotMgr->setDocument(tab->doc->raw(), path);
        if (tab == currentTab()) PageCache::setActiveDoc(tab->doc->raw());
        tab->annotLayer = std::make_unique<AnnotationLayer>(nullptr);  // L22: không parent — chết ở closeJob nền
        tab->annotLayer->setDocument(tab->doc->raw());
        tab->annotLayer->setAnnotationManager(tab->annotMgr.get());
        // 🔴 LÁT C 0902: noi soi day ANNOT_VISUAL_ADDED AnnotationLayer da phat tu
        // 31/08 ma KHONG AI LANG NGHE — hinh/ink/marker vua ve xong da co san
        // AnnotVisual (dung luc dang giu khoa). Bam no vao hang delta cua
        // AnnotationManager de refreshAnnotVisuals tron vao cache → hien NGAY,
        // khong xep hang sau bo dung trang nua.
        connect(tab->annotLayer.get(), &AnnotationLayer::annotVisualAdded,
                tab->annotMgr.get(), &AnnotationManager::recordVisualDelta);

        // Open persistent tile cache + thumbnail pool in background
        // 0927 M3/M2: doi tuong cache do REGISTRY tao (1 file = 1 doi tuong) va
        // pool thumbnail nhan CHUNG doi tuong do, khong tu mo them file thu hai.
        {
            struct InitResult { uint64_t hash; uint64_t size; };
            auto* initWatcher = new QFutureWatcher<InitResult>(this);
            connect(initWatcher, &QFutureWatcher<InitResult>::finished, this,
                    [initWatcher, tab, path, this, s = tab->serial]() {
                initWatcher->deleteLater();
                auto r = initWatcher->result();
                if (!tabAlive(tab, s)) return; // 🔴 L22b: tab closed during init — thiếu `!` là panel trống + UAF
                // Luu hash de 4 cho build .torvec dung lai (SPEC_PERF_HEAVYPAGE buoc B).
                tab->pdfHash = r.hash;
                tab->pdfPath = path;
                tab->tileCache = TileCacheRegistry::acquire(path, r.hash, r.size,
                                                             tab->doc->pageCount());
                if (tab->tileCache->isOpen())
                    tab->renderer->setTileCache(tab->tileCache);
                // R1: pool dung CHUNG doc voi renderer — tao tren MAIN thread de doc chac
                // chan con song (khong race dong tab nhu khi tao trong QtConcurrent).
                static const bool tileThumbOn = qEnvironmentVariable("TR_TILEVIEW") != QStringLiteral("0");
                auto* pool = tileThumbOn ? nullptr : new ThumbnailRenderPool();
                if (pool) {
                // 🔴 0928 LƯỢT 16b — pool sinh trên đường mở tab async PHẢI nhận
                // đúng trạng thái băng TRƯỚC prefetchRange: `open()` chỉ thừa kế
                // `m_frozen` (mặc định false ⇒ worker mới bao giờ cũng unfrozen),
                // và đường này không đi qua sync. Tab nền hoặc đang đóng tab
                // (bộ đếm >0) ⇒ băng ngay, worker không bốc giành khoá PDFium.
                pool->setFrozen(tab != currentTab() || m_thumbCloseJobs > 0);
                // VIỆC THUMBNAIL SONG SONG: gán renderer để pool dùng pool handle render không khoá
                pool->setPdfRenderer(tab->renderer.get());
                if (!pool->open(path, tab->doc->raw(), r.hash, r.size, tab->doc->pageCount(),
                                tab->tileCache)) {
                    pool->close();
                    delete pool;
                    tab->thumbPool.reset();
                } else {
                    tab->thumbPool.reset(pool);
                    pauseThumbnails(tab);
                    // 🔴 SUA 2026-08-31 — GOC CUA "thumbnail chi len 5 trang, tab 2-3 khong len".
                    // prefetchRange() truoc day CHI dat trong loadTabFile(), ma openFile() —
                    // duong nguoi dung mo file THAT SU — KHONG he goi ham do (loadTabFile chi
                    // dung cho duong luu/nap lai). Nen lenh dung san thumbnail CHUA BAO GIO chay,
                    // chi con ThumbnailPanel tu xin vai trang quanh cho dang nhin.
                    // Day la LAN THU HAI trong ngay toi dat ban va nham vao loadTabFile.
                    // An toan: thumbnail bi chan o kThumbHandleQuota (4/12) va trang duoc dong
                    // dung sau khi va ro ri, nen dung san toan bo khong lam phinh RAM nua.
                    // 🔴 LƯỢT 33b (J): đánh dấu trang 0 của tab vừa mở là URGENT TRƯỚC
                    // khi hàng đợi thumbnail bốc trang — nếu không, thumbnail MEP/trang
                    // quái vật giữ s_pdfiumMutex ~1,65 s/trang (đo r31b) và chặn chính
                    // trang 0 của tab này. ContinuousView sẽ xoá khi nhận ảnh (ACCEPT);
                    // trần 5 s chống đói nếu view không kịp xử lý.
                    if (tab == currentTab()) {
                        g_pdfiumUrgentPage().store(0, std::memory_order_release);
                        g_pdfiumUrgentPageDeadline().store(
                            QDateTime::currentMSecsSinceEpoch() + 5000, std::memory_order_release);
                        // 🔴 LƯỢT 33f (mục 2): doc đã mở ⇒ token = handle của tab này.
                        // Trang hiển thị cùng doc không nhường cửa sổ của chính nó;
                        // các tab khác (doc khác handle) vẫn nhường — giữ nguyên J.
                        g_pdfiumUrgentDoc().store(
                            tab->doc ? (uintptr_t)tab->doc->raw() : 0, std::memory_order_release);
                    }
                }
                }
                // DE 25/12 22h32: TR_TILEVIEW=1 ⇒ KHONG khoi dong ThumbnailRenderPool (cot thu nho di qua TileView).
                if (tab == currentTab()) {
                    m_thumbPanel->setDocument(tab->doc.get(), tab->renderer.get(),
                                              tab->thumbPool.get(), false);
                    // OcrPanel can biet trang dang xem (khong thi Status giu "No document open").
                    m_thumbPanel->setCurrentPage(tab->currentPage);
                }
                // ── Vector overlay: kick off build for page 0 immediately ──
                {
                    constexpr int kVecPage0 = 0;
                    tab->vecBuilding.insert(kVecPage0);
                    auto layer = std::make_shared<VectorLayer>();
                    auto* vw = new QFutureWatcher<bool>(this);
                    connect(vw, &QFutureWatcher<bool>::finished, this, [this, vw, tab, layer, s = tab->serial]{
                        vw->deleteLater();
                        if (!tabAlive(tab, s)) return;   // 🔴 L20: chốt TRƯỚC khi dereference
                        tab->vecBuilding.remove(0);
                        if (tab->currentPage != 0) return;
                        if (tab != currentTab()) return;
                        if (vw->result()) {
                            setTabVectorLayer(tab, layer, 0);
                        } else {
                            setTabVectorLayer(tab, nullptr, 0);
                        }
                    });
                    FPDF_DOCUMENT d = tab->doc->raw();
                    const QString pdfPath = tab->pdfPath;
                    const quint64 pdfHash = tab->pdfHash;
                    const bool allowCache = !tab->torvecDirty.contains(0);
                    // 🔴 LƯỢT 22: token lúc SPAWN, RAII move vào lambda.
                    trdoc::Task task(d, "VectorLayer::build/moTab");
                    vw->setFuture(QtConcurrent::run([layer, d, pdfPath, pdfHash, path, allowCache,
                                                     task = std::move(task)]{
                        // Thu cache .torvec truoc — nap nhanh gap 45 lan so voi dung lai tu PDF.
                        // Khoa cache co the chua kip dat (initWatcher chay bat dong bo). Tu bu: hashFile chi
                        // doc 128 KB (64 KB dau + 64 KB cuoi) nen re, an toan luong nen.
                        const QString keyPath = pdfPath.isEmpty() ? path : pdfPath;
                        const quint64 keyHash = pdfHash ? pdfHash : (quint64)TileCacheFile::hashFile(keyPath);
                        if (allowCache && VectorCache::tryLoad(*layer, keyPath, keyHash, 0)) return true;
                        // `[&task]`: Task KHÔNG copy được (giữ số đếm trong sổ) — bắt buộc bắt tham chiếu.
                        if (!layer->build(d, 0, [&task]() { return task.cancelled(); })) return false;
                        if (allowCache) VectorCache::trySave(*layer, keyPath, keyHash, 0);
                        return true;
                    }));
                }
            });
            initWatcher->setFuture(QtConcurrent::run([path]() -> InitResult {
                InitResult r{};
                r.hash = TileCacheFile::hashFile(path);
                r.size = static_cast<uint64_t>(QFileInfo(path).size());
                return r;
            }));
        }

        // 🔴🔴 DAY CUOI 2026-09-01: `objectCountReady` truoc gio KHONG AI NGHE.
    // ensureForeignAnnotLayer bo qua khi chua biet so object ("DEFER"), nhung khong co ai goi
    // LAI khi so do da biet ⇒ lop bu treo vinh vien ⇒ chu thich ngoai khong bao gio duoc ve
    // tren nen vector. Noi day nay lai la mat xich cuoi cua chuoi: render xong → biet so object
    // → dung lop bu → comment hien tren nen VECTOR (khong phai hy sinh net bang cach ep raster).
    connect(tab->renderer.get(), &PdfRenderer::objectCountReady, this,
            [this, tab, s = tab->serial](int page, int count) {
        if (!tabAlive(tab, s)) return;
        if (tab != currentTab()) return;
        qDebug().noquote() << "[fgnlayer] da biet so object=" << count
                           << "page=" << page << "— thu dung lai lop bu";
        ensureForeignAnnotLayer(tab, page);
    });

    // DE 21/12 05h50 (muc 1): thumbnail xin nap trang qua tile-server (thay vi FPDF_LoadPage trong UI).
    // Khu trung theo (tep,trang); md5 chua co thi thoi (warmPyramidAtOpen se nap cac trang dang xem).
    connect(tab->renderer.get(), &PdfRenderer::tileWarmNeeded, this,
            [this, tab, s = tab->serial](int page) {
        if (!tabAlive(tab, s) || !tab->doc || !tab->renderer) return;
        const QString pdf = tab->doc->filePath();
        const QString md5 = tab->renderer->pyramidMd5();
        if (pdf.isEmpty() || md5.isEmpty()) return;
        static QSet<QString> warmed;
        const QString key = pdf + QLatin1Char('|') + QString::number(page);
        // DE 21/12 (muc 1, sua 21/12): thumbnail trang chua du o 72 dpi ⇒ xin ca luoi 72 dpi cua trang
        // (warm chi nap trang, khong tao o). Chi dat dau khi da xin duoc o (co kich thuoc trang).
        static QSet<QString> tiled72;
        if (!tiled72.contains(key)) {
            const QSizeF pg = tab->renderer->pageSizePts(page);
            if (!pg.isEmpty()) {
                if (auto* cli = tileClientFor(tab, s, pdf, md5)) {
                    const auto g = tr::core::pyramidGrid(QSize(qRound(pg.width()), qRound(pg.height())));
                    if (g.cols > 0 && g.rows > 0) {
                        tiled72.insert(key);
                        cli->request(page, 72, 0, 0, g.cols - 1, g.rows - 1);
                    }
                }
            }
        }
        if (warmed.contains(key)) return;
        warmed.insert(key);
        if (auto* cli = tileClientFor(tab, s, pdf, md5)) cli->warmPage(page);
    });

    // DE 20/12 (muc 3b): trang nang (>200k doi tuong) ⇒ dung kim tu thap o nen trong tien trinh
    // rieng (--tile-worker). Moi (tep,trang) chi khoi dong mot lan trong phien; khong chan UI.
    connect(tab->renderer.get(), &PdfRenderer::heavyPageDetected, this,
            [this, tab, s = tab->serial](int page, int count) {
        if (!tabAlive(tab, s) || !tab->doc) return;
        const QString pdf = tab->doc->filePath();
        static QSet<QString> started;
        const QString key = pdf + QLatin1Char('|') + QString::number(page);
        if (pdf.isEmpty() || started.contains(key)) return;
        started.insert(key);
        qDebug().noquote() << "[tilewk] start page=" << page << "objects=" << count;
        const QSizeF pts = tab->doc->pageSize(page);
        if (pts.isEmpty()) return;
        // DE 20/12 (YEU_CAU_ZOOM_TILESERVER): MOT tien trinh song --tile-server cho ca ba muc DPI
        // (72/144/288) va cac o vung nhin (tileClientFor). Xong het thi tien trinh thoat.
        // DE 29/12 E12 (audit): việc nền không được chạm `this` sau khi cửa sổ đã huỷ.
        auto alive = m_uiAlive;
        QtConcurrent::run([this, pdf, page, pts, tab, s = tab->serial, alive]() {
            const QString md5 = tr::core::pyramidFileMd5(pdf);
            if (md5.isEmpty() || !alive->load(std::memory_order_acquire)) return;
            QMetaObject::invokeMethod(this, [this, pdf, page, pts, md5, tab, s]() {
                if (!tabAlive(tab, s)) return;
                auto* cli = tileClientFor(tab, s, pdf, md5);
                for (int dpi : tr::core::kPyramidDpi) {
                    const double k = dpi / 72.0;
                    const auto g = tr::core::pyramidGrid(QSize(qRound(pts.width() * k), qRound(pts.height() * k)));
                    // Chia luoi thanh dai 2 hang: moi yeu cau tu tien trinh chi ve vai o, de o vung nhin
                    // (requestUrgent, chen dau hang) khong phai doi ca luoi 288 DPI (~20 s).
                    for (int r0 = 0; r0 < g.rows; r0 += 2)
                        cli->request(page, dpi, 0, r0, g.cols - 1, qMin(r0 + 1, g.rows - 1));
                }
            }, Qt::QueuedConnection);
        });
    });

    connect(tab->renderer.get(), &PdfRenderer::pagePartial,
                this, [this, tab, s = tab->serial](int idx, double sc, QImage img) {
            // 🔴 0928 LƯỢT 20 — CRASH ĐÓNG TAB (dump 32120): event queued từ worker
            // tới sau khi onTabClose `delete t->view` ⇒ tab->view NULL, showPartial
            // đọc 0x23c. contains(tab) KHÔNG dereference — an toàn kể cả tab đã bị
            // `delete t` ở closeJob nền.
            if (!tabAlive(tab, s) || !tab->view) return;
            if (img.isNull()) return;
            // 1027 (muc 1.6): Continuous khong co showPartial — ban ve do dang cua trang nang di vao
            // ContinuousView de thay "Loading..." bang anh mo (m_fastMode = view Continuous dang hien).
            if (m_fastMode && m_continuousView && tab == currentTab()) {
                m_continuousView->setPagePartialPreview(idx, img);
                // thumbnail NHAP cho den khi anh that ve (trang nang: 10–30 s); chi khi trang van con "Loading..."
                if (m_thumbPanel && tab->renderer && tab->renderer->pageObjectCount(idx) >= 500000 && !m_continuousView->hasPageImage(idx) && !m_continuousView->pageShownByTiles(idx))
                    m_thumbPanel->acceptPartialPreview(idx, img);
                return;
            }
            if (idx != tab->currentPage) return;
            QElapsedTimer _t; _t.start();
            tab->view->showPartial(idx, sc, img);
            if (_t.elapsed() > 50)
                qDebug().noquote() << "[slotms] showPartial ms=" << _t.elapsed() << "page=" << idx;
        });

        // 🔴 SUA 2026-08-31 (lan 2): lan dau toi noi vao `pageReady` — SAI, do la tin hieu cua
        // view Single, ma o che do Continuous duong Single da bi chan boi cac chot !m_fastMode
        // nen no KHONG BAO GIO phat (do duoc: "TAI SU DUNG" = 0 lan).
        // Duong Continuous phat `continuousPageReady`. Noi vao dung cho do.
        connect(tab->renderer.get(), &PdfRenderer::continuousPageReady, this,
                [this, tab, s = tab->serial](int idx, QImage img, double) {
            // 🔴 0928 LƯỢT 20: chốt tab đã đóng — tab->fgnDeferred bên dưới
            // dereference tab, mà tab chết ở closeJob nền.
            if (!tabAlive(tab, s)) return;
            if (img.isNull()) return;
            if (tab == currentTab()) stopOpenBusyAfterPaint(idx);   // Luna U1/U2: tat sau khi khung co anh da swap (che do Continuous)
            // DE 26/12 05h35 (B2): khong thu anh lon xuong thumbnail (xem pageReady o tren).
            // LỖI 2 0902 — duong quay lai cho DEFER vi khoa pdfium ban.
            // `continuousPageReady` = MOT LUOT VE THAT SU XONG, tuc background VUA
            // PHONG khoa pdfium va so object cua trang vua xong da duoc biet. Do la
            // thoi diem an toan de thu lai nhung trang truoc do bi `TryPdfiumLock`
            // tu choi (ghi vao fgnDeferred o ensureForeignAnnotLayer). Dung DUNG
            // trang cua chung (`pg`), khong phai `idx` vua xong. Khong timer, khong
            // polling — chi bat theo su kien render xong von da co.
            if (tab == currentTab()) {
                const QSet<int> pending = tab->fgnDeferred;
                for (int pg : pending) {
                    if (pg == idx) continue;   // idx tu no se duoc needAnnotVisuals lo
                    tab->fgnDeferred.remove(pg);
                    ensureForeignAnnotLayer(tab, pg);
                }
            }
        });

        connectTabPageReady(tab);

        name = name.normalized(QString::NormalizationForm_C);
        m_docTabs->setTabText(m_docTabs->indexOf(tab->view), name);
        setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION) + trBuildStamp() + " — " + name);
        showToast(
            QString("Opened: %1  (%2 pages)").arg(name).arg(tab->doc->pageCount()), 5000);

        // Auto-fit first page to viewport so large architectural sheets (A0/A1)
        // are immediately visible without requiring manual "Fit Page" press.
        if (tab->view) {
            auto sz = tab->doc->pageSize(0);
            // Continuous mode has a different viewport from this hidden single-page
            // widget. Fitting here emits zoomChanged and starts a render before the
            // visible continuous layout has settled; the delayed fit then cancels it.
            if (!sz.isEmpty() && !m_fastMode) {
                double vw = qMax(100.0, static_cast<double>(tab->view->width())  - 16.0);
                double vh = qMax(100.0, static_cast<double>(tab->view->height()) - 16.0);
                double fitZoom = qMin(vw / sz.width(), vh / sz.height());
                tab->zoom = qBound(0.05, fitZoom, 4.0);
                tab->view->setZoom(tab->zoom);
                if (m_zoomCombo) {
                    QSignalBlocker zb(m_zoomCombo);
                    m_zoomCombo->setCurrentText(QString::number(qRound(tab->zoom * 100)) + "%");
                }
            }
            tab->view->setPendingPage(0, sz);
            tab->view->setPageBoxOrigin(tab->doc->pageBoxOriginCached(0));
        }
        refreshAnnotVisuals(tab, 0);
        if (!m_fastMode) tab->renderer->requestPage(0, tab->zoom);
        // R1: pin trang 0 (+-1) khi mo file — LRU khong duoi ngay trang dau.
        PageCache::pin(tab->doc->raw(), 0);
        if (tab->doc->pageCount() > 1) PageCache::pin(tab->doc->raw(), 1);
        notifyOcrStatusForPage(0);   // 1 dong o thanh trang thai (SPEC_OCR_TAB phan 1c)
        schedulePagePrefetch();       // prefetch trang lien ke (SPEC_PAGECACHE_CORE muc 4)

        if (tab == currentTab()) {
            syncSidebarToTab(tabIdx);
            if (m_thumbPanel && m_thumbPanel->isCommentsTabVisible())
                onCommentsRequested();
        if (m_fastMode && m_continuousView) {
                // 🔴 SUA 2026-08-31 (lan 2, AN TOAN HON).
                // Van de goc: doan nay noi day ContinuousView nhung KHONG lam no HIEN RA
                // (m_continuousView bi hide() tu luc khoi tao) => mo file len van thay Single.
                // Lan 1 toi goi thang setViewMode(true) — SAI, vi ham do lam viec theo
                // currentTab() chu khong theo `tab` da nap xong o day, va no chay lai ca chuoi
                // setDocument/disconnect-reconnect => sinh
                // "QObject::connect(ContinuousView, MainWindow): invalid nullptr parameter"
                // va lam tab thu 2 khong nap duoc gi.
                // Gio: giu NGUYEN cach noi day cu (theo `tab`), chi them phan lam no HIEN RA.
            qDebug() << "[perf] cont loadTab fast mode zoom=" << tab->zoom;
            m_docTabs->setFixedHeight(m_docTabs->tabBar()->sizeHint().height());
            m_continuousView->show();
            // Force the visible column's layout now, before setDocument can request
            // page 0. The hidden PdfGpuView can be substantially taller and must not
            // supply the initial zoom for ContinuousView.
            if (QWidget* host = m_continuousView->parentWidget())
                if (QLayout* layout = host->layout()) layout->activate();
            const bool hadSavedPos = tab->contPosSaved && tab->contScrollY > 0;
            bool initialFitReady = false;
            if (!hadSavedPos) {
                const QSizeF pageSize = tab->doc->pageSize(0);
                QWidget* vp = m_continuousView->viewport();
                if (!pageSize.isEmpty() && m_continuousView->isVisible()
                    && vp->width() >= 200 && vp->height() >= 200) {
                    const double fit = qMin((vp->width() - 48.0) / pageSize.width(),
                                            (vp->height() - 44.0) / pageSize.height());
                    if (fit > 0.05) {
                        tab->zoom = qBound(0.1, fit, 4.0);
                        tab->autoFitZoom = tab->zoom;
                        if (tab->view) tab->view->setZoom(tab->zoom);
                        if (m_zoomCombo) {
                            QSignalBlocker zb(m_zoomCombo);
                            m_zoomCombo->setCurrentText(QString::number(qRound(tab->zoom * 100)) + "%");
                        }
                        initialFitReady = true;
                    }
                }
            }
            m_continuousView->setZoom(tab->zoom);
            m_continuousView->setDocument(tab->doc.get(), tab->renderer.get(), &tab->visualsCache, &tab->vecLayers);
            m_continuousView->setVectorCacheKey(tab->pdfPath.isEmpty() ? tab->doc->filePath() : tab->pdfPath, tab->pdfHash);
                // 🔴 LƯỢT 33d (L): doc xong GIỮA LƯỢT ĐỔI TAB ⇒ view còn mang noi dung
                // tab cu (do r33b: "L tab=f2 page=2 loading=1"). Khi open xong, ep ve
                // DUNG offset da luu cua tab (tab moi mo: 0 = trang 0) — nhu duong
                // onTabChanged 33b — khong dung scrollToPage(currentPage) (no keo DINH
                // trang TAM len dau, lech vi tri).
                m_continuousView->restoreScrollY(tab->contPosSaved ? tab->contScrollY : 0);
                // 1.6 (C/D): anh xem truoc (cache dia / thumbnail he thong) cho toi khi anh that ve xong
                for (auto it = tab->previewImgs.constBegin(); it != tab->previewImgs.constEnd(); ++it)
                    m_continuousView->setCachedPagePreview(it.key(), it.value());
                if (!tab->previewImgs.isEmpty())
                    qDebug().noquote() << "[preview] dua cho ContinuousView trang=" << tab->previewImgs.size() << "nguon=" << tab->previewSource;
                // Fit and scroll are final: let the first raster overlap remaining UI events.
                if (initialFitReady) m_continuousView->startInitialRender();
                // DB-01: zoom mo dau tinh theo khung xem don (view an, kich thuoc chua dung) nen
                // trang bi cat o mep duoi. Khi ContinuousView da hien, fit lai theo viewport that:
                // chua le 24px ngang, 20px tren/duoi — chi khi nguoi dung chua doi zoom.
                if (!hadSavedPos && !initialFitReady) {
                    const double zAtOpen = tab->zoom;
                    const quint64 ser = tab->serial;
                    QTimer::singleShot(60, this, [this, zAtOpen, ser] { tryInitialFit(ser, zAtOpen, 0); });
                }
            }
        }
    });

    // 🔴 0928 LƯỢT 21: LƯU future vào tab — đóng tab khi open() còn chạy thì
    // closeJob nền phải waitForFinished trước `delete t` (dump 32832).
    const QString openPw = m_nextOpenPassword;
    m_nextOpenPassword.clear();
    if (laMoSom) {
        tab->openFuture = early.openFuture;   // 1.6 (A): open() da chay tu luc khoi dong
        qDebug().noquote() << "[early] openFile dung doc mo som (handle chuyen cho DocTab)";
    } else
    tab->openFuture = QtConcurrent::run([docPtr, path, openPw]() -> bool {
        // 🔴 LƯỢT 33b (J): mở tài liệu mới = KHẨN — đặt bộ đếm urgent để việc nền
        // (thumbnail tier>0, OCR probe) thấy pdfiumUrgentPending()>0 và NHƯỜNG khoá
        // ngay, doc mới + trang đầu không phải xếp sau hàng đợi nền.
        UrgentPdfiumScope _urgentOpen(true);
        return docPtr->open(path, openPw);
    });
    watcher->setFuture(tab->openFuture);
}

// ── Probe-only: lai che do xem tu dong lenh (dung cho --viewprobe) ────────────

void MainWindow::probeSetView(bool continuous, double zoomPercent, int page1Based,
                              double centerXpt, double centerYpt) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;

// Che do xem lien tuc — chi phat toggled khi khac trang thai hien tai
     if (m_viewFastAct && m_viewFastAct->isChecked() != continuous) {
         m_viewFastAct->setChecked(continuous);
         QCoreApplication::processEvents();
     }
     // 🔴 LƯỢT 33b (L): setChecked() tren QActionGroup EXCLUSIVE KHONG phat
     // triggered() ⇒ setViewMode() chua tung chay, m_fastMode giu nguyen Continuous,
     // nen bai do "mode=Single" that ra van o Continuous (doc view rieng theo tab =
     // gia). Goi thang setViewMode de che do Single duoc test THAT.
     if (m_fastMode != continuous) setViewMode(continuous);

    // Zoom: di thang vao luong onZoomChanged (cung nhu o Zoom Edit nhan Enter).
    // probe-only (--viewprobe, nghiem thu scrollbar 0921): zoomPercent <= 0 => chay DUNG
    // cong thuc nut "Fit Page" o che do Continuous (xem MainWindow.cpp:1282) de chup anh
    // trang thai fit. Khong doi hanh vi san pham.
    if (zoomPercent <= 0.0 && m_fastMode && m_continuousView) {
        auto sz = t->doc->pageSize(t->currentPage);
        if (!sz.isEmpty()) {
            double z = (m_continuousView->viewport()->width() - 40.0) / sz.width();
            m_continuousView->setZoom(qBound(0.1, z, 10.0));
        }
    } else {
        onZoomChanged(zoomPercent / 100.0);
    }
    QCoreApplication::processEvents();

    // Nhay trang qua onPageChanged (xu ly ca 2 che do don/lien tuc)
    int page = qBound(0, page1Based - 1, t->doc->pageCount() - 1);
    onPageChanged(page);
    QCoreApplication::processEvents();

    // Can tam: chuyen toa do TRANG PDF (goc duoi-trai) sang toa do hien thi
    // (PdfCoords::pdfToDisp — dung lai cau hinh da va /Rotate), roi trung tam
    // bang dung co che cuon cua PdfGpuView (centerOnPageRect). Chi o che do don
    // trang — che do lien tuc khong co loai giu duoc vi tri nhu vay (khong dong
    // vao ContinuousView.cpp).
    if (!std::isnan(centerXpt) && !std::isnan(centerYpt) && (continuous || t->view)) {
        // DE 21/12 (muc 2): luong UI KHONG cho khoa PDFium. TryPdfiumLock (0 ms); khong duoc khoa thi
        // hen lai 20 ms (toi da 100 lan ~2 s) roi moi can tam. weak_ptr tranh vong tham chieu.
        auto centerStep = std::make_shared<std::function<void(int)>>();
        std::weak_ptr<std::function<void(int)>> weakStep = centerStep;
        *centerStep = [this, t, continuous, centerXpt, centerYpt, weakStep](int tries) {
            TryPdfiumLock lock(__FILE__, __LINE__);
            if (!lock.held()) {
                if (tries < 100)
                    if (auto s = weakStep.lock())
                        QTimer::singleShot(20, this, [s, tries] { (*s)(tries + 1); });
                return;
            }
            FPDF_PAGE p = FPDF_LoadPage(t->doc->raw(), t->currentPage);
            if (p) {
                double wd = FPDF_GetPageWidth(p);
                double hd = FPDF_GetPageHeight(p);
                int rot = FPDFPage_GetRotation(p);
                const QPointF box = pdfBoxOrigin(p);
                const QPointF disp = pdfToDisp(centerXpt, centerYpt, wd, hd, rot, box.x(), box.y());
                FPDF_ClosePage(p);
                if(continuous && m_continuousView)
                    m_continuousView->centerContentEditPoint(t->currentPage,disp);
                else if(t->view)
                    t->view->centerOnPageRect(QRectF(disp.x() - 1.0, disp.y() - 1.0, 2.0, 2.0));
                QCoreApplication::processEvents();
            }
        };
        (*centerStep)(0);
    }
}

// Probe-only (--viewfast-probe, SPEC_VIEWFAST): nhay toi trang (0-based) qua dung
// duong onPageChanged — cap nhat t->currentPage ca 2 che do don/lien tuc.
void MainWindow::probeSetPage(int page0Based) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    onPageChanged(qBound(0, page0Based, t->doc->pageCount() - 1));
    QCoreApplication::processEvents();
}

// Probe-only (--viewfast-probe): trang dang xem o che do hien tai.
int MainWindow::probeCurrentPage() const {
    if (m_fastMode && m_continuousView) return m_continuousView->currentPage();
    if (auto* t = currentTab()) return t->currentPage;
    return -1;
}

// Probe-only (--viewfast-twodoc-probe): kich hoat tab doc theo chi so — chay qua
// dung QTabWidget::setCurrentIndex de currentChanged -> onTabChanged (setActiveDoc
// + setDocument cho ContinuousView) giong nguoi dung bam tab that su.
void MainWindow::probeActivateTab(int idx) {
    // idx = thu tu tab TAI LIEU: Home/Tools la tab co dinh o dau, cac probe cu danh so tu tai lieu dau tien.
    const int real = probeDocTabIndex(idx);
    if (!m_docTabs || real < 0) return;
    m_docTabs->setCurrentIndex(real);
    QCoreApplication::processEvents();
}

QString MainWindow::probeThumbCounters() const {
    auto* t = currentTab();
    const int pages = (t && t->doc && t->doc->isOpen()) ? t->doc->pageCount() : -1;
    int visible = 0;
    if (t && t->doc && t->doc->isOpen())
        for (int i = 0; i < pages; ++i)
            if (!m_thumbPanel->thumbnailForPage(i).isNull()) ++visible;
    return QStringLiteral("THUMB tab=%1 pages=%2 accepted=%3 rejected=%4 pending=%5 staleDrop=%6 earlyRet=%7 VISIBLE_in_list=%8")
        .arg(m_openDocs.indexOf(t)).arg(pages)
        .arg(m_thumbPanel->debugAcceptedCount())
        .arg(m_thumbPanel->debugRejectedCount())
        .arg(m_thumbPanel->debugPendingCount())
        .arg(m_thumbPanel->debugDroppedCount())
        .arg(m_thumbPanel->debugEarlyReturnCount())
        .arg(visible);
}

void MainWindow::probeResetThumbCounters() {
    if (m_thumbPanel) m_thumbPanel->debugResetCounters();
}

QString MainWindow::probeThumbVerify(int tabIdx, int timeoutMs) {
    probeActivateTab(tabIdx);
    auto* t = currentTab();
    const int pages = (t && t->doc && t->doc->isOpen()) ? t->doc->pageCount() : -1;
    QElapsedTimer et; et.start();
    int vis = 0;
    while (et.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(50);
        vis = 0;
        for (int i = 0; i < pages; ++i)
            if (!m_thumbPanel->thumbnailForPage(i).isNull()) ++vis;
        if (pages > 0 && vis == pages) break;
    }
    const bool ok = (pages > 0 && vis == pages);
    return QStringLiteral("VERIFY tab=%1 pages=%2 VISIBLE=%3 %4")
        .arg(tabIdx).arg(pages).arg(vis).arg(ok ? "OK" : "TIMEOUT");
}

// Probe-only (--contvec-probe): cuon ContinuousView toi trang roi bơm su kien de
// scrollTimer(80ms)/vecBuildTimer(700ms) chay het — dung de nghiem thu Viec A/B/C:
// cuon xuong vai trang roi quay lai trang nang, kiem log that co [torvec] HIT
// thay vi [torvec] SKIP reason=nokey / [cont] paint LOWRES.
void MainWindow::probeContScrollTo(int page) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen() || !m_continuousView) return;
    m_continuousView->scrollToPage(qBound(0, page, t->doc->pageCount() - 1), "probeContScrollTo");
    for (int i = 0; i < 40; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(50);
    }
}

// ── Probe-only: lat trang (--pageflip-bench, SPEC_PERF_DESK_ABOUT phan 1) ─────
// Do thoi gian MỖI lần doi trang tu lúc yeu cầu (onPageChanged) tới lúc pageReady
// (trang ve xong). Chay QUA DUNG duong di nguoi dung: onPageChanged (rot qua
// settle timer + cache + render), khong goi renderer truc tiep. Giu o day vi
// can truy cap currentTab + renderer (pageReady).
void MainWindow::probeFlipBench(int p1, int p2, int loops) {
    // Wait den khi doc da mo xong (openFile chay bat dong bo qua QFutureWatcher).
    auto* tab = currentTab();
    const qint64 openDeadline = QDateTime::currentMSecsSinceEpoch() + 120000;
    while ((!tab || !tab->doc || !tab->doc->isOpen())
           && QDateTime::currentMSecsSinceEpoch() < openDeadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(20);
        tab = currentTab();
    }
    if (!tab || !tab->doc || !tab->doc->isOpen()) {
        fprintf(stdout, "[pageflip] FAIL: document did not open in 120s\n");
        fflush(stdout);
        return;
    }
    const int total = tab->doc->pageCount();
    p1 = qBound(0, p1, total - 1);
    p2 = qBound(0, p2, total - 1);
    if (p1 == p2 || loops <= 0) {
        fprintf(stdout, "[pageflip] FAIL: p1==p2 (hoac loops<=0)\n");
        fflush(stdout);
        return;
    }
    QTextStream out(stdout);
    out << "[pageflip] file=" << QFileInfo(tab->doc->filePath()).fileName().normalized(QString::NormalizationForm_C)
        << " pages=" << total << " p1=" << (p1 + 1) << " p2=" << (p2 + 1)
        << " loops=" << loops << "\n";
    out.flush();

    // Doi pageReady cho DUNG trang target. Day la ham quyet dinh cua bench.
    // Tra ms; -1 neu timeout. Chu y: pageReady co the phat DONG BO trong chinh
    // onPageChanged (cache hit) — phai danh dau fired TRUOC khi loop.exec(), neu
    // goi loop.quit() truoc exec() thi exec() treo vo han. timer timeout chi cam
    // khi ta THUC SU cho.
    auto waitPage = [&](int target, int timeoutMs) -> qint64 {
        QEventLoop loop;
        bool fired = false;
        bool timedOut = false;
        QMetaObject::Connection conn = connect(
            tab->renderer.get(), &PdfRenderer::pageReady, &loop,
            [&](int idx, const QImage&) { if (idx == target) { fired = true; loop.quit(); } });
        // Trang thuan VECTOR khong bao gio phong pageReady (R2 chan raster). Bench
        // phai nghe them pageDisplayed de khong treo vo han tren trang ve bang vector.
        QMetaObject::Connection conn2 = connect(
            this, &MainWindow::pageDisplayed, &loop,
            [&](int idx) { if (idx == target) { fired = true; loop.quit(); } });
        QElapsedTimer timer; timer.start();
        onPageChanged(target);
        if (!fired) {
            QTimer::singleShot(timeoutMs, &loop, [&] { timedOut = true; loop.quit(); });
            loop.exec();
        }
        disconnect(conn);
        disconnect(conn2);
        if (timedOut) return -1;
        return timer.elapsed();
    };

    // Ban dau nhanh den p1 (khong do) de bat dau dung diem.
    if (waitPage(p1, 900000) < 0)
        fprintf(stdout, "[pageflip] WARN: setup flip to p1 timed out\n");
    fflush(stdout);
    // LAM NO render cache cua CA HAI trang (p1 roi p2) — luc do cac lat DO se
    // la cache hit (pageReady ~ngay), thoi gian do tach duoc phan pageHasText
    // dong bo tren luong UI ra khoi phan render (render 2T path duoi llvmpipe
    // mat nhieu phut, lam che at phan can do).
    if (waitPage(p2, 900000) < 0)
        fprintf(stdout, "[pageflip] WARN: warm render of p2 timed out\n");
    fflush(stdout);
    // Quay lai p1 de bat dau chuoi do cho dong nhat (cache hit ca 2 trang).
    if (waitPage(p1, 900000) < 0)
        fprintf(stdout, "[pageflip] WARN: rewind to p1 timed out\n");
    fflush(stdout);

    int cur = p1;
    QVector<qint64> msList;
    for (int i = 0; i < loops; ++i) {
        const int target = (cur == p1) ? p2 : p1;
        const int cached = OcrTextCache::hasTextStatus(
            reinterpret_cast<OcrTextCache::DocHandle>(tab->doc->raw()), target) >= 0 ? 1 : 0;
        const qint64 ms = waitPage(target, 120000);
        cur = target;
        if (ms >= 0) msList.append(ms);
        out << "[pageflip] from=" << (cur == p1 ? p2 : p1) + 1
            << " to=" << cur + 1
            << " ms=" << (ms >= 0 ? QString::number(ms) : QStringLiteral("timeout"))
            << " pageHasTextCached=" << cached << "\n";
        out.flush();
    }

    if (msList.isEmpty()) {
        out << "[pageflip] TONG n=0 (tat ca timeout)\n";
        out.flush();
        return;
    }
    qint64 mn = msList.first(), mx = msList.first();
    double sum = 0;
    for (qint64 v : msList) { mn = qMin(mn, v); mx = qMax(mx, v); sum += v; }
    out << "[pageflip] TONG n=" << msList.size()
        << " min=" << mn << " max=" << mx
        << " mean=" << QString::number(sum / msList.size(), 'f', 1) << "\n";
    out.flush();
}

// Probe-only: chuyen tiep toi ThumbnailPanel::selectTab de --uiprobe chon tab sidebar.
void MainWindow::probeSelectSidebarTab(int id) {
    if (m_thumbPanel) m_thumbPanel->selectTab(id);
}

// 0927 LUOT 4 (VIEC C): nap lai comment cua trang + ep ban ghi vao sidebar
// ngay (khong doi doi qua commentTextEdited cua MainWindow).
void MainWindow::probeRefreshComments(int page) {
    auto* t = currentTab();
    if (!t || !m_thumbPanel) return;
    t->annotCacheValid = false;
    onCommentsRequested();
    refreshCommentsForPage(t, page);
}

// ── Probe hop thoai (--uiprobe-dialog, SPEC_PROBE_DIALOG_FRAMES phan 1) ──
// Mo DUNG hop thoai bang cach kich hoat QAction TUONG UNG tren toolbar (khong
// bom phim, khong gia lap chuot). Hop thoai la cua so rieng + modal (exec) nen
// phai chup tu BEN TRONG vong lap modal bang QTimer::singleShot roi dong lai —
// nguoc lai exec() chan vi main khong thoat duoc.
bool MainWindow::probeDialog(const QString& name, const QString& outDir,
                             QString* errOut, int grabDelayMs) {
    QString actionText;
    if (name == QLatin1String("merge"))      actionText = QLatin1String("Merge PDFs");
    else if (name == QLatin1String("about")) actionText = QLatin1String("About");
    else if (name == QLatin1String("sign"))  actionText = QStringLiteral("Sign PDF…");
    else if (name == QLatin1String("print")) actionText = QLatin1String("Print");
    else {
        if (errOut) *errOut = QStringLiteral("unknown dialog name: ") + name;
        return false;
    }
    QAction* act = nullptr;
    const QList<QAction*> all = findChildren<QAction*>();
    for (auto* a : all) {
        if (a->text() == actionText) { act = a; break; }
    }
    if (!act) {
        if (errOut) *errOut = QStringLiteral("action '") + actionText
                              + QStringLiteral("' khong ton tai tren toolbar");
        return false;
    }
    if (!QDir().mkpath(outDir)) {
        if (errOut) *errOut = QStringLiteral("khong tao duoc ") + outDir;
        return false;
    }
    const QString png = outDir + QLatin1String("/dialog_") + name + QLatin1String(".png");
    const QString txt = outDir + QLatin1String("/dialog_") + name + QLatin1String(".txt");
    const ThemeTokens tokens = m_darkMode ? darkHC() : lightHC();

    // Trang thai dung chung cho lambda chup + doan ket sau trigger(). Dung con
    // tro de neu timer roi muon (tinh huong khong bao gio xay ra voi 4 dialog
    // nay) thi khong truy cap bien stack da huy.
    struct GrabState { bool done = false; bool ok = false; QString err; };
    auto state = std::make_shared<GrabState>();

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, state, png, txt, tokens]() {
        QWidget* dlg = QApplication::activeModalWidget();
        if (!dlg) {
            // Khong co modal (About dung lambda exec, van la modal truoc khi
            // timeout) — phong thu: tim QDialog dang hien trong cac cua so top.
            const QList<QWidget*> tops = QApplication::topLevelWidgets();
            for (auto* tw : tops) {
                if (auto* d = qobject_cast<QDialog*>(tw)) {
                    if (d->isVisible()) { dlg = d; break; }
                }
            }
        }
        if (!dlg) {
            state->err = QStringLiteral("khong tim thay hop thoai modal sau khi kich action");
            state->done = true;
            return;
        }
        QString dump;
        state->ok = UiProbe::snapshot(dlg, png, txt, tokens, m_darkMode, &dump, &state->err);
        // Dong bang reject: tranh kich hoat nut mac dinh nguy hiem
        // (Sign/Print/…). exec() thoát, main tu thoat.
        if (auto* qd = qobject_cast<QDialog*>(dlg)) qd->reject(); else dlg->close();
        state->done = true;
    });
    timer->start(qMax(200, grabDelayMs));

    act->trigger();

    if (!state->done) {   // phong thu: thu hoi timer neu luot khong qua vong modal
        timer->stop();
        timer->deleteLater();
        if (errOut) *errOut = QStringLiteral("khong ket duoc vong lap modal, khong chup duoc");
        return false;
    }
    timer->deleteLater();
    if (!state->ok) {
        if (errOut) *errOut = state->err;
        return false;
    }
    return true;
}

// ── Probe nhieu khung (--uiprobe-frames, SPEC_PROBE_DIALOG_FRAMES phan 2) ──
// Chay kich ban trinh dien CO DINH, moi buoc chup mot khung sau khi cho
// intervalMs de giao dien ve xong. Chi dung API cong khai cua MainWindow
// (probeSelectSidebarTab / onPageChanged / m_darkAct / handleSearchRequest).
int MainWindow::probeFrames(const QString& outDir, int intervalMs) {
    auto* tab = currentTab();
    if (!tab || !tab->doc || !tab->doc->isOpen()) {
        qWarning().noquote() << "[frames] khong co tai lieu dang mo";
        return 0;
    }
    const int pages = tab->doc->pageCount();
    if (!QDir().mkpath(outDir)) {
        qWarning().noquote() << "[frames] khong tao duoc" << outDir;
        return 0;
    }
    QDir dir(outDir);
    int n = 0;
    const auto frame = [&](const QString& tag) {
        const QString png = dir.filePath(
            QStringLiteral("frame_%1.png").arg(n, 3, 10, QLatin1Char('0')));
        const QPixmap pm = grab();
        if (!pm.isNull() && pm.save(png, "PNG"))
            qInfo().noquote() << "[frames]" << tag << png;
        ++n;
        QCoreApplication::processEvents();
    };
    const auto settle = [&]() {
        const int loops = qMax(intervalMs / 50, 1);
        for (int i = 0; i < loops; ++i) {
            QCoreApplication::processEvents();
            QThread::msleep(50);
        }
    };

    // 1. Tab Thumbnails (id 0) — 2 khung de GIF dung lai o dau.
    probeSelectSidebarTab(0);
    settle(); frame(QStringLiteral("thumb-1"));
    settle(); frame(QStringLiteral("thumb-2"));

    // 2. Trang 2, 3, 4 (0-based 1,2,3) — moi trang 1 khung.
    const int targets[] = {1, 2, 3};
    for (int pg : targets) {
        if (pg < pages) {
            onPageChanged(pg);
            settle();
            frame(QStringLiteral("page-%1").arg(pg + 1));
        } else {
            qInfo().noquote() << "[frames] bo qua trang" << (pg + 1)
                              << "(tai lieu chi co" << pages << "trang)";
        }
    }

    // 3. Tab Search (id 4): go san tu "Executive" + chay tim — 2 khung.
    probeSelectSidebarTab(4);
    settle();
    m_thumbPanel->setSearchResults(QStringLiteral("Executive"), {});
    handleSearchRequest(QStringLiteral("Executive"), Qt::CaseInsensitive);
    QCoreApplication::processEvents();
    frame(QStringLiteral("search-typing"));
    // TextSearch chay bat dong bo: cho searchComplete roi moi chup khung ket qua.
    bool searchDone = false;
    QMetaObject::Connection sc = connect(m_textSearch, &TextSearch::searchComplete,
                                         this, [&searchDone](int) { searchDone = true; });
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + 30000;
    while (!searchDone && QDateTime::currentMSecsSinceEpoch() < deadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(20);
    }
    disconnect(sc);
    settle(); frame(QStringLiteral("search-results"));

    // 4. Tab Comments (id 2) — 1 khung.
    probeSelectSidebarTab(2);
    settle(); frame(QStringLiteral("comments"));

    // 5. Tab OCR (id 5) — 2 khung.
    probeSelectSidebarTab(5);
    settle(); frame(QStringLiteral("ocr-1"));
    settle(); frame(QStringLiteral("ocr-2"));

    // 6. Dark mode BAT — 2 khung.
    if (m_darkAct && !m_darkAct->isChecked()) {
        m_darkAct->setChecked(true);
        settle();
    }
    frame(QStringLiteral("dark-on-1"));
    settle(); frame(QStringLiteral("dark-on-2"));

    // 7. Dark mode TAT — 1 khung.
    if (m_darkAct && m_darkAct->isChecked()) {
        m_darkAct->setChecked(false);
        settle();
    }
    frame(QStringLiteral("dark-off"));

    return n;
}

// Probe (--searchnav-test): tim kiem THAT qua TextSearch roi "bam" ket qua thu
// resultIdx1Based qua DUNG tin hieu searchResultSelected — cung duong di nguoi
// dung bam trong SearchPanel. Muon so lieu thuc thi chay khong can cua so.
bool MainWindow::probeSearchNav(bool continuous, double zoomPercent,
                                 const QString& query, int resultIdx1Based, int waitMs) {
     if (m_viewFastAct && m_viewFastAct->isChecked() != continuous) {
         m_viewFastAct->setChecked(continuous);
         QCoreApplication::processEvents();
     }
    onZoomChanged(zoomPercent / 100.0);
    QCoreApplication::processEvents();

    // Cho TextSearch (bat dong bo) tra VE DAY DU: chi "bam" sau khi searchComplete.
    bool done = false;
    QMetaObject::Connection searchDone = connect(
        m_textSearch, &TextSearch::searchComplete, this,
        [&done](int) { done = true; });
    handleSearchRequest(query, Qt::CaseInsensitive);

    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + qMax(5000, waitMs);
    while (!done && QDateTime::currentMSecsSinceEpoch() < deadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(20);
    }
    disconnect(searchDone);
    auto* st = currentTab();
    if (!done || !st || st->searchResults.isEmpty()) {
        qInfo().noquote() << "[searchnav] NO_RESULTS query=" << query;
        return false;
    }
    const int idx = qBound(0, resultIdx1Based - 1, st->searchResults.size() - 1);
    const SearchResult& r = st->searchResults[idx];
    m_thumbPanel->searchResultSelected(r.pageIndex, QList<QRectF>(r.rects.begin(), r.rects.end()));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(50);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return true;
}

// Probe (--searchstate-test, SPEC_SEARCH_STATE_R3): nghiem thu 3 loi trang thai.
// 1) Tim o file A, mo file B → sidebar rong; quay lai A → thay lai dung ket qua
//    cu (khong phai tim lai). 2) O che do lien tuc: scroll qua tung trang co ket
//    qua → log [hl] pages=.. visiblePages=.. drawn=.. (moi trang phai drawn>0).
void MainWindow::probeSearchState(const QString& pathA, const QString& pathB,
                                   const QString& query, bool continuous,
                                   double zoomPercent, int waitMs) {
     if (m_viewFastAct && m_viewFastAct->isChecked() != continuous) {
         m_viewFastAct->setChecked(continuous);
         QCoreApplication::processEvents();
     }
    onZoomChanged(zoomPercent / 100.0);
    QCoreApplication::processEvents();

    // ── Mo file A, tim kiem (duong di that: handleSearchRequest) ──
    openFile(pathA);
    for (int i = 0; i < 60; ++i) { QCoreApplication::processEvents(); QThread::msleep(50); }
    handleSearchRequest(query, Qt::CaseInsensitive);
    bool doneA = false;
    QMetaObject::Connection connA = connect(m_textSearch, &TextSearch::searchComplete,
                                            this, [&doneA](int) { doneA = true; });
    const qint64 deadlineA = QDateTime::currentMSecsSinceEpoch() + qMax(5000, waitMs);
    while (!doneA && QDateTime::currentMSecsSinceEpoch() < deadlineA) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(20);
    }
    disconnect(connA);
    auto* tabA = currentTab();
    const int countA = tabA ? tabA->searchResults.size() : 0;
    qInfo().noquote() << QString("[searchstate] A search: results=%1 sidebar=%2 query='%3'")
        .arg(countA)
        .arg(m_thumbPanel ? m_thumbPanel->probeSearchCount() : -1)
        .arg(tabA ? tabA->searchQuery : QString());

    // ── Mo file B (openFile lam no tro thanh tab hien tai) ──
    openFile(pathB);
    for (int i = 0; i < 60; ++i) { QCoreApplication::processEvents(); QThread::msleep(50); }
    if (m_docTabs && m_docTabs->count() > 1)
        m_docTabs->setCurrentIndex(m_docTabs->count() - 1);
    QCoreApplication::processEvents();
    auto* tabB = currentTab();
    qInfo().noquote() << QString("[searchstate] switch to B: tabResults=%1 sidebar=%2 query='%3'")
        .arg(tabB ? tabB->searchResults.size() : -1)
        .arg(m_thumbPanel ? m_thumbPanel->probeSearchCount() : -1)
        .arg(m_thumbPanel ? m_thumbPanel->probeSearchQuery() : QString());

    // ── Quay lai A: phai thay lai dung ket qua cu ──
    if (m_docTabs && tabA && m_openDocs.contains(tabA) && tabA->view) {
        m_docTabs->setCurrentWidget(tabA->view);
        QCoreApplication::processEvents();
        qInfo().noquote() << QString("[searchstate] back to A: tabResults=%1 sidebar=%2 query='%3'")
            .arg(tabA->searchResults.size())
            .arg(m_thumbPanel ? m_thumbPanel->probeSearchCount() : -1)
            .arg(m_thumbPanel ? m_thumbPanel->probeSearchQuery() : QString());
    }

    // ── Continuous: scroll qua tung trang co ket qua → log [hl] ──
    if (continuous && m_continuousView && tabA && !tabA->searchResults.isEmpty()) {
        QSet<int> resultPages;
        for (const SearchResult& r : tabA->searchResults) resultPages.insert(r.pageIndex);
        QList<int> pages = resultPages.values();
        std::sort(pages.begin(), pages.end());
        for (int pg : pages) {
            m_continuousView->scrollToPage(pg, "probeSearchNav");
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            QThread::msleep(40);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            qInfo().noquote() << QString("[hl-scroll] page=%1 of %2 result pages")
                .arg(pg).arg(pages.size());
        }
    }
}

// ── Snapshot + dump mau (SPEC_PROBE_LOG_SNAPSHOT muc 3) ─────────────────────
// Chup cua so chinh ra PNG, ghi dump mau ra file .txt cung ten VA ra log.
// Chi DO, khong sua mau: pix=<mau diem anh that> lay bang w->grab().
bool MainWindow::probeSnapshot(const QString& pngPath, const QString& txtPath,
                               QString* errOut, int shotTab) {
    const ThemeTokens& t = m_darkMode ? darkHC() : lightHC();
    QString dump, err;
    // Nghiem thu SPEC_OCR_TAB: mo tab OCR (id 5) de dump thay duoc
    // "count sidebarTab=6" + cac nut trong panel OCR visible=1, roi phuc hoi
    // lai tab cu (--uiprobe va Ctrl+Shift+F12 deu dung ham nay).
    const int prevTab = m_thumbPanel ? m_thumbPanel->currentTabIndex() : 0;
    if (m_thumbPanel) {
        m_thumbPanel->selectTab(5);
        QCoreApplication::processEvents();
    }
    if (shotTab >= 0 && m_thumbPanel) {
        m_thumbPanel->selectTab(shotTab);
        QCoreApplication::processEvents();
    }
    const bool ok = UiProbe::snapshot(this, pngPath, txtPath, t, m_darkMode, &dump, &err);
    if (m_thumbPanel) m_thumbPanel->selectTab(prevTab);
    // Dump vao log de doc lai duoc khi khong mo duoc file txt.
    const QStringList lines = dump.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines)
        qInfo().noquote() << "[uiprobe]" << line;
    if (!ok) {
        qWarning().noquote() << "[uiprobe] FAIL" << err;
        if (errOut) *errOut = err;
    }
    return ok;
}

void MainWindow::captureUiSnapshot() {
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString png = QDir::tempPath() + QStringLiteral("/torreader-snap-") + stamp
                        + QStringLiteral(".png");
    const QString txt = QDir::tempPath() + QStringLiteral("/torreader-snap-") + stamp
                        + QStringLiteral(".txt");
    QString err;
    if (probeSnapshot(png, txt, &err))
        // Owner can copy duong dan nay -> hien du 8 giay.
        showToast(QDir::toNativeSeparators(png), 8000);
    else
        showToast("Snapshot failed: " + err, 8000);
}

// ── Search highlight helpers (shared by FindBar + SearchPanel) ─────────────────
void MainWindow::applySearchHighlights(const QList<SearchResult>& results, int currentIdx) {
    auto* t = currentTab();
    if (!t) return;
qDebug().noquote() << "[find] applySearchHighlights mode="
              << (m_fastMode ? "continuous" : "single")
              << "page=" << t->currentPage << "rects=" << results.size() << "currentIdx=" << currentIdx;
     if (m_fastMode && m_continuousView) {
        // Continuous: day TOAN BO ket qua (nhom theo trang) — view chi ve cac
        // trang dang trong vung nhin (xem ContinuousView::paintEvent).
        QHash<int, QList<QRectF>> byPage;
        for (int i = 0; i < results.size(); ++i)
            byPage[results[i].pageIndex].append(results[i].rects);
        int curPage = -1, pageLocalIdx = 0;
        if (currentIdx >= 0 && currentIdx < results.size()) {
            curPage = results[currentIdx].pageIndex;
            // Vong 16 (Z4): truoc day khoi tao -1 roi moi tang → LECH 1 — match DAU
            // tien cua moi trang bi pageLocalIdx=-1 ⇒ khong bao gio to cam o Continuous.
            for (int i = 0; i < currentIdx; ++i)
                if (results[i].pageIndex == curPage) ++pageLocalIdx;
        }
        m_continuousView->setAllHighlights(byPage, curPage, pageLocalIdx);
        if (auto* view = t->view) view->clearHighlights();
    } else {
        // Single-page: chi ket qua cua trang dang xem (giu nguyen cach cu).
        QList<QRectF> pageRects;
        int pageLocalIdx = -1;
        int localCount = 0;
        for (int i = 0; i < results.size(); ++i) {
            if (results[i].pageIndex == t->currentPage) {
                pageRects.append(results[i].rects);
                if (i == currentIdx) pageLocalIdx = localCount;
                ++localCount;
            }
        }
        if (auto* view = t->view) {
            if (pageLocalIdx >= 0)
                view->setHighlights(pageRects, pageLocalIdx);
            else
                view->setHighlights(pageRects);
        }
        if (m_continuousView) m_continuousView->clearAllHighlights();
    }
}

void MainWindow::clearAllSearchHighlights() {
    if (auto* t = currentTab()) {
        if (t->view) t->view->clearHighlights();
    }
    if (m_continuousView) m_continuousView->clearAllHighlights();
}
// 0927 LƯỢT 6: `clearCacheSlot` + nút "Clear cache" ĐÃ BỊ GỠ HẲN (owner: "không
// được có nút clear cache nào nhé, app tắt pdf hay sao phải tự xóa chứ, sao lại
// tạo rác"). Cache không còn đường thủ công nào: tự xoá theo vòng đời tab
// (`TileCacheRegistry::release` + `VectorCache::purgeKey`) + tự dọn mồ côi lúc
// khởi động (`cleanupOrphanTorcache`).

// ── Tab switching / closing ───────────────────────────────────────────────────

void MainWindow::onTabChanged(int) {
    // T16 (GOP 18/12 muc 3): doi tab khi dang giu Space ⇒ huy Space-pan (khong ap cong cu cu len tab moi khi tha Space).
    m_spacePanActive = false;
    updateWelcomeChrome();
    hideNotePopup();
    m_selPage = -1;
    m_selIdx = -1;
    auto* _t = currentTab();
    if (_t && _t->view) _t->view->clearSelectedAnnot();
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
    // Search state: moi tab giu RIENG ket qua (DocTab::searchResults). Chuyen
    // tab thi nap lai cua tab moi — tab khong co thi sidebar rong, khong tim lai.
    if (m_findBar) m_findBar->reset();
    clearAllSearchHighlights();
    auto* t = currentTab();
    // RAM (UX_THAT M10, +21..27%): tab nen giu anh raster/tile cua no mai. Roi tab > 20 s ma khong quay lai
    // thi tra cache anh cua no (dung lai thi dung hinh lai tu .torcache). Chi cache, khong dung toi du lieu/annot.
    // r5: 20 s -> 3 s. M10 r5: moc co dinh 703 -> dinh 1079 MB; moi lan vao tab nang tab truoc con giu cache them 20 s (+167 MB/lan).
    if (m_lastActiveTab && m_lastActiveTab != t && m_openDocs.contains(m_lastActiveTab)) {
        DocTab* prev = m_lastActiveTab; const quint64 ser = prev->serial;
        QTimer::singleShot(1500, this, [this, prev, ser] {   // r8: 3 s -> 1,5 s (M10: mau 2,5 s sau Ctrl+Tab thay tab cu con nong => dinh 1015 MB)
            if (m_openDocs.contains(prev) && prev->serial == ser && prev != currentTab() && prev->renderer) {
                prev->renderer->trimImageCaches();
                prev->renderer->trimIdlePool();   // r7: ledger M10 = 6 doc pool ranh ~239 MB
            }
        });
    }
    m_lastActiveTab = t;
    // LÁT A 09/02: ContinuousView dung chung moi tab → repoint kho visuals VE TAB HIEN
    // HANH moi lan doi/dong tab, ke ca khi KHONG o fastMode (nhan tro, khong render).
    // Ngo le: dong tab hien hanh luc dang Single ⇒ con tro cu tro vao DocTab sap delete.
    if (m_continuousView) m_continuousView->setVisualsStore(t ? &t->visualsCache : nullptr);
    // LÁT B 09/02: kho lớp vector cũng repoint theo tab — ContinuousView dùng chung,
    // con trỏ cũ tro vào DocTab đã giải phóng là UB (kể cả khi đang ở chế độ Single).
    if (m_continuousView) m_continuousView->setVectorStore(t ? &t->vecLayers : nullptr);
    // SUA 2026-08-30: duoi cache uu tien tai lieu KHONG dang xem truoc — bao cho
    // PageCache doc nao la doc cua tab hien tai (doc chua mo xong thi raw() = null).
    PageCache::setActiveDoc(t ? t->doc->raw() : nullptr);
    if (t) {
        // 🔴 LƯỢT 33e (mục 3 — reviewer lỗi 3): tab vừa THÀNH HIỆN HÀNH phải xóa cờ
        // stopScan nó mang lúc còn nền (cờ MỘT CHIỀU — syncThumbnailPools đặt cho mọi
        // tab nền). Không xóa ⇒ mọi quyết định "nhường" sau này của tab đọc cờ cũ.
        // Chỉ xóa khi scan cũ ĐÃ xong: scan còn in-flight thì để nó tự dừng —
        // finished handler đọc scanStopped() đặt annotCacheValid rồi spawn lại (mục 2).
        if (t->annotMgr && !t->annotScanInFlight) t->annotMgr->resetScan();
        // Nap lai danh sach + truy van cua tab nay vao sidebar (rong thi de trong).
        if (m_thumbPanel)
            m_thumbPanel->setSearchResults(t->searchQuery, t->searchResults);
        if (!t->searchResults.isEmpty())
            applySearchHighlights(t->searchResults, t->searchCurrentIdx);
        // Only sync sidebar if the document is already open.
        // If it's still loading (async), the watcher's finished callback will call
        // syncSidebarToTab once the load completes. Calling it here with an unopened
        // doc poisons the setDocument early-return check and leaves lists empty.
        if (t->doc->isOpen())
            syncSidebarToTab(m_openDocs.indexOf(t));
        else
            m_thumbPanel->clearThumbnails();
        if (m_thumbPanel && m_thumbPanel->isCommentsTabVisible())
            onCommentsRequested();
        {
            QString nm = QFileInfo(t->originalPath.isEmpty()
                                   ? t->doc->filePath() : t->originalPath).fileName()
                                  .normalized(QString::NormalizationForm_C);
            setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION) + trBuildStamp() + " — " + QString(t->dirty ? "● " : "") + nm);
        }
        updateStatusPaper();
        if (m_zoomCombo) {
            QSignalBlocker zb(m_zoomCombo);
            m_zoomCombo->setCurrentText(QString::number(qRound(t->zoom * 100)) + "%");
        }
        updatePageIndicator();
        // Moi tab co view rieng → dong bo nut Select theo tool cua tab hien tai.
        if (m_selectTextAct && t->view)
            m_selectTextAct->setChecked(t->view->tool() == PdfGpuView::ViewTool::SelectText);
        // Dong bo tool xuong ContinuousView (view dung chung) theo tool cua tab.
        if (m_continuousView && t->view)
            m_continuousView->setTool(t->view->tool());
        if (t->view) syncCommentBar(static_cast<int>(t->view->tool()));
        // ── Vector overlay: show existing layer for this tab's current page ──
        // LÁT B 09/02: kho chung khoa theo trang -> lay dung trang hien hanh, khong con
        // chot "layer->pageIndex()==currentPage" (mau hien cua ki mot slot).
        setTabVectorLayer(t, t->vecLayers.value(t->currentPage), t->currentPage);
        // GIAO-DIEN-ADOBE (R5, ton dong 20 vong): ve tab tep tu Home/Tools phai HIEN LAI
        // ContinuousView (apply an no khi roi sang tab co dinh). Truoc day co nay bi tieu thu ngay
        // trong lan bam Home/Tools (duoi cung ham) nen khi quay lai khong ai hien lai => nguoi dung
        // thay PdfGpuView cua tab o zoom cu (nho, mo, label van 100%). Phai hien TRUOC setDocument.
        const bool fromFixed = m_lastTabWasFixed;
        if (m_lastTabWasFixed) { applyWelcomeVisibility(); m_lastTabWasFixed = false; }
        if (m_fastMode && m_continuousView && t->doc->isOpen()) {
            // Ve tu Home/Tools: giu dung zoom dang xem, khong tu vua lai theo trang (vd 100% -> 47%).
            if (fromFixed) t->autoFitZoom = -1.0;
            // GOC1: use user's zoom, not kFullRenderMaxPx
            qDebug() << "[perf] cont tabChanged fast mode zoom=" << t->zoom;
            // 🔴 LƯỢT 33b (L): setDocument LUON reset cuon ve dinh (value=0) va xoa anh
            // ⇒ quay lai tab bi NHAY VE TRANG 1 + vung xem TRANG. Doc offset THAT cua tab
            // TRUOC setDocument (setDocument + hen gio pageChanged co the ghi de no),
            // setDocument (lay layout theo zoom cua tab), roi khoi phuc DUNG offset +
            // xin anh cac trang hien ngay.
            // Vong 18 (Z4): DAO THU TU — setDocument truoc, setZoom(t->zoom) + khoi
            // phuc cuon SAU (setDocument fast-path khoi phuc trang thai view cu ke ca
            // zoom; setZoom chay truoc bi ghi de — xem YEU_CAU_Z2 muc loi 2).
            const int restoreY = t->contPosSaved ? t->contScrollY : 0;
            m_continuousView->setDocument(t->doc.get(), t->renderer.get(), &t->visualsCache, &t->vecLayers);
            m_continuousView->setZoom(t->zoom);
            m_continuousView->restoreScrollY(restoreY);
            if (t->annotMgr) refreshAnnotVisuals(t, t->currentPage);
        } else if (!m_fastMode && t->view && t->doc->isOpen()) {
            // 🔴 LƯỢT 33b (L): o che do Single moi tab co PdfGpuView rieng, no GIU trang
            // cua no — nhung khi quay lai tab lan DAU sau mot giai o Continuous, view co
            // the con o trang cu (0). Ép view ve DUNG trang da luu, giu zoom cua tab,
            // va xin anh ngay neu chua co (khong de TRANG). KHONG di qua onPageChanged
            // (no dung trang = ghi decurrentPage/vecGen khong can thiet).
            const int want = qBound(0, t->currentPage, t->doc->pageCount() - 1);
            // Background cancellation can leave this same page without a completed image.
            if (t->view->currentPage() != want
                || (!t->view->hasImage() && !baseIsVector(t, want))) {
                // View giu nguyen zoom cua no (widget ton tai theo tab) — KHONG setZoom
                // (no phat zoomChanged → onZoomChanged → requestPage khong can).
                const QImage cached = t->renderer ? t->renderer->bestCachedForPage(want) : QImage();
                const QSizeF sz = t->doc->pageSize(want);
                if (!cached.isNull()) {
                    t->view->setPage(want, cached, sz);
                    t->view->setPageBoxOrigin(t->doc->pageBoxOriginCached(want));
                } else {
                    t->view->setPendingPage(want, sz);
                    t->view->setPageBoxOrigin(t->doc->pageBoxOriginCached(want));
                    if (t->renderer) t->renderer->requestPage(want, t->zoom);
                }
            }
            // 🔴 LƯỢT 33e (mục 1 — reviewer lỗi 1): khi tab thành hiện hành PHẢI quét
            // lại trang hiển thị. Kết quả BO (tab nền lúc trước) không còn bị cache,
            // nhưng cache cũng không có dữ liệu ⇒ cache miss ⇒ rescan ở đây dựng lại
            // markup. Nhánh fastMode đã gọi refreshAnnotVisuals sau setDocument (:6417
            // cũ); Single không có đường nào gọi khi quay tab ⇒ thêm ở đây.
            if (t->annotMgr) refreshAnnotVisuals(t, want);
        }
} else {
         // B1 (verifier vong 14): current = Home/Tools.
         //  - KHONG con tai lieu nao: man chao that — reset nhu cu.
         //  - Con tai lieu (dang xem Home/Tools): GIU panel trai/phai + tieu de +
         //    khong chip "Open a PDF" (tai lieu van mo, quay lai tab tep la xong).
         if (m_openDocs.isEmpty()) {
             syncSidebarToTab(-1);
             setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION) + trBuildStamp());
             showToast("Open a PDF to get started");
             if (m_fastMode && m_continuousView) {
                 m_continuousView->clearDocument();
                 m_continuousView->setVectorCacheKey(QString(), 0);
             }
         }
         // LƯỢT 35: tab co dinh dang hien hanh → an ContinuousView, hien noi dung
         // trang Home/Tools. Day la hook trung tam — moi duong dong het tab
         // deu quy ve day qua currentChanged.
         if (m_homePage && m_docTabs->currentWidget() == m_homePage) {
             m_homePage->setFileOpen(!m_openDocs.isEmpty());   // vong 16: an thuoc ke khi co tep
             m_homePage->rebuild();   // B1: nap lai danh sach Recent (mo tep moi se them vao)
         }
         // DB-GD v9: o Home/Tools khong co tai lieu hien hanh ⇒ nut trang/zoom/chon/tay/in... khong tac dung gi.
         // Lam mo (disabled) + o zoom/so trang hien '–' thay vi de sang nhu bam duoc (quy tac 'khong nut gia').
         // Quay lai tab tep: nhanh `if (t)` o tren goi updatePageIndicator() + dat lai zoom ⇒ bat lai.
         updatePageIndicator();
         if (m_zoomCombo) {
             QSignalBlocker zb(m_zoomCombo);
             m_zoomCombo->setCurrentText(QStringLiteral("\u2013"));
         }
         // Roi tab tep sang Home/Tools: luu vi tri cuon THAT (chi luu khi doi trang, nen cuon trong trang bi mat).
         if (!m_lastTabWasFixed && m_fastMode && m_continuousView)
             for (auto* d : m_openDocs)
                 if (d->doc.get() == m_continuousView->document()) { d->contScrollY = m_continuousView->scrollY(); d->contPosSaved = true; }
         m_lastTabWasFixed = true;   // vong 17: roi tab co dinh moi can khoi phuc chieu cao
         applyWelcomeVisibility();
     }
    // B1 (vong 16) — VONG 17 bisect (verifier vong 16 "mo tep nhay giua tai lieu"):
    // tam TAT goi applyWelcomeVisibility moi chuyen tab. Thay bang: CHI goi khi
    // VUA roi khoi tab co dinh (m_lastTabWasFixed) — muc dich goc chi la khoi phuc
    // chieu cao docTabs, khong đụng lan mo tep/tab thuong.
    if (t && m_lastTabWasFixed) { applyWelcomeVisibility(); m_lastTabWasFixed = false; }   // R5: chi tieu thu khi da ve tab tep
     syncThumbnailPoolsToActiveTab();
     updateUndoActions();
}

void MainWindow::onCommentsRequested() {
    // 0927 LƯỢT 10 (--no-annotscan): KHONG quet TOAN TAI LIEU (loadAllStreaming).
    if (trNoAnnotScan()) return;
    auto* t = currentTab();
    if (!t || !t->annotMgr || !t->doc || !t->doc->isOpen()) {
        // DE 26/12 15h09 (muc 3): chuyen sang tab khong co du lieu quet khi scan tab cu con "Loading"
        // ⇒ khong duoc de dong "Loading comments…" con sot tren bang Comments. Xoa ve danh sach rong.
        if (m_thumbPanel) m_thumbPanel->setComments({});
        return;
    }
    if (t->annotCacheValid) {
        m_thumbPanel->setComments(t->annotCache);
        return;
    }
    if (t->annotScanInFlight) {
        // 🔴 LƯỢT 33e (mục 2 — reviewer lỗi 2): scan cũ còn in-flight (thường là bị
        // stopScan cắt giữa chừng lúc tab còn nền) ⇒ bỏ qua nhưng ĐÁNH DẤU cần quét
        // lại — finished handler sẽ tự spawn khi nó dừng. Không đánh dấu ⇒
        // annotCacheValid=false mà không ai yêu cầu quét lại ⇒ panel Comments của tab
        // hiện hành trống vĩnh viễn.
        if (!t->annotCacheValid) t->annotRescanWanted = true;
        qDebug().noquote() << "[comments] FULL scan skipped (already in flight)"
                           << "canQuetLai=" << (t->annotRescanWanted ? 1 : 0);
        return;
    }

    int pageCount = t->doc->pageCount();
    int startPage = qBound(0, t->currentPage, pageCount - 1);
    auto* mgr = t->annotMgr.get();
    t->annotScanInFlight = true;
    t->annotCache.clear();
    t->annotCacheValid = false;

    qDebug().noquote() << "[comments] FULL scan start pages=" << pageCount
             << "startPage=" << startPage;
    m_thumbPanel->setCommentsLoading(true);

    qint64 scanStartMs = QDateTime::currentMSecsSinceEpoch();

    auto* watcher = new QFutureWatcher<void>(this);

    // Throttle timer: limit UI updates to ~7/sec during streaming scan
    auto* throttleTimer = new QTimer(this);
    throttleTimer->setSingleShot(true);

    QMetaObject::Connection pageConn;
    // Connect streaming signal — disconnected explicitly in finished
    pageConn = connect(mgr, &AnnotationManager::pageAnnotsLoaded, this,
            [this, t, throttleTimer, s = t->serial](int pageIndex, QList<AnnotInfo> annots) {
        if (!tabAlive(t, s)) return;   // 🔴 L22b: đảo lại — return khi tab CHẾT
        if (annots.isEmpty()) return;

        qDebug().noquote() << "[comments] recv page=" << pageIndex
                 << "n=" << annots.size()
                 << "cacheSize=" << t->annotCache.size();

        // Remove any stale entries for this page (shouldn't happen in practice)
        for (int i = t->annotCache.size() - 1; i >= 0; --i)
            if (t->annotCache[i].pageIndex == pageIndex)
                t->annotCache.removeAt(i);

        // Insert in page-ascending order (same logic as refreshCommentsForPage)
        int insertPos = 0;
        for (int i = 0; i < t->annotCache.size(); ++i) {
            if (t->annotCache[i].pageIndex >= pageIndex) break;
            insertPos = i + 1;
        }
        for (const auto& info : annots)
            t->annotCache.insert(insertPos++, info);

        // Throttle: reset timer so setComments runs at most ~7×/sec
        if (t == currentTab() && m_thumbPanel && m_thumbPanel->isCommentsTabVisible()) {
            if (!throttleTimer->isActive())
                throttleTimer->start(150);
        }
    });

    // Connect scan progress to panel (updates placeholder text until first real results)
    QMetaObject::Connection progressConn;
    progressConn = connect(mgr, &AnnotationManager::scanProgress, this,
            [this, t, s = t->serial](int scanned, int total) {
        if (!tabAlive(t, s)) return;   // 🔴 L22b: return khi tab CHẾT
        if (t == currentTab() && m_thumbPanel)
            m_thumbPanel->setCommentsProgress(scanned, total);
    });

    // Timer fires: push accumulated results to panel
    connect(throttleTimer, &QTimer::timeout, this, [this, t, s = t->serial]() {
        if (!tabAlive(t, s)) return;   // 🔴 L22b: return khi tab CHẾT
        if (t == currentTab() && m_thumbPanel)
            m_thumbPanel->setComments(t->annotCache);
    });

    connect(watcher, &QFutureWatcher<void>::finished, this,
            [this, watcher, t, throttleTimer, scanStartMs, pageConn, progressConn]() {
        disconnect(pageConn);
        disconnect(progressConn);
        watcher->deleteLater();
        if (m_openDocs.indexOf(t) < 0) return;

        throttleTimer->stop();
        // 🔴 LƯỢT 33d (mục 1): scan bị hủy giữa chừng (tab nền — stopScan/tab-nen)
        // KHÔNG được đánh dấu cache hoàn chỉnh; để valid=false ⇒ lần tab thành
        // hiện hành, onCommentsRequested sẽ quét tiếp từ đầu.
        t->annotCacheValid = !(t->annotMgr && t->annotMgr->scanStopped());
        t->annotScanInFlight = false;

        qDebug().noquote() << "[comments] scan DONE cacheSize=" << t->annotCache.size()
                 << "valid=" << t->annotCacheValid;

        if (t == currentTab()) {
            m_thumbPanel->setComments(t->annotCache);
            qint64 ms = QDateTime::currentMSecsSinceEpoch() - scanStartMs;
            qDebug().noquote() << "[comments] FULL scan done pages=" << t->doc->pageCount()
                     << "found=" << t->annotCache.size() << "ms=" << ms;
        }
        // 🔴 LƯỢT 33e (mục 2): tab thành hiện hành LÚC scan cũ còn chạy ⇒
        // annotRescanWanted được đặt (onTabChanged/onCommentsRequested). Scan cũ giờ
        // đã dừng thật — spawn lại từ đầu nếu kết quả bị hủy giữa chừng.
        if (t->annotRescanWanted) {
            t->annotRescanWanted = false;
            if (t == currentTab() && !t->annotCacheValid && m_thumbPanel
                && m_thumbPanel->isCommentsTabVisible()) {
                qDebug().noquote() << "[comments] scan bo-huy — QUET LAI theo co canQuetLai";
                onCommentsRequested();
            }
        }
    });

    mgr->resetScan();
    // 🔴 0928 LƯỢT 14: token sổ việc nền — loadAllStreaming() mượn trang của doc
    // qua PageCache. shutdownTab đã waitForFinished() future này, nhưng token
    // làm nổi bật nó trong `[dongdoc] cho vec=<n>` và là hàng rào cuối nếu
    // waitForFinished bị bỏ qua. LƯỢT 22: đăng ký LÚC SPAWN (UI thread) để
    // beginClose thấy cả lúc task còn xếp hàng.
    trdoc::Task task(mgr ? mgr->document() : nullptr, "annotScan");
    t->annotScanFuture = QtConcurrent::run([mgr, pageCount, startPage,
                                           task = std::move(task)]() {
        mgr->loadAllStreaming(pageCount, startPage);
    });
    watcher->setFuture(t->annotScanFuture);
    t->addBgWait(t->annotScanFuture);   // L22/L22b
}

void MainWindow::onTabClose(int idx) {
    QWidget* w = m_docTabs->widget(idx);
    for (int i = 0; i < m_openDocs.size(); ++i) {
        if (m_openDocs[i]->view != w) continue;
        DocTab* t = m_openDocs[i];

        if (deferForMarkup(t, [this, t] { onTabClose(m_docTabs->indexOf(t->view)); })) return;

        if (m_contentEditCloseGuard && !m_contentEditCloseGuard(t->serial)) return;

        // Warn about unsaved in-memory edits before discarding them.
        if (t->dirty) {
            m_docTabs->setCurrentIndex(idx);
            auto r = QMessageBox::question(this, "Unsaved Changes",
                QString("Do you want to save changes to \"%1\"?")
                    .arg(QFileInfo(t->originalPath).fileName().normalized(QString::NormalizationForm_C)),
                QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
                QMessageBox::Yes);
            if (r == QMessageBox::Cancel) return;
            if (r == QMessageBox::Yes) {
                onSaveFile();
                if (t->dirty) return; // save failed / Save As cancelled → keep open
            }
        }
        // 🔴 P3 (0921): dọn sidecar "backup rồi xoá" của mọi mục undo/redo trước khi tab chết.
        for (const auto& ue : t->undoStack) dropUndoSidecar(ue);
        for (const auto& ue : t->redoStack) dropUndoSidecar(ue);
        // 0903: dung + CHO worker thumbnail thoat HET truoc khi UI cham PDFium
        // (clearCache, dong view, mo tab Welcome) — dong cua so dua gay văng pdfium.dll.
        // 0927 M2: pool hien dung CHUNG doi tuong cache cua tab (khong con mo rieng) —
        // `stopThumbPool()` = w->stop(); w->wait() (CHO HET task ghi nen thumbnail vao
        // .torcache) roi nha shared_ptr; nho do ma moi nha het handle tren file.
        // 0927 M5: do tre — `poolMs` la phan stop() + wait() tren UI thread (thu do
        // worker co thoat nhanh giua lat render), `ms` la ca phan dung pool + xoa dem.
        // UX_THAT (dong tab, 8 lan 199-494 ms tren Windows #2): stop()+wait() worker thumbnail dang LoadPage
        // (~300 ms, khong ngat duoc) chan UI. Nay UI chi XIN dung (khong chan); closeJob nen cho luong thoat
        // roi finished-handler (UI) goi stopThumbPool (tuc thi) + nha dem dia nhu cu — cung thu tu, chi doi cho.
        if (t->thumbPool) t->thumbPool->requestStop();


        // Working-copy temp to clean up after the tab is gone (if any).
        // 🔴 0928 LƯỢT 21: DỜI tính `filePath()` vào closeJob, SAU waitForFinished —
        // `m_filePath` do open() (luồng nền) ghi ở dòng cuối; đọc trên UI thread
        // trong lúc open còn chạy là data race trên QString.

        // 0927 LƯỢT 8: bỏ hết khối tự chế thứ tự ở đây — `onTabClose` và
        // `~MainWindow` giờ dùng CHUNG `shutdownTab()` (huỷ render → chờ pool có
        // hạn → đóng heavyPrivPage/TextSelection → gỡ khỏi m_openDocs). Trước đây
        // đường đóng tab thiếu bước chờ annot (chuyển xuống job nền ⇒ tài liệu có
        // thể bị phá trong lúc `loadAllStreaming` còn chạy) và đường thoát app thì
        // thiếu bước huỷ render.
        if (m_navDeferTab == t) { m_navDeferTab = nullptr; m_navDeferPage = -1; }
        // 🔴 0928 LƯỢT 16 — đóng tab KHÔNG được chờ khoá của tab khác (log r8:
        // closeHandlePool chờ MEP thumbnail giữ khoá 2,9 s ⇒ cửa sổ UAF mở toang
        // 3 s). Đóng băng MỌI pool (kể cả tab sẽ thành hiện hành sau removeTab)
        // cho tới khi `delete t` dưới nền xong — closeJob.finished gọi lại sync.
        // 🔴 LƯỢT 16b — (1) bool → bộ đếm: hai tab đóng liên tiếp, job A xong
        // trước không được mở băng khi job B còn chạy; (2) gọi sync NGAY ở đây,
        // TRƯỚC shutdownTab: đóng tab nền có index > current thì removeTab không
        // nổ currentChanged ⇒ không được trông chờ đường removeTab→onTabChanged,
        // và teardown trên luồng UI phải chạy khi pool đã băng.
        ++m_thumbCloseJobs;
        syncThumbnailPoolsToActiveTab();
        m_openDocs.removeAt(i);
        // 🔴 0928 LƯỢT 26 (VIỆC 2): UI chỉ chờ render dừng 300 ms, và KHÔNG chạm
        // PDFium nữa (tail dời xuống closeJob dưới) — phần còn lại do nền lo
        // (delete t → ~PdfRenderer::waitIdle + beginClose token).
        // LƯỢT 37 (mục C): waitBgOnUi=false ⇒ bgWaits KHÔNG chặn UI; closeJob dưới chờ
        // chúng ở nền trước khi shutdownHeavy/doc->close. UI chỉ còn cho-annot + cho-render.
        // UX gate 28/10: dong tab 3FL treo UI 260-560 ms tren Windows (cho-render 81-235 ms) => tran 60 ms; phan con lai closeJob nen lo (xem tren).
        shutdownTab(t, "dongTab", 20, /*pdfiumTailOnUi=*/false, /*waitBgOnUi=*/false);

        // 🔴 0928 LƯỢT 20 (dump TorReader_r8.exe.32120, PDB r8): shutdownTab mới ngắt
        // pageReadyConn/scrollConn. t->renderer/t->annotMgr/t->annotLayer/t->thumbPool
        // vẫn SỐNG — chúng chỉ chết ở `delete t` chạy nền (closeJob dưới) — và vẫn phát
        // pagePartial/pageReady/continuousPageReady/objectCountReady/annotationAdded/
        // pageContentChanged vào các lambda nối với `this` bắt `tab`; những lambda đó
        // dereference tab->view vừa bị `delete` ngay dưới ⇒ AV đọc NULL+0x23c ở
        // PdfGpuView::showPartial (PdfGpuView.cpp:952). NGắt MỌI kết nối từ các QObject
        // của tab tới MainWindow TRƯỚC khi đụng t->view. (tab->view không cần ngắt:
        // `delete t->view` tự gỡ kết nối của nó. Event đã post vào queue TRƯỚC khi
        // disconnect vẫn tới — chốt m_openDocs.contains(tab) trong từng lambda là
        // lưới cuối.)
        // 🔴🔴 0928 LƯỢT 22 (reviewer mục 4): bản L20 chỉ ngắt CÓ HƯỚNG vào `this`.
        // ~QObject của renderer/annotMgr/annotLayer/thumbPool chạy TRÊN LUỒNG NỀN
        // (closeJob `delete t`) sẽ sửa danh sách sender/receiver của MỌI đối tượng
        // còn sống nó từng nối — ContinuousView (nối continuousPageReady/regionReady/
        // requestRegion — ContinuousView.cpp:414) và ThumbnailPanel (nối pool
        // thumbnailReady, nhận con trỏ renderer/pool) — trong lúc luồng UI đang
        // connect/new. Data race trên danh sách children/sender = crash cùng họ.
        // SỬA: ngắt HAI CHIỀU (mọi sender→object và object→mọi receiver) NGAY ĐÂY,
        // trên luồng UI, TRƯỚC khi closeJob được phép chạy `delete t`. Sau lệnh này
        // ~QObject nền không còn đụng đối tượng sống nào nữa.
        // 🔴 LƯỢT 22b (reviewer mục 2): disconnect KHÔNG gỡ được sự kiện ĐÃ POST.
        // Renderer có con QFutureWatcher(this) + invokeMethod Queued — events đó
        // nằm trong hàng đợi UI, còn ~PdfRenderer chạy ở nền (closeJob dưới).
        // prepareForClose dọn trên UI: cờ closing + xoá watcher + removePostedEvents.
        if (t->renderer) t->renderer->prepareForClose();
        for (QObject* o : { static_cast<QObject*>(t->renderer ? t->renderer.get() : nullptr),
                            static_cast<QObject*>(t->annotMgr  ? t->annotMgr.get()  : nullptr),
                            static_cast<QObject*>(t->annotLayer? t->annotLayer.get(): nullptr),
                            static_cast<QObject*>(t->thumbPool ? t->thumbPool.get() : nullptr) }) {
            if (!o) continue;
            QObject::disconnect(o, nullptr, nullptr, nullptr);   // o là sender
            // NGHIEM THU 1.1: dong "disconnect(nullptr, nullptr, o, nullptr)" truoc day KHONG lam gi (Qt cam
            // sender = nullptr: chi in `[W] QObject::disconnect: Unexpected nullptr parameter` moi lan dong tab).
        }
        // 🔴 LƯỢT 22 (reviewer mục 5): ContinuousView/ThumbnailPanel còn GIỮ CON TRỎ
        // renderer/pool của tab đang đóng. ContinuousView chỉ được setDocument lại
        // khi fastMode (6155) ⇒ đóng tab hiện hành lúc ở Single để lại con trỏ treo.
        if (m_continuousView && t->renderer && m_continuousView->isUsingRenderer(t->renderer.get()))
            m_continuousView->clearDocument();   // null doc+renderer, ngắt kết nối của nó

        m_docTabs->removeTab(idx);
        delete t->view;
        t->view = nullptr;
        if (m_openDocs.isEmpty()) {
            // B1: Home/Tools la tab co dinh — quay ve Home, khong them tab chao moi.
            if (m_homePage) { m_docTabs->setCurrentWidget(m_homePage); updateWelcomeChrome(); }
            else addWelcomeTab();
            m_thumbPanel->clearThumbnails();
            setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION) + trBuildStamp());
        }
        // 🔴🔴 0929 LƯỢT 33h (thay "delete t chạy nền" — chính là gốc crash r33g):
        // nền CHỈ làm phần nặng KHÔNG-QObject (shutdownHeavy + doc->close); `delete t`
        // (phần QObject, affinity UI) quay về UI ở finished handler. PDFium đã xong
        // một phần trong shutdownTab() ở trên.
        auto* closeJob = new QFutureWatcher<void>(qApp);
        // DE 29/12 E12 (b): ~MainWindow phải chờ future này (xem ~MainWindow).
        m_closeJobFutures.removeIf([](const QFuture<void>& f) { return f.isFinished(); });
        // 🔴 0928 LƯỢT 16: `delete t` xong mới mở băng thumbnail cho tab hiện hành —
        // tránh đúng cảnh log r8: main vừa đổi tab xong là MEP thumbnail giành lại
        // khoá, trong lúc luồng nền còn FPDF_CloseDocument 12 handle của tab vừa đóng.
        // 🔴 LƯỢT 16b — --bộ đếm (mở băng chỉ khi closeJob CUỐI cùng xong) và dùng
        // `this` làm context: lambda gắn vào `this` tự ngắt khi MainWindow chết,
        // closeJob (con của qApp) không đảm bảo điều đó.
        QObject::connect(closeJob, &QFutureWatcher<void>::finished, this, [this, t]{
            // UX_THAT (dong tab): luong thumbnail da dung (closeJob da cho) ⇒ close() + nha dem dia tuc thi, dung thu tu cu.
            QElapsedTimer tcTimer;
            tcTimer.start();
            stopThumbPool(t);
            const qint64 poolMs = tcTimer.elapsed();
            // Close and remove tile cache file for this tab.
            // 0927 M1/M2: qua REGISTRY — no dem so tab dung, chi xoa file khi tab CUOI
            // cung roi (va no nha QLockFile + xoa .lock luon trong closeAndRemove).
            if (t->tileCache) {
                const auto rel = TileCacheRegistry::release(t->tileCache, "dongTab");
                // 🔴 LƯỢT 31 (A2 — reviewer bắt): GIU file (mac dinh, dong tab) khong
                // con bi ghi nham "XOA ok=0 ... khongCoTrongRegistry". `kept` phan biet
                // "giu co chu dich" voi "xoa that bai".
                if (rel.kept)
                    qDebug().noquote() << QString("[torcache] GIU ok=1 %1 ly do=dongTab (giu file)")
                                              .arg(rel.path);
                else if (rel.removed)
                    qDebug().noquote() << QString("[torcache] XOA ok=1 %1 ly do=dongTab loi=")
                                             .arg(rel.path);
                else
                    qDebug().noquote() << QString("[torcache] XOA ok=0 %1 ly do=dongTab loi=%2")
                                             .arg(rel.path)
                                             .arg(rel.stillUsed > 0
                                                  ? QStringLiteral("conTab=%1").arg(rel.stillUsed)
                                                  : (rel.error.isEmpty() ? QStringLiteral("khongCoTrongRegistry")
                                                                        : rel.error));
            }
            qDebug().noquote() << QString("[torcache] dongTab ms=%1 poolMs=%2").arg(tcTimer.elapsed()).arg(poolMs);
            // 🔴🔴 0929 LƯỢT 33h (dump r33g): mọi QObject của DocTab (renderer/annotMgr/
            // annotLayer/thumbPool) có affinity LUỒNG UI ⇒ PHẢI chết TRÊN UI. Nền đã làm
            // xong phần nặng KHÔNG-QObject (shutdownHeavy + doc->close). removePostedEvents
            // cho obj + MỌI CON ngay trước delete: Qt gỡ QMetaCallEvent đã post (vd
            // pageObjectCount queue) trên ĐÚNG luồng sở hữu queue ⇒ ~QObject không còn đua
            // với luồng UI đang giao event (UAF đọc 0x8 ở setPageObjectCount).
            for (QObject* o : { static_cast<QObject*>(t->renderer.get()),
                                static_cast<QObject*>(t->annotMgr.get()),
                                static_cast<QObject*>(t->annotLayer.get()),
                                static_cast<QObject*>(t->thumbPool.get()) }) {
                if (!o) continue;
                QCoreApplication::removePostedEvents(o);
                for (QObject* c : o->findChildren<QObject*>())
                    QCoreApplication::removePostedEvents(c);
            }
            delete t;   // ~PdfRenderer/~AnnotationManager gọi lại shutdownHeavy → no-op ⇒ UI không đứng
            --m_thumbCloseJobs;
            syncThumbnailPoolsToActiveTab();
            if (heapCompactOnClose()) compactAllHeaps();
        });
        QObject::connect(closeJob, &QFutureWatcher<void>::finished,
                         closeJob, &QObject::deleteLater);
        closeJob->setFuture(QtConcurrent::run([t]() mutable {
             // 🔴 0928 LƯỢT 21 (dump 32832): open() còn chạy trên pool ⇒ CHỜ nó xong
             // HẲN mới đụng doc. waitForFinished ở ĐÂY (luồng nền), không phải UI.
             if (t->thumbPool) t->thumbPool->waitStopped();   // UX_THAT: cho luong thumbnail thoat o NEN (truoc moi dong PDFium)
             if (t->openFuture.isValid()) t->openFuture.waitForFinished();
             // 🔴 LƯỢT 37 (mục C): bgWaits rời UI xuống ĐÂY — mọi QtConcurrent của tab
             // (annot/visual/region/fgn/translate) phải xong TRƯỚC shutdownHeavy (làm
             // PageCache::forgetDocument) + doc->close, nhưng KHÔNG trên UI (đó chính là
             // 1,68 s đứng hình). Task chỉ đọc doc/annotMgr (còn sống tới `delete t` ở
             // finished handler sau job này) ⇒ chờ ở nền là đúng thứ tự "xong-hẵng-đóng".
             for (auto& w : t->bgWaits) w.wait();
            // 🔴 0928 LƯỢT 26 (VIỆC 2): tail PDFium chạy Ở ĐÂY — sau open(), TRƯỚC teardown.
            closeHeavyPriv(t);
            if (t->doc) TextSelection::closeDocument(t->doc->raw());
            const QString workingTmp = (t->doc->filePath() != t->originalPath)
                                       ? t->doc->filePath() : QString();
            // 🔴🔴 0929 LƯỢT 33h: CHỈ phần nặng KHÔNG-QObject chạy ở nền:
            //   • renderer->shutdownHeavy() = huỷ + chờ pool + đóng 12 doc pool (mutex/atomic/
            //     QThreadPool, không đụng event queue) ⇒ ~PdfRenderer trên UI sau đó là no-op.
            //   • annotMgr->shutdownHeavy() = flush pending gen + PageCache::forgetDocument(m_doc)
            //     — PHẠM VI CHẠM doc ⇒ chạy TRƯỚC doc->close().
            //   • doc->close() = FPDF_CloseDocument doc chính + unmap (PdfDocument KHÔNG phải
            //     QObject ⇒ an toàn ở nền; ~PdfDocument gọi lại close() → no-op).
            // `delete t` (phần QObject) KHÔNG ở đây nữa — quay về UI ở finished handler trên.
            if (t->renderer) t->renderer->shutdownHeavy();
            if (t->annotMgr) t->annotMgr->shutdownHeavy();
            if (t->doc) t->doc->close();
            if (!workingTmp.isEmpty()) removeWorkingCopy(workingTmp);
        }));
        m_closeJobFutures.append(closeJob->future());
        return;
    }
}

// ── Page navigation ───────────────────────────────────────────────────────────

void MainWindow::onPageChanged(int pageIndex) {
    const qint64 flipAtMs = QDateTime::currentMSecsSinceEpoch();
    tlStart();   // DE 25/12 14h18 muc 1: moc thoi gian tu luc lat trang
    tlMark("flip", QStringLiteral("to=%1").arg(pageIndex));
    m_lastNavMs = flipAtMs;
    hideNotePopup();
    m_selPage = -1;
    m_selIdx = -1;
    auto* _t = currentTab();
    if (_t && _t->view) _t->view->clearSelectedAnnot();
    if (m_continuousView) m_continuousView->clearSelectedAnnot();
    // Link noi bo: user tu dieu huong thi huy vi tri center dang cho.
    for (auto* tab : m_openDocs)
        tab->pendingLinkCenterActive = false;
    auto* t = currentTab();
    qDebug() << "[Main] onPageChanged req=" << pageIndex
             << "hasTab=" << (t != nullptr)
             << "isOpen=" << (t && t->doc ? t->doc->isOpen() : false)
             << "current=" << (t ? t->currentPage : -99);
    if (!t || !t->doc->isOpen()) return;
    int total = t->doc->pageCount();

    pageIndex = qBound(0, pageIndex, total - 1);
    {
        int oldPage = t->currentPage;
        if (pageIndex == oldPage) return;
        t->currentPage = pageIndex;
        updatePageIndicator();
        // 🔴 0928 LƯỢT 13: đổi trang ⇒ TĂNG THẾ HỆ. Mọi `VectorLayer::build` đang
        // chạy cho trang cũ thấy thế hệ lệch và bỏ ở rạch lát kế tiếp. Không có
        // dòng này, End+PgUp×111 xếp 26 build vector cho trang 349→324 (đã lướt
        // qua) trước trang đang xem — đo được 143 s build vector mỗi phiên và
        // `[lockwait] ms= 2905` cho chính trang người dùng đang nhìn.
        t->vecGen->fetch_add(1, std::memory_order_acq_rel);
        // LAT G: roi trang cu — dong handle rieng neu khong co tac vu dang chay; neu
        // dang chay thi watcher cua no thay currentPage != pg va dong lai. Reset danh
        // dien vung nhin de trang moi duoc xet dung region tu dau.
        if (!t->heavyRegionBuilding) closeHeavyPriv(t);
        t->heavySeenPage = -1;
        // SU KIEN 0902 (thay polling 1s): trang MOI den co the la trang nang — goi
        // ngay updateHeavyRegion (tu guard: khong heavy / nen chua san sang thi return).
        updateHeavyRegion(t);
        // 🔴🔴 2026-09-01: bao cho bo render biet trang HIEN TAI la trang nao.
        // Thieu buoc nay thi m_currentPage mai la 0, va MOI anh chat luong day du cua
        // trang khac 0 deu bi vut o cua cuoi voi "drop reason=notCurrent" — day la ly do
        // "tao Text o trang 3 khong bao gio hien" (bat duoc trong log cua owner).
        if (t->renderer) t->renderer->setCurrentPage(pageIndex);
        t->fgnDeferred.clear();   // moi lan hien duoc hoan lop bu toi da 1 lan
        t->renderer->setCurrentPage(pageIndex);

        // ── R1 (SPEC_PERF_HEAVYPAGE): pin trang hien tai va +-1 để LRU khong duoi;
        //    unpin trang khong con trong pham vi. Khong cham s_pdfiumMutex. ──
        FPDF_DOCUMENT pinDoc = t->doc->raw();
        const int pin0 = pageIndex;
        const int pinM = pageIndex - 1;
        const int pinP = pageIndex + 1;
        if (pinM >= 0) PageCache::pin(pinDoc, pinM);
        PageCache::pin(pinDoc, pin0);
        if (pinP < total) PageCache::pin(pinDoc, pinP);
        // Unpin trang cu (neu khong con trong pham vi moi).
        for (int un : {oldPage, oldPage - 1, oldPage + 1}) {
            if (un >= 0 && un < total && un != pin0 && un != pinM && un != pinP)
                PageCache::unpin(pinDoc, un);
        }

        // ── Placeholder LEN DAU (SPEC_NAV_INSTANT) — tuyet doi KHONG co loi goi
        //    PDFium dong bo nao TRUOC khoi nay. View ve ngay, việc nặng de sau. ──
        QImage cached = t->renderer->bestCachedForPage(pageIndex);
        QSizeF sz = t->doc->pageSize(pageIndex);
        if (!cached.isNull()) {
            t->view->setPage(pageIndex, cached, sz);
            t->view->setPageBoxOrigin(t->doc->pageBoxOriginCached(pageIndex));
        } else {
            // Show pending page immediately. Old image is cleared; placeholder thumbnail
            // is shown while full render loads (same pattern as Okular/Acrobat).
            t->view->setPendingPage(pageIndex, sz);
            t->view->setPageBoxOrigin(t->doc->pageBoxOriginCached(pageIndex));
            QImage thumb = m_thumbPanel->thumbnailForPage(pageIndex);
            if (!thumb.isNull()) {
                qDebug() << "[perf] placeholder feed thumb page=" << pageIndex;
                t->view->setPlaceholder(thumb);
            } else {
                qDebug() << "[perf] placeholder feed blank page=" << pageIndex;
            }
        }
        // ContinuousView cancels pages outside its viewport; keep its in-flight neighbor render.
        if (!m_fastMode) t->renderer->cancelPending();
        const qint64 placeholderMs = QDateTime::currentMSecsSinceEpoch() - flipAtMs;

        // ── Hoan viec nang (refreshAnnotVisuals + ensureForeignAnnotLayer) qua
        //    QTimer 120ms dung chung. Lat nhanh chi lam viec nang cho trang dung. ──
        if (m_navDeferTab) {
            // Flip truoc chua kip chay viec nang thi da bi lat nhanh choi qua.
            qDebug().noquote() << QString("[nav] flip from=%1 to=%2 placeholderMs=%3 deferredStartMs=%4 visualsMs=-1 stale=1")
                .arg(m_navFlipFrom).arg(m_navDeferPage).arg(m_navPlaceholderMs).arg(m_navDeferredStartMs);
            m_navLogArmed = false;
        }
        m_navDeferTab = t;
        m_navDeferPage = pageIndex;
        m_navFlipFrom  = oldPage;
        m_navFlipAtMs  = flipAtMs;
        m_navPlaceholderMs = placeholderMs;
        m_navDeferredStartMs = -1;   // viec nang chua bat dau cho flip nay
        m_navLogArmed = false;
        m_navDeferTimer->start(120);

        // ── Vector overlay: build if page changed and not already building ──
        // 🔴 0928 LƯỢT 13: trang này phải còn là trang đang XEM thì mới đáng dựng.
        // Trước đây mỗi lần lật trang đều spawn 1 task build vector; khi người dùng
        // lướt nhanh (PgUp×111) thì 26 task xếp hàng TRƯỚC việc của trang đang xem
        // và mỗi cái giữ khoá chung 0,5–7 s. Không thêm điều kiện nào thì cứ mỗi
        // trang lướt qua là một lần giành khoá thừa — đó là gốc của 17 giay.
        if (!t->vecBuilding.contains(pageIndex)
            && !t->vecLayers.contains(pageIndex)) {
            int pg = pageIndex;
            t->vecBuilding.insert(pg);
            auto layer = std::make_shared<VectorLayer>();
            auto* w = new QFutureWatcher<bool>(this);
            connect(w, &QFutureWatcher<bool>::finished, this, [this, w, t, pg, layer, s = t->serial]{
                w->deleteLater();
                if (!tabAlive(t, s)) return;   // 🔴 L20: chốt TRƯỚC khi dereference
                t->vecBuilding.remove(pg);
                if (t->currentPage != pg) return;
                if (t != currentTab()) return;
                if (w->result()) {
                    setTabVectorLayer(t, layer, pg);
                } else {
                    setTabVectorLayer(t, nullptr, pg);
                }
            });
            FPDF_DOCUMENT d = t->doc->raw();
            const QString pdfPath = t->pdfPath;
            const quint64 pdfHash = t->pdfHash;
            const QString docPath = t->doc->filePath();
            const bool allowCache = !t->torvecDirty.contains(pg);
            const quint32 myGen = t->vecGen->load(std::memory_order_acquire);
            auto gen = t->vecGen;   // 🔴 L22: shared_ptr — lambda nền không đọc `t`
            // 🔴 LƯỢT 22: token lúc SPAWN + RAII move; bỏ đọc t->vecGen/t->currentPage
            // trên luồng nền (xem naiLai — cùng khuôn, cùng lý do).
            trdoc::Task task(d, "VectorLayer::build/latTrang");
            w->setFuture(QtConcurrent::run([layer, d, pg, pdfPath, pdfHash, docPath, allowCache,
                                            gen, myGen, task = std::move(task)]{
                // Thu cache .torvec truoc — nap nhanh gap 45 lan so voi dung lai tu PDF.
                // Khoa cache co the chua kip dat (initWatcher chay bat dong bo). Tu bu: hashFile chi
                // doc 128 KB (64 KB dau + 64 KB cuoi) nen re, an toan goi o luong nen.
                const QString keyPath = pdfPath.isEmpty() ? docPath : pdfPath;
                const quint64 keyHash = pdfHash ? pdfHash : (quint64)TileCacheFile::hashFile(keyPath);
                if (allowCache && VectorCache::tryLoad(*layer, keyPath, keyHash, pg)) return true;
                const auto huy = [gen, myGen, &task] {
                    return gen->load(std::memory_order_acquire) != myGen
                        || task.cancelled();
                };
                if (!layer->build(d, pg, huy)) return false;
                if (allowCache) VectorCache::trySave(*layer, keyPath, keyHash, pg);
                return true;
            }));
        }
    }
    // If page is already cached (memory or disk), serve immediately — no settle.
    // Only defer new renders (cache miss) via settle timer.
    bool cacheHit = t->renderer->requestFromCacheOnly(pageIndex, t->zoom);
    // DE 25/12 18h28 (B): trang dung yen >= 400 ms truoc lan doi nay ⇒ ve ngay, khong cho settle 400 ms.
    const qint64 nowPage = QDateTime::currentMSecsSinceEpoch();
    const bool idlePage = nowPage - m_lastPageReqMs >= 400;
    m_lastPageReqMs = nowPage;
    if (cacheHit) {
        qDebug() << "[Main] cache hit page=" << pageIndex << "— immediate, no settle";
    } else {
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        // DE 25/12 18h40 (B):  ca che do Continuous (m_fastMode mac dinh true) cung bo settle 400 ms khi dung yen.
        if (idlePage && m_settleStartMs == 0) {
            qDebug() << "[Main] cache miss page=" << pageIndex << "— dung yen, ve ngay (B)";
            if (!m_fastMode) t->renderer->requestPage(pageIndex, t->zoom);
        } else {
        if (m_settleStartMs == 0)
            m_settleStartMs = now;
        qint64 totalPending = now - m_settleStartMs;
        if (totalPending >= 600) {
            qDebug() << "[Main] settle FORCED after" << totalPending << "ms of continuous scrolling page=" << pageIndex;
            m_settleStartMs = 0;
            if (!m_fastMode) t->renderer->requestPage(pageIndex, t->zoom);
            if (!m_fastMode)
                showToast(
                    QString("Page %1 / %2 — Loading…").arg(pageIndex + 1).arg(t->doc->pageCount()));
        } else {
            qDebug() << "[Main] cache miss page=" << pageIndex << "— waiting 400ms settle (totalPending=" << totalPending << "ms)";
            m_settleTimer->start();
        }
        }
    }
    // Sync sidebar thumbnail immediately (same event-loop pass)
    m_thumbPanel->setCurrentPage(pageIndex);

    if (m_fastMode && m_continuousView) {
        // DB-01: zoom con o che do "vua trang" do app chon (nguoi dung chua doi) -> sang trang khac kich
        // thuoc (vd 3FL: trang bia Letter -> ban ve A1) thi vua lai theo trang dich, khong cat mep.
        if (t->autoFitZoom > 0 && qAbs(t->zoom - t->autoFitZoom) < 1e-6 && m_continuousView->isVisible()) {
            const auto psz = t->doc->pageSize(pageIndex);
            QWidget* vp = m_continuousView->viewport();
            if (!psz.isEmpty() && vp->height() >= 200) {
                const double fit = qMin((vp->width() - 48.0) / psz.width(), (vp->height() - 44.0) / psz.height());
                if (fit > 0.05 && qAbs(fit - t->zoom) > 0.004) {
                    onZoomChanged(fit);
                    t->autoFitZoom = t->zoom;
                }
            }
        }
        m_continuousView->scrollToPage(pageIndex, "onPageChanged");
    }

    updateStatusPaper();   // vong 42: Page n / N o permanent

    m_warmTimer->setInterval(400);
    m_warmTimer->start();

    schedulePagePrefetch();

    notifyOcrStatusForPage(pageIndex);
    }

// SPEC_PAGECACHE_CORE muc 4: moi lan doi trang thi start lai timer 300 ms —
// lat lien tuc se lien tuc reset (huy prefetch cu), chi prefetch khi that su dung.
void MainWindow::schedulePagePrefetch() {
    if (m_preloadTimer) m_preloadTimer->start();
}

// ── Nav instant (SPEC_NAV_INSTANT_2026-08-16): việc nặng chạy HOAN qua 120ms. ──
// QTimer dung chung, moi lan doi trang thi start() lai (debounce). Khi chay:
// kiem stale (trang/tab da doi) — sai thi bo qua, khong dong vao view.
void MainWindow::onNavDeferred() {
    DocTab* t = m_navDeferTab;
    if (!t) return;
    const int page = m_navDeferPage;
    const int from = m_navFlipFrom;
    const qint64 flipAt = m_navFlipAtMs;
    const qint64 placeholderMs = m_navPlaceholderMs;

    if (!m_openDocs.contains(t) || t->currentPage != page) {
        const qint64 deferredStartMs = QDateTime::currentMSecsSinceEpoch() - flipAt;
        qDebug().noquote() << QString("[nav] flip from=%1 to=%2 placeholderMs=%3 deferredStartMs=%4 visualsMs=-1 stale=1")
            .arg(from).arg(page).arg(placeholderMs).arg(deferredStartMs);
        m_navLogArmed = false;
        m_navDeferTab = nullptr;
        m_navDeferPage = -1;
        return;
    }
    const qint64 deferredStartMs = QDateTime::currentMSecsSinceEpoch() - flipAt;
    QElapsedTimer _sync; _sync.start();
    tlMark("defer-start", QStringLiteral("page=%1").arg(page));
    refreshAnnotVisuals(t, page);
    ensureForeignAnnotLayer(t, page);
    tlMark("defer-visuals-sync-done", QStringLiteral("page=%1 scanning=%2").arg(page).arg(t->visualsScanning.contains(page) ? 1 : 0));
    if (t->visualsScanning.contains(page)) {
        // Rescan NANG chay ngoai UI thread — arm log; apply-back se in [nav] line
        // voi visualsMs = thoi gian that (chay nền, khong tinh vao cam nhan).
        m_navLogArmed = true;
        m_navDeferredStartMs = deferredStartMs;
        m_navVisualsStartMs  = QDateTime::currentMSecsSinceEpoch();
        // Giu nguyen m_navDeferTab/Page — apply-back dung de nhan dien flip nay.
    } else {
        // CACHE HIT — dong bo, re: in ngay line [nav].
        const qint64 visualsMs = _sync.elapsed();
        qDebug().noquote() << QString("[nav] flip from=%1 to=%2 placeholderMs=%3 deferredStartMs=%4 visualsMs=%5 stale=0")
            .arg(from).arg(page).arg(placeholderMs).arg(deferredStartMs).arg(visualsMs);
        m_navLogArmed = false;
        m_navDeferTab = nullptr;
        m_navDeferPage = -1;
    }
}

void MainWindow::onCommentActivated(int pageIndex, int annotIndex) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;
    pageIndex = qBound(0, pageIndex, t->doc->pageCount() - 1);

    bool annotOk = true;
    const auto& list = annotsForPage(t, pageIndex, &annotOk);
    // DE 27/12 muc 7: trang chua nap xong (luong nen giu khoa ban) => truoc day return im lang,
    // khung comment khong nhay. Doi nap xong roi chay lai (cung mau onAnnotPick).
    // DE 27/12 muc 7 (comment cham): annotPageCache chua co trang thi lay ban sao tu annotCache
    // (cung nguon voi danh sach ben trai, khop theo indexInPage) — KHONG cho luong nen/khoa PDFium.
    AnnotInfo src;
    bool haveSrc = false;
    if (annotOk) {
        if (annotIndex < 0 || annotIndex >= list.size()) return;
        src = list[annotIndex];
        haveSrc = true;
    } else {
        for (const auto& a : t->annotCache) {
            if (a.pageIndex == pageIndex && a.indexInPage == annotIndex) { src = a; haveSrc = true; break; }
        }
    }
    if (!haveSrc) {
        qDebug().noquote() << "[comments] trang chua nap, doi luong nen page=" << pageIndex << "idx=" << annotIndex;
        t->annotWaiters[pageIndex] = [this, t, pageIndex, annotIndex] {
            if (currentTab() == t) onCommentActivated(pageIndex, annotIndex);
        };
        if (t->annotMgr) {
            t->annotMgr->prioritizePage(pageIndex);   // quet trang nay ke tiep, khong cho userBusy
            t->annotMgr->setUserBusy(true);
        }
        return;
    }
    QRectF r = src.rect.normalized();   // ban sao local — khong dangling
    const QString aUid = src.uid;
    const QString aType = src.type;

    double oldZoom = t->zoom;
    onPageChanged(pageIndex);

    // DE 27/12 muc 7: Continuous giu nguyen zoom, cuon de khung comment nam giua
    // man hinh (nhu Bluebeam). Khong doi zoom o nhanh nay.
    if (m_fastMode && m_continuousView) {
        m_selPage = pageIndex;
        m_selIdx  = annotIndex;
        m_continuousView->scrollToPageRect(pageIndex, r);
        m_continuousView->setSelectedAnnot(pageIndex, r);
        m_continuousView->flashPageRect(pageIndex, r);
        qDebug().noquote() << QString("[comments] continuous jump page=%1 idx=%2 rect=(%3,%4,%5,%6)")
            .arg(pageIndex).arg(annotIndex)
            .arg(r.x(), 0, 'f', 1).arg(r.y(), 0, 'f', 1)
            .arg(r.width(), 0, 'f', 1).arg(r.height(), 0, 'f', 1);
        return;
    }

    double viewportW = t->view->width();
    double want = viewportW * 0.5 / qMax(r.width(), 1.0);
    double newZoom = qBound(oldZoom, want, 2.0);

    t->zoom = newZoom;
    t->view->setZoom(newZoom);
    if (m_zoomCombo) {
        QSignalBlocker zb(m_zoomCombo);
        m_zoomCombo->setCurrentText(QString::number(qRound(newZoom * 100)) + "%");
    }

    t->view->centerOnPageRect(r);
    refreshAnnotVisuals(t, pageIndex);
    m_selPage = pageIndex;
    m_selIdx  = annotIndex;
    t->view->setSelectedAnnot(r);
    if (aType == QLatin1String("FreeText")) {
        t->view->setDragNote(r);
    } else {
        t->view->setDragTarget(aUid, QString(), 0.0f, QColor());  // bb-ok: mau rong = khong co
    }

    qDebug().noquote() << QString("[comments] activated page=%1 idx=%2 zoom=%3→%4 rect=(%5,%6,%7,%8)")
        .arg(pageIndex).arg(annotIndex)
        .arg(oldZoom, 0, 'f', 3).arg(newZoom, 0, 'f', 3)
        .arg(r.x(), 0, 'f', 1).arg(r.y(), 0, 'f', 1)
        .arg(r.width(), 0, 'f', 1).arg(r.height(), 0, 'f', 1);
}

// ── Link PDF (SPEC_PDF_LINKS muc 3 + 4) ──────────────────────────────────────

// Center lai trang dich khi render xong (single mode). pageReady goi setPage
// lai reset m_panOffset => phai ap lai vi tri center + flash.
void MainWindow::applyPendingLinkCenter(DocTab* t) {
    if (!t->pendingLinkCenterActive || !t->view) return;
    t->view->centerOnPageRect(t->pendingLinkCenterRect);
    t->view->flashRect(t->pendingLinkCenterRect);
    t->pendingLinkCenterActive = false;
}

void MainWindow::onLinkActivated(DocTab* t, int page, const PdfLink& link) {
    if (!t || !t->doc || !t->doc->isOpen()) return;

    // ── Link ngoai: hoi xac nhan truoc khi mo trinh duyet ──
    if (!link.uri.isEmpty()) {
        const QUrl url(link.uri);
        const QString scheme = url.scheme().toLower();
        if (scheme != "http" && scheme != "https" && scheme != "mailto") {
            showToast(
                QString("Link blocked: scheme \"%1\" not allowed").arg(scheme), 5000);
            return;
        }
        QMessageBox box(this);
        box.setWindowTitle("Open external link?");
        box.setIcon(QMessageBox::Question);
        box.setText("This PDF contains a link to:\n\n" + link.uri);
        box.setStandardButtons(QMessageBox::Open | QMessageBox::Cancel);
        box.setDefaultButton(QMessageBox::Cancel);
        if (box.exec() == QMessageBox::Open) {
            QDesktopServices::openUrl(url);
            showToast("Opening: " + link.uri, 4000);
        }
        return;
    }

    // ── Link noi bo: cuon/center toi trang dich + dung vi tri, KHONG doi zoom ──
    if (link.destPage >= 0) {
        const int dest = qBound(0, link.destPage, t->doc->pageCount() - 1);
        QRectF targetPdf;
        if (link.destX >= 0 && link.destY >= 0) {
            const QRectF src = link.rectPdf.normalized();
            double w = qBound(20.0, src.width()  > 4 ? src.width()  : 120.0, 400.0);
            double h = qBound(16.0, src.height() > 4 ? src.height() : 40.0,  200.0);
            targetPdf = QRectF(link.destX - w / 2.0, link.destY - h / 2.0, w, h);
        }

if (m_fastMode && m_continuousView) {
             if (targetPdf.isEmpty()) {
                 m_continuousView->scrollToPage(dest, "onLinkActivated");
             } else {
                 const PdfLinks::PageInfo info = PdfLinks::pageInfo(t->doc->raw(), dest);
                 const QRectF disp = pdfRectToDisp(targetPdf, info.dispW, info.dispH,
                                                   info.rot, info.boxX, info.boxY);
                 m_continuousView->scrollToPageRect(dest, disp);
                 m_continuousView->flashPageRect(dest, disp);
             }
         } else if (t->view) {
            onPageChanged(dest);
            if (!targetPdf.isEmpty()) {
                const PdfLinks::PageInfo info = PdfLinks::pageInfo(t->doc->raw(), dest);
                const QRectF disp = pdfRectToDisp(targetPdf, info.dispW, info.dispH,
                                                  info.rot, info.boxX, info.boxY);
                t->pendingLinkCenterPage = dest;
                t->pendingLinkCenterRect = disp;
                t->pendingLinkCenterActive = true;
                applyPendingLinkCenter(t);   // trang da cache: center ngay
            }
        }
        return;
    }

    // PDFACTION_LAUNCH / REMOTEGOTO / UNSUPPORTED: khong ho tro.
    showToast("Link type not supported", 4000);
}

void MainWindow::onZoomChanged(double scale) {
    auto* t = currentTab();
    if (!t) return;
    t->zoom = qBound(0.1, scale, 10.0);
    if (m_fastMode && m_continuousView && m_continuousView->isVisible()) {
        m_continuousView->setZoom(t->zoom);
    } else {
        if (t->view) t->view->setZoom(t->zoom);
    }
    if (m_zoomCombo) {
        QSignalBlocker zb(m_zoomCombo);
        m_zoomCombo->setCurrentText(QString::number(qRound(t->zoom * 100)) + "%");
    }
    // Refresh annot visuals for current page (data unchanged but overlay re-scales)
    if (t->view && t->doc && t->doc->isOpen()) {
        refreshAnnotVisuals(t, t->currentPage);
        // MUC 2 (SPEC_PERF_FGNLAYER_ADAPTIVE 2026-08-30): phong to dang ke thi dung lai
        // lop bu o zoom moi — ensureForeignAnnotLayer tu quyet (builtZoom * 1.6).
        ensureForeignAnnotLayer(t, t->currentPage);
    }
}

// ── Drag-drop ─────────────────────────────────────────────────────────────────

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    for (const QUrl& url : e->mimeData()->urls()) {
        if (url.isLocalFile() &&
            url.toLocalFile().endsWith(".pdf", Qt::CaseInsensitive))
            openFile(url.toLocalFile());
    }
}

// DE 24/12 20h22 (1): có tab nào đang lưu (bất đồng bộ) hay không.
bool MainWindow::anySaveInFlight() const {
    for (auto* t : m_openDocs) if (t && t->saveInFlight) return true;
    // Luu noi dung (Edit) chay nen: phien Edit con ban viec ⇒ coi nhu dang luu.
    return m_contentEditBusyQuery && m_contentEditBusyQuery();
}

// Thử đóng lại sau khi lưu nền xong. Không gọi close() khi còn lưu: bộ lọc sự kiện
// của luồng lưu nuốt QEvent::Close và cửa sổ sẽ không đóng.
void MainWindow::scheduleCloseAfterSave() {
    QPointer<MainWindow> self(this);
    QTimer::singleShot(30, this, [self]() {
        if (!self) return;
        if (self->anySaveInFlight()) { self->scheduleCloseAfterSave(); return; }
        self->close();
    });
}

void MainWindow::closeEvent(QCloseEvent* e) {
    tr::editphase::Scope phase("window-close");
    if (m_contentEditCloseGuard) for (auto* tab : m_openDocs) {
        if (!m_contentEditCloseGuard(tab->serial)) { e->ignore(); return; }
    }
    for (auto* t : m_openDocs) {
        if (!t->markupCommits.isEmpty()) {
            e->ignore();
            deferForMarkup(t, [this] { close(); });
            return;
        }
    }
    // Cross-Check projects own edits outside DocTab. Ask their close guards
    // before the application's fast-exit path can discard those edits.
    for (auto* crossCheck : findChildren<CrossCheckDialog*>()) {
        if (crossCheck->isVisible() && !crossCheck->close()) { e->ignore(); return; }
    }
    int dirtyCount = 0;
    for (auto* t : m_openDocs) if (t->dirty) ++dirtyCount;
    if (m_exitSaveWait) {
        // DE 24/12 20h22 (1): lần trước đã hỏi "Có" và lưu đang chạy nền. Chờ nó xong,
        // KHÔNG hỏi lại; tab còn dirty (lưu lỗi) ⇒ không thoát như T1.
        if (anySaveInFlight()) { e->ignore(); scheduleCloseAfterSave(); return; }
        m_exitSaveWait = false;
        dirtyCount = 0;   // đã có kết quả lưu, không hỏi lại
        int stillDirty = 0;
        for (auto* t : m_openDocs) if (t->dirty) ++stillDirty;
        if (stillDirty > 0 && tr::edit::exitBlockedAfterSave(stillDirty)) {
            showToast(QStringLiteral("Chưa thoát: còn %1 tài liệu chưa lưu được (xem thông báo lưu)").arg(stillDirty), 5000);
            e->ignore();
            return;
        }
    }
    if (dirtyCount > 0) {
        auto r = QMessageBox::question(this, "Unsaved Changes",
            QString("Do you want to save changes to %1 document(s)?")
                .arg(dirtyCount),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
            QMessageBox::Yes);
        if (r == QMessageBox::Cancel) { e->ignore(); return; }
        // 0927 LUOT 11: user vua tra loi "Co" (luu). Neu luu that bai, ban nhap
        // `.tortmp` la ban DUY NHAT con lai cua thay doi cua user ⇒ duong thoat
        // nhanh khong duoc xoa no (xem core/FastExit.h).
        trExitDraftPolicy() = 2;
        if (r == QMessageBox::Yes) {
            for (auto* t : m_openDocs) {
                if (!t->dirty) continue;
                m_docTabs->setCurrentWidget(t->view);
                onSaveFile();
            }
            // DE 24/12 20h22 (1): luu nen chua xong ⇒ cho no xong (khong ghi dở khi thoat).
            if (anySaveInFlight()) {
                m_exitSaveWait = true;
                e->ignore();
                scheduleCloseAfterSave();
                return;
            }
            // T1 (DE 18/12): luu that bai (vd. chu thich bi tu choi sau khi noi dung da ghi) ⇒ KHONG thoat,
            // nếu không ban chu thích trong bộ nhớ bị bỏ.
            int stillDirty = 0;
            for (auto* t : m_openDocs) if (t->dirty) ++stillDirty;
            if (tr::edit::exitBlockedAfterSave(stillDirty)) {
                showToast(QStringLiteral("Chưa thoát: còn %1 tài liệu chưa lưu được (xem thông báo lưu)").arg(stillDirty), 5000);
                e->ignore();
                return;
            }
        }
    }
// Clear tile cache for all tabs on exit
    // 0927: duyet tren BAN CHEP danh sach. Vong `onSaveFile()` o tren co the sua
    // m_openDocs (no -> loadTabFile), duyet truc tiep se lam vo chi so.
    QElapsedTimer closeTimer;
    closeTimer.start();
    const auto docs = m_openDocs;
    for (auto* t : docs) {
        if (!t) continue;
        // 0927 M2: pool giu CHUNG doi tuong cache cua tab nen chi can dung worker
        // truoc khi registry bo dem; stopThumbPool() = w->stop(); w->wait() (CHO HET
        // task ghi nen thumbnail vao .torcache) roi nha shared_ptr.
        stopThumbPool(t);
        // 0927 M1/M2: qua REGISTRY — chi xoa khi tab CUOI cua file do cung roi,
        // roi nha QLockFile + xoa .lock (closeAndRemove lo phan nay).
        if (t->tileCache) {
            const auto rel = TileCacheRegistry::release(t->tileCache, "thoatApp");
            if (rel.kept)
                qDebug().noquote() << QString("[torcache] GIU ok=1 %1 ly do=thoatApp (giu file)")
                                          .arg(rel.path);
            else if (rel.removed)
                qDebug().noquote() << QString("[torcache] XOA ok=1 %1 ly do=thoatApp loi=")
                                         .arg(rel.path);
            else
                qDebug().noquote() << QString("[torcache] XOA ok=0 %1 ly do=thoatApp loi=%2")
                                         .arg(rel.path)
                                         .arg(rel.stillUsed > 0
                                              ? QStringLiteral("conTab=%1").arg(rel.stillUsed)
                                              : (rel.error.isEmpty() ? QStringLiteral("khongCoTrongRegistry")
                                                                    : rel.error));
        }
    }
    qDebug().noquote() << QString("[torcache] closeEvent ms=%1 tab=%2").arg(closeTimer.elapsed()).arg(docs.size());
    // 0927 LUOT 11: den day MOI VIEC BAT BUOC da xong (hoi luu -> luu -> dung pool ->
    // rut .torcache/.torvec/.lock). Danh dau cho main() biet duoc phep thoat nhanh
    // sau app.exec() ma KHONG chay ham huy. Dat SAU e->accept() va KHONG dat o
    // nhanh Cancel o tren (truong hop do KHONG thoat).
    trMarkExitReady();
    e->accept();
}

// 0927 LUOT 11 -- xoa ban nhap `.tortmp` khi thoat nhanh. ~MainWindow (duong cu)
// lam viec nay SAU khi `delete t` da nha handle PDFium; thoat nhanh bo qua
// ~MainWindow nen phai lam SOM, luc handle con mo. `ponytail: tren Windows
// handle con mo nen QFile::remove that bai` — vi vay tra ve so file con lai de
// main() ghi ra log thay vi giong "da xoa sach". Tren Linux/macOS unlink khi con
// mo van duoc nen thuong = 0.
int MainWindow::removeDraftsForExit() {
    if (trExitDraftPolicy() != 1) return 0;   // 0 = chua biet, 2 = phai giu ban nhap
    int left = 0;
    for (auto* t : m_openDocs) {
        if (!t) continue;
        const QString working = (t->doc->filePath() != t->originalPath) ? t->doc->filePath()
                                                                      : QString();
        if (working.isEmpty()) continue;
        if (!removeWorkingCopy(working) && QFile::exists(working)) ++left;
    }
    return left;
}

// Spec DC-B3: thông báo thoáng — chip nhỏ góc dưới-trái khung trang, tự ẩn.
// KHÔNG mở panel phải, KHÔNG co vùng đọc (status bar mặc định ẩn theo spec).
void MainWindow::showToast(const QString& msg, int ms) {
    if (m_toast) m_toast->showToast(msg, ms);
}

// Spec DC-B-Find: thanh tìm nổi TRÊN-PHẢI KHUNG TRANG (dưới hàng tab, không
// đè tab Home/Tools). Gọi lại khi Ctrl+F và khi parent resize.
void MainWindow::placeFindBar() {
    if (!m_findBar) return;
    auto* p = qobject_cast<QWidget*>(m_findBar->parent());
    if (!p) return;
    // Vong 16 (GOP_Y vong 15 muc 8): bar la widget noi — dat rong DU NOI DUNG
    // (sizeHint) va gioi han trong be rong cot doc, het bi cut phai
    // ("Match diac…" cụt, ✕ đè thanh cuộn) ở 1280/HC.
    const int want = qMax(m_findBar->minimumWidth(), m_findBar->sizeHint().width());
    const int w = qMin(want, p->width() - 12);
    if (m_findBar->width() != w) m_findBar->resize(w, m_findBar->height());
    const int tabH = m_docTabs->tabBar()->height();
    const int bh   = m_findBar->height();
    const int x    = qMax(0, p->width() - m_findBar->width() - 8);
    // Vong 16 (Z4): khi hang Comment (hang 2) dang hien thi, thanh tim phai nam
    // DUOI hang 2 — khong dua len che phu cong cu. (Fast: hang 2 la con rightCol;
    // Quality: hang 2 overlay ben trong m_docTabs.)
    int y = tabH + 6;
    if (m_commentBar && m_commentBar->isVisible()
        && (m_commentBar->parentWidget() == p || m_commentBar->parentWidget() == m_docTabs))
        y += m_commentBar->height() + 4;
    m_findBar->move(x, y);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    // DB-01: khung xem lien tuc doi kich thuoc (bo cuc on dinh xong, bat thanh Comment, doi cua so)
    // -> can lai zoom "vua trang" neu do la zoom app tu chon.
    if (watched == m_docTabs && m_commentBar && m_commentBar->parentWidget() == m_docTabs
        && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest)) {
        const int y = m_docTabs->tabBar()->geometry().bottom() + 1;
        m_commentBar->setGeometry(0, y, m_docTabs->width(), m_commentBar->height());
    }
    if (watched == m_continuousView && event->type() == QEvent::Resize) {
        if (!m_refitTimer) {
            m_refitTimer = new QTimer(this);
            m_refitTimer->setSingleShot(true);
            m_refitTimer->setInterval(150);
            connect(m_refitTimer, &QTimer::timeout, this, &MainWindow::refitAutoZoom);
        }
        m_refitTimer->start();
    }
    // SU KIEN 0902 (thay polling 1s) — xem comment installEventFilter trong wiring tab:
    // UpdateRequest = Qt bao "view sap ve lai", den sau khi pan/zoom/resize da ap
    // dung, dung mot lan moi dam repaint. updateHeavyRegion tu gate (khong heavy /
    // vung nhin khong doi thi thoat nanogiay), nen gan mien phi cho moi view khac.
    if (event->type() == QEvent::UpdateRequest) {
        auto* t = currentTab();
        if (t && watched == t->view) updateHeavyRegion(t);
    }
    if (m_openBusy && watched == m_docTabs && event->type() == QEvent::Resize && m_openBusy->isVisible())
        placeOpenBusy();
    if (m_findBar && watched == m_findBar->parent() && event->type() == QEvent::Resize && m_findBar->isVisible()) {
        placeFindBar();
    }
    if (m_toast && watched == m_toast->parentWidget() && event->type() == QEvent::Resize) {
        m_toast->reposition();
    }
    return QMainWindow::eventFilter(watched, event);
}



// ── Right-click context menu on thumbnail ────────────────────────────────────

// Đường CHUNG chèn trang từ tệp `src` vào tab hiện tại trước trang `insertBefore`.
// Menu (hộp thoại) và cờ tự thử --tr-selftest-o8 đều gọi hàm này.
void MainWindow::insertPagesFromFileAt(const QString& src, int insertBefore) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen() || src.isEmpty()) return;
    insertBefore = qBound(0, insertBefore, t->doc->pageCount());
    if (m_insertBusy) return;   // O8: lan chen truoc chua xong
    QString path = t->doc->filePath();
    QString tmp  = makeTmpPath(path);
    // O8: ghi tep (PdfEditor::insertPdf, ~150 ms) chay o luong nen; UI chi nap lai tab khi xong.
    // Truoc day ham nay chan luong UI ~250 ms (do bang --tr-selftest-o8: ui_khoa_max_ms).
    // Ban sao rieng PdfEditor: khong dung chung m_lastError voi cac thao tac khac tren UI.
    m_insertBusy = true;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const quint64 serial = t->serial;
    QPointer<MainWindow> self(this);
    auto* watcher = new QFutureWatcher<QPair<bool, QString>>(this);
    connect(watcher, &QFutureWatcher<QPair<bool, QString>>::finished, this,
            [self, t, serial, path, tmp, insertBefore, watcher] {
        const QPair<bool, QString> res = watcher->result();
        watcher->deleteLater();
        if (!self) return;
        if (!self->tabAlive(t, serial)) {
            self->m_insertBusy = false;
            QApplication::restoreOverrideCursor();
            QFile::remove(tmp);
            return;
        }
        if (!res.first) {
            self->m_insertBusy = false;
            QApplication::restoreOverrideCursor();
            QMessageBox::warning(self.data(), "Insert Error", res.second);
            return;
        }
        // O8: cờ bận + con trỏ chờ giữ tới khi tab đã nạp xong (nạp nền có thể trễ).
        self->reloadTab(t, path, tmp, insertBefore, [self, t, serial] {
            if (!self) return;
            self->m_insertBusy = false;
            QApplication::restoreOverrideCursor();
            if (self->tabAlive(t, serial)) self->showToast("Pages inserted", 3000);
        });
    });
    watcher->setFuture(QtConcurrent::run([path, insertBefore, src, tmp] {
        PdfEditor ed;
        const bool ok = ed.insertPdf(path, insertBefore, src, tmp);
        return qMakePair(ok, ok ? QString() : ed.lastError());
    }));
}

void MainWindow::pageInsertFromFile(int insertBefore) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    if (deferForMarkup(t, [this, t, insertBefore] { if (currentTab() == t) pageInsertFromFile(insertBefore); })) return;
    const int pageCount = t->doc->pageCount();
    insertBefore = qBound(0, insertBefore, pageCount);

    // Phan sau hop thoai: chay ca khi hop thoai o luong rieng (Windows) lan khi tra ve ngay.
    auto proceed = [this, t, serial = t->serial, insertBefore](const QString& src) {
        rememberDialogDir(src);
        if (src.isEmpty() || !tabAlive(t, serial)) return;
        insertPagesFromFileAt(src, insertBefore);
    };
    if (m_insertPickerForTest) { proceed(m_insertPickerForTest()); return; }
#ifdef Q_OS_WIN
    // UX_THAT: QFileDialog native tao tren luong UI ton 220-350 ms (Pages > Insert Pages from File: stall 256 ms) => luong rieng nhu Open.
    if (m_openDlgBusy) return;
    m_openDlgBusy = true;
    const QString start = dialogStartDir();
    const quintptr owner = quintptr(winId());
    QPointer<MainWindow> self(this);
    QtConcurrent::run([self, start, owner, proceed] {
        bool ok = false;
        const QString path = winPickPdfOpen(owner, QStringLiteral("Insert Pages from PDF"), start, &ok);
        QMetaObject::invokeMethod(qApp, [self, path, ok, proceed] {
            if (!self) return;
            self->m_openDlgBusy = false;
            QString p = path;
            if (!ok) p = QFileDialog::getOpenFileName(self, "Insert Pages from PDF", dialogStartDir(), "PDF Files (*.pdf)");
            proceed(p);
        }, Qt::QueuedConnection);
    });
#else
    proceed(QFileDialog::getOpenFileName(this, "Insert Pages from PDF", dialogStartDir(), "PDF Files (*.pdf)"));
#endif
}

void MainWindow::pageDeleteAt(int pageIndex) {
    auto* t = currentTab();
    if (t && deferForMarkup(t, [this, t, pageIndex] { if (currentTab() == t) pageDeleteAt(pageIndex); })) return;
    if (!t || !t->doc || !t->doc->isOpen()) return;
    const int pageCount = t->doc->pageCount();
    if (pageCount <= 0) return;
    pageIndex = qBound(0, pageIndex, pageCount - 1);

    if (t->doc->pageCount() <= 1) {
        QMessageBox::information(this, "Delete Page",
            "Cannot delete the only page in a document.");
        return;
    }
    auto reply = QMessageBox::question(this, "Delete Page",
        QString("Permanently delete page %1 from\n\"%2\"?")
            .arg(pageIndex+1)
            .arg(QFileInfo(t->doc->filePath()).fileName().normalized(QString::NormalizationForm_C)),
        QMessageBox::Yes | QMessageBox::Cancel);
    if (reply != QMessageBox::Yes) return;

    QString path = t->doc->filePath();
    QString tmp  = makeTmpPath(path);
    if (!m_editor->deletePages(path, {pageIndex}, tmp)) {
        QMessageBox::warning(this, "Error", m_editor->lastError()); return;
    }
    if (t->currentPage >= t->doc->pageCount() - 1)
        t->currentPage = qMax(0, t->currentPage - 1);
        // 🔴🔴 2026-09-01: bao cho bo render biet trang HIEN TAI la trang nao.
        // Thieu buoc nay thi m_currentPage mai la 0, va MOI anh chat luong day du cua
        // trang khac 0 deu bi vut o cua cuoi voi "drop reason=notCurrent" — day la ly do
        // "tao Text o trang 3 khong bao gio hien" (bat duoc trong log cua owner).
        if (t->renderer) t->renderer->setCurrentPage(t->currentPage);
    reloadTab(t, path, tmp);
    showToast("Page deleted", 3000);
}

void MainWindow::pageExtractAt(int pageIndex) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    const int pageCount = t->doc->pageCount();
    if (pageCount <= 0) return;
    pageIndex = qBound(0, pageIndex, pageCount - 1);

    auto proceed = [this, t, serial = t->serial, pageIndex](const QString& out) {
        rememberDialogDir(out);
        if (out.isEmpty() || !tabAlive(t, serial)) return;
        if (!m_editor->extractPages(t->doc->filePath(), pageIndex, pageIndex, out))
            QMessageBox::warning(this, "Error", m_editor->lastError());
        else openFile(out);
    };
#ifdef Q_OS_WIN
    // UX_THAT: hop thoai Save native o luong rieng (xem onOpenFile / onSaveAsFile).
    if (m_openDlgBusy) return;
    m_openDlgBusy = true;
    const QString init = dialogStartDir() + QStringLiteral("/Extracted page.pdf");
    const quintptr owner = quintptr(winId());
    QPointer<MainWindow> self(this);
    QtConcurrent::run([self, init, owner, proceed] {
        bool ok = false;
        const QString p = winPickPdfSave(owner, QStringLiteral("Save Extracted Page"), init, &ok);
        QMetaObject::invokeMethod(qApp, [self, p, ok, proceed] {
            if (!self) return;
            self->m_openDlgBusy = false;
            QString out = p;
            if (!ok) out = QFileDialog::getSaveFileName(self, "Save Extracted Page", dialogStartDir(), "PDF (*.pdf)");
            proceed(out);
        }, Qt::QueuedConnection);
    });
#else
    proceed(QFileDialog::getSaveFileName(this, "Save Extracted Page", dialogStartDir(), "PDF (*.pdf)"));
#endif
}

void MainWindow::showThumbnailContextMenu(int pageIndex, QPoint globalPos) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;

    QMenu menu;
    menu.addAction(QString("Page %1 of %2")
                   .arg(pageIndex+1).arg(t->doc->pageCount()))->setEnabled(false);
    menu.addSeparator();

    // Insert pages from another PDF file (Adobe-style, no drag-drop)
    {
        auto* insMenu = menu.addMenu("Insert Pages from File…");
        insMenu->addAction("Before This Page", this, [this, pageIndex]{ pageInsertFromFile(pageIndex); });
        insMenu->addAction("After This Page",  this, [this, pageIndex]{ pageInsertFromFile(pageIndex + 1); });
    }
    menu.addSeparator();

    // Delete this page
    menu.addAction("Delete Page…", this, [this, pageIndex]{
        pageDeleteAt(pageIndex);
    });

    menu.addSeparator();

    // Extract page
    menu.addAction("Extract to New File…", this, [this, pageIndex]{
        pageExtractAt(pageIndex);
    });

    // Send to another open tab — B6 (ZCODE2_VIEC 14:5x): muc LUON co trong menu ⋯
    // (1 tep thi mo roi: dong huong dan, khong mat muc theo parity).
    {
        auto* sendMenu = menu.addMenu("Send to Tab →");
        bool any = false;
        for (int i = 0; i < m_openDocs.size(); ++i) {
            auto* other = m_openDocs[i];
            if (other == t) continue;
            any = true;
            QString name = QFileInfo(other->doc->filePath()).fileName().normalized(QString::NormalizationForm_C);
            connect(sendMenu->addAction(name), &QAction::triggered, this,
                    [this, t, other, pageIndex]{
                QString path = other->doc->filePath();
                QString tmp  = makeTmpPath(path);
                if (!m_editor->insertPageFrom(path,
                        other->doc->pageCount(), t->doc->filePath(), pageIndex, tmp)) {
                    QMessageBox::warning(this, "Error", m_editor->lastError()); return;
                }
                reloadTab(other, path, tmp);
                showToast(
                    "Page sent to " + QFileInfo(path).fileName().normalized(QString::NormalizationForm_C), 3000);
            });
        }
        if (!any)
            sendMenu->addAction(QStringLiteral("(open another PDF first)"))
                    ->setEnabled(false);
    }

    menu.exec(globalPos);
}

void MainWindow::onTextRegionSelected(int pageIdx, QRectF rectPts, QPoint globalPos)
{
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;

    // ── TR-AG1 #3: công tắc "Chụp vùng thành dữ liệu" BẬT ⇒ menu chuột phải ──
    // TẮT (mặc định) ⇒ đi tiếp đường cũ y nguyên: Ctrl+kéo là dịch luôn.
    if (extfeat::captureEnabled() && !m_captureBypass) {
        onCaptureRegionMenu(pageIdx, rectPts, globalPos);
        return;
    }

    // ── OCR 2a: trang khong co chu + chua OCR → OCR trang do truoc, roi ap lai vung chon ──
    if (pageNeedsOcr(t->doc->raw(), pageIdx) && OcrEngine::available(nullptr)) {
        showToast("Recognizing text…", 0);
        runOcr(t->doc->raw(), pageIdx, pageIdx, t, QStringLiteral("select"));
        // Sau khi OCR xong, ap lai vung chon (goi lai onTextRegionSelected).
        m_pendingSelPage = pageIdx;
        m_pendingSelRect = rectPts;
        m_pendingSelPos  = globalPos;
        return;
    }

    if (!GoogleAuth::checkAndRequest(this)) {
        showToast("Translation requires consent — select text again and click Enable.", 5000);
        return;
    }

    FPDF_DOCUMENT rawDoc = t->doc->raw();
    m_lastTransPos = globalPos;
    showToast("Translating…", 3000);

    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this,
            [this, watcher]() {
        watcher->deleteLater();
        QString text = watcher->result();
        if (!text.isEmpty())
            m_translator->translate(text);
        else
            showToast(
                "No selectable text in this area. "
                "Scanned pages may require OCR.", 4000);
    });
    // 🔴🔴 0928 LƯỢT 22 (reviewer mục 1 — "rawDoc thô chạy tự do"): task dịch vùng
    // chọn FPDF_LoadPage THÔ trên rawDoc, trước đây KHÔNG token, future KHÔNG lưu
    // ở tab ⇒ beginClose/shutdownTab không thấy nó; đóng tab ngay khi dịch chạy
    // ⇒ FPDF_CloseDocument trước khi task lấy khoá ⇒ đọc doc đã free. Nay: token
    // ĐĂNG KÝ LÚC SPAWN (UI thread) + future vào bgSync để đường đóng tab chờ HẾT.
    trdoc::Task task(rawDoc, "translate/region");
    auto fut = QtConcurrent::run([task = std::move(task), rawDoc, pageIdx, rectPts]() -> QString {
        QString text;
        // 0927 LƯỢT 10 (--no-textpage): KHONG mo FPDF_TEXTPAGE de trich chu trong vung.
        if (trNoTextPage()) return text;
        TimedPdfiumLock lock(__FILE__, __LINE__);
        FPDF_PAGE page = FPDF_LoadPage(rawDoc, pageIdx);
        if (page) {
            FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
            if (tp) {
                // QRectF: .top() = smaller PDF y, .bottom() = larger PDF y (y increases upward in PDF).
                // FPDFText_GetBoundedText expects (left, top, right, bottom) where top > bottom.
                int count = FPDFText_GetBoundedText(
                    tp,
                    rectPts.left(), rectPts.bottom(),
                    rectPts.right(), rectPts.top(),
                    nullptr, 0);
                if (count > 0) {
                    std::vector<unsigned short> buf(static_cast<size_t>(count + 1), 0);
                    FPDFText_GetBoundedText(
                        tp,
                        rectPts.left(), rectPts.bottom(),
                        rectPts.right(), rectPts.top(),
                        buf.data(), count + 1);
                    text = QString::fromUtf16(
                        reinterpret_cast<const char16_t*>(buf.data())).trimmed();
                }
                FPDFText_ClosePage(tp);
            }
            FPDF_ClosePage(page);
        }
        return text;
    });
    watcher->setFuture(fut);
    t->addBgWait(fut);   // L22: dịch vùng chọn — đóng tab phải chờ — L22b: có dọn
}


// ══════════════════════════════════════════════════════════════════════════════
// TR-AG1 (SPEC_AGENTIC 2026-11-08) — 3 tính năng mở rộng, MẶC ĐỊNH TẮT
//   Không bao giờ ghi đè bản gốc · Chụp vùng thành dữ liệu
// ══════════════════════════════════════════════════════════════════════════════

// ── #4: tên bản sao kế tiếp CHƯA TỒN TẠI cạnh tệp gốc ───────────────────────
QString MainWindow::nextCopyPath(const QString& pristinePath) const {
    QFileInfo fi(pristinePath);
    const QString dir  = fi.absolutePath();
    const QString base = fi.completeBaseName();
    const QString suf  = fi.suffix().isEmpty() ? QStringLiteral("pdf") : fi.suffix();
    for (int n = 1; n <= 999; ++n) {
        const QString name = (n == 1)
            ? QStringLiteral("%1 (TorReader).%2").arg(base, suf)
            : QStringLiteral("%1 (TorReader %2).%3").arg(base).arg(n).arg(suf);
        const QString p = QDir(dir).filePath(name);
        if (!QFileInfo::exists(p)) return p;
    }
    return QString();
}

// ══════════════════════════════════════════════════════════════════════════════
// TR-AG3 (08/11/2026) — BỎ công tắc trong Settings, mỗi tính năng là MỘT NÚT
//                        "xin đồng ý" y như nút Translate.
//
// Luật owner (SPEC_AGENTIC §0.1, đè cách làm của TR-AG1):
//   • Không còn hộp Settings, không còn công tắc ẩn. Mỗi tính năng = 1 nút trên
//     thanh công cụ, cạnh nút Translate.
//   • Bấm LẦN ĐẦU ⇒ hộp xin đồng ý đúng khuôn GoogleAuth::requestConsent: QDialog
//     rộng 440 px, ApplicationModal, Ok = "Enable …", Cancel = "Cancel". Bấm Enable
//     mới ghi QSettings (INI cạnh file chạy — KHÔNG registry) rồi mở tính năng.
//   • Bấm Cancel ⇒ KHÔNG ghi gì, KHÔNG mở cổng, KHÔNG đổi một pixel giao diện.
//   • Chuột phải nút ⇒ "⚠ Reset … Consent" = tắt tính năng + quên đồng ý.
//   • Đã đồng ý ⇒ bấm nút chỉ mở lại tính năng + hộp thông tin ngắn (đúng như
//     nút Translate hiện hộp "Translation is enabled").
// ══════════════════════════════════════════════════════════════════════════════

const char* MainWindow::extKey(ExtFeature f) {
    switch (f) {
    case ExtProtectOriginal: return extfeat::kProtectOriginal;   // #4
    case ExtCaptureRegion:   return extfeat::kCaptureRegion;     // #3
    }
    return extfeat::kProtectOriginal;
}

QString MainWindow::extButtonLabel(ExtFeature f) {
    switch (f) {
    case ExtProtectOriginal: return QStringLiteral("Protect Original");
    case ExtCaptureRegion:   return QStringLiteral("Capture Data");
    }
    return QString();
}

bool MainWindow::extEnsureConsent(ExtFeature f) {
    if (extfeat::flag(extKey(f))) return true;      // đã đồng ý từ lần trước

    QString title, body, okText;
    switch (f) {
    case ExtProtectOriginal:
        title  = QStringLiteral("Enable “Never overwrite the original” — TorReader PDF");
        okText = QStringLiteral("Enable Protection");
        body = QStringLiteral(
            "<b>Ctrl+S will write a NEW file next to your original.</b><br><br>"
            "By clicking <b>Enable</b>, you confirm:<br>"
            "• The first save creates <i>“name (TorReader).pdf”</i>, the next one "
            "<i>“name (TorReader 2).pdf”</i><br>"
            "• Your original PDF is <b>never opened for writing</b> — it stays byte-for-byte identical<br>"
            "• The tab shows a small <b>⧉</b> marker while you edit the copy<br><br>"
            "Everything runs on <b>this computer</b>. No account, no upload.<br>"
            "<i>To turn it off: right-click this button.</i>");
        break;
    case ExtCaptureRegion:
        title  = QStringLiteral("Enable “Capture region as data” — TorReader PDF");
        okText = QStringLiteral("Enable Capture");
        body = QStringLiteral(
            "<b>Hold Ctrl, drag over a region, then right-click.</b><br><br>"
            "By clicking <b>Enable</b>, you get:<br>"
            "• Copy as <b>Markdown</b><br>"
            "• Copy as <b>table (TSV)</b> — paste straight into Excel<br>"
            "• Save as <b>.xlsx</b> or <b>.csv</b><br><br>"
            "Text is read from the PDF text layer on this machine; scanned pages use the "
            "OCR engine that ships with the app. <b>No document or text is uploaded anywhere.</b><br>"
            "<i>To turn it off: right-click this button.</i>");
        break;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(title);
    dlg.setFixedWidth(440);
    dlg.setWindowModality(Qt::ApplicationModal);

    auto* layout = new QVBoxLayout(&dlg);
    layout->setSpacing(12);
    layout->setContentsMargins(20, 20, 20, 20);

    auto* label = new QLabel;
    label->setText(body);
    label->setWordWrap(true);
    label->setTextFormat(Qt::RichText);
    layout->addWidget(label);

    auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    btns->button(QDialogButtonBox::Ok)->setText(okText);
    btns->button(QDialogButtonBox::Ok)->setMinimumWidth(180);
    btns->button(QDialogButtonBox::Cancel)->setText("Cancel");
    layout->addWidget(btns);
    QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    dlg.raise();
    dlg.activateWindow();
    const bool accepted = (dlg.exec() == QDialog::Accepted);
    qWarning().noquote() << "[ext] consent" << extButtonLabel(f)
                         << (accepted ? "ACCEPTED" : "DECLINED");
    if (!accepted) return false;                    // KHÔNG ghi gì
    extfeat::setFlag(extKey(f), true);              // ghi INI (không registry)
    return true;
}

void MainWindow::extResetConsent(ExtFeature f) {
    extfeat::setFlag(extKey(f), false);
    if (f >= 0 && f < 2 && m_extActs[f]) m_extActs[f]->setChecked(false);
    QMessageBox::information(this, QStringLiteral("Consent reset"),
        QStringLiteral("<b>%1 is off.</b><br><br>"
                       "The consent has been forgotten — the next click asks again.<br>"
                       "Nothing is written to the registry and no file is touched.")
            .arg(extButtonLabel(f)));
}

void MainWindow::extInfo(ExtFeature f) {
    switch (f) {
    case ExtProtectOriginal:
        QMessageBox::information(this, QStringLiteral("Never overwrite the original"),
            QStringLiteral("<b>Protection is on.</b><br><br>"
                           "Ctrl+S writes <i>“name (TorReader).pdf”</i> next to your file, "
                           "then <i>“(TorReader 2)”</i>… The original is never opened for writing "
                           "and the tab shows <b>⧉</b>.<br><br>"
                           "<i>To turn it off: right-click the Protect Original button.</i>"));
        break;
    case ExtCaptureRegion:
        QMessageBox::information(this, QStringLiteral("Capture region as data"),
            QStringLiteral("<b>Capture is on.</b><br><br>"
                           "Hold <b>Ctrl</b> and drag over a region, then <b>right-click</b>: "
                           "Copy as Markdown, Copy as table (TSV), Save .xlsx, Save .csv.<br>"
                           "Works in both Single and Continuous modes.<br><br>"
                           "<i>To turn it off: right-click the Capture Data button.</i>"));
        break;
    }
}

// Một nút = một tính năng. Trạng thái "đang bật" hiện bằng nút đang nhấn (checked);
// chưa đồng ý thì nút nằm phẳng như mọi nút khác ⇒ giao diện không lệch.
QAction* MainWindow::makeExtButton(QToolBar* tb, ExtFeature f) {
    const bool on = extfeat::flag(extKey(f));
    QAction* act = new QAction(extButtonLabel(f), this);
    act->setCheckable(true);
    act->setChecked(on);
    QString tip;
    switch (f) {
    case ExtProtectOriginal:
        tip = QStringLiteral("Never overwrite the original: Ctrl+S saves a new copy "
                             "“name (TorReader).pdf” next to your file\n"
                             "Right-click to turn it off and reset consent");
        break;
    case ExtCaptureRegion:
        tip = QStringLiteral("Capture a region as Markdown, table (TSV) or Excel (.xlsx/.csv): "
                             "hold Ctrl, drag over the page, then right-click\n"
                             "Right-click this button to turn it off and reset consent");
        break;
    }
    act->setToolTip(tip);
    act->setStatusTip(tip);
    // Icon + id để BrandTheme gắn hình (thanh công cụ là ICON-ONLY, xem kMap).
    const char* cmdId = (f == ExtProtectOriginal) ? "ext.protect" : "ext.capture";
    TrCmd::bindAction(act, QString::fromLatin1(cmdId), QStringLiteral("toolbar"));
    m_extActs[f] = act;

    connect(act, &QAction::triggered, this, [this, f] {
        if (!extEnsureConsent(f)) {
            if (m_extActs[f]) m_extActs[f]->setChecked(extfeat::flag(extKey(f)));
            showToast(QStringLiteral("Not enabled — nothing was changed."), 3000);
            return;
        }
        if (m_extActs[f]) m_extActs[f]->setChecked(true);
        extInfo(f);
    });
    tb->addAction(act);

    if (auto* btn = qobject_cast<QToolButton*>(tb->widgetForAction(act))) {
        btn->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(btn, &QToolButton::customContextMenuRequested, this,
                [this, f, btn](const QPoint& pos) {
            QMenu m(this);
            m.addAction(QStringLiteral("\xE2\x9A\xA0 Reset %1 Consent").arg(extButtonLabel(f)),
                        [this, f] { extResetConsent(f); });
            m.exec(btn->mapToGlobal(pos));
        });
    }
    return act;
}

// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 — chạy một mục trong DANH MỤC TOOL (menu Tools + sidebar trái dùng chung)
// ══════════════════════════════════════════════════════════════════════════════
void MainWindow::runToolEntry(const QString& id) {
    if (id == QLatin1String(trt3::op::VerifyOcr)) return;
#if !defined(TORREADER_PRIVATE)
    if (id == QLatin1String("conv.totable") || id == QLatin1String("ext.capture")
        || id == QLatin1String(trt3::op::VerifyOcr)) return;
#endif
    const toolcat::Entry* e = toolcat::find(id);
    const toolcat::Kind kind = e ? e->kind : toolcat::Kind::PdfTool;

    // ── máy in ảo (mục 4 spec) ─────────────────────────────────────────────
    if (kind == toolcat::Kind::Printer) {
        if (vprint::isStoreBuild()) {
            showToast(QStringLiteral("The Store build cannot install a printer."), 4000);
            return;
        }
        if (id == QLatin1String("printer.dialog")) {
            PrinterDialog dlg(this);
            dlg.exec();
            return;
        }
        if (id == QLatin1String("printer.spool")) {
            QDir().mkpath(vprint::spoolDir());
            QDesktopServices::openUrl(QUrl::fromLocalFile(vprint::spoolDir()));
            return;
        }
        const bool installing = (id == QLatin1String("printer.install"));
        QApplication::setOverrideCursor(Qt::WaitCursor);
        auto* w = new QFutureWatcher<QString>(this);
        connect(w, &QFutureWatcher<QString>::finished, this, [this, w, installing] {
            const QString err = w->result();
            w->deleteLater();
            QApplication::restoreOverrideCursor();
            if (err.isEmpty())
                showToast(installing
                              ? QStringLiteral("“TorReader PDF” is ready — print to it from any app.")
                              : QStringLiteral("“TorReader PDF” was removed."), 5000);
            else
                showToast((installing ? QStringLiteral("Install failed: ")
                                      : QStringLiteral("Remove failed: ")) + err, 8000);
        });
        w->setFuture(QtConcurrent::run([installing] {
            QString err;
            const bool ok = installing ? vprint::install(&err) : vprint::uninstall(&err);
            return ok ? QString() : err;
        }));
        return;
    }

    // ── Compare & Inspect (mục 1–3 nhóm Compare & Inspect) ─────────────────
    if (kind == toolcat::Kind::Inspect) {
        auto* t = currentTab();
        const bool haveDoc = t && t->doc && t->doc->isOpen();
        const QString cur = haveDoc
                                ? (t->originalPath.isEmpty() ? t->doc->filePath() : t->originalPath)
                                : QString();

        if (id == QLatin1String("inspect.compare")) {
            // So sánh được cả khi chưa mở tài liệu nào; nếu đang mở thì lấy làm bên A.
            CompareDialog dlg(cur, this);
            dlg.exec();
            return;
        }
        if (id == QLatin1String("inspect.crosscheck")) {
            QStringList paths;
            for (auto* docTab : m_openDocs) {
                const auto path = docTab->originalPath;
                if (path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive) && !paths.contains(path)) paths.append(path);
            }
            auto* dialog = new CrossCheckDialog(paths, this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->show();
            return;
        }
        if (id == QLatin1String("file.properties")) {
            onFileProperties();
            return;
        }
        if (id == QLatin1String("inspect.attach")) {
            if (!haveDoc) {
                showToast(QStringLiteral("Open a PDF first."), 3000);
                return;
            }
            AttachDialog dlg(cur, this);
            connect(&dlg, &AttachDialog::fileChanged, this, [this](const QString& p) {
                showToast(QStringLiteral("Saved a new copy: %1").arg(QFileInfo(p).fileName().normalized(QString::NormalizationForm_C)), 5000);
            });
            dlg.exec();
            return;
        }
        return;
    }

    // ── TR-T2: hộp thoại Convert / Redact / Forms / Edit metadata ───────────
    if (kind == toolcat::Kind::Dialog) {
        auto* tab = currentTab();
        const bool have = tab && tab->doc && tab->doc->isOpen();
        const QString cur = have ? (tab->originalPath.isEmpty() ? tab->doc->filePath()
                                                                : tab->originalPath)
                                 : QString();
        const QString startDir = cur.isEmpty() ? QDir::homePath() : QFileInfo(cur).absolutePath();

        if (id == QLatin1String("conv.images") || id == QLatin1String("conv.text")) {
            ConvertToPdfDialog dlg(startDir, this);
            dlg.exec();
            return;
        }
        if (id == QLatin1String("meta.edit")) {
            if (!have) { showToast(QStringLiteral("Open a PDF first."), 3000); return; }
            MetaEditDialog dlg(cur, this);
            dlg.exec();
            return;
        }
        // các mục còn lại đều cần tài liệu đang mở
        if (!have) {
            showToast(QStringLiteral("Open a PDF first."), 3000);
            return;
        }
        if (id == QLatin1String("conv.toimages") || id == QLatin1String("conv.totext") ||
            id == QLatin1String("conv.tosvg") || id == QLatin1String("conv.totable")) {
            ConvertFromPdfDialog dlg(cur, this);
            dlg.exec();
            return;
        }
        if (id == QLatin1String("redact.area")) {
            if (m_contentEditRedactHandler) {
                m_contentEditRedactHandler(tab->serial);
                return;
            }
            RedactDialog dlg(cur, this);
            if (dlg.exec() == QDialog::Accepted && !dlg.outputPath().isEmpty())
                openFile(dlg.outputPath());
            return;
        }
        if (id == QLatin1String("form.fill")) {
            FormDialog dlg(cur, this);
            dlg.exec();
            return;
        }
        return;
    }

    // ── TR-T3: Page Layout / Add to Pages / Optimize / Sign / OCR / Convert ─
    if (kind == toolcat::Kind::T3) {
        auto* tab = currentTab();
        const bool have = tab && tab->doc && tab->doc->isOpen();
        const QString cur = have ? (tab->originalPath.isEmpty() ? tab->doc->filePath()
                                                                : tab->originalPath)
                                 : QString();

        // Ký số dùng lại đúng luồng đã có (chọn vùng ký, lưu, tự kiểm).
        if (id == QLatin1String("sign.digital")) { onSignPdf(); return; }

        if (id == QLatin1String(trt3::op::ValidateSign)) {
            if (!have) { showToast(QStringLiteral("Open a PDF first."), 3000); return; }
            ValidateSignDialog dlg(cur, this);
            dlg.exec();
            return;
        }
        if (id == QLatin1String(trt3::op::Bookmarks)) {
            if (!have) { showToast(QStringLiteral("Open a PDF first."), 3000); return; }
            BookmarksDialog dlg(cur, this);
            connect(&dlg, &BookmarksDialog::fileChanged, this, [this](const QString& p) {
                showToast(QStringLiteral("Saved %1").arg(QFileInfo(p).fileName().normalized(QString::NormalizationForm_C)), 5000);
            });
            if (dlg.exec() == QDialog::Accepted && !dlg.outputPath().isEmpty())
                openFile(dlg.outputPath());
            return;
        }
        if (!have) { showToast(QStringLiteral("Open a PDF first."), 3000); return; }

        T3ToolDialog dlg(id, cur, this);
        connect(&dlg, &T3ToolDialog::finished, this, [this](bool ok, const QString& out) {
            if (ok && !out.isEmpty())
                showToast(QStringLiteral("Saved %1").arg(QFileInfo(out).fileName().normalized(QString::NormalizationForm_C)), 4000);
        });
        const int rc = dlg.exec();
        if (rc == QDialog::Accepted && dlg.openRequested() && !dlg.outputPath().isEmpty()) {
            const QString out = dlg.outputPath();
            if (out.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
                openFile(out);
            } else {
                // CSV/JSON/PNG: mở thư mục chứa tệp thay vì mở như tài liệu.
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(out).absolutePath()));
            }
        }
        return;
    }

    // ── lệnh có sẵn của app ────────────────────────────────────────────────
    if (kind == toolcat::Kind::Command) {
        if (!m_openDocs.isEmpty()) ensureFileTabActive();
        if (id == QLatin1String("page.insert")) {
            auto* tab = currentTab();
            if (!tab || !tab->doc || !tab->doc->isOpen()) { showToast(QStringLiteral("Open a PDF first."), 3000); return; }
            QMenu menu;
            menu.addAction(QStringLiteral("Before Current Page"), this, [this, tab] { pageInsertFromFile(tab->currentPage); });
            menu.addAction(QStringLiteral("After Current Page"), this, [this, tab] { pageInsertFromFile(tab->currentPage + 1); });
            menu.exec(QCursor::pos());
            return;
        }
        if (id == QLatin1String("sign.finalize")) { onFinalizeSignature(); return; }
        if (id == QLatin1String("sign.cancel")) { onCancelSignature(); return; }
        if (id == QLatin1String("page.delete") || id == QLatin1String("page.extract") ||
            id == QLatin1String("page.options")) {
            auto* tab = currentTab();
            if (!tab || !tab->doc || !tab->doc->isOpen()) { showToast(QStringLiteral("Open a PDF first."), 3000); return; }
            if (id == QLatin1String("page.delete")) pageDeleteAt(tab->currentPage);
            else if (id == QLatin1String("page.extract")) pageExtractAt(tab->currentPage);
            else showThumbnailContextMenu(tab->currentPage, QCursor::pos());
            return;
        }
        TrCmd::run(id);
        return;
    }

    // ── tool PDF (qpdf + PDFium) ───────────────────────────────────────────
    DocTab* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) {
        showToast(QStringLiteral("Open a PDF first."), 3000);
        return;
    }
    const QString src = t->originalPath;
    ToolRunDialog dlg(id, src, this);
    connect(&dlg, &ToolRunDialog::finished, this, [this](bool ok, const QString& out) {
        if (ok && !out.isEmpty())
            showToast(QStringLiteral("Saved %1").arg(QFileInfo(out).fileName().normalized(QString::NormalizationForm_C)), 4000);
    });
    const int rc = dlg.exec();
    if (rc == QDialog::Accepted && dlg.openRequested() && !dlg.outputPath().isEmpty())
        openFile(dlg.outputPath());
}

// TR-T1 mục 4 — nghe thư mục spool của máy in ảo; có PDF mới thì mở lên.
void MainWindow::initSpoolWatcher() {
    if (vprint::isStoreBuild()) return;      // bản Store: không có máy in ⇒ không nghe
    if (m_spoolWatcher) return;
    m_spoolWatcher = new SpoolWatcher(this);
    connect(m_spoolWatcher, &SpoolWatcher::pdfReady, this, [this](const QString& path) {
        qInfo().noquote() << "[printer] open" << path;
        openFile(path);
        showToast(QStringLiteral("Printed → %1").arg(QFileInfo(path).fileName().normalized(QString::NormalizationForm_C)), 4000);
    });
    m_spoolWatcher->start();
}

// ── #3: menu chuột phải sau khi Ctrl+kéo chọn vùng ──────────────────────────
void MainWindow::buildCaptureMenu(QMenu& menu, QAction** trAct, QAction** mdAct,
                                 QAction** tsvAct, QAction** xlsxAct, QAction** csvAct) {
    *trAct   = menu.addAction(QStringLiteral("Translate selection"));
    menu.addSeparator();
    *mdAct   = menu.addAction(QStringLiteral("Copy as Markdown"));
    *tsvAct  = menu.addAction(QStringLiteral("Copy as table (TSV) — paste into Excel"));
    menu.addSeparator();
    *xlsxAct = menu.addAction(QStringLiteral("Save as .xlsx…"));
    *csvAct  = menu.addAction(QStringLiteral("Save as .csv…"));
    auto* pngAct = menu.addAction(QStringLiteral("Save as PNG…"));
    pngAct->setObjectName(QStringLiteral("capturePng"));
    menu.setObjectName(QStringLiteral("captureRegionMenu"));
}

QStringList MainWindow::probeCaptureMenuTexts() {
    QMenu m(this);
    QAction *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr, *e = nullptr;
    buildCaptureMenu(m, &a, &b, &c, &d, &e);
    QStringList out;
    for (QAction* act : m.actions())
        if (!act->isSeparator()) out << act->text();
    return out;
}

void MainWindow::onCaptureRegionMenu(int pageIdx, const QRectF& rectPts, const QPoint& globalPos) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;

    QMenu menu(this);
    QAction *trAct = nullptr, *mdAct = nullptr, *tsvAct = nullptr, *xlsxAct = nullptr, *csvAct = nullptr;
    buildCaptureMenu(menu, &trAct, &mdAct, &tsvAct, &xlsxAct, &csvAct);
    QAction* chosen = menu.exec(globalPos);
    if (!chosen) return;

    if (chosen->objectName() == QLatin1String("capturePng")) {
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Save region as PNG"),
            QStringLiteral("capture.png"), QStringLiteral("PNG image (*.png)"));
        if (!path.isEmpty())
            showToast(saveRegionImage(pageIdx, rectPts, path) ? QStringLiteral("Region saved as PNG")
                                                            : QStringLiteral("Could not save PNG"), 5000);
        return;
    }

    if (chosen == trAct) {                 // giữ nguyên hành vi cũ (dịch inline)
        m_captureBypass = true;
        onTextRegionSelected(pageIdx, rectPts, globalPos);
        m_captureBypass = false;
        return;
    }

    QFileInfo fi(t->originalPath);
    const QString stem = (fi.completeBaseName().isEmpty() ? QStringLiteral("capture")
                                                          : fi.completeBaseName())
                       + QStringLiteral(" page %1").arg(pageIdx + 1);
    const QString startDir = fi.absolutePath();

    if (chosen == mdAct || chosen == tsvAct) {
        const QString kind = (chosen == mdAct) ? QStringLiteral("md") : QStringLiteral("tsv");
        const QString st = captureRegionData(pageIdx, rectPts, kind, QString());
        showToast(st.isEmpty() ? QStringLiteral("Capture failed — no text in that region")
                               : st + QStringLiteral(" — copied to clipboard"), 5000);
        return;
    }

    const bool xlsx = (chosen == xlsxAct);
    QString out = QFileDialog::getSaveFileName(this,
        xlsx ? QStringLiteral("Save table as .xlsx") : QStringLiteral("Save table as .csv"),
        QDir(startDir).filePath(stem + (xlsx ? QStringLiteral(".xlsx") : QStringLiteral(".csv"))),
        xlsx ? QStringLiteral("Excel Workbook (*.xlsx)") : QStringLiteral("CSV (*.csv)"));
    if (out.isEmpty()) return;
    if (xlsx && !out.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive)) out += QStringLiteral(".xlsx");
    if (!xlsx && !out.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive)) out += QStringLiteral(".csv");

    const QString st = captureRegionData(pageIdx, rectPts,
                                         xlsx ? QStringLiteral("xlsx") : QStringLiteral("csv"), out);
    showToast(st.isEmpty() ? QStringLiteral("Capture failed — no text in that region") : st, 6000);
}

QString MainWindow::captureRegionData(int page, const QRectF& rectPts,
                                      const QString& kind, const QString& outPath) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return QString();

#ifdef TORREADER_PRIVATE
    const tablex::Result r = tablex::extractRegion(t->doc->raw(), page, rectPts, /*allowOcr=*/true);
    if (!r.ok()) return QStringLiteral("Capture failed: %1").arg(r.error);
#else
    return QStringLiteral("Capture data is not included in this public build");
#endif

#ifdef TORREADER_PRIVATE
    const QString summary = QStringLiteral("Captured %1 rows × %2 cols (%3, %4 rules)")
                                .arg(r.grid.rows.size()).arg(r.grid.maxCols())
                                .arg(r.source).arg(r.ruleCount);
#endif

    auto put = [&](const QString& text) -> bool {
        if (outPath.isEmpty()) {
            if (auto* cb = QGuiApplication::clipboard()) { cb->setText(text); return true; }
            return false;
        }
        QSaveFile f(outPath);
        if (!f.open(QIODevice::WriteOnly)) return false;
        f.write(text.toUtf8());
        return f.commit();
    };

#ifdef TORREADER_PRIVATE
    if (kind == QLatin1String("md"))   return put(tablex::toMarkdown(r.grid)) ? summary : QString();
    if (kind == QLatin1String("tsv"))  return put(tablex::toTsv(r.grid)) ? summary : QString();
    if (kind == QLatin1String("csv"))  return put(tablex::toCsv(r.grid)) ? summary : QString();
    if (kind == QLatin1String("xlsx")) {
        QString err;
        if (!tablex::writeXlsx(outPath, r.grid, &err))
            return QStringLiteral("Capture failed: %1").arg(err);
        return summary;
    }
#endif
    return QString();
}

bool MainWindow::saveRegionImage(int page, const QRectF& rectPts, const QString& outPath) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return false;
    FPDF_DOCUMENT doc = t->doc->raw();

    QImage full;
    double pageW = 0, pageH = 0;
    {
        TimedPdfiumLock lock(__FILE__, __LINE__, page);
        FPDF_PAGE pg = FPDF_LoadPage(doc, page);
        if (!pg) return false;
        pageW = FPDF_GetPageWidth(pg);
        pageH = FPDF_GetPageHeight(pg);
        const double scale = 2.0;
        const int w = qMax(1, int(pageW * scale));
        const int h = qMax(1, int(pageH * scale));
        full = QImage(w, h, QImage::Format_RGB32);
        full.fill(Qt::white);
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRx, full.bits(), int(full.bytesPerLine()));
        if (!bmp) { FPDF_ClosePage(pg); return false; }
        FPDF_RenderPageBitmap(bmp, pg, 0, 0, w, h, 0, FPDF_ANNOT);
        FPDFBitmap_Destroy(bmp);
        FPDF_ClosePage(pg);
    }
    if (full.isNull()) return false;

    // Bitmap render của PDFium có trục y HƯỚNG XUỐNG ⇒ mép trên ảnh = y LỚN NHẤT.
    const double scale = double(full.width()) / (pageW > 0 ? pageW : 1.0);
    const double yTop = qMax(rectPts.top(), rectPts.bottom());
    const double yBot = qMin(rectPts.top(), rectPts.bottom());
    QRect crop(qRound(qMin(rectPts.left(), rectPts.right()) * scale),
               qRound((pageH - yTop) * scale),
               qRound(rectPts.width() * scale),
               qRound((yTop - yBot) * scale));
    crop = crop.intersected(full.rect());
    if (crop.width() < 2 || crop.height() < 2) return false;
    QImage out = full.copy(crop);
    {
        QPainter p(&out);
        p.setPen(QPen(QColor(220, 30, 30), 3));
        p.drawRect(out.rect().adjusted(1, 1, -2, -2));
    }
    return out.save(outPath, "PNG");
}

QString MainWindow::probeCapture(int page, QRectF rectPts, const QString& outDir) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return QStringLiteral("NO_TAB");
    QDir().mkpath(outDir);
    QFileInfo fi(t->originalPath);
    const QString stem = fi.completeBaseName() + QStringLiteral("_p%1").arg(page + 1);
    QStringList parts;
    parts << QStringLiteral("png=%1").arg(
        saveRegionImage(page, rectPts, QDir(outDir).filePath(stem + QStringLiteral("_region.png"))) ? 1 : 0);
    for (const QString& kind : { QStringLiteral("md"), QStringLiteral("tsv"),
                                 QStringLiteral("csv"), QStringLiteral("xlsx") }) {
        const QString out = QDir(outDir).filePath(stem + QLatin1Char('.') + kind);
        const QString st = captureRegionData(page, rectPts, kind, out);
        parts << QStringLiteral("%1=%2").arg(kind, st.isEmpty() ? QStringLiteral("FAIL") : st);
    }
    return parts.join(QStringLiteral(" | "));
}

// Probe-only (#4): sửa 1 note rồi chạy ĐÚNG đường Ctrl+S `times` lần.
QString MainWindow::probeProtectedSave(int times) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return QStringLiteral("NO_TAB");
    if (t->pristinePath.isEmpty()) t->pristinePath = t->originalPath;
    QStringList parts;
    for (int i = 0; i < times; ++i) {
        probeCreateNote(t->currentPage, 40.0 + i * 20.0, 40.0 + i * 20.0);
        t->dirty = true;
        updateTabDirty(t);
        onSaveFile();
        // Đường lưu của 2.5.0 là nhiều nhịp (ghi tmp → vá /AP nền → thay tệp → mở lại).
        // Người dùng thật bấm Ctrl+S lần hai SAU KHI lần một xong (cổng chặn phím
        // trong lúc lưu). Probe phải chờ đúng như vậy, nếu không sẽ đo nhầm.
        for (int k = 0; k < 400; ++k) {
            QCoreApplication::processEvents();
            QThread::msleep(20);
            if (!t->dirty) break;
        }
        for (int k = 0; k < 10; ++k) { QCoreApplication::processEvents(); QThread::msleep(20); }
        parts << QStringLiteral("save%1=%2").arg(i + 1).arg(t->originalPath);
    }
    parts << QStringLiteral("tab=%1").arg(t->originalPath)
          << QStringLiteral("pristine=%1").arg(t->pristinePath)
          << QStringLiteral("copy=%1").arg(t->isCopy ? 1 : 0)
          << QStringLiteral("dirty=%1").arg(t->dirty ? 1 : 0);
    return parts.join(QLatin1Char('|'));
}

// ══════════════════════════════════════════════════════════════════════════════
// TR-AG5 — probe đo ICON + nghiệm thu "AI thật gọi công cụ"
// ══════════════════════════════════════════════════════════════════════════════
QImage MainWindow::probeGrabToolBar() const {
    for (QToolBar* tb : findChildren<QToolBar*>())
        if (tb->isVisible() && tb->windowTitle() == QLatin1String("Actions"))
            return tb->grab().toImage();
    return QImage();
}

void MainWindow::probeSetThemeMode(int mode) {
    const BrandTheme::Mode m = (mode == 1) ? BrandTheme::Mode::Dark
                             : (mode == 2) ? BrandTheme::Mode::HighContrast
                                           : BrandTheme::Mode::Light;
    queueThemeSteps(m, false);      // persist=false ⇒ KHÔNG ghi QSettings
    flushThemeSteps();
}

QString MainWindow::probeExtToolTips() {
    QStringList out;
    for (int i = 0; i < 2; ++i)
        if (m_extActs[i]) out << QStringLiteral("%1=[%2]").arg(extButtonLabel(ExtFeature(i)),
                                                              m_extActs[i]->toolTip().replace(QLatin1Char('\n'), QLatin1String(" | ")));
    return out.join(QStringLiteral("  ;  "));
}

QString MainWindow::probeAnnotState() {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return QStringLiteral("NO_TAB");
    const int page = t->currentPage;
    QStringList out;
    out << QStringLiteral("page=%1").arg(page + 1)
        << QStringLiteral("count=%1").arg(t->annotMgr->annotCount(page))
        << QStringLiteral("dirty=%1").arg(t->dirty ? 1 : 0);
    QJsonArray annotations;
    for (const AnnotInfo& info : t->annotMgr->loadPage(page))
        annotations.append(QJsonObject{{"type", info.type}, {"text", info.text}, {"uid", info.uid}});
    const QJsonObject r{{"page", page + 1}, {"annotations", annotations}};
    out << QStringLiteral("json=%1").arg(QString::fromUtf8(
        QJsonDocument(r).toJson(QJsonDocument::Compact)));
    return out.join(QLatin1Char(' '));
}

QString MainWindow::probeUndoRedoCounts(int nUndo, int nRedo) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return QStringLiteral("NO_TAB");
    const int page = t->currentPage;
    QStringList out;
    out << QStringLiteral("before=%1").arg(t->annotMgr->annotCount(page));
    const int nU = (nUndo < 0) ? qMin(10, t->annotMgr->annotCount(page)) : nUndo;
    for (int i = 0; i < nU; ++i) {
        doUndo();
        for (int k = 0; k < 20; ++k) { QCoreApplication::processEvents(); QThread::msleep(20); }
        out << QStringLiteral("undo%1=%2").arg(i + 1).arg(t->annotMgr->annotCount(page));
    }
    for (int i = 0; i < nRedo; ++i) {
        doRedo();
        for (int k = 0; k < 20; ++k) { QCoreApplication::processEvents(); QThread::msleep(20); }
        out << QStringLiteral("redo%1=%2").arg(i + 1).arg(t->annotMgr->annotCount(page));
    }
    return out.join(QLatin1Char('|'));
}

// Vẽ trang bằng PDFium (cờ FPDF_ANNOT ⇒ ảnh có cả
// highlight/note) — bằng chứng "app hiện đúng" không phụ thuộc GL.
QString MainWindow::probeSavePagePng(int page1, const QString& pngPath) {
    auto* tab = currentTab();
    if (!tab || !tab->doc || page1 < 1 || page1 > tab->doc->pageCount()) return QStringLiteral("ERR");
    TimedPdfiumLock lock(__FILE__, __LINE__, page1 - 1);
    FPDF_PAGE page = FPDF_LoadPage(tab->doc->raw(), page1 - 1);
    if (!page) return QStringLiteral("ERR");
    const int width = qMax(1, qRound(FPDF_GetPageWidth(page) * 150.0 / 72));
    const int height = qMax(1, qRound(FPDF_GetPageHeight(page) * 150.0 / 72));
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::white);
    FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(width, height, FPDFBitmap_BGRx, image.bits(), int(image.bytesPerLine()));
    if (bitmap) {
        FPDF_RenderPageBitmap(bitmap, page, 0, 0, width, height, 0, FPDF_ANNOT);
        FPDFBitmap_Destroy(bitmap);
    }
    FPDF_ClosePage(page);
    if (!bitmap || !image.save(pngPath)) return QStringLiteral("NO_WRITE");
    return QStringLiteral("ok bytes=%1").arg(QFileInfo(pngPath).size());
}

QString MainWindow::probeAddMarkup(int page, const QString& kind, const QRectF& rect, const QColor& color) {
    auto* tab = currentTab();
    if (!tab || !tab->doc || !tab->annotLayer || page < 0 || page >= tab->doc->pageCount()) return QStringLiteral("ERR");
    static const QMap<QString, AnnotTool> tools{{"cloud", AnnotTool::Cloud}, {"arrow", AnnotTool::Arrow},
        {"rectangle", AnnotTool::Rectangle}, {"ellipse", AnnotTool::Ellipse}, {"highlight", AnnotTool::Highlight}};
    if (!tools.contains(kind) || !rect.isValid() || !color.isValid()) return QStringLiteral("ERR");
    AnnotStyle style;
    style.strokeColor = color;
    const auto info = PdfLinks::pageInfo(tab->doc->raw(), page);
    const QRectF display = pdfRectToDisp(rect, info.dispW, info.dispH, info.rot, info.boxX, info.boxY);
    // DE 28/12 muc 3: di qua hang doi markup nhu nguoi dung (queueMarkup), de cache trang duoc lam moi.
    const AnnotStyle saved = m_annotStyle;
    m_annotStyle = style;
    queueMarkup(tab, page, tools.value(kind), display.topLeft(), display.bottomRight(), {});
    m_annotStyle = saved;
    return QStringLiteral("ok");
}

void MainWindow::probeExtSetFlag(int which, bool on) {
    if (which < 0 || which > 1) return;
    extfeat::setFlag(extKey(ExtFeature(which)), on);
    if (m_extActs[which]) m_extActs[which]->setChecked(on);
}

bool MainWindow::probeExtFlag(int which) {
    if (which < 0 || which > 1) return false;
    return extfeat::flag(extKey(ExtFeature(which)));
}

void MainWindow::probeExtTrigger(int which) {
    if (which < 0 || which > 2 || !m_extActs[which]) return;
    m_extActs[which]->trigger();      // ĐÚNG đường người dùng bấm (hộp đồng ý nằm trong đây)
}

void MainWindow::probeExtReset(int which) {
    if (which < 0 || which > 1) return;
    extResetConsent(ExtFeature(which));   // ĐÚNG đường chuột phải → Reset
}


// ── Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE) ──────────────────────────

// View bao: nguoi dung keo chuot/chon chu. Ghi vao DocTab::textSel + day rect.
void MainWindow::onTextSelectionChanged(int anchorPage, int anchorChar,
                                        int focusPage, int focusChar) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    // Chuan hoa theo thu tu doc: nguoi dung keo nguoc len tren van chon dung.
    if (focusPage < anchorPage
        || (focusPage == anchorPage && focusChar < anchorChar)) {
        qSwap(anchorPage, focusPage);
        qSwap(anchorChar, focusChar);
    }
    if (anchorPage < 0 || anchorChar < 0 || focusPage < 0 || focusChar < 0) {
        clearTextSelection();
        return;
    }
    t->textSel = { anchorPage, anchorChar, focusPage, focusChar, true };
    pushSelectionToViews(t);
}

void MainWindow::onTextSelectionCleared() {
    clearTextSelection();
}

void MainWindow::clearTextSelection() {
    auto* t = currentTab();
    if (t) t->textSel = TextSel();
    if (m_continuousView) m_continuousView->clearSelectionRects();
    if (t && t->view) t->view->clearSelectionRects();
}

void MainWindow::pushSelectionToViews(DocTab* t) {
    if (!t || !t->doc || !t->doc->isOpen() || !t->textSel.active) return;
    const TextSel& s = t->textSel;
    // rect toa do HIEN THI (giong highlight tim kiem: Y-down, da ap /Rotate).
    const QHash<int, QVector<QRectF>> byPage = TextSelection::rangeRectsByPageDisp(
        t->doc->raw(), s.anchorPage, s.anchorChar, s.focusPage, s.focusChar);
    QHash<int, QList<QRectF>> disp;
    for (auto it = byPage.constBegin(); it != byPage.constEnd(); ++it)
        disp.insert(it.key(), QList<QRectF>(it->begin(), it->end()));
    if (m_continuousView)
        m_continuousView->setSelectionRects(disp);
    if (t->view)
        t->view->setSelectionRects(disp.value(t->view->currentPage()));
}

// Chuot phai co vung chon → menu "Copy text" (goi tu ca 2 view).
void MainWindow::onCopySelectionRequested(QPoint globalPos) {
    auto* t = currentTab();
    if (!t || !t->textSel.active) return;
    QMenu menu(this);
    QAction* copyAct = menu.addAction("Copy text");
    copyAct->setShortcut(QKeySequence::Copy);
    connect(copyAct, &QAction::triggered, this, [this]{
        copyTextSelectionToClipboard();
    });
    menu.exec(globalPos);
}

// Ctrl+C / menu "Copy text": chep textForRange cua ca doan (nhieu trang noi
// voi nhau, giua trang them "\n").
void MainWindow::copyTextSelectionToClipboard() {
    auto* t = currentTab();
    if (!t || !t->textSel.active) return;
    const TextSel& s = t->textSel;
    const QString text = TextSelection::rangeText(
        t->doc->raw(), s.anchorPage, s.anchorChar, s.focusPage, s.focusChar);
    if (text.isEmpty()) {
        showToast("No selectable text in this area.", 4000);
        return;
    }
    QGuiApplication::clipboard()->setText(text);
    showToast(QString("Copied %1 character(s)").arg(text.size()), 2500);
}

// ── OCR qua thao tac chuot (SPEC_OCR_4) ───────────────────────────────────────

// Dem so ky tu trong trang (FPDFText_CountChars). Tra ve -1 neu loi.
// OcrTextCache co san "trang co chu" thi tra luon, khoi cham PDFium. Neu chua
// biet thi lay trang TU PageCache (KHONG FPDF_LoadPage/ClosePage — PageCache la
// chu so huu duy nhat cua FPDF_PAGE/TEXTPAGE, SPEC_PERF_HEAVYPAGE R1).
bool MainWindow::pageHasTextSync(FPDF_DOCUMENT doc, int pageIndex) {
    if (!doc || pageIndex < 0) return false;
    // Bo dem "trang co chu" da biet thi tra luon — khoi cham PDFium.
    const int cached = OcrTextCache::hasTextStatus(
        reinterpret_cast<OcrTextCache::DocHandle>(doc), pageIndex);
    if (cached != -1) return cached == 1;

    // DE 28/12 06h00 (muc 2): tren luong giao dien KHONG parse trang (PageCache::acquire co the 1 s+).
    // Cache lanh ⇒ tra "co chu" (khong hoi OCR, khong bat muc menu) va tinh nen; lan sau cache da co.
    if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
        static QMutex s_pending;
        static QSet<QPair<quintptr, int>> s_inFlight;
        const QPair<quintptr, int> key(reinterpret_cast<quintptr>(doc), pageIndex);
        bool launch = false;
        {
            QMutexLocker lk(&s_pending);
            if (!s_inFlight.contains(key)) { s_inFlight.insert(key); launch = true; }
        }
        if (launch) {
            QtConcurrent::run([doc, pageIndex, key]() {
                const bool h = MainWindow::pageHasTextSync(doc, pageIndex);   // nen: khong con la luong giao dien
                OcrTextCache::setHasText(reinterpret_cast<OcrTextCache::DocHandle>(doc), pageIndex, h);
                QMutexLocker lk(&s_pending);
                s_inFlight.remove(key);
            });
        }
        return true;
    }

    bool has = false;
    // DE 29/12 muc A: dang sua/chuot trong 2 s ⇒ KHONG nap trang tren luong UI (PageCache::acquire 105 ms giu khoa).
    // Coi nhu "khong biet" (cung nhanh khong lay duoc khoa ben duoi).
    if (editRecentNow() || inputRecentNow()) return true;
    {
        // DE 21/12 05h50 (muc 2): TryPdfiumLock — luong UI (menu chuot phai) khong cho khoa; luong nen van cho.
        TryPdfiumLock lock(__FILE__, __LINE__);
        if (!lock.held()) return true;   // khong biet ⇒ coi nhu co chu: khong hoi OCR, khong ghi cache gia
        FPDF_PAGE page = PageCache::acquire(doc, pageIndex);
        if (page) {
            PageCache::PageBorrow _b(doc, pageIndex);   // RAII — di cap voi acquire
            FPDF_TEXTPAGE tp = PageCache::textPage(doc, pageIndex);
            if (tp) has = (FPDFText_CountChars(tp) > 0);
        }
    }
    OcrTextCache::setHasText(reinterpret_cast<OcrTextCache::DocHandle>(doc),
                             pageIndex, has);
    return has;
}

bool MainWindow::pageNeedsOcr(FPDF_DOCUMENT doc, int pageIndex) {
    return doc && pageIndex >= 0
        && !pageHasTextSync(doc, pageIndex)
        && !OcrTextLayer::pageDone(doc, pageIndex);
}

bool MainWindow::docHasAnyText(FPDF_DOCUMENT doc, int currentPage) {
    if (!doc) return false;
    // 0927 LƯỢT 10 (--no-textpage): mau nay cung mo FPDFText_LoadPage tren TAI LIEU
    // CHINH (3 trang dau + trang hien tai) ⇒ chan de khong bo sót mot noi nao.
    if (trNoTextPage()) return false;
    // T9 (GOP 18/12 muc 3): neu bo dem "co chu" da biet 1 trong cac trang mau ⇒ tra true ngay, khong khoa PDFium.
    {
        const auto h = reinterpret_cast<OcrTextCache::DocHandle>(doc);
        for (int p = 0; p < 3; ++p)
            if (OcrTextCache::hasTextStatus(h, p) == 1) return true;
        if (currentPage >= 0 && OcrTextCache::hasTextStatus(h, currentPage) == 1) return true;
    }
    // Chi kiem MAU (3 trang dau + trang hien tai) de khoi nap toan bo file
    // tren luong giao dien — file nhieu trang (CAD) se treo khi Ctrl+F.
    // Mau du de quyet dinh co hoi OCR hay khong: tai lieu tu khoa co chu o
    // dau do thi it nhat roi vao cac trang dau hoac trang dang xem.
    // DE 21/12 05h50 (muc 2): luong UI khong cho khoa PDFium. Khong lay duoc khoa ⇒ coi nhu CO CHU:
    // tim binh thuong, khong hoi OCR lan nay (khong treo Ctrl+F, khong hop thoai sai).
    TryPdfiumLock lock(__FILE__, __LINE__);
    if (!lock.held()) return true;
    const int n = FPDF_GetPageCount(doc);
    QVector<int> sample;
    for (int p = 0; p < n && p < 3; ++p) sample.append(p);
    if (currentPage >= 0 && !sample.contains(currentPage)) sample.append(currentPage);
    for (int p : sample) {
        FPDF_PAGE page = FPDF_LoadPage(doc, p);
        if (!page) continue;
        int cnt = 0;
        FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
        if (tp) { cnt = FPDFText_CountChars(tp); FPDFText_ClosePage(tp); }
        FPDF_ClosePage(page);
        if (cnt > 0) return true;
    }
    return false;
}

// ── Dau vet OCR (SPEC_PROBE_LOG_SNAPSHOT muc 2) ─────────────────────────────
namespace {
struct OcrPageTrace {
    int     page  = -1;    // 0-based nhu trong may
    int     words = 0;
    qint64  ms    = 0;
    QString txtPath;
};

// Ghi van ban OCR ra <temp>/torreader-ocr/<ten-file-pdf>-p<N>.txt (N 1-based):
// dong dau la mo ta, sau do van ban xuong dong theo lineIndex, tu cung dong
// cach nhau 1 khoang trang. Day la thu owner mo ra doc de biet OCR doc duoc gi.
// Tra ve duong dan file, rong neu ghi khong duoc.
QString writeOcrTraceFile(const QString& pdfPath, int pageIndex,
                          const QVector<OcrWord>& words, qint64 ms) {
    const QString dir = QDir::tempPath() + QLatin1String("/torreader-ocr");
    if (!QDir().mkpath(dir)) return QString();
    QString base = QFileInfo(pdfPath).fileName();
    if (base.isEmpty()) base = QStringLiteral("untitled");
    base.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    const QString path = QStringLiteral("%1/%2-p%3.txt").arg(dir, base).arg(pageIndex + 1);

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) return QString();
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    ts << QStringLiteral("# %1 | page %2 | %3 words | %4 ms\n")
              .arg(pdfPath).arg(pageIndex + 1).arg(words.size()).arg(ms);
    // Gom theo lineIndex (QMap sap theo khoa = dung thu tu doc). Tu khong co
    // dong (lineIndex < 0) don xuong cuoi de khong mat chu.
    QMap<int, QStringList> byLine;
    QStringList noLine;
    for (const OcrWord& w : words) {
        if (w.lineIndex >= 0) byLine[w.lineIndex] << w.text;
        else                  noLine << w.text;
    }
    for (auto it = byLine.constBegin(); it != byLine.constEnd(); ++it)
        ts << it.value().join(QLatin1Char(' ')) << "\n";
    if (!noLine.isEmpty()) ts << noLine.join(QLatin1Char(' ')) << "\n";
    ts.flush();
    f.close();
    return path;
}
}  // namespace

void MainWindow::showOcrTraceMessage(int pageIndex, int words) {
    if (words > 0) {
        showToast(QStringLiteral("Recognized %1 words on page %2 — log saved")
                                     .arg(words).arg(pageIndex + 1), 5000);
    } else {
        // Im lang chinh la thu owner dang phan nan — luon chi ro noi de xem.
        const QString dir = QDir::toNativeSeparators(QDir::tempPath()
                                                     + QLatin1String("/torreader-ocr/"));
        showToast(QStringLiteral("No text recognized on page %1 — see %2")
                                     .arg(pageIndex + 1).arg(dir), 5000);
    }
}

// Chay OCR cho [firstPage..lastPage] o luong nen. Khong block giao dien.
// Chi nhan dang trang CHƯA OCR. xong thi bao cap nhat o gui (trang thai + renderer).
// langs: "vie+eng"/"vie"/"eng" (combo tab OCR). cancelFlag: set flag de huy
// giua chung (nut Cancel cua tab OCR).
void MainWindow::runOcr(FPDF_DOCUMENT doc, int firstPage, int lastPage, DocTab* tab,
                        const QString& sourceTag,
                        const QString& langs,
                        std::shared_ptr<QAtomicInt> cancelFlag) {
    if (!doc || !tab) return;
    QString whyNot;
    if (!OcrEngine::available(&whyNot)) {
        showToast("OCR unavailable: " + whyNot, 5000);
        return;
    }
    if (lastPage < firstPage) return;

    const int dpi = OcrEngine::kDefaultDpi;

    // Tranh chay chong: mot tab chi mot luot OCR (con trang dang chay thi bo qua).
    if (m_ocrWatcher && m_ocrWatcher->isRunning()) {
        showToast("Recognition already in progress…", 2500);
        return;
    }

    // Loc chi cac trang thuc su can OCR.
    QVector<int> pages;
    for (int p = firstPage; p <= lastPage; ++p)
        if (pageNeedsOcr(doc, p)) pages.append(p);
    if (pages.isEmpty()) {
        showToast("This page already has recognized text.", 3000);
        return;
    }

    // Co Cancel cho luot nay (OCR tab trong sidebar set flag, worker kiem giua cac trang).
    m_ocrCancel = cancelFlag ? cancelFlag : std::make_shared<QAtomicInt>(0);
    auto cancel = m_ocrCancel;
    const int totalPages = FPDF_GetPageCount(doc);

    m_ocrSourceTag = sourceTag;
    m_ocrWatcherFirst = pages.first();
    m_ocrWatcherLast  = pages.last();
    if (m_thumbPanel && m_thumbPanel->ocrPanel())
        m_thumbPanel->ocrPanel()->setOcrRunning(true);

    // Dau vet OCR: duong dan pdf lay o luong giao dien, danh sach ket qua chia
    // chung voi lambda ket thuc (worker ghi xong -> finished moi doc, khong dua).
    const QString pdfPath = tab->doc ? tab->doc->filePath() : QString();
    auto traces = QSharedPointer<QVector<OcrPageTrace>>::create();
    QPointer<MainWindow> self(this);

    auto* watcher = new QFutureWatcher<void>(this);
    m_ocrWatcher = watcher;
    connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher, tab, pages, traces, s = tab->serial]() {
        watcher->deleteLater();
        if (m_ocrWatcher == watcher) m_ocrWatcher = nullptr;
        m_ocrCancel.reset();
        if (m_thumbPanel && m_thumbPanel->ocrPanel())
            m_thumbPanel->ocrPanel()->setOcrRunning(false);
        // Tab co the da dong giua chung — khong dong cham vao UI cua no.
        if (!tabAlive(tab, s) || !tab->doc || !tab->doc->isOpen()) {
            m_pendingSelPage = -1;
            statusBar()->clearMessage();
            return;
        }
        // Lam moi renderer de thay chu OCR (highlight/search).
        for (int p : pages) {
            if (tab->renderer) tab->renderer->invalidatePage(p);
            // Text page dem cu chua lop OCR → xoa de FPDFText_* thay chu moi.
            TextSelection::closePage(tab->doc->raw(), p);
            // Cache "trang co chu" cu khong con dung (vua chen chu OCR vao trang).
            OcrTextCache::invalidatePage(
                reinterpret_cast<OcrTextCache::DocHandle>(tab->doc->raw()), p);
        }
        if (tab->renderer && tab->view && !m_fastMode)
            tab->renderer->requestPage(tab->currentPage, tab->zoom);
        if (tab->view) tab->view->invalidateTiles();
        if (m_continuousView) m_continuousView->invalidatePage(tab->currentPage);
        // Muc 2: bao ro so tu + noi luu dau vet cua trang OCR cuoi cung.
        if (traces->isEmpty()) statusBar()->clearMessage();
        else showOcrTraceMessage(traces->last().page, traces->last().words);
        // OCR do quet chon → ap lai vung chon cua nguoi dung.
        if (m_ocrSourceTag == QLatin1String("select") && m_pendingSelPage >= 0) {
            const int pg = m_pendingSelPage;
            const QRectF rc = m_pendingSelRect;
            const QPoint gp = m_pendingSelPos;
            m_pendingSelPage = -1;
            onTextRegionSelected(pg, rc, gp);
        }
        // OCR do nguoi dung chu dong bam Recognize (menu) → tu chuyen sang Select
        // de thay ngay chu dung duoc (SPEC_TEXT_UX_SELECT_COPY muc 4). Khong dong
        // cham vao "select" (nhanh do da co m_pendingSelPage).
        if (m_ocrSourceTag == QLatin1String("menu") && tab == currentTab()
            && tab->view && tab->view->tool() == PdfGpuView::ViewTool::Pan) {
            pushToolToViews(PdfGpuView::ViewTool::SelectText, 10);
            if (m_selectTextAct) m_selectTextAct->setChecked(true);
            showToast(
                "Text is now selectable — drag to select, right-click to copy", 5000);
        }
        // Sau OCR: trang dang xem con can OCR thi nhac MOT DONG o thanh trang thai
        // (SPEC_OCR_TAB phan 1c) — khong con dai nhac "No selectable text".
        if (tab == currentTab())
            notifyOcrStatusForPage(tab->currentPage);
    });
    showToast(QString("Recognizing text… (%1 page%2)")
                                 .arg(pages.size()).arg(pages.size() == 1 ? QString() : "s"), 0);
    // 🔴 LƯỢT 22: token đăng ký LÚC SPAWN (UI thread) + RAII move — beginClose thấy
    // cả OCR còn xếp hàng. Thân task chỉ chạm `doc` + shared state, không đọc t->.
    trdoc::Task task(doc, "ocr");
    watcher->setFuture(QtConcurrent::run([task = std::move(task), doc, pages, dpi, langs, totalPages, pdfPath,
                                          traces, self, cancel]() {
        for (int p : pages) {
            if (cancel->loadRelaxed() || task.cancelled()) break;   // nhan Cancel / dang dong
            QElapsedTimer timer;
            timer.start();
            const QVector<OcrWord> words =
                OcrEngine::recognizePage(doc, p, langs, dpi,
                                         [cancel] { return cancel->loadRelaxed() != 0; });
            if (cancel->loadRelaxed()) break;   // huy giua trang
            const qint64 ms = timer.elapsed();
            if (!words.isEmpty())
                OcrTextLayer::insertPage(doc, p, words);

            // Muc 2: de lai DAU VET DOC DUOC — file van ban + mot dong log.
            OcrPageTrace tr;
            tr.page    = p;
            tr.words   = int(words.size());
            tr.ms      = ms;
            tr.txtPath = writeOcrTraceFile(pdfPath, p, words, ms);
            traces->append(tr);
            qInfo().noquote() << QStringLiteral("[ocrtrace] page=%1 words=%2 ms=%3 file=%4")
                                     .arg(p + 1).arg(words.size()).arg(ms)
                                     .arg(tr.txtPath.isEmpty()
                                              ? QStringLiteral("(ghi khong duoc)")
                                              : tr.txtPath);
            // Thanh trang thai phai doi ngay sau TUNG trang (khong im lang) +
            // cap nhat panel OCR (tien do + so tu) qua tin hieu.
            QMetaObject::invokeMethod(qApp, [self, p, n = int(words.size()), totalPages] {
                if (!self) return;
                self->showOcrTraceMessage(p, n);
                self->ocrProgress(p + 1, totalPages);
                self->ocrPageFinished(p, n);
            }, Qt::QueuedConnection);
        }
    }));
}

void MainWindow::onOcrPageRequested(int pageIdx) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;
    runOcr(t->doc->raw(), pageIdx, pageIdx, t, QStringLiteral("menu"));
}

void MainWindow::onOcrAllRequested() {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;
    runOcr(t->doc->raw(), 0, t->doc->pageCount() - 1, t, QStringLiteral("menu"));
}

// Nut "Recognize whole document" o tab OCR (SPEC_OCR_TAB phan 1b) — day la hanh
// vi MAC DINH owner yeu cau: quet toan PDF chu khong phai chi 1 trang.
void MainWindow::onOcrWholeFromTab(const QString& langs) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;
    runOcr(t->doc->raw(), 0, t->doc->pageCount() - 1, t, QStringLiteral("tab"), langs);
}

void MainWindow::onOcrPageFromTab(const QString& langs) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen()) return;
    runOcr(t->doc->raw(), t->currentPage, t->currentPage, t, QStringLiteral("tab"), langs);
}

// Thay the dai nhac OCR mot hang (SPEC_OCR_TAB phan 1c): moi khi trang dang xem
// khong co chu, chi hien MOT DONG o thanh trang thai trong 5 giay. Khong chiem
// cho, khong can bam X.
// SPEC_PERF_DESK_ABOUT phan 1: LUOT DOI TRANG KHONG DUOC goi FPDF_LoadPage tren
// luong giao dien (file CAD co trang 2,18 trieu path — FPDF_LoadPage mat giay).
// => Chi doc OcrTextCache; chua co trong cache thi de onOcrNotifyTimeout (250ms
// debounce, chong doi khi lat nhanh) kiem bang QtConcurrent, xong moi cap nhat
// UI. Trang thai "chua biet" IM LANG — khong bao "no selectable text" vo can cu.
void MainWindow::notifyOcrStatusForPage(int pageIndex) {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    if (pageIndex != t->currentPage) return;
    if (!OcrEngine::available(nullptr)) return;
    m_ocrNotifyDoc  = t->doc->raw();
    m_ocrNotifyPage = pageIndex;
    m_ocrNotifyTimer->stop();
    m_ocrNotifyTimer->start();
    // Da co ket qua trong cache thi ap NGAY, khong cho debounce het han.
    if (OcrTextCache::hasTextStatus(
            reinterpret_cast<OcrTextCache::DocHandle>(m_ocrNotifyDoc), pageIndex) >= 0)
        applyOcrStatusNow();
}

void MainWindow::onOcrNotifyTimeout() {
    if (m_ocrNotifyPage < 0 || !m_ocrNotifyDoc) return;
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    if (t->doc->raw() != m_ocrNotifyDoc || t->currentPage != m_ocrNotifyPage) return;

    const int st = OcrTextCache::hasTextStatus(
        reinterpret_cast<OcrTextCache::DocHandle>(m_ocrNotifyDoc), m_ocrNotifyPage);
    if (st >= 0) { applyOcrStatusNow(); return; }

    // Chua biet: kiem o luong nen (giu s_pdfiumMutex o do, khong anh huong UI),
    // xong post lai cache + UI. QPointer phong tab/doc bi dong giua chung.
    FPDF_DOCUMENT doc = m_ocrNotifyDoc;
    const int page = m_ocrNotifyPage;
    // DE 22/12 muc 2: dang thao tac (chuot/phim trong 400 ms qua) ⇒ hoan dò OCR nen, khong tranh khoa PDFium voi thao tac.
#ifdef _WIN32
    {
        LASTINPUTINFO li{};
        li.cbSize = sizeof(li);
        if (GetLastInputInfo(&li)) {
            const DWORD idle = GetTickCount() - li.dwTime;
            if (idle < 400) { m_ocrNotifyTimer->start(int(400 - idle) + 20); return; }
        }
    }
#endif
    QPointer<MainWindow> self(this);
    // 🔴 LƯỢT 22: token lúc SPAWN + RAII move (probe mồ côi, future bị bỏ).
    trdoc::Task task(doc, "ocrProbeThanhbar");
    QtConcurrent::run([task = std::move(task), doc, page, self]() {
        const bool hasText = MainWindow::pageHasTextSync(doc, page);
        QMetaObject::invokeMethod(qApp, [self, doc, page, hasText]() {
            if (!self) return;
            OcrTextCache::setHasText(reinterpret_cast<OcrTextCache::DocHandle>(doc),
                                     page, hasText);
            auto* t = self->currentTab();
            if (!t || !t->doc || !t->doc->isOpen()) return;
            if (t->doc->raw() != doc || t->currentPage != page) return;
            self->applyOcrStatusNow();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::applyOcrStatusNow() {
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return;
    const int page = t->currentPage;
    const FPDF_DOCUMENT doc = t->doc->raw();
    const int st = OcrTextCache::hasTextStatus(
        reinterpret_cast<OcrTextCache::DocHandle>(doc), page);
    if (st == 0 && !OcrTextLayer::pageDone(doc, page))
        showToast("This page has no selectable text — see the OCR tab", 5000);
    if (m_thumbPanel && m_thumbPanel->ocrPanel())
        m_thumbPanel->ocrPanel()->refresh();
}

// Day cong cu xuong CA HAI view (PdfGpuView + ContinuousView) + log de nghiem thu
// bang so (SPEC_OCR_TAB phan 2.2 + muc NGHIEM THU 4). sidebarId: id nut cong cu
// sidebar can bat (Pan=0, Select=10), -1 = khong dong bo sidebar.
void MainWindow::pushToolToViews(PdfGpuView::ViewTool tool, int sidebarId) {
    if (sidebarId >= 2 && sidebarId <= 9) {
        if (auto* ct = currentTab()) {
            if (ct->doc && ct->doc->isOpen()) {
                PageCache::pin(ct->doc->raw(), ct->currentPage);
                PageCache::prefetch(ct->doc->raw(), ct->currentPage, "MainWindow:13325");
            }
        }
    }
    if (auto* t = currentTab()) {
        if (t->view) {
            t->view->setTool(tool);
            qInfo().noquote() << "[tool] set id=" << int(tool) << " view=gpu";
        }
    }
    if (m_continuousView) {
        m_continuousView->setTool(tool);
        qInfo().noquote() << "[tool] set id=" << int(tool) << " view=continuous";
    }
    if (sidebarId >= 0 && m_thumbPanel)
        m_thumbPanel->setActiveToolButton(sidebarId);
    if (sidebarId >= 0)
        syncCommentBar(sidebarId);
    // Log trang thai nut de nghiem thu bang so (SPEC_FIX_PICK_TOOL muc 3):
    // toolbarSelect = trang thai nut "Select" tren toolbar, pickBtn = nut
    // "Pick" (id 0) trong luoi Comments dang sang hay khong.
    qInfo().noquote() << QStringLiteral("[tool] state toolbarSelect=%1 pickBtn=%2")
        .arg(m_selectTextAct && m_selectTextAct->isChecked() ? "on" : "off",
             m_thumbPanel && m_thumbPanel->activeTool() == 0 ? "on" : "off");
}

// T16 (GOP 18/12 muc 3): Space giu = Pan tam thoi. Chi doi cong cu cua view (khong dong vao UI nut/sidebar),
// tha Space thi tra ve cong cu truoc do. Phim lap lai (autorepeat) bi bo qua.
PdfGpuView::ViewTool MainWindow::currentViewTool() const {
    if (m_continuousView && m_continuousView->isVisible()) return m_continuousView->tool();
    if (auto* t = const_cast<MainWindow*>(this)->currentTab(); t && t->view) return t->view->tool();
    return PdfGpuView::ViewTool::Pan;
}

void MainWindow::setViewToolNoUi(PdfGpuView::ViewTool tool) {
    if (auto* t = currentTab(); t && t->view) t->view->setTool(tool);
    if (m_continuousView) m_continuousView->setTool(tool);
}

void MainWindow::keyPressEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Space && !e->isAutoRepeat() && !m_spacePanActive && currentTab()
        && currentViewTool() != PdfGpuView::ViewTool::Pan) {
        m_spacePanPrev = currentViewTool();
        m_spacePanActive = true;
        setViewToolNoUi(PdfGpuView::ViewTool::Pan);
        e->accept();
        return;
    }
    QMainWindow::keyPressEvent(e);
}

void MainWindow::keyReleaseEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Space && !e->isAutoRepeat() && m_spacePanActive) {
        m_spacePanActive = false;
        setViewToolNoUi(m_spacePanPrev);
        e->accept();
        return;
    }
    QMainWindow::keyReleaseEvent(e);
}

void MainWindow::maybeAskOcrForSearch(const QString& query, Qt::CaseSensitivity cs) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen() || query.trimmed().isEmpty()) return;

    // Tai lieu CO chu o it nhat mot trang → tim binh thuong, khong hoi.
    if (docHasAnyText(t->doc->raw(), t->currentPage)) { handleSearchRequest(query, cs); return; }
    // Da hoi roi (dang OCR, da tra loi, hoac engine khong san sang) → khong hoi lai.
    if (m_ocrSearchAsked || !OcrEngine::available(nullptr)) {
        handleSearchRequest(query, cs);
        return;
    }

    const int pages = t->doc->pageCount();
    const int seconds = qMax(1, pages * 2);
    const auto b = QMessageBox::question(
        this, "No text in document",
        QString("This document has no text. Recognize it now?\n(about %1 seconds)")
            .arg(seconds),
        QMessageBox::Yes | QMessageBox::No);
    m_ocrSearchAsked = true;
    if (b != QMessageBox::Yes) { handleSearchRequest(query, cs); return; }

    m_ocrSearchPendingQuery = query;
    m_ocrSearchPendingCs = cs;
    m_ocrSourceTag = QStringLiteral("search");
    FPDF_DOCUMENT raw = t->doc->raw();
    showToast(QString("Recognizing text… (%1 pages)").arg(pages), 0);

    auto* watcher = new QFutureWatcher<void>(this);
    m_ocrWatcher = watcher;
    connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher, tab=t, s = t->serial]() {
        watcher->deleteLater();
        if (m_ocrWatcher == watcher) m_ocrWatcher = nullptr;
        if (!tabAlive(tab, s) || !tab->doc || !tab->doc->isOpen()) {
            m_ocrSearchPendingQuery.clear();
            statusBar()->clearMessage();
            return;
        }
        for (int p = 0; p < tab->doc->pageCount(); ++p) {
            if (tab->renderer) tab->renderer->invalidatePage(p);
            TextSelection::closePage(tab->doc->raw(), p);
        }
        if (tab->renderer && tab->view && !m_fastMode)
            tab->renderer->requestPage(tab->currentPage, tab->zoom);
        if (tab->view) tab->view->invalidateTiles();
        if (m_continuousView) m_continuousView->invalidatePage(tab->currentPage);
        statusBar()->clearMessage();
        // Chay lai tim kiem da hoi.
        const QString q = m_ocrSearchPendingQuery;
        const Qt::CaseSensitivity csq = m_ocrSearchPendingCs;
        m_ocrSearchPendingQuery.clear();
        if (!q.isEmpty() && currentTab() == tab)
            handleSearchRequest(q, csq);
    });
    const int dpi = OcrEngine::kDefaultDpi;
    const QString langs = QStringLiteral("vie+eng");
    // 🔴 LƯỢT 22: token lúc SPAWN + RAII move.
    trdoc::Task task(raw, "ocrChayLai");
    watcher->setFuture(QtConcurrent::run([task = std::move(task), raw, pages, dpi, langs]() {
        for (int p = 0; p < pages; ++p) {
            if (task.cancelled()) break;
            const QVector<OcrWord> words =
                OcrEngine::recognizePage(raw, p, langs, dpi, [] { return false; });
            if (!words.isEmpty())
                OcrTextLayer::insertPage(raw, p, words);
        }
    }));
}

void MainWindow::handleSearchRequest(const QString& query, Qt::CaseSensitivity cs,
                                     bool matchDiacritics) {
    auto* t = currentTab();
    if (!t || !t->doc->isOpen() || query.trimmed().isEmpty()) return;
    t->searchResults.clear();
    t->searchCurrentIdx = -1;
    t->searchQuery = query;
    m_searchTab = t;
    if (m_thumbPanel) m_thumbPanel->clearSearchResults();
    m_textSearch->cancel();
    m_textSearch->search(t->doc.get(), query, cs, matchDiacritics);
}

// Probe-only (--markup-mouse-probe): Annotation testing helpers
DocTab* MainWindow::probeCurrentTab() const {
    return const_cast<DocTab*>(currentTab());
}

QWidget* MainWindow::probeCurrentView() const {
    auto* t = const_cast<DocTab*>(currentTab());
    return t ? t->view : nullptr;
}

void MainWindow::probeSelectAnnotTool(int id) {
    // Select markup tool (0=Pan, 2=Line, 3=Arrow, 4=Rectangle, 5=Ellipse, 6=Cloud, 10=SelectText)
    if (id < 0 || id > 10) return;
    if (id == 10) {
        // SelectText
        auto* t = currentTab();
        if (t && t->view) {
            if (m_selectTextAct) m_selectTextAct->setChecked(true);
            pushToolToViews(PdfGpuView::ViewTool::SelectText, 10);
        }
    } else {
        // Markup tools
        if (m_selectTextAct) m_selectTextAct->setChecked(false);
        pushToolToViews(static_cast<PdfGpuView::ViewTool>(id), id);
    }
}

int MainWindow::probeAnnotCount() const {
    auto* t = currentTab();
    if (!t || !t->annotMgr || !t->doc) return -1;
    QList<AnnotInfo> all = t->annotMgr->loadAll(t->doc->pageCount());
    return all.size();
}

// TR-AI1 §"So sánh nền tảng" — cần tách MÂY (cloud) khỏi GHI CHÚ (note) để báo
// cáo nói được "bao nhiêu mây khoanh", không chỉ "bao nhiêu chú thích".
QString MainWindow::probeAnnotTypeCounts() const {
    auto* t = currentTab();
    if (!t || !t->annotMgr || !t->doc) return QString();
    const QList<AnnotInfo> all = t->annotMgr->loadAll(t->doc->pageCount());
    QMap<QString, int> byType;
    for (const AnnotInfo& a : all) byType[a.type.isEmpty() ? QStringLiteral("?") : a.type] += 1;
    QStringList parts;
    for (auto it = byType.constBegin(); it != byType.constEnd(); ++it)
        parts << QStringLiteral("%1=%2").arg(it.key()).arg(it.value());
    return parts.join(QLatin1Char(' '));
}

int MainWindow::probeAnnotCountPerPage(int page) const {
    // LƯỢT 40b: đếm annotations trên một trang cụ thể
    auto* t = currentTab();
    if (!t || !t->doc || !t->doc->isOpen()) return -1;
    auto cachedCount = [&] {
        const bool current = t->annotMgr
            && t->visualsRev.value(page) == t->annotMgr->pageRevision(page);
        return t->visualsCache.contains(page) && (current || t->currentPage == page)
            ? t->visualsCache.value(page).size() : -1;
    };
    if (t->currentPage == page) {
        const int count = cachedCount();
        if (count >= 0) return count;
    }
    TryPdfiumLock lock(__FILE__, __LINE__, page);
    if (!lock.held()) return cachedCount();
    const FPDF_DOCUMENT doc = t->doc->raw();
    const FPDF_PAGE cachedPage = PageCache::tryAcquire(doc, page, true);
    if (!cachedPage) return cachedCount();
    PageCache::PageBorrow borrow(doc, page, cachedPage);
    return FPDFPage_GetAnnotCount(cachedPage);
}

int MainWindow::probeVisualCount(int page) const {
    auto* t = currentTab();
    if (!t) return -1;
    return t->visualsCache.value(page).size();
}
