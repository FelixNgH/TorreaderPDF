#pragma once

// Field order matches the existing palettes in BrandTheme.cpp.
struct ThemeTokens {
    const char* bg;
    const char* bgAlt;
    const char* deskBg;
    const char* fg;
    const char* fgDim;
    const char* border;
    const char* accent;
    const char* focus;
    const char* selBg;
    const char* selFg;
    const char* warnBg;
    const char* hoverBg;
    const char* sliderBg;
    const char* sliderHover;
    const char* sliderActive;
    const char* panel;
    const char* canvas;
    const char* cBtn;
    const char* cOn;
    const char* cTxt;
    const char* cTint;
    const char* cRing;
    const char* shadow;
};

ThemeTokens darkHC();
ThemeTokens lightHC();
