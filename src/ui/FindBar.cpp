#include "FindBar.h"
#include "KeylogProbe.h"
#include "CommandRegistry.h"
#include "BrandTheme.h"
#include <QHBoxLayout>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QStyle>
#include <QTimer>
#include <QPainter>
#include <QPaintEvent>

FindBar::FindBar(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("findBar");
    setAutoFillBackground(false);   // DB-GD v7: paintEvent tu ve the bo goc (khong con o vuong de len trang)

    m_input     = new QLineEdit(this);
    installKeylogProbe(m_input);
    m_matchLabel = new QLabel("0 / 0", this);
    m_prevBtn   = new QPushButton(this);
    m_nextBtn   = new QPushButton(this);
    m_matchCase = new QCheckBox("Aa", this);
    m_matchDiacritics = new QCheckBox("Match diacritics", this);
    m_closeBtn  = new QPushButton(this);

    // Vong 16 (GOP_Y vong 15 muc 8): bo icon he thong (SP_ArrowUp/Down mau la
    // ngoai token, SP_DialogCloseButton den-tren-den o Toi/HC) — dung icon Lucide
    // to theo token; doi theme thi MainWindow goi refreshIcons().
    refreshIcons();
    m_prevBtn->setToolTip("Previous match (Shift+Enter)");
    m_nextBtn->setToolTip("Next match (Enter)");
    m_closeBtn->setToolTip("Close (Esc)");

    m_input->setPlaceholderText("Find in document\u2026");
    m_input->setClearButtonEnabled(true);
    m_input->setFixedWidth(260);
    m_input->setFixedHeight(24);
    // Vong 16: "… / 1234" bi cut o 64px (HC) — rong hon va phai; an khi chua go.
    m_matchLabel->setMinimumWidth(76);
    m_matchLabel->setFixedHeight(24);
    // Spec DC-B-Find: thanh nổi trên khung trang — kích thước ỔN ĐỊNH, không co
    // (trước đây sizeHint thay đổi theo layout khiến thanh co ~85 px)
    setFixedHeight(36);
    setMinimumWidth(420);
    m_matchLabel->setAlignment(Qt::AlignCenter);
    m_prevBtn->setFixedSize(28, 24);
    m_nextBtn->setFixedSize(28, 24);
    m_matchCase->setToolTip("Match case");
    m_matchDiacritics->setToolTip(
        "When off, search ignores diacritics and accent marks");
    m_closeBtn->setFixedSize(28, 24);

    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(6, 0, 6, 0);
    lay->setSpacing(4);
    lay->addWidget(m_input);
    lay->addWidget(m_matchLabel);
    lay->addWidget(m_prevBtn);
    lay->addWidget(m_nextBtn);
    lay->addWidget(m_matchCase);
    lay->addWidget(m_matchDiacritics);
    lay->addWidget(m_closeBtn);

    connect(m_input, &QLineEdit::returnPressed, this, &FindBar::onReturnPressed);
    connect(m_input, &QLineEdit::textChanged, this, &FindBar::onTextChanged);
    connect(m_prevBtn, &QPushButton::clicked, this, &FindBar::onPrevClicked);
    connect(m_nextBtn, &QPushButton::clicked, this, &FindBar::onNextClicked);
    connect(m_closeBtn, &QPushButton::clicked, this, &FindBar::closeBar);
    connect(m_matchCase, &QCheckBox::toggled, this, [this]() {
        if (!m_input->text().isEmpty())
            onTextChanged(m_input->text());
    });
    connect(m_matchDiacritics, &QCheckBox::toggled, this, [this]() {
        if (!m_input->text().isEmpty())
            onTextChanged(m_input->text());
    });

    m_debounce = new QTimer(this);
    m_debounce->setSingleShot(true);
    m_debounce->setInterval(300);
    connect(m_debounce, &QTimer::timeout, this, &FindBar::triggerSearch);

    TrCmd::bindWidget(m_prevBtn, "search.prev", "Previous match", "findbar");
    TrCmd::bindWidget(m_nextBtn, "search.next", "Next match", "findbar");
    TrCmd::bindWidget(m_closeBtn, "search.close", "Close", "findbar");
    TrCmd::bindWidget(m_input, "search.find", "Find in document…", "findbar");
    TrCmd::bindWidget(m_matchCase, "search.matchcase", "Match case", "findbar");
    TrCmd::bindWidget(m_matchDiacritics, "search.matchdiacritics", "Match diacritics", "findbar");

    hide();
}

void FindBar::reset() {
    m_matchCount = 0;
    m_matchCurrent = 0;
    m_searchActive = false;
    m_input->clear();
    updateLabel();
}

void FindBar::setFoundCount(int total) {
    m_matchCount = total;
    m_matchCurrent = 0;
    updateLabel();
}

void FindBar::setCurrentMatch(int index) {
    m_matchCurrent = qBound(0, index, m_matchCount - 1);
    updateLabel();
}

void FindBar::showAndFocus() {
    // Vong 16: thanh la widget noi (khong nam trong layout) — neu khong dat rong
    // ro rang no giu kich thuoc lan truoc va bi cut phai ("Match diac…" / ✕).
    const int want = qMax(minimumWidth(), sizeHint().width());
    if (width() < want) resize(want, height());
    show();
    raise();
    m_input->setFocus();
    m_input->selectAll();
    emit findBarOpened();
}

void FindBar::closeBar() {
    hide();
    m_matchCount = 0;
    m_matchCurrent = 0;
    m_searchActive = false;
    updateLabel();
    emit clearSearchHighlights();
    emit findBarClosed();
}

void FindBar::onFound() {
    ++m_matchCount;
    // Vong 18 (Z4, loi 4): luc quet chua xong so tong con doi — hien ro "dang tim"
    // thay vi "… / N" truot theo thoi gian; so cuoi chot o onSearchComplete.
    if (m_searchActive)
        m_matchLabel->setText(QStringLiteral("Searching\u2026"));
    else
        m_matchLabel->setText(QString("… / %1").arg(m_matchCount));
}

void FindBar::onSearchComplete(int total) {
    m_matchCount = total;
    m_matchCurrent = 0;
    m_searchActive = false;   // co ket qua cuoi → moi duoc vien do khi 0 ket qua
    updateLabel();
}

void FindBar::refreshIcons() {
    m_prevBtn->setIcon(BrandTheme::icon(QStringLiteral("chevron-up")));
    m_nextBtn->setIcon(BrandTheme::icon(QStringLiteral("chevron-down")));
    m_closeBtn->setIcon(BrandTheme::icon(QStringLiteral("x")));
    // Vong 16 (Z4): bo dem ket qua = CHIP nen token, so mono — ngoai o nhap, khong
    // the nham la chu placeholder trong o nhap nua (verifier vong 15 muc 8b).
    const ThemeTokens& t = BrandTheme::tokens();
    m_matchLabel->setStyleSheet(
        QStringLiteral("QLabel{background:%1;color:%2;border-radius:10px;padding:1px 8px;"
                       "font-family:\"%3\";font-size:12px;font-weight:600;}")
            .arg(BrandTheme::qssColor(t.cTint), BrandTheme::qssColor(t.fg),
                 BrandTheme::monoFamily()));
}

void FindBar::onTextChanged(const QString& text) {
    if (text.isEmpty()) {
        m_debounce->stop();
        m_matchCount = 0;
        m_matchCurrent = 0;
        m_searchActive = false;
        updateLabel();
        emit clearSearchHighlights();
        return;
    }
    m_debounce->start();
}

void FindBar::triggerSearch() {
    QString q = m_input->text().trimmed();
    if (q.isEmpty()) return;
    m_matchCount = 0;
    m_matchCurrent = 0;
    m_searchActive = true;    // dang tim: chua biet ket qua → khong vien do
    updateLabel();
    emit searchRequested(q, m_matchCase->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive,
                         m_matchDiacritics->isChecked());
}

void FindBar::onReturnPressed() {
    if (!isVisible()) return;
    if (m_input->text().trimmed().isEmpty()) return;
    // If we haven't run a search yet (e.g. user typed and pressed Enter before debounce)
    if (m_matchCount == 0) {
        triggerSearch();
        // navigate next will happen after searchComplete
        return;
    }
    emit navigateNext();
}

void FindBar::onNextClicked() {
    if (m_matchCount == 0) return;
    emit navigateNext();
}

void FindBar::onPrevClicked() {
    if (m_matchCount == 0) return;
    emit navigatePrev();
}

void FindBar::updateLabel() {
    // Vong 16 (GOP_Y vong 15 muc 8): "0 / 0" khong hien khi chua go — truoc day
    // no duoc dat canh o nhap va nguoi doc nham la chu o trong o nhap (chong
    // placeholder). Chi hien khi co tu khoa; vien do CHI khi da tim xong ma 0 ket qua.
    const bool hasQuery = !m_input->text().isEmpty();
    const bool wasVisible = m_matchLabel->isVisible();
    m_matchLabel->setVisible(hasQuery);
    if (m_matchCount == 0) {
        m_matchLabel->setText("0 / 0");
        m_input->setStyleSheet(
            (hasQuery && !m_searchActive) ? "border: 1px solid red;" : "");
    } else {
        m_matchLabel->setText(QString("%1 / %2").arg(m_matchCurrent + 1).arg(m_matchCount));
        m_input->setStyleSheet("");
    }
    if (wasVisible != hasQuery) emit layoutChanged();   // be rong noi dung doi → dat lai bar
}

// DB-GD v7 (HC1): thanh tim noi dac theo token — truoc day nen trong suot o HC nen
// bo dem "1 / 21" (chu trang) roi len mep trang trang va bien mat.
void FindBar::paintEvent(QPaintEvent*) {
    const ThemeTokens& t = BrandTheme::tokens();
    const bool hc = BrandTheme::mode() == BrandTheme::Mode::HighContrast;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal bw = hc ? 2.0 : 1.0;
    const QRectF r = QRectF(rect()).adjusted(bw / 2, bw / 2, -bw / 2, -bw / 2);
    p.setBrush(BrandTheme::toColor(t.bg));
    p.setPen(QPen(BrandTheme::toColor(t.border), bw));
    p.drawRoundedRect(r, 12, 12);
}
