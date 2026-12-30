#pragma once
#include <QWidget>
#include <QListWidget>
#include "PageThumbListWidget.h"   // TR-TH1: deterministic drag/drop for the Pages list
#include <QTreeWidget>
#include <QStackedWidget>
#include <QButtonGroup>
#include <QAtomicInt>
#include <QTimer>
#include <QList>
#include <QSet>
#include <QHash>
#include <QIcon>
#include <QRectF>
#include <QString>
#include <memory>
#include "annotations/AnnotationManager.h"
#include "core/PdfDocument.h"
#include "core/PdfRenderer.h"
#include "core/ThumbnailRenderPool.h"
#include "core/TextSearch.h"
#include "SearchPanel.h"
#include "OcrPanel.h"
#include "SignaturePanel.h"
#include <fpdfview.h>

class QMenu;
class QPushButton;
class QComboBox;
class QLabel;
class QFrame;
class QDialog;
class QPlainTextEdit;
class QVBoxLayout;
class ToolsSidebar;

class ThumbCurrentPageDelegate;

class ThumbnailPanel : public QWidget {
    Q_OBJECT
public:
    PdfDocument* currentDocument() const { return m_doc; }   // 1.6: MainWindow doi chieu thumbnail dang thuoc tab nao
    explicit ThumbnailPanel(QWidget* parent = nullptr);
    ~ThumbnailPanel() override;

    // keepMap (O8): với mỗi trang MỚI, chỉ số trang CŨ còn giữ ảnh nhỏ (-1 = vẽ lại).
    // Rỗng = không giữ gì (hành vi cũ). Chỉ dùng khi tài liệu chỉ thêm trang.
    void setDocument(PdfDocument* doc, PdfRenderer* renderer,
                     ThumbnailRenderPool* pool = nullptr,
                     bool forceRebuild = false,
                     const QList<int>& keepMap = {});
    void setComments(const QList<AnnotInfo>& comments);
    void realizeComments(bool all = false, int padOverride = -1, int budgetMs = 0);   // dung widget cho hang dang nhin thay (all: tat ca)
    void setCommentsLoading(bool loading);
    void setCommentsProgress(int scanned, int total);
    void setAnnotMgr(AnnotationManager* mgr, int pageCount);
    void setCurrentPage(int pageIndex);
    // T11 (GOP 18/12): trang vua sua noi dung ⇒ bo anh thumbnail cu va xep lai ve.
    void invalidatePage(int pageIndex);
    // DE 25/12 22h32 (TR_TILEVIEW=1): anh thu nho do TileView ve gan vao o; cung luu cache icon.
    void setTileThumb(int pageIndex, const QImage& img);
    void setActiveToolButton(int id);
    int  activeTool() const { return m_activeTool; }
    // Goi dung luong dien tu khi bam nut cong cu trong luoi (probe + dieu khien
    // tu ma, SPEC_FIX_PICK_TOOL muc NGHIEM THU).
    void activateToolFromGrid(int id);
    bool isCommentsTabVisible() const {
        return (m_stack && m_stack->currentIndex() == 2) || m_commentsExternal;
    }
    // ── B5 (Z4, GOP_Y vong 15 muc 7): danh sach Comments mo o PANEL PHAI khi o
    // che do Comment (spec Adobe DC). MainWindow lay widget nay tha vao dock phai;
    // o trang idx 2 cua stack thay bang o TRONG de chi so cac trang khong doi.
    QWidget* commentsPanelWidget() const { return m_commentsPanel; }
    bool     commentsDetached() const { return m_commentsExternal; }
    void     setCommentsDetached(bool on);
    void     setCommentsDockMode(bool on);       // C1b: Comment Toolbar bat
    void     syncRailCommentsDock(bool open);    // C1b: rail theo trang thai dock
    // Ve trang stack ve Thumbnails neu dang dung o trang Comments (rong khi dock phai).
    void     ensureCommentsHome();
    // LOI_CHU_2510-1: bam icon Comments tren rail khi CHUA bat Comment Toolbar —
    // hai m_commentsPanel that vao o stack idx 2 (panel trai) de danh sach comment
    // cua tep hien ra; bam lan nua thi dong (ve Thumbnails). Dock phai (che do
    // Comment) van la duong B5 cu, khong doi.
    void     showCommentsInSlot(bool on);
    QImage thumbnailForPage(int pageIndex) const;
    // Bo nho cac thumbnail dang giu (bang ke RAM, CHECKLIST 7.4): w*h*4 theo icon cua tung o.
    qint64 bytesThumbs(int* count = nullptr) const;
    void   applyThumbScale(double scale);   // B6: co thumbnail 0.75 / 1.0 / 1.25
    void clearThumbnails();
    void setDarkMode(bool dark);
    void refreshRailIcons();

    // TR-T1: sidebar Tools (icon "wrench" trên rail) — bấm một tool thì MainWindow chạy.
signals:
    void toolsToolActivated(const QString& entryId);

public:
    void selectCommentFor(int pageIndex, int annotIndex);
    // Menu chuot phai cua hang Comments (viewport pos). Tach ra de selftest goi dung ham san pham.
    void showCommentRowMenu(const QPoint& viewportPos);
    // Dung chung cho chuot phai va selftest: tra menu Delete cua hang (nguoi goi deleteLater).
    QMenu* buildCommentRowMenu(int row);

    // GIAO-DIEN-ADOBE §4.3 (vong 42): thanh Comment tren cua so chinh co mau · day · mo
    // inline — dung CHUNG nguoc trang thai voi khoi "Markup style" nay (mot nguon chan ly,
    // khong them state thu 2). MainWindow goi setter ⇒ keo theo annotStyleChanged nhu khi
    // nguoi dung thao tac truc tiep tren panel.
    QColor   annotColor() const { return m_annColor; }
    double   annotWidth() const { return m_annWidth; }
    int      annotFillOpacity() const { return m_annFillOpacity; }
    QComboBox* sizeCombo() const { return m_sizeCombo; }   // de keo chi so 1:1 sang combo inline
    void     setAnnotColor(const QColor& c);
    void     setAnnotWidth(double w);
    void     setAnnotFillOpacity(int pct);

    // 0927 LUOT 4 (VIEC A/C) - probe doc o sua chu thich trong sidebar.
    // CHI cho harness --sidebar-edit-probe; khong dung giong duong dung.
    struct CommentRowProbe {
        int     page = -1;
        int     indexInPage = -1;
        bool    isOwn = false;
        bool    exists = false;            // hang co that su trong list
        bool    hasEdit = false;           // co o nhap
        bool    editableInPlace = false;   // setReadOnly(false) = sua tai cho
        bool    displayOnly = false;       // true = che do CHI-HIEN-THI
        bool    hasExpandBtn = false;      // co nut expand mo popup
        QString text;                      // nguyen van ban hien ra (da them dau ...)
        bool    tooltipHasAllText = false;
        int     popupLines = -1;           // so dong trong QPlainTextEdit cua popup
        bool    popupOkEnabled = true;     // nut OK trong popup co bat hay khong
    };
    int  probeCommentRowCount() const;
    // row = -1 = de doi chon row dau tien. idxInPage dung de doi chieu voi
    // chi so doc duoc trong list (thuong khop nhau, nhung khong tu dong).
    CommentRowProbe probeCommentRow(int page, int indexInPage, int row = -1) const;
    // Mo popup theo DUNG DUONG GIONG NGUOI DUNG: goi dung nghia Qt
    // (QPushButton::click) tren nut expand, hoac keyPress Return/F2 len o.
    // false neu khong co gi de bam.
    bool probeOpenCommentPopup(int page, int indexInPage, int row = -1,
                               const QString& byButton = QString());
    // Dat chu MOI (nhieu dong, giu nguyen newline) vao QPlainTextEdit dang mo
    // roi accept() dung duong OK. false neu chua mo popup.
    bool probeSetPopupTextAndAccept(const QString& text);
    bool probeCommentPopupOpen() const { return m_cmtPopup != nullptr; }
    // 🔴 0927 LUOT 5 (LOI 3) - --sidebar-popup-hold: toa do popup DANG
    // mo (global) + toa do hang da bam (global), de harness in ra de CEO canh
    // vung chup man hinh. rGeometry() = trong mau = khi popup chua mo.
    bool probePopupGeometry(QRect* popupGlobal, QRect* rowGlobal) const;
    // Dong popup (khong ghi gi) - dung khi ket thuc gioi han giu popup.
    void closeCommentPopupIfOpen();

    // Search
    void addSearchResult(const SearchResult& result);
    void clearSearchResults();
    void activateSearch();
    void setSearchProgress(int pagesScanned, int totalPages);
    // Xoa CA o nhap + danh sach + nhan dem cua SearchPanel (doi tab).
    void resetSearch();
    // Nap lai trang thai tim kiem cua tab: truy van + danh sach ket qua.
    void setSearchResults(const QString& query, const QList<SearchResult>& results);
    // Probe (nghiem thu bang so): so ket qua + truy van dang hien thi.
    int     probeSearchCount() const { return m_searchPanel ? m_searchPanel->probeCount() : -1; }
    QString probeSearchQuery() const { return m_searchPanel ? m_searchPanel->probeQuery() : QString(); }

    // Debug counters for --thumbepoch-test harness.
    int  debugEarlyReturnCount() const { return m_dbgEarlyReturn; }
    int  debugAcceptedCount() const { return m_dbgAccepted; }
    int  debugDroppedCount()  const { return m_dbgDropped; }
    int  debugPendingCount()  const { return m_dbgPending; }
    int  debugRejectedCount() const { return m_dbgRejected; }
    void debugResetCounters() { m_dbgAccepted = 0; m_dbgDropped = 0; m_dbgPending = 0; m_dbgRejected = 0; m_dbgEarlyReturn = 0; m_dbgCacheRestored = 0; }
    int debugCacheRestoredCount() const { return m_dbgCacheRestored; }
    // O8 self-test: số ô sidebar (trang) và số ô đã có ảnh nhỏ.
    int debugItemCount() const { return m_list ? m_list->count() : 0; }
    bool debugListVisible() const { return m_list && m_list->isVisible(); }
    int debugIconCount() const;
    // Probe (--thumb-probe): so hang co hinh hoc giao viewport cua danh sach (dung dung nhu requestVisibleThumbnails).
    QList<int> debugVisibleRows() const;

    // Panel OCR cua sidebar (tab id 5, SPEC_OCR_TAB_AND_SELECT phan 1).
    OcrPanel* ocrPanel() const { return m_ocrPanel; }
    // Chuyen tab sidebar theo id (probe + dieu khien tu ma).
    void selectTab(int id);
    // Panel chu ky cua sidebar (tab id 6).
    SignaturePanel* signaturePanel() const { return m_sigPanel; }
    int  currentTabIndex() const { return m_stack ? m_stack->currentIndex() : 0; }

public slots:
    // 0928 LƯỢT 15: `draft` = ảnh CHƯA render xong (quá trần thời gian worker).
    // Mặc định false để các lời gọi thử nghiệm trong main.cpp không phải sửa.
    void onPageReady(int pageIndex, const QImage& image, quint64 epoch, bool draft = false);
    // 🔴 2026-08-31: nhan anh trang DAY DU da render san, thu nho lam thumbnail.
    // Do duoc: thumbnail cua trang quai vat ton 11.942 ms — gan bang mot luot render day du,
    // vi PDFium phai DOC LAI toan bo 2,54 trieu doi tuong du anh ra chi 300px.
    // Anh day du DA co san => chi can scale, khoi doc lai.
    void acceptFromFullRender(int pageIndex, const QImage& fullImg);
    // UX_THAT u7: thu nho 3000-4000 px -> 900 px tren luong nen (truoc: 50 ms/trang tren UI moi lan doi tab); xong thi gan o day.
    void finishFullRender(int pageIndex, const QImage& thumbImg, int srcWidth, PdfDocument* docAtStart);
    // 1027 (1.6): thumbnail NHAP tu ban ve do dang cua trang nang; anh that thay the no (xem .cpp).
    void acceptPartialPreview(int pageIndex, const QImage& partial);

signals:
    // DE 25/12 22h32: danh sach trang cot dang thay (+ ke can) de TileView uu tien ve; chi phat khi TR_TILEVIEW=1.
    void tileWishChanged(const QVector<int>& pages, int widthPx);
    void     pageMenuRequested();   // B6: nut ⋯ cua panel Page Thumbnails — MainWindow mo menu thao tac trang
    void pageClicked(int pageIndex);
    void pageContextMenu(int pageIndex, QPoint globalPos);
    void extractPagesRequested(QList<int> pageIndices);
    void searchRequested(const QString& query, bool matchDiacritics);
    void searchResultSelected(int pageIndex, QList<QRectF> rects);
    void searchCleared();
    void pagesReordered(QList<int> newOrder);
    void bookmarksReordered(QList<int> newOrder);
    void annotToolSelected(int toolId);
    // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): nguoi dung bam nut "Insert" trong
    // tab Comments — MainWindow mo hộp chon anh roi chen vao PDF thanh Stamp.
    void insertImageRequested();
    void commentActivated(int pageIndex, int annotIndex);
    // CEO 14/12: xoa comment tu danh sach Comments (chuot phai → Delete, phim Delete).
    void commentDeleteRequested(int pageIndex, int annotIndex);
    void commentTextEdited(int page, int indexInPage, const QString& text);
    void annotStyleChanged(QColor color, double width, bool fill, int fillOpacityPct, double fontSize);
    void requestComments();
    void commentsDockToggleRequested();
    void sidebarTabChanged(int newIndex);
    void lowResPageAvailable(int pageIndex, const QImage& img);

private:
    bool m_commentsDockMode = false;
    friend class ThumbCurrentPageDelegate;
    bool eventFilter(QObject* o, QEvent* e) override;
    // 0927 LUOT 4 - mo popup sua chu thich (nhieu dong). DUNG LAI
    // NoteInputDialog (QPlainTextEdit) - khong viet hop thu hai.
    void  openCommentPopup(QWidget* row, int page, int indexInPage, bool editable);
    void  closeCommentPopup();
    void requestVisibleThumbnails();
    void resizeEvent(QResizeEvent* event) override;
    void buildBookmarks();
    void buildContentTree();
    void buildProperties();
    void syncBookmarkToPage(int pageIndex);
    // Nap hien thi chu ky cua tai lieu dang mo (bat dong bo, khong khoa luong UI).
    void loadSignatures();
    void flushPendingThumbs();
    void updateSizeComboForTool(int toolId);
    void applyToolButtonStyles();
    void updateColorBtnStyle();
    QColor currentPageHighlight() const;
    int currentPageIndex() const { return m_currentPage; }

    // Tab navigation: 2×2 button grid + stacked content widget
    QStackedWidget* m_stack          = nullptr;
    QButtonGroup*   m_tabGroup       = nullptr;

    QWidget*      m_commentsPanel   = nullptr;
    QWidget*      m_commentsSlot    = nullptr;   // B5: o trang (trong) thay m_commentsPanel trong stack
    QVBoxLayout*  m_commentsSlotLay = nullptr;   // LOI_CHU_2510-1: lay cua o idx 2 de hai panel Comments khi rail bam
    bool          m_commentsExternal = false;    // B5: list dang o dock phai MainWindow
    QListWidget*  m_commentsList    = nullptr;
    PageThumbListWidget* m_list     = nullptr;   // TR-TH1
    QTreeWidget*  m_outline         = nullptr;
    QTreeWidget*  m_contentTree     = nullptr;
    QTreeWidget*  m_propertiesTree  = nullptr;
    SearchPanel*  m_searchPanel     = nullptr;
    OcrPanel*     m_ocrPanel        = nullptr;
    SignaturePanel* m_sigPanel      = nullptr;
    ToolsSidebar*   m_toolsSidebar  = nullptr;   // TR-T1
    PdfDocument*         m_doc       = nullptr;
    PdfRenderer*         m_renderer  = nullptr;
    ThumbnailRenderPool* m_thumbPool = nullptr;
    QMetaObject::Connection m_thumbPoolConn;
    QMetaObject::Connection m_scrollConn;
    // 0928 LƯỢT 15b: gom 60 lần valueChanged của một cú cuộn bánh xe thành MỘT lần
    // đo, sau khi layout đã ngồi xuống. Không có debounce thì đo giữa lúc
    // `doItemsLayout` đang chạy ⇒ đọc vùng cũ.
    QTimer        m_scrollDebounce;
    int           m_currentPage = -1;
    // Workers own their cancellation state, never the QWidget containing it.
    std::shared_ptr<QAtomicInt> m_contentGen = std::make_shared<QAtomicInt>(0);
    std::shared_ptr<QAtomicInt> m_bookmarkGen = std::make_shared<QAtomicInt>(0);
    std::shared_ptr<QAtomicInt> m_propsGen = std::make_shared<QAtomicInt>(0);
    std::shared_ptr<QAtomicInt> m_sigGen = std::make_shared<QAtomicInt>(0);
    AnnotationManager* m_annotMgr   = nullptr;
    int                m_annotPages = 0;
    QColor       m_annColor = Qt::red; // bb-ok: mau du lieu nguoi dung chon
    double       m_annWidth = 2.0;
    bool         m_annFill  = false;
    int          m_annFillOpacity = 50;
    QPushButton* m_colorBtn = nullptr;
    QComboBox*   m_sizeCombo   = nullptr;
    QComboBox*   m_fillOpacityCombo = nullptr;   // vong 42: thanh member de thanh Comment inline doi nguoc
    QLabel*      m_commentsHint = nullptr;
    QLabel*      m_commentsHeading = nullptr;
    QLabel*      m_emptyHint    = nullptr;
    int          m_listPadLeft  = 0;
    bool         m_listPadPending = false;   // setStyleSheet(padding) dang cho gop 1 lan, khong goi long trong Resize
    // (B2: the "Document" da bo — khong con m_docCard)
    double       m_thumbScale  = 1.0;      // B6: co thumbnail 0.75 / 1.0 / 1.25
    int          m_thumbImgH   = 166;      // chieu cao anh thumbnail lon nhat trong tai lieu (o cao theo do)
    QToolButton* m_thumbZoomOutBtn = nullptr; // B6: doi icon theo theme
    QToolButton* m_thumbZoomInBtn  = nullptr;
    void         updateDocCard();
    bool         m_docCardRetry = false;
    bool         m_docCardPending = false;
    QFrame*      m_commentsSep  = nullptr;
    // Popup sua chu thich: thuoc tinh rieng de giu con trong khi popup
    // dong. parent = chinh panel (khong phai hang) - QWidget cha khong giu
    // doi tuong con nen khong lo me tham chieu.
    struct CmtRow { AnnotInfo a; bool displayOnly = false; };
    QVector<CmtRow> m_cmtRows;       // du lieu hang (item co UserRole+3 = chi so) — widget dung lazy
    bool         m_realizing    = false;
    void buildCommentRow(QListWidgetItem* item, const AnnotInfo& a, bool displayOnlyDecided);
    QDialog*     m_cmtPopup     = nullptr;
    QPlainTextEdit* m_cmtPopupEdit = nullptr;
    double       m_annFontSize = 24.0;
    bool         m_sizeIsFont  = false;
    bool         m_dark        = false;
    int          m_activeTool  = 0;
    QHash<int, QPushButton*> m_toolButtons;
    QHash<int, QPair<quint64, QImage>> m_pendingThumbs;
    QSet<int>                m_fullScaling;      // UX_THAT u7: trang dang thu nho nen (khong xep hang lai)
    QSet<int>                m_draftThumbs;      // 1027: trang dang giu thumbnail NHAP (ban ve do dang)
    QHash<int, qint64>       m_draftThumbMs;
    // O8: ảnh nhỏ bản cuối theo chỉ số trang, KHÔNG bị xoá khi trang rời vùng xem
    // (requestVisibleThumbnails chỉ gỡ icon của item). Dùng để chèn trang không vẽ lại.
    QHash<int, QIcon>        m_iconCache;
    // T15.2 (DE 18/12): tran m_iconCache; vuot nguong thi bo trang xa trang dang xem nhat.
    void cacheIcon(int page, const QIcon& icon);
    // T15.3: noi tin hieu debounce chi mot lan (truoc: moi lan setDocument noi them mot ket noi).
    bool m_scrollDebounceWired = false;
    quint64 m_acceptEpoch = 0;
    int m_dbgAccepted = 0;
    int m_dbgCacheRestored = 0;   // O8: số trang lấy lại ảnh nhỏ từ cache (không vẽ lại)
    int m_dbgDropped  = 0;
    int m_dbgPending  = 0;
    int m_dbgRejected     = 0;
    int m_dbgEarlyReturn  = 0;
};
