#include "BrandTheme.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QEvent>
#include <QHash>
#include <QAction>
#include <QLineEdit>
#include <QIcon>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPixmapCache>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOption>
#include <QSvgRenderer>
#include <utility>

namespace BrandTheme {

namespace {

const char* kFontFiles[5] = {
    ":/brand/fonts/Baloo2-600.ttf",
    ":/brand/fonts/BeVietnamPro-400.ttf",
    ":/brand/fonts/BeVietnamPro-500.ttf",
    ":/brand/fonts/BeVietnamPro-600.ttf",
    ":/brand/fonts/BeVietnamPro-700.ttf",
};

int gFontIds[5] = { -1, -1, -1, -1, -1 };
bool gFontsLoaded = false;

Mode gMode = Mode::Light;

} // namespace

namespace {

QColor disabledStroke(const ThemeTokens& t) {
    QColor c = toColor(t.fgDim);
    if (!c.isValid()) c = QColor(t.fgDim);
    c.setAlphaF(0.4);
    return c;
}

} // namespace

// ── Tokens (mau hex chi o day) ──────────────────────────────────────────

ThemeTokens tokensLight() {
    return {
        "#FFFFFF", // bg
        "#F4F6FA", // bgAlt
        "#E3E7EF", // deskBg
        "#1B2433", // fg
        "#667085", // fgDim
        "#E3E7EF", // border
        "#1F5FAF", // accent
        "#174682", // focus
        "#e2eaf5", // selBg (= cTint)
        "#174682", // selFg (= cTxt)
        "#fdf3df", // warnBg
        "#EEF1F6", // hoverBg
        "#C9D0DD", // sliderBg
        "#AEB8C9", // sliderHover
        "#1F5FAF", // sliderActive
        "#F4F6FA", // panel
        "#FBFCFE", // canvas
        "#1F5FAF", // cBtn (vong 42: khuon Maketo — nut chinh dung mau app, khong navy)
        "#FFFFFF", // cOn
        "#174682", // cTxt
        "#e2eaf5", // cTint
        "#174682", // cRing
        "rgba(31,95,175,0.35)", // shadow
    };
}

ThemeTokens tokensDark() {
    return {
        "#161A23", // bg
        "#1D222D", // bgAlt
        "#12151C", // deskBg
        "#E6EAF2", // fg
        "#9AA3B5", // fgDim
        "#2B3341", // border
        "#1F5FAF", // accent
        "#749ccd", // focus
        "#182b45", // selBg (= cTint)
        "#749ccd", // selFg (= cTxt)
        "#4b3a1c", // warnBg
        "#2C3444", // hoverBg
        "#3A4455", // sliderBg
        "#4B586D", // sliderHover
        "#749ccd", // sliderActive
        "#1D222D", // panel
        "#12151C", // canvas
        "#1F5FAF", // cBtn (vong 42: khuon Maketo — nut chinh dung mau app, khong navy)
        "#FFFFFF", // cOn
        "#749ccd", // cTxt
        "#182b45", // cTint
        "#749ccd", // cRing
        "rgba(31,95,175,0.35)", // shadow
    };
}

ThemeTokens tokensHC() {
    return {
        "#000000", // bg
        "#000000", // bgAlt
        "#000000", // deskBg
        "#FFFFFF", // fg
        "#D6D6DD", // fgDim
        "#6FC3DF", // border
        "#1F5FAF", // accent
        "#F38518", // focus
        "rgba(255,255,255,0.18)", // selBg
        "#FFFFFF", // selFg
        "rgba(255,255,255,0.10)", // warnBg
        "rgba(255,255,255,0.10)", // hoverBg
        "rgba(111,195,223,0.60)", // sliderBg
        "rgba(111,195,223,0.80)", // sliderHover
        "rgba(111,195,223,1.0)", // sliderActive
        "#000000", // panel
        "#000000", // canvas
        "#000000", // cBtn
        "#FFFFFF", // cOn
        "#1AEBFF", // cTxt
        "transparent", // cTint
        "#F38518", // cRing
        "none", // shadow
    };
}

ThemeTokens tokensFor(Mode m) {
    switch (m) {
    case Mode::Dark: return tokensDark();
    case Mode::HighContrast: return tokensHC();
    case Mode::Light:
    default: return tokensLight();
    }
}

namespace {
ThemeTokens gLightTok = tokensLight();
ThemeTokens gDarkTok = tokensDark();
ThemeTokens gHcTok = tokensHC();
} // namespace

const ThemeTokens& tokens() {
    switch (mode()) {
    case Mode::Dark: return gDarkTok;
    case Mode::HighContrast: return gHcTok;
    case Mode::Light:
    default: return gLightTok;
    }
}

// ── Mode ────────────────────────────────────────────────────────────────

void setMode(Mode m) { gMode = m; }
Mode mode() { return gMode; }

QString modeName(Mode m) {
    switch (m) {
    case Mode::Dark: return "dark";
    case Mode::HighContrast: return "hc";
    case Mode::Light:
    default: return "light";
    }
}

Mode modeFromName(const QString& name) {
    QString s = name.toLower();
    if (s == "dark") return Mode::Dark;
    if (s == "hc" || s == "highcontrast" || s == "high-contrast") return Mode::HighContrast;
    return Mode::Light;
}

} // namespace BrandTheme

// darkHC / lightHC (o not cuc bo, dung chung BrandTheme; ten giu lai cho tuong thich)
ThemeTokens darkHC() {
    return BrandTheme::tokensFor(BrandTheme::mode() == BrandTheme::Mode::HighContrast
                                       ? BrandTheme::Mode::HighContrast
                                       : BrandTheme::Mode::Dark);
}
ThemeTokens lightHC() {
    return BrandTheme::tokensFor(BrandTheme::Mode::Light);
}

namespace BrandTheme {

// ── Fonts ───────────────────────────────────────────────────────────────

bool loadFonts() {
    if (gFontsLoaded) {
        QStringList fam0 = QFontDatabase::applicationFontFamilies(gFontIds[0]);
        QStringList fam1 = QFontDatabase::applicationFontFamilies(gFontIds[1]);
        return fam0.contains("Baloo 2", Qt::CaseInsensitive) &&
               fam1.contains("Be Vietnam Pro", Qt::CaseInsensitive);
    }
    bool ok = true;
    for (int i = 0; i < 5; ++i) {
        gFontIds[i] = QFontDatabase::addApplicationFont(kFontFiles[i]);
        if (gFontIds[i] < 0) ok = false;
    }
    gFontsLoaded = true;
    QStringList fam0 = QFontDatabase::applicationFontFamilies(gFontIds[0]);
    QStringList fam1 = QFontDatabase::applicationFontFamilies(gFontIds[1]);
    return ok && fam0.contains("Baloo 2", Qt::CaseInsensitive) &&
           fam1.contains("Be Vietnam Pro", Qt::CaseInsensitive);
}

QString dispFamily() { return "Baloo 2"; }
QString bodyFamily() { return "Be Vietnam Pro"; }

QString monoFamily() {
    if (QFontDatabase::families().contains("Cascadia Mono", Qt::CaseInsensitive))
        return "Cascadia Mono";
    if (QFontDatabase::families().contains("Consolas", Qt::CaseInsensitive))
        return "Consolas";
    return "DejaVu Sans Mono";   // Linux: khong co Consolas thi nhan "mono" (p.2, Ctrl+0) khong thanh chu ti le
}

QStringList fontReport() {
    QStringList out;
    out.reserve(5);
    for (int i = 0; i < 5; ++i) {
        int id = gFontIds[i];
        if (id < 0) id = QFontDatabase::addApplicationFont(kFontFiles[i]);
        QStringList fam = QFontDatabase::applicationFontFamilies(id);
        if (fam.isEmpty()) {
            out << QString("FAIL %1").arg(kFontFiles[i]);
        } else {
            out << QString("%1 -> %2").arg(kFontFiles[i]).arg(fam.join(","));
        }
    }
    return out;
}

// ── Icons ───────────────────────────────────────────────────────────────

static QString svgRgb(const QColor& c) { return c.name(QColor::HexRgb); }
static qreal svgOpacity(const QColor& c) { return c.alphaF(); }

static QPixmap renderSvgData(const QByteArray& data, const QColor& color, const QSize& size, qreal dpr) {
    QString svg = QString::fromUtf8(data);
    svg.replace("stroke=\"currentColor\"",
                QString("stroke=\"%1\" stroke-opacity=\"%2\"")
                    .arg(svgRgb(color))
                    .arg(svgOpacity(color), 0, 'f', 3));
    svg.replace("stroke-width=\"2\"", "stroke-width=\"1.9\"");

    QSvgRenderer renderer(svg.toUtf8());
    if (!renderer.isValid()) return QPixmap();

    QPixmap pix(qMax(1, qRound(size.width() * dpr)), qMax(1, qRound(size.height() * dpr)));
    pix.setDevicePixelRatio(dpr);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    renderer.render(&painter, QRectF(QPointF(), QSizeF(size)));
    painter.end();
    return pix;
}

static QPixmap renderSvg(const QString& path, const QColor& color, int nominal, qreal dpr) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QPixmap();
    return renderSvgData(file.readAll(), color, QSize(nominal, nominal), dpr);
}

namespace {
// Keep the SVG and its theme colours until Qt actually paints an icon. Building
// every size/state here used to rasterize 9-12 bitmaps per toolbar/menu action
// before the first window could be shown. QPixmapCache bounds the on-demand
// bitmap memory across icons and DPI changes.
class SvgIconEngine final : public QIconEngine {
public:
    SvgIconEngine(QByteArray data, QString key, QColor normal, QColor disabled,
                  QColor active, QColor checkedActive, bool singleColor = false)
        : m_data(std::move(data)), m_key(std::move(key)), m_normal(normal),
          m_disabled(disabled), m_active(active), m_checkedActive(checkedActive), m_singleColor(singleColor) {}

    QIconEngine* clone() const override { return new SvgIconEngine(*this); }
    bool isNull() override { return m_data.isEmpty(); }
    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.0);
    }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        if (size.isEmpty() || scale <= 0.0) return {};
        const QColor color = mode == QIcon::Disabled ? m_disabled
            : mode == QIcon::Active ? (state == QIcon::On ? m_checkedActive : m_active) : m_normal;
        const QString key = QStringLiteral("tr-brand/%1/%2/%3x%4/%5/%6")
            .arg(m_key, color.name(QColor::HexArgb)).arg(size.width()).arg(size.height()).arg(scale).arg(int(mode));
        QPixmap pix;
        if (!QPixmapCache::find(key, &pix)) {
            pix = renderSvgData(m_data, color, size, scale);
            if (!pix.isNull() && ((m_singleColor && mode != QIcon::Normal) || mode == QIcon::Selected)) {
                QStyleOption option;
                option.palette = qApp->palette();
                pix = qApp->style()->generatedIconPixmap(mode, pix, &option);
            }
            if (!pix.isNull()) QPixmapCache::insert(key, pix);
        }
        return pix;
    }
    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override {
        const auto pix = scaledPixmap(rect.size(), mode, state, painter->device()->devicePixelRatioF());
        painter->drawPixmap(rect, pix);
    }
private:
    QByteArray m_data;
    QString m_key;
    QColor m_normal, m_disabled, m_active, m_checkedActive;
    bool m_singleColor;
};
}

QIcon icon(const QString& name) {
    QString cacheKey = name + QLatin1Char('|') + modeName(mode());
    static QHash<QString, QIcon> cache;
    if (cache.contains(cacheKey)) return cache[cacheKey];

    QString path = QString(":/brand/icons/%1.svg").arg(name);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        cache[cacheKey] = QIcon();
        return QIcon();
    }

    const ThemeTokens& t = tokens();
    QColor normalColor = toColor(t.fg);
    QColor dColor = disabledStroke(t);
    QColor activeColor = toColor(t.cTxt);

    // Checked hover stays white on the solid accent background in Dark/HC.
    const QColor checkedActive = mode() == Mode::Light ? activeColor : QColor(Qt::white);
    QIcon ico(new SvgIconEngine(file.readAll(), cacheKey, normalColor, dColor, activeColor, checkedActive));

    cache[cacheKey] = ico;
    return ico;
}

QIcon iconColored(const QString& name, const QColor& c) {
    // Co cache: updateToolCardsEnabled goi lai moi lan doi tab => render SVG 3 co x N the = ~200 ms tren UI (UX_THAT stall).
    static QHash<QString, QIcon> cache;
    const QString key = name + QLatin1Char('|') + c.name(QColor::HexArgb);
    const auto hit = cache.constFind(key);
    if (hit != cache.constEnd()) return *hit;
    QString path = QString(":/brand/icons/%1.svg").arg(name);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QIcon();

    QIcon ico(new SvgIconEngine(file.readAll(), key, c, c, c, c, true));
    cache.insert(key, ico);
    return ico;
}

// ── Logo ────────────────────────────────────────────────────────────────

QPixmap logoPixmap(int px) {
    QSvgRenderer renderer(QString(QStringLiteral(":/brand/logo/tor.svg")));
    if (!renderer.isValid()) return QPixmap();
    QPixmap pix(px, px);
    pix.setDevicePixelRatio(1.0);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    renderer.render(&painter, QRectF(0, 0, px, px));
    return pix;
}

// ── QSS an toan / Palette / Apply ─────────────────────────────────────

QString qssColor(const char* tokenValue) {
    QString v = QString::fromLatin1(tokenValue);
    static const QRegularExpression re(R"(^rgba\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*([0-9.]+)\s*\)$)");
    QRegularExpressionMatch match = re.match(v);
    if (match.hasMatch()) {
        int r = match.captured(1).toInt();
        int g = match.captured(2).toInt();
        int b = match.captured(3).toInt();
        qreal f = match.captured(4).toDouble();
        int a = (f <= 1.0) ? qRound(f * 255.0) : qRound(f);
        return QString("rgba(%1,%2,%3,%4)").arg(r).arg(g).arg(b).arg(a);
    }
    if (v == QLatin1String("none") || v == QLatin1String("transparent"))
        return QLatin1String("transparent");
    return v;
}

QColor toColor(const char* tokenValue) {
    QString v = QString::fromLatin1(tokenValue);
    static const QRegularExpression re(R"(^rgba\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*([0-9.]+)\s*\)$)");
    QRegularExpressionMatch match = re.match(v);
    if (match.hasMatch()) {
        int r = match.captured(1).toInt();
        int g = match.captured(2).toInt();
        int b = match.captured(3).toInt();
        qreal f = match.captured(4).toDouble();
        int a = (f <= 1.0) ? qRound(f * 255.0) : qRound(f);
        return QColor(r, g, b, a);
    }
    if (v == QLatin1String("none") || v == QLatin1String("transparent"))
        return QColor(Qt::transparent);
    return QColor(v);
}

namespace {

QString tabClosePng(Mode m, bool hover) {
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) return QString();
    QDir dir(base);
    if (!dir.mkpath(QStringLiteral("brand"))) return QString();
    QString file = dir.filePath(QStringLiteral("brand/tab-close%1-%2.png")
                                    .arg(hover ? QStringLiteral("-hover") : QString())
                                    .arg(modeName(m)));
    const ThemeTokens& t = tokensFor(m);
    QPixmap pix = renderSvg(QStringLiteral(":/brand/icons/x.svg"),
                            hover ? toColor(t.fg) : toColor(t.fgDim), 22, 1.0);
    if (pix.isNull() || !pix.save(file, "PNG")) return QString();
    return file;
}

QString comboArrowPng(Mode m) {
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) return QString();
    QDir dir(base);
    if (!dir.mkpath(QStringLiteral("brand"))) return QString();
    QString file = dir.filePath(QStringLiteral("brand/combo-arrow-%1.png").arg(modeName(m)));
    const ThemeTokens& t = tokensFor(m);
    QPixmap pix = renderSvg(QStringLiteral(":/brand/icons/chevron-down.svg"), toColor(t.fgDim), 28, 1.0);
    if (pix.isNull() || !pix.save(file, "PNG")) return QString();
    return file;
}


// Hop tick / nut tron: ve san PNG de luon thay ro o ca 3 che do (QSS khong co indicator => nen/vien trung mau).
QString checkIndicatorPng(Mode m, bool radio, bool checked) {
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) return QString();
    QDir dir(base);
    if (!dir.mkpath(QStringLiteral("brand"))) return QString();
    QString file = dir.filePath(QStringLiteral("brand/%1-%2-%3.png")
                                    .arg(radio ? QStringLiteral("radio") : QStringLiteral("check"))
                                    .arg(checked ? QStringLiteral("on") : QStringLiteral("off"))
                                    .arg(modeName(m)));
    const ThemeTokens& t = tokensFor(m);
    const int S = 36;
    QPixmap pix(S, S);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r(2.5, 2.5, S - 5.0, S - 5.0);
    const QColor on = toColor(t.cBtn);
    // HC: cBtn (den) trung nen => vien/vong phai dung fg de khung khong bien mat (DB14-01)
    const QColor edge = (m == Mode::HighContrast) ? toColor(t.fg) : on;
    if (!radio) {
        if (checked) { p.setPen(m == Mode::HighContrast ? QPen(edge, 2.0) : QPen(Qt::NoPen)); p.setBrush(on); }
        else         { p.setPen(QPen(toColor(t.fgDim), 2.0)); p.setBrush(toColor(t.bg)); }
        p.drawRoundedRect(r, 7, 7);
        if (checked) {
            QPixmap tick = renderSvg(QStringLiteral(":/brand/icons/check.svg"), QColor(Qt::white), 24, 1.0);
            if (!tick.isNull()) p.drawPixmap(6, 6, tick);
        }
    } else {
        p.setPen(QPen(checked ? edge : toColor(t.fgDim), 2.0));
        p.setBrush(toColor(t.bg));
        p.drawEllipse(r);
        if (checked) { p.setPen(Qt::NoPen); p.setBrush(edge); p.drawEllipse(QRectF(10, 10, S - 20.0, S - 20.0)); }
    }
    p.end();
    if (!pix.save(file, "PNG")) return QString();
    return file;
}
} // namespace

QPalette paletteFor(Mode m) {
    const ThemeTokens& t = tokensFor(m);
    QPalette pal;
    auto setRole = [&](QPalette::ColorRole role, const char* token) {
        pal.setColor(role, toColor(token));
    };
    setRole(QPalette::Window, t.bg);
    setRole(QPalette::WindowText, t.fg);
    setRole(QPalette::Base, t.bg);
    setRole(QPalette::AlternateBase, t.bgAlt);
    setRole(QPalette::Text, t.fg);
    setRole(QPalette::Button, t.bgAlt);
    setRole(QPalette::ButtonText, t.fg);
    setRole(QPalette::ToolTipBase, t.bgAlt);
    setRole(QPalette::ToolTipText, t.fg);
    setRole(QPalette::PlaceholderText, t.fgDim);
    setRole(QPalette::Link, t.cTxt);
    setRole(QPalette::BrightText, t.cOn);
    setRole(QPalette::Highlight, (m == Mode::HighContrast) ? t.cTxt : t.accent);
    setRole(QPalette::HighlightedText, (m == Mode::HighContrast) ? t.bg : "#FFFFFF");
    pal.setColor(QPalette::Disabled, QPalette::WindowText, toColor(t.fgDim));
    pal.setColor(QPalette::Disabled, QPalette::Text, toColor(t.fgDim));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, toColor(t.fgDim));
    return pal;
}

namespace {

QString buildQss(const ThemeTokens& t) {
    // Dung ten thay cho so de trach loi so sot (xem %6 bi thieu truoc day).
    QString qss = QString::fromUtf8(R"QSS(
QMainWindow, QWidget                    { background:@bg@; color:@fg@; }
/* LOI_CHU_2510-3: tay cam splitter 1px khong the keo duoc (qua mong de nguoc
   chuot). Rong 7px de bam — nen @bg@ voi vien trai 1px @border@ nen mat dit
   van la mot vach mong nhu cu, nhung vung bat chuot rong hon. */
QSplitter::handle:horizontal               { background:@bgAlt@; border-left:1px solid @border@; width:7px; }
/* DB-GD (C3): tay cam la MOT DAI 8px co nen rieng (khong con la khoang trang trong dai cuon) —
   vach ve = vung bat chuot; re vao thi sang mau app de biet keo duoc. */
QSplitter::handle:horizontal:hover         { background:@hoverBg@; border-left:2px solid @focus@; }
QSplitter::handle:horizontal:pressed       { background:@selBg@; border-left:2px solid @focus@; }
QSplitter::handle:vertical                 { background:@border@; height:1px; }
/* LOI_CHU_2510-2 (Z1, thay WIP Z2): top bar 59px @100% DPI — 2 nguyen nhan do bang
   probe: (a) QSS padding-ngang cua QToolBar bi QStyleSheetStyle gan LAN vao margin
   doc cua layout (padding:0px 8px ⇒ layout margin 8/8 ⇒ +16px); (b) nut cao.
   Sua: padding 4 gia tri (chi le TRAI 6, PHAI 0 ⇒ het leak) + nut min-height 32,
   padding doc 1 ⇒ nut 38-41px ⇒ hang toolbar chinh ~42px; icon 20 giu nguyen;
   o so trang (28px)/zoom (28px) khong bi cat. 125/150% DPI leo thang theo ti le. */
QToolBar                                { background:@bgAlt@; border-bottom:1px solid @border@; spacing:2px; padding:0px 0px 0px 6px; margin:0px; }
QToolBar::separator                     { background:@border@; width:1px; margin:4px 3px; }
QToolButton                             { color:@fg@; padding:2px 6px; border:2px solid transparent; background:transparent; border-radius:@rCtl@; }
QToolButton:hover                       { border:@hoverBorder@; background:@hoverBg@; border-radius:@rCtl@; }
QToolButton:checked                     { background:@toolChkBg@; color:@toolChkFg@; border:@toolChkBorder@; border-radius:@rCtl@; }
QToolButton[modeToggle="true"]:checked  { background:@border@; color:@fg@; border:2px solid transparent; border-radius:@rCtl@; }
/* B4 (SPEC_DC): nut thanh cong cu deu co; nut » (overflow) co quy rieng 26px o duoi */
QToolBar QToolButton                     { min-width:32px; min-height:32px; padding:1px 6px; }
QToolButton#thumbZoomOut, QToolButton#thumbZoomIn, QToolButton#thumbMore { padding:0; }   /* nut 24px: padding 6px an mat icon (con ~8px) */
QToolButton:pressed                     { background:@selBg@; color:@selFg@; border:@selBorder@; border-radius:@rCtl@; }
QToolButton:focus                       { border:@focusBorder@; border-radius:@rCtl@; }
QToolButton:disabled, QToolButton:checked:disabled { background:transparent; border:2px solid transparent; }
/* cong tac phu (Comment/Dark): bat = nen nhat + vien (khong dac nhu Hand/Fast) de thay duoc trang thai */
QToolButton[plainToggle="true"]:checked { background:@cTint@; border:@selBorder@; }
QToolButton[plainToggle="true"]:checked:hover { border:@hoverBorder@; background:@hoverBg@; }
QToolBar QToolButton#qt_toolbar_ext_button        { min-width:26px; max-width:26px; min-height:26px; padding:2px; margin:0 2px; }
QToolBar QToolButton#qt_toolbar_ext_button:hover  { border:@hoverBorder@; background:@hoverBg@; border-radius:@rCtl@; }
QTabWidget::pane                        { border:none; border-top:1px solid @border@; }
QTabBar                                 { background:transparent; }
QTabBar::tab                            { background:@bgAlt@; color:@fgDim@; padding:5px 14px; min-width:80px; border:1px solid transparent; border-bottom:1px solid @border@; margin-right:2px; margin-top:1px; border-top-left-radius:@rCtl@; border-top-right-radius:@rCtl@; }
QTabBar::tab:first                      { margin-left:8px; }
QTabBar::tab:selected                   { background:@selBg@; color:@selFg@; border:@selBorder@; border-bottom:@tabSelBottom@; border-top-left-radius:@rCtl@; border-top-right-radius:@rCtl@; }
QTabBar::tab:hover:!selected            { border:@hoverBorder@; border-bottom:1px solid @border@; background:@hoverBg@; border-top-left-radius:@rCtl@; border-top-right-radius:@rCtl@; }
QTabBar::tab:focus                      { border:@focusBorder@; border-bottom:1px solid @border@; border-top-left-radius:@rCtl@; border-top-right-radius:@rCtl@; }
QTabBar::close-button { image:url("@TABCLOSE@"); subcontrol-position:right; background:transparent; border:1px solid transparent; border-radius:8px; margin:2px; padding:0; width:22px; height:22px; }
QTabBar::close-button:hover { image:url("@TABCLOSEH@"); background:@hoverBg@; border:@hoverBorder@; border-radius:8px; }
QTabBar QToolButton                     { background:transparent; color:@fg@; border:1px solid transparent; min-width:20px; font-weight:bold; }
QTabBar QToolButton:hover               { border:@hoverBorder@; background:@hoverBg@; }
QPushButton#sidebarTab                  { background:transparent; color:@fgDim@; border:1px solid transparent; border-radius:16px; min-width:26px; min-height:24px; padding:3px 2px; }
QPushButton#sidebarTab:checked          { background:@cTint@; color:@cTxt@; border:@selBorder@; border-radius:16px; }
QPushButton#sidebarTab:hover:!checked   { background:@hoverBg@; border:@hoverBorder@; border-radius:16px; }
QPushButton#sidebarTab:focus            { border:@focusBorder@; border-radius:16px; }
QWidget#sidebarTabGrid                  { background:@bgAlt@; }
QFrame#sidebarSep                       { color:@border@; }
/* GIAO-DIEN-ADOBE §2.5 — Panel Tools (vong 42, gop y my thuat vong 8):
   1 kieu hang (hang con thut le canh trai, khong phai pill canh giua),
   header nhom CHUA mo khong to xanh nhu muc dang chon. */
QLabel#toolsPanelTitle                  { font-size:15px; font-weight:600; }
QToolButton#toolsGroupHeader            { border:1px solid transparent; border-radius:@rCtl@; padding:5px 8px; }
QToolButton#toolsGroupHeader:checked    { background:@hoverBg@; color:@fg@; border:1px solid @border@; }
QToolButton#toolsGroupHeader:hover:!checked { background:@hoverBg@; border:@hoverBorder@; }
QPushButton#toolsBtn                    { background:transparent; color:@fg@; border:1px solid transparent; border-radius:@rCtl@; padding:4px 10px; text-align:left; min-height:24px; }
QPushButton#toolsBtn:hover              { background:@hoverBg@; border:@hoverBorder@; }
QPushButton#toolsBtn:pressed            { background:@selBg@; color:@selFg@; border:@selBorder@; }
QStatusBar                              { background:@bgAlt@; color:@fgDim@; border-top:1px solid @border@; padding-left:9px; }
QListWidget, QTreeWidget                { background:@bg@; color:@fg@; border:1px solid @border@; outline:none; border-radius:@rBlock@; }
QListWidget                              { background:@bg@; border:1px solid @border@; border-radius:@rCtl@; outline:none; }
QListWidget#commentsList               { background:@cardBg@; }   /* my thuat 49: Toi — the Comments nang 1 bac so voi nen panel (chieu sau) */
/* my thuat 55: thanh cuon Comments khong de len goc bo cua the — track trong suot, thu vao 8px tren/duoi */
QListWidget#commentsList QScrollBar:vertical { background:transparent; margin:8px 0; }
QListWidget#commentsList QScrollBar::groove:vertical,
QListWidget#commentsList QScrollBar::sub-page:vertical,
QListWidget#commentsList QScrollBar::add-page:vertical { background:transparent; }
QListWidget::item, QTreeWidget::item    { border:1px solid transparent; padding:1px 2px; border-radius:@rCtl@; }
QTreeWidget[trProps="true"]::item     { padding:5px 0px; }
QListWidget::item:hover,
QTreeWidget::item:hover                 { border:@hoverBorder@; background:@hoverBg@; border-radius:@rCtl@; }
QListWidget::item:selected,
QTreeWidget::item:selected              { background:@selBg@; color:@selFg@; border:@selBorder@; border-radius:@rCtl@; }
/* DB-GD (R3): thanh cuon manh 8px; thumb 6px (margin 1px), to ra 8px khi re vao. */
QScrollBar:vertical                     { background:@bgAlt@; width:10px; }
QScrollBar:horizontal                   { background:@bgAlt@; height:10px; }
/* Vong 42 (verifier vong 8): co ::handle thi Qt chuyen sang ve kieu stylesheet —
   khong khai bao ::groove/::sub-page/::add-page thi phan track con lai bi ve TRANG
   kieu native (dai trang ro o Dark/HC duoi vung doc). Neu ro het theo token. */
QScrollBar::groove:vertical             { background:@bgAlt@; width:10px; border:none; }
QScrollBar::groove:horizontal           { background:@bgAlt@; height:10px; border:none; }
QScrollBar::sub-page:vertical,
QScrollBar::add-page:vertical,
QScrollBar::sub-page:horizontal,
QScrollBar::add-page:horizontal         { background:@bgAlt@; border:none; }
QScrollBar::handle:vertical             { background:@sliderBg@; min-height:24px; margin:0 2px; border-radius:3px; }
QScrollBar::handle:horizontal           { background:@sliderBg@; min-width:24px; margin:2px 0; border-radius:3px; }
QScrollBar::handle:vertical:hover       { background:@sliderHover@; margin:0 1px; }
QScrollBar::handle:horizontal:hover     { background:@sliderHover@; margin:1px 0; }
QScrollBar::handle:vertical:pressed,
QScrollBar::handle:horizontal:pressed   { background:@sliderActive@; }
QScrollBar::add-line:vertical,
QScrollBar::sub-line:vertical           { height:0; }
QScrollBar::add-line:horizontal,
QScrollBar::sub-line:horizontal         { width:0; }
QWidget#contCorner                      { background:@bgAlt@; }
/* DB-GD (R3): MOT kieu the Comment — noi dung luon nam trong o pill (ca o sua lan nhan chi-doc),
   mau theo token nen doi Sang/Toi/HC khong de chu vo hinh. */
QLabel[trPill="true"]                   { background:@bg@; color:@fg@; border:1px solid @border@; border-radius:@rCtl@; padding:3px 9px; }
QLabel[trCap="true"]                    { background:transparent; color:@fgDim@; font-family:"@mono@"; font-size:13px; font-weight:600; letter-spacing:1px; border:none; padding:0; }
QLabel[trDim="true"]                    { background:transparent; color:@fgDim@; font-size:13px; }
QLabel[trBadge="true"]                  { background:@cTint@; border-radius:28px; }
QLabel[trChip="true"]                   { background:transparent; color:@fgDim@; font-family:"@mono@"; font-size:13px; border:none; padding:0; }
QLineEdit[trReadOnly="true"]            { background:transparent; color:@fgDim@; border:1px solid @sliderBg@; border-radius:@rCtl@; }
QFrame#ocrBar                           { background:@bgAlt@; color:@fg@; border:1px solid @border@; border-radius:@rBlock@; }
QFrame#ocrBar QLabel                    { background:transparent; color:@fg@; }
QFrame#ocrBar QPushButton#ocrAction     { background:@bgAlt@; color:@fg@; border:1px solid @border@; padding:2px 10px; min-height:24px; border-radius:@rCtl@; }
QFrame#ocrBar QPushButton#ocrAction:hover { border:@hoverBorder@; }
QFrame#ocrBar QPushButton#ocrClose      { background:transparent; color:@fg@; border:1px solid transparent; padding:0px; font-size:14px; font-weight:bold; min-width:28px; min-height:28px; border-radius:@rCtl@; }
QFrame#ocrBar QPushButton#ocrClose:hover { border:@hoverBorder@; }
QMenuBar                                { background:@bgAlt@; color:@fg@; }
QMenuBar::item                          { padding:4px 10px; background:transparent; }
QMenuBar::item:selected                 { background:@selBg@; color:@selFg@; }
QMenu                                   { background:@bgAlt@; color:@fg@; border:1px solid @border@; border-radius:@rBlock@; }
QMenu::item                             { padding:3px 18px; border:1px solid transparent; border-radius:@rCtl@; }
QMenu::item:hover                       { border:@hoverBorder@; background:@hoverBg@; border-radius:@rCtl@; }
QMenu::item:selected                    { background:@selBg@; color:@selFg@; border:@selBorder@; border-radius:@rCtl@; }
QMenu::separator                        { background:@border@; height:1px; margin:2px 0; }
QDialog, QMessageBox                    { background:@bgAlt@; color:@fg@; border:1px solid @border@; border-radius:0; }
QPushButton                             { background:@bgAlt@; color:@fg@; border:@btnBorder@; padding:4px 14px; min-height:20px; border-radius:@rCtl@; }
QSpinBox                                { background:@bg@; color:@fg@; border:1px solid @border@; padding:2px 8px; min-height:22px; border-radius:@rCtl@; }
QSpinBox:focus                          { border:@focusBorder@; border-radius:@rCtl@; }
QSpinBox::up-button, QSpinBox::down-button { background:transparent; border:none; width:20px; }
QPushButton:hover                       { border:@btnHoverBorder@; background:@hoverBg@; border-radius:@rCtl@; }
QPushButton:pressed                     { background:@selBg@; color:@selFg@; border:@selBorder@; border-radius:@rCtl@; }
QPushButton:default                     { background:@primBg@; color:@primFg@; border:@primBorder@; border-radius:@rCtl@; }
QPushButton:focus                       { border:@focusBorder@; border-radius:@rCtl@; }
QPushButton:disabled                    { background:transparent; color:@fgDim@; border:1px dashed @border@; border-radius:@rCtl@; }
QPushButton:default:disabled             { background:transparent; color:@fgDim@; border:1px solid @border@; border-radius:@rCtl@; }
QTextEdit                    { background:@bg@; color:@fg@; border:1px solid @border@; padding:3px 6px; border-radius:@rCtl@; }
QLineEdit { background:@bg@; color:@fg@; border:1px solid @border@; padding:2px 8px; min-height:22px; border-radius:@rCtl@; selection-background-color:@selBg@; selection-color:@selFg@; }
QToolBar QLineEdit { font-family:"Cascadia Mono","Consolas","DejaVu Sans Mono",monospace; background:@bg@; color:@fg@; border:1px solid @border@; border-radius:@rCtl@; padding:1px 4px; min-height:24px; }
QToolBar QLineEdit:disabled { background:transparent; color:@fgDim@; border-color:transparent; }
QToolBar QLineEdit:focus { border:@focusBorder@; padding:1px 3px; border-radius:@rCtl@; }
QTextEdit:focus, QLineEdit:focus        { border:@focusBorder@; padding:@focusPad@; border-radius:@rCtl@; }
QComboBox                               { background:@bg@; color:@fg@; border:1px solid @border@; padding:3px 6px; min-height:22px; border-radius:@rCtl@; }
QComboBox:focus                         { border:@focusBorder@; padding:@focusPad@; border-radius:@rCtl@; }
QComboBox::drop-down                    { border:none; width:24px; subcontrol-origin:padding; subcontrol-position:center right; }
QComboBox::down-arrow                   { image:url("@COMBOARROW@"); width:14px; height:14px; }
QLabel                                  { background:transparent; }
QToolTip { background:@bgAlt@; color:@fg@; border:1px solid @border@; border-radius:@rCtl@; padding:4px 8px; }
QGroupBox { border:1px solid @border@; border-radius:@rBlock@; margin-top:14px; padding:10px; }
QGroupBox::title { subcontrol-origin: margin; left:14px; padding:0 6px; font-family:"Baloo 2"; font-weight:600; }
QLabel#brandTitle, QLabel#dlgTitle { font-family:"Baloo 2"; font-weight:600; font-size:18px; }
QCheckBox, QRadioButton { spacing:6px; background:transparent; }
QCheckBox::indicator, QRadioButton::indicator { width:18px; height:18px; }
QCheckBox::indicator:unchecked { image:url("@CHKOFF@"); }
QCheckBox::indicator:checked { image:url("@CHKON@"); }
QRadioButton::indicator:unchecked { image:url("@RADOFF@"); }
QRadioButton::indicator:checked { image:url("@RADON@"); }
QCheckBox:focus, QRadioButton:focus { outline:none; }
QMenu::item:disabled { color:@fgDim@; }
QProgressBar { border:1px solid @border@; border-radius:@rCtl@; background:@bgAlt@; text-align:center; }
QProgressBar::chunk { background:@accent@; border-radius:@rCtl@; }
QSlider::groove:horizontal { height:4px; background:@border@; border-radius:2px; }
QSlider::handle:horizontal { background:@cBtn@; width:14px; margin:-6px 0; border-radius:7px; }
)QSS");
    auto rep = [&](const char* name, const char* value) {
        qss.replace(QLatin1String(name), qssColor(value));
    };
    rep("@bg@", t.bg);
    rep("@bgAlt@", t.bgAlt);
    rep("@fg@", t.fg);
    rep("@fgDim@", t.fgDim);
    rep("@border@", t.border);
    rep("@accent@", t.accent);
    rep("@focus@", t.focus);
    rep("@selBg@", t.selBg);
    rep("@selFg@", t.selFg);
    rep("@warnBg@", t.warnBg);
    rep("@hoverBg@", t.hoverBg);
    rep("@sliderBg@", t.sliderBg);
    rep("@sliderHover@", t.sliderHover);
    rep("@sliderActive@", t.sliderActive);
    rep("@cBtn@", t.cBtn);
    rep("@cOn@", t.cOn);
    rep("@cTxt@", t.cTxt);
    rep("@cTint@", t.cTint);
    rep("@cRing@", t.cRing);
    rep("@panel@", t.panel);
    rep("@canvas@", t.canvas);
    return qss;
}

} // namespace

QString buildQss(Mode m) {
    const ThemeTokens& t = tokensFor(m);
    bool hc = (m == Mode::HighContrast);

    QString qss = buildQss(t);

    QString hoverBorder = hc ? QString("1px dashed %1").arg(qssColor(t.focus))
                             : QLatin1String("1px solid transparent");
    QString selBorder   = hc ? QString("1px solid %1").arg(qssColor(t.focus))
                             : QLatin1String("1px solid transparent");
    QString focusBorder = QString("2px solid %1").arg(qssColor(t.cRing));
    QString primBorder  = hc ? QString("2px solid %1").arg(qssColor(t.fg))
                             : QLatin1String("1px solid transparent");
    QString btnBorder   = hc ? QString("1px solid %1").arg(qssColor(t.fg))
                             : QString("1px solid %1").arg(qssColor(t.border));
    QString btnHoverBorder = hc ? hoverBorder
                                : QString("1px solid %1").arg(qssColor(t.cRing));

    {   // Spec DC: trạng thái "đang bật" = màu app #1F5FAF ĐẶC ở Tối (trước đây
        // là cTxt pha alpha 24% — Hand + Comment + tia sét cùng sáng khó phân).
        // Sáng giữ selBg nhạt.
        // Vong 18 (Z4, lỗi 6): HC cũng MỘT kiểu duy nhất như Tối — nền ĐẶC token
        // (#1F5FAF) + chữ trắng; trước đây Hand viền cam đứt, tia sét nền cyan
        // (modeToggle @border@) — 3 kiểu trộn nhau trên cùng thanh công cụ.
        QString chkBg = qssColor(t.selBg), chkBorder = selBorder, chkFg = qssColor(t.selFg);
        if (m == Mode::Dark || m == Mode::HighContrast) {
            chkBg = qssColor(t.accent);              // #1F5FAF
            chkBorder = QLatin1String("1px solid transparent");
            chkFg = QStringLiteral("#FFFFFF");
        }
        qss.replace(QLatin1String("@toolChkBg@"), chkBg);
        qss.replace(QLatin1String("@toolChkBorder@"), chkBorder);
        qss.replace(QLatin1String("@toolChkFg@"), chkFg);
    }
    qss.replace(QLatin1String("@cardBg@"), qssColor(m == Mode::Dark ? t.bgAlt : t.bg));
    qss.replace(QLatin1String("@tabSelBottom@"), hc ? QString("1px solid %1").arg(qssColor(t.border))
                                                    : QString("2px solid %1").arg(qssColor(t.cTxt)));
    {
        const QString arrow = comboArrowPng(m);
        if (!arrow.isEmpty()) {
            qss.replace(QLatin1String("@COMBOARROW@"), QDir::fromNativeSeparators(arrow));
        } else {
            static const QRegularExpression arrowRe(QStringLiteral("^QComboBox::down-arrow[^\\n]*\\n"),
                                                    QRegularExpression::MultilineOption);
            qss.remove(arrowRe);
        }
    }
    {
        auto sub = [&](const char* key, bool radio, bool on) {
            const QString f = checkIndicatorPng(m, radio, on);
            if (!f.isEmpty()) qss.replace(QLatin1String(key), QDir::fromNativeSeparators(f));
        };
        sub("@CHKOFF@", false, false); sub("@CHKON@", false, true);
        sub("@RADOFF@", true, false);  sub("@RADON@", true, true);
    }
    QString closePng = tabClosePng(m, false);
    QString closeHoverPng = tabClosePng(m, true);
    if (!closePng.isEmpty() && !closeHoverPng.isEmpty()) {
        qss.replace(QLatin1String("@TABCLOSEH@"), QDir::fromNativeSeparators(closeHoverPng));
        qss.replace(QLatin1String("@TABCLOSE@"), QDir::fromNativeSeparators(closePng));
    } else {
        static const QRegularExpression closeRe(
            QStringLiteral("^QTabBar::close-button[^\\n]*\\n"),
            QRegularExpression::MultilineOption);
        qss.remove(closeRe);
    }

    // Vien hop le TRUOC (chua @...@ khac).
    qss.replace(QLatin1String("@hoverBorder@"), hoverBorder);
    qss.replace(QLatin1String("@btnBorder@"), btnBorder);
    qss.replace(QLatin1String("@btnHoverBorder@"), btnHoverBorder);
    qss.replace(QLatin1String("@selBorder@"), selBorder);
    qss.replace(QLatin1String("@focusBorder@"), focusBorder);
    qss.replace(QLatin1String("@primBorder@"), primBorder);

    auto rep = [&](const char* name, const char* value) {
        qss.replace(QLatin1String(name), qssColor(value));
    };
    qss.replace(QLatin1String("@mono@"), monoFamily());
    rep("@rBlock@", "20px");
    rep("@rCtl@", "14px");
    rep("@focusPad@", "2px 5px");
    rep("@primBg@", hc ? t.accent : t.cBtn);
    rep("@primFg@", t.cOn);

    return qss;
}

namespace {
// DB11-01/DB12-01: QSS "color" ha PlaceholderText con alpha 128 (3,2:1 tren trang); Qt 6.4 khong co
// placeholder-text-color => gan lai token fgDim doc luc do cho MOI QLineEdit sau moi lan polish/doi theme.
struct PlaceholderFix : QObject {
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override {
        const auto t = e->type();
        if (t != QEvent::Show && t != QEvent::PaletteChange && t != QEvent::StyleChange) return false;
        if (auto* le = qobject_cast<QLineEdit*>(o)) {
            const QColor ph = toColor(tokens().fgDim);
            QPalette pal = le->palette();
            if (pal.color(QPalette::PlaceholderText) != ph) { pal.setColor(QPalette::PlaceholderText, ph); le->setPalette(pal); }
            // Nut xoa cua QLineEdit la dia den ve boi style (khong theo theme): thay bang Lucide "x" theo fgDim.
            if (auto* ca = le->findChild<QAction*>(QStringLiteral("_q_qlineeditclearaction"))) {
                const QString key = tokens().fgDim;
                if (ca->property("trClearTok").toString() != key) { ca->setIcon(iconColored(QStringLiteral("x"), ph)); ca->setProperty("trClearTok", key); }
            }
        }
        return false;
    }
};
}

void beginApply(Mode m) {
    static bool filterOn = false;
    if (!filterOn) { filterOn = true; qApp->installEventFilter(new PlaceholderFix(qApp)); }
    setMode(m);
    qApp->setPalette(paletteFor(m));
}
void releaseSheet() { qApp->setStyleSheet(QString()); }
void installSheet(Mode m) { qApp->setStyleSheet(buildQss(m)); }
void applyToApp(Mode m) {
    beginApply(m);
    releaseSheet();
    installSheet(m);
}

} // namespace BrandTheme
