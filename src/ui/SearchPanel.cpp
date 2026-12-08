#include "SearchPanel.h"
#include "KeylogProbe.h"
#include "CommandRegistry.h"
#include "BrandTheme.h"
#include <QEvent>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QCheckBox>
#include <QSignalBlocker>

SearchPanel::SearchPanel(QWidget* parent) : QWidget(parent) {
    m_input     = new QLineEdit(this);
    installKeylogProbe(m_input);
    m_searchBtn = new QPushButton("Search", this);
    m_results   = new QListWidget(this);
    m_countLabel= new QLabel(this);
    m_matchDiacritics = new QCheckBox("Match diacritics", this);
    m_matchDiacritics->setToolTip(
        "When off, search ignores diacritics and accent marks");

    m_input->setPlaceholderText("Find…");   // ngan: o nhap hep, "Search text…" bi cat thanh "Search t…"
    m_input->setToolTip("Search (Ctrl+F)");
    m_input->setClearButtonEnabled(true);
    m_results->setAlternatingRowColors(true);
    m_results->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);   // dong dai thi cat "…" thay vi thanh cuon ngang
    m_results->setTextElideMode(Qt::ElideRight);

    // Trang thai trong: hop ket qua khong con bo trang tron (cung giong voi thumbnail/Comments).
    // Cung mot khoi huy hieu + tieu de + huong dan nhu Comments trong (mot giong vi mo).
    m_hint = new QWidget;
    m_hint->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_hintBadge = new QLabel(m_hint);
    m_hintBadge->setProperty("trBadge", true);
    m_hintBadge->setFixedSize(56, 56);
    m_hintBadge->setAlignment(Qt::AlignCenter);
    paintHintBadge();
    auto* ttl = new QLabel(QStringLiteral("Search this document"), m_hint);
    ttl->setAlignment(Qt::AlignHCenter);
    ttl->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px;").arg(BrandTheme::dispFamily()));
    auto* dsc = new QLabel(QStringLiteral("Type a word, then press\nEnter to search."), m_hint);
    dsc->setProperty("trDim", true);   // QSS toan cuc: doi theme thi doi mau
    dsc->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    auto* bl = new QVBoxLayout(m_hint);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(0);
    bl->addWidget(m_hintBadge, 0, Qt::AlignHCenter);
    bl->addSpacing(14);
    bl->addWidget(ttl);
    bl->addSpacing(6);
    bl->addWidget(dsc);
    auto* hl = new QVBoxLayout(m_results->viewport());
    hl->setContentsMargins(8, 40, 8, 0);   // gan o nhap, khong troi giua hop cao
    hl->addWidget(m_hint, 0, Qt::AlignTop);

    auto* topRow = new QHBoxLayout;
    topRow->addWidget(m_input, 1);
    topRow->addWidget(m_searchBtn);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 4, 0, 0);   // le ngang/duoi do wrapTitled cap
    layout->addLayout(topRow);
    layout->addWidget(m_matchDiacritics);
    layout->addWidget(m_results, 1);
    layout->addWidget(m_countLabel);

    connect(m_searchBtn, &QPushButton::clicked, this, [this]{
        clearResults();
        emit searchRequested(m_input->text(), m_matchDiacritics->isChecked());
    });
    connect(m_input, &QLineEdit::returnPressed, m_searchBtn, &QPushButton::click);
    connect(m_matchDiacritics, &QCheckBox::toggled, this, [this](bool){
        if (!m_input->text().isEmpty()) {
            clearResults();
            emit searchRequested(m_input->text(), m_matchDiacritics->isChecked());
        }
    });
    connect(m_results, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        int page = item->data(Qt::UserRole).toInt();
        QList<QRectF> rects = item->data(Qt::UserRole + 1).value<QList<QRectF>>();
        emit resultSelected(page, rects);
    });
    connect(m_input, &QLineEdit::textChanged, this, [this](const QString& t) {
        if (t.isEmpty()) {
            clearResults();
            emit searchCleared();
        }
    });
    TrCmd::bindWidget(m_searchBtn, "search.panel.search", "Search", "panel.search");
    TrCmd::bindWidget(m_input, "search.panel.input", "Find…", "panel.search");
    TrCmd::bindWidget(m_results, "search.panel.results", "Search results", "panel.search");
    TrCmd::bindWidget(m_matchDiacritics, "search.matchdiacritics", "Match diacritics", "panel.search");
}

void SearchPanel::paintHintBadge() {
    m_hintBadge->setPixmap(BrandTheme::iconColored(QStringLiteral("search"),
        BrandTheme::toColor(BrandTheme::tokens().cTxt)).pixmap(26, 26));
}

void SearchPanel::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (m_hintBadge && (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)) paintHintBadge();
}

void SearchPanel::focusInput() {
    m_input->setFocus();
    m_input->selectAll();
}

void SearchPanel::addResult(const SearchResult& result) {
    QString label = QString("Page %1: %2")
                        .arg(result.pageIndex + 1)
                        .arg(result.contextSnippet.simplified().left(60));   // simplified: ngat dong trong doan trich -> moi ket qua 1 dong
    auto* item = new QListWidgetItem(label, m_results);
    item->setData(Qt::UserRole, result.pageIndex);
    item->setData(Qt::UserRole + 1, QVariant::fromValue(result.rects));
    ++m_count;
    m_hint->hide();
    m_countLabel->setText(QString("%1 result(s)").arg(m_count));
}

void SearchPanel::setSearchProgress(int pagesScanned, int totalPages) {
    m_hint->hide();
    m_countLabel->setText(pagesScanned >= totalPages ? QString("%1 result(s)").arg(m_count)   // quet xong: het "Scanning…"
                                                     : QString("Scanning… %1 / %2").arg(pagesScanned).arg(totalPages));
}

void SearchPanel::clearResults() {
    m_results->clear();
    m_countLabel->clear();
    m_count = 0;
    m_hint->setVisible(m_input->text().isEmpty());   // dang tim ma 0 ket qua thi khong bao "hay go tu"
}

void SearchPanel::reset() {
    // QSignalBlocker de reset tu ma khong phat searchCleared (chi khi NGUOI
    // DUNG xoa ky tu moi phat) — tranh xoa nham ket qua tab moi dang nap lai.
    { const QSignalBlocker b(m_input); m_input->clear(); }
    m_results->clear();
    m_countLabel->clear();
    m_count = 0;
    m_hint->setVisible(m_input->text().isEmpty());   // dang tim ma 0 ket qua thi khong bao "hay go tu"
}

void SearchPanel::setQuery(const QString& query) {
    const QSignalBlocker b(m_input);
    m_input->setText(query);
}
