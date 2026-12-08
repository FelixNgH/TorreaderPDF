#include "ToolsSidebar.h"
#include "ToolCatalog.h"
#include "BrandTheme.h"

#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

ToolsSidebar::ToolsSidebar(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ── tiêu đề + ô tìm ────────────────────────────────────────────────────
    auto* head = new QWidget(this);
    auto* hl = new QVBoxLayout(head);
    hl->setContentsMargins(12, 10, 12, 8);
    hl->setSpacing(8);
    auto* title = new QLabel(QStringLiteral("Tools"), head);
    title->setStyleSheet(QStringLiteral("font-family:\"%1\"; font-weight:600; font-size:14px;")
                             .arg(BrandTheme::dispFamily()));
    hl->addWidget(title);

    m_search = new QLineEdit(head);
    m_search->setObjectName(QStringLiteral("toolsSearch"));
    m_search->setPlaceholderText(QStringLiteral("Search tools"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedHeight(26);
    hl->addWidget(m_search);
    root->addWidget(head);

    // ── danh sách nhóm + tool ──────────────────────────────────────────────
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_host = new QWidget(m_scroll);
    m_list = new QVBoxLayout(m_host);
    m_list->setContentsMargins(6, 2, 6, 10);
    m_list->setSpacing(2);

    for (const toolcat::Group& g : toolcat::groups()) {
        GroupUi gu;
        auto* hdr = new QToolButton(m_host);
        hdr->setObjectName(QStringLiteral("toolsGroup"));
        hdr->setText(g.label);
        hdr->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        hdr->setIcon(BrandTheme::icon(g.icon));
        hdr->setCheckable(true);
        hdr->setChecked(true);
        hdr->setArrowType(Qt::DownArrow);
        hdr->setCursor(Qt::PointingHandCursor);
        hdr->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        gu.header = hdr;

        auto* body = new QWidget(m_host);
        auto* bl = new QVBoxLayout(body);
        bl->setContentsMargins(22, 0, 0, 6);
        bl->setSpacing(1);
        for (const toolcat::Entry& e : g.tools) {
            auto* b = new QPushButton(e.label, body);
            b->setObjectName(QStringLiteral("toolsRow"));
            b->setCursor(Qt::PointingHandCursor);
            b->setToolTip(e.hint);

            const QString id = e.id;
            connect(b, &QPushButton::clicked, this, [this, id] { emit toolActivated(id); });
            bl->addWidget(b);
            gu.rows.append(b);
        }
        gu.body = body;

        connect(hdr, &QToolButton::toggled, this, [this, hdr, body](bool on) {
            body->setVisible(on);
            hdr->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        });

        m_list->addWidget(hdr);
        m_list->addWidget(body);
        m_groups.append(gu);
    }
    m_list->addStretch(1);
    m_scroll->setWidget(m_host);
    root->addWidget(m_scroll, 1);

    connect(m_search, &QLineEdit::textChanged, this, &ToolsSidebar::applyFilter);
    restyle();
    // Theme có thể được áp SAU khi panel dựng xong ⇒ vẽ lại màu ngay sau vòng sự kiện đầu.
    QTimer::singleShot(0, this, [this] { restyle(); });
}

// Màu lấy theo token HIỆN TẠI (theme có thể đổi sau khi dựng) — không cache lúc dựng.
void ToolsSidebar::restyle() {
    const QString fg  = BrandTheme::qssColor(BrandTheme::tokens().fg);
    const QString dim = BrandTheme::qssColor(BrandTheme::tokens().fgDim);
    const QString hov = BrandTheme::qssColor(BrandTheme::tokens().bgAlt);
    const QString acc = BrandTheme::qssColor(BrandTheme::tokens().accent);
    if (auto* t = findChild<QLabel*>(QStringLiteral("toolsTitle")))
        t->setStyleSheet(QStringLiteral("background:transparent; color:%1; "
                                        "font-family:\"%2\"; "
                                        "font-weight:600; font-size:14px;")
                             .arg(fg, BrandTheme::dispFamily()));
    setStyleSheet(QStringLiteral(
        "QToolButton#toolsGroup { text-align:left; padding:5px 4px; border:none; "
        "font-weight:600; font-size:12px; color:%1; background:transparent; }"
        "QToolButton#toolsGroup:hover { background:%2; border-radius:5px; }"
        "QToolButton#toolsGroup:checked { background:transparent; color:%1; }"
        "QPushButton#toolsRow { text-align:left; padding:5px 8px; border:none; "
        "border-radius:5px; font-size:12px; color:%3; background:transparent; }"
        "QPushButton#toolsRow:hover { background:%2; color:%4; }"
        "QLineEdit#toolsSearch { padding:3px 8px; border-radius:12px; font-size:12px; }"
        "QScrollArea, QScrollArea > QWidget, QScrollArea > QWidget > QWidget { background:transparent; }")
        .arg(fg, hov, dim, acc));
}

void ToolsSidebar::applyFilter(const QString& text) {
    const QString q = text.trimmed().toLower();
    for (GroupUi& gu : m_groups) {
        bool anyRow = false;
        for (QWidget* w : gu.rows) {
            const bool hit = q.isEmpty() || w->property("label").toString().contains(q) ||
                             static_cast<QPushButton*>(w)->text().toLower().contains(q) ||
                             static_cast<QPushButton*>(w)->toolTip().toLower().contains(q);
            w->setVisible(hit);
            anyRow = anyRow || hit;
        }
        // Nhóm: ẩn hẳn khi không có dòng nào khớp; khi đang tìm thì mở nhóm có kết quả.
        gu.header->setVisible(anyRow);
        if (q.isEmpty()) {
            gu.body->setVisible(gu.header->isChecked());
        } else {
            gu.body->setVisible(anyRow);
            gu.header->setChecked(anyRow);
            gu.header->setArrowType(anyRow ? Qt::DownArrow : Qt::RightArrow);
        }
    }
}

void ToolsSidebar::expandAll(bool on) {
    for (GroupUi& gu : m_groups) {
        gu.header->setChecked(on);
        gu.body->setVisible(on);
        gu.header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    }
}
