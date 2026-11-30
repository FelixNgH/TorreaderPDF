#include "WelcomePage.h"
#include "BrandTheme.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QRadialGradient>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QShowEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QUrl>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QDateTime>
#include <QTimer>
#include <QVBoxLayout>

namespace {

// Nhan tu cat bot (an "…" o giua) — duong dan dai khong lam vo hang.
class ElideLabel : public QLabel {
public:
    ElideLabel(Qt::TextElideMode mode, QWidget* p = nullptr) : QLabel(p), m_mode(mode) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    QSize minimumSizeHint() const override { return QSize(0, QLabel::minimumSizeHint().height()); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setPen(BrandTheme::toColor(m_color));
        p.setFont(font());
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter,
                   fontMetrics().elidedText(text(), m_mode, width()));
    }
public:
    const char* m_color = "#000000";
private:
    Qt::TextElideMode m_mode;
};

QString humanSize(qint64 b) {
    if (b >= 1024LL * 1024 * 1024) return QStringLiteral("%1 GB").arg(b / 1073741824.0, 0, 'f', 1);
    if (b >= 1024LL * 1024) return QStringLiteral("%1 MB").arg(b / 1048576.0, 0, 'f', b >= 100LL * 1048576 ? 0 : 1);
    return QStringLiteral("%1 KB").arg(qMax<qint64>(1, b / 1024));
}

QString C(const char* v) { return BrandTheme::qssColor(v); }

QFont bodyFont(int px, QFont::Weight w = QFont::Normal) {
    QFont f(BrandTheme::bodyFamily());
    f.setPixelSize(px);
    f.setWeight(w);
    return f;
}

void setLabelColor(QLabel* l, const char* token) {
    l->setStyleSheet(QStringLiteral("background:transparent; color:%1;").arg(C(token)));
}

} // namespace

QStringList WelcomePage::recentFiles() {
    QStringList out;
    for (const QString& p : QSettings().value(QStringLiteral("recent/files")).toStringList())
        if (QFileInfo::exists(p)) out << p;
    return out.mid(0, kMaxRecent);
}

void WelcomePage::addRecent(const QString& path) {
    if (path.isEmpty()) return;
    const QString abs = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    QStringList l = QSettings().value(QStringLiteral("recent/files")).toStringList();
    l.removeAll(abs);
    l.prepend(abs);
    while (l.size() > 12) l.removeLast();
    QSettings().setValue(QStringLiteral("recent/files"), l);
}

void WelcomePage::removeRecent(const QString& path) {
    const QString abs = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    QStringList l = QSettings().value(QStringLiteral("recent/files")).toStringList();
    l.removeAll(abs);
    QSettings().setValue(QStringLiteral("recent/files"), l);
}

WelcomePage::WelcomePage(QWidget* parent) : QWidget(parent) {
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);   // trang giu focus luc mo => khong co vong focus lac len nut zoom
    m_root = new QVBoxLayout(this);
    m_root->setContentsMargins(24, 24, 24, 24);
    rebuild();
}

void WelcomePage::applyTheme() { rebuild(); }

void WelcomePage::rebuild() {
    m_zone = nullptr;
    // Don sach layout cu
    while (QLayoutItem* it = m_root->takeAt(0)) {
        if (QWidget* w = it->widget()) w->deleteLater();
        delete it;
    }
    const ThemeTokens& t = BrandTheme::tokens();
    const bool hc = BrandTheme::mode() == BrandTheme::Mode::HighContrast;

    setObjectName(QStringLiteral("welcomePage"));
    setStyleSheet(QStringLiteral("QWidget#welcomeCol, QFrame#dropZone { background:transparent; }"));
    m_grid = QPixmap();   // ve lai luoi theo theme moi
    update();

    auto* col = new QWidget;
    col->setObjectName(QStringLiteral("welcomeCol"));
    col->setFixedWidth(480);
    auto* v = new QVBoxLayout(col);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);

    // Logo
    auto* logo = new QLabel;
    logo->setPixmap(BrandTheme::logoPixmap(64));
    logo->setAlignment(Qt::AlignCenter);
    if (!hc) {
        auto* sh = new QGraphicsDropShadowEffect(logo);
        sh->setBlurRadius(32);
        sh->setOffset(0, 8);
        QColor sc = BrandTheme::toColor(t.accent);
        sc.setAlpha(BrandTheme::mode() == BrandTheme::Mode::Dark ? 90 : 70);
        sh->setColor(sc);
        logo->setGraphicsEffect(sh);
    }
    v->addWidget(logo);
    v->addSpacing(16);

    // Tieu de (Baloo 2)
    // DB-GD v8: chu nhan trong ten ("Tor" mau app cTxt) — khuon: mau app chi o cho co dinh.
    auto* title = new QLabel(QStringLiteral("<span style=\"color:%1\">Tor</span>Reader PDF")
                                 .arg(BrandTheme::qssColor(t.cTxt)));
    title->setTextFormat(Qt::RichText);
    QFont tf(BrandTheme::dispFamily());
    tf.setPixelSize(32);
    tf.setWeight(QFont::DemiBold);
    title->setFont(tf);
    title->setAlignment(Qt::AlignCenter);
    setLabelColor(title, t.fg);
    v->addWidget(title);
    v->addSpacing(8);

    auto* sub = new QLabel(tr("Read, mark up and sign large drawing sets."));
    sub->setFont(bodyFont(14));
    sub->setAlignment(Qt::AlignCenter);
    setLabelColor(sub, t.fgDim);
    v->addWidget(sub);
    v->addSpacing(32);

    // Vung tha: nut chinh + goi y, vien net dut bo 20px
    auto* zone = new QFrame;
    zone->setObjectName(QStringLiteral("dropZone"));
    m_zone = zone;
    m_zoneNormal = QStringLiteral("QFrame#dropZone { background:transparent; border:2px dashed %1; border-radius:20px; }")
                       .arg(C(hc ? t.border : t.sliderHover));
    m_zoneOver = QStringLiteral("QFrame#dropZone { background:%1; border:2px solid %2; border-radius:20px; }")
                     .arg(hc ? QStringLiteral("rgba(255,255,255,30)") : QStringLiteral("rgba(31,95,175,24)"),
                          C(hc ? t.cTxt : t.accent));
    zone->setStyleSheet(m_zoneNormal);
    auto* zv = new QVBoxLayout(zone);
    zv->setContentsMargins(32, 28, 32, 24);
    zv->setSpacing(0);

    auto* openBtn = new QPushButton(tr("Open PDF…"));
    openBtn->setIcon(BrandTheme::iconColored(QStringLiteral("folder-open"),
                                             BrandTheme::toColor(hc ? t.cTxt : t.cOn)));
    openBtn->setIconSize(QSize(18, 18));
    openBtn->setCursor(Qt::PointingHandCursor);
    openBtn->setToolTip(tr("Open a PDF (Ctrl+O)"));
    openBtn->setFixedSize(176, 40);
    openBtn->setFont(bodyFont(14, QFont::DemiBold));
    openBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background:%1; color:%2; border:%3; border-radius:20px; padding:0 20px; min-height:36px; }"
        "QPushButton:hover { background:%4; border-color:%7; }"
        "QPushButton:pressed { background:%5; }"
        "QPushButton:focus { border:2px solid %6; }")
        .arg(hc ? QStringLiteral("transparent") : C(t.accent),
             hc ? C(t.cTxt) : C(t.cOn),
             QStringLiteral("2px solid ") + (hc ? C(t.cTxt) : C(t.accent)),
             hc ? C(t.hoverBg) : C(t.cBtn),
             hc ? C(t.selBg) : C(t.cBtn),
             C(t.cRing), hc ? C(t.cTxt) : C(t.cBtn)));
    if (!hc) {   // bong mem mau app: nut cung giong 'keo deo' voi logo
        auto* bs = new QGraphicsDropShadowEffect(openBtn);
        bs->setBlurRadius(16);
        bs->setOffset(0, 4);
        QColor sc = BrandTheme::toColor(t.accent);
        sc.setAlpha(BrandTheme::mode() == BrandTheme::Mode::Dark ? 80 : 70);
        bs->setColor(sc);
        openBtn->setGraphicsEffect(bs);
    }
    connect(openBtn, &QPushButton::clicked, this, &WelcomePage::openRequested);
    auto* btnRow = new QHBoxLayout;
    btnRow->addStretch();
    btnRow->addWidget(openBtn);
    btnRow->addStretch();
    zv->addLayout(btnRow);
    zv->addSpacing(16);

    auto* hintRow = new QHBoxLayout;
    hintRow->setSpacing(8);
    hintRow->addStretch();
    auto* hint = new QLabel(tr("or drop a PDF here  ·  press"));
    hint->setFont(bodyFont(13));
    setLabelColor(hint, t.fgDim);
    hintRow->addWidget(hint);
    auto* key = new QLabel(QStringLiteral("Ctrl+O"));
    QFont kf(BrandTheme::bodyFamily());   // DB-GD v10: chu than — O tron rong, 0 hep (mono lam hai ky tu giong nhau)
    kf.setPixelSize(13);
    kf.setWeight(QFont::DemiBold);
    key->setFont(kf);
    key->setAlignment(Qt::AlignCenter);
    key->setStyleSheet(QStringLiteral("background:%1; color:%2; border:1px solid %3; border-radius:6px; padding:1px 6px;")
                           .arg(C(t.bgAlt), C(t.fg), C(t.sliderBg)));
    hintRow->addWidget(key);
    hintRow->addStretch();
    zv->addLayout(hintRow);
    v->addWidget(zone);

    // Gan day — the 480px, vien 1px, bo 20px: cung truc voi khoi tren
    const QStringList recent = recentFiles();
    if (!recent.isEmpty()) {
        v->addSpacing(32);
        auto* card = new QFrame;
        card->setObjectName(QStringLiteral("recentCard"));
        card->setStyleSheet(QStringLiteral(
            "QFrame#recentCard { background:%1; border:1px solid %2; border-radius:20px; }")
            .arg(C(t.panel), BrandTheme::mode() == BrandTheme::Mode::Dark ? QStringLiteral("rgba(255,255,255,30)") : C(t.border)));
        auto* cv = new QVBoxLayout(card);
        cv->setContentsMargins(8, 12, 8, 8);
        cv->setSpacing(0);
        auto* head = new QLabel(tr("Recent"));
        head->setFont(bodyFont(13, QFont::DemiBold));
        head->setContentsMargins(12, 0, 0, 0);
        setLabelColor(head, t.fgDim);
        cv->addWidget(head);
        cv->addSpacing(4);
        for (const QString& path : recent) {
            const QFileInfo fi(path);
            auto* row = new QPushButton;
            row->setObjectName(QStringLiteral("recentRow"));
            row->setCursor(Qt::PointingHandCursor);
            row->setFixedHeight(56);
            row->setFocusPolicy(Qt::StrongFocus);
            if (fi.fileName().size() > 34) row->setToolTip(fi.fileName());   // chi khi ten bi cat
            row->setStyleSheet(QStringLiteral(
                "QPushButton#recentRow { background:transparent; border:2px solid transparent; border-radius:14px; text-align:left; padding:0; min-height:52px; }"
                "QPushButton#recentRow:hover { background:%1; }"
                "QPushButton#recentRow:focus { border:2px solid %2; }")
                .arg(BrandTheme::mode() == BrandTheme::Mode::Dark ? QStringLiteral("rgba(255,255,255,20)") : C(t.cTint), C(t.cRing)));
            auto* h = new QHBoxLayout(row);
            h->setContentsMargins(12, 0, 12, 0);
            h->setSpacing(12);
            auto* ic = new QLabel;
            ic->setPixmap(BrandTheme::iconColored(QStringLiteral("file-text"),
                                                  BrandTheme::toColor(t.fgDim)).pixmap(24, 24));
            ic->setFixedSize(24, 24);
            ic->setAttribute(Qt::WA_TransparentForMouseEvents);
            h->addWidget(ic);
            auto* tx = new QVBoxLayout;
            tx->setSpacing(2);
            auto* nm = new ElideLabel(Qt::ElideMiddle);
            nm->setText(fi.fileName());
            nm->setFont(bodyFont(14, QFont::DemiBold));
            nm->setFixedHeight(20);
            nm->m_color = t.fg;
            auto* dr = new ElideLabel(Qt::ElideMiddle);
            {
                QString dir = QDir::toNativeSeparators(fi.absolutePath());
                const QString home = QDir::toNativeSeparators(QDir::homePath());
                if (dir == home || dir.startsWith(home + QDir::separator())) dir = QStringLiteral("~") + dir.mid(home.size());
                dr->setText(dir);
            }
            dr->setFont(bodyFont(13));
            dr->setFixedHeight(18);
            dr->m_color = t.fgDim;
            tx->addStretch();
            tx->addWidget(nm);
            tx->addWidget(dr);
            tx->addStretch();
            h->addLayout(tx, 1);
            auto* meta = new QLabel(QStringLiteral("%1\n%2").arg(humanSize(fi.size()),
                                    fi.lastModified().toString(QStringLiteral("dd MMM yyyy"))));
            QFont mf(BrandTheme::monoFamily());
            mf.setPixelSize(12);
            meta->setFont(mf);
            meta->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            meta->setAttribute(Qt::WA_TransparentForMouseEvents);
            setLabelColor(meta, t.fgDim);
            h->addWidget(meta);
            connect(row, &QPushButton::clicked, this, [this, path]() { emit openPathRequested(path); });
            if (cv->count() > 2) {
                auto* div = new QFrame;
                div->setFixedHeight(1);
                div->setStyleSheet(QStringLiteral("background:%1; margin:0 14px;").arg(C(t.border)));
                cv->addWidget(div);
            }
            cv->addWidget(row);
        }
        v->addWidget(card);
    }

    m_root->addStretch(3);
    m_root->addWidget(col, 0, Qt::AlignHCenter);
    m_root->addStretch(4);
}

void WelcomePage::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    QTimer::singleShot(0, this, [this]() {
        if (isVisible()) setFocus(Qt::OtherFocusReason);
    });
}

// Nen: mau canvas + luoi ban ve rat mo (40px, vach dam moi 160px, thang hang voi thuoc ke), mo dan ra ngoai tam.
void WelcomePage::paintEvent(QPaintEvent*) {
    const ThemeTokens& t = BrandTheme::tokens();
    QPainter p(this);
    p.fillRect(rect(), BrandTheme::toColor(t.canvas));
    if (BrandTheme::mode() == BrandTheme::Mode::HighContrast) return;
    const qreal dpr = devicePixelRatioF();
    const QSize sz = size();
    if (m_grid.isNull() || m_grid.size() != sz * dpr) {
        QImage img(sz * dpr, QImage::Format_ARGB32_Premultiplied);
        img.setDevicePixelRatio(dpr);
        img.fill(Qt::transparent);
        QPainter g(&img);
        QColor lc = BrandTheme::toColor(t.fg);
        const bool dk = BrandTheme::mode() == BrandTheme::Mode::Dark;
        // Luoi CUNG he voi thuoc ke: goc (16,16) = goc thuoc, cach 40 px (= 5 vach 8 px), vach dam moi 160 px = cho thuoc ghi so.
        const int step = 40, org = 16;
        for (int x = org; x < sz.width(); x += step) {
            const bool major = (x - org) % (step * 4) == 0;
            lc.setAlpha(dk ? (major ? 34 : 17) : (major ? 30 : 15));
            g.setPen(QPen(lc, 1));
            g.drawLine(x, 0, x, sz.height());
        }
        for (int y = org; y < sz.height(); y += step) {
            const bool major = (y - org) % (step * 4) == 0;
            lc.setAlpha(dk ? (major ? 34 : 17) : (major ? 30 : 15));
            g.setPen(QPen(lc, 1));
            g.drawLine(0, y, sz.width(), y);
        }
        // Mo dan: giu luoi o mep, tam trong (noi dung) gan nhu khong thay
        g.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        QRadialGradient rg(QPointF(sz.width() / 2.0, sz.height() * 0.45), qMax(sz.width(), sz.height()) * 0.6);
        rg.setColorAt(0.0, QColor(0, 0, 0, 0));
        rg.setColorAt(0.35, QColor(0, 0, 0, 40));
        rg.setColorAt(1.0, QColor(0, 0, 0, 255));
        g.fillRect(QRect(QPoint(0, 0), sz), rg);
        g.end();
        m_grid = QPixmap::fromImage(img);
    }
    // DB-GD v6: quang sang mem mau app sau logo — chieu sau cho nen phang (Toi can nhat; Sang rat nhe)
    {
        QColor gc = BrandTheme::toColor(t.accent);
        const bool dk = BrandTheme::mode() == BrandTheme::Mode::Dark;
        QRadialGradient glow(QPointF(sz.width() / 2.0, sz.height() * 0.36), 340);
        gc.setAlpha(dk ? 46 : 34);   // Sang 20 -> 34: halo gan nhu vo hinh, khac chat lieu voi Toi
        glow.setColorAt(0.0, gc);
        gc.setAlpha(0);
        glow.setColorAt(1.0, gc);
        p.fillRect(rect(), glow);
    }
    p.drawPixmap(0, 0, m_grid);

    {   // db opus dot 22: chu thich mono o goc duoi-phai (cung giong voi thuoc ke) — khoang trong co cau truc, khong chiem cho noi dung
        QFont cf(BrandTheme::monoFamily());
        cf.setPixelSize(12);
        p.setFont(cf);
        p.setPen(BrandTheme::toColor(t.fgDim));
        const QString cap = QStringLiteral("TorReader PDF \u00B7 v%1").arg(QCoreApplication::applicationVersion());
        p.drawText(QRect(0, sz.height() - 28, sz.width() - 24, 16), Qt::AlignRight | Qt::AlignVCenter, cap);
    }

    // Thuoc ke mong o mep tren + mep trai (nhan mono, 10px) — giong to ban ve.
    // Vong 16 (verifier): CO tai lieu dang mo thi KHONG ve thuoc — nguoi dung
    // khong lan trong giua tab Home va tab tep.
    if (m_fileOpen) { p.end(); return; }
    {
        QColor rc = BrandTheme::toColor(t.fgDim);
        rc.setAlpha(150);   // vach chia mo hon so (so phai doc duoc >= 4.5:1)
        const QColor numC = BrandTheme::toColor(t.fgDim);
        QColor bg = BrandTheme::toColor(t.canvas);
        p.fillRect(QRect(0, 0, sz.width(), 16), bg);
        p.fillRect(QRect(0, 0, 16, sz.height()), bg);
        QColor line = BrandTheme::toColor(t.border);
        p.setPen(line);
        p.drawLine(0, 16, sz.width(), 16);
        p.drawLine(16, 0, 16, sz.height());
        QFont f(BrandTheme::monoFamily());
        f.setPixelSize(10);
        p.setFont(f);
        p.setPen(rc);
        for (int x = 16; x < sz.width(); x += 8) {
            const int n = (x - 16) / 8;
            const int len = n % 5 == 0 ? 8 : 4;
            p.setPen(rc);
            p.drawLine(x, 16 - len, x, 16);
            p.setPen(numC);
            if (n % 20 == 0 && n > 0) p.drawText(QPoint(x + 3, 10), QString::number(n * 8));
        }
        for (int y = 16; y < sz.height(); y += 8) {
            const int n = (y - 16) / 8;
            const int len = n % 5 == 0 ? 8 : 4;
            p.setPen(rc);
            p.drawLine(16 - len, y, 16, y);
            p.setPen(numC);
            if (n % 20 == 0 && n > 0) {
                p.save();
                p.translate(10, y + 3);
                p.rotate(-90);
                p.drawText(QPoint(0, 0), QString::number(n * 8));
                p.restore();
            }
        }
    }
}

void WelcomePage::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    m_grid = QPixmap();
}

// Keo tep PDF vao: vung tha doi sang vien lien + nen nhan (160ms do Qt khong co easing QSS; doi tuc thoi).
void WelcomePage::dragEnterEvent(QDragEnterEvent* e) {
    if (!e->mimeData()->hasUrls()) return;
    e->acceptProposedAction();
    if (m_zone) m_zone->setStyleSheet(m_zoneOver);
}
void WelcomePage::dragLeaveEvent(QDragLeaveEvent* e) {
    QWidget::dragLeaveEvent(e);
    if (m_zone) m_zone->setStyleSheet(m_zoneNormal);
}
void WelcomePage::dropEvent(QDropEvent* e) {
    if (m_zone) m_zone->setStyleSheet(m_zoneNormal);
    for (const QUrl& url : e->mimeData()->urls())
        if (url.isLocalFile() && url.toLocalFile().endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive))
            emit openPathRequested(url.toLocalFile());
}
