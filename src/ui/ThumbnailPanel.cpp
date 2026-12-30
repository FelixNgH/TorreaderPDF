#include "ThumbnailPanel.h"
#include "edit/EditRoutes.h"
#include "PageOrderUtil.h"
#include "ToolsSidebar.h"
#include "BrandTheme.h"
#include "ImageDown.h"
#include "../core/PdfRenderer.h"
#include "SearchPanel.h"
#include "ThemeTokens.h"
#include "../core/PdfiumLock.h"
#include "../core/DocTaskGate.h"
#include "../core/PdfSigner.h"
#include <QElapsedTimer>
#include <QDebug>
#include <QTimer>
#include <QVBoxLayout>
#include <QGridLayout>
#include <QScrollBar>
#include <QMutex>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <QMenu>
#include <QPushButton>
#include <QResizeEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QColorDialog>
#include <QFileInfo>
#include <QDateTime>
#include <QHeaderView>
#include <QDragMoveEvent>
#include <fpdf_doc.h>
#include <fpdf_text.h>
#include <QFrame>
#include <QKeySequence>
#include <QShortcut>
#include <QClipboard>
#include <QApplication>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontMetrics>
#include <QScreen>
#include <QKeyEvent>
#include <QMouseEvent>
#include "NoteInputDialog.h"
#include "CommandRegistry.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QToolButton>
#include <QStyledItemDelegate>
#include <QPainter>
#include <algorithm>
#include <functional>
#include <vector>

// 0927 LUOT 5 (LOI 1): icon nut "mo o sua lon" ve bang QPainter (Win10 thieu
// glyph U+2922 -> o vuong trong). Khai bao o day vi setDarkMode() goi lai
// de doi mau theo theme, da DUNG truoc phan dinh nghia duoi.
[[maybe_unused]] static QIcon commentExpandIcon(bool dark);

extern QMutex s_pdfiumMutex;

// Mau chu tuong phan voi mau nen markup nguoi dung chon (WCAG relative
// luminance): nen sang thi chu den, nen toi thi chu trang.
static QString textColorOn(const QColor& bg) {
    const double lum = 0.2126 * bg.redF() + 0.7152 * bg.greenF() + 0.0722 * bg.blueF();
    return lum > 0.5 ? "#000000" : "#FFFFFF"; // bb-ok: mau chu tuong phan tren mau chu thich nguoi dung chon
}

// TR-TH1: the Pages list is now `PageThumbListWidget` (PageThumbListWidget.cpp).
// The dead `DropListWidget`/`rowsMoved` path was the root of the 2.4.3 bug:
// Qt6 QListWidget with InternalMove emits rowsRemoved+rowsInserted, NOT
// rowsMoved, so the document was never told about most drops.

class BookmarkTreeWidget : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    // Called after a successful drop so caller can collect the new order.
    // Qt6 QTreeWidget with InternalMove emits rowsRemoved+rowsInserted,
    // NOT rowsMoved, so we can't rely on the rowsMoved signal.
    std::function<void()> onDropped;

protected:
    // Only top-level items can be dragged
    void startDrag(Qt::DropActions actions) override {
        for (auto* item : selectedItems())
            if (item->parent()) return;
        QTreeWidget::startDrag(actions);
    }
    // Prevent "drop onto item" (reparenting); allow above/below only
    void dragMoveEvent(QDragMoveEvent* e) override {
        QPoint pos = e->position().toPoint();
        QModelIndex idx = indexAt(pos);
        if (idx.isValid()) {
            if (idx.parent().isValid()) { e->ignore(); return; }
            QRect r = visualRect(idx);
            int y = pos.y() - r.top(), h = r.height();
            if (y > h / 4 && y < h * 3 / 4) { e->ignore(); return; }
        }
        QTreeWidget::dragMoveEvent(e);
    }
    void dropEvent(QDropEvent* e) override {
        QModelIndex idx = indexAt(e->position().toPoint());
        if (idx.isValid() && idx.parent().isValid()) { e->ignore(); return; }
        QTreeWidget::dropEvent(e);
        // Fire after the event loop settles so the model reflects the new order.
        if (onDropped) QTimer::singleShot(0, this, [this]{ if (onDropped) onDropped(); });
    }
};

// Filter raw PDFium text: PDFs without ToUnicode tables produce garbage glyph-IDs.
static QString cleanPdfText(const QString& raw) {
    if (raw.isEmpty()) return {};
    QString result;
    result.reserve(raw.size());
    int bad = 0;
    for (QChar c : raw) {
        ushort u = c.unicode();
        bool ok = (u >= 0x0020 && u <= 0x007E)
               || (u >= 0x00A0 && u <= 0x024F)
               || (u >= 0x1E00 && u <= 0x1EFF)
               || (u >= 0x2000 && u <= 0x206F)
               || (u >= 0x4E00 && u <= 0x9FFF)
               || (u >= 0xAC00 && u <= 0xD7A3)
               || (u >= 0x3000 && u <= 0x303F)
               || (u == 0x0009 || u == 0x000A || u == 0x000D);
        if (ok) result += c;
        else    ++bad;
    }
    if (bad * 100 / raw.size() > 40) return {};
    return result.simplified();
}

// DB-GD v10: anh thumbnail 124x166 (truoc 110x150) — lap day hon cot 190 px, doc duoc ban ve hon.
static void updateCommentsFade(QListWidget* l);
static constexpr int kThumbBaseW = 124;
static constexpr int kThumbBaseH = 166;

// DB-01: o thumbnail om sat anh (khong de khoang trong cao khi trang nam ngang).
static void fitThumbItem(QListWidgetItem* item, const QSize& imgSize, double scale = 1.0, int imgH = kThumbBaseH) {
    if (!item || imgSize.isEmpty()) return;
    // B6: phong/thu anh trang theo m_thumbScale (0.75 / 1.0 / 1.25)
    // DB-GD v6: o dong deu (cao theo trang doc) — nhip doc deu, anh+so trang duoc can GIUA doc trong o;
    // truoc day o theo tung anh nhung QListView giu buoc theo o dau tien => khoang trong khong deu.
    Q_UNUSED(imgSize);
    const int own = item->data(Qt::UserRole + 5).toInt();   // dot 28: o cao theo CHINH trang do (ban ve ngang khong con chiu khoang trong cua trang doc)
    if (own > 0) imgH = own;
    item->setSizeHint(QSize(qMax(64, int((kThumbBaseW + 15) * scale)), qMax(64, int(imgH * scale) + 40)));   // 8 tren + anh + 6 + pill 18 + 8 duoi
}

// Custom delegate to paint the current page highlight in the thumbnail list.
// QSS rule "QListWidget::item" overrides setBackground(), so we paint manually.
class ThumbCurrentPageDelegate : public QStyledItemDelegate {
public:
    explicit ThumbCurrentPageDelegate(ThumbnailPanel* panel) : QStyledItemDelegate(panel), m_panel(panel) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        // DB-01: ve tay — anh thumbnail can giua, vien mong, so trang la "vien thuoc" mono duoi anh;
        // trang hien tai: vien 2px + nen tint + vien thuoc dac mau nhan (truoc: chu tran + khoi cao).
        const ThemeTokens& tk = BrandTheme::tokens();
        const bool cur = m_panel && index.row() == m_panel->currentPageIndex();
        const bool sel = option.state & QStyle::State_Selected;
        const bool hov = option.state & QStyle::State_MouseOver;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QRectF card = QRectF(option.rect).adjusted(2, 2, -2, -2);
        if (cur) {
            painter->setPen(QPen(BrandTheme::toColor(tk.cRing), 2));
            painter->setBrush(m_panel->currentPageHighlight());
            painter->drawRoundedRect(card, 14, 14);
        } else if (sel || hov) {
            QColor c = BrandTheme::toColor(tk.cRing);
            c.setAlpha(sel ? 70 : 28);
            painter->setPen(sel ? QPen(c, 1.5) : Qt::NoPen);
            painter->setBrush(sel ? Qt::NoBrush : QBrush(c));
            painter->drawRoundedRect(card, 14, 14);
        }
        const QIcon ic = index.data(Qt::DecorationRole).value<QIcon>();
        const int pillH = 18;
        const QRect r = option.rect;
        qreal imgBottom = -1;   // day anh that: pill dat NGAY DUOI anh, khong de de len vien anh
        if (!ic.isNull()) {
            const QPixmap pm = ic.pixmap(option.decorationSize.isValid() ? option.decorationSize : QSize(kThumbBaseW, kThumbBaseH));
            if (!pm.isNull()) {
                const qreal dpr = pm.devicePixelRatio();
                const QSizeF ps(pm.width() / dpr, pm.height() / dpr);
                const qreal blockH = ps.height() + 6 + pillH;   // anh + pill
                const qreal top = r.top() + qMax<qreal>(8, (r.height() - blockH) / 2.0);
                const QRectF pr(r.left() + (r.width() - ps.width()) / 2.0, top, ps.width(), ps.height());
                painter->drawPixmap(pr, pm, QRectF(QPointF(0, 0), QSizeF(pm.size())));
                if (BrandTheme::mode() == BrandTheme::Mode::Dark)   // cung do chay voi trang chinh (ContinuousView ha ~11%)
                    painter->fillRect(pr, QColor(0, 0, 0, 12));  // bb-ok: overlay ha do chay
                painter->setPen(QPen(BrandTheme::mode() == BrandTheme::Mode::Dark ? QColor(255, 255, 255, 56) : QColor(15, 30, 60, 40), 1));  // bb-ok: vien anh thu nho (Toi: vien sang, vien navy chim vao nen)
                painter->setBrush(Qt::NoBrush);
                painter->drawRect(pr.adjusted(-0.5, -0.5, 0.5, 0.5));
                imgBottom = pr.bottom();
            }
        }
        const QString num = index.data(Qt::DisplayRole).toString();
        QFont f(BrandTheme::monoFamily());
        f.setStyleHint(QFont::Monospace);
        f.setPixelSize(13);
        painter->setFont(f);
        const int pw = qMax(26, QFontMetrics(f).horizontalAdvance(num) + 14);
        const qreal pillY = imgBottom > 0 ? imgBottom + 6 : r.bottom() - 8 - pillH;
        if (imgBottom < 0) {   // UX gate: anh chua nap => khung giay mo thay vi o trong (thay duoc "dang nap")
            const QSize ds = option.decorationSize.isValid() ? option.decorationSize : QSize(kThumbBaseW, kThumbBaseH);
            const qreal w = qMin<qreal>(ds.width(), r.width() - 24), h = pillY - 6 - (r.top() + 8);
            if (h > 12) {
                QColor sk = BrandTheme::toColor(tk.fgDim); sk.setAlpha(22);
                painter->setPen(QPen(QColor(sk.red(), sk.green(), sk.blue(), 44), 1));
                painter->setBrush(sk);
                painter->drawRoundedRect(QRectF(r.left() + (r.width() - w) / 2.0, r.top() + 8, w, h), 3, 3);
            }
        }
        const QRectF pill(r.left() + (r.width() - pw) / 2.0, pillY, pw, pillH);
        if (cur) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(BrandTheme::toColor(tk.cBtn));   // cBtn: nen dam, chu trang >= 7:1 ca Sang lan Toi
            painter->drawRoundedRect(pill, pillH / 2.0, pillH / 2.0);
            painter->setPen(QColor(Qt::white));  // bb-ok: chu tren vien thuoc mau nhan
        } else {
            // cung kieu pill voi trang dang chon, nhung trung tinh (tint nhat) — mot giong cho moi so trang
            QColor soft = BrandTheme::toColor(tk.fgDim); soft.setAlpha(26);
            painter->setPen(Qt::NoPen);
            painter->setBrush(soft);
            painter->drawRoundedRect(pill, pillH / 2.0, pillH / 2.0);
            painter->setPen(BrandTheme::toColor(tk.fgDim));
        }
        painter->drawText(pill, Qt::AlignCenter, num);
        painter->restore();
    }

private:
    ThumbnailPanel* m_panel = nullptr;
};

// Icon rail trai: trang thai CHON (checked = QIcon::On) ve mau nhan cTxt — cung chu ky voi vien/nen pill,
// mau app chi o muc dang chon (TIEU_CHI_MY_THUAT: mau app o cho co dinh).
static QIcon railIconFor(const QString& name) {
    QIcon ico = BrandTheme::icon(name);
    const QIcon act = BrandTheme::iconColored(name, BrandTheme::toColor(BrandTheme::tokens().cTxt));
    for (int sz : {20, 30, 40}) {
        const QPixmap pm = act.pixmap(QSize(sz, sz), QIcon::Normal, QIcon::Off);
        if (!pm.isNull()) ico.addPixmap(pm, QIcon::Normal, QIcon::On);
    }
    return ico;
}

// ── Constructor ───────────────────────────────────────────────────────────────
ThumbnailPanel::ThumbnailPanel(QWidget* parent) : QWidget(parent) {

    // ── UI-00: gắn id command (giao diện giữ nguyên 100%) ─────────────
    TrCmd::declare("page.extract", "Extract Pages to New File…", "contextmenu.thumbnail");
    TrCmd::declare("edit.copytext", "Copy text", "shortcut");
    TrCmd::declare("edit.selectall", "Select all", "shortcut");

    // ── Thumbnails tab ────────────────────────────────────────────────────
    m_list = new PageThumbListWidget(this);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    QFont f = m_list->font();
    f.setPointSize(8);
    m_list->setFont(f);
    m_list->setViewMode(QListWidget::IconMode);
    m_list->setIconSize({kThumbBaseW, kThumbBaseH});
    // GOP_Y vong 3 my thuat: bo inline QSS — de QSS toan cục (token) ap dung cho scrollbar/vien

    m_list->setResizeMode(QListWidget::Adjust);
    m_list->setSpacing(10);          // khoang cach deu giua cac thumb — het 2px khop sat khung chon (DB-01)
    // (bo setUniformItemSizes: o cao bang trang doc lam thumb NGANG bi neo dinh,
    //  nhan so trang cach anh ~65px — my thuat vong 40 chi ra)
    // TR-TH1: drag/drop mode, own insertion line and the post-drop order are
    // owned by PageThumbListWidget. Do NOT re-enable InternalMove here.
    m_list->setItemDelegate(new ThumbCurrentPageDelegate(this));
    m_list->installEventFilter(this);   // DB-01: can giua cot thumbnail

    // DB-01: man trong co huong dan — chua mo tep thi khong de o trang tron.
    {
        auto* lay = new QVBoxLayout(m_list->viewport());
        lay->setContentsMargins(16, 16, 16, 16);
        m_emptyHint = new QLabel(tr("Page thumbnails appear here once you open a PDF."));
        m_emptyHint->setObjectName(QStringLiteral("thumbEmptyHint"));
        m_emptyHint->setWordWrap(true);
        m_emptyHint->setAlignment(Qt::AlignCenter);
        m_emptyHint->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_emptyHint->setStyleSheet(QStringLiteral("background:transparent; color:%1; font-size:13px;")
                                       .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
        lay->addWidget(m_emptyHint);
        // CT-01: khi thoat, ~QListModel phat modelReset SAU khi nhan (con cua viewport) da bi huy;
        // truoc day lambda doc m_emptyHint con tro treo => SIGSEGV. Dung QPointer + model, khong dung m_list.
        QPointer<QLabel> hint(m_emptyHint);
        QAbstractItemModel* mdl = m_list->model();
        auto sync = [hint, mdl]() { if (hint) hint->setVisible(mdl->rowCount() == 0); };
        connect(mdl, &QAbstractItemModel::rowsInserted, this, sync);
        connect(mdl, &QAbstractItemModel::rowsRemoved, this, sync);
        connect(mdl, &QAbstractItemModel::modelReset, this, sync);
        sync();
    }

    connect(m_list, &QListWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) {
        auto sel = m_list->selectedItems();
        if (sel.size() > 1) {
            QList<int> pages;
            for (auto* it : sel) pages.append(m_list->row(it));
            std::sort(pages.begin(), pages.end());
            QMenu menu;
            menu.addAction(
                QString("Extract %1 Pages to New File…").arg(pages.size()),
                [this, pages]{ emit extractPagesRequested(pages); });
            menu.exec(m_list->mapToGlobal(pos));
        } else if (auto* item = m_list->itemAt(pos)) {
            emit pageContextMenu(m_list->row(item), m_list->mapToGlobal(pos));
        }
    });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item){
        emit pageClicked(m_list->row(item));
    });

    // ── Bookmarks tab ─────────────────────────────────────────────────────
    m_outline = new BookmarkTreeWidget(this);
    m_outline->setHeaderHidden(true);
    m_outline->setRootIsDecorated(true);
    m_outline->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_outline->setDragEnabled(true);
    m_outline->setAcceptDrops(true);
    m_outline->setDropIndicatorShown(true);
    m_outline->setDragDropMode(QAbstractItemView::InternalMove);

    connect(m_outline, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int){
        // During Ctrl/Shift multi-select, don't navigate — preserve the selection.
        if (m_outline->selectedItems().size() > 1) return;
        int page = item->data(0, Qt::UserRole).toInt();
        if (page >= 0) emit pageClicked(page);
    });
    m_outline->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_outline, &QTreeWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) {
        auto sel = m_outline->selectedItems();
        if (sel.size() > 1) {
            QList<int> pages;
            for (auto* it : sel) {
                int pg = it->data(0, Qt::UserRole).toInt();
                if (pg >= 0 && !pages.contains(pg)) pages.append(pg);
            }
            std::sort(pages.begin(), pages.end());
            if (pages.isEmpty()) return;
            QMenu menu;
            menu.addAction(
                QString("Extract %1 Pages to New File…").arg(pages.size()),
                [this, pages]{ emit extractPagesRequested(pages); });
            menu.exec(m_outline->mapToGlobal(pos));
        } else if (auto* item = m_outline->itemAt(pos)) {
            int page = item->data(0, Qt::UserRole).toInt();
            if (page >= 0)
                emit pageContextMenu(page, m_outline->mapToGlobal(pos));
        }
    });

    // ── Content tab ───────────────────────────────────────────────────────
    // Re-use BookmarkTreeWidget so we get the same onDropped mechanism.
    m_contentTree = new BookmarkTreeWidget(this);
    m_contentTree->setHeaderHidden(true);
    m_contentTree->setRootIsDecorated(false);
    m_contentTree->setDragEnabled(true);
    m_contentTree->setAcceptDrops(true);
    m_contentTree->setDropIndicatorShown(true);
    m_contentTree->setDragDropMode(QAbstractItemView::InternalMove);
    m_contentTree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    connect(m_contentTree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int){
        int page = item->data(0, Qt::UserRole).toInt();
        qDebug() << "[Content] itemClicked page=" << page;
        if (page >= 0) emit pageClicked(page);
    });
    // Ctrl+A / Ctrl+C: select all / copy text from content tab
    auto* copyShortcut = new QShortcut(QKeySequence::Copy, m_contentTree);
    copyShortcut->setContext(Qt::WidgetShortcut);
    connect(copyShortcut, &QShortcut::activated, this, [this]() {
        QStringList lines;
        for (auto* item : m_contentTree->selectedItems())
            lines.append(item->text(0));
        if (!lines.isEmpty())
            QApplication::clipboard()->setText(lines.join("\n"));
    });
    auto* selAllShortcut = new QShortcut(QKeySequence::SelectAll, m_contentTree);
    selAllShortcut->setContext(Qt::WidgetShortcut);
    connect(selAllShortcut, &QShortcut::activated, m_contentTree, &QTreeWidget::selectAll);

    // ── Properties tab ────────────────────────────────────────────────────
    m_propertiesTree = new QTreeWidget(this);
    m_propertiesTree->setHeaderLabels({"Property", "Value"});
    m_propertiesTree->setRootIsDecorated(false);
    m_propertiesTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_propertiesTree->header()->setStretchLastSection(true);
    m_propertiesTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    // DB-01: tieu de panel da la "Properties" -> bo header "Property|Value" lap; hang thoang hon (tooltip giu gia tri day du).
    m_propertiesTree->setHeaderHidden(true);
    m_propertiesTree->setProperty("trProps", true);

    // ── Search panel (hidden, kept for future version) ────────────────────
    m_searchPanel = new SearchPanel(this);

    // ── OCR panel (tab id 5, SPEC_OCR_TAB_AND_SELECT phan 1) ─────────────
    // File rieng OcrPanel.{h,cpp}: doc hon vi ThumbnailPanel.cpp da 1100+ dong
    // va panel OCR co logic rieng (trang thai/tien do) khong thuoc ve thumbnail.
    m_ocrPanel = new OcrPanel(this);

    // ── Signatures panel (tab id 6) ─────────────────────────────────────
    m_sigPanel = new SignaturePanel(this);

    // ── TR-T1: sidebar TOOLS (cùng danh sách với menu Tools) ─────────────
    m_toolsSidebar = new ToolsSidebar(this);
    connect(m_toolsSidebar, &ToolsSidebar::toolActivated, this, &ThumbnailPanel::toolsToolActivated);

    // ── 2×2 tab-button grid + stacked content ────────────────────────────
    auto makeTabBtn = [](const QString& text, const QString& iconName) {
        auto* btn = new QPushButton(QString());
        btn->setToolTip(text);
        btn->setAccessibleName(text);
        btn->setCheckable(true);
        btn->setObjectName("sidebarTab");
        btn->setFixedSize(32, 32);
        btn->setIconSize(QSize(20, 20));
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFocusPolicy(Qt::NoFocus);   // vong focus quanh icon rail lam nhieu — chon da thay bang QSS checked (DB-01)
        btn->setProperty("railIcon", iconName);
        btn->setIcon(railIconFor(iconName));
        return btn;
    };

    auto* thumbBtn = makeTabBtn("Thumbnails", "panel-left");
    TrCmd::bindWidget(thumbBtn, "sidebar.tab.thumbnails", "Thumbnails", "sidebar.tabs");
    auto* booksBtn = makeTabBtn("Bookmarks", "bookmark");
    TrCmd::bindWidget(booksBtn, "sidebar.tab.bookmarks", "Bookmarks", "sidebar.tabs");
    auto* contBtn  = makeTabBtn("Comments", "message-square");
    TrCmd::bindWidget(contBtn, "sidebar.tab.comments", "Comments", "sidebar.tabs");
    auto* propBtn  = makeTabBtn("Properties", "list");
    TrCmd::bindWidget(propBtn, "sidebar.tab.properties", "Properties", "sidebar.tabs");
    auto* searchBtn = makeTabBtn("Search", "search");
    TrCmd::bindWidget(searchBtn, "sidebar.tab.search", "Search", "sidebar.tabs");
    auto* ocrBtn   = makeTabBtn("OCR", "scan-text");
    TrCmd::bindWidget(ocrBtn, "sidebar.tab.ocr", "OCR", "sidebar.tabs");
    auto* sigBtn   = makeTabBtn("Signatures", "shield-check");
    TrCmd::bindWidget(sigBtn, "sidebar.tab.signatures", "Signatures", "sidebar.tabs");
    // TR-T1: icon Tools — mở sidebar trái liệt kê nhóm/tool
    auto* toolsBtn = makeTabBtn("Tools", "wrench");
    TrCmd::bindWidget(toolsBtn, "sidebar.tab.tools", "Tools", "sidebar.tabs");
    thumbBtn->setChecked(true);

    m_tabGroup = new QButtonGroup(this);
    m_tabGroup->setExclusive(true);
    m_tabGroup->addButton(thumbBtn, 0);
    m_tabGroup->addButton(booksBtn, 1);
    m_tabGroup->addButton(contBtn,  2);
    m_tabGroup->addButton(propBtn,  3);
    m_tabGroup->addButton(searchBtn, 4);
    m_tabGroup->addButton(ocrBtn,   5);
    m_tabGroup->addButton(sigBtn,   6);
    m_tabGroup->addButton(toolsBtn, 7);

    auto* tabGrid = new QWidget;
    tabGrid->setObjectName("sidebarTabGrid");
    auto* rail = new QVBoxLayout(tabGrid);
    rail->setContentsMargins(4, 6, 4, 6);
    rail->setSpacing(4);
    rail->addWidget(thumbBtn,  0, Qt::AlignHCenter);
    rail->addWidget(booksBtn,  0, Qt::AlignHCenter);
    rail->addWidget(contBtn,   0, Qt::AlignHCenter);
    rail->addWidget(propBtn,   0, Qt::AlignHCenter);
    rail->addWidget(searchBtn, 0, Qt::AlignHCenter);
    rail->addWidget(ocrBtn,    0, Qt::AlignHCenter);
    rail->addWidget(sigBtn,    0, Qt::AlignHCenter);
    rail->addWidget(toolsBtn,  0, Qt::AlignHCenter);
    rail->addStretch(1);
    tabGrid->setFixedWidth(40);

    // Comments panel (idx 2): markup tools on top + list of PDF comments below
    m_commentsPanel = new QWidget;
    // B5 (Z4): m_commentsPanel KHONG con nam trong stack — no la widget bay, doi
    // cha sang dock phai cua MainWindow khi che do Comment bat (spec Adobe DC:
    // danh sach Comments mo o PANEL PHAI). Trang idx 2 cua stack la o trong
    // m_commentsSlot de chi so cac trang khac (3..6) khong bi doi.
    m_commentsPanel->setParent(this);
    m_commentsPanel->hide();
    {
        auto* cpLay = new QVBoxLayout(m_commentsPanel);
        cpLay->setContentsMargins(12, 0, 12, 8);
        cpLay->setSpacing(8);
        {   // DB-01: tieu de nhom (Baloo 2) thay vi de cac o tran vao nhau
            // B5 (SPEC_DC) + my thuat vong 42: khoi nay TRUNG LAP voi thanh Comment
            // (mau · day · mo inline) — an di, thanh Comment la bo dieu khien duy nhat.
            auto* h = new QLabel(QStringLiteral("Markup style"));
            h->setObjectName(QStringLiteral("panelHeading"));
            h->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:14px;").arg(BrandTheme::dispFamily()));
            h->setVisible(false);
            cpLay->addWidget(h);
        }
        auto* toolWrap = new QWidget;
        auto* tgl = new QGridLayout(toolWrap);
        tgl->setContentsMargins(0, 0, 0, 0);
        tgl->setSpacing(2);
        struct ToolDef { const char* label; int id; };
        // Pick = id 0 (ViewTool::Pan): chon/keo markup co san, dat dau luoi vi
        // la trang thai mac dinh (SPEC_FIX_PICK_TOOL). Chon chu chi con o nut
        // Select tren toolbar (id 10) — KHONG dua id 10 vao luoi nay nua.
        const ToolDef tools[] = {
            {"Pick", 0}, {"Line", 2}, {"Arrow", 3}, {"Rect", 4},
            // 🔴 0903 owner chot: BO nut "Note" (id 1) khoi bang cong cu.
            // Ly do: Note cua app KHONG phai annotation that — no chen VAT THE vao
            // noi dung trang (`TRNote`) roi dat annot thanh HIDDEN, nen dinh chat vao
            // bo dung trang va la goc cua loat loi 02-03/09. Text da duoc viet lai
            // thanh FreeText THAT nen thay duoc vai tro ghi chu.
            // ⚠️ CHI bo NUT TAO. Duong DOC/HIEN Note cu trong file khach GIU NGUYEN —
            //    khong duoc lam hong tai lieu da luu.
            {"Ellipse", 5}, {"Cloud", 6}, {"Text", 7},
            {"Freehand", 8}, {"Highlight", 9}
        };
        int r = 0, c = 0;
        for (const auto& td : tools) {
            auto* b = new QPushButton(QString::fromUtf8(td.label));
            // Ten de bo do giao dien tim duoc bang findChildren (chi doc, khong
            // co quy tac QSS nao dung ten nay nen khong doi ve ngoai).
            b->setObjectName(QStringLiteral("markupTool"));
            b->setFixedHeight(24);
            const int id = td.id;
            if (id == 0)
                b->setToolTip(QStringLiteral("Select and move existing markup"));
            m_toolButtons.insert(id, b);
            switch (id) {
                case 0: TrCmd::bindWidget(b, "markup.pick", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 2: TrCmd::bindWidget(b, "markup.line", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 3: TrCmd::bindWidget(b, "markup.arrow", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 4: TrCmd::bindWidget(b, "markup.rect", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 5: TrCmd::bindWidget(b, "markup.ellipse", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 6: TrCmd::bindWidget(b, "markup.cloud", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 7: TrCmd::bindWidget(b, "markup.text", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 8: TrCmd::bindWidget(b, "markup.freehand", QString::fromUtf8(td.label), "sidebar.markup"); break;
                case 9: TrCmd::bindWidget(b, "markup.highlight", QString::fromUtf8(td.label), "sidebar.markup"); break;
                default: break;
            }
            connect(b, &QPushButton::clicked, this, [this, id]{ setActiveToolButton(id); updateSizeComboForTool(id); emit annotToolSelected(id); });
            tgl->addWidget(b, r, c);
            if (++c == 2) { c = 0; ++r; }
        }
        setActiveToolButton(0);
        cpLay->addWidget(toolWrap);
        toolWrap->setVisible(false);   // UI-03: luoi markup da chuyen sang thanh Comment tren cua so chinh
        // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): mot nut Insert kich hoat
        // hộp chon anh (PNG trong suot duoc uu tien). Khong phai ViewTool.
        auto* insertBtn = new QPushButton(QStringLiteral("📷 Image"));   // 0903: vao luoi, nhan ngan cho vua nua o
        insertBtn->setObjectName(QStringLiteral("insertImageTool"));
        insertBtn->setFixedHeight(24);
        QString insertTip;
        if (m_dark) insertTip = darkHC().fg; else insertTip = lightHC().fg;
        insertBtn->setStyleSheet(
            QStringLiteral("color:%1;background:%2;border:1px solid %3;border-radius:4px;")
                .arg(insertTip)
                .arg(m_dark ? darkHC().bgAlt : lightHC().bgAlt)
                .arg(m_dark ? darkHC().border : lightHC().border));
        connect(insertBtn, &QPushButton::clicked, this, [this]{ emit insertImageRequested(); });
        TrCmd::bindWidget(insertBtn, "markup.image", "Image", "sidebar.markup");
        // 🔴 0903 owner chot: dua Insert Image VAO LUOI lam o thu 10, dap cho
        // trong cua Note vua bo => 9 + 1 = 10 nut = dung 5 hang x 2 cot, het o le.
        tgl->addWidget(insertBtn, r, c);
        auto* propWrap = new QWidget;
        auto* pgl = new QGridLayout(propWrap);
        pgl->setContentsMargins(0, 0, 0, 0);
        pgl->setHorizontalSpacing(8);
        pgl->setVerticalSpacing(8);
        m_sizeCombo = new QComboBox;
        m_sizeCombo->addItems({ "1 px", "2 px", "3 px", "4 px", "5 px", "6 px",
                                "8 px", "10 px", "12 px", "16 px", "20 px", "24 px" });
        m_sizeCombo->setCurrentIndex(1);
        m_colorBtn = new QPushButton;
        updateColorBtnStyle();
        auto* fillChk = new QCheckBox("Fill");
        m_fillOpacityCombo = new QComboBox;   // vong 42: member de thanh Comment inline doi nguoc cung gia tri
        QComboBox* fillOpacityCombo = m_fillOpacityCombo;
        fillOpacityCombo->addItems({"25%","50%","75%","100%"});
        fillOpacityCombo->setCurrentIndex(1);
        m_sizeCombo->setToolTip(QStringLiteral("Line width / text size"));
        m_colorBtn->setToolTip(QStringLiteral("Markup color"));
        fillChk->setToolTip(QStringLiteral("Fill closed shapes"));
        fillOpacityCombo->setToolTip(QStringLiteral("Fill opacity"));
        pgl->addWidget(m_sizeCombo, 0, 0);
        pgl->addWidget(m_colorBtn, 0, 1);
        pgl->addWidget(fillChk,    1, 0);
        pgl->addWidget(fillOpacityCombo, 1, 1);
        pgl->setColumnStretch(0, 1);
        propWrap->setVisible(false);   // B5/my thuat 42: trung lap voi thanh Comment — an
        cpLay->addWidget(propWrap);
        auto emitStyle = [this]{ emit annotStyleChanged(m_annColor, m_annWidth, m_annFill, m_annFillOpacity, m_annFontSize); };
        // 🔴 0903: HAI NGUON CHAN LY cho co chu. ThumbnailPanel::m_annFontSize mac dinh 24
        // (dung o combo owner nhin thay), con AnnotStyle::fontSize ben MainWindow mac dinh 11.
        // annotStyleChanged CHI phat khi owner DOI combo — khong doi thi MainWindow giu 11
        // => thanh cong cu ghi 24 ma chu thich tao ra dung 11 (o zoom 53% = 5,8 px, nhoe thanh vet).
        // Phat MOT LAN ngay sau khi dung xong widget de hai ben khop tu dau.
        QMetaObject::invokeMethod(this, emitStyle, Qt::QueuedConnection);
        connect(m_sizeCombo, &QComboBox::currentIndexChanged, this, [this, emitStyle](int i){
            if (i < 0) return;
            if (m_sizeIsFont) {
                const int pts[] = { 8, 12, 16, 24, 32, 48, 64, 96, 144, 200 };
                m_annFontSize = pts[qBound(0, i, 9)];
            } else {
                const double w[] = { 1,2,3,4,5,6,8,10,12,16,20,24 };
                m_annWidth = w[qBound(0, i, 11)];
            }
            emitStyle();
        });
        connect(m_colorBtn, &QPushButton::clicked, this, [this, emitStyle]{
            QColor c = QColorDialog::getColor(m_annColor, this, "Markup color");
            if (c.isValid()) {
                m_annColor = c;
                updateColorBtnStyle();
                emitStyle();
            }
        });
        connect(fillChk, &QCheckBox::toggled, this, [this, emitStyle](bool on){
            m_annFill = on;
            emitStyle();
        });
        {
            const int vals[] = {25, 50, 75, 100};
            connect(fillOpacityCombo, &QComboBox::currentIndexChanged, this, [this, vals, emitStyle](int i){
                m_annFillOpacity = vals[qBound(0, i, 3)];
                emitStyle();
            });
        }
        auto* sep = new QFrame;
        sep->setFrameShape(QFrame::HLine);
        sep->setFrameShadow(QFrame::Plain);
        sep->setObjectName("sidebarSep");
        sep->setStyleSheet(
            QStringLiteral("color:%1;").arg(m_dark ? darkHC().border : lightHC().border));
        m_commentsSep = sep;
        sep->setVisible(false);   // db opus: vach tren tieu de thua (cac panel khac khong co) — tieu de cung vi tri voi Page Thumbnails/Bookmarks
        cpLay->addWidget(sep);
        m_commentsHeading = new QLabel(QStringLiteral("Comments"));
        m_commentsHeading->setObjectName(QStringLiteral("panelHeading"));
        m_commentsHeading->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px;").arg(BrandTheme::dispFamily()));
        m_commentsHeading->setContentsMargins(0, 8, 0, 6);   // cung nhip voi wrapTitled (QSS padding day chu lech +4 px)
        cpLay->addWidget(m_commentsHeading);
        m_commentsHint = new QLabel(QStringLiteral("0 items"));
        m_commentsHint->setWordWrap(true);
        QFont hintFont = m_commentsHint->font();
        hintFont.setPixelSize(13);   // my thuat 49: chu phu >= 13px (truoc ~12px)
        m_commentsHint->setFont(hintFont);
        m_commentsHint->setStyleSheet(
            QStringLiteral("color:%1;").arg(m_dark ? darkHC().fg : lightHC().fg));   // my thuat 42: tuong phan >= 4.5:1
        m_commentsHint->setWordWrap(false);   // my thuat 42: khong xuong dong xau
        cpLay->addWidget(m_commentsHint);
        m_commentsList = new QListWidget;
        m_commentsList->setObjectName(QStringLiteral("commentsList"));
        connect(m_commentsList, &QListWidget::itemClicked, this, [this](QListWidgetItem* it){
            if (it) emit commentActivated(it->data(Qt::UserRole).toInt(), it->data(Qt::UserRole + 1).toInt());
        });
        m_commentsList->viewport()->installEventFilter(this);
        // CEO 14/12: phim Delete (khi hang dang chon) va menu chuot phai Delete tren hang comment.
        m_commentsList->installEventFilter(this);
        m_commentsList->viewport()->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(m_commentsList->viewport(), &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
            showCommentRowMenu(pos);
        });
        connect(m_commentsList->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { realizeComments(); updateCommentsFade(m_commentsList); });
        connect(m_commentsList->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] { updateCommentsFade(m_commentsList); });
        cpLay->addWidget(m_commentsList, 1000);
        cpLay->addStretch(1);   // dot 23: danh sach om sat noi dung thi khoang du don xuong day, khong day khung ra giua
        // LOI_CHU_2510-1: tep chua co comment ⇒ man trong CO HUONG DAN — list co
        // san nhang "No comments yet…" (setComments), duong khong comment khong
        // con la trang tinh khi bam rail Comments.
    }

    m_stack = new QStackedWidget;
    m_stack->setFrameShape(QFrame::NoFrame);
    {   // DB-01: danh sach thumbnail + the thong tin tai lieu (kho giay, so trang, dung luong)
        auto* wrap = new QWidget;
        auto* wl = new QVBoxLayout(wrap);
        wl->setContentsMargins(0, 0, 0, 0);
        wl->setSpacing(0);
        {   // B6 (SPEC_DC): tieu de "Page Thumbnails" + phong/thu anh trang + nut ⋯
            auto* header = new QWidget;
            auto* hl = new QHBoxLayout(header);
            hl->setContentsMargins(12, 8, 4, 6);   // cung nhip voi wrapTitled: 12 / 8 / 6
            hl->setSpacing(0);
            auto* title = new QLabel(QStringLiteral("Page Thumbnails"));
            title->setObjectName(QStringLiteral("panelHeading"));
            title->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px;")
                                     .arg(BrandTheme::dispFamily()));
            hl->addWidget(title);
            hl->addStretch(1);
            m_thumbZoomOutBtn = new QToolButton;
            QToolButton* zoomOutBtn = m_thumbZoomOutBtn;
            zoomOutBtn->setFixedSize(22, 22);
            zoomOutBtn->setIconSize(QSize(18, 18));
            zoomOutBtn->setObjectName(QStringLiteral("thumbZoomOut"));
            zoomOutBtn->setIcon(BrandTheme::icon(QStringLiteral("zoom-out")));
            zoomOutBtn->setAutoRaise(true);
            zoomOutBtn->setToolTip(QStringLiteral("Smaller page thumbnails"));
            hl->addWidget(zoomOutBtn);
            m_thumbZoomInBtn = new QToolButton;
            QToolButton* zoomInBtn = m_thumbZoomInBtn;
            zoomInBtn->setFixedSize(22, 22);
            zoomInBtn->setIconSize(QSize(18, 18));
            zoomInBtn->setObjectName(QStringLiteral("thumbZoomIn"));
            zoomInBtn->setIcon(BrandTheme::icon(QStringLiteral("zoom-in")));
            zoomInBtn->setAutoRaise(true);
            zoomInBtn->setToolTip(QStringLiteral("Larger page thumbnails"));
            hl->addWidget(zoomInBtn);
            auto* moreBtn = new QToolButton;
            moreBtn->setFixedSize(22, 22);
            moreBtn->setIconSize(QSize(18, 18));
            moreBtn->setObjectName(QStringLiteral("thumbMore"));
            moreBtn->setIcon(BrandTheme::icon(QStringLiteral("ellipsis")));   // Lucide, cung bo voi zoom — het glyph ⋯ ve 3 cham mau
            moreBtn->setAutoRaise(true);
            moreBtn->setToolTip(QStringLiteral("Page options — Insert / Delete / Extract / Send to Tab"));
            hl->addWidget(moreBtn);
            connect(zoomOutBtn, &QToolButton::clicked, this, [this] { applyThumbScale(m_thumbScale - 0.25); });
            connect(zoomInBtn,  &QToolButton::clicked, this, [this] { applyThumbScale(m_thumbScale + 0.25); });
            connect(moreBtn, &QToolButton::clicked, this, [this] { emit pageMenuRequested(); });
            wl->addWidget(header);
        }
        wl->addWidget(m_list, 1);
        // B2 (SPEC_PDF_UI_ADOBE_BOSUNG_DC): bo the "Document" goc trai duoi — thong tin
        // Size/Pages/File/Modified chuyen vao File ▸ Properties… (Ctrl+D). Chi con
        // danh sach thumbnail + cho trong co cau truc khi it trang.
        wl->addStretch(0);
        m_stack->addWidget(wrap);           // idx 0 — Thumbnails
    }
    // B6 (SPEC_DC): moi panel co tieu de rieng ("nếu có thao tác" thì thêm ⋯ —
    // hiện chỉ Page Thumbnails có menu thao tác trang).
    auto wrapTitled = [this](QWidget* inner, const QString& title) {
        auto* w = new QWidget;
        auto* vl = new QVBoxLayout(w);
        vl->setContentsMargins(0, 0, 0, 0);
        vl->setSpacing(0);
        auto* head = new QLabel(title, w);
        head->setObjectName(QStringLiteral("panelHeading"));
        head->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px; padding:8px 12px 6px 12px;")
                                .arg(BrandTheme::dispFamily()));
        head->setIndent(0);   // QSS padding lam QLabel tu cong them ~4px le trai -> lech so voi Page Thumbnails / Comments
        vl->addWidget(head);
        auto* body = new QVBoxLayout;
        body->setContentsMargins(4, 0, 4, 4);   // noi dung (Bookmarks/Properties/Search) khong dinh mep panel; tieu de giu nguyen
        body->addWidget(inner, 1);
        if (inner == m_propertiesTree) body->addStretch(1);   // khung Properties co max-height = so dong; phan du de trong o duoi, khong de cha can giua
        vl->addLayout(body, 1);
        return w;
    };
    m_stack->addWidget(wrapTitled(m_outline, QStringLiteral("Bookmarks")));        // idx 1
    m_commentsSlot = new QWidget;   // B5: o trong — panel Comments that o dock phai khi bat
    // LOI_CHU_2510-1: o idx 2 CO the hai m_commentsPanel (bam rail Comments khi
    // chua bat Comment Toolbar). Dock phai (che do Comment) van reparent panel
    // ra khoi o nay nhu cu — chi so stack 0..6 khong doi.
    m_commentsSlotLay = new QVBoxLayout(m_commentsSlot);
    m_commentsSlotLay->setContentsMargins(0, 0, 0, 0);
    m_commentsSlotLay->setSpacing(0);
    m_stack->addWidget(m_commentsSlot);   // idx 2 — Comments (co tieu de rieng)
    m_stack->addWidget(wrapTitled(m_propertiesTree, QStringLiteral("Properties"))); // idx 3
    m_stack->addWidget(wrapTitled(m_searchPanel, QStringLiteral("Search")));        // idx 4
    m_stack->addWidget(m_ocrPanel);       // idx 5 — OCR (co tieu de rieng)
    m_stack->addWidget(wrapTitled(m_sigPanel, QStringLiteral("Signatures")));       // idx 6
    m_stack->addWidget(m_toolsSidebar);   // idx 7 — TR-T1: Tools (nhóm + tool, ô tìm)

    // B5 (Z4): khi danh sach Comments dang o DOCK PHAI (che do Comment), bam rail
    // "Comments" KHONG duoc chuyen sang trang stack rong — giu nguyen trang hien tai
    // (dock van la noi hien danh sach).
    // LOI_CHU_2510-1: khi CHUA bat Comment Toolbar, bam rail Comments phai MO panel
    // Comments (danh sach comment cua tep; khong co thi man trong co huong dan);
    // bam lan nua thi DONG (ve Thumbnails) — giong cac icon khac tren rail.
    connect(m_tabGroup, &QButtonGroup::idClicked, this, [this](int id) {
        if (id == 2) {
            // C1b: khi Comment Toolbar dang bat, rail Comments dong/mo DOCK PHAI.
            if (m_commentsDockMode || m_commentsExternal) {
                emit commentsDockToggleRequested();
                return;
            }
            if (m_stack->currentIndex() == 2)
                ensureCommentsHome();      // bam lan 2: dong panel Comments
            else
                showCommentsInSlot(true);  // mo panel Comments o panel trai
            return;
        }
        m_stack->setCurrentIndex(id);
    });
    connect(m_tabGroup, &QButtonGroup::idClicked, this, [this](int id) {
        if (id == 3 && m_propertiesTree->topLevelItemCount() == 0
                && m_doc && m_doc->isOpen())
            buildProperties();
        // ponytail: lazy comment loading — load only when user opens the tab
        if (id == 2)
            emit requestComments();
        if (id == 4)
            m_searchPanel->focusInput();
        if (id == 5)
            m_ocrPanel->refresh();
        if (id == 6)
            loadSignatures();
    });
    // Relay search signals from SearchPanel out through ThumbnailPanel
    connect(m_searchPanel, &SearchPanel::searchRequested,
            this, &ThumbnailPanel::searchRequested);
    connect(m_searchPanel, &SearchPanel::resultSelected,
            this, &ThumbnailPanel::searchResultSelected);
    connect(m_searchPanel, &SearchPanel::searchCleared,
            this, &ThumbnailPanel::searchCleared);

    connect(m_sigPanel, &SignaturePanel::verifyRequested, this, &ThumbnailPanel::loadSignatures);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(tabGrid, 0);
    layout->addWidget(m_stack, 1);

    // Icon rail: ap dung icon theo che daang (light/dark/HC) ngay sau khi xong.
    refreshRailIcons();

    // TR-TH1 — Pages drag-reorder. PageThumbListWidget emits ONE complete
    // permutation AFTER it has finished moving the items; no rowsMoved signal
    // (unreliable in Qt6 InternalMove) and no deferred QTimer read of a model
    // that may still be settling.
    connect(m_list, &PageThumbListWidget::pagesReordered,
            this, [this](QList<int> newOrder) {
        if (!PageOrderUtil::isPermutation(newOrder, m_list->count())) {
            qWarning() << "[TR-TH1] rejected invalid page order from Pages list";
            return;
        }
        emit pagesReordered(newOrder);
    });

    // Wire drag-reorder: bookmarks (top-level only).
    // Qt6 QTreeWidget with InternalMove does NOT reliably emit rowsMoved —
    // use the onDropped callback in BookmarkTreeWidget instead.
    static_cast<BookmarkTreeWidget*>(m_outline)->onDropped = [this]() {
        QList<int> newOrder;
        for (int i = 0; i < m_outline->topLevelItemCount(); ++i)
            newOrder.append(m_outline->topLevelItem(i)->data(0, Qt::UserRole + 1).toInt());
        emit bookmarksReordered(newOrder);
    };

    // Wire drag-reorder: content tab (same page-reorder as thumbnails).
    static_cast<BookmarkTreeWidget*>(m_contentTree)->onDropped = [this]() {
        QList<int> newOrder;
        for (int i = 0; i < m_contentTree->topLevelItemCount(); ++i)
            newOrder.append(m_contentTree->topLevelItem(i)->data(0, Qt::UserRole).toInt());
        emit pagesReordered(newOrder);
    };
    updateSizeComboForTool(0);
}

ThumbnailPanel::~ThumbnailPanel() {
    // Do not join here: a worker may be waiting for the shared PDFium lock.
    // Its document Task and captured counter survive this panel until it stops.
    m_contentGen->fetchAndAddOrdered(1);
    m_bookmarkGen->fetchAndAddOrdered(1);
    m_propsGen->fetchAndAddOrdered(1);
    m_sigGen->fetchAndAddOrdered(1);
}

// ── resizeEvent ───────────────────────────────────────────────────────────────
void ThumbnailPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    QTimer::singleShot(0, this, [this]() { requestVisibleThumbnails(); });
}

// ── requestVisibleThumbnails ───────────────────────────────────────────────────
// 🔴 0928 LƯỢT 15b — VÙNG ĐANG XEM PHẢI LÀ "HÀNG THẬT SỰ CÓ MẶT TRONG KHUNG".
// Lượt 15 đo bằng `m_list->itemAt(QPoint(0, 1))` và nó LUÔN trả nullptr:
// `QListView::indexAt` mở đầu bằng
//     if (flow == LeftToRight && p.x() <= header->width()) return model->index(0,0,header);
// Tức là x=0 được coi là điểm bấm lên ô HEADER (rè dọc trái), nó trả về index
// thuộc model của header — khác model của list ⇒ `QListWidget::itemFromIndex`
// trả nullptr ⇒ `topRow = 0` MÃI MÃI. Log CEO đo đúng thế: 61 lần `vung=0-3`
// trong khi khung đang hiện 181–185. Hệ quả: xếp hàng theo cự ly tới vùng 0–3
// rơi thành tuần tự 0,1,2,… nên trang 181 phải chờ 180 lượt (~27 s).
// Nay duyệt `visualItemRect` của từng hàng và lấy đúng dải giao với
// `viewport()->rect()` — không đoán bằng công thức chia lưới, không đụng header.
// T15.2 (DE 18/12): m_iconCache co chan. Tren nguong thi bo cac trang xa trang dang xem nhat
// (lan xem lai se ve lai, khong mat du lieu).
void ThumbnailPanel::invalidatePage(int pageIndex) {
    if (!m_list || pageIndex < 0 || pageIndex >= m_list->count()) return;
    m_iconCache.remove(pageIndex);
    m_draftThumbs.remove(pageIndex);
    m_pendingThumbs.remove(pageIndex);
    m_list->item(pageIndex)->setIcon(QIcon());
    if (m_thumbPool && m_thumbPool->isOpen())
        m_thumbPool->requestThumbnail(pageIndex, 0);
}

void ThumbnailPanel::setTileThumb(int pageIndex, const QImage& img) {
    if (!m_list || pageIndex < 0 || pageIndex >= m_list->count() || img.isNull()) return;
    QListWidgetItem* item = m_list->item(pageIndex);
    if (!item) return;
    const QIcon icon(QPixmap::fromImage(img));
    item->setIcon(icon);
    fitThumbItem(item, img.size(), m_thumbScale, m_thumbImgH);
    m_draftThumbs.remove(pageIndex);
    cacheIcon(pageIndex, icon);
}

void ThumbnailPanel::cacheIcon(int page, const QIcon& icon) {
    constexpr int kIconCacheMax = 256;
    m_iconCache.insert(page, icon);
    if (m_iconCache.size() <= kIconCacheMax) return;
    const int center = m_currentPage >= 0 ? m_currentPage : page;
    while (m_iconCache.size() > kIconCacheMax) {
        std::vector<int> keys;
        keys.reserve(m_iconCache.size());
        for (auto it = m_iconCache.cbegin(); it != m_iconCache.cend(); ++it) keys.push_back(it.key());
        const int worst = tr::edit::farthestFromCenter(keys, center);
        if (worst < 0) break;
        m_iconCache.remove(worst);
    }
}

void ThumbnailPanel::requestVisibleThumbnails() {
    if (!m_list->isVisible()) return;
    int n = m_list->count();
    if (n == 0) return;
    // DE 25/12 22h32: TR_TILEVIEW=1 ⇒ khong dung ThumbnailRenderPool; bao cho MainWindow biet cot dang thay.
    static const bool tileMode = qEnvironmentVariable("TR_TILEVIEW") != QStringLiteral("0");
    if (tileMode) {
        const QRect vp0 = m_list->viewport()->rect();
        QVector<int> wish;
        for (int r = 0; r < n; ++r) {
            if (!m_list->visualItemRect(m_list->item(r)).intersects(vp0)) continue;
            wish.push_back(r);
        }
        // DE 30/12 03h40 (luat 1): chi xin cac thu nho dang thay trong cot; khong ke can ±3 (trang xa khong xep).
        emit tileWishChanged(wish, qRound(kThumbBaseW * m_thumbScale));
        return;
    }

    const QRect vp = m_list->viewport()->rect();
    int first = -1, last = -1;
    for (int r = 0; r < n; ++r) {
        // `QListWidget::visualItemRect` che (hides) bản gốc của QAbstractItemView
        // và nhận con trỏ ITEM, không nhận QModelIndex.
        if (!m_list->visualItemRect(m_list->item(r)).intersects(vp))
            continue;
        if (first < 0) first = r;
        last = r;
    }
    if (first < 0) {
        qDebug() << "[thumbq] DO viewport rong — bo qua lan do nay (chua layout)";
        return;
    }

    // ponytail: không tính lại lưới (số cột × số hàng) — số hàng thật đã có trong
    // `last - first + 1`, còn `ahead` chỉ là biên an toàn quanh vùng đang xem nên
    // lệch vài hàng không làm hỏng thứ tự xếp.
    const int ahead = last - first + 1;

    if (m_thumbPool && !m_thumbPool->isOpen())
        qDebug() << "[perf] thumb requestVisibleThumbnails but pool is NOT open";
    // 🔴 0928 LƯỢT 15 — BÁO VÙNG ĐANG XEM TRƯỚC KHI XẾP. Đây là thứ quyết định
    // thứ tự ra khỏi hàng: không có nó thì hàng chỉ biết "ô nào priority 0"
    // mà không biết "ô nào ĐANG HIỆN", nên 330 việc nền ngang hàng chen vào
    // giữa 5 ô đang xem. Đặt TRƯỚC vòng xếp để yêu cầu của chính lượt cuộn này
    // cũng được xếp theo vùng mới.
    if (m_thumbPool && m_thumbPool->isOpen())
        m_thumbPool->setVisibleBand(first, last,
                                    m_list->verticalScrollBar()->value(),
                                    m_list->verticalScrollBar()->maximum());
    for (int i = 0; i < n; ++i) {
        if (i >= first && i <= last) continue;
        m_list->item(i)->setIcon(QIcon());
        m_draftThumbs.remove(i);
    }
    for (int i = first; i < qMin(first + ahead, n); ++i) {
        auto* item = m_list->item(i);
        if (!item || (!item->icon().isNull() && !m_draftThumbs.contains(i))) continue;   // thumbnail NHAP van can anh that
        // O8: trang đã vẽ trước đó còn trong cache ⇒ khôi phục, không xếp hàng vẽ lại.
        if (item->icon().isNull() && !m_draftThumbs.contains(i)) {
            auto cit = m_iconCache.constFind(i);
            if (cit != m_iconCache.constEnd() && !cit->isNull()) {
                item->setIcon(*cit);
                ++m_dbgCacheRestored;
                const QList<QSize> sizes = cit->availableSizes();
                fitThumbItem(item, sizes.isEmpty() ? QSize() : sizes.first(), m_thumbScale, m_thumbImgH);
                continue;
            }
        }
        int priority = (i <= last) ? 0 : 1;
        if (m_thumbPool && m_thumbPool->isOpen())
            m_thumbPool->requestThumbnail(i, priority);
    }
}

// ── setDocument ───────────────────────────────────────────────────────────────
void ThumbnailPanel::setDocument(PdfDocument* doc, PdfRenderer* renderer,
                                  ThumbnailRenderPool* pool, bool forceRebuild,
                                  const QList<int>& keepMap) {
    // Epoch must always track the current pool, even when we don't rebuild the list.
    // If we skip the epoch update on early-return, thumbnails rendered after a
    // pool-reopen (epoch++) will all be gated out by the stale m_acceptEpoch.
    // DE 27/12 (muc 2): con tro doc/renderer/pool co the TRUNG DIA CHI sau khi tab cu
    // dong va tab moi cap phat lai ⇒ so sanh ca epoch (duy nhat theo moi lan mo pool),
    // neu khong danh sach thumbnail cua tep cu se duoc giu cho tep moi.
    const quint64 prevEpoch = m_acceptEpoch;
    m_acceptEpoch = pool ? pool->epoch() : 0;

    if (!forceRebuild && doc == m_doc && renderer == m_renderer
        && pool == m_thumbPool && (!pool || prevEpoch == m_acceptEpoch)
        && m_list->count() > 0) {
        // O8: tài liệu có thể đã đổi nội dung (mở lại từ bản gốc, không structureChanged).
        // Không được khôi phục ảnh nhỏ cũ cho trang ngoài vùng xem ⇒ xoá cache như trước O8.
        m_iconCache.clear();
        ++m_dbgEarlyReturn;
        return;
    }

    if (!m_pendingThumbs.isEmpty()) {
        qDebug() << "[perf] thumb DROP stale pending n=" << m_pendingThumbs.size()
                 << "(document changed)";
        m_pendingThumbs.clear();
    }
    m_doc = doc;
    // Disconnect the PREVIOUS pool's relay so a background tab's in-flight
    // thumbnails stop reaching this panel (SPEC_THUMB_DISPLAY 31/08: the old
    // per-worker direct connections below were never torn down on tab switch,
    // so every tab kept feeding the visible list -> double delivery + cross-tab
    // pollution + wrong-pageCount DROPPED-EARLY strands).
    if (m_thumbPool) disconnect(m_thumbPoolConn);
    m_renderer  = renderer;
    m_thumbPool = pool;
    if (m_ocrPanel) m_ocrPanel->setDocument(doc);    if (m_thumbPool) {
        m_thumbPoolConn = connect(m_thumbPool, &ThumbnailRenderPool::thumbnailReady,
                                  this, &ThumbnailPanel::onPageReady);
        if (!m_thumbPoolConn)
            qDebug() << "[perf] thumb pool CONNECT FAILED";
        else
            qDebug() << "[perf] thumb pool connected ok isOpen=" << m_thumbPool->isOpen()
                     << "pool=" << (void*)m_thumbPool << "panel=" << (void*)this;
    }
    // ponytail: no per-worker direct connections — the pool relay already forwards
    // every ThumbnailWorker::thumbnailReady. The old "fallback" doubled delivery and
    // leaked across tabs (only the relay was disconnected on switch, not the workers).
    // O8: giữ ảnh nhỏ đang có trước khi danh sách bị dựng lại (chèn trang: không vẽ lại trang cũ).
    // Cache theo chỉ số trang cũ; không có keepMap ⇒ tài liệu khác/dựng mới, bỏ hết.
    QHash<int, QIcon> oldCache;
    oldCache.swap(m_iconCache);
    m_list->clear();
    m_draftThumbs.clear(); m_draftThumbMs.clear();
    m_currentPage = -1;
    updateDocCard();
    m_contentGen->fetchAndAddOrdered(1);
    m_bookmarkGen->fetchAndAddOrdered(1);
    m_propsGen->fetchAndAddOrdered(1);
    m_contentTree->clear();
    m_propertiesTree->clear();

    m_sigGen->fetchAndAddOrdered(1);
    if (m_sigPanel) m_sigPanel->clearSignatures();
    QTimer::singleShot(0, this, [this]{
        if (m_stack && m_stack->currentIndex() == 6 && m_doc && m_doc->isOpen())
            loadSignatures();
    });

    if (!m_doc || !m_renderer) return;

    int n = m_doc->pageCount();

    {   // dot 23: o cao theo trang CAO NHAT cua tai lieu (ban ve ngang => o thap, het chua trang tren/duoi); o van dong deu
        m_thumbImgH = 0;
        for (int i = 0; i < n && n <= 200; ++i) {   // shortcut: tep > 200 trang giu o cao co dinh (pageSize log tung trang), nang cap khi co API kich thuoc hang loat
            const QSizeF ps = m_doc->pageSize(i);
            const int h = ps.width() > 0 ? qRound(qMin<double>(kThumbBaseH, kThumbBaseW * ps.height() / ps.width())) : kThumbBaseH;
            m_thumbImgH = qMax(m_thumbImgH, h);
        }
        if (m_thumbImgH <= 0) m_thumbImgH = kThumbBaseH;
    }
    // TR-TH1: build the model in one shot — every item carries its CURRENT page
    // index in Qt::UserRole and its 1-based VISUAL number as text. After a drop
    // the widget renumbers the text, so clicking a thumbnail always navigates
    // to the page the user sees (no more "page jumping").
    QList<int> pageIds;
    pageIds.reserve(n);
    for (int i = 0; i < n; ++i) pageIds.append(i);
    m_list->setPageIds(pageIds);
    for (int i = 0; i < n; ++i) {
        auto* item = m_list->item(i);
        if (!item) continue;
        if (n <= 200) {
            const QSizeF ps = m_doc->pageSize(i);
            if (ps.width() > 0) item->setData(Qt::UserRole + 5, qRound(qMin<double>(kThumbBaseH, kThumbBaseW * ps.height() / ps.width())));
        }
        fitThumbItem(item, QSize(1, 1), m_thumbScale, m_thumbImgH);   // DB-GD v6: o dong deu ngay tu dau
    }
    flushPendingThumbs();

    // O8: trang cũ còn ảnh nhỏ được gắn lại ngay, không vẽ lại. Trang mới (-1) và
    // trang nháp được để trống như thường và do requestVisibleThumbnails yêu cầu.
    int reused = 0;
    for (int j = 0; j < n && j < keepMap.size(); ++j) {
        const int src = keepMap[j];
        if (src < 0) continue;
        auto it = oldCache.constFind(src);
        if (it == oldCache.constEnd() || it->isNull()) continue;
        auto* item = m_list->item(j);
        if (!item) continue;
        item->setIcon(*it);
        cacheIcon(j, *it);
        const QList<QSize> sizes = it->availableSizes();
        fitThumbItem(item, sizes.isEmpty() ? QSize() : sizes.first(), m_thumbScale, m_thumbImgH);
        ++reused;
    }
    if (!keepMap.isEmpty())
        qDebug().noquote() << "[O8] thumb keep reused=" << reused << "pages=" << n;

    // ThumbnailRenderPool only — never fall back to PdfRenderer.
    // If pool is unavailable, thumbnails stay empty (blank placeholder).
    // Only the visible rows request work; opening/reloading never scans the whole PDF.

    if (m_scrollConn) disconnect(m_scrollConn);
    // 🔴 0928 LƯỢT 15b — DEBOUNCE 50 ms. Một cú cuộn bánh xe 60 nấc bắn ra 60
    // lần `valueChanged`; đo ngay từng lần thì lúc nào cũng kịp lúc nào không,
    // và phép `visualItemRect` có thể chạy khi `doItemsLayout` chưa xong. Gom lại
    // một lần đo sau khi bánh xe đã đứng yên là đủ — vùng đang xem không đổi
    // trong 50 ms đó.
    m_scrollDebounce.setSingleShot(true);
    m_scrollDebounce.setInterval(50);
    m_scrollConn = connect(m_list->verticalScrollBar(), &QScrollBar::valueChanged,
            this, [this]() { m_scrollDebounce.start(); });
    if (!m_scrollDebounceWired) {   // T15.3: chi noi mot lan, khong moi lan doi tab
        m_scrollDebounceWired = true;
        connect(&m_scrollDebounce, &QTimer::timeout, this,
                [this]() { requestVisibleThumbnails(); });
    }

    // Request thumbnails for the current visible region
    QTimer::singleShot(0, this, [this]() { requestVisibleThumbnails(); });

    buildBookmarks();
    // Properties built lazily on tab click; pre-populate now only if already visible
    if (m_stack->currentIndex() == 3)
        buildProperties();
}

// ── setCurrentPage ────────────────────────────────────────────────────────────
void ThumbnailPanel::setCurrentPage(int pageIndex) {
    if (m_currentPage >= 0 && m_currentPage < m_list->count())
        m_list->item(m_currentPage)->setBackground(Qt::transparent);
    m_currentPage = pageIndex;
    if (pageIndex >= 0 && pageIndex < m_list->count()) {
        auto* item = m_list->item(pageIndex);
        item->setBackground(currentPageHighlight());
        m_list->scrollToItem(item, QAbstractItemView::PositionAtCenter);
        QTimer::singleShot(0, this, [this]() { requestVisibleThumbnails(); });
    }
    syncBookmarkToPage(pageIndex);
    if (m_ocrPanel) m_ocrPanel->setCurrentPage(pageIndex);
    m_list->viewport()->update();
}

// Chuyen tab sidebar theo id (dung cho probe --uiprobe va dieu khien tu ma).
void ThumbnailPanel::selectTab(int id) {
    if (m_tabGroup) {
        if (auto* b = m_tabGroup->button(id)) b->setChecked(true);
    }
    // LOI_CHU_2510-1: id 2 (Comments) di qua cung duong hai-panel nhu bam rail.
    if (m_stack && id == 2 && !m_commentsExternal) {
        showCommentsInSlot(true);
        return;
    }
    if (m_stack && !(id == 2 && m_commentsExternal)) m_stack->setCurrentIndex(id);
    if (id == 5 && m_ocrPanel) m_ocrPanel->refresh();
    if (id == 6) loadSignatures();
    emit sidebarTabChanged(id);
}

// ── B5 (Z4): bao cao trang thai danh sach Comments dang o dock phai ──────────
void ThumbnailPanel::setCommentsDockMode(bool on) { m_commentsDockMode = on; }

// C1b: rail sang theo dock Comments (mo = Comments, dong = trang stack hien tai).
void ThumbnailPanel::syncRailCommentsDock(bool open) {
    if (!m_tabGroup || !m_stack) return;
    const QSignalBlocker b(m_tabGroup);
    const int id = open ? 2 : (m_stack->currentIndex() == 2 ? 0 : m_stack->currentIndex());
    if (auto* btn = m_tabGroup->button(id)) btn->setChecked(true);
}

void ThumbnailPanel::setCommentsDetached(bool on) {
    m_commentsExternal = on;
    // Vong 18 (Z4, loi 8): vach ngan phia tren tieu de chi co nghia o PANEL TRAI —
    // dock phai da co vien rieng, vach lap la thanh "vach ngang y≈97" la.
    // LOI_CHU_2510-1: khi panel bay sang dock phai, o idx 2 tro nen trong — neu
    // rail dang dung o trang Comments thi ve Thumbnails de khong hien o rong.
    if (on && m_stack && m_stack->currentIndex() == 2)
        ensureCommentsHome();
}

// ── LOI_CHU_2510-1: hai/bo panel Comments vao o stack idx 2 (panel trai) ─────
void ThumbnailPanel::showCommentsInSlot(bool on) {
    if (!m_stack || !m_commentsSlot || !m_commentsPanel || !m_commentsSlotLay) return;
    if (m_commentsExternal) return;   // dock phai dang la noi hien danh sach
    if (on) {
        if (m_commentsPanel->parentWidget() != m_commentsSlot) {
            m_commentsSlotLay->addWidget(m_commentsPanel);   // reparent vao o idx 2
        }
        m_commentsPanel->show();
        m_stack->setCurrentIndex(2);
        if (m_tabGroup) {
            if (auto* b = m_tabGroup->button(2)) b->setChecked(true);
        }
    } else {
        if (m_stack->currentIndex() == 2)
            ensureCommentsHome();
    }
}

void ThumbnailPanel::ensureCommentsHome() {
    if (m_stack && m_stack->currentIndex() == 2) {
        m_stack->setCurrentIndex(0);
        if (m_tabGroup) {
            const QSignalBlocker b(m_tabGroup);
            if (auto* btn = m_tabGroup->button(0)) btn->setChecked(true);
            if (auto* old = m_tabGroup->button(2)) old->setChecked(false);
        }
    }
}

// ── thumbnailForPage ──────────────────────────────────────────────────────────
qint64 ThumbnailPanel::bytesThumbs(int* count) const {
    qint64 t = 0; int n = 0;
    for (int i = 0; m_list && i < m_list->count(); ++i) {
        const QList<QSize> sz = m_list->item(i)->icon().availableSizes();
        if (sz.isEmpty()) continue;
        t += qint64(sz.first().width()) * sz.first().height() * 4; ++n;
    }
    if (count) *count = n;
    return t;
}

QImage ThumbnailPanel::thumbnailForPage(int pageIndex) const {
    if (!m_list || pageIndex < 0 || pageIndex >= m_list->count())
        return {};
    auto* item = m_list->item(pageIndex);
    if (!item) return {};
    QIcon icon = item->icon();
    if (icon.isNull()) return {};
    QList<QSize> sizes = icon.availableSizes();
    if (sizes.isEmpty()) return {};
    QPixmap pix = icon.pixmap(sizes.first());
    if (pix.isNull()) return {};
    return pix.toImage();
}

// ── clearThumbnails ───────────────────────────────────────────────────────────
void ThumbnailPanel::clearThumbnails() {
    m_doc = nullptr;
    if (m_scrollConn) disconnect(m_scrollConn);
    m_renderer = nullptr;
    // 🔴 0928 LƯỢT 22 (reviewer mục 5): panel còn giữ con trỏ POOL của tab đang
    // đóng — pool chết ở closeJob nền, trong lúc scrollEvent gọi m_thumbPool->
    // isOpen()/requestThumbnail (568-584) là đọc vùng đã free. Ngắt relay + null.
    if (m_thumbPool) { disconnect(m_thumbPoolConn); m_thumbPool = nullptr; }
    m_list->clear();
    m_iconCache.clear();
    m_pendingThumbs.clear();
    m_draftThumbs.clear(); m_draftThumbMs.clear();
    m_outline->clear();
    m_contentGen->fetchAndAddOrdered(1);
    m_bookmarkGen->fetchAndAddOrdered(1);
    m_propsGen->fetchAndAddOrdered(1);
    m_sigGen->fetchAndAddOrdered(1);
    m_contentTree->clear();
    m_propertiesTree->clear();
    m_currentPage = -1;
    m_annotMgr   = nullptr;
    m_annotPages = 0;
    setCommentsLoading(false);
    setComments({});
    // Panel OCR phai ve trang thai "khong co tai lieu" ngay (SPEC_OCRPANEL_POLISH).
    if (m_ocrPanel) m_ocrPanel->setDocument(nullptr);
}

// ── Search helpers (kept as no-ops; panel hidden) ─────────────────────────────
void ThumbnailPanel::addSearchResult(const SearchResult& result) {
    m_searchPanel->addResult(result);
}
void ThumbnailPanel::clearSearchResults() { m_searchPanel->clearResults(); }
void ThumbnailPanel::resetSearch() { m_searchPanel->reset(); }
void ThumbnailPanel::setSearchResults(const QString& query, const QList<SearchResult>& results) {
    m_searchPanel->reset();
    m_searchPanel->setQuery(query);
    for (const SearchResult& r : results)
        m_searchPanel->addResult(r);
}
void ThumbnailPanel::setSearchProgress(int pagesScanned, int totalPages) {
    m_searchPanel->setSearchProgress(pagesScanned, totalPages);
}
void ThumbnailPanel::activateSearch() {
    if (m_tabGroup->button(4)) {
        m_tabGroup->button(4)->setChecked(true);
        m_stack->setCurrentIndex(4);
    }
    m_searchPanel->focusInput();
}

// ── setActiveToolButton ────────────────────────────────────────────────────────
void ThumbnailPanel::setActiveToolButton(int id) {
    m_activeTool = id;
    applyToolButtonStyles();
}

// ── activateToolFromGrid ───────────────────────────────────────────────────────
void ThumbnailPanel::activateToolFromGrid(int id) {
    setActiveToolButton(id);
    updateSizeComboForTool(id);
    emit annotToolSelected(id);
}

// ── applyToolButtonStyles ──────────────────────────────────────────────────────
void ThumbnailPanel::applyToolButtonStyles() {
    const ThemeTokens& t = m_dark ? darkHC() : lightHC();
    for (auto it = m_toolButtons.constBegin(); it != m_toolButtons.constEnd(); ++it) {
        if (it.key() == m_activeTool)
            it.value()->setStyleSheet(
                QStringLiteral("background:%1; color:%2; border:1px solid %3; font-weight:bold;")
                    .arg(t.selBg, t.selFg, t.focus));
        else
            it.value()->setStyleSheet("");
    }
}

// ── updateColorBtnStyle ────────────────────────────────────────────────────────
void ThumbnailPanel::updateColorBtnStyle() {
    if (!m_colorBtn) return;
    // Nen = mau markup nguoi dung chon (du lieu), chu = tu tinh theo do choi
    // cua nen de luon tuong phan.
    m_colorBtn->setStyleSheet(
        QStringLiteral("QPushButton { background:%1; color:%2; border:2px solid %3; border-radius:12px; min-height:24px; }"
                       "QPushButton:hover { border:2px solid %4; }")
            .arg(m_annColor.name(), textColorOn(m_annColor),
                 m_dark ? darkHC().border : lightHC().border,
                 m_dark ? darkHC().focus : lightHC().focus));
}

// ── updateSizeComboForTool ─────────────────────────────────────────────────────
void ThumbnailPanel::updateSizeComboForTool(int toolId) {
    const bool wantFont = (toolId == 7);
    if (wantFont == m_sizeIsFont && m_sizeCombo->count() > 0) return;
    m_sizeIsFont = wantFont;
    QSignalBlocker block(m_sizeCombo);
    m_sizeCombo->clear();
    if (wantFont) {
        const int pts[] = { 8, 12, 16, 24, 32, 48, 64, 96, 144, 200 };
        int sel = 3;
        for (int i = 0; i < 10; ++i) {
            m_sizeCombo->addItem(QString("%1 pt").arg(pts[i]));
            if (qFuzzyCompare(m_annFontSize, double(pts[i]))) sel = i;
        }
        m_sizeCombo->setCurrentIndex(sel);
        m_annFontSize = pts[sel];
    } else {
        const int px[] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24 };
        int sel = 1;
        for (int i = 0; i < 12; ++i) {
            m_sizeCombo->addItem(QString("%1 px").arg(px[i]));
            if (qFuzzyCompare(m_annWidth, double(px[i]))) sel = i;
        }
        m_sizeCombo->setCurrentIndex(sel);
        m_annWidth = px[sel];
    }
}

// B6 (SPEC_DC): dat co thumbnail (0.75 / 1.0 / 1.25) — doi icon size + kich thuoc o
// cua tat ca item (anh goc giu nguyen, chi hien thi phong/thu).
void ThumbnailPanel::applyThumbScale(double scale) {
    const double ns = qBound(0.75, scale, 1.12);   // DB-GD v10: tran 1.12 (co goc 124 px ⇒ o 156 px vua cot panel, khong cat canh phai)
    if (qAbs(ns - m_thumbScale) < 0.01) return;
    m_thumbScale = ns;
    m_list->setIconSize({int(kThumbBaseW * m_thumbScale), int(kThumbBaseH * m_thumbScale)});
    for (int i = 0; i < m_list->count(); ++i) {
        auto* it = m_list->item(i);
        const QSize base = it->icon().actualSize(QSize(kThumbBaseW, kThumbBaseH));
        fitThumbItem(it, base, m_thumbScale, m_thumbImgH);
    }
}

// ── setDarkMode ───────────────────────────────────────────────────────────────
// B2 (SPEC_PDF_UI_ADOBE_BOSUNG_DC): the "Document" da bo — thong tin chuyen vao
// File ▸ Properties… (Ctrl+D). Ham nay chi giu lai logic chieu cao danh sach khi it trang.
void ThumbnailPanel::updateDocCard() {
    if (!m_doc || !m_doc->isOpen() || m_doc->pageCount() <= 0) return;
    const int n = m_doc->pageCount();
    if (auto* wl = qobject_cast<QVBoxLayout*>(m_list->parentWidget() ? m_list->parentWidget()->layout() : nullptr)) {
        const bool few = n <= 3;
        int h = 0;
        for (int i = 0; i < m_list->count(); ++i) h += m_list->item(i)->sizeHint().height() + m_list->spacing();
        h += 16 + m_list->spacing() + 4;   // frameWidth() bi QSS lam sai so -> dung hang so (+ le tren cua IconMode; DB-GD v6: o cao 190 bi cat day)
        // B6: wrap = [0] header "Page Thumbnails" · [1] danh sach · [2] cho trong
        if (few && h > 40) {
            m_list->setMinimumHeight(h);   // QAbstractScrollArea::sizeHint = 192 px: voi stretch 0 ep list thap hon noi dung => cat day khung chon
            m_list->setMaximumHeight(h);
            wl->setStretch(0, 0);
            wl->setStretch(1, 0);
            wl->setStretch(2, 1);
        } else {
            m_list->setMaximumHeight(QWIDGETSIZE_MAX);
            m_list->setMinimumHeight(0);
            wl->setStretch(0, 0);
            wl->setStretch(1, 1);
            wl->setStretch(2, 0);
        }
        if (few && !m_docCardRetry) {   // thumbnail chua co kich thuoc luc moi nap -> tinh lai
            m_docCardRetry = true;
            QTimer::singleShot(500, this, [this] { updateDocCard(); m_docCardRetry = false; });
        }
    }
}

void ThumbnailPanel::setDarkMode(bool dark) {
    if (m_toolsSidebar) QTimer::singleShot(0, m_toolsSidebar, [this] { m_toolsSidebar->restyle(); });
    QTimer::singleShot(0, this, [this] { updateCommentsFade(m_commentsList); });   // mau mo dan theo token moi
    if (m_commentsList && m_commentsList->count() == 1 && m_commentsList->item(0)->data(Qt::UserRole + 2).toBool())
        QTimer::singleShot(0, this, [this] { setComments({}); });   // icon cua man trong ve theo mau theme moi
    // B6: icon phong/thu tren header render lai theo theme moi
    if (m_thumbZoomOutBtn) m_thumbZoomOutBtn->setIcon(BrandTheme::icon(QStringLiteral("zoom-out")));
    if (m_thumbZoomInBtn)  m_thumbZoomInBtn->setIcon(BrandTheme::icon(QStringLiteral("zoom-in")));
    if (auto* mb = findChild<QToolButton*>(QStringLiteral("thumbMore")))
        mb->setIcon(BrandTheme::icon(QStringLiteral("ellipsis")));
    m_dark = dark;
    updateDocCard();
    if (m_emptyHint)
        m_emptyHint->setStyleSheet(QStringLiteral("background:transparent; color:%1; font-size:13px;")
                                       .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    if (m_commentsHint)
        m_commentsHint->setStyleSheet(
            QStringLiteral("color:%1;").arg(dark ? darkHC().fgDim : lightHC().fgDim));
    if (m_commentsSep)
        m_commentsSep->setStyleSheet(
            QStringLiteral("color:%1;").arg(dark ? darkHC().border : lightHC().border));
    applyToolButtonStyles();
    if (m_ocrPanel) m_ocrPanel->setDarkMode(dark);
    if (m_currentPage >= 0 && m_currentPage < m_list->count())
        m_list->item(m_currentPage)->setBackground(currentPageHighlight());
    // 0927 LUOT 5 vong 2: icon + vien cua nut "mo o sua lon" ve theo mau CUNG
    // luc DUNG giu chuot. setComments() chay mot lan khi nap danh sach, nen
    // doi theme sau do se de lai icon mau cu — phai ve lai tai day.
    if (m_commentsList) {
        for (int i = 0; i < m_commentsList->count(); ++i) {
            QWidget* row = m_commentsList->itemWidget(m_commentsList->item(i));
            if (!row) continue;
            for (auto* le : row->findChildren<QLineEdit*>())
                if (le->property("trReadOnly").toBool() && !le->actions().isEmpty())
                    le->actions().first()->setIcon(BrandTheme::iconColored(QStringLiteral("lock"), BrandTheme::toColor(BrandTheme::tokens().fgDim)));
            if (auto* sp = row->findChild<QFrame*>(QStringLiteral("cmtSep")))
                sp->setStyleSheet(QStringLiteral("background:%1; border:none;").arg(BrandTheme::qssColor(BrandTheme::tokens().border)));
            for (auto* b : row->findChildren<QPushButton*>()) {
                if (!b->property("trExpand").toBool()) continue;
                b->setIcon(BrandTheme::icon(QStringLiteral("maximize-2")));
                b->setStyleSheet(
                    QStringLiteral(
                        "QPushButton { background:transparent; border:none; border-radius:8px; color:transparent; padding:0 0 0 10px; }"
                        "QPushButton:hover { background:%1; }")
                    .arg(dark ? darkHC().border : lightHC().border));
            }
        }
    }
    refreshRailIcons();
}

// ── refreshRailIcons ───────────────────────────────────────────────────────────
void ThumbnailPanel::refreshRailIcons() {
    for (QAbstractButton* b : m_tabGroup->buttons()) {
        QString name = b->property("railIcon").toString();
        if (!name.isEmpty())
            b->setIcon(railIconFor(name));
    }
}

// ── currentPageHighlight ───────────────────────────────────────────────────────
QColor ThumbnailPanel::currentPageHighlight() const {
    QColor c(m_dark ? darkHC().accent : lightHC().accent);
    c.setAlpha(m_dark ? 56 : 34);   // DB-01: tint nhe (truoc: 90, dac)
    return c;
}

// ── onPageReady ───────────────────────────────────────────────────────────────
void ThumbnailPanel::acceptFromFullRender(int pageIndex, const QImage& fullImg)
{
    if (fullImg.isNull() || pageIndex < 0 || !m_list || pageIndex >= m_list->count()) return;
    auto* item = m_list->item(pageIndex);
    if (!item) return;
    if (!m_list->isVisible() || !m_list->visualItemRect(item).intersects(m_list->viewport()->rect())) return;
    // da co thumbnail that thi thoi; thumbnail NHAP (tu ban ve do dang) thi duoc thay bang anh day du
    if (!item->icon().isNull() && !m_draftThumbs.contains(pageIndex)) return;
    const int tw = int(PdfRenderer::kThumbMaxPx);
    if (fullImg.width() <= tw) { finishFullRender(pageIndex, fullImg, fullImg.width(), m_doc); return; }
    if (m_fullScaling.contains(pageIndex)) return;
    m_fullScaling.insert(pageIndex);
    QPointer<ThumbnailPanel> self(this);
    PdfDocument* docAtStart = m_doc;
    // ⚠️ KHONG dat ten bien la `small` — tren Windows do la MACRO (typedef char small trong rpcndr.h).
    QtConcurrent::run([self, pageIndex, fullImg, tw, docAtStart] {
        const QImage thumbImg = downscaleToWidth(fullImg, tw);
        QMetaObject::invokeMethod(qApp, [self, pageIndex, thumbImg, w = fullImg.width(), docAtStart] {
            if (self) self->finishFullRender(pageIndex, thumbImg, w, docAtStart);
        }, Qt::QueuedConnection);
    });
}

void ThumbnailPanel::finishFullRender(int pageIndex, const QImage& thumbImg, int srcWidth, PdfDocument* docAtStart)
{
    m_fullScaling.remove(pageIndex);
    if (docAtStart != m_doc) return;   // doi tai lieu trong luc thu nho: bo
    if (pageIndex < 0 || !m_list || pageIndex >= m_list->count()) return;
    auto* item = m_list->item(pageIndex);
    if (!item) return;
    if (!m_list->isVisible() || !m_list->visualItemRect(item).intersects(m_list->viewport()->rect())) return;
    if (!item->icon().isNull() && !m_draftThumbs.contains(pageIndex)) return;   // luc do da co thumbnail that
    m_draftThumbs.remove(pageIndex);
    item->setIcon(QIcon(QPixmap::fromImage(thumbImg)));
    cacheIcon(pageIndex, item->icon());   // O8: ảnh thật phải vào cache để cuộn lại/chèn trang không vẽ lại
    fitThumbItem(item, thumbImg.size(), m_thumbScale, m_thumbImgH);
    if (m_doc && m_doc->pageCount() <= 3 && !m_docCardPending) { m_docCardPending = true; QTimer::singleShot(80, this, [this] { m_docCardPending = false; updateDocCard(); }); }
    ++m_dbgAccepted;
    qDebug() << "[thumb] TAI SU DUNG anh day du page=" << pageIndex
             << "tu" << srcWidth << "px ->" << thumbImg.width() << "px (khoi doc lai trang)";
    emit lowResPageAvailable(pageIndex, thumbImg);
}

// 1027 (muc 1.6): trang nang (2,5 trieu object) chua co anh day du 10–30 s; thumbnail trong nhung giay do.
// Ban ve do dang (anh mot phan cua lat render dau) thu nho thanh thumbnail NHAP: chi khi o thumbnail con trong
// hoac con la nhap; anh that (acceptFromFullRender / onPageReady) thay the. KHONG phat lowResPageAvailable
// (ban nhap khong duoc cam vao vung doc — xem ghi chu 0928 LUOT 15 o onPageReady).
void ThumbnailPanel::acceptPartialPreview(int pageIndex, const QImage& partial)
{
    if (partial.isNull() || pageIndex < 0 || !m_list || pageIndex >= m_list->count()) return;
    auto* item = m_list->item(pageIndex);
    if (!item) return;
    if (!m_list->isVisible() || !m_list->visualItemRect(item).intersects(m_list->viewport()->rect())) return;
    if (!item->icon().isNull() && !m_draftThumbs.contains(pageIndex)) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_draftThumbMs.value(pageIndex, 0) < 1000) return;   // toi da 1 ban/giay/trang (thu nho muot ~10 ms)
    if (partial.depth() != 32) return;
    int nonWhite = 0;   // ban con trang tron thi de o thumbnail trong (nhu ContinuousView::setPagePartialPreview)
    for (int y = 0; y < 48 && nonWhite < 3; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(partial.constScanLine(y * partial.height() / 48));
        for (int x = 0; x < 64; ++x)
            if ((row[x * partial.width() / 64] & 0xFFFFFF) != 0xFFFFFF) ++nonWhite;
    }
    if (nonWhite < 3) return;
    m_draftThumbMs.insert(pageIndex, now);
    const int tw = int(PdfRenderer::kThumbMaxPx);
    const QImage thumbImg = partial.width() > tw ? partial.scaledToWidth(tw, Qt::SmoothTransformation) : partial;
    item->setIcon(QIcon(QPixmap::fromImage(thumbImg)));
    fitThumbItem(item, thumbImg.size(), m_thumbScale, m_thumbImgH);
    m_draftThumbs.insert(pageIndex);
    qDebug() << "[thumb] NHAP tu ban ve do dang page=" << pageIndex << "tu" << partial.width() << "px ->" << thumbImg.width() << "px";
}

void ThumbnailPanel::onPageReady(int pageIndex, const QImage& image, quint64 epoch, bool draft) {
    struct _SlotMs {
        QElapsedTimer t; const char* name; int pg;
        _SlotMs(const char* n, int p) : name(n), pg(p) { t.start(); }
        ~_SlotMs() { if (t.elapsed() > 50) qDebug().noquote() << "[slotms]" << name << "ms=" << t.elapsed() << "page=" << pg; }
    };
    _SlotMs _sm("thumbOnPageReady", pageIndex);
    // DE 27/12 (muc 2): m_acceptEpoch==0 (tab chua co pool) KHONG con nghia la "nhan moi epoch".
    // Pool epoch luon >= 1 nen 0 se loai moi khung cua pool tab cu (thumbnail trang 1 cua file khac).
    if (epoch != m_acceptEpoch) {
        qDebug() << "[perf] thumb DROP stale page=" << pageIndex
                 << "epoch=" << epoch << "accept=" << m_acceptEpoch;
        ++m_dbgDropped;
        return;
    }
    // Lỗi 10 (DE 27/12): khung đã xếp hàng trước khi đổi tab có thể tới sau khi relay của pool cũ
    // đã ngắt. Chỉ nhận khung từ đúng pool hiện tại (sender()==nullptr là gọi trực tiếp, vd harness).
    if (auto* src = qobject_cast<ThumbnailRenderPool*>(sender()); src && src != m_thumbPool) {
        qDebug() << "[perf] thumb DROP foreign pool page=" << pageIndex << "epoch=" << epoch;
        ++m_dbgDropped;
        return;
    }
    qDebug() << "[perf] thumb recv page=" << pageIndex
             << "docId=" << (void*)m_doc << "epoch=" << epoch << "accept=" << m_acceptEpoch
             << "imgW=" << image.width()
             << "listCount=" << (m_list ? m_list->count() : -1)
             << "hasDoc=" << (m_doc != nullptr)
             << "sender=" << (sender() ? sender()->metaObject()->className() : "null")
             << "panel=" << (void*)this;
    if (!m_doc || pageIndex < 0 || !m_list || pageIndex >= m_list->count()) {
        qDebug() << "[perf] thumb DROPPED-EARLY page=" << pageIndex
                 << "reason=listNotReady listCount=" << (m_list ? m_list->count() : -1)
                 << "hasDoc=" << (m_doc != nullptr);
        if (pageIndex >= 0) {
            ++m_dbgPending;
            m_pendingThumbs[pageIndex] = {epoch, image};
        }
        return;
    }
    // 🔴 SUA 2026-08-31 — GOC CUA "file kho A4 khong hien thumbnail nao".
    // Chot cu so anh voi NUA CHIEU RONG TRANG TINH BANG POINT — mot phep so sai don vi
    // (pixel so voi point). Voi A0 rong 2384pt thi nguong 1192px nen anh 900px lot;
    // nhung voi A4 rong 612pt thi nguong chi 306px => MOI thumbnail 900px deu bi VUT SACH.
    // (kThumbMaxPx vua duoc nang 400 -> 900 trong ngay nen loi nay moi lo ra.)
    // Y dinh that cua chot: chan anh KICH THUOC TRANG DAY DU lot vao thanh ben.
    // Nen so voi tran thumbnail, dung don vi pixel ca hai ve.
    if (image.width() > int(PdfRenderer::kThumbMaxPx * 1.5)) {
        qDebug() << "[perf] thumb REJECTED page=" << pageIndex
                 << "imgW=" << image.width() << "tran=" << int(PdfRenderer::kThumbMaxPx * 1.5);
        ++m_dbgRejected;
        return;
    }
    if (auto* item = m_list->item(pageIndex);
        item && m_list->isVisible() && m_list->visualItemRect(item).intersects(m_list->viewport()->rect())) {
        // Dem MOT lan cho moi trang — prefetch duoc goi tu nhieu cho (openFile +
        // setDocument batch + requestVisibleThumbnails) nen cung mot trang co the
        // den nhieu luot; dem moi luot lam m_dbgAccepted vuot so trang, vo nghia.
        // B (DE 26/12): ban nhap KHONG BAO GIO de anh da xong. Chi anh that (hoac nhap thay nhap) moi ghi.
        const bool hasFinal = !item->icon().isNull() && !m_draftThumbs.contains(pageIndex);
        if (!(draft && hasFinal)) {
            if (item->icon().isNull()) ++m_dbgAccepted;
            if (draft) m_draftThumbs.insert(pageIndex); else m_draftThumbs.remove(pageIndex);
            item->setIcon(QIcon(QPixmap::fromImage(image)));
            if (!draft) cacheIcon(pageIndex, item->icon());
            fitThumbItem(item, image.size(), m_thumbScale, m_thumbImgH);
            if (m_doc && m_doc->pageCount() <= 3 && !m_docCardPending) { m_docCardPending = true; QTimer::singleShot(80, this, [this] { m_docCardPending = false; updateDocCard(); }); }
        }
    }
    // Day ban tho sang che do xem lien tuc: co san anh mo de ve ngay khi pan/zoom.
    // ⛔ 0928 LƯỢT 15 — KHÔNG đưa BẢN NHÁP vào đây. `setPageLowRes` cắm cờ
    // `daCoGiDeNhin` (ContinuousView.cpp:1680) và chính cờ đó CHẶN lịch render
    // thật ⇒ một ô trắng 5 giây sẽ thành trang nửa hình vĩnh viễn ở vùng chính.
    // Bản nháp chỉ dành cho ô thumbnail; lần vẽ trọn sau sẽ ghi đè.
    if (!image.isNull() && !draft) emit lowResPageAvailable(pageIndex, image);
}

void ThumbnailPanel::flushPendingThumbs() {
    if (m_pendingThumbs.isEmpty()) return;
    int n = m_list ? m_list->count() : 0;
    int staleDropped = 0;
    for (auto it = m_pendingThumbs.begin(); it != m_pendingThumbs.end();) {
        if (it.value().first != m_acceptEpoch) {
            ++staleDropped;
            it = m_pendingThumbs.erase(it);
            continue;
        }
        int pg = it.key();
        if (pg >= 0 && pg < n) {
            if (auto* item = m_list->item(pg)) {
                if (item->icon().isNull()) ++m_dbgAccepted;
                item->setIcon(QIcon(QPixmap::fromImage(it.value().second)));
                cacheIcon(pg, item->icon());
                fitThumbItem(item, it.value().second.size(), m_thumbScale, m_thumbImgH);
                if (m_doc && m_doc->pageCount() <= 3 && !m_docCardPending) { m_docCardPending = true; QTimer::singleShot(80, this, [this] { m_docCardPending = false; updateDocCard(); }); }
            }
            it = m_pendingThumbs.erase(it);
        } else {
            ++it;
        }
    }
    if (staleDropped)
        qDebug() << "[perf] thumb DROP stale pending n=" << staleDropped << "(gen mismatch during flush)";
    if (!m_pendingThumbs.isEmpty())
        qDebug() << "[perf] thumb" << m_pendingThumbs.size()
                 << "pending thumb(s) still waiting for list to grow";
}

// ── buildBookmarks (async) ────────────────────────────────────────────────────
struct BmEntry { int depth; QString title; int page; };

void ThumbnailPanel::buildBookmarks() {
    m_outline->clear();
    if (!m_doc || !m_doc->isOpen()) return;

    FPDF_DOCUMENT doc   = m_doc->raw();
    int           myGen = m_bookmarkGen->fetchAndAddOrdered(1) + 1;

    auto* watcher = new QFutureWatcher<QVector<BmEntry>>(this);

    // 🔴 0928 LƯỢT 22 (reviewer mục 2): token ĐĂNG KÝ LÚC SPAWN (UI thread) + RAII
    // move — beginClose thấy cả task còn xếp hàng.
    // 0928 LƯỢT 14: token sổ việc nền — FPDFBookmark_* đọc doc; QFuture bị bỏ
    // rơi (chỉ giữ trong watcher) nên trước đây đóng tab lúc đang dựng bookmark
    // là đọc vùng đã free.
    trdoc::Task task(doc, "thumbPanel/bookmark");
    auto future = QtConcurrent::run([task = std::move(task), doc, myGen, generation = m_bookmarkGen]() -> QVector<BmEntry> {
        QVector<BmEntry> entries;
        TimedPdfiumLock lock(__FILE__, __LINE__);
        if (generation->loadAcquire() != myGen || task.cancelled()) return entries;

        std::function<void(FPDF_BOOKMARK, int)> walk;
        walk = [&](FPDF_BOOKMARK bm, int depth) {
            while (bm) {
                if (generation->loadAcquire() != myGen || task.cancelled()) return;

                unsigned long len = FPDFBookmark_GetTitle(bm, nullptr, 0);
                std::vector<char> buf(len + 2, 0);
                FPDFBookmark_GetTitle(bm, buf.data(), len);
                QString title = QString::fromUtf16(
                    reinterpret_cast<const char16_t*>(buf.data()));
                if (title.isEmpty()) title = "(untitled)";

                FPDF_DEST dest = FPDFBookmark_GetDest(doc, bm);
                // Fallback: bookmark uses /A GoTo action instead of /Dest directly
                if (!dest) {
                    FPDF_ACTION action = FPDFBookmark_GetAction(bm);
                    if (action && FPDFAction_GetType(action) == PDFACTION_GOTO)
                        dest = FPDFAction_GetDest(doc, action);
                }
                int page = dest ? FPDFDest_GetDestPageIndex(doc, dest) : -1;

                entries.append({depth, title, page});

                FPDF_BOOKMARK child = FPDFBookmark_GetFirstChild(doc, bm);
                if (child) walk(child, depth + 1);
                bm = FPDFBookmark_GetNextSibling(doc, bm);
            }
        };
        walk(FPDFBookmark_GetFirstChild(doc, nullptr), 0);
        return entries;
    });

    connect(watcher, &QFutureWatcher<QVector<BmEntry>>::finished, this,
            [this, watcher, myGen]() {
        watcher->deleteLater();
        if (m_bookmarkGen->loadAcquire() != myGen) return;

        auto entries = watcher->result();
        m_outline->clear();

        if (entries.isEmpty()) {
            auto* none = new QTreeWidgetItem(m_outline, {"(No bookmarks)"});
            none->setDisabled(true);
            return;
        }

        // Rebuild tree from flat list with depth info using a parent stack.
        QVector<QTreeWidgetItem*> stack;
        int topIdx = 0;
        for (const auto& e : entries) {
            QTreeWidgetItem* item;
            if (e.depth == 0 || stack.isEmpty()) {
                item = new QTreeWidgetItem(m_outline, {e.title});
                item->setData(0, Qt::UserRole + 1, topIdx++);
                item->setFlags(item->flags() | Qt::ItemIsDropEnabled);
                stack = {item};
            } else {
                while (stack.size() > e.depth) stack.pop_back();
                item = new QTreeWidgetItem(stack.last(), {e.title});
                if ((int)stack.size() <= e.depth) stack.append(item);
                else stack[e.depth] = item;
            }
            item->setData(0, Qt::UserRole, e.page);
            item->setToolTip(0, e.page < 0 ? e.title : QStringLiteral("%1  (page %2)").arg(e.title).arg(e.page + 1));
        }
        m_outline->expandAll();

        // Sync to current page after bookmarks are loaded
        if (m_currentPage >= 0) syncBookmarkToPage(m_currentPage);
    });
    watcher->setFuture(future);
}

// ── syncBookmarkToPage ────────────────────────────────────────────────────────
void ThumbnailPanel::syncBookmarkToPage(int pageIndex) {
    // When the Bookmarks tab is active, user may be making a multi-selection — don't interfere.
    if (m_stack->currentIndex() == 1) return;
    if (pageIndex < 0 || m_outline->topLevelItemCount() == 0) return;

    QTreeWidgetItem* best     = nullptr;
    int              bestPage = -1;

    std::function<void(QTreeWidgetItem*)> search = [&](QTreeWidgetItem* item) {
        int pg = item->data(0, Qt::UserRole).toInt();
        if (pg >= 0 && pg <= pageIndex && pg > bestPage) {
            bestPage = pg;
            best     = item;
        }
        for (int i = 0; i < item->childCount(); ++i)
            search(item->child(i));
    };
    for (int i = 0; i < m_outline->topLevelItemCount(); ++i)
        search(m_outline->topLevelItem(i));

    if (best) {
        QSignalBlocker b(m_outline);
        m_outline->clearSelection();
        best->setSelected(true);
        m_outline->scrollToItem(best, QAbstractItemView::EnsureVisible);
    }
}

// ── buildContentTree ──────────────────────────────────────────────────────────
void ThumbnailPanel::buildContentTree() {
    m_contentTree->clear();
    if (!m_doc || !m_doc->isOpen()) return;

    FPDF_DOCUMENT doc  = m_doc->raw();
    int           n    = m_doc->pageCount();
    int           myGen = m_contentGen->fetchAndAddOrdered(1) + 1;

    auto* watcher = new QFutureWatcher<QList<QPair<int,QString>>>(this);

    // 🔴 0928 LƯỢT 22: token lúc SPAWN + RAII move (xem bookmark — cùng khuôn).
    // 0928 LƯỢT 14: token sổ việc nền — xem buildBookmarks. Task này còn tự
    // FPDF_LoadPage + FPDFText_LoadPage + tự đóng, tức nắm handle ngoài PageCache.
    trdoc::Task task(doc, "thumbPanel/noiDung");
    auto future = QtConcurrent::run([task = std::move(task), doc, n, myGen, generation = m_contentGen]() {
        QList<QPair<int,QString>> results;
        for (int i = 0; i < n; ++i) {
            if (generation->loadAcquire() != myGen || task.cancelled()) break;
            QString preview;
            {
                TimedPdfiumLock lock(__FILE__, __LINE__);
                if (generation->loadAcquire() != myGen || task.cancelled()) break;
                FPDF_PAGE page = FPDF_LoadPage(doc, i);
                if (page) {
                    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
                    if (tp) {
                        int cnt = qMin(FPDFText_CountChars(tp), 120);
                        std::vector<unsigned short> buf(static_cast<size_t>(cnt) + 1, 0);
                        FPDFText_GetText(tp, 0, cnt, buf.data());
                        preview = cleanPdfText(
                            QString::fromUtf16(
                                reinterpret_cast<const char16_t*>(buf.data()))
                        ).left(100);
                        FPDFText_ClosePage(tp);
                    }
                    FPDF_ClosePage(page);
                }
            }
            if (preview.isEmpty()) preview = "(font encoding not supported)";
            results.append({i, preview});
        }
        return results;
    });

    connect(watcher, &QFutureWatcher<QList<QPair<int,QString>>>::finished,
            this, [this, watcher, myGen] {
        watcher->deleteLater();
        if (m_contentGen->loadAcquire() != myGen) return;
        auto results = watcher->result();
        m_contentTree->clear();
        for (const auto& [idx, text] : results) {
            auto* item = new QTreeWidgetItem(m_contentTree,
                {QString("p.%1  %2").arg(idx + 1).arg(text)});
            item->setData(0, Qt::UserRole, idx);
            item->setFlags(item->flags() | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
        }
    });
    watcher->setFuture(future);
}

// ── buildProperties (async — avoids blocking main thread on s_pdfiumMutex) ────
void ThumbnailPanel::buildProperties() {
    m_propertiesTree->clear();
    m_propertiesTree->setMaximumHeight(QWIDGETSIZE_MAX);
    if (!m_doc || !m_doc->isOpen()) return;

    FPDF_DOCUMENT doc      = m_doc->raw();
    QString       filePath = m_doc->filePath();
    int           pages    = m_doc->pageCount();
    int           myGen    = m_propsGen->fetchAndAddOrdered(1) + 1;

    struct Props {
        int     fileVersion = 0;
        QString title, author, subject, creator, producer, created, modified;
    };

    auto* watcher = new QFutureWatcher<Props>(this);

    // 🔴 0928 LƯỢT 22: token lúc SPAWN + RAII move (xem bookmark — cùng khuôn).
    // 0928 LƯỢT 14: token sổ việc nền — xem buildBookmarks.
    trdoc::Task task(doc, "thumbPanel/thuocTinh");
    auto future = QtConcurrent::run([task = std::move(task), doc, myGen, generation = m_propsGen]() -> Props {
        Props p;
        auto getMeta = [&](const char* tag) -> QString {
            TimedPdfiumLock lk(__FILE__, __LINE__);
            if (generation->loadAcquire() != myGen || task.cancelled()) return {};
            unsigned long len = FPDF_GetMetaText(doc, tag, nullptr, 0);
            if (!len) return {};
            std::vector<char> buf(len + 2, 0);
            FPDF_GetMetaText(doc, tag, buf.data(), len);
            return QString::fromUtf16(
                reinterpret_cast<const char16_t*>(buf.data())).trimmed();
        };
        {
            TimedPdfiumLock lk(__FILE__, __LINE__);
            if (generation->loadAcquire() != myGen || task.cancelled()) return p;
            FPDF_GetFileVersion(doc, &p.fileVersion);
        }
        p.title    = getMeta("Title");
        p.author   = getMeta("Author");
        p.subject  = getMeta("Subject");
        p.creator  = getMeta("Creator");
        p.producer = getMeta("Producer");
        p.created  = getMeta("CreationDate");
        p.modified = getMeta("ModDate");
        return p;
    });

    connect(watcher, &QFutureWatcher<Props>::finished, this,
            [this, watcher, myGen, filePath, pages]() {
        watcher->deleteLater();
        if (m_propsGen->loadAcquire() != myGen) return;
        Props p = watcher->result();

        auto add = [&](const QString& k, const QString& v) {
            if (v.isEmpty()) return;
            auto* it = new QTreeWidgetItem(m_propertiesTree, {k, v});
            it->setToolTip(1, v);   // gia tri dai bi cat (File Path/Creator/Producer) -> xem day du khi re chuot
        };
        auto fmtDate = [](const QString& d) -> QString {
            if (d.startsWith("D:") && d.length() >= 10)
                return d.mid(2, 4) + "-" + d.mid(6, 2) + "-" + d.mid(8, 2);
            return d;
        };

        add("Pages", QString::number(pages));
        if (p.fileVersion > 0)
            add("PDF Version", QString("PDF %1.%2")
                .arg(p.fileVersion / 10).arg(p.fileVersion % 10));
        QFileInfo fi(filePath);
        if (fi.exists()) {
            qint64 b = fi.size();
            add("File Size", b < 1024*1024
                ? QString("%1 KB").arg(b / 1024)
                : QString("%1 MB").arg(b / (1024*1024)));
            add("File Path", fi.absoluteFilePath());
        }
        add("Title",    p.title);
        add("Author",   p.author);
        add("Subject",  p.subject);
        add("Creator",  p.creator);
        add("Producer", p.producer);
        add("Created",  fmtDate(p.created));
        add("Modified", fmtDate(p.modified));
        m_propertiesTree->resizeColumnToContents(0);
        // Khung bao vua du so dong (truoc day keo het chieu cao panel -> nua duoi trong tron); cua so thap hon thi van co cuon.
        if (const int n = m_propertiesTree->topLevelItemCount(); n > 0)
            m_propertiesTree->setMaximumHeight(m_propertiesTree->visualItemRect(m_propertiesTree->topLevelItem(n - 1)).bottom()
                                               + 2 * m_propertiesTree->frameWidth() + 10);
    });
    watcher->setFuture(future);
}

// ── loadSignatures (async — same shape as buildProperties) ───────────────────
void ThumbnailPanel::loadSignatures() {
    if (!m_sigPanel) return;
    if (!m_doc || !m_doc->isOpen()) { m_sigPanel->clearSignatures(); return; }

    FPDF_DOCUMENT doc      = m_doc->raw();
    QString       filePath = m_doc->filePath();
    int           myGen    = m_sigGen->fetchAndAddOrdered(1) + 1;

    auto* watcher = new QFutureWatcher<QList<SignatureInfo>>(this);

    trdoc::Task task(doc, "thumbPanel/chuKy");
    auto future = QtConcurrent::run([task = std::move(task), doc, filePath, myGen, generation = m_sigGen]() -> QList<SignatureInfo> {
        if (generation->loadAcquire() != myGen || task.cancelled()) return {};
        TimedPdfiumLock lk(__FILE__, __LINE__);
        if (generation->loadAcquire() != myGen || task.cancelled()) return {};
        return PdfSigner::readAndVerify(doc, filePath);
    });

    connect(watcher, &QFutureWatcher<QList<SignatureInfo>>::finished, this,
            [this, watcher, myGen]() {
        watcher->deleteLater();
        if (m_sigGen->loadAcquire() != myGen) return;
        m_sigPanel->showSignatures(watcher->result());
    });
    watcher->setFuture(future);
}

// 0927 LUOT 4 (VIEC A) - dong dau + dau ... cho o chi-hien-thi.
static QString firstLineEllipsis(const QString& full);


// 🔴 0927 LUOT 5 (LOI 2) - ELIDE THEO BE RONG THAT cua o.
// QLineEdit KHONG tu elide: no CUON den con tro, nen mot dong dai se
// hien phan CUOI ("...Viet co dau") dung khi chu da vua duoc gan. O day ta
// cat bang chinh QFontMetrics cua o (cung font) theo be rong do duoc, nen
// thoa man "Dong mot tieng Viet co..." luon ra phan DAU.
//  - doc duoc het dong  -> hien nguyen dong + "\u2026"
//  - vuot be rong        -> ElideRight theo be rong that
// - chi tao text moi khi KHAC text cu (tranh vong lap resize).
static void applyRowElide(QLineEdit* le) {
    if (!le || !le->isReadOnly()) return;
    const QString first = le->property("trFirstLine").toString();
    if (first.isEmpty()) return;
    // tru 8 px: padding 2 ben + du phong cho con tro/diem danh dau.
    const int avail = qMax(16, le->width() - 8);
    const QFontMetrics fm(le->font());
    // DB-GD (R3): vua o thi hien NGUYEN VAN — khong gan "…" vao chu da hien du ("-50…" gay hieu nham cat cut).
    const QString shown = (fm.horizontalAdvance(first) <= avail)
        ? first
        : fm.elidedText(first, Qt::ElideRight, avail);
    if (le->text() == shown) return;
    le->setText(shown);
    le->setCursorPosition(0);
}

// 0927 LUOT 5 (LOI 1) - ky tu Unicode "\u2922" (\xE2\xA4\xA2) tren Win10
// khong co glyph => nhan "LUC" thanh O VUONG TRONG (do CEO tren may test).
// Khong doi font, khong doi he thong: VEE ICON BANG QPainter (2 mui ten cheo).
// QIcon + stylesheet; nhan van giu dung property trExpand de probe tim thay.
//
// 🔴 VONG 2 (aider-review CHANGES_REQUESTED): mau KHONG hard-code D4D4D4
// - xam sang do tren nen SANG thi icon tang hinh. Lay token fgDim cua theme
// (cung kieu chu ma app dung o dong 442), truyen `dark` vao hàm.
// VONG 2: ve THANG 12x12 (dung bang setIconSize) de khong phai downscale
// 16 -> 12 (do 16/12 = 1.33, lam mo canh).
static QIcon commentExpandIcon(bool dark) {
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor(dark ? darkHC().fgDim : lightHC().fgDim), // bb-ok: lay token fgDim theo theme
                  1.2, Qt::SolidLine, Qt::RoundCap));
    // Mui ten: 1 goc len-phai + 1 goc xuong-trai (khu 12x12: 1..5 va 6..10).
    auto arrow = [&p](int x0, int y0, int dx, int dy) {
        p.drawLine(x0, y0, x0 + dx * 2, y0 + dy * 2);          // than
        p.drawLine(x0 + dx * 2, y0 + dy * 2, x0, y0 + dy * 3); // canh doc
        p.drawLine(x0 + dx * 2, y0 + dy * 2, x0 + dx * 3, y0); // canh ngang
    };
    arrow(1, 1, +1, +1);    // len phai
    arrow(10, 10, -1, -1);  // xuong trai
    p.end();
    return QIcon(pm);
}

static int kPillH2(const QFont& f) { return 2 * QFontMetrics(f).lineSpacing() + 3 + 3 + 2 + 2; }

// DB-GD (R3): cat van ban thanh toi da maxLines dong theo be rong px (xuong dong theo tu, ton trong '\n'),
// dong cuoi bi cat bang "…" neu con chu. Dung cho o chi-hien-thi cua the Comment.
static QString wrapElideLines(const QString& text, const QFontMetrics& fm, int width, int maxLines) {
    QStringList out;
    const QStringList paras = text.split(QLatin1Char('\n'));
    bool more = false;
    for (int pi = 0; pi < paras.size() && !more; ++pi) {
        QString rest = paras[pi].trimmed();
        if (rest.isEmpty()) continue;
        while (!rest.isEmpty()) {
            if (out.size() == maxLines) { more = true; break; }
            if (fm.horizontalAdvance(rest) <= width) { out << rest; rest.clear(); break; }
            int cut = rest.size();
            while (cut > 1 && fm.horizontalAdvance(rest.left(cut)) > width) --cut;
            int sp = rest.lastIndexOf(QLatin1Char(' '), cut - 1);
            if (sp > 0 && cut < rest.size()) cut = sp;
            out << rest.left(cut).trimmed();
            rest = rest.mid(cut).trimmed();
        }
    }
    if (more && !out.isEmpty())
        out.last() = fm.elidedText(out.last() + QStringLiteral(" \u2026"), Qt::ElideRight, width);
    return out.join(QLatin1Char('\n'));
}

// 🔴 TR-RC3 (mục 7.3) — RÒ WIDGET CỦA DANH SÁCH BÌNH LUẬN.
// `setItemWidget()` gắn widget vào VIEWPORT của QListWidget, không phải con của
// QListWidgetItem ⇒ `clear()` / `takeItem()` chỉ xoá ITEM, còn widget (một QWidget
// chứa badge + 2 QLabel, hoặc cả hàng bình luận ~6 widget) VẪN SỐNG trong viewport,
// vô hình, và không ai xoá. Mỗi lần dựng lại danh sách là rò một bộ như vậy.
// ĐO ĐƯỢC (--memcycle-probe, Riverside 16 vòng): RIENG 63 → 84 MB, +1,4 MB/vòng;
// HeapWalk busy +1 MB/vòng, +3 600 khối/vòng; allWidgets() +53 widget/vòng, trong đó
// QLabel +35 — tất cả nằm dưới `commentsList` của ThumbnailPanel. `_heapmin()` không
// hạ được ⇒ cấp phát còn sống thật, không phải heap giữ lại.
static void dropItemWidget(QListWidget* lw, QListWidgetItem* it) {
    if (!lw || !it) return;
    if (QWidget* w = lw->itemWidget(it)) {
        lw->removeItemWidget(it);   // view thôi sở hữu (index widget)
        delete w;                   // xoá NGAY: widget này không còn ai dùng
    }
}

// Xoá sạch danh sách KÈM widget từng hàng (thay cho lw->clear() trần).
static void clearCommentsList(QListWidget* lw) {
    if (!lw) return;
    for (int i = 0; i < lw->count(); ++i) dropItemWidget(lw, lw->item(i));
    lw->clear();
}

// Hang "No comments yet" cao bang viewport de khoi icon+chu nam GIUA panel.
static void fitEmptyCommentsItem(QListWidget* l) {
    if (!l || l->count() != 1 || !l->item(0)->data(Qt::UserRole + 2).toBool()) return;
    const int h = qMax(200, l->viewport()->height() - 4);
    if (l->item(0)->sizeHint().height() != h) l->item(0)->setSizeHint(QSize(0, h));
}

// Day danh sach Comments bi cat giua the: mo dan ve mau nen khi con noi dung phia duoi (chi bao "con nua").
static void updateCommentsFade(QListWidget* l) {
    if (!l) return;
    auto* f = l->findChild<QWidget*>(QStringLiteral("cmtFade"), Qt::FindDirectChildrenOnly);
    if (!f) {
        f = new QWidget(l);
        f->setObjectName(QStringLiteral("cmtFade"));
        f->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    const QScrollBar* sb = l->verticalScrollBar();
    const bool more = sb->maximum() > 0 && sb->value() < sb->maximum();
    f->setVisible(more);
    if (!more) return;
    const QColor c = BrandTheme::toColor(BrandTheme::tokens().bg);
    const QString rgb = QStringLiteral("%1,%2,%3").arg(c.red()).arg(c.green()).arg(c.blue());
    f->setStyleSheet(QStringLiteral("background:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 rgba(%1,0),stop:1 rgba(%1,255)); border:none;").arg(rgb));
    const int h = 28, vw = l->viewport()->width();
    f->setGeometry(1, l->height() - 1 - h, vw - 1, h);
    f->raise();
}

void ThumbnailPanel::buildCommentRow(QListWidgetItem* item, const AnnotInfo& a, bool displayOnlyDecided) {
    // B5 (Z4, GOP_Y vong 15 muc 7): ten THAN THIEN tren the — giu nguyen a.type
    // (logic sua/luu) chi doi ten HIEN THI: FreeText→Text, ten subtype khong xac
    // dinh (default "Annotation")→Note nhu Acrobat goi chung la ghi chu.
    auto friendlyType = [](const QString& raw) {
        if (raw == QLatin1String("FreeText")) return QStringLiteral("Text");
        if (raw == QLatin1String("Annotation")) return QStringLiteral("Note");
        return raw;
    };
    auto* row = new QWidget(m_commentsList);
    row->setAttribute(Qt::WA_TranslucentBackground);
    row->setStyleSheet("background: transparent;");
    // DB-01: hang 2 dong — dong tren: loai + trang + nut mo rong; dong duoi: o noi dung day du be rong
    auto* outer = new QVBoxLayout(row);
    // GOP_Y vong 3/4: nút nhỏ ở thẻ Comment đè mép thẻ — nới lề thẻ
    // (vong 42 my thuat: ô nhập vẫn tràn viền phải của thẻ → lề phải 14)
    // Nhip the DEU (db opus): 8 + dong dau 24 + [4 + noi dung] + 8 + ke 1 — hang co/khong chu cung mot khuon, chieu cao tinh ben duoi.
    outer->setContentsMargins(8, 8, 5, 0);   // 154 px trong cot trai: du cho "Rectangle" + chip + nut 20
    outer->setSpacing(0);
    auto* lay = new QHBoxLayout;
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(3);
    outer->addLayout(lay);
    const int kHdrH = 24;

    // B5 (Z4): loai va TRANG la 2 nhan rieng — nhan trang kich thuoc co dinh
    // nen "p.2" khong bao gio bi nut mo rong dap len (loi "p.:" vong 14/15).
    {   // DB-GD v9: icon loai Lucide 16px dau hang — moi hang cung mot khuon (icon + loai + trang), ke ca hang khong co noi dung
        static const QHash<QString, QString> kTypeIcon = {
            {QStringLiteral("FreeText"), QStringLiteral("type")},         {QStringLiteral("Note"), QStringLiteral("sticky-note")},
            {QStringLiteral("Annotation"), QStringLiteral("sticky-note")}, {QStringLiteral("Highlight"), QStringLiteral("highlighter")},
            {QStringLiteral("Underline"), QStringLiteral("underline")},    {QStringLiteral("Strikethrough"), QStringLiteral("strikethrough")},
            {QStringLiteral("Rectangle"), QStringLiteral("rectangle-horizontal")},      {QStringLiteral("Ellipse"), QStringLiteral("circle")},
            {QStringLiteral("Line"), QStringLiteral("arrow-up-right")},   {QStringLiteral("Arrow"), QStringLiteral("arrow-up-right")},
            {QStringLiteral("Freehand"), QStringLiteral("pencil")},       {QStringLiteral("Cloud"), QStringLiteral("cloud")},
            {QStringLiteral("Stamp"), QStringLiteral("stamp")},
        };
        auto* ico = new QLabel(row);
        ico->setFixedSize(16, 20);   // dot 35: 20px cao + day duoi => tam icon thap 2px, khop tam chu (x-height) thay vi tam hop 24px
        ico->setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
        ico->setAttribute(Qt::WA_TransparentForMouseEvents);
        ico->setStyleSheet(QStringLiteral("background:transparent;"));
        ico->setPixmap(BrandTheme::iconColored(kTypeIcon.value(a.type, QStringLiteral("message-square")),
                                               BrandTheme::toColor(BrandTheme::tokens().fgDim)).pixmap(16, 16));
        lay->addWidget(ico, 0, Qt::AlignVCenter);
    }
    auto* lblType = new QLabel(friendlyType(a.type), row);
    lblType->setAttribute(Qt::WA_TransparentForMouseEvents);
    lblType->setStyleSheet("background: transparent; font-weight:600;");
    lblType->setFixedHeight(kHdrH);
    lblType->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);   // ten dai thi cat, khong day chip trang ra khoi cot
    lay->addWidget(lblType, 1);
    // R3: nhan trang = chip mono mo (mot giong voi so do/so trang), khong con dau cham dang truoc.
    auto* lblPage = new QLabel(QStringLiteral("p.%1").arg(a.pageIndex + 1), row);
    lblPage->setAttribute(Qt::WA_TransparentForMouseEvents);
    lblPage->setProperty("trChip", true);   // DB-GD: mau + mono theo token (QSS toan cuc) — doi theme khong lech
    if (BrandTheme::monoFamily() == QLatin1String("DejaVu Sans Mono")) {   // dot 23: mono Linux rong => "p . 2"; khit lai
        QFont cf = lblPage->font();
        cf.setLetterSpacing(QFont::AbsoluteSpacing, -1.0);
        lblPage->setFont(cf);
    }
    lay->addWidget(lblPage, 0, Qt::AlignVCenter);
    lay->addSpacing(3);   // dot 23: chip khit lai thi can lai khoang cach voi nut mo rong

    // 🔴 0927 LƯỢT 4 (VIỆC A) — phân 2 chế độ dựa trên NỘI DUNG, không theo
    // nguồn annot. Quy tắc: có '\n' HOẶC dài hơn bề rộng ô ⇒ CHỈ-HIỂN-THỊ
    // (hiện dòng đầu + '…', không cho gõ tại chỗ) vì sửa trong QLineEdit
    // 1 dòng rồi editingFinished sẽ LƯU LẠI chuỗi đã mất xuống dòng.
    // Ngắn + vừa ô ⇒ vẫn sửa tại chỗ như cũ (đường cũ, không đổi).
    const QString full = a.text;
    // Đo bề rộng bằng CHÍNH font của ô (đã trừ 0.5pt) — dùng biến tạm
    // trước khi tạo ô, tránh phụ thuộc thứ tự khai báo.
    // Vong 18 (Z4): font cua widget chua polish co the la PIXEL-size
    // (pointSizeF() = -1) → -1.5 khi tru — vang "QFont::setPointSizeF <= 0"
    // va QLabel wordWrap co the chet. Lay font co diem hop le.
    QFont efRow = lblType->font();
    if (efRow.pointSizeF() <= 0)
        efRow = m_commentsList ? m_commentsList->font() : QFont();
    if (efRow.pointSizeF() <= 0) efRow.setPointSizeF(9.0);
    efRow.setPointSizeF(efRow.pointSizeF() - 0.5);
    efRow.setPixelSize(13);   // DB-GD v6: chu noi dung the >= 13px (chuan than), truoc ~11px
    const QFontMetrics fmRow(efRow);
    const bool displayOnly = displayOnlyDecided;   // quyet dinh luc dung item (sizeHint da tinh theo no)
    // Dung LAI cho ca o va property (truoc do tach 2 lan o hai cho).
    const QString firstLine = displayOnly ? firstLineEllipsis(full) : full;

    QWidget* content = nullptr;
    QLineEdit* edit = nullptr;
    // DB-GD vong 6: chu thich cua phan mem khac KHONG co chu ⇒ khong dung o rong "No text" + o khoa
    // (nhin nhu bam duoc nhung khong lam gi, lap o moi the). Chi con dong loai + trang + nut xem.
    const bool emptyRO = full.isEmpty() && !a.isOwn;
    if (emptyRO) {
        // khong co o noi dung
    } else if (displayOnly) {
        // Vong 18 (Z4, loi 8 — gop y nghiem thu: "2 dong noi dung wrap thay vi
        // cat '…'"): hang CHI-HIEN-THI (da doc-only tu ban than: co '\n' hoac
        // qua dai) hien bang nhan wrap TOI DA 2 DONG — het chu bi cat som
        // ("-50…", "1200…"); bam vao hang van mo popup nhu cu (eventFilter).
        // DB-GD (R3): CUNG kieu o pill voi o sua — toi da 2 dong, dong cuoi cat "…" khi con nua;
        // mau theo QSS toan cuc (trPill) nen Toi/HC khong con chu vo hinh.
        auto* lbl = new QLabel(row);
        lbl->setWordWrap(true);
        lbl->setFixedHeight(kPillH2(efRow));   // 2 dong that + padding 3+3 + vien 1+1 (42 cung cat chu o 13px)
        lbl->setFont(efRow);
        lbl->setProperty("trPill", true);
        {
            const int vw = m_commentsList->viewport()->width();
            const int avail = qMax(120, (vw > 120 ? vw : 240) - 22 - 20);
            lbl->setText(wrapElideLines(full, QFontMetrics(efRow), avail, 2));
        }
        lbl->setTextInteractionFlags(Qt::NoTextInteraction);
        lbl->setCursor(Qt::PointingHandCursor);
        lbl->setProperty("trPage", a.pageIndex);
        lbl->setProperty("trIdx", a.indexInPage);
        lbl->setProperty("trOrig", full);
        lbl->setProperty("trOwn", a.isOwn);
        lbl->setProperty("trDisplayOnly", true);
        lbl->installEventFilter(this);
        lbl->setToolTip(full);
        if (!a.isOwn) {
            const QString why = QStringLiteral(
                "Annotation from other software — editing its text would no longer match the original drawing");
            lbl->setToolTip(full + QLatin1Char('\n') + why);
        }
        content = lbl;
    } else {
        edit = new QLineEdit(full, row);
        edit->setCursorPosition(0);   // hien DAU chu (QLineEdit mac dinh cuon toi cuoi)
        edit->setFixedHeight(24);
        edit->setFont(efRow);
        edit->setProperty("trPage", a.pageIndex);
        edit->setProperty("trIdx", a.indexInPage);
        edit->setProperty("trOrig", full);
        edit->setProperty("trFirstLine", full);
        edit->setProperty("trOwn", a.isOwn);   // 0927 L4: popup co sua duoc hay khong
        edit->installEventFilter(this);
        // Đề 7: tooltip của hàng hiện TOÀN VĂN (nhiều dòng).
        edit->setToolTip(full);
        if (!a.isOwn) {
            // 🔴 P0 (0921): chú thích của phần mềm khác — sửa /Contents qua ô này sẽ
            // làm lệch với /AP gốc (hai bản sự thật). Chỉ-đọc + nói rõ lý do.
            const QString why = QStringLiteral(
                "Annotation from other software — editing its text would no longer match the original drawing");
            edit->setReadOnly(true);
            // Vong 18 (Z4, loi 8): placeholder ngan + tac dung (co author thi
            // hien author) — "Read-only — from another …" lap o moi the bi cut.
            // my thuat 26/10: khong lo ID tho + chu "(read-only)" trong o trong giong input; o chi-doc
            // co bieu tuong khoa (tooltip giai thich) + QSS trReadOnly (khong vien, nen nhat).
            edit->setPlaceholderText(a.author.isEmpty() || a.author.toLongLong() != 0
                ? QStringLiteral("No text")
                : a.author);
            edit->setProperty("trReadOnly", true);
            edit->addAction(BrandTheme::iconColored(QStringLiteral("lock"), BrandTheme::toColor(BrandTheme::tokens().fgDim)), QLineEdit::TrailingPosition)
                ->setToolTip(QStringLiteral("Read-only — made in other software"));
            edit->setToolTip(full + QLatin1Char('\n') + why);
        } else {
            edit->setPlaceholderText(QStringLiteral("Add a comment…"));
            // DB11-01: placeholder doi mau do BrandTheme (PlaceholderFix, app-wide).
            edit->setClearButtonEnabled(true);
        }
        content = edit;
    }
    if (content) { outer->addSpacing(4); outer->addWidget(content); }
    outer->addSpacing(8);
    {   // DB-GD v6: ke chan manh giua cac the (nhip doc) — cung token vien
        auto* sep = new QFrame(row);
        sep->setFixedHeight(1);
        sep->setObjectName(QStringLiteral("cmtSep"));   // doi theme sau khi nap: ke phai doi mau theo (truoc: ke Sang con nguyen o Toi)
        sep->setStyleSheet(QStringLiteral("background:%1; border:none;").arg(BrandTheme::qssColor(BrandTheme::tokens().border)));
        outer->addWidget(sep);
    }

    const int pg = a.pageIndex, ix = a.indexInPage;
    const bool canEdit = a.isOwn;

    // 🔴 Đề 3: nút "⤢" cuối mỗi hàng — CHỈ với chú thích CỦA TA. Chú thích
    // của phần mềm khác KHÔNG có nút sửa (đề 6); nó mở popup CHỈ ĐỌC để đọc
    // đủ chữ, nút OK tắt.
    QPushButton* expand = new QPushButton(row);
    // 0927 LUOT 5 (LOI 1): ICON VE BANG QPAINTER, khong dung ky tu Unicode
    // "\u2922" (Win10 thieu glyph => o vuong trong). Giu ten ky tu cu trong
    // property de probe -sidebar-edit-probe cua LƯỢT 4 van khop nut.
    // Vong 18 (Z4, loi 8): text van giu de probeOpenCommentPopup(byButton) khop,
    // nhung to TRANSPARENT — glyph thieu font ("ˣ") khong con hien dang len the.
    expand->setText(QString::fromUtf8("\xE2\xA4\xA2"));
    expand->setIcon(BrandTheme::icon(QStringLiteral("maximize-2")));   // R3: Lucide, cung bo voi rail
    // B5 (Z4, GOP_Y vong 15 muc 7): nut mo rong 24x24 (truoc 18x18 — vo va dap
    // len nhan "p.2"), icon 14, bo ky tu Unicode thay bang icon ve (giu text
    // property de probe cu van khop).
    expand->setIconSize(QSize(14, 14));
    expand->setFixedSize(24, 24);
    expand->setFocusPolicy(Qt::NoFocus);
    expand->setToolTip(canEdit
        ? QStringLiteral("Open a larger editor (multi-line)")
        : QStringLiteral("Show full text (read-only — annotation from other software)"));
    expand->setProperty("trPage", a.pageIndex);
    expand->setProperty("trIdx", a.indexInPage);
    expand->setProperty("trExpand", true);
    // Vong 2: vien cua nut cung lay token (hard-code 666 cung bi mo tren
    // nen sang) — cung kieu voi cac QSS khac cua panel.
    expand->setFlat(true);
    expand->setCursor(Qt::PointingHandCursor);
    expand->setStyleSheet(
        QStringLiteral(
            "QPushButton { background:transparent; border:none; border-radius:8px; color:transparent; padding:0 0 0 10px; }"   // icon lech phai 5px: mui ten thang cot voi icon khoa trong chip
            "QPushButton:hover { background:%1; }")
            .arg(m_dark ? darkHC().border : lightHC().border));
    lay->addWidget(expand, 0);
    if (emptyRO) {   // khong co chu de xem ⇒ nut vo nghia: giu cho (can le) nhung an icon
        expand->setIcon(QIcon());
        expand->setEnabled(false);
        expand->setToolTip(QString());
        expand->hide();
        lay->addSpacing(27);   // giu cho nut mo rong (24 + khoang 4; QSpacerItem la "empty" nen Qt khong tu them khoang cach): chip "p.N" thang cot voi cac hang co nut (db opus; truoc: tra 24px cho nhan loai)
    }
    connect(expand, &QPushButton::clicked, this, [this, row, pg, ix, canEdit] {
        openCommentPopup(row, pg, ix, canEdit);
    });

    if (canEdit && !displayOnly) {
        // Đường SỬA TẠI CHỖ cũ — chỉ mở khi ô KHÔNG nhiều dòng/nhẹp ⇒ không
        // bao giờ lưu chuỗi đã mất xuống dòng (nguy cơ mất dữ liệu đã bị chặn).
        connect(edit, &QLineEdit::editingFinished, this, [this, pg, ix] {
            auto* senderEdit = qobject_cast<QLineEdit*>(sender());
            if (!senderEdit) return;
            QString orig = senderEdit->property("trOrig").toString();
            QString txt = senderEdit->text();
            if (txt == orig) return;
            QTimer::singleShot(0, this, [this, pg, ix, txt] {
                emit commentTextEdited(pg, ix, txt);
            });
        });
    } else {
        // Đề 2: bấm vào ô (hoặc Enter/F2 khi hàng đang chọn) ⇒ mở popup.
        // Ô readOnly nên không có editingFinished ⇒ không mất dữ liệu.
        // Bam vao o: eventFilter bat MouseButtonPress (ben tren).
    }

    m_commentsList->setItemWidget(item, row);
}

void ThumbnailPanel::setComments(const QList<AnnotInfo>& comments) {
    if (!m_commentsList) return;
    qDebug().noquote() << "[comments] setComments n=" << comments.size();
    QElapsedTimer tmAll; tmAll.start();
    // UX_THAT v137: moi markup (them/sua/xoa/undo) goi lai ham nay; dung lai ca 258 hang + 13 widget hang nhin thay ~90 ms (Windows) tren
    // luong UI. Nay giu item + widget cua cac hang khong doi (chung dau/cuoi), chi thay doan giua. Danh sach dang la "Loading…"/man trong
    // (khong khop m_cmtRows) thi van clear() nhu cu.
    bool reuse = !m_cmtRows.isEmpty() && m_commentsList->count() == m_cmtRows.size();
    for (int i = 0; reuse && i < m_commentsList->count(); ++i)
        if (!m_commentsList->item(i)->data(Qt::UserRole + 3).isValid()) reuse = false;
    if (!reuse) {
        clearCommentsList(m_commentsList);   // TR-RC3: xoá CẢ widget từng hàng (clear() trần để rò)
        m_cmtRows.clear();
    }
    const qint64 msClear = tmAll.elapsed();
    m_commentsList->setMaximumHeight(QWIDGETSIZE_MAX);
    // Hieu nang (kiem Windows T4 27/10, muc 6.3): dung 257 hang x ~6 widget + QSS mot lan = 1,1-1,2 s tren luong giao dien
    // (Linux 0,55 s), goi 2 lan moi lan ve markup. Nay dung ITEM + sizeHint ngay (count()/cuon/chieu cao giu nguyen), con
    // widget hang chi dung cho hang dang nhin thay (+1 man hinh moi phia) — xem realizeComments(); cuon/doi kich thuoc thi dung them.
    QFont efRow;
    {   // font y het cach hang tu dung: nhan loai chua polish, lui ve font cua list
        QLabel probeLbl(m_commentsList);
        efRow = probeLbl.font();
    }
    if (efRow.pointSizeF() <= 0)
        efRow = m_commentsList->font();
    if (efRow.pointSizeF() <= 0) efRow.setPointSizeF(9.0);
    efRow.setPointSizeF(efRow.pointSizeF() - 0.5);
    efRow.setPixelSize(13);   // DB-GD v6: chu noi dung the >= 13px (chuan than), truoc ~11px
    const QFontMetrics fmRow(efRow);
    const int cmtVw = m_commentsList->viewport()->width();
    constexpr int kHdrH = 24;
    struct NewRow { CmtRow r; int hint; };
    QVector<NewRow> nr;
    nr.reserve(comments.size());
    for (const AnnotInfo& a : comments) {
        // GOP_Y vong 3 L2: Widget (truong chu ky so) khong phai binh luan — chu ky co panel Signatures rieng o rail.
        if (a.type.compare(QLatin1String("Widget"), Qt::CaseInsensitive) == 0)
            continue;
        // Quy tac 2 che do theo NOI DUNG (0927 LUOT 4): co '\n' HOAC dai hon be rong o => CHI-HIEN-THI (tranh luu lai chuoi mat xuong dong).
        // db opus dot 22: nguong theo be rong THAT cua cot (o nhap + nut xoa/khoa an ~62px).
        const QString& full = a.text;
        const bool hasNewline = full.contains(QLatin1Char('\n'));
        const bool tooWide = !hasNewline && (fmRow.horizontalAdvance(full) > qMax(100, (cmtVw > 120 ? cmtVw : 240) - 62));
        const bool displayOnly = hasNewline || tooWide;
        const bool emptyRO = full.isEmpty() && !a.isOwn;
        // Vong 18 (Z4, loi 8): hang NHAN 2 dong cao hon hang o nhap (34 thay 24) — sizeHint theo loai hang.
        nr.push_back({{a, displayOnly}, 8 + kHdrH + 8 + 1 + (emptyRO ? 0 : 4 + (displayOnly ? kPillH2(efRow) : 24))});
    }
    {   // thay doan giua [p, nOld-s) bang [p, nNew-s); hang chung dau/cuoi giu nguyen item + widget (reuse=false: m_cmtRows rong => thay het)
        auto same = [](const CmtRow& o, const CmtRow& n) {
            return o.displayOnly == n.displayOnly && o.a.pageIndex == n.a.pageIndex && o.a.indexInPage == n.a.indexInPage
                && o.a.isOwn == n.a.isOwn && o.a.type == n.a.type && o.a.text == n.a.text && o.a.author == n.a.author;
        };
        const int nOld = m_cmtRows.size(), nNew = nr.size();
        int p = 0, sfx = 0;
        while (p < nOld && p < nNew && same(m_cmtRows[p], nr[p].r)) ++p;
        while (sfx < nOld - p && sfx < nNew - p && same(m_cmtRows[nOld - 1 - sfx], nr[nNew - 1 - sfx].r)) ++sfx;
        for (int i = nOld - sfx - 1; i >= p; --i) {
            QListWidgetItem* old = m_commentsList->item(i);
            dropItemWidget(m_commentsList, old);   // TR-RC3: widget hàng không tự chết theo item
            delete m_commentsList->takeItem(i);
        }
        for (int j = p; j < nNew - sfx; ++j) {
            auto* item = new QListWidgetItem;
            item->setData(Qt::UserRole, nr[j].r.a.pageIndex);
            item->setData(Qt::UserRole + 1, nr[j].r.a.indexInPage);
            item->setSizeHint(QSize(0, nr[j].hint));
            m_commentsList->insertItem(j, item);
        }
        for (int j = 0; j < nNew; ++j) {   // chi so hang cho dung widget (setData bo qua neu gia tri khong doi)
            m_commentsList->item(j)->setData(Qt::UserRole + 3, j);
            m_commentsList->item(j)->setData(Qt::UserRole + 1, nr[j].r.a.indexInPage);
        }
        m_cmtRows.clear();
        for (const NewRow& n : nr) m_cmtRows.push_back(n.r);
    }
    // UX_THAT v136: moi lan them/sua/xoa/undo markup dung lai ca danh sach (258 hang) ~100-140 ms tren luong UI (J5: OK 272, Ctrl+S 280 ms).
    // Chi dung dung hang dang nhin thay NGAY; phan dem 1/3 man hinh moi phia dung dan, moi nhat 20 ms/lan (cuon van dung them nhu cu).
    const qint64 msItems = tmAll.elapsed();
    realizeComments(false, 0);
    QTimer::singleShot(10, this, [this] { realizeComments(false, -1, 20); });
    qDebug().noquote() << "[comments] setComments xong ms=" << tmAll.elapsed() << "hang=" << m_commentsList->count()
                       << "(clear" << msClear << "items" << msItems - msClear << "realize" << tmAll.elapsed() - msItems << ")";
    if (m_commentsHint)   // DB-GD v9: dau panel co SO LUONG (thong tin that, cung giong voi so do mono) thay vi chi huong dan
        m_commentsHint->setText(m_commentsList->count() > 0
            ? QStringLiteral("%1 item%2 \u00B7 click to jump").arg(m_commentsList->count()).arg(m_commentsList->count() == 1 ? "" : "s")
            : QStringLiteral("0 items"));   // 0 muc thi "click to jump" thua
    if (m_commentsList->count() == 0) {
        // DB-01 + db opus: man trong = MOT khoi icon + tieu de + huong dan, can giua doc/ngang trong panel (khong don dau).
        // Hang dung chieu cao viewport (fitEmptyCommentsItem theo Resize) nen van la 1 hang cua list (probe/count giu nguyen).
        auto* item = new QListWidgetItem(m_commentsList);
        item->setFlags(Qt::NoItemFlags);
        item->setData(Qt::UserRole + 2, true);
        auto* empty = new QWidget;
        auto* el = new QVBoxLayout(empty);
        el->setContentsMargins(6, 0, 6, 0);
        el->setSpacing(0);
        auto* badge = new QLabel(empty);
        badge->setProperty("trBadge", true);
        badge->setFixedSize(56, 56);
        badge->setAlignment(Qt::AlignCenter);
        badge->setPixmap(BrandTheme::iconColored(QStringLiteral("message-square"),
                                                 BrandTheme::toColor(BrandTheme::tokens().cTxt)).pixmap(26, 26));
        auto* ttl = new QLabel(QStringLiteral("No comments yet"), empty);
        ttl->setAlignment(Qt::AlignHCenter);
        ttl->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px;").arg(BrandTheme::dispFamily()));
        auto* dsc = new QLabel(QStringLiteral("Open the Comment bar,\ndraw on the page."), empty);
        dsc->setProperty("trDim", true);
        dsc->setWordWrap(true);
        dsc->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
        el->addStretch(5);   // tam quang hoc nhinh hon tam hinh hoc mot chut
        el->addWidget(badge, 0, Qt::AlignHCenter);
        el->addSpacing(14);
        el->addWidget(ttl);
        el->addSpacing(6);
        el->addWidget(dsc);
        el->addStretch(6);
        m_commentsList->setItemWidget(item, empty);
        fitEmptyCommentsItem(m_commentsList);
    } else {   // dot 23: it muc thi khung om sat noi dung (khong de o vien rong thuot xuong day panel); nhieu muc thi cuon nhu cu
        int h = 2 + 4;
        for (int i = 0; i < m_commentsList->count(); ++i) h += m_commentsList->item(i)->sizeHint().height();
        m_commentsList->setMaximumHeight(h);
    }
}

// Dung widget cho hang dang (sap) nhin thay; all=true: dung het (probe, doi theme). Hang da co widget thi bo qua.
void ThumbnailPanel::realizeComments(bool all, int padOverride, int budgetMs) {
    if (!m_commentsList || m_cmtRows.isEmpty() || m_realizing) return;
    m_realizing = true;
    QElapsedTimer budget; budget.start();
    bool cut = false;
    const QRect vp = m_commentsList->viewport()->rect();
    const int pad = padOverride >= 0 ? padOverride : qMax(vp.height() / 3, 120);   // 1/3 man hinh moi phia (1027/6.3: dung moi hang ~6 ms Windows; cuon dung them)
    bool any = false;
    const int n = m_commentsList->count();
    for (int i = 0; i < n; ++i) {
        QListWidgetItem* it = m_commentsList->item(i);
        const QVariant ix = it->data(Qt::UserRole + 3);
        if (!ix.isValid() || m_commentsList->itemWidget(it)) continue;
        if (!all) {
            if (vp.height() < 20) break;   // chua hien (panel dong): doi Show/Resize
            const QRect r = m_commentsList->visualItemRect(it);
            if (r.bottom() < vp.top() - pad) continue;
            if (r.top() > vp.bottom() + pad) break;
        }
        const int k = ix.toInt();
        if (k < 0 || k >= m_cmtRows.size()) continue;
        buildCommentRow(it, m_cmtRows[k].a, m_cmtRows[k].displayOnly);
        any = true;
        if (budgetMs > 0 && budget.elapsed() > budgetMs) { cut = true; break; }   // cat theo thoi gian; hang con thieu dung o luot sau
    }
    m_realizing = false;
    if (cut) QTimer::singleShot(10, this, [this, budgetMs] { realizeComments(false, -1, budgetMs); });
    if (any) updateCommentsFade(m_commentsList);
}

// 0927 LƯỢT 4 (VIỆC A) — dòng đầu + '…' cho ô chỉ-hiển-thị.
static QString firstLineEllipsis(const QString& full) {
    const int nl = full.indexOf(QLatin1Char('\n'));
    const QString first = (nl >= 0) ? full.left(nl) : full;
    return first + QString::fromUtf8("\xE2\x80\xA6");  // …
}

// 🔴 0927 LƯỢT 4 (VIỆC A đề 4) — POPUP = DÙNG LẠI NoteInputDialog ở chế độ
// nhiều dòng (QPlainTextEdit, Enter xuống dòng, Ctrl+Enter OK, Esc huỷ).
// KHÔNG viết hộp thứ hai. parent = chính panel (không phải hàng) để popup không
// bị xoá khi list dựng lại; neo NGAY DƯỚI hàng, neo trong màn hình.
void ThumbnailPanel::openCommentPopup(QWidget* row, int page, int indexInPage, bool editable) {
    if (!m_commentsList || !row) return;
    if (m_cmtPopup) { m_cmtPopup->close(); m_cmtPopup = nullptr; m_cmtPopupEdit = nullptr; }

    // Lấy NỘI DUNG GỐC (không phải chuỗi đã cắt '…' của ô chỉ-hiển-thị).
    // Hang chi-hien-thi (text dai/nhieu dong) la QLabel, khong phai QLineEdit: tim moi widget co trOrig.
    QString full;
    for (auto* w : row->findChildren<QWidget*>())
        if (w->property("trOrig").isValid()) { full = w->property("trOrig").toString(); break; }

    // 🔴 0927 LUOT 6 / VIEC 2: popup sidebar lay CUNG theme dang chay
    // cua app (m_dark do setDarkMode() gan) — giong het hop nhap cua MainWindow,
    // khong con ep nen TOI. Khong mo cua so thu hai.
    auto* dlg = new NoteInputDialog(full, m_commentsPanel, /*singleLine=*/false, m_dark);
    m_cmtPopup = dlg;
    dlg->setWindowTitle(editable ? QStringLiteral("Edit comment") : QStringLiteral("Comment"));
    dlg->setMinimumWidth(360);
    // 🔴 0927 LUOT 5 (LOI 3): giu page/index de probe lay duoc toa do hang.
    dlg->setProperty("trPopupPage", page);
    dlg->setProperty("trPopupIdx", indexInPage);

    m_cmtPopupEdit = dlg->findChild<QPlainTextEdit*>();
    if (m_cmtPopupEdit) {
        // 🔴 Đề 6: popup CHỈ ĐỌC cho chú thích của phần mềm khác ⇒ tắt nút OK
        // (không cho ghi đè /Contents của họ). Esc/Cancel vẫn đóng được.
        m_cmtPopupEdit->setReadOnly(!editable);
        if (auto* bb = dlg->findChild<QDialogButtonBox*>()) {
            if (auto* ok = bb->button(QDialogButtonBox::Ok)) {
                ok->setEnabled(editable);
                if (!editable) ok->setToolTip(QStringLiteral(
                    "Annotation from other software — can't be edited"));
            }
        }
        // Đề 4: cao 4–14 dòng theo nội dung, quá thì cuộn (QPlainTextEdit tự
        // cuộn khi vượt số dòng hiển thị).
        const int lines = qBound(1, m_cmtPopupEdit->document()->blockCount(), 14);
        const int lh = qMax(1, m_cmtPopupEdit->fontMetrics().lineSpacing());
        m_cmtPopupEdit->setFixedHeight(qBound(4, lines, 14) * lh + 12);
        m_cmtPopupEdit->setFocus();
    }

    // Neo NGAY DƯỚI hàng; nằm ngoài màn hình ⇒ đẩy vào trong.
    const QPoint anchor = row->mapToGlobal(QPoint(0, row->height()));
    if (QScreen* scr = QApplication::screenAt(anchor)) {
        const QRect avail = scr->availableGeometry();
        QSize sz = dlg->sizeHint();
        sz.setWidth(qMax(360, sz.width()));
        int x = anchor.x();
        int y = anchor.y();
        if (x + sz.width() > avail.right())  x = avail.right() - sz.width();
        if (y + sz.height() > avail.bottom()) y = avail.top();
        if (x < avail.left()) x = avail.left();
        if (y < avail.top()) y = avail.top();
        dlg->move(x, y);
    }

    // Đề 5: OK ⇒ emit commentTextEdited với chuỗi GIỮ NGUYÊN '\n' ⇒ đi đúng
    // đường sửa hiện có (/Contents '\r' + /AP nhiều dòng). Huỷ ⇒ không đổi gì.
    if (editable) {
        connect(dlg, &QDialog::accepted, this, [this, page, indexInPage, full] {
            // Khong ghi lai khi nguoi dung khong sua (khong bao gio de chuoi cu bi doi/rong ngoai y muon).
            if (m_cmtPopupEdit && m_cmtPopupEdit->toPlainText() != full)
                emit commentTextEdited(page, indexInPage, m_cmtPopupEdit->toPlainText());
        });
    }
    connect(dlg, &QDialog::finished, this, [this] {
        // Giải phóng con trỏ TRƯỚC khi dialog tự xoá.
        QDialog* d = m_cmtPopup;
        m_cmtPopup = nullptr;
        m_cmtPopupEdit = nullptr;
        if (d) d->deleteLater();
    });

    dlg->show();                       // không exec(): sidebar phải tương tác được
    dlg->raise();
    dlg->activateWindow();
}

void ThumbnailPanel::closeCommentPopup() {
    if (m_cmtPopup) { m_cmtPopup->close(); m_cmtPopup = nullptr; }
    m_cmtPopupEdit = nullptr;
}

void ThumbnailPanel::setCommentsLoading(bool loading) {
    if (!m_commentsList) return;
    clearCommentsList(m_commentsList);   // TR-RC3: kèm widget từng hàng
    m_cmtRows.clear();
    m_commentsList->setMaximumHeight(QWIDGETSIZE_MAX);
    if (loading) {
        auto* item = new QListWidgetItem(QStringLiteral("Loading comments\u2026"), m_commentsList);
        item->setFlags(Qt::NoItemFlags);
    }
}

void ThumbnailPanel::setCommentsProgress(int scanned, int total) {
    if (!m_commentsList) return;
    if (m_commentsList->count() == 1) {
        auto* item = m_commentsList->item(0);
        if (item && item->flags() == Qt::NoItemFlags)
            item->setText(QStringLiteral("Scanning comments\u2026 %1/%2").arg(scanned).arg(total));
    }
}

void ThumbnailPanel::setAnnotMgr(AnnotationManager* mgr, int pageCount) {
    m_annotMgr   = mgr;
    m_annotPages = pageCount;
}

void ThumbnailPanel::selectCommentFor(int pageIndex, int annotIndex) {
    if (!m_commentsList) return;
    QSignalBlocker blocker(m_commentsList);
    for (int i = 0; i < m_commentsList->count(); ++i) {
        auto* item = m_commentsList->item(i);
        if (item && item->data(Qt::UserRole).toInt() == pageIndex &&
            item->data(Qt::UserRole + 1).toInt() == annotIndex) {
            selectTab(2);
            m_commentsList->setCurrentItem(item);
            m_commentsList->scrollToItem(item);
            qDebug().noquote() << "[comments] sync PDF→list page=" << pageIndex << "idx=" << annotIndex << "found=1";
            return;
        }
    }
    m_commentsList->clearSelection();
    qDebug().noquote() << "[comments] sync PDF→list page=" << pageIndex << "idx=" << annotIndex << "found=0";
}

// O8 self-test: đếm ô sidebar đã có ảnh nhỏ (chỉ đọc).
int ThumbnailPanel::debugIconCount() const {
    if (!m_list) return 0;
    int n = 0;
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i) && !m_list->item(i)->icon().isNull()) ++n;
    return n;
}

QList<int> ThumbnailPanel::debugVisibleRows() const {
    QList<int> rows;
    if (!m_list || !m_list->isVisible()) return rows;
    const QRect vp = m_list->viewport()->rect();
    for (int r = 0; r < m_list->count(); ++r)
        if (m_list->visualItemRect(m_list->item(r)).intersects(vp)) rows.append(r);
    return rows;
}

// 🔍 0927 LƯỢT 4 (VIỆC C) — probe đọc trạng thái ô sửa chú thích.
// CHỈ đọc; KHÔNG tự khai "đạt" thay người chấm.
int ThumbnailPanel::probeCommentRowCount() const {
    return m_commentsList ? m_commentsList->count() : -1;
}

ThumbnailPanel::CommentRowProbe ThumbnailPanel::probeCommentRow(int page, int indexInPage,
                                                                int row) const {
    CommentRowProbe r;
    if (!m_commentsList) return r;
    const_cast<ThumbnailPanel*>(this)->realizeComments(true);
    if (row < 0) {
        row = 0;
        for (int i = 0; i < m_commentsList->count(); ++i) {
            auto* it = m_commentsList->item(i);
            if (it && it->data(Qt::UserRole).toInt() == page
                && it->data(Qt::UserRole + 1).toInt() == indexInPage) { row = i; break; }
        }
    }
    auto* it = m_commentsList->item(row);
    if (!it) return r;
    QWidget* w = m_commentsList->itemWidget(it);
    if (!w) return r;
    r.exists = true;
    r.page = it->data(Qt::UserRole).toInt();
    r.indexInPage = it->data(Qt::UserRole + 1).toInt();
    if (auto* le = w->findChild<QLineEdit*>()) {
        r.hasEdit = true;
        r.text = le->text();
        r.editableInPlace = !le->isReadOnly();
        r.displayOnly = le->isReadOnly();
        r.tooltipHasAllText = (le->toolTip() == le->property("trOrig").toString());
        r.isOwn = le->property("trOwn").toBool();
    } else {
        // Vong 18 (Z4, loi 8): hang chi-hien-thi gio la nhan wrap 2 dong (khong con
        // QLineEdit) — probe van bao dung trang thai de harness cu doc duoc.
        for (auto* lb : w->findChildren<QLabel*>()) {
            if (!lb->property("trDisplayOnly").toBool()) continue;
            r.hasEdit = true;
            r.text = lb->text();
            r.editableInPlace = false;
            r.displayOnly = true;
            r.tooltipHasAllText = lb->toolTip().startsWith(lb->property("trOrig").toString());
            r.isOwn = lb->property("trOwn").toBool();
            break;
        }
    }
    for (auto* b : w->findChildren<QPushButton*>())
        if (b->property("trExpand").toBool()) { r.hasExpandBtn = true; break; }
    if (m_cmtPopupEdit) {
        r.popupLines = m_cmtPopupEdit->document()->blockCount();
        if (auto* bb = m_cmtPopup->findChild<QDialogButtonBox*>())
            if (auto* ok = bb->button(QDialogButtonBox::Ok))
                r.popupOkEnabled = ok->isEnabled();
    }
    return r;
}

bool ThumbnailPanel::probeOpenCommentPopup(int page, int indexInPage, int row,
                                           const QString& byButton) {
    if (!m_commentsList) return false;
    realizeComments(true);
    if (row < 0) {
        row = 0;
        for (int i = 0; i < m_commentsList->count(); ++i) {
            auto* it = m_commentsList->item(i);
            if (it && it->data(Qt::UserRole).toInt() == page
                && it->data(Qt::UserRole + 1).toInt() == indexInPage) { row = i; break; }
        }
    }
    auto* it = m_commentsList->item(row);
    if (!it) return false;
    QWidget* w = m_commentsList->itemWidget(it);
    if (!w) return false;

    // ĐÚNG ĐƯỜNG: click giả lập = QPushButton::click() (phát tín hiệu clicked y
    // như người dùng bấm chuột) hoặc bắn QKeyEvent y như bàn phím.
    if (!byButton.isEmpty()) {
        for (auto* b : w->findChildren<QPushButton*>()) {
            if (!b->property("trExpand").toBool()) continue;
            if (b->text() == byButton) { b->click(); return m_cmtPopup != nullptr; }
        }
        return false;
    }
    auto* le = w->findChild<QLineEdit*>();
    if (!le) return false;
    const int key = (byButton == QLatin1String("F2")) ? Qt::Key_F2 : Qt::Key_Return;
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(le, &press);
    QKeyEvent rel(QEvent::KeyRelease, key, Qt::NoModifier);
    QApplication::sendEvent(le, &rel);
    return m_cmtPopup != nullptr;
}

// 🔴 0927 LUOT 5 (LOI 3) - lay toa do popup + hang de harness in ra.
// rowGlobal: tim hang tuong ung trong danh sach theo page/indexInPage ma
// popup dang mo; dung hien trang thi -1 de -1.
bool ThumbnailPanel::probePopupGeometry(QRect* popupGlobal, QRect* rowGlobal) const {
    if (popupGlobal) *popupGlobal = QRect();
    if (rowGlobal)   *rowGlobal   = QRect();
    if (!m_cmtPopup) return false;
    const_cast<ThumbnailPanel*>(this)->realizeComments(true);
    if (popupGlobal) *popupGlobal = m_cmtPopup->geometry();
    if (rowGlobal && m_commentsList) {
        const QVariant vp = m_cmtPopup->property("trPopupPage");
        const QVariant vi = m_cmtPopup->property("trPopupIdx");
        if (vp.isValid() && vi.isValid()) {
            for (int i = 0; i < m_commentsList->count(); ++i) {
                auto* it = m_commentsList->item(i);
                if (!it || it->data(Qt::UserRole).toInt() != vp.toInt()) continue;
                if (it->data(Qt::UserRole + 1).toInt() != vi.toInt()) continue;
                if (QWidget* rw = m_commentsList->itemWidget(it)) {
                    *rowGlobal = QRect(rw->mapToGlobal(QPoint(0, 0)), rw->size());
                    break;
                }
            }
        }
    }
    return true;
}

void ThumbnailPanel::closeCommentPopupIfOpen() { closeCommentPopup(); }

bool ThumbnailPanel::probeSetPopupTextAndAccept(const QString& text) {
    if (!m_cmtPopup || !m_cmtPopupEdit) return false;
    m_cmtPopupEdit->setPlainText(text);
    if (!m_cmtPopupEdit->isReadOnly())
        m_cmtPopup->accept();          // đúng đường OK của hộp
    else
        m_cmtPopup->reject();
    return true;
}

// Menu chuot phai cua mot hang Comments (dung chung cho chuot that va selftest).
// Tra ve menu moi (chua hien); Delete -> commentDeleteRequested cua dung hang do. Nguoi goi giai phong (deleteLater).
QMenu* ThumbnailPanel::buildCommentRowMenu(int row) {
    if (!m_commentsList || row < 0 || row >= m_commentsList->count()) return nullptr;
    QListWidgetItem* it = m_commentsList->item(row);
    if (!it) return nullptr;
    m_commentsList->setCurrentItem(it);
    const int page = it->data(Qt::UserRole).toInt();
    const int idx = it->data(Qt::UserRole + 1).toInt();
    auto* menu = new QMenu(this);
    QAction* del = menu->addAction(QStringLiteral("Delete"));
    connect(del, &QAction::triggered, this, [this, page, idx] { emit commentDeleteRequested(page, idx); });
    return menu;
}

void ThumbnailPanel::showCommentRowMenu(const QPoint& pos) {
    if (!m_commentsList) return;
    QListWidgetItem* it = m_commentsList->itemAt(pos);
    if (!it) return;
    QMenu* menu = buildCommentRowMenu(m_commentsList->row(it));
    if (!menu) return;
    menu->exec(m_commentsList->viewport()->mapToGlobal(pos));
    menu->deleteLater();
}

bool ThumbnailPanel::eventFilter(QObject* o, QEvent* e) {
    if (m_commentsList && o == m_commentsList
        && (e->type() == QEvent::ShortcutOverride || e->type() == QEvent::KeyPress)) {
        auto* ke = static_cast<QKeyEvent*>(e);
        QListWidgetItem* it = m_commentsList->currentItem();
        if (ke->key() == Qt::Key_Delete && it && !(ke->modifiers() & ~Qt::KeypadModifier)) {
            // ShortcutOverride: nhan phim Delete ve hang comment (khong de cua so xoa markup dang chon).
            if (e->type() == QEvent::ShortcutOverride) { e->accept(); return true; }
            emit commentDeleteRequested(it->data(Qt::UserRole).toInt(), it->data(Qt::UserRole + 1).toInt());
            return true;
        }
    }
    if (o == m_list && e->type() == QEvent::Show)
        QTimer::singleShot(0, this, [this] { requestVisibleThumbnails(); });
    if (m_commentsList && o == m_commentsList->viewport() && (e->type() == QEvent::Resize || e->type() == QEvent::Show)) {
        if (e->type() == QEvent::Resize) fitEmptyCommentsItem(m_commentsList);
        QTimer::singleShot(0, this, [this] { realizeComments(); });   // hang vua lo ra (panel moi mo / doi kich thuoc) can widget
        updateCommentsFade(m_commentsList);
    }
    // DB-01: can giua cot thumbnail trong panel (IconMode xep tu mep trai) bang padding trai.
    // Owner 02/11 (VAN khi keo sidebar trai, tep 350 to): setStyleSheet DONG BO trong Resize cua chinh m_list sinh Resize long
    // nhau, ma "avail" lai do bang viewport (dang chiu padding vua doi) => de quy den tran stack (dmp: eventFilter +0x1ab, ~165 vong).
    // Nay: be rong kha dung tinh tu m_list->width() (khong phu thuoc padding) va setStyleSheet DEFER, gop 1 lan.
    if (o == m_list && e->type() == QEvent::Resize) {
        const int cell = 125 + 2 * m_list->spacing();
        QScrollBar* vsb = m_list->verticalScrollBar();
        const int avail = m_list->width() - (vsb && vsb->isVisible() ? vsb->width() : 0);
        const int cols = qMax(1, avail / cell);
        const int pad = qMax(0, (avail - cols * cell) / 2);
        if (pad != m_listPadLeft) {
            m_listPadLeft = pad;
            if (!m_listPadPending) {
                m_listPadPending = true;
                QTimer::singleShot(0, this, [this] {
                    m_listPadPending = false;
                    m_list->setStyleSheet(QStringLiteral("QListWidget { padding-left:%1px; border:none; border-radius:0; }").arg(m_listPadLeft));
                });
            }
        }
    }
    // DB-GD (R3): o chi-hien-thi cat toi da 2 dong THEO BE RONG THAT (khi sidebar doi rong).
    if (e->type() == QEvent::Resize)
        if (auto* pl = qobject_cast<QLabel*>(o); pl && pl->property("trPill").toBool() && pl->property("trDisplayOnly").toBool()) {
            const QString shown = wrapElideLines(pl->property("trOrig").toString(), QFontMetrics(pl->font()),
                                                 qMax(60, pl->width() - 20), 2);
            if (pl->text() != shown) pl->setText(shown);
        }
    auto* le = qobject_cast<QLineEdit*>(o);
    if (le) {
        // 0927 LUOT 5 (LOI 2): be rong o chay theo sidebar -> cat lai cho vua.
        if (e->type() == QEvent::Resize) applyRowElide(le);        const int pg = le->property("trPage").toInt();
        const int ix = le->property("trIdx").toInt();
        if (e->type() == QEvent::FocusIn) {
            if (m_commentsList) {
                for (int i = 0; i < m_commentsList->count(); ++i) {
                    auto* it = m_commentsList->item(i);
                    if (it && it->data(Qt::UserRole).toInt() == pg &&
                        it->data(Qt::UserRole + 1).toInt() == ix) {
                        if (m_commentsList->currentItem() != it)
                            m_commentsList->setCurrentItem(it);
                        break;
                    }
                }
            }
        }
        // 🔴 0927 LUOT 4 (VIEC A de 2): o CHI-HIEN-THI (readOnly) —
        // bam vao hoac Enter/F2 = mo popup. Đuong cua nguoi dung: phai
        // chuyen sang chinh no bang chuot hay phim, khong phai ngoi rat ba lenh.
        // o sua TAI CHO (readOnly=false) thi bo qua — gõ tay theo duong cu.
        if (le->isReadOnly()) {
            if (e->type() == QEvent::MouseButtonPress) {
                if (auto* w = le->parentWidget())
                    openCommentPopup(w, pg, ix, /*editable=*/le->property("trOwn").toBool());
                return true;
            }
            if (e->type() == QEvent::KeyPress) {
                auto* ke = static_cast<QKeyEvent*>(e);
                if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter ||
                    ke->key() == Qt::Key_F2) {
                    if (auto* w = le->parentWidget())
                        openCommentPopup(w, pg, ix, /*editable=*/le->property("trOwn").toBool());
                    return true;
                }
            }
        }
    }
    // Vong 18 (Z4, loi 8): hang chi-hien-thi la NHAN (wrap 2 dong) — bam vao van
    // mo popup (doc/see full text) giong duong o chi-doc cua QLineEdit truoc day.
    if (auto* lb = qobject_cast<QLabel*>(o); lb && lb->property("trDisplayOnly").toBool()) {
        if (e->type() == QEvent::MouseButtonPress) {
            const int pg = lb->property("trPage").toInt();
            const int ix = lb->property("trIdx").toInt();
            if (auto* w = lb->parentWidget())
                openCommentPopup(w, pg, ix, /*editable=*/lb->property("trOwn").toBool());
            return true;
        }
    }
    return QWidget::eventFilter(o, e);
}

// ── GIAO-DIEN-ADOBE §4.3 (vong 42): nguon chan ly chung cho thanh Comment inline ──
// Moi setter chi DAT lai widget tuong ung cua khoi "Markup style": luong tin hieu
// currentIndexChanged/click + emitStyle cu chay dung nhu khi nguoi dung thao tac
// truc tiep, nen AnnotStyle ben MainWindow khong co duong thu hai.
void ThumbnailPanel::setAnnotColor(const QColor& c) {
    if (!c.isValid() || c == m_annColor) return;
    m_annColor = c;
    updateColorBtnStyle();
    emit annotStyleChanged(m_annColor, m_annWidth, m_annFill, m_annFillOpacity, m_annFontSize);
}

void ThumbnailPanel::setAnnotWidth(double w) {
    if (!m_sizeCombo || m_sizeIsFont) return;   // cong cu Text: combo la co chu (pt), khong phai do rong net
    static const double kVals[] = { 1,2,3,4,5,6,8,10,12,16,20,24 };
    int best = 0;
    for (int i = 0; i < 12; ++i)
        if (qAbs(kVals[i] - w) < qAbs(kVals[best] - w)) best = i;
    if (m_sizeCombo->currentIndex() != best) m_sizeCombo->setCurrentIndex(best);
}

void ThumbnailPanel::setAnnotFillOpacity(int pct) {
    if (!m_fillOpacityCombo) return;
    const int idx = (pct <= 25) ? 0 : (pct <= 50) ? 1 : (pct <= 75) ? 2 : 3;
    if (m_fillOpacityCombo->currentIndex() != idx) m_fillOpacityCombo->setCurrentIndex(idx);
}

