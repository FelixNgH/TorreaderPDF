#pragma once
#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLBuffer>
#include <QOpenGLFramebufferObject>
#include <QImage>
#include "ui/SharpDirtyRegion.h"
#include <QPointF>
#include <QList>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QTimer>
#include <QElapsedTimer>
#include <QMatrix4x4>
#include <QHash>
#include <QSet>
#include <QPair>
#include <QVector>
#include <QKeyEvent>
#include <QStringList>
#include <functional>

#include "annotations/AnnotationTypes.h"
#include "annotations/AnnotationManager.h"
#include "core/VectorLayer.h"
#include "core/VectorGpuRenderer.h"
#include "core/ForeignAnnotLayer.h"
#include "core/PdfLinks.h"
#include "core/TextSelection.h"

class PdfDocument;
class QMouseEvent;

// GPU-accelerated PDF page viewer with viewport tiling.
// Renders the page as a low-res full-page background texture plus a grid of
// sharp 512×512 tile textures for the visible viewport region.
class PageSizeBadge;

class PdfGpuView : public QOpenGLWidget, protected QOpenGLFunctions {
    Q_OBJECT
public:
    enum class ViewTool { Pan, PlaceNote, Line, Arrow, Rectangle, Ellipse, Cloud, FreeText, Freehand, Highlight, SelectText };
    enum class ViewMode { Single, Double };

    struct AnnotOverlay {
        int     pageIndex;
        QRectF  pdfRect;
        QString snippet;
        QString uid;
    };

    struct PendingMarkup {
        AnnotTool tool;
        QColor    color;
        float     width;
        QColor    fill;
        QPointF   a, b;
        QVector<QPointF> freehand;
    };

    explicit PdfGpuView(QWidget* parent = nullptr);
    ~PdfGpuView() override;

    void setPage(int pageIndex, const QImage& pageImage, QSizeF pageSizePt);
    void setSecondPage(int pageIndex, const QImage& pageImage, QSizeF pageSizePt);
    void updatePageImage(const QImage& pageImage);

    // Accept a partial (in-progress) render from ProgressiveRenderTask
    void showPartial(int page, double scale, QImage img);
    // Bai do bo nho 31/08: view nay giu 6 QImage + 1 lop vector, MOI TAB mot bo,
    // va van giu nguyen KE CA khi dang o che do Continuous (view bi an).
    qint64 bytesHeldImages() const {
        auto B = [](const QImage& i){ return qint64(i.sizeInBytes()); };
        return B(m_lastImage) + B(m_pendingImage) + B(m_pendingPartImg)
             + B(m_sharpImage) + B(m_placeholder) + B(m_fgnRegImg) + B(m_loadPreview);
    }
    qint64 bytesVectorLayer() const;

    void setZoom(double scale);
    void centerPage();
    // Probe-only (--gpuview-zoomanchor-probe 2026-09-21): do lech neo khi setZoom
    // (nut +/- / o nhap %) sau khi da pan. Tra ve bao cao nhieu dong.
    QString probeZoomAnchor(double zoomFrom, double zoomTo, const QPointF& pan);
    void setViewMode(ViewMode mode);
    void setDarkMode(bool dark);
    void beginLoading();
    void setPendingPage(int pageIndex, QSizeF pageSizePt);
    // Goc hop trang cua trang dang hien (CropBox.left, CropBox.bottom). Mac dinh (0,0).
    void setPageBoxOrigin(const QPointF& o) { m_pageBoxOrigin = o; }
    void setTool(ViewTool tool);
    void beginSignaturePick();
    void setHighlights(const QList<QRectF>& rects);
    void setHighlights(const QList<QRectF>& all, int currentIdx);
    void clearHighlights();

    void setVectorAnnotSafe(int page, bool safe);  // xem PdfGpuView.cpp: bat bien nen-vector
    // LÁT A 09/02: Single view ĐỌC kho chú thích duy nhất theo tài liệu
    // (DocTab::visualsCache) — không còn giữ bản chép riêng nữa.
    void setVisualsStore(const QHash<int, QList<AnnotVisual>>* src) { m_visualsSrc = src; }
    void setAnnotVisuals(const QList<AnnotVisual>& visuals);
    void clearAnnotVisuals();
    void addPendingMarkup(AnnotTool tool, const AnnotStyle& style, QPointF a, QPointF b, const QVector<QPointF>& freehand = {});
    void clearPendingMarkups();
    int pendingMarkupCount() const { return m_pendingMarkups.size(); }   // selftest markup-lat: overlay dang hien
    quint64 paintSerial() const { return m_paintSerial; }
    void setSelectedAnnot(const QRectF& rectPdf);
    void clearSelectedAnnot();
    // Chon khung (lead 02/11): nhom markup dang chon -> ve khung net dut tung cai; uid de keo ca nhom theo chuot.
    void setSelectedGroup(const QList<QRectF>& rectsDisp, const QStringList& uids);
    // MainWindow cho biet diem (toa do hien thi) co nam tren markup nao khong (de Select tool uu tien markup hon chu).
    void setMarkupHitTester(std::function<bool(int, const QPointF&)> f) { m_markupHit = std::move(f); }
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): cho phep co gian bang 4 tay nam
    // goc. Goi tu MainWindow khi annot dang chon la Stamp cua TorReader.
    void setSelectResizable(bool on);
    bool selectResizable() const { return m_selResizable; }
    void setDragTarget(const QString& uid, const QString& ghostText,
                       float fontSizePt, const QColor& ghostColor);
    void clearDragTarget();
    void setVectorLayer(std::shared_ptr<VectorLayer> layer);
    // LÁT B 09/02: Single view ĐỌC kho lớp vector duy nhất theo tài liệu (DocTab::vecLayers).
    // setVectorLayer() giu nguyen chu ky nhung chi con la lenh "ve lai tu kho" — khong con
    // nhan ban chep. View per-tab -> gan &tab->vecLayers luc tao, chet cung tab.
    void setVectorStore(const QHash<int, std::shared_ptr<VectorLayer>>* src) { m_vecSrc = src; }
    void setForeignAnnotLayer(std::shared_ptr<ForeignAnnotLayer> layer);
    void setForeignAnnotRegion(int page, double scale, QRect regionPx, const QImage& img);
    void setDragNote(const QRectF& rPt);
    void clearDragState();

    // Insert or update a tile in the current view.
    void setTile(int page, double scale, int col, int row, const QImage& img);

    // Accept a sharp region overlay rendered at true zoom (reuses PdfRenderer::requestRegion path).
    void setRegion(int page, double scale, QRect regionPx, const QImage& img);
    void invalidateSharp();
    // DE 24/12 06h45 muc 1: sua noi dung ma KHONG bo khung net cu; khung moi thay the khi render xong.
    void refreshKeepingSharp();
    bool renderPending() const;
    void probeReleaseGl();   // probe-only (bang ke RAM 7.4): tra FBO/texture/VBO cua view de do RIENG tut = bo nho phia driver GL
    void invalidateTiles();
    void invalidateTileTextures();

    // Show a blurred placeholder (thumbnail) while the full render loads.
    void setPlaceholder(const QImage& img);
    void setLoadPreview(const QImage& img);  // 1.6: chi ve khi chua co anh that

    QSize currentPageImageSize() const;
    QSizeF pageSizePt() const { return m_pageSizePt; }

    double   zoom()        const { return m_zoom; }
    int      currentPage() const { return m_pageIndex; }
    ViewTool tool()        const { return m_tool; }
    ViewMode viewMode()    const { return m_viewMode; }
    bool     hasImage()    const { return m_hasImage && !m_loading; }
    // W1 (01/09): NGUON THAT duy nhat cho "co tai lieu dang mo". KHONG hoi anh raster.
    // Cung nguon con tro tai lieu ma ContinuousView dung (m_doc -> m_pageCount):
    // moi tab tai lieu duoc setLinksDocument() luc tao (MainWindow.cpp:3683).
    bool     hasDocument() const;

    QPointF widgetToPdf(const QPointF& wp) const;
    QPointF pdfToWidget(const QPointF& pp) const;
    QRectF  pdfRectToWidget(const QRectF& r) const;
    void    centerOnPageRect(const QRectF& rectDisp);

    // Tai lieu dung de doc link (set tu MainWindow luc tao tab). Khong so huu.
    void setLinksDocument(PdfDocument* doc) { m_linksDoc = doc; }

    // Nhay link noi bo xong: ve vien khung dich ~1 giay roi mo dan
    // (SPEC_PDF_LINKS muc 4). rectDisp o toa do hien thi cua trang hien tai.
    void flashRect(const QRectF& rectDisp);

    // Xoa lua chon chu (goi khi doi trang / doi tool).
    void    clearTextSelection();
    // Rect chon chu (toa do hien thi) push tu MainWindow (SPEC_TEXTSEL_ADOBE).
    void setSelectionRects(const QList<QRectF>& dispRects);
    void clearSelectionRects();

signals:
    void zoomChanged(double scale);
    void scrolledToPage(int pageIndex);
    void noteRequested(int pageIndex, QPointF pdfPoint);
    void noteEditRequested(int pageIndex, int annotIndex);
    void textRegionSelected(int pageIndex, QRectF pageRectPts, QPoint globalPos);
    void shapeCommitRequested(int pageIndex, AnnotTool tool, QPointF start, QPointF end);
    void textBoxRequested(int pageIndex, QRectF rectPdf);
    void annotationPickRequested(int pageIndex, QPointF pdfPoint);
    void annotationContextRequested(int pageIndex, QPointF pdfPoint, QPoint globalPos);
    void annotationMoveRequested(int pageIndex, double dx, double dy);
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): ket thuc keo tay nam goc.
    // newRectDisp o toa do hien thi (Y-down). MainWindow chuyen sang /Rect PDF.
    void annotationResizeRequested(int pageIndex, QRectF newRectDisp);
    // Keo khung tren vung trong (tool Select): rectDisp o toa do hien thi; mods = Marquee::Mods.
    void annotationMarqueeRequested(int pageIndex, QRectF rectDisp, int mods);
    void signatureRectPicked(int pageIndex, QRectF rectPt);
    void freehandCommitRequested(int pageIndex, const QVector<QPointF>& points);
    // Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE). MainWindow ghi vao
    // DocTab::textSel va day rect ve lai.
    void textSelectionChanged(int anchorPage, int anchorChar,
                              int focusPage, int focusChar);
    void textSelectionCleared();
    // Chuot phai dang co vung chon → menu "Copy text" (SPEC_TEXTSEL_ADOBE).
    void copySelectionRequested(QPoint globalPos);
    // Emitted after debounce (~120ms) when pan/zoom changes the visible region.
    void tilesNeeded(int page, double scale, QRect viewportPx);
    // Roi chuot qua link (SPEC_PDF_LINKS): chuoi rong = roi khoi link.
    void linkHovered(const QString& text);
    // Bam chuot trai vao link (chi khi tool la Pan/Select): tra ve link that.
    void linkActivated(int pageIndex, const PdfLink& link);

protected:
    bool event(QEvent* event) override;
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    void wheelEvent(QWheelEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    // T16 (GOP 18/12 muc 4): menu chuot phai di qua contextMenuEvent (nhu ContinuousView), khong phat tu mousePress.
    void contextMenuEvent(QContextMenuEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;

private:
    void uploadTexture(const QImage& img);
    QMatrix4x4 computeTransform() const;
    int        m_vecCovFloorLoc = -1;
    // San do duc cho net mong hon 1px.
    // 🔴 0.15 (cu) = ve "dung vat ly": net mong hon 1px thi nhat di theo ty le. Nghe hop ly
    //    nhung tren ban ve CAD thu nho thi net 0,25pt ra mau xam ~217 tren nen trang => LUOI
    //    TRUC, COT, DAM gan nhu TANG HINH. PDFium ve hairline DAC, va do la thu app hien thi
    //    truoc khi co lop vector — nguoi dung nhan ra ngay ("nhin hoi nhat nhat", 2026-08-19).
    //    Do duoc: muc (dien tich net) 17,81% -> 17,99% (gan nhu khong doi => KHONG dong vao
    //    hinh hoc, hatch, be rong net), chi do sang trang 246,4 -> 230,8.
    //    Owner chot 0.85 sau khi so hai anh cung mot vung.
    //    Chinh theo luot bang bien moi truong TORREADER_VEC_COV_FLOOR (0..1).
    //    Thumbnail luon dung 0.90 rieng (xem renderVectorThumbnail).
    float      m_vecCovFloor = []{
                   bool ok = false;
                   const float v = qEnvironmentVariable("TORREADER_VEC_COV_FLOOR").toFloat(&ok);
                   // DE 24/12 04h41 muc 3: mac dinh 1.0 (hairline dac nhu PDFium), truoc 0.85 lam net xam khi Edit.
                   return (ok && v >= 0.0f && v <= 1.0f) ? v : 1.0f;
               }();
    QMatrix4x4 vectorTransform() const;
    QMatrix4x4 vectorTransform(int vpW, int vpH, double zoom, QPointF orig) const;
    QPointF pageOrigin() const;

    // GL resources
    QOpenGLShaderProgram*      m_program = nullptr;
    QOpenGLVertexArrayObject   m_vao;
    QOpenGLBuffer              m_vbo;
    GLuint  m_texture     = 0;
    int     m_uTransform  = -1;
    int     m_uHasTex     = -1;
    int     m_uBgColor    = -1;

    // Vector overlay GL resources
    // LÁT B 09/02: m_vecLayer la lop CUA TRANG DANG HIEN, luon duoc giai tu kho chung
    // m_vecSrc (= &DocTab::vecLayers, doc, khong so huu) — khong con la ban chep doc lap.
    const QHash<int, std::shared_ptr<VectorLayer>>* m_vecSrc = nullptr;
    std::shared_ptr<VectorLayer> m_vecLayer;
    std::shared_ptr<ForeignAnnotLayer> m_fgnLayer;
    int    m_fgnRegPage  = -1;
    double m_fgnRegScale = 0.0;
    QRect  m_fgnRegRect;
    QImage m_fgnRegImg;
    GLuint  m_vecVao = 0, m_vecVboPos = 0, m_vecVboCol = 0, m_vecVboQuad = 0, m_vecVboWidth = 0, m_vecVboDepth = 0, m_vecVboClip = 0;
    int     m_vecUploadedPage = -1;
    // SSAA cho lop vector (xem PdfGpuView::drawVectorOverlay): FBO chua anh trang
    // ve o kSS lan, blit LINEAR xuong man hinh de giu net mong hon 1px.
    QOpenGLFramebufferObject* m_ssFbo = nullptr;
    QSize m_ssFboSize;
    quint64 m_ssLayerUid = 0;
    quint32 m_ssTilesGeneration = 0;
    double m_ssZoom = 0.0;
    qreal m_ssDpr = 0.0;
    QPointF m_ssOrigin;
    int m_ssNextStroke = 0;
    int m_ssNextImage = 0, m_ssNextText = 0;
    QPointF m_ssDragNoteOffset;
    QRectF m_ssDragNoteRect;
    int     m_ssFboLastW = -1, m_ssFboLastH = -1;   // viewport cua lan ve gan nhat
    QOpenGLShaderProgram* m_vecProg = nullptr;
    int     m_vecMvpLoc = -1;
    int     m_vecViewportLoc = -1;
    int     m_vecPxPerPtLoc = -1;
    QOpenGLShaderProgram* m_fillProg = nullptr;
    int     m_fillMvpLoc = -1;
    GLuint  m_fillVao = 0, m_fillVboPos = 0, m_fillVboCol = 0, m_fillVboDepth = 0, m_fillVboClip = 0;
    QOpenGLShaderProgram* m_tileProg = nullptr;
    int m_tileMvpLoc = -1, m_tileRectLoc = -1, m_tileDepthLoc = -1, m_tileTexLoc = -1;
    int m_tileIsAlphaLoc = -1, m_tileColorLoc = -1, m_tileClipIdxLoc = -1;   // T13: uClipIdx cache 1 lan (khong tra cuu moi tile)
    QVector<GLuint> m_tileTexText;
    QVector<GLuint> m_tileTexImg;
    quint32 m_tileTexGen = 0xFFFFFFFFu;
    // 1027 (6.3): tao texture tile chu/anh ton ~170 ms o khung dau cua trang CAD (~2000 tile) = dung hinh.
    // Moi khung chi tao them trong ngan sach; tile con thieu hien o khung ke tiep. Tat khi dung vao anh xuat (thumbnail).
    QElapsedTimer m_tileClock;
    int  m_tileUploaded = 0;
    bool m_tilePending = false;
    bool m_tileNoBudget = false;
    quint64 m_tileTexUid = 0;   // uid cua VectorLayer da nap texture — doi lop la phai cap lai
    GLuint m_tileVao = 0;
    GLuint m_tileVbo = 0;   // T13: VBO cua quad tile, giu handle de glDeleteBuffers khi huy
    bool    shouldUseVectorOverlay() const;
    // Mau nen ban cua GL clear — dung chung cho cho xoa nen truoc khi ve chu (W3).
    QColor  deskBgColor() const;  // DB-01: lay theo token mat ban (cung ContinuousView)
    // "Trang co noi dung de thao tac" — KHONG dong nghia voi "co anh raster".
    // Trang thuan vector (R2 + cache .torvec) co noi dung day du ma m_hasImage van false.
    // Dung cho cac CONG TUONG TAC (chuot, cong cu ve, chon chu, link).
    // KHONG dung cho cho nao thuc su doc m_lastImage / m_texture.
    bool hasPageContent() const { return m_hasImage || shouldUseVectorOverlay(); }
    // W1 (01/09): "CO THU DE VE" = raster HOAC lop vector HOAC anh net (sharp region).
    // La dich den cho cac dieu kien hien thi dang hoi thang m_hasImage (xem
    // REPORT_WELCOME_0901.md muc 4 — danh sach 17 cho chuyen dan, KHONG doi loat).
    bool hasVisibleContent() const { return hasPageContent() || !m_sharpImage.isNull(); }
public:
    // BETA-81: trang dang xem con anh net (sharp region) hay khong. Dung de kiem
    // "sau sua/Delete khong duoc ha xuong ban mo" (test QTest).
    bool hasSharpRegion(int page) const { return m_sharpPage == page && !m_sharpImage.isNull(); }
    // Probe (test): anh net hien tai (copy) va vung no phu.
    QImage probeSharpImage() const { return m_sharpImage; }
    QRect probeSharpRegion() const { return m_sharpRegion; }
    // BETA-89: anh net hien co phu kin vung pixel r (cung scale = zoom) hay khong.
    bool sharpCovers(int page, QRect r) const {
        return m_sharpPage == page && !m_sharpImage.isNull() && qAbs(m_sharpScale - m_zoom) < 1e-6 && m_sharpRegion.contains(r);
    }
    // BETA-86: dan mot mieng da ve lai (regionPx, cung do phan giai) vao anh net dang giu,
    // khong thay ca anh. Tra false (khong doi gi) neu page/scale/vung khong khop anh net hien co.
    bool applySharpPatch(int page, double scale, QRect regionPx, const QImage& img) {
        if (page != m_sharpPage || qAbs(scale - m_sharpScale) > 1e-6 || m_sharpImage.isNull()) return false;
        if (!tr::ui::pasteSharpPatch(m_sharpImage, m_sharpRegion, img, regionPx)) return false;
        update();
        return true;
    }
    // BETA-88: yeu cau "dan" truoc khi render: vung pixel nay se duoc dan vao anh net
    // thay vi thay ca anh (setRegion). Xoa bang QRect() khi khong can nua.
    void expectSharpPatch(QRect regionPx) { m_pendingPatch = regionPx; }
private:
    // R3: ve lop vector hien tai ra anh co thumbnail bang GPU (KHONG dung PDFium).
    // Tra QImage rong neu chua co lop vector day du cho trang hien tai.
    // 🔴 PHAI goi tren LUONG GIAO DIEN — can GL context cua widget.
public:
    QImage  renderVectorThumbnail(double scale);
    bool probeHasPageContent() const { return hasPageContent(); }
private:
    void    drawVectorOverlay();
    // Ban CO THAM SO: ve lop vector vao viewport bat ky (cua so HOAC framebuffer rieng).
    // Tach ra tu drawVectorOverlay() de dung lai cho thumbnail GPU (R3).
    void    drawVectorContent(int vpW, int vpH, double zoom, QPointF orig, qreal dprIn,
                             int* nextStroke = nullptr);
    void    drawPageBase(bool pureVector);
    void    drawSharpRegion(QPainter& p, const QPointF& orig, bool pureVector);
    void    drawForeignAnnotLayers(QPainter& p, const QPointF& orig, double pw, double ph, bool pureVector);
    void    drawMarkupOverlay(QPainter& p, const QPointF& orig, bool pureVector);
    mutable bool m_vecLastOverlayState = false; // ponytail: tracks last shouldUseVectorOverlay result for logging
    bool    m_vecDrawLogged = false;             // ponytail: log first successful vector draw only
    double  m_lastTileLogZoom = -1;

    VectorGpuRenderer m_vgrUnified;
    bool              m_vgrUnifiedInit = false;

    // Pending upload
    QImage  m_pendingImage;
    bool    m_textureDirty = false;
    int     m_texW = -1, m_texH = -1;

    // View state
    int     m_pageIndex   = 0;
    QSizeF  m_pageSizePt;
    QPointF m_pageBoxOrigin;   // (0,0) voi PDF thong thuong
    double  m_zoom        = 1.0;
    QPointF m_panOffset;
    // B3 (SPEC_DC): badge kich thuoc trang hien khi re chuot (goc duoi-trai)
    PageSizeBadge* m_sizeBadge = nullptr;
    double  m_flipAccum = 0.0;
    QElapsedTimer m_flipCooldown;
    QImage  m_lastImage;
    int     m_lastImagePage = -1;
    QImage  m_placeholder;  // thumbnail shown while full render loads
    QImage  m_loadPreview;  // 1.6 (C/D): anh xem truoc tu cache dia / thumbnail he thong, ve luc dang tai (xoa khi co anh that)
    bool    m_hasImage    = false;
    bool    m_loading     = false;
    bool    m_darkMode    = false;
    ViewTool m_tool       = ViewTool::Pan;
    ViewMode m_viewMode   = ViewMode::Single;

    // Mouse
    bool    m_panning      = false;
    QPointF m_lastMousePos;

    // Shape drawing
    bool    m_drawingShape = false;
    QPointF m_shapeStart;
    QPointF m_shapeEnd;

    // Text selection (Ctrl+drag)
    bool    m_selecting  = false;
    QPointF m_selStart;
    QPointF m_selEnd;

    // Chon khung (tool Select)
    bool    m_marquee = false;
    QPointF m_marqStart, m_marqEnd;      // toa do widget
    int     m_marqMods = 0;
    QList<QRectF> m_groupRects;          // toa do hien thi
    QSet<QString> m_groupUids;
    std::function<bool(int, const QPointF&)> m_markupHit;
    bool tryBeginAnnotDrag(const QPointF& widgetPos);

    // Annotation selection rect (markup move/resize)
    QRectF m_selRect;
    bool   m_hasSel = false;
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): co gian bang tay nam goc.
    bool    m_selResizable   = false;   // annot dang chon co tay nam hay khong
    int     m_resizingCorner = -1;      // 0=TL,1=TR,2=BR,3=BL, -1=khong keo
    QRectF  m_resizeOrigRect;
    // Tra ve toa do (hien thi, Y-down) cua tay nam goc `corner` cua m_selRect.
    QPointF selHandlePos(int corner) const;
    int     handleAt(const QPointF& dispPt) const;
    // Tinh rect moi theo con tro dang keo tay nam `corner`; giu ty le tru khi Shift.
    QRectF  resizeRectFor(int corner, const QPointF& dragDisp, bool keepAspect) const;

    // ── Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE) ────────────────────
    bool    m_selDragging   = false;
    int     m_selAnchorPage = -1;
    int     m_selAnchorChar = -1;
    int     m_selFocusPage  = -1;
    int     m_selFocusChar  = -1;
    QList<QRectF> m_selRects;      // toa do hien thi de ve (mau xanh Adobe)
    QElapsedTimer m_clickClock;    // dem dblclick lien tiep (2=dup, 3=ba)
    bool m_clickValid = false;
    // Vung chon do nhay dup/ba tao ra: nha chuot phai GIU NGUYEN (khong mo rong).
    bool m_selClickGesture = false;

    // load=false (mac dinh): chi doc dem PageCache — mouseMove khong duoc nap.
    // load=true: duoc phep nap (mousePress / bat dau chon chu).
    bool resolvePageSpacePos(const QPointF& widgetPos, QPointF* pagePt,
                             bool load = false) const;
    void beginTextSelection(const QPointF& widgetPos, int clickCount);
    void updateTextSelectionFocus(const QPointF& widgetPos);
    void emitSelectionState();
    void clearTextSelectionInternal();
    bool hasSelectableTextAt(const QPointF& widgetPos);
    void updateViewCursor(const QPointF& widgetPos);

    // Signature pick mode
    bool    m_sigPickMode = false;
    bool    m_sigActive   = false;
    QPointF m_sigStart;
    QPointF m_sigEnd;

    // ── Link (SPEC_PDF_LINKS) ──────────────────────────────────────────────
    PdfDocument* m_linksDoc = nullptr;
    bool m_hoveringLink = false;
    void updateLinkHover(const QPointF& widgetPos);
    void onLinksReady(quintptr doc, int pageIndex);
    bool tryActivateLink(QMouseEvent* e);
    QPointF m_lastHoverPos;   // vi tri con tro lan mouseMove cuoi (de linksReady cap nhat)
    QTimer* m_flashTimer = nullptr;
    QElapsedTimer m_flashClock;
    QRectF  m_flashRect;

    // Drag-to-move annotation
    bool    m_draggingAnnot = false;
    QPointF m_dragStart;
    QRectF  m_dragOrigRect;
    QPointF m_dragPixelDelta;
    QString m_dragUid;
    QRectF  m_dragNoteRect;
    QPointF m_dragNoteOffsetPt;
    // Freehand drawing
    bool    m_drawingFreehand = false;
    QVector<QPointF> m_freehandPoints;
    QPointF m_freehandLastWidgetPt;

    // ponytail: most recent partial skipped during pan — flushed on pan-end
    QImage  m_pendingPartImg;
    double  m_pendingPartScale = 0.0;
    int     m_pendingPartPage  = -1;

    // Overlays (drawn via QPainter on top of GL)
    // LÁT A 09/02: con trỏ KHÔNG SỞ HỮU — kho duy nhất DocTab::visualsCache (per page).
    const QHash<int, QList<AnnotVisual>>* m_visualsSrc = nullptr;
    QHash<int, bool>        m_vecAnnotSafe;   // trang -> nen vector co nuot markup khong
    QList<QRectF>           m_highlights;
    int                     m_currentHighlightIdx = -1;
    QVector<PendingMarkup>  m_pendingMarkups;
    quint64 m_paintSerial = 0;

    QTimer* m_zoomTimer     = nullptr;

    // ── Tiling ────────────────────────────────────────────────────────────────
    QTimer* m_tileTimer    = nullptr;
    // Tiles for the current page/view: key = (col,row), value = rendered image.
    QHash<QPair<int,int>, QImage> m_tiles;
    int     m_tilePage     = -1;
    double  m_tileScale    = 0.0;
    int     m_sharpPage    = -1;
    double  m_sharpScale   = 0.0;
    QRect   m_sharpRegion;
    QRect   m_pendingPatch;
    QImage  m_sharpImage;
    void requestTiles();
    void scheduleTiles();
};
