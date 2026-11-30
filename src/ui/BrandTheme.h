#pragma once

#include <QColor>
#include <QPalette>
#include <QIcon>
#include <QPixmap>
#include <QString>
#include <QStringList>

#include "ThemeTokens.h"

namespace BrandTheme {

enum class Mode { Light, Dark, HighContrast };

// Goi 1 lan sau QApplication. Tra true neu ca 2 ho "Baloo 2" va "Be Vietnam Pro"
// duoc QFontDatabase dang ky thanh cong.
bool loadFonts();

// Ten font theo tung vai su dung o toan app.
QString dispFamily();   // "Baloo 2"
QString bodyFamily();   // "Be Vietnam Pro"
QString monoFamily();   // "Cascadia Mono" (neu khong co thi "Consolas")

// Bao cao ket qua tai font: "<:/brand/fonts/xxx.ttf> -> <fam1,fam2>" hoac "FAIL <duong dan>"
QStringList fontReport();

// Trang thai che do toan cuc (mac dinh Light).
void setMode(Mode);
Mode mode();
QString modeName(Mode);        // "light" | "dark" | "hc"
Mode modeFromName(const QString&); // khong nhan ra -> Light

// Token theo che do; tokens() tra bang cua mode() (luu tam static theo che do).
ThemeTokens tokensFor(Mode);
const ThemeTokens& tokens();

// Icon Lucide tu :/brand/icons/<name>.svg, thay stroke="currentColor" bang mau
// hien hanh, stroke-width="2" bang "1.9". Tra QIcon rong neu khong co tep.
// Cache theo (name, mode()).
QIcon icon(const QString& name);
QIcon iconColored(const QString& name, const QColor& c);

// Logo tor.svg o kich thuc px.
QPixmap logoPixmap(int px);

// QSS toan app tu bang token cua che do m (3 che do).
QString buildQss(Mode m);
// Doi mau QSS-an-toan: "rgba(r,g,b,0.18)" -> "rgba(r,g,b,46)" (alpha 0..255 nguyen), "none" -> "transparent",
// con lai giu nguyen. (Qt QSS khong hieu alpha thap phan.)
QString qssColor(const char* tokenValue);
// QColor tu chuoi token (xu ly rgba(...,0.xx), "transparent", "none"; con lai QColor(name)).
QColor toColor(const char* tokenValue);
// QPalette cho che do m.
QPalette paletteFor(Mode m);
// setMode(m) + qApp->setPalette(paletteFor(m)) + qApp->setStyleSheet(buildQss(m)). Can QApplication.
void applyToApp(Mode m);
// applyToApp chia 3 buoc (UX_THAT u7: moi buoc la mot lan chay cua luong UI): bang mau, go QSS, dat QSS.
// Go roi dat lai nhanh hon dat de len QSS cu ~2x vi Qt repolish de quy (O(widget x do sau)) chi khi QSS doi tai cho.
void beginApply(Mode m);
void releaseSheet();
void installSheet(Mode m);

}
