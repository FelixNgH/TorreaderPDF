#include "SignaturePanel.h"
#include "CommandRegistry.h"
#include "BrandTheme.h"
#include <QEvent>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QListWidgetItem>
#include <QSizePolicy>

namespace {

QString fmtSigTime(const QString& s) {
    if (s.startsWith("D:") && s.size() >= 16) {
        bool ok = true;
        for (int i = 0; i < 14 && ok; ++i)
            ok = s.at(2 + i).isDigit();
        if (ok) {
            return QString("%1-%2-%3 %4:%5:%6")
                .arg(s.mid(2, 4))
                .arg(s.mid(6, 2))
                .arg(s.mid(8, 2))
                .arg(s.mid(10, 2))
                .arg(s.mid(12, 2))
                .arg(s.mid(14, 2));
        }
    }
    return s;
}

} // namespace

SignaturePanel::SignaturePanel(QWidget* parent)
    : QWidget(parent)
{
    auto* vbox = new QVBoxLayout(this);
    // GOP_Y vong 3 L6: cung khoang dem 12px nhu OcrPanel (DB-01 mot giong voi cac panel rail)
    vbox->setContentsMargins(12, 12, 12, 12);
    vbox->setSpacing(8);
    vbox->setAlignment(Qt::AlignTop);
    setLayout(vbox);
    setMinimumWidth(0);

    // Title
    m_title = new QLabel("Digital Signatures", this);
    m_title->setObjectName("sigTitle");
    m_title->hide();   // wrapTitled da co tieu de "Signatures" — tranh lap

    // List of signatures
    m_list = new QListWidget(this);
    m_list->setWordWrap(true);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setMaximumHeight(160);
    vbox->addWidget(m_list);

    // Trang thai trong: huy hieu + tieu de + huong dan (cung giong Search/Comments trong)
    m_empty = new QWidget(this);
    m_empty->setObjectName("sigEmpty");
    m_emptyBadge = new QLabel(m_empty);
    m_emptyBadge->setProperty("trBadge", true);
    m_emptyBadge->setFixedSize(56, 56);
    m_emptyBadge->setAlignment(Qt::AlignCenter);
    paintBadge();
    auto* ttl = new QLabel(QStringLiteral("No signatures"), m_empty);
    ttl->setAlignment(Qt::AlignHCenter);
    ttl->setStyleSheet(QStringLiteral("background:transparent; font-family:\"%1\"; font-weight:600; font-size:15px;").arg(BrandTheme::dispFamily()));
    auto* dsc = new QLabel(QStringLiteral("This document has no digital\nsignatures to verify."), m_empty);
    dsc->setProperty("trDim", true);
    dsc->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    auto* el = new QVBoxLayout(m_empty);
    el->setContentsMargins(0, 28, 0, 0);
    el->setSpacing(0);
    el->addWidget(m_emptyBadge, 0, Qt::AlignHCenter);
    el->addSpacing(14);
    el->addWidget(ttl);
    el->addSpacing(6);
    el->addWidget(dsc);
    vbox->addWidget(m_empty);

    // Verify all button
    m_verifyBtn = new QPushButton("Verify All", this);
    vbox->addWidget(m_verifyBtn);

    // Detail area (read-only)
    m_detail = new QTextEdit(this);
    m_detail->setReadOnly(true);
    m_detail->setMinimumHeight(60);
    m_detail->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    vbox->addWidget(m_detail);
    vbox->setStretchFactor(m_detail, 1);
    vbox->addStretch(0);

    auto showRow = [this](int row) {
        if (row >= 0 && row < m_sigs.size()) {
            const auto& s = m_sigs[row];
            QString detail = QString("Signer: %1\nTime: %2\nReason: %3\nCryptographic: %4\nTrusted chain: %5\n%6")
                .arg(s.signerName)
                .arg(fmtSigTime(s.signingTime))
                .arg(s.reason)
                .arg(s.cryptoValid ? "VALID" : "INVALID")
                .arg(s.chainTrusted ? "Yes" : "No")
                .arg(s.errorMsg);
            m_detail->setPlainText(detail);
        }
    };
    connect(m_list, &QListWidget::currentRowChanged, this, showRow);
    connect(m_verifyBtn, &QPushButton::clicked, this, [this, showRow]() {
        showRow(m_list->currentRow());
        emit verifyRequested();
    });
    TrCmd::bindWidget(m_verifyBtn, "sign.verify", "Verify All", "panel.sign");

    showSignatures({});
}

void SignaturePanel::paintBadge()
{
    m_emptyBadge->setPixmap(BrandTheme::iconColored(QStringLiteral("shield-check"),
        BrandTheme::toColor(BrandTheme::tokens().cTxt)).pixmap(26, 26));
}

void SignaturePanel::changeEvent(QEvent* e)
{
    QWidget::changeEvent(e);
    if (m_emptyBadge && (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)) paintBadge();
}

void SignaturePanel::clearSignatures()
{
    showSignatures({});
}

void SignaturePanel::showSignatures(const QList<SignatureInfo>& sigs)
{
    // Clear old list and detail area
    m_list->clear();
    m_detail->clear();

    // Store the list
    m_sigs = sigs;

    for (int i = 0; i < sigs.size(); ++i) {
        const SignatureInfo& s = sigs[i];

        // Valid/Invalid prefix
        QString prefix = s.cryptoValid ? "Valid:" : "Invalid:";

        // Display text: signerName (signingTime) prefix
        QString text = QString("%1 (%2) %3")
                .arg(s.signerName)
                .arg(fmtSigTime(s.signingTime))
                .arg(prefix);

        auto* item = new QListWidgetItem(text, m_list);
        item->setToolTip(s.reason);
        item->setData(Qt::UserRole, i);
    }

    const bool empty = sigs.isEmpty();
    m_empty->setVisible(empty);
    m_list->setVisible(!empty);
    m_verifyBtn->setVisible(!empty);
    m_detail->setVisible(!empty);
    if (!empty)
        m_list->setCurrentRow(0);
}
