#include "AboutDialog.h"
#include "core/AppVersion.h"    // TR-BETA1 — TR_DISPLAY_VERSION + dòng beta
#include "BrandTheme.h"
#include "ThemeTokens.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTabWidget>
#include <QLabel>
#include <QTextBrowser>
#include <QPushButton>
#include <QFont>
#include <QPixmap>
#include <QFile>
#include <QTextStream>
#include <QMessageBox>
#include <QCoreApplication>
#include <QDialog>
#include <QPlainTextEdit>

#ifndef FELIXPDF_VERSION
#define FELIXPDF_VERSION "0.0.0"
#endif

static const char* kLicenseText = R"(
<h3>Third-party open-source components</h3>

<b>Qt 6</b> — GNU LGPL v3<br>
Copyright &copy; The Qt Company Ltd.<br>
Dynamically linked; source code and relinking information at <a href='https://code.qt.io'>code.qt.io</a>.<br><br>

<b>PDFium</b> — BSD 3-Clause License<br>
Copyright &copy; Google LLC and contributors.<br>
PDF rendering, annotation, and text extraction.<br><br>

<b>QPDF</b> — Apache License 2.0<br>
Copyright &copy; Jay Berkenbilt.<br>
PDF split, merge, reorder, and structural editing.<br><br>

<b>OpenSSL</b> — Apache License 2.0<br>
Copyright &copy; The OpenSSL Project Authors.<br>
Digital signatures (PKCS#7) — Windows builds.<br><br>

<b>zlib</b> — zlib License<br>
Copyright &copy; Jean-loup Gailly and Mark Adler.<br>
Lossless compression used by PDFium and QPDF.<br><br>

<b>libjpeg-turbo</b> — BSD 3-Clause / IJG License<br>
Copyright &copy; The libjpeg-turbo Project and contributors.<br>
JPEG image decoding.<br><br>

<b>Little CMS (lcms2)</b> — MIT License<br>
Copyright &copy; Marti Maria Saguer.<br>
ICC colour management for colour-accurate rendering.<br><br>

<b>Mesa 3D (llvmpipe)</b> — MIT License<br>
Copyright &copy; Mesa 3D contributors.<br>
Software OpenGL renderer (opengl32sw.dll) — fallback GPU.<br><br>

<b>Be Vietnam Pro</b> &mdash; SIL Open Font License 1.1<br>
Copyright &copy; The Be Vietnam Pro Project Authors (github.com/bettergui/BeVietnamPro).<br>
Application body font, bundled in the app.<br><br>

<b>Baloo 2</b> &mdash; SIL Open Font License 1.1<br>
Copyright &copy; The Baloo 2 Project Authors (github.com/EkType/Baloo2).<br>
Display font for titles and the wordmark, bundled in the app.<br><br>

<b>Lucide icons</b> &mdash; ISC License<br>
Copyright &copy; Lucide Contributors; portions &copy; Cole Bemis 2013-2022 (Feather, MIT).<br>
Toolbar and UI icons, bundled in the app.<br><br>

<p style='color:%1; font-size:11px;'>
All third-party libraries are used in compliance with their respective licenses.
Qt is used under the LGPL v3 via dynamic linking, so the Qt libraries can be replaced
or relinked. See the full notices for the licenses of all bundled components.
</p>
)";

static const char* kShortcutText = R"(
<h3 style='margin-top:0'>Keyboard shortcuts</h3>
<table cellspacing='6'>
<tr><td colspan='2'><b>File</b></td></tr>
<tr><td><b>Ctrl+O</b></td><td>Open PDF</td></tr>
<tr><td><b>Ctrl+S</b></td><td>Save</td></tr>
<tr><td><b>Ctrl+Shift+S</b></td><td>Save As</td></tr>
<tr><td><b>Ctrl+P</b></td><td>Print</td></tr>
<tr><td><b>Ctrl+W</b></td><td>Close Tab</td></tr>
<tr><td><b>Ctrl+M</b></td><td>Combine Files…</td></tr>
<tr><td><b>Ctrl+D</b></td><td>Document properties</td></tr>
<tr><td><b>Ctrl+Shift+E</b></td><td>Extract all pages</td></tr>
<tr><td colspan='2'><b>Edit</b></td></tr>
<tr><td><b>Ctrl+Z</b></td><td>Undo</td></tr>
<tr><td><b>Ctrl+Y</b> / <b>Ctrl+Shift+Z</b></td><td>Redo</td></tr>
<tr><td><b>Ctrl+C</b></td><td>Copy text</td></tr>
<tr><td><b>Ctrl+A</b></td><td>Select all</td></tr>
<tr><td><b>Ctrl+F</b></td><td>Find</td></tr>
<tr><td><b>F3</b></td><td>Find next</td></tr>
<tr><td><b>Shift+F3</b></td><td>Find previous</td></tr>
<tr><td><b>V</b></td><td>Select tool</td></tr>
<tr><td><b>H</b></td><td>Hand tool</td></tr>
<tr><td><b>Esc</b></td><td>Cancel / back to Hand tool</td></tr>
<tr><td colspan='2'><b>View</b></td></tr>
<tr><td><b>Ctrl+=</b> / <b>Ctrl+&minus;</b></td><td>Zoom in / out</td></tr>
<tr><td><b>Ctrl+1</b></td><td>Actual size</td></tr>
<tr><td><b>Ctrl+0</b></td><td>Fit page (also Ctrl+Shift+F)</td></tr>
<tr><td><b>Ctrl+2</b></td><td>Fit width</td></tr>
<tr><td><b>Ctrl+L</b></td><td>Full screen</td></tr>
<tr><td><b>F4</b></td><td>Show/Hide Navigation Pane</td></tr>
<tr><td><b>F9</b></td><td>Show/Hide Tools Pane</td></tr>
<tr><td><b>Ctrl+Shift+C</b></td><td>Toggle Continuous scroll (View Fast)</td></tr>
<tr><td><b>Ctrl+Shift+T</b></td><td>Translate mode</td></tr>
<tr><td colspan='2'><b>Go To</b></td></tr>
<tr><td><b>PgUp</b> / <b>PgDn</b></td><td>Previous / next page</td></tr>
<tr><td><b>Home</b> / <b>End</b></td><td>First / last page</td></tr>
<tr><td><b>Ctrl+Shift+PgUp</b> / <b>Ctrl+Shift+PgDn</b></td><td>First / last page</td></tr>
<tr><td><b>Ctrl+Shift+N</b></td><td>Go to page</td></tr>
<tr><td colspan='2'><b>Comment tools</b></td></tr>
<tr><td><b>T</b></td><td>Text</td></tr>
<tr><td><b>L</b></td><td>Line</td></tr>
<tr><td><b>R</b></td><td>Rectangle</td></tr>
<tr><td><b>E</b></td><td>Ellipse</td></tr>
<tr><td><b>C</b></td><td>Cloud</td></tr>
<tr><td><b>D</b></td><td>Draw</td></tr>
<tr><td><b>K</b></td><td>Highlight</td></tr>
<tr><td colspan='2'><b>Help</b></td></tr>
<tr><td><b>F1</b></td><td>Show this help</td></tr>
</table>
<h3>Mouse</h3>
<table cellspacing='6'>
<tr><td><b>Ctrl+Scroll</b></td><td>Zoom in / out</td></tr>
<tr><td><b>Alt+Drag</b></td><td>Select text to translate</td></tr>
<tr><td><b>Scroll</b></td><td>Flip page</td></tr>
<tr><td><b>Right-click thumbnail</b></td><td>Page options: Insert / Delete / Extract</td></tr>
<tr><td><b>Right-click Translate</b></td><td>Reset translation consent</td></tr>
</table>
)";

AboutDialog::AboutDialog(bool dark, QWidget* parent) : QDialog(parent) {
    const ThemeTokens t = BrandTheme::tokensFor(
        dark ? BrandTheme::Mode::Dark : BrandTheme::Mode::Light);
    setWindowTitle("About TorReader PDF");
    setFixedSize(500, 400);

    auto* tabs = new QTabWidget(this);
    // Tab dang segmented pill bo goc — cung gioi voi chip rail (DB-01), khong phai tab trinh duyet vien vuong
    tabs->setObjectName(QStringLiteral("aboutTabs"));
    tabs->setStyleSheet(QStringLiteral(
        "QTabWidget#aboutTabs::pane { border:1px solid %1; border-radius:12px; top:-1px; }"
        "QTabWidget#aboutTabs > QTabBar { background:transparent; }"
        "QTabWidget#aboutTabs > QTabBar::tab { background:transparent; color:%2; padding:6px 18px;"
        " margin-right:4px; border:1px solid transparent; border-bottom:none;"
        " border-top-left-radius:10px; border-top-right-radius:10px; }"
        "QTabWidget#aboutTabs > QTabBar::tab:selected { background:%3; color:%4; border:1px solid %1; }"
        "QTabWidget#aboutTabs > QTabBar::tab:hover:!selected { color:%4; }")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().border),
             BrandTheme::qssColor(BrandTheme::tokens().fgDim),
             BrandTheme::qssColor(BrandTheme::tokens().selBg),
             BrandTheme::qssColor(BrandTheme::tokens().selFg)));

    // ── Tab: About ────────────────────────────────────────────────────────────
    auto* aboutWidget = new QWidget;
    auto* aLayout = new QVBoxLayout(aboutWidget);
    aLayout->setSpacing(10);
    aLayout->setContentsMargins(24, 20, 24, 20);

    auto C = [](const char* v) { return BrandTheme::qssColor(v); };

    auto* brandRow = new QHBoxLayout;
    brandRow->setAlignment(Qt::AlignCenter);
    auto* logoLabel = new QLabel;
    logoLabel->setPixmap(BrandTheme::logoPixmap(56));
    auto* brandTitle = new QLabel(QStringLiteral("TorReader PDF"));
    brandTitle->setObjectName(QStringLiteral("brandTitle"));
    QFont brandFont(BrandTheme::dispFamily());
    brandFont.setPixelSize(34);
    brandFont.setWeight(QFont::DemiBold);
    brandTitle->setFont(brandFont);
    brandTitle->setStyleSheet(QStringLiteral("color: %1;").arg(C(t.cTxt)));
    brandRow->addWidget(logoLabel);
    brandRow->addWidget(brandTitle);
    aLayout->addLayout(brandRow);

    auto* versionLabel = new QLabel(QStringLiteral("TorReader PDF — Version %1").arg(QStringLiteral(TR_DISPLAY_VERSION)));
    versionLabel->setAlignment(Qt::AlignCenter);
    versionLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px;").arg(C(t.fgDim)));
    aLayout->addWidget(versionLabel);
#ifdef TR_BETA_NO_AI
    // TR-BETA1 — dòng beta cho tester (đề BETA1 mục 3).
    auto* betaNoteLabel = new QLabel(QStringLiteral("Bản thử cho tester"));
    betaNoteLabel->setAlignment(Qt::AlignCenter);
    betaNoteLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px; margin-top: 2px;").arg(C(t.fgDim)));
    aLayout->addWidget(betaNoteLabel);
#endif

    auto* authorLabel = new QLabel("By <b>FelixNgH</b> (Loc Nguyen Huy)");
    authorLabel->setAlignment(Qt::AlignCenter);
    authorLabel->setTextFormat(Qt::RichText);
    authorLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px; margin-top: 2px;").arg(C(t.fgDim)));
    aLayout->addWidget(authorLabel);

    auto* descLabel = new QLabel(
        "Fast, portable PDF viewer built for engineers and architects.\n"
        "View, search, merge, split, and reorder large PDF sets\n"
        "with no installation required.");
    descLabel->setAlignment(Qt::AlignCenter);
    descLabel->setWordWrap(true);
    descLabel->setStyleSheet(QStringLiteral("color: %1; margin-top: 6px;").arg(C(t.fg)));
    aLayout->addWidget(descLabel);

    aLayout->addSpacing(8);

    auto* sponsorLabel = new QLabel(
        QStringLiteral("<span style='color:%1; font-size:11px;'>Sponsored by</span> "
                       "<a style='color:%2' href='https://bimserver.cloud'><b>BIMServer.cloud</b></a>")
            .arg(C(t.fgDim), C(t.cTxt)));
    sponsorLabel->setAlignment(Qt::AlignCenter);
    sponsorLabel->setOpenExternalLinks(true);
    sponsorLabel->setTextFormat(Qt::RichText);
    sponsorLabel->setStyleSheet("margin-bottom: 2px;");
    aLayout->addWidget(sponsorLabel);

    auto* linksLabel = new QLabel(
        QStringLiteral("<a style='color:%1' href='https://torreader.cloud'>torreader.cloud</a>")
            .arg(C(t.cTxt)));
    linksLabel->setAlignment(Qt::AlignCenter);
    linksLabel->setOpenExternalLinks(true);
    linksLabel->setTextFormat(Qt::RichText);
    aLayout->addWidget(linksLabel);

    auto* socialLabel = new QLabel(
        QStringLiteral("<a style='color:%1' href='https://twitter.com/FelixNgHuy'>Twitter @FelixNgHuy</a>"
                       " &nbsp;·&nbsp; "
                       "<a style='color:%1' href='https://github.com/FelixNgH'>GitHub @FelixNgH</a>")
            .arg(C(t.cTxt)));
    socialLabel->setAlignment(Qt::AlignCenter);
    socialLabel->setOpenExternalLinks(true);
    socialLabel->setTextFormat(Qt::RichText);
    socialLabel->setStyleSheet("font-size: 11px; margin-top: 2px;");
    aLayout->addWidget(socialLabel);

    aLayout->addStretch();
    tabs->addTab(aboutWidget, "About");

    // ── Tab: Shortcuts ────────────────────────────────────────────────────────
    auto* shortcutWidget = new QWidget;
    auto* sLayout = new QVBoxLayout(shortcutWidget);
    sLayout->setContentsMargins(8, 8, 8, 8);
    auto* shortcutBrowser = new QTextBrowser;
    shortcutBrowser->setHtml(QString::fromUtf8(kShortcutText));
    shortcutBrowser->setOpenExternalLinks(false);
    sLayout->addWidget(shortcutBrowser, 1);
    tabs->addTab(shortcutWidget, "Shortcuts");

    // ── Tab: Licenses ─────────────────────────────────────────────────────────
    auto* licWidget = new QWidget;
    auto* lLayout = new QVBoxLayout(licWidget);
    lLayout->setContentsMargins(8, 8, 8, 8);
    auto* licBrowser = new QTextBrowser;
    licBrowser->setHtml(QString::fromUtf8(kLicenseText).arg(BrandTheme::qssColor(t.fgDim)));
    licBrowser->setOpenExternalLinks(true);
    lLayout->addWidget(licBrowser, 1);
    auto* legalButtons = new QHBoxLayout;
#if defined(TR_EDIT_BETA) && TR_EDIT_BETA
    const auto showEula = [this](const QString& resource, const QString& title) {
        QFile file(resource);
        const QString content = file.open(QIODevice::ReadOnly)
            ? QString::fromUtf8(file.readAll()) : QStringLiteral("License text is unavailable.");
        auto* dialog = new QDialog(this);
        dialog->setObjectName(QStringLiteral("editEulaDialog"));
        dialog->setWindowTitle(title);
        dialog->resize(800, 600);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        if (testAttribute(Qt::WA_ShowWithoutActivating)) {
            dialog->setAttribute(Qt::WA_ShowWithoutActivating);
            dialog->setWindowFlag(Qt::WindowDoesNotAcceptFocus, true);
        }
        auto* layout = new QVBoxLayout(dialog);
        auto* text = new QPlainTextEdit(content);
        text->setObjectName(QStringLiteral("editEulaText"));
        text->setReadOnly(true);
        layout->addWidget(text);
        auto* close = new QPushButton("Close");
        layout->addWidget(close, 0, Qt::AlignRight);
        connect(close, &QPushButton::clicked, dialog, &QDialog::accept);
        dialog->move(mapToGlobal(rect().center()) - dialog->rect().center());
        dialog->show();
    };
    for (bool vietnamese : {false, true}) {
        auto* button = new QPushButton(vietnamese ? "EULA (Tiếng Việt)" : "EULA (English)");
        button->setObjectName(vietnamese ? "editEulaVietnamese" : "editEulaEnglish");
        legalButtons->addWidget(button);
        connect(button, &QPushButton::clicked, this, [showEula, vietnamese] {
            showEula(vietnamese ? QStringLiteral(":/legal/EULA.vi.txt") : QStringLiteral(":/legal/EULA.txt"),
                     vietnamese ? QStringLiteral("Edit / Pro — Giấy phép sử dụng") : QStringLiteral("Edit / Pro — End User License Agreement"));
        });
    }
#endif
    legalButtons->addStretch();
    auto* fullBtn = new QPushButton("Open full notices\u2026");
    legalButtons->addWidget(fullBtn);
    lLayout->addLayout(legalButtons);
    connect(fullBtn, &QPushButton::clicked, this, [this]() {
        QString path = QCoreApplication::applicationDirPath() + "/THIRD-PARTY-LICENSES.txt";
        QFile file(path);
        QString content;
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QTextStream stream(&file);
            content = stream.readAll();
            file.close();
        } else {
            content = "Full notices file not found next to the executable.";
        }
        auto* dialog = new QDialog(this);
        dialog->setWindowTitle("Third-Party Licenses");
        dialog->resize(800, 600);
        auto* layout = new QVBoxLayout(dialog);
        auto* textEdit = new QPlainTextEdit(content);
        textEdit->setReadOnly(true);
        QFont monoFont(BrandTheme::monoFamily(), 9);
        monoFont.setStyleHint(QFont::Monospace);
        textEdit->setFont(monoFont);
        layout->addWidget(textEdit);
        auto* licClose = new QPushButton("Close");
        licClose->setFixedWidth(80);
        auto* licBtnRow = new QHBoxLayout;
        licBtnRow->addStretch();
        licBtnRow->addWidget(licClose);
        layout->addLayout(licBtnRow);
        connect(licClose, &QPushButton::clicked, dialog, &QDialog::accept);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    tabs->addTab(licWidget, "Licenses");

    // ── Main layout ───────────────────────────────────────────────────────────
    auto* main = new QVBoxLayout(this);
    main->setContentsMargins(0, 0, 0, 8);
    main->addWidget(tabs);

    auto* closeBtn = new QPushButton("Close");
    closeBtn->setFixedWidth(80);
    auto* btnRow = new QHBoxLayout;
    btnRow->addStretch();
    btnRow->addWidget(closeBtn);
    btnRow->setContentsMargins(0, 0, 12, 0);
    main->addLayout(btnRow);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
}

void AboutDialog::showShortcutsTab() {
    // Tab order: About=0, Shortcuts=1, Licenses=2
    if (auto* tabs = findChild<QTabWidget*>())
        tabs->setCurrentIndex(1);
}
