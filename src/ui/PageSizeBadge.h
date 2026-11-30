#pragma once
// B3 (SPEC_PDF_UI_ADOBE_BOSUNG_DC 24/10): kich thuoc trang hien nho o goc duoi-trai
// khung trang khi nguoi dung re chuot (nhu Adobe), tu an sau ~2 s khong re.
//
// ⚠️ Phai la CUA SO TOP-LEVEL kieu tooltip: widget anh em/dat-tren QOpenGLWidget
// khong duoc Qt ho tro (composited sai/vo hinh — xem ghi chu LoadingBadge.h va
// docs QOpenGLWidget). Cua so tooltip native khong an focus/chuot, di duoc moi
// man hinh, nen dat de neo vao goc duoi-trai cua view.
//
// Dung o CA HAI view: ContinuousView (Fast) va PdfGpuView (Quality).

#include <QLabel>
#include <QTimer>
#include "BrandTheme.h"

class PageSizeBadge : public QLabel {
public:
    // 🔴 TR-RC3 (mục 7.3): `anchor` TRƯỚC ĐÂY BỊ BỎ QUA (`QWidget* /*anchor*/`) nên
    // badge được tạo với parent = nullptr ⇒ CỬA SỔ MỒ CÔI. View tạo nó lúc mở tab
    // (`new PageSizeBadge(this)`), view chết thì badge KHÔNG chết theo ⇒ mỗi lần
    // mở/đóng tab rò 1 QLabel + 1 cửa sổ top-level (đo được: topLevel +1/vòng,
    // RIENG +1,5 MB/vòng). Nay giữ anchor làm PARENT: vẫn là cửa sổ kiểu tooltip
    // (Qt::ToolTip ⇒ top-level, không bị QOpenGLWidget cắt), nhưng chết cùng view.
    explicit PageSizeBadge(QWidget* anchor)
        : QLabel(anchor, Qt::ToolTip | Qt::FramelessWindowHint) {
        setObjectName(QStringLiteral("pageSizeBadge"));
        setTextFormat(Qt::PlainText);
        setAttribute(Qt::WA_TransparentForMouseEvents);   // khong chan thao tac tren trang
        hide();
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, &QWidget::hide);
    }

    // Hien badge neo goc duoi-trai cua `anchor` (view) voi chu `text`; tu an sau 2 s.
    void flash(QWidget* anchor, const QString& text) {
        if (!anchor || text.isEmpty()) return;
        if (!qEnvironmentVariableIsEmpty("Z42_PROBE_MOUSE"))
            qInfo().noquote() << "[z42badge] flash" << text << "anchorGeo=" << anchor->geometry();
        // token doc lai moi lan hien: badge tao luc theme Sang thi doi Toi/HC van phai theo theme
        setStyleSheet(QStringLiteral(
            "QLabel#pageSizeBadge { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:2px 10px; font-size:12px; }")
            .arg(BrandTheme::qssColor(BrandTheme::tokens().bgAlt),
                 BrandTheme::qssColor(BrandTheme::tokens().fg),
                 BrandTheme::qssColor(BrandTheme::tokens().border)));
        setText(text);
        adjustSize();
        const QPoint g = anchor->mapToGlobal(QPoint(12, anchor->height() - height() - 12));
        move(g);
        show();
        raise();
        m_timer.start(2000);
    }

private:
    QTimer m_timer;
};
