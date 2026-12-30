#pragma once
#include <QAbstractScrollArea>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QPixmap>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QRect>
#include <QTimer>
#include <QVector>
#include <QElapsedTimer>
#include <QThreadPool>
#include <atomic>
#include <memory>
#include "core/VectorLayer.h"
#include "core/ContentRevisionStore.h"   // B2 (N1/N5/N6): kho o theo noi dung, sau TR_B2_STASH
#include "core/VectorGpuRenderer.h"
#include "core/PdfLinks.h"
#include "core/TextSelection.h"
#include "PdfGpuView.h"
#include "TileView.h"
#include "core/ThumbWorkerPool.h"
#include <QStringList>
#include <functional>

class PdfDocument;
class PdfRenderer;
struct AnnotVisual;

// Continuous-scroll PDF viewer.
// All pages are laid out in a vertical strip with kGap pixels between them.
// Uses QAbstractScrollArea (NOT QScrollArea) and drives the scrollbars manually.
class PageSizeBadge;

class ContinuousView : public QAbstractScrollArea {
    Q_OBJECT
public:
    explicit ContinuousView(QWidget* parent = nullptr);
    ~ContinuousView() override;

    PdfDocument* document() const { return m_doc; }
    // DE 25/12 22h12: nguon ve o trang da sua. serialOf(doc) tra serial tab (0 = khong co), chay tren UI thread
    // luc tao TileView; draw(serial,pg,pixels,region,stop) tra anh tu phien sua (rong = dung tep goc).
    void setEditedTileSource(std::function<quint64(const void*)> serialOf,
                             std::function<QImage(quint64,int,QSize,QRect,const std::function<bool()>&,bool*)> draw) {
        m_editedSerialOf = std::move(serialOf); m_editedDraw = std::move(draw);
    }
    // DE 26/12 13h32 (3): trang co markup lop phu ve duoc (overlay BAT) thi o giau markup do; trang overlay TAT thi
    // o giu nguyen markup. Mac dinh true. Goi tu MainWindow khi setPageAnnotOverlay (luong giao dien).
    void setPageOverlayDrawn(int page, bool on) { m_ovFlags->set(page, on); }
    // DE 25/12 22h32: cot thu nho trai xin anh qua TileView (chi TR_TILEVIEW=1). Luu lai, ap len TileView khi co.
    void setThumbWish(const QVector<int>& pages, int widthPx);
    // Attach a document + renderer. Pass nullptr to clear.
    // LÁT A 09/02: `visualsSrc` là KHO CHÚ THÍCH DUY NHẤT theo tài liệu
    // (DocTab::visualsCache) — view ĐỌC, không sở hữu, không tự xoá.
    // LÁT B 09/02: `vecStore` là KHO LỚP VECTOR DUY NHẤT theo tài liệu
    // (DocTab::vecLayers) — view đọc/ghi qua con trỏ, KHÔNG sở hữu, KHÔNG tự xoá.
    void setDocument(PdfDocument* doc, PdfRenderer* renderer,
                     const QHash<int, QList<AnnotVisual>>* visualsSrc = nullptr,
                     QHash<int, std::shared_ptr<VectorLayer>>* vecStore = nullptr);
    // After initial fit/scroll restoration, admit the pending first render before yielding UI.
    void startInitialRender();
    void clearDocument();
    // TileView: huy luong ve TRUOC khi tai lieu bi FPDF_CloseDocument (goi tu shutdownTab). Khong goi khi giu s_pdfiumMutex.
    void releaseTileView(FPDF_DOCUMENT doc);
    // 🔴 0928 LƯỢT 22 — MainWindow cần biết view còn ĐANG CẦM renderer của tab
    // sắp đóng không (đóng tab hiện hành lúc ở Single thì onTabChanged không
    // setDocument lại ⇒ con trỏ treo vào object closeJob sẽ delete).
    bool isUsingRenderer(const PdfRenderer* r) const { return m_renderer == r && r != nullptr; }
    // LÁT B 09/02: repoint kho lớp vector (DocTab::vecLayers cua tab hien hanh). Goi moi
    // lan doi/dong tab de con tro khong bao gio tro vao tai lieu da giai phong. Null -> ve
    // kho trong cua rieng view (khong bao gio giu du lieu that).
    void setVectorStore(QHash<int, std::shared_ptr<VectorLayer>>* store) {
        m_vecStore = store ? store : &m_vecStoreEmpty;
    }

    // Khoa cache .torvec, MainWindow day sang (ContinuousView khong tu biet duong dan goc).
    void setVectorCacheKey(const QString& keyPath, quint64 keyHash);

    void setZoom(double scale);
    double zoom() const { return m_zoom; }

    // TR-T2: che do xem HAI TRANG CANH NHAU (two-up). Trang 1&2 cung hang,
    // 3&4 cung hang… Chi doi cach dan trang, khong dung den tep.
    void setTwoUp(bool on);
    bool twoUp() const { return m_twoUp; }

    // TR-T2: toạ độ đặt trang 1..4 (kiểm chứng two-up bằng số, không cần ảnh).
    QString probeTwoUpGeometry() const;
    int canvasWidth() const { return m_canvasW; }
    // TR-T2: dựng lại ĐÚNG những gì khung nhìn đang có — nền, khung trang và
    // các pixmap trang mà view đang giữ, đặt theo pageLeftX/pageTopY và cuộn
    // hiện tại. Chỉ dùng cho probe: cửa sổ chạy ẩn dùng viewport QOpenGLWidget,
    // grabFramebuffer() trả ảnh trắng nên không chụp được bằng đường thường.
    // Vẽ bằng QPainter lên QImage (bỏ lớp vector GL) — không đụng gì tới tệp.
    QImage probeSnapshotViewport(int* pagesDrawn = nullptr, int* pagesWithPixmap = nullptr) const;
    // Passive audit of the same cache/layout: no render request or event dispatch.
    QJsonObject probeStartupState(int page = 0) const;
    // Z4 vong 18 TAM THOI (chanh doan loi 2 — bo sau chan doan)
    QString probeLayoutState() const {
        return QString("zoom=%1 pageW0=%2 psW0=%3 vpW=%4 vpH=%5 dpr=%6")
            .arg(m_zoom, 0, 'f', 5)
            .arg(m_pageCount > 0 ? pageW(0) : -1)
            .arg(m_pageCount > 0 ? m_pageSizePt[0].width() : -1.0, 0, 'f', 2)
            .arg(viewport() ? viewport()->width() : -1)
            .arg(viewport() ? viewport()->height() : -1)
            .arg(devicePixelRatioF(), 0, 'f', 3);
    }
    void setDarkMode(bool dark);

    // Animate-scroll the scrollbar to the top of page pageIndex.
    void scrollToPage(int pageIndex, const char* via = "?"); // 🔴 33f muc 5: `via` do AI gọi

    // Can giua trang `page` ngang trong khung nhin (thay the `: 0` o setDocument).
    // Tra ve luon neu page khong hop le hoac canvas lot-trong khung nhin.
    void centerPageHorizontally(int page);

    // 🔴 LƯỢT 33b (L): vi tri cuon THAT cua view de luu/khoi phuc theo tab.
    // scrollY() = gia tri verticalScrollBar hien tai. restoreScrollY(y) dat lai
    // dung offset (clamp vao range) ROI xin anh cac trang dang hien + ve ngay —
    // khong de vung xem TRANG khi quay lai tab.
    int  scrollY() const;
    void restoreScrollY(int y);

    // GIAO-DIEN-ADOBE (R1b): zoom do app TU chon (vua trang sau khi doi co cua so / mo tep) neo
    // theo TAM khung nhin => dang o dau trang (scrollY = 0 hoac sat dinh 1 trang) thi dinh trang
    // truot len ~66 px (zoom 0,86 -> 1,00). Chup trang thai truoc, khoi phuc sau khi doi zoom.
    struct TopAlign { int y = -1; int page = -1; };
    TopAlign captureTopAlign() const;
    void restoreTopAlign(const TopAlign& a);

    // DB-ZOOMNET2: dung ngu canh GL + ve thu 1 anh lon NGAY luc khoi dong (truoc khi mo tep) de lan ve dau tien
    // cua tai lieu khong chan UI 100-500 ms trong driver.
    void prewarmGl();

    // Cuon toi DUNG VI TRI cua ket qua tim kiem: tam hinh chu nhat vao GIUA
    // vung nhin, giu nguyen zoom. rectPdf o TOA DO HIEN THI (Y-down, goc trai
    // tren, da ap /Rotate va pageBoxOrigin) — cung khong gian voi highlight
    // (xem paintEvent). Dung lai dung phep quy doi paintEvent dang dung.
    void scrollToPageRect(int page, const QRectF& rectPdf);
    // Probe (nghiem thu bang so): vi tri tam cua rectPdf trong viewport SAU khi
    // da cuon — tra (1e9,1e9) neu page/rect khong hop le.
    QPointF probeRectCenterInViewport(int page, const QRectF& rectPdf) const;
    // Probe-only (DE 23/12 textsel): tam hop ky tu PDF (goc duoi) -> toa do vien, qua cung phep doi
    // hien thi nhu chuot that (pageRectToDispPt). probeRectCenterInViewport giu nguyen cho MainWindow.
    QPointF probeCharCenterInViewport(int page, const QRectF& rectPdf) const;

    // Nhay link noi bo xong: ve vien khung dich ~1 giay roi mo dan
    // (SPEC_PDF_LINKS muc 4). rectDisp o toa do hien thi cua page.
    void flashPageRect(int page, const QRectF& rectDisp);

    // Page index whose vertical midpoint is closest to the viewport center.
    int currentPage() const;
    // Read-only mapping for the optional PDF content-selection overlay.
    bool contentEditPosition(const QPoint& point, int* page, QPointF* display) const {
        return resolvePageDisplayPos(point, page, display);
    }
    QTransform contentEditTransform(int page) const;
    bool contentEditPageVisible(int page) const;
    void centerContentEditPoint(int page,const QPointF& displayPoint);

    // Cong cu dang chon (SPEC_OCR_TAB_AND_SELECT phan 2). Mot nguon su that duy
    // nhat: dung chung enum PdfGpuView::ViewTool, khong chep enum ra cho nay.
    void setTool(PdfGpuView::ViewTool tool);
    PdfGpuView::ViewTool tool() const { return m_tool; }
    // Search highlights cho NHIEU trang cung luc. byPage: rect (toa do hien thi)
    // cua tung trang. currentPage/currentIdxInPage: ket qua dang chon (bo qua
    // bang -1 khi khong co ket qua dang chon). paintEvent chi ve cac trang trong
    // vung nhin.
    void setAllHighlights(const QHash<int, QList<QRectF>>& byPage,
                          int currentPage = -1, int currentIdxInPage = -1);
    void clearAllHighlights();
    // Vung chon chu (SPEC_TEXTSEL_ADOBE): rect toa do hien thi, push tu MainWindow.
    void setSelectionRects(const QHash<int, QList<QRectF>>& byPage);
    void clearSelectionRects();
    void invalidatePage(int pageIndex);
    // DE 24/12 09h55 (muc 1-2): bytes trang vua ap luc bat Edit (noi dung khong doi) ⇒ giu lop net dam dang co.
    void invalidatePageKeepSharp(int pageIndex);
    // DE 24/12 12h05 muc 3: lop chu tam (chi hien thi, khong ghi PDF). Go khi anh that cua trang ve.
    void setTempTextLayer(int page, const QRectF& oldBoundsPt, const QString& text, const QByteArray& fontData,
                          double sizePt, QRgb color);
    void clearTempTextLayers();
    // BETA-95: trang co anh net (sharp) cung zoom hien tai hay khong (kiem thu / quyet dinh vá).
    bool hasSharpRegion(int page) const { return m_sharpPage == page && !m_sharpPixmap.isNull(); }
    quint64 probeContentRevision(int page) const;
    // BETA-95: Delete tren trang dang xem: giu anh net + anh trang, chi ve lai bbox (pt) roi dan vao
    // anh net. Tra false neu khong ap dung duoc (khong co anh net cung zoom) — goi invalidatePage.
    bool patchPageBounds(int page, const QVector<QRectF>& boundsPt);
    // BETA-128 (DE muc 1): dan vung ban da ve san (tu trang PDFium SONG, phia worker sua) vao anh net.
    // Khong yeu cau renderer, khong parse lai. False ⇒ goi duong cu (patchPageBounds/invalidatePage).
    bool applyDirtyPatch(int page, double scale, const QRect& regionPx, const QImage& img);
    bool applyDirtyPatchToPageImage(int page, double scale, const QRect& regionPx, const QImage& img);
    // E6 (DE 16/12 muc 1, lua chon a): khung dau sau job chi ve lai VUNG BAN (regionPx o toa do trang, do o zoom
    // scale) + 2 px mep. Khac zoom hoac vung rong ⇒ ve ca viewport nhu cu.
    void updateDirtyViewport(int page, double scale, const QRect& regionPx);
    // BETA-95 probe: anh net hien tai (copy) va co con yeu cau vá dang cho hay khong.
    QImage probeSharpImage() const { return m_sharpPixmap.toImage(); }
    // Probe: con dang dung lop vector nao (phuc vu do thao tac Edit khong bi lan voi build nen luc mo tep).
    bool probeVectorBusy() const { return !m_vecBuilding.isEmpty(); }
    bool sharpPatchPending() const { return m_pendingSharpPatchPage >= 0; }
    QRect probeSharpRegion() const { return m_sharpRegion; }
    // DE 20/12 (do net that): so lan cai vung net moi (onRegionReady) va ti le cua no. CHI-DOC cho probe.
    quint64 probeSharpSeq() const { return m_sharpInstallSeq; }
    // DE 21/12 (muc 3): moc "o dau tien co net" — arm truoc wheel; tra ms tu arm toi lan cai net dau tien (-1 = chua).
    void probeArmFirstSharp() { m_probeArmClock.start(); m_probeFirstSharpMs = -1; m_probeArmed = true; }
    qint64 probeFirstSharpMs() const { return m_probeFirstSharpMs; }
    double probeSharpScale() const { return m_sharpScale; }
    // DE 24/12 14h45 muc b (probe): anh trang da cai o ti le HIEN TAI va khong con cu (sau sua/Undo/phong lai).
    bool probeImageReady(int p) const {
        return m_pageImages.contains(p) && m_pageSrcScale.contains(p) && !m_pageImageStale.contains(p)
               && qAbs(m_pageImageViewZoom.value(p, -1.0) - m_zoom) < 1e-9
               // DE 24/12 20h50 (C): con no ve lai, yeu cau dang cho, vá dang cho, hoac noi dung moi chua duoc PDFium nhan ⇒ chua san sang.
               && !m_imgDebt.contains(p) && !m_pendingRenderScale.contains(p)
               && m_pendingSharpPatchPage != p && !m_contentAwait.contains(p);
    }
    // DE 24/12 20h50 (C): trang vua sua/Undo — noi dung moi cho pageContentApplied (dat o MainWindowEdit).
    void setContentAwaiting(int page, bool on) { if (on) m_contentAwait.insert(page); else m_contentAwait.remove(page); }
    bool contentAwaiting(int page) const { return m_contentAwait.contains(page); }
    void setVectorAnnotSafe(int page, bool safe);
    // 🔴🔴 2026-09-01: sau khi bo anh cu vi chu thich doi, PHAI dat lai lenh ve.
    // ⚠️ KHONG dung `requestVisiblePages()` — toan bo than ham do nam trong `if (primaryChanged)`,
    //   nen khi van dung o trang cu (dung canh vua tao chu thich) no KHONG LAM GI CA.
    //   Do duoc: invalidatePage chay 6 lan ma khong mot lenh render nao duoc dat.
    // ⇒ Dat lenh THANG cho dung trang do.
    void datLaiLenhVeTrang(int page);
    void setAnnotVisualsForPage(int page, const QList<AnnotVisual>& visuals);
    // LÁT A 09/02: repoint kho doc duoc duy nhat (DocTab::visualsCache cua tab hien hanh).
    // Goi moi lan doi/dong tab de con tro khong bao gio tro vao tai lieu da giai phong.
    void setVisualsStore(const QHash<int, QList<AnnotVisual>>* src) { m_visualsSrc = src; }
    void setPageLowRes(int pageIndex, const QImage& img);
    // DE 24/12 13h25 (muc 5, nét): anh thumbnail KHONG duoc ha cap trang dang co ban ve do dang net (preview).
    bool hasPagePreview(int pageIndex) const { return m_pagePreview.contains(pageIndex); }
    // 1027 (muc 1.6): ban ve DO DANG (progressive partial) cua trang nang — hien thay chu "Loading..."
    // cho toi khi anh that ve toi. Khong dong vao m_pageLowRes (khong doi thu tu dung vector).
    void setPagePartialPreview(int pageIndex, const QImage& img);
    // DE 20/12 16h58: tile-server vua dung xong 1 muc DPI cua trang ⇒ hen lai duong net (sharp) de vung nhin
    // tu cache ma khong can cho trang nang duoc ve lai ca trang.
    void onPyramidTilesReady(int pageIndex) { (void)pageIndex; m_sharpTimer->start(); }
    // DE 20/12 16h58: tile-server khong dung duoc ⇒ tat duong xin o, tra ve duong ve cu (PdfRenderer).
    void setTileServerAvailable(bool ok);
    // 1.6 (C/D): anh xem truoc tu cache dia / thumbnail he thong — ve (mo) cho toi khi anh that toi; khong chan viec dung anh that.
    void setCachedPagePreview(int pageIndex, const QImage& img);
    // 🔴 LƯỢT 36 (mục 2): toàn bộ việc làm khi continuousPageReady tới — gom từ 2 lambda
    // trùng nhau; phần thu nhỏ ảnh quá cỡ chạy ở nền, UI chỉ ghi bookkeeping.
    void acceptContinuousImage(int idx, QImage img, double renderedScale, quint64 contentHash = 0, quint64 annotRev = 0);
    // Bai do bo nho: dung luong 2 kho anh cua Continuous
    qint64 bytesPageImages() const {
        qint64 t=0; for (auto it=m_pageImages.constBegin(); it!=m_pageImages.constEnd(); ++it)
            t += qint64(it.value().width())*it.value().height()*4; return t; }
    qint64 bytesPageLowRes() const {
        qint64 t=0; for (auto it=m_pageLowRes.constBegin(); it!=m_pageLowRes.constEnd(); ++it)
            t += qint64(it.value().width())*it.value().height()*4; return t; }
    // 1027 (7.4): lop chu thich ngoai (anh lon), vung net, vung net chu thich, ban ve do dang.
    qint64 bytesOverlays() const {
        qint64 t = 0;
        for (auto it = m_fgnLayers.constBegin(); it != m_fgnLayers.constEnd(); ++it)
            if (*it) t += qint64((*it)->image().sizeInBytes());
        t += qint64(m_sharpPixmap.width()) * m_sharpPixmap.height() * 4;
        t += m_fgnRegImg.sizeInBytes();
        for (auto it = m_pagePreview.constBegin(); it != m_pagePreview.constEnd(); ++it)
            t += qint64(it.value().width()) * it.value().height() * 4;
        return t; }
    int countPageImages() const { return m_pageImages.size(); }
    void probeReleaseGl();   // probe-only (bang ke RAM 7.4): tra bo dem/texture GL cua ve vector de do RIENG tut
    int countPageLowRes() const { return m_pageLowRes.size(); }
    // DE 24/12 14h30 (WD_B): thumbnail dung lai sau sua KHONG ghi de tho da co cua trang (tho cu cung noi dung trang).
    bool hasPageLowRes(int pageIndex) const { return m_pageLowRes.contains(pageIndex); }
    // DE 24/12 14h45: tho cua trang vua sua/Undo/Redo da het han (noi dung cu) ⇒ thumbnail moi phai thay.
    bool pageLowResStale(int pageIndex) const { return m_pageLowResStale.contains(pageIndex); }
    int pageLowResWidth(int pageIndex) const { return m_pageLowRes.value(pageIndex).width(); }
    // Probe-only (--owner3tab-probe LƯỢT 17): trang p da co anh raster trong chinh
    // kho ma "[perf] cont ACCEPT continuousPageReady" ghi vao. CHI-DOC.
    bool hasPageImage(int p) const { return !m_pageImages.value(p).isNull(); }
    // DE 26/12 05h08 (A): TileView bat ⇒ trang khong bao gio co anh ca trang (hasPageImage = false)
    // nhung o van ve ghi chu. Cho cac cho can "trang co hinh" dung chung dieu kien nay.
    // DE 29/12: anh trang dang xem ghep tu o TileView (khong qua GL framebuffer). Rong neu chua du o.
    QImage grabPageFromTiles() const;
    // DE 29/12 (probe z200): true khi co trang rev>0 da ghep duoc it nhat 1 o TileView.
    bool probeRevTilesReady() const;
    bool pageShownByTiles(int p) const { return tileViewOn() && m_tv && m_tv->pageVisibleComplete(p); }
    // DE 20/12 muc 1: bit tung thanh phan cua renderPending() dang chay.
    // 1 down, 2 sharp, 4 full, 8 settle, 16 zoom, 32 scroll. renderPending() == (mask != 0).
    int pendingMask() const {
        return (m_contDownscaleInFlight > 0 ? 1 : 0)
             | (m_sharpTimer->isActive() ? 2 : 0)
             | (m_fullRegionTimer->isActive() ? 4 : 0)
             | (m_contSettleTimer->isActive() ? 8 : 0)
             | (m_zoomTimer->isActive() ? 16 : 0)
             | (m_scrollTimer->isActive() ? 32 : 0);
    }
    bool renderPending() const { return pendingMask() != 0; }
    // Probe-only (DE 23/12 zoomscroll): debounce zoom dang dung (ms) de doi chieu voi net p95.
    int probeZoomDebounceMs() const { return m_zoomDebounceMs; }
    bool probeHasPageContent(int p) const {
        return hasPageImage(p) || !m_pageLowRes.value(p).isNull()
            || !m_pagePreview.value(p).isNull() || vectorWillRender(p)
            || tileViewOn();   // TileView ve bang o, khong tao anh ca trang: thieu dong nay thi tep moi mo KHONG ve ghi chu duoc
    }
    // Probe-only (DE 23/12 bai kiem): trang co noi dung HIEN THI = anh trang/vector HOAC anh net vung nhin.
    // Trang nang/chua biet so doi tuong (TR_COLD_REGION, mac dinh) chi co anh net, khong co anh ca trang.
    // Khong dung trong duong san pham (probeHasPageContent van giu nguyen cho MainWindow/ContinuousView).
    bool probeHasVisibleContent(int p) const { return probeHasPageContent(p) || hasSharpRegion(p); }
    // Probe-only (DE 22/12 22h55): trang p co dang duoc ve bang vector khong.
    bool probeVectorWillRender(int p) const { return vectorWillRender(p); }
    // Probe-only (LƯỢT 31b): scale THAT cua anh trang p (m_pageImageZoom), -1 khi chua co.
    double pageImageScale(int p) const { return m_pageImageZoom.value(p, -1.0); }
    // Probe-only (LƯỢT 37 bước O): co thu nhỏ nền đang chạy? / bao nhiêu lần guard bỏ bản cũ?
    int    probeDownscaleInFlight() const { return m_contDownscaleInFlight; }
    qint64 probeStaleDrops() const { return m_contStaleDrops; }
    // Trang co markup khong overlay duoc (SPEC_CONT_MARKUP_TAB_SAFE muc 1): cam dung
    // lop vector cho trang nay, markup hien qua duong raster (setPageAnnotRender).
    // Chi dat/xoa co — KHONG go lop vector dang dung (GPU renderer con giu uid), de
    // co che EVICT san co don. setDocument() xoa sach co nay.
    void setPageRasterOnly(int page, bool on);

    // ── Lop bu annot phan mem khac (lam giong Single/PdfGpuView) ─────────────
    // MainWindow day lop bu da build (ForeignAnnotLayer) xuong theo tung trang.
    // ContinuousView ve lop nay DE LEN lop vector ngay sau endNativePainting.
    // Giu TOI DA 3 trang, evict theo khoang cach toi trang chinh (giong m_vecStore).
    // Truyen nullptr de xoa lop cua trang.
    void setForeignAnnotLayer(int page, std::shared_ptr<ForeignAnnotLayer> layer);
    // Lop bu cua DUNG trang nay (de MainWindow goi buildRegion tren chinh doi tuong dang ve).
    std::shared_ptr<ForeignAnnotLayer> foreignAnnotLayer(int page) const {
        auto it = m_fgnLayers.constFind(page);
        return (it != m_fgnLayers.constEnd()) ? *it : nullptr;
    }
    // VUNG SAC NET cua lop bu theo dung zoom hien tai — tuong duong PdfGpuView::setForeignAnnotRegion.
    // MainWindow goi khi buildRegion() xong (img rong = that bai, chi mo chot chong-chong-viec).
    void setForeignAnnotRegion(int page, double scale, QRect regionPx, const QImage& img);
    // Trang da co noi dung de ve (lop vector san sang HOAC da co anh raster)?
    // C3: lop bu chi dung SAU KHI trang hien ra roi, tranh chan hien thi trang nang.
    bool pageHasContent(int page) const;
    // Trang DANG ve bang lop vector (m_vecStore san san + not rasterOnly)? C3 / 30-08:
    // lop bu chi can khi NEN la vector (lop nay khong chua annotation). Nen raster da
    // nung san annotation nen khong can lop bu.
    bool pageHasVector(int page) const;

    // ── Chon/keo markup (SPEC_CONTINUOUS_MARKUP_EDIT_2026-08-16) ─────────────
    // Giong PdfGpuView: MainWindow goi setSelectedAnnot khi bam trung annot de
    // ve khung chon; Clear de bo. rectPdf o TOA DO HIEN THI (Y-down, da ap
    // /Rotate + pageBoxOrigin) — cung khong gian voi AnnotInfo.rect.
    void setSelectedAnnot(int page, const QRectF& rectPdf);
    void clearSelectedAnnot();
    // O2 (14/12): true khi con khung chon markup (de MainWindow/kiem thu xac nhan da bo sau Delete).
    bool hasSelectedAnnot() const { return m_hasSel; }
    // Chon khung (lead 02/11): nhom markup (cung trang m_selPage) dang chon — ve khung net dut tung cai.
    void setSelectedGroup(const QList<QRectF>& rectsDisp);
    void setMarkupHitTester(std::function<bool(int, const QPointF&)> f) { m_markupHit = std::move(f); }
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): cho phep co gian bang 4 tay nam
    // goc (chi Stamp cua TorReader). Goi tu MainWindow.
    void setSelectResizable(bool on);
    bool selectResizable() const { return m_selResizable; }
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): trang + diem giua vung nhin
    // (toa do hien thi) de dat anh moi. Tra false neu khong co trang hop le.
    bool probeViewportCenter(int* page, QPointF* dispCenter) const;
    QSizeF pageSizePt(int page) const { return (page >= 0 && page < m_pageSizePt.size()) ? m_pageSizePt[page] : QSizeF(); }
    // L3 m1: trang vua doi noi dung (PDFium da doi) ⇒ bump TileView, vung bang ca trang (chua co vung bam chinh xac).
    void bumpPageRevision(int page, int step, const QVector<QRectF>& boundsPt);
    // L3 m6: publish cho ThumbnailRenderPool: trang chinh da co anh (TileView missingVisible()==0) cua tai lieu hien tai.
    void publishMainVisibleReady();
    // Drag-ghost: uid cua annot dang keo (MainWindow day tu annotationPickRequested).
    void setDragTarget(const QString& uid, const QString& ghostText,
                       float fontSizePt, const QColor& ghostColor);
    void clearDragTarget();
    void setDragNote(const QRectF& rPt);
    void clearDragState();
    // Probe-only (--contedit-test): giam lap nhan/keo/tha khong dung chuot that.
    void probeSimulatePickDrag(int page, const QPointF& pressDisp, const QPointF& dragDisp);
    // Probe-only (--zoomanchor-probe 2026-09-21): dat con tro tai (fx,fy) trong trang,
    // ban mot su kien Ctrl+wheel THAT, do toa do TAI LIEU duoi con tro truoc/sau.
    // mode=0: diem trong trang; mode=1: con tro trong KHE 12px duoi trang (LOI 1).
    // offY: lech con tro khoi tam khung nhin (px) de lo fallback neo tam.
    // Tra ve bao cao nhieu dong (lech MOI vs cong thuc CU vs fallback CU).
    QString probeZoomAnchor(int page, double zoomFrom, double zoomTo, double fx, double fy,
                            int mode = 0, double offY = 0.0);
    // Probe-only (--scrollpersist-probe 2026-09-21): chung minh LOI 2 + LOI B da va —
    // updateScrollBars (duong resizeEvent goi) KHONG con ep ve giua moi lan, NHUNG khi
    // vpW DOI (dong/mo sidebar, doi co cua so) thi: chua keo => canh giua lai; da keo
    // lech tam => giu nguyen vi tri nguoi dung. probeRealWindow=true: chay them duong
    // CUA SO THAT (show(), co thanh cuon) de DO luong LOI A da chap nhan. Tra ve bao cao.
    QString probeScrollPersist(double zoom, bool probeRealWindow = false);


signals:
    // Hand-tool drag moved the view (setValue does not fire actionTriggered).
    void userPanned();
    // Emitted when the most-visible page changes while scrolling.
    void pageChanged(int pageIndex);
    // DE 26/12 04h42 muc 3: moi o DANG THAY cua trang chinh da co day du (TileView::visibleReady).
    void tilesVisibleReady();
    // Emitted 150 ms after the last Ctrl+scroll zoom gesture.
    void zoomChanged(double scale);
    // DE 25/12 22h32: anh thu nho moi cua mot trang (TileView, chi TR_TILEVIEW=1).
    void thumbImageReady(int pageIndex, QImage img);
    // Emitted when user finishes dragging a selection rect in text mode.
    // pageRectPts is in PDF-point coordinates (origin bottom-left per PDF spec).
    void textRegionSelected(int pageIndex, QRectF pageRectPts, QPoint globalPos);
    // Emitted 180 ms after the last scroll/zoom/resize to request a sharp-region
    // render of the visible viewport at full zoom (high zoom only).
    void regionNeeded(int pageIndex, double scale, QRect regionPx);
    // DE 20/12 16h58: trang nang thieu o ⇒ xin tien trinh tile-server cho cac o cua muc dpi (level) trong
    // hinh chu nhat o (c0..r1), KHONG ve ca trang tren UI. MainWindow tra ve bang onPyramidTilesReady.
    void tileRegionNeeded(int pageIndex, int dpi, int c0, int r0, int c1, int r1, QString md5);
    void needAnnotVisuals(int page);
    // Chuot phai tren vung trang (SPEC_OCR_4 muc 2b): tim trang duoi con tro.
    void pageContextRequested(int pageIndex, QPoint globalPos);
    // Roi chuot qua link (SPEC_PDF_LINKS): chuoi rong = roi khoi link.
    void linkHovered(const QString& text);
    // Bam chuot trai vao link (chi khi tool la Pan/Select): tra ve link that.
    void linkActivated(int pageIndex, const PdfLink& link);
    // Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE phan 3): view bao vi tri
    // anchor/focus, MainWindow ghi vao DocTab::textSel va day rect ve lai.
    void textSelectionChanged(int anchorPage, int anchorChar,
                              int focusPage, int focusChar);
    void textSelectionCleared();
    // Markup pick/context/move (SPEC_CONTINUOUS_MARKUP_EDIT). Dung chung contract
    // voi PdfGpuView de MainWindow goi DUNG handler da co (undo + AnnotationManager).
    // pagePt o TOA DO HIEN THI (Y-down, da ap /Rotate + pageBoxOrigin).
    void annotationPickRequested(int pageIndex, QPointF pagePt);
    void annotationContextRequested(int pageIndex, QPointF pagePt, QPoint globalPos);
    void annotationMoveRequested(int pageIndex, double dx, double dy);
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): ket thuc keo tay nam goc.
    void annotationResizeRequested(int pageIndex, QRectF newRectDisp);
    // Keo khung tren vung trong (tool Select): rectDisp o toa do hien thi cua trang; mods = Marquee::Mods.
    void annotationMarqueeRequested(int pageIndex, QRectF rectDisp, int mods);
    void noteRequested(int pageIndex, QPointF point);
    void shapeCommitRequested(int pageIndex, AnnotTool tool, QPointF start, QPointF end);
    void textBoxRequested(int pageIndex, QRectF rectDisp);
    void freehandCommitRequested(int pageIndex, const QVector<QPointF>& points);
    // VIỆC 3 (SPEC_SMOOTH_123 31/08): trang visible chua co anh to/lop vector → xin
    // thumbnail (bac 0) de KHONG BAO GIO ve o trong. MainWindow noi toi ThumbnailRenderPool.
    void needThumbnail(int page);
    // Vung sac net cho CHU THICH NGOAI (lop bu) cua trang trung tam dang nhin, theo zoom that.
    // Truoc 2026-09-21 Continuous KHONG co duong nay: lop bu toan trang dung MOT lan o zoom nho
    // (maxPx=900/1103) roi bi keo gian khi zoom len => chu thich doi tac NHOE. MainWindow noi
    // tin hieu nay vao CUNG duong ForeignAnnotLayer::buildRegion dang dung cho PdfGpuView.
    void foreignAnnotRegionNeeded(int page, double scale, QRect regionPx);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;   // DE 29/12 (VIEC 2): phim cung la thao tac nguoi dung
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;

private:
    QPointF drawingPoint(const QPointF& position) const;
    int m_drawPage = -1;
    QVector<QPointF> m_drawPoints;
    // 0928 LƯỢT 18 (VIỆC 2): ghi/xoa g_pdfiumUrgentPage — cho thumbnail biet trang
    // primary cua tab dang xem dang cho anh thi no khong duoc tranh khoa.
    void syncUrgentPrimary();
// Gap in pixels between successive pages.
     static constexpr int    kGap        = 12;
     // Horizontal padding added to the canvas width beyond the widest page.
     static constexpr int    kHPad       = 40;
     // DB-01: le tren/duoi canvas (trang khong dinh sat tab/status).
     static constexpr int    kVPad       = 20;
     // TR-T2 two-up: khoang trong giua hai trang trong mot cap.
     static constexpr int    kPairGap    = 24;
     // Drop-shadow size in pixels.
     static constexpr int    kShadow     = 4;
     // Vector build grace period (ms) to allow raster fallback after vector build starts.
     static constexpr qint64 kVectorGraceMs = 400;
     // Radius (in pages) around center to keep vector layers/builds active.
     static constexpr int    kKeepRadius    = 1;
      // Trang nang phai DUNG MOI vai giay moi hien lai — noi long ban kinh giu lop
      // vector (Viec C 2026-08-30): cuon di 2-3 trang roi quay lai khong phai xay lai.
      static constexpr int    kHeavyKeepRadius = 3;
      // 🔴 SUA 02/09/2026 — tran so lop bu foreign giu dong thoi. Moi lop la mot anh
      // ARGB32 ca trang (long side ≤ 4000px ⇒ toi da ~45 MB/lop, thuong 10-25 MB).
      // 6 lop ≈ toi da ~270 MB. Khong bao gio giu vo han (bai hoc RAM 6,2 GB).
      static constexpr int    kFgnMaxLayers = 6;
     // Object-count threshold above which a page is "heavy": raster can never finish
     // (2,5 trieu path), so rasterOnly is bypassed and the vector layer stays allowed.
     static constexpr int    kHeavyObjectThreshold = 400000;

    // ── Layout ────────────────────────────────────────────────────────────────
    // Recompute m_pageTopY, canvas size, and scrollbar ranges.
    void rebuildLayout();
    // Update scrollbar ranges from current canvas dimensions.
    void updateScrollBars();
    // Doi zoom sao cho DIEM TAI LIEU duoi `anchorVp` (toa do khung nhin) dung yen.
    // Dung chung cho Ctrl+wheel (anchor = con tro) va setZoom (anchor = tam khung nhin).
    // 🔴 KHONG neo bang ti le pixel `canvas * (newZoom/m_zoom)`: bo cuc co kGap/kHPad
    // hang so + can giua (pageLeftX = m_canvasW/2 - pageW/2), khong no theo zoom.
    // DE 20/12 17h30: trang nang co du o cache cho ca trang o muc zoom newZoom (chi doc dia, khong PDFium).
    // allowDisk=false: chi doc bo nho (m_wholeCachedOk), KHONG stat tep tren luong UI (duong wheel).
    bool wholePageCachedAt(int page, double newZoom, bool allowDisk = true) const;
    // DE 20/12 18h30: nho cac (md5|trang|dpi) da du o tren dia (chi ket qua DUONG). O bi xoa sau do ⇒
    // requestRegionOrCache tu roi ve duong cu (null ⇒ regionNeeded), khong sai.
    mutable QSet<QString> m_wholeCachedOk;
    // CEO 22/12: dem san tren luong nen cac muc o (72/144/288) da co du tren dia, de nac zoom dau tien sang muc moi khong cho het nhip 350 ms.
    void prewarmWholeCached(int page);
    QSet<QString> m_wholeCachedProbed;
    int m_zoomDebounceMs = 350;   // debounce zoom mac dinh (ghi khi khoi tao)
    void zoomAnchored(double newZoom, const QPointF& anchorVp);

    // ── Rendering helpers ─────────────────────────────────────────────────────
    // Return the page index most-visible in the viewport (used by currentPage).
    int pageAtCenter() const;
    // Request renders for visible pages ± 1 buffer page.
    void requestVisiblePages();
    void settlePrimaryPage();
    // True if any part of page i overlaps the current scrolled viewport.
    bool pageVisible(int i) const;
    // DE 26/12 00h58: TileView dang bat (TR_TILEVIEW=1 va m_tv da tao) ⇒ tat duong ve cu.
    bool tileViewOn() const;
    // Request a continuous render for page at scale, but skip if an identical
    // (page, scale) render is already in flight (m_pendingRenderScale). If a
    // render for the page is pending at a DIFFERENT scale, cancel it first
    // instead of stacking a duplicate. All continuous render requests must
    // route through here (settle timer, retry timer, neighbor pages).
    void requestContinuousRender(int page, double scale);
    void requestHeavyPrimaryNow();
    void requestVisibleSharpRegion();
    bool pageImageMatchesZoom(int page) const;
    // DE 25/12 (MOT KIEU VE): anh trang dung ti le view m_zoom (ve thang, k=1).
    bool imageAtViewScale(int page) const;
    // DE 25/12 16h27 (N1): lop net con DUNG m_zoom×dpr va cung phien ban noi dung/chu thich cua trang.
    bool sharpCurrentFor(int page) const;
    // DE 25/12 (muc 3 / buoc 3): dung yen + lop net PDFium dung m_zoom ⇒ KHONG ve vector, ve PDFium thang.
    bool restingPdfiumOverVector(int page) const;

    // ── Coordinate helpers ────────────────────────────────────────────────────
    // Canvas Y of the top edge of page i (before scrolling).
    int pageTopY(int i) const;
    // T17 (GOP 18/12): [first,end) cac trang co vung Y giao (y0,y1), tim bang nhi phan.
    std::pair<int,int> visiblePageYRange(int y0, int y1) const;
    // Canvas X of the left edge of page i (centered in canvas).
    int pageLeftX(int i) const;
    // Rendered pixel width of page i.
    int pageW(int i) const;
    // Rendered pixel height of page i.
    int pageH(int i) const;

    // ── Document state ────────────────────────────────────────────────────────
    PdfDocument*   m_doc      = nullptr;
    PdfRenderer*   m_renderer = nullptr;
    // TileView L2: chi tao khi TR_TILEVIEW=1. Khong co co thi m_tv luon null, app y nhu cu.
    std::unique_ptr<tr::ui::TileView> m_tv;
    FPDF_DOCUMENT  m_tvDoc = nullptr;
    // DE 27/12 (muc 2): dinh danh tang dan moi lan setDocument; con tro FPDF co the duoc cap lai cho tab moi.
    quint64 m_docSerial = 0;
    quint64 m_tvDocSerial = 0;
    // DE 27/12 (loi 10): the he TileView. Tin hieu thumbReady da xep hang cua TileView CU
    // (tep truoc) van toi sau khi m_tv thay; chi phat khi the he khop m_tvGen hien hanh.
    quint64 m_tvGen = 0;
    std::function<quint64(const void*)> m_editedSerialOf;
    std::function<QImage(quint64,int,QSize,QRect,const std::function<bool()>&,bool*)> m_editedDraw;
    // DE 26/12 13h32 (3): co overlay theo trang, doc tu luong ve o (khoa rieng, mac dinh true).
    struct OverlayFlags {
        QMutex mu;
        QHash<int, bool> on;
        void set(int p, bool v) { QMutexLocker l(&mu); on[p] = v; }
        bool get(int p) { QMutexLocker l(&mu); return on.value(p, true); }
    };
    std::shared_ptr<OverlayFlags> m_ovFlags = std::make_shared<OverlayFlags>();
    QVector<int> m_thumbWishPages;   // DE 25/12 22h32: trang cot thu nho dang thay
    std::unique_ptr<tr::core::ThumbWorkerPool> m_thumbPool;   // DE 25/12 22h50: thu nho rev 0 o tien trinh phu
    bool m_thumbPoolOff = true;      // true: TileView lo het (co mat khau, loi tien trinh phu)
    // DE 27/12 (muc 2): the he cua pool thu nho. Moi lan mo tep tang len; ket qua muon cua tep cu
    // (dang nam trong hang doi signal) co the trung revision 0 voi tep moi ⇒ bi bo theo the he.
    quint64 m_thumbPoolGen = 0;
    void requestPoolThumbs();
    QSet<int>    m_thumbDirect;      // trang rev 0 da co anh thu nho VE THANG (anh ghep tu o khong duoc de len)
    // DE 27/12 (loi 6): giu anh thu nho rev 0 cua tep dang mo; TileView moi (sau setDocument/openTab) nap lai,
    // de o trong khong bi ve trang trang trong ~300 ms cho pool.
    QHash<int, QImage> m_thumbKeep;
    QString            m_thumbKeepPath;
    int                m_thumbKeepW = 0;
    void rememberThumb(int page, int w, const QImage& img);
    void restoreThumbsToTv();
    int          m_thumbWishW = 0;   // chieu rong thu nho (px)
    int            m_tvLastY = 0;   // vi tri cuon truoc de suy ra huong (dir) cho TileView
    void syncTileView();
    // L3 m3: lich su phien ban theo trang (Undo/Redo). Xoa khi TileView doi.
    QHash<int, QVector<quint32>> m_revUndo, m_revRedo;
    // DE 25/12 22h00: chay SAU khi PageCache cua trang da bo (xem bumpPageRevision). Khong bo qua khi m_tv doi.
    void applyPageRevision(FPDF_DOCUMENT doc, int page, int step, const QVector<QRectF>& boundsPt);
    int            m_pageCount = 0;
    QVector<QSizeF> m_pageSizePt;   // size in PDF points for each page

    // ── Layout cache ──────────────────────────────────────────────────────────
    QVector<int>   m_pageTopY_cache;  // canvas Y of top of each page
    bool           m_twoUp = false;   // TR-T2: xem hai trang canh nhau
    int            m_canvasW = 0;
    int            m_canvasH = 0;
    // LOI 2 (0921): hRange lan truoc. updateScrollBars CHI canh giua khi range vua
    // tro nen lot-trong (m_lastHRange >= 0); lan resize sau do giu vi tri nguoi dung.
    int            m_lastHRange = 0;
    // Auto-center trang ngang: m_autoCenterPage = trang da can giua (-1 = tat),
    // m_autoCenterX = gia tri scrollbar luc can giua. Nguoi dung keo/cuon/zoom
    // lam value != m_autoCenterX ⇒ auto-center tu dong tat (khong can sua them).
    int            m_autoCenterPage = -1;
    int            m_autoCenterX    = 0;
    // B3 (SPEC_DC): badge kich thuoc trang hien khi re chuot (goc duoi-trai)
    PageSizeBadge* m_sizeBadge = nullptr;
    // GIAO-DIEN-ADOBE (F4/F9): chieu rong viewport lan goi updateScrollBars truoc.
    // vpW doi (dong/mo rail, Tools pane, doi co cua so) ma nguoi dung CHUA keo ngang
    // lech tam thi canh giua lai — bat ke canvas co lot trong khung nhin hay khong.
    int            m_lastVpW = -1;

    // ── Render cache ──────────────────────────────────────────────────────────
    QHash<int, QPixmap> m_pageImages; // keyed by page index
    QHash<int, QPixmap> m_pageLowRes; // low-res placeholders for fast scroll
    QSet<int>           m_pageLowResStale; // DE 24/12 14h45: tho cu het han sau sua/Undo/Redo (xoa khi thumbnail moi ghi vao)
    QHash<int, QPixmap> m_pagePreview;   // 1027: ban ve do dang cua trang nang, chi de thay "Loading..."
    QHash<int, qint64>  m_pagePreviewMs;
    QHash<int, int>     m_pagePreviewInk;   // 1.6: so mau 'co muc' cua anh tam/xem truoc — ban ve do dang thua hon thi khong de len
    QHash<int, quint64> m_contStoreGen; // LƯỢT 36: gen mỗi lần nhận ảnh — kết quả thu nhỏ cũ bị bỏ
    // LƯỢT 37 (reviewer lỗi 1): m_contStoreGen chỉ chặn "ảnh MỚI hơn cùng trang", KHÔNG chặn
    // "tài liệu đã đổi". Đổi tab/đóng tab/setDocument không đụng m_contStoreGen ⇒ lambda thu nhỏ
    // nền của tài liệu cũ vẫn khớp gen và ghi ảnh CŨ vào kho của tài liệu MỚI (kèm nhãn
    // m_pageImageZoom giả ⇒ settle timer không vẽ lại ⇒ trang sai vĩnh viễn). docGen tăng ở MỌI
    // setDocument/clearDocument ⇒ định danh tài liệu gắn vào gen. Chỉ-tăng, không reset.
    quint64 m_contDocGen = 0;
    // Passive worker progress survives document switches and superseded images,
    // so a pending page can be distinguished from earlier jobs ahead of it.
    struct ContinuousConversionProgress {
        int page;
        int sourceWidth;
        int sourceHeight;
        int outputWidth;
        quint64 docGen;
        quint64 storeGen;
        QElapsedTimer elapsed;
        std::atomic<qint64> workerStartedMs{-1};
        std::atomic<qint64> workerFinishedMs{-1};
        std::atomic<quintptr> workerThreadId{0};
        std::atomic<int> workerPriority{-1};
        // DE 22/12 (muc 2, chuoi UNSETTLED): job da bi thay the boi job moi cung trang (gen moi) ⇒ worker bo qua.
        std::atomic<bool> superseded{false};
    };
    struct PendingContinuousConversion {
        qint64 imageKey;
        int outputWidth;
        double renderedScale;
        quint64 docGen;
        quint64 storeGen;
    };
    QHash<int, PendingContinuousConversion> m_contConversions;
    QList<std::shared_ptr<ContinuousConversionProgress>> m_contConversionJobs;
    // LƯỢT 37: bằng chứng cho probe bước O — đếm thu nhỏ đang chạy + số lần guard bỏ bản cũ.
    int   m_contDownscaleInFlight = 0;
    qint64 m_contStaleDrops = 0;
    QHash<int, double>  m_pageImageZoom; // zoom level when each image was rendered
    QHash<int, double>  m_pageImageViewZoom; // display zoom whose sampling produced the bitmap
    QHash<int, quint64> m_pageImageContentHash; // B2: bam noi dung luc render cua m_pageImages (0 = chua ro)
    QHash<int, quint64> m_pageImageAnnotRev;    // B2 (N6): phien ban chu thich luc YEU CAU render (0 = chua ro)
    tr::ContentRevisionStore m_contentStash;   // B2: anh trang bi bo, khoa (trang, bam, annotRev, zoom); chi dung khi TR_B2_STASH=1
    // DE 24/12 12h35: trang mo dau ve LON roi thu nho mượt. Luu (tỉ lệ lon/DPR, zoom) de lan xin lai sau sua/Undo
    // ve cung tỉ lệ lon ⇒ cung duong thu nho ⇒ khong ra net dam.
    QHash<int, QPair<double,double>> m_contBigScale;
    // bg: mau nen that lay tu vien quanh o chu cu (luc dat lop), khong phai mau trang.
    struct TempTextLayer { QRectF boundsPt; QString text; QString family; double sizePt=0; QRgb color=0xff000000; QRgb bg=0xff000000; };
    QHash<int, TempTextLayer> m_tempText;   // DE 12h05 muc 3: chu moi ve tam tren khung chu cu
    QSet<int>           m_continuousRequested; // pages currently being rendered
    // Yeu cau render dang bay theo cap (page, scale): lan chong bom viec trung —
    // trang 2,54 trieu path render lau, setDocument/scroll retry hoi lai lien tuc
    // cung (page, scale) lam render CU chua xong da bi da di lam lai tu dau.
    // Xoa khi anh ve xong (continuousPageReady) va khi doi tai lieu/reset zoom.
    QHash<int, double>  m_pendingRenderScale;
    // CEO 25/12 19h28 (2): trang có VÙNG NÉT đang bay (xin từ emitRegionNeeded, chưa về onRegionReady).
    // Trong lúc đó trang này KHÔNG đặt g_pdfiumUrgentPage (syncUrgentPrimary); về rồi đặt lại.
    // Có trần 2 s: yêu cầu bị huỷ có thể không bao giờ về, không được khoá cờ mãi.
    int                 m_sharpFlightPage = -1;
    qint64              m_sharpFlightMs = 0;

// ── View state ────────────────────────────────────────────────────────────
     double  m_zoom     = 1.0;
     // Dang zoom: cam moi yeu cau anh (requestVisiblePages/requestNeighborPages) de
     // khong doc cache dia DONG BO o luong giao dien giua setZoom. Chi huy sau khi
     // zoom dung (cuoi setZoom) — anh cu van duoc ve scale tam trong paintEvent.
     bool    m_zooming  = false;
     bool    m_warmDraw = false;   // DB-ZOOMNET2: dang chay prewarmGl
    bool    m_darkMode = false;
    // E6 (DE 16/12 muc 1): drop-shadow ring cached per page size and theme (drawn once, blitted per page).
    QImage  m_shadowCache;
    QSize   m_shadowCacheSize;
    bool    m_shadowCacheDark = false;
     bool    m_fastMode = true;   // default to fast mode
     PdfGpuView::ViewTool m_tool = PdfGpuView::ViewTool::Pan;

    // ── Drag-pan state ────────────────────────────────────────────────────────
    bool    m_panning      = false;
    // 🔴 0928 LƯỢT 13: đọc TỪ luồng worker (vét huỷ trong VectorLayer::build) nên
    // phải là atomic — nếu không thì đây là data race mới, đúng thứ mà LƯỢT 12
    // dựng khoá chung để diệt. GUI thread ghi, worker chỉ đọc.
    std::atomic<int> m_vecGen{0};
    bool    m_pickCandidate = false;
    int     m_pickPage = -1;
    QPointF m_pickPt;
    QPoint  m_panPressPos;
    QPoint  m_lastMousePos;

    // ── Chon/keo markup (SPEC_CONTINUOUS_MARKUP_EDIT_2026-08-16) ─────────────
    int     m_selPage = -1;        // trang so huu rect chon (display space)
    QRectF  m_selRect;             // toa do hien thi, Y-down
    bool    m_hasSel = false;
    bool    m_draggingAnnot = false;
    QPoint  m_dragStart;
    QRectF  m_dragOrigRect;
    QPointF m_dragPixelDelta;
    QString m_dragUid;
    QRectF  m_dragNoteRect;
    QPointF m_dragNoteOffsetPt;
    // Insert Image: co gian Stamp bang 4 tay nam goc (giu ty le, Shift = tu do).
    bool    m_selResizable   = false;
    int     m_resizingCorner = -1;   // 0=TL,1=TR,2=BR,3=BL
    QRectF  m_resizeOrigRect;
    QPointF selHandlePos(int corner) const;
    int     handleAt(const QPointF& dispPt) const;
    QRectF  resizeRectFor(int corner, const QPointF& dragDisp, bool keepAspect) const;
    // Widget pos (viewport) -> toa do hien thi cua m_selPage.
    QPointF selPageWidgetToDisp(const QPoint& widgetPos) const;
    // Widget pos → trang + diem hien thi (Y-down, da ap /Rotate + pageBoxOrigin).
    // Giong PdfGpuView::widgetToPdf — MainWindow hit-test AnnotInfo.rect cung khong gian.
    bool resolvePageDisplayPos(const QPoint& widgetPos, int* page, QPointF* dispPt) const;

    // ── Text-selection state (Alt+drag) ──────────────────────────────────────
    bool    m_selecting    = false;
    QPoint  m_selStart;
    QPoint  m_selEnd;

    void drawSelection(QPainter& p);

    // Chon khung (tool Select). Toa do CANVAS (da cong scroll) de cuon giua luc keo van dung.
    bool    m_marquee = false;
    int     m_marqPage = -1;
    QPoint  m_marqStartCanvas, m_marqEndCanvas;
    int     m_marqMods = 0;
    QList<QRectF> m_groupRects;
    std::function<bool(int, const QPointF&)> m_markupHit;
    void startMarquee(int page, const QPoint& widgetPos);

    // ── Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE) ─────────────────────
    bool    m_selDragging   = false;
    int     m_selAnchorPage = -1;
    int     m_selAnchorChar = -1;
    int     m_selFocusPage  = -1;
    int     m_selFocusChar  = -1;
    QHash<int, QList<QRectF>> m_selRectsByPage;   // toa do hien thi de ve
    // Dem dblclick lien tiep (2=nhay dup, 3=nhay ba) theo doubleClickInterval.
    QElapsedTimer m_clickClock;
    bool m_clickValid = false;
    // Vung chon do nhay dup/ba tao ra: nha chuot phai GIU NGUYEN (khong mo rong).
    bool m_selClickGesture = false;
    // Tu cuon khi keo toi mep tren/duoi vung nhin.
    QTimer* m_autoScrollTimer = nullptr;
    QPoint  m_autoScrollMousePos;

    // Widget pos → trang + diem PDF user space (goi lai duong quy doi paintEvent).
    // load=false (mac dinh): chi doc dem PageCache — mouseMove khong duoc nap.
    // load=true: duoc phep nap (mousePress / bat dau chon chu).
    bool resolvePageSpacePos(const QPoint& widgetPos, int* page, QPointF* pagePt,
                             bool load = false) const;
    // Nhan chuot tai vi tri (clickCount: 1=normal, 2=word, 3=line).
    void beginTextSelection(const QPoint& widgetPos, int clickCount);
    void updateTextSelectionFocus(const QPoint& widgetPos);
    void finishTextSelection();
    void emitSelectionState();
    void clearTextSelectionInternal();
    bool hasSelectableTextAt(const QPoint& widgetPos);
    void updateViewCursor(const QPoint& widgetPos);
    void startAutoScrollIfNeeded(const QPoint& widgetPos);
    void stopAutoScroll();

    // ── Link (SPEC_PDF_LINKS) ──────────────────────────────────────────────
    // widgetPos la toa do viewport. Goi lai tu notifier khi link tinh xong
    // de cap nhat con tro ngay khong can re chuot.
    void updateLinkHover(const QPoint& widgetPos);
    void onLinksReady(quintptr doc, int pageIndex);
    bool tryActivateLink(QMouseEvent* event);
    bool m_hoveringLink = false;
    QPoint m_lastHoverPos;   // vi tri con tro lan mouseMove cuoi (de linksReady cap nhat)
    QTimer* m_flashTimer = nullptr;   // lap ve khi flash dang chay
    QElapsedTimer m_flashClock;
    int     m_flashPage = -1;
    QRectF  m_flashRect;

    // ── Signals ───────────────────────────────────────────────────────────────
    int     m_lastEmittedPage = -1;
    QTimer* m_zoomTimer = nullptr;     // 150 ms debounce for zoomChanged
    QTimer* m_scrollTimer = nullptr;   // debounce for pageChanged on scroll
    QTimer* m_sharpTimer = nullptr;    // 180 ms debounce for sharp-region request

    // Renderer signal connections (kept so we can disconnect on document change).
    QMetaObject::Connection m_continuousPageReadyConn;
    QMetaObject::Connection m_regionReadyConn;
    QMetaObject::Connection m_regionFailedConn;   // DB-ZOOMNET: vung loi/huy -> xin lai ngay
    QMetaObject::Connection m_regionNeededConn;
    QElapsedTimer m_diagRegionClock;   // DE 20/12 16h58: do thoi gian regionNeeded -> onRegionReady (chi TR_TILE_DIAG)
    int m_diagRegionPage = -1; QRect m_diagRegionRect;
    // DE 21/12 (lan 6): dem yeu cau o tile-server phat ra tu duong ghep cache (chi chan doan, TR_TILE_DIAG)
    int m_tileReqCount = 0; QElapsedTimer m_tileReqClock;

    // Tracks which (page → zoom) pairs have already been probed from cache.
    // Prevents repeated synchronous disk reads when cached images don't match
    // current continuous zoom. Cleared on zoom change.
    QHash<int, double> m_cacheProbed;

    // Retry timer for primary page when rendering is skipped due to maxConcurrent limit.
    QTimer* m_retryTimer = nullptr;

    // ── Sharp-region overlay ─────────────────────────────────────────────────
    // Renders only the visible region at full zoom when the base page image is
    // clamped (kMaxPx limit), providing crisp text at high zoom levels.
    int     m_sharpPage    = -1;
    double  m_sharpScale   = 0.0;
    double  m_sharpDpr     = 0.0;   // DE 25/12 16h27: dpr luc ve lop net (SKIP chi khi trung)
    quint64 m_sharpContentHash = 0; // DE 25/12 16h27: bam noi dung trang luc ve lop net
    quint64 m_sharpAnnotRev    = 0; // DE 25/12 16h27: phien ban chu thich luc ve lop net
    // DE 25/12 17h40 (rao vong lap): yeu cau lop net gan nhat (trang, noi dung, chu thich, zoom, dpr, vung, thoi diem).
    // Cung khoa trong 2 s va chua co lop net ⇒ khong hen them. Lop net duoc dat ⇒ xoa (page = -1).
    struct SharpAsk { int page = -1; quint64 hash = 0; quint64 rev = 0; double zoom = 0; double dpr = 0; QRect region; qint64 ms = 0; };
    SharpAsk m_sharpAsk;
    QRect   m_sharpRegion;
    bool m_probeArmed = false;            // DE 21/12: probe dang do moc net dau tien
    qint64 m_probeFirstSharpMs = -1;
    QElapsedTimer m_probeArmClock;
    quint64 m_sharpInstallSeq = 0;        // tang moi khi cai vung net moi (probe do thoi diem net that)
    QRect   m_pendingSharpPatch;          // BETA-95: vung ve lai (px) cho Delete, dan vao anh net
    int     m_pendingSharpPatchPage = -1;
    // DE 23/12 (muc 1): trang vua bi sua/Undo. Anh net tu duong ghep tile (72 dpi, lay mau lai) chi la anh tam;
    // lan ghep tile dau tien sau do phai duoc thay bang mot lan render net o scale that (regionNeeded), roi xoa co.
    QSet<int> m_editTempSharpPages;
    // DE 24/12 09h55 (a): vung sua/Undo duoc dung lai bang PDFium o TI LE ANH TRANG (m_pageImages) roi dan vao anh do.
    // Chi giu MOT yeu cau dang cho; ket qua den ma khong khop ⇒ bo qua (duong cu).
    int     m_pendingImgPatchPage = -1;
    QRect   m_pendingImgPatch;            // vung dang xin render (o ti le x4 khi DE 12h05 muc 2)
    QRect   m_pendingImgPatchDst;         // khung dich (px anh trang) sau khi thu nho mượt; invalid = dan thang
    double  m_pendingImgPatchScale = 0;   // ti le (px/pt) cua anh trang luc xin
    int     m_pendingImgPatchRetry = 0;   // so lan xin lai (renderer bo yeu cau bi thay the im lang)
    // DE 24/12 09h55 (b): trang da duoc va anh trang sau sua/Undo ⇒ khong cai lop net zoom thap len tren no.
    QSet<int> m_imagePatchedPages;
    // DE 24/12 11h15: anh trang GIU sau khi noi dung doi nhung chua va: co the con noi dung cu. Region PDFium moi
    // o dung ti le anh trang duoc dan vao anh (onRegionReady); anh trang moi ve thi xoa dau.
    QSet<int> m_pageImageStale;
    // DE 24/12 14h45 (WD_B): tỉ lệ vẽ LẦN MỞ ĐẦU của ảnh trang (renderedScale, zoom lúc vẽ). Vá sau sửa/Undo
    // xin PDFium đúng tỉ lệ này rồi thu nhỏ mượt, như đường đã làm ra ảnh trang (không dùng 4x ti le hien thi).
    QHash<int, QPair<double,double>> m_pageSrcScale;
    // DE 24/12 19h40 (WD_C): anh LON cua trang dang nhin bi bo (genMismatch) va khong ai xin lai ⇒ lop net
    // 0,39x nam do. "Con no anh lon": xin lai toi da 3 lan khi trang van nhin thay va chua co yeu cau dang cho.
    // Xoa khi co anh lon, doi zoom, mo tep khac. KHONG cai lop net co ti le nho hon ti le anh nguon khi con no.
    struct ImgDebt { double targetScale = 0.0; double zoom = 0.0; int tries = 0; };
    QHash<int, ImgDebt> m_imgDebt;
    // DE 24/12 20h50 (C): trang dang cho noi dung moi (pageContentApplied) — probe khong tinh la san sang.
    QSet<int> m_contentAwait;
    QTimer* m_imgDebtTimer = nullptr;
    void serviceImgDebt();
    // DE 24/12 12h05 (2): vung dan bi hoan vi byte noi dung chua ap ⇒ nho lai, xin lai khi trang da ap noi dung.
    int m_staleWaitPage = -1;
    QRect m_staleWaitRegion;
    double m_staleWaitScale = 0.0;
    bool m_keepSharpOnInvalidate = false;
    bool pageImageDpiOk(int page) const;
    bool queueImagePatchRender(int page, double scale, const QRect& regionPx, const QPixmap& pageImage);
    QPixmap m_sharpPixmap;
    // DE 25/12 18h16 (a): lop net hien tai chi la anh tam ghep tu kho o (k != 1) chu chua phai anh ve thang o m_zoom.
    bool m_sharpTemp = false;
    // DE 25/12 B1 (N3): lop net cua cac trang DANG THAY ma KHONG phai trang giua (m_sharp* chi giu trang giua).
    struct SideSharp { double scale = 0.0; QRect region; QPixmap pix; };
    QHash<int, SideSharp> m_sharpSide;
    void requestSideSharpRegions();
    // DB-ZOOMNET (D): vung nhin xin 2 buoc — LOI GIUA (~38% dien tich, ve nhanh) roi ca vung. Buoc 2 chi
    // phat khi loi ve xong (hoac het 450 ms), vi moi yeu cau region moi huy yeu cau region truoc.
    void onRegionReady(int pageIndex, double scale, QRect regionPx, QImage img);
    void requestFullRegionNow();
    // DE 20/12 (muc 3e): trang nang co o kim tu thap tren dia ⇒ ghep vung nhin tu o (khong ve lai);
    // thieu o ⇒ xin renderer nhu cu. Ket qua tra qua onRegionReady o lan vong su kien ke tiep.
    void requestRegionOrCache(int pageIndex, double scale, QRect regionPx);
    // DE 24/12 23h05 B1(b): diem phat DUY NHAT cua regionNeeded; trang dang cho noi dung moi (m_contentAwait) ⇒ bo.
    void emitRegionNeeded(int pageIndex, double scale, QRect regionPx);
    QString m_pyramidMd5;
    bool m_tileOk = true;   // false: tile-server hong ⇒ dung duong ve cu cho trang nang
    // DE 22/12 (muc 2b, perf_continuous): tileRegionNeeded khong co nguoi nhan (khong co MainWindow ⇒ khong co tile-server)
    // thi yeu cau o bi mat im lang, vong thu lai xin mai ma khong ve gi. Khi khong co nguoi nhan ⇒ dung duong cu (regionNeeded).
    bool tileServerWired() const {
        return m_tileOk && receivers(SIGNAL(tileRegionNeeded(int, int, int, int, int, int, QString))) > 0;
    }
    QString m_pyramidMd5Path;
    int     m_pendFullPage  = -1;
    double  m_pendFullScale = 0.0;
    QRect   m_pendFullRect;
    QRect   m_pendCoreRect;
    QTimer* m_fullRegionTimer = nullptr;

    // ── Primary-page settle (single-mode pattern, Việc 1 2026-07-21) ─────────
    // Continuous tracks one "primary page" (the page with most visible area in
    // viewport) and treats it like single-mode: cache-first, then 400ms settle
    // timer, then render. Neighbors only after primary is done.
    QTimer* m_contSettleTimer = nullptr;
    // DE 25/12 19h42 (1a): dung yen 200 ms ⇒ ve san vung nhin cua trang ke (center±1) vao cache.
    QTimer* m_prewarmTimer = nullptr;
    int m_prewarmRetries = 0;
    void prewarmNeighborRegions();
    // DE 25/12 18h28 (B): khoang dung yen truoc lan doi trang chinh gan nhat (ms). >= 400 ⇒ trang moi ve ngay, khong settle.
    qint64  m_primarySetMs = 0;
    qint64  m_primaryIdleMs = 1000000;
    // 🔴 2026-08-31: cong cho phep DUNG lop vector. Mac dinh TAT.
    // Chi bat khi (a) cuon da dung han va (b) trang do DA co thu gi day du de nhin.
    bool m_vecBuildArmed = false;
    // 🔴 LƯỢT 33d (J): true khi setDocument gan TAI LIEU MOI (khong phai nhanh giu
    // anh cu) — lan cache-miss dau tien khong doi settle 400 ms, ve ngay.
    bool m_freshDocument = false;
    // 🔴 TR-AG4 (08/11/2026): "trang ĐẦU của tài liệu MỚI chưa được đặt lệnh vẽ".
    // Cờ 33d ở trên bị tiêu ở lượt cache-miss ĐẦU TIÊN, mà lượt đó có thể chỉ là
    // lượt dò (goto evict, không vẽ) hoặc bị `setZoom` ghi đè interval về 120 ms
    // ⇒ trang đầu vẫn phải chờ 120–400 ms vô ích (đo TR-AG2: 305 ms trước khi vẽ,
    // trong đó 126 ms là settle). Cờ này chỉ hạ khi THẬT SỰ đặt lệnh vẽ trang đầu.
    bool m_firstRasterPending = false;
    // TR-AG4: số nhịp đã HOÃN xin "vùng nét" vì trang chính chưa có ảnh (xem
    // m_sharpTimer trong ContinuousView.cpp — trần 40 nhịp × 60 ms để chống đói).
    int  m_sharpDefer = 0;
    // TR-AG4: số nhịp 20 ms đã hẹn lại vì tài liệu chưa mở xong (trần 50 = 1 s).
    int  m_firstRasterWait = 0;
    QHash<int, bool> m_vecAnnotSafe;   // trang -> nen vector co nuot markup khong
    int     m_primaryPage = -1;
    double  m_lastRequestZoom = -1.0;
    bool    m_primaryRequested = false;
    void requestNeighborPages();

    // Vector layer build timer for primary page (700ms debounce, single-shot)
    QTimer* m_vecBuildTimer = nullptr;
    void buildPrimaryVectorLayer();

    // ── Annotation overlay visuals (LÁT A 09/02) ──────────────────────────────
    // Con trỏ KHÔNG SỞ HỮU tới kho duy nhất theo tài liệu (DocTab::visualsCache).
    // Hai view (Single + Continuous) cùng đọc một kho ⇒ không còn lệch bản chép.
    const QHash<int, QList<AnnotVisual>>* m_visualsSrc = nullptr;

    // Cache trang xoay (de khong phai khoa PDFium o main thread).
    QHash<int, int> m_pageRot;
    QImage m_overlayScratch;   // T10: buffer overlay markup dung lai giua cac khung

    // ── Search highlights (nhieu trang cung luc) ─────────────────────────
    QHash<int, QList<QRectF>> m_highlightsByPage;
    int  m_highlightCurrentPage = -1;  // trang chua ket qua dang chon
    int  m_highlightCurrentIdx  = -1;  // chi so trong list cua trang do

     // LÁT B 09/02: CON TRỎ KHÔNG SỞ HỮU tới kho lớp vector duy nhất theo tài liệu
     // (DocTab::vecLayers). View DÙNG CHUNG giữa các tab -> repoint khi đổi tab. Không
     // bao giờ clear() qua con trỏ này (sẽ xoá dữ liệu của tab). m_vecStoreEmpty là kho
     // TRONG cua riêng view, chi dung khi chua gan tab nao (khong giu du lieu that), de
     // cac duong ve khong bao gio null-deref.
     QHash<int, std::shared_ptr<VectorLayer>>  m_vecStoreEmpty;
     QHash<int, std::shared_ptr<VectorLayer>>* m_vecStore = &m_vecStoreEmpty;
      // Lop bu foreign annot theo trang (C1): moi lop la mot ANH LON, co tran cung
      // kFgnMaxLayers va vung dem quanh tam nhin that (khong dung ban kinh tam).
      QHash<int, std::shared_ptr<ForeignAnnotLayer>> m_fgnLayers;
      // Evict theo tam nhin that (02/09/2026): khong duoi trang dang hien thi, giu
      // vung dem 1 viewport, duoi xa-nhat-truoc den khi ≤ tran. (Loi goi chung tu
      // setForeignAnnotLayer va ensureVectorLayers).
     void evictForeignLayers();
     // ── Vung sac net chu thich ngoai (2026-09-21) ─────────────────────────────
     // Vung anh TRONG SUOT do MainWindow (ForeignAnnotLayer::buildRegion) tra ve, ve DE LEN
     // lop bu tho cua CA MOT trang. Chi trang TRUNG TAM duoc lam net (gioi han 1 trang/luot).
     void requestForeignAnnotRegion();   // tinh vung nhin trang trung tam + phat tin hieu
     void clearForeignAnnotRegion();     // chot 4: doi lop tho / doi zoom => xoa vung cu
     int    m_fgnRegPage  = -1;
     double m_fgnRegScale = 0.0;
     QRect  m_fgnRegRect;
     QImage m_fgnRegImg;
     // Chot 3 chong-chong-viec: mot lan buildRegion bay tai mot thoi diem. Mo trong
     // setForeignAnnotRegion() (ke ca khi that bai) — thieu chot nay la cac lan render de nhau.
     bool   m_fgnRegionBuilding = false;
     // Da thu o dung (page, zoom) ma that bai (huy/alloc) => khong xep lai vo han.
     int    m_fgnRegFailPage  = -1;
     double m_fgnRegFailScale = 0.0;
     QSet<int>                                m_vecBuilding;
     QSet<int>                                m_vecTriedNoCache;
     // 2026-09-20: `center` cua lan ensureVectorLayers truoc. Doi trang trung tam thi
     // xoa dau `m_vecTriedNoCache` — dieu kien spec muc 1 ("doi trang trung tam") bi bo quen
     // o ban va truoc ⇒ trang dang xem bi danh dau luc no chi la lan can thi khong bao gio
     // duoc xep lich lai nua. Xem ensureVectorLayers().
     int                                      m_vecTriedCenter = -1;
     QThreadPool                              m_vecPool;
     QHash<int, qint64>                       m_vecBuildStart;
     QSet<int>                                m_rasterOnlyPages;   // trang chi ve bang raster (spec cont2)
     QSet<int>                                m_thumbRequested;    // trang da yeu cau thumbnail (BAC 2)
     void ensureVectorLayers();
     bool vectorWillRender(int pg) const;
     // rasterOnly co duoc ap cho trang nay khong? Trang nang (>= nguong) KHONG bi cam
     // lop vector: raster 2,54 trieu path khong bao gio ve xong, phai dung lop vector
     // tu cache de hien trang (owner chot 2026-08-30).
     // 🔴 2026-09-01: trang co chu thich ma overlay KHONG ve (Note, Text, comment ngoai) thi
    // KHONG duoc ve bang nen vector — nen vector khong chua annotation. Tu quyet tai cho,
    // khong phu thuoc MainWindow co goi setVectorAnnotSafe dung luc hay khong.
    bool trangCanRaster(int pg) const;
    bool rasterOnlyApplies(int pg) const;
    // CAU TRUC — co nen dung/xdp lop vector cho trang nay khong? CHI chan khi env raster
    // thuan hoac trang nang bi ep raster. KHONG nhuc den chu thich: lop vector la NEN,
    // phai dung duoc cho ca trang co comment (comment do lop khac ve de len). Dung cho
    // ensureVectorLayers (1220) va pageHasVector (1521) — de trang comment khong ket raster.
    bool vectorBuildBlocked(int pg) const;
     static bool contRasterOnlyEnv();   // TORREADER_CONT_RASTER=1 -> Continuous raster thuan

VectorGpuRenderer m_vgr;
    bool m_vgrInit = false;

// Khoa cache .torvec, MainWindow day sang (ContinuousView khong tu biet duong dan goc).
     QString m_vecKeyPath;
     quint64 m_vecKeyHash = 0;
     // Doc so huu key hien tai. Doi doc thi key cu PHAI bo — khong duoc dung cache
     // cua file A cho trang cua file B (bao mat noi dung).
     PdfDocument* m_vecKeyDoc = nullptr;
     // Moi duong vao Continuous deu phai co key hop le. setDocument tu dan xuat key
     // tu doc khi MainWindow quen day (duong doi tab) hoac day hash=0 (initWatcher
     // chua tinh xong) — day la nguyen nhan [torvec] SKIP reason=nokey.
     void updateVecCacheKeyFromDoc(PdfDocument* doc);
};
