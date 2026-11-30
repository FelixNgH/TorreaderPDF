#include "ToolsPanel.h"
#include "BrandTheme.h"
#include "CommandRegistry.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QToolButton>
#include <QPushButton>
#include <QLabel>
#include <QAction>
#include <QResizeEvent>
#include <QPainter>

namespace {
// Dau chevron cuoi hang: cho thay nhom mo/dong duoc (checked = dang mo).
class GroupHeaderBtn : public QToolButton {
public:
    using QToolButton::QToolButton;
protected:
    void paintEvent(QPaintEvent* e) override {
        QToolButton::paintEvent(e);
        QPainter p(this);
        BrandTheme::icon(isChecked() ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right"))
            .paint(&p, QRect(width() - 8 - 16, (height() - 16) / 2, 16, 16), Qt::AlignCenter,
                   isEnabled() ? QIcon::Normal : QIcon::Disabled);
    }
};
}

ToolsPanel::ToolsPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("toolsPanel"));
    // Z1 (LOI 3): TRUOC DAY la setFixedWidth(40) — min=max=40 ngay tu khoi tao lam
    // QSplitter KHONG THE co duoi widget: tay cam phai ket cung keo khong nhuc
    // (tai hien bang xdotool tren Xvfb: splitterMoved phat nhung sizes khong doi).
    // Khoang 40..480: rail van ve 40px o do rong mac, keo vuot 56px thi
    // resizeEvent tu mo panel (setExpanded).
    setMinimumWidth(40);
    setMaximumWidth(480);

    auto* main = new QVBoxLayout(this);
    main->setContentsMargins(0, 0, 0, 0);
    main->setSpacing(0);

    // ── Rail (thu gon) ──────────────────────────────────────────────
    m_rail = new QWidget(this);
    m_railLayout = new QVBoxLayout(m_rail);
    m_railLayout->setContentsMargins(0, 6, 0, 6);
    m_railLayout->setSpacing(4);
    m_railLayout->addStretch(1);

    // ── Mở (accordion) ──────────────────────────────────────────────
    m_headerRow = new QWidget(this);
    auto* headerLay = new QHBoxLayout(m_headerRow);
    headerLay->setContentsMargins(6, 4, 6, 4);
    headerLay->setSpacing(4);
    auto* title = new QLabel(QStringLiteral("Tools"), m_headerRow);
    title->setObjectName(QStringLiteral("toolsPanelTitle"));
    // Vong 42 (my thuat vong 8): tieu de dung phong hien thi Baloo 2 khuon Maketo
    title->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px;")
                             .arg(BrandTheme::dispFamily()));
    m_collapseBtn = new QToolButton(m_headerRow);
    m_collapseBtn->setObjectName(QStringLiteral("toolsCollapseBtn"));
    m_collapseBtn->setFixedSize(32, 32);
    m_collapseBtn->setIconSize(QSize(20, 20));
    m_collapseBtn->setIcon(BrandTheme::icon(QStringLiteral("chevron-right")));
    m_collapseBtn->setToolTip(QStringLiteral("Collapse Tools"));
    headerLay->addWidget(title);
    headerLay->addStretch(1);
    headerLay->addWidget(m_collapseBtn);

    m_scroll = new QScrollArea(this);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setLineWidth(0);
    m_scroll->setWidgetResizable(true);
    m_scroll->setObjectName(QStringLiteral("toolsScroll"));

    m_accordion = new QWidget;
    m_accordionLayout = new QVBoxLayout(m_accordion);
    // Vong 42 (my thuat: "hang Organize Pages cham sat mep phai, bo goc chi ben trai"):
    // them le cho accordion de header nhom khong tran ca be rong panel.
    m_accordionLayout->setContentsMargins(6, 4, 6, 4);
    m_accordionLayout->setSpacing(2);
    m_accordionLayout->addStretch(1);
    m_scroll->setWidget(m_accordion);

    main->addWidget(m_rail);
    main->addWidget(m_headerRow);
    main->addWidget(m_scroll);

    m_headerRow->setVisible(false);
    m_scroll->setVisible(false);

    connect(m_collapseBtn, &QToolButton::clicked, this, [this]{ setExpanded(false); });
}

void ToolsPanel::addGroup(const QString& id, const QString& title, const QString& iconName, const QList<Item>& items) {
    Group g;
    g.id = id;
    g.title = title;
    g.iconName = iconName;
    g.items = items;
    g.open = m_groups.isEmpty();

    // Nút rail (luôn hiện khi thu gon).
    auto* railBtn = new QToolButton(m_rail);
    railBtn->setObjectName(QStringLiteral("toolsRailBtn"));
    railBtn->setFixedSize(32, 32);
    railBtn->setIconSize(QSize(20, 20));
    railBtn->setIcon(BrandTheme::icon(iconName));
    railBtn->setToolTip(title);
    railBtn->setProperty("iconName", iconName);
    railBtn->setAutoRaise(true);
    railBtn->setCheckable(false);
    g.railBtn = railBtn;
    m_railLayout->insertWidget(m_railLayout->count() - 1, railBtn, 0, Qt::AlignHCenter);

    connect(railBtn, &QToolButton::clicked, this, [this, id]{ openGroup(id); });

    // Nút header accordion + noi dung.
    auto* headerBtn = new GroupHeaderBtn;
    headerBtn->setObjectName(QStringLiteral("toolsGroupHeader"));
    headerBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    headerBtn->setIcon(BrandTheme::icon(iconName));
    headerBtn->setText(title);
    headerBtn->setAutoRaise(true);
    headerBtn->setCheckable(true);
    headerBtn->setChecked(g.open);
    headerBtn->setProperty("iconName", iconName);
    // Ignored: sizeHint cua chu khong duoc day accordion rong hon dock (truoc: hang bi cat mep phai + thanh cuon ngang).
    // shortcut: chu qua dai bi cat o dock hep, nang cap thanh elide neu co ban dich dai.
    headerBtn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    headerBtn->setMinimumHeight(30);
    g.headerBtn = headerBtn;

    auto* content = new QWidget;
    auto* cl = new QVBoxLayout(content);
    // Vong 42 (my thuat: "nut con pill canh giua con hang cha canh trai — 2 kieu trong
    // 1 danh sach"): hang con thut le theo header, canh trai, QSS #toolsBtn chot kieu.
    cl->setContentsMargins(20, 2, 6, 4);
    cl->setSpacing(2);
    for (const auto& it : items) {
        auto* btn = new QPushButton(content);
        btn->setObjectName(QStringLiteral("toolsBtn"));
        btn->setMinimumHeight(28);
        btn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        buildItemButton(btn, it);
        cl->addWidget(btn);
    }
    cl->addStretch(1);
    g.content = content;
    g.contentLayout = cl;

    m_accordionLayout->insertWidget(m_accordionLayout->count() - 1, headerBtn);
    m_accordionLayout->insertWidget(m_accordionLayout->count() - 1, content);
    content->setVisible(g.open);

    connect(headerBtn, &QToolButton::toggled, this, [this, id](bool on){
        setGroupOpen(findGroup(id), on);
    });

    m_groups.append(g);
}

void ToolsPanel::buildItemButton(QPushButton* btn, const Item& it) {
    btn->setText(it.text);
    TrCmd::bindWidget(btn, QStringLiteral("tools.panel.") + it.id, it.text, QStringLiteral("panel.tools"));
    btn->setVisible(true);
    if (it.action) {
        connect(btn, &QPushButton::clicked, it.action, &QAction::trigger);
        auto refreshEnabled = [btn, it]() {
            bool en = it.action && it.action->isEnabled() && it.action->isVisible();
            btn->setEnabled(en);
        };
        refreshEnabled();
        connect(it.action, &QAction::changed, this, refreshEnabled);
    } else {
        connect(btn, &QPushButton::clicked, this, [it]() {
            if (it.fn) it.fn();
        });
    }
}

ToolsPanel::Group* ToolsPanel::findGroup(const QString& id) {
    for (auto& g : m_groups)
        if (g.id == id) return &g;
    return nullptr;
}

void ToolsPanel::setGroupOpen(Group* g, bool open) {
    if (!g) return;
    if (g->open == open && g->content && g->content->isVisible() == open) return;
    g->open = open;
    if (g->headerBtn) g->headerBtn->setChecked(open);
    if (g->content) g->content->setVisible(open);
}

void ToolsPanel::setExpanded(bool on) {
    if (m_expanded == on) return;
    m_expanded = on;
    // LOI_CHU_2510-3: khi MO rong, chieu rong la KHOANG keo duoc 180..480px
    // (tranh setFixedWidth — do la ly do tay cam splitter khong keo duoc);
    // khi THU GON van chot 40px nhu cu. Do rong that do splitter va QSettings
    // (ui/toolsPaneWidth, MainWindow luu khi splitterMoved) quyet.
    if (on) {
        setMinimumWidth(180);
        setMaximumWidth(480);
    } else {
        // Z1 (LOI 3): TRUOC DAY la setFixedWidth(40) — min=max=40 lam QSplitter
        // KHONG THE co duoi widget ⇒ tay cam ben trai rail ket cung, keo khong
        // nhuc (da tai hien bang xdotool). Doi sang khoang 40..480: rail van ve
        // 40px o do rong bi mac, nhung keo duoc; vuot 56px resizeEvent tu mo.
        setMinimumWidth(40);
        setMaximumWidth(480);
    }
    m_rail->setVisible(!on);
    m_headerRow->setVisible(on);
    m_scroll->setVisible(on);
    if (m_collapseBtn) {
        m_collapseBtn->setIcon(BrandTheme::icon(on ? QStringLiteral("chevron-right") : QStringLiteral("chevron-left")));
    }
    emit expandedChanged(on);
}

// LOI_CHU_2510-3: keo tu rail thu gon ra ngoai — vuot 56px thi mo panel.
void ToolsPanel::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    if (!m_expanded && width() > 56)
        setExpanded(true);
}

void ToolsPanel::openGroup(const QString& id) {
    setExpanded(true);
    if (auto* g = findGroup(id)) {
        for (auto& other : m_groups)
            if (&other != g) setGroupOpen(&other, false);
        setGroupOpen(g, true);
    }
}

void ToolsPanel::refreshIcons() {
    for (auto& g : m_groups) {
        if (g.railBtn && !g.railBtn->property("iconName").toString().isEmpty())
            g.railBtn->setIcon(BrandTheme::icon(g.railBtn->property("iconName").toString()));
        if (g.headerBtn && !g.headerBtn->property("iconName").toString().isEmpty())
            g.headerBtn->setIcon(BrandTheme::icon(g.headerBtn->property("iconName").toString()));
    }
    if (m_collapseBtn)
        m_collapseBtn->setIcon(BrandTheme::icon(m_expanded ? QStringLiteral("chevron-right") : QStringLiteral("chevron-left")));
}
