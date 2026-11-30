#pragma once
#include <QFrame>
#include <QLabel>
#include <QHBoxLayout>
#include <QTimer>
#include "BrandTheme.h"

// Spec DC-B3 (owner 24/10): thông báo thoáng — chip nhỏ BO GÓC dưới-trái khung
// trang, tự ẩn sau ~2,5 s. KHÔNG đụng panel phải, KHÔNG co vùng đọc (thay cho
// statusBar()->showMessage trước đây — status bar mặc định ẩn theo spec).
class ToastChip : public QFrame {
public:
    explicit ToastChip(QWidget* parent)
        : QFrame(parent)
    {
        setObjectName("toastChip");
        m_label = new QLabel(this);
        m_label->setTextFormat(Qt::PlainText);
        m_label->setWordWrap(false);
        auto* lay = new QHBoxLayout(this);
        lay->setContentsMargins(12, 5, 12, 5);
        lay->addWidget(m_label);
        setAttribute(Qt::WA_TransparentForMouseEvents);   // không chặn chuột vùng dưới
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, &QWidget::hide);
        hide();
        applyTheme();
    }

    void showToast(const QString& text, int ms) {
        m_label->setText(text);
        adjustSize();
        reposition();
        raise();
        show();
        m_timer.start(ms > 0 ? ms : 2500);
    }

    // gọi khi parent resize / theme đổi
    void reposition() {
        auto* p = parentWidget();
        if (!p) return;
        move(10, p->height() - height() - 10);
    }

    void applyTheme() {
        const ThemeTokens& t = BrandTheme::tokens();
        setStyleSheet(QStringLiteral(
            "#toastChip { background:%1; color:%2; border:1px solid %3;"
            " border-radius:14px; }"
            "#toastChip QLabel { background:transparent; color:%2; font-size:12px; }")
            .arg(BrandTheme::qssColor(t.bg), BrandTheme::qssColor(t.fg),
                 BrandTheme::qssColor(t.border)));
    }

private:
    QLabel* m_label = nullptr;
    QTimer  m_timer;
};
