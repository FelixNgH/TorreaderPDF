<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo_per_dark.png">
    <img src="docs/logo_per.png" alt="TorReader PDF" width="140">
  </picture>
</p>
<h1 align="center">TorReader PDF</h1>
<p align="center">
  <a href="https://github.com/FelixNgH/TorreaderPDF/releases/latest"><img src="https://img.shields.io/github/v/release/FelixNgH/TorreaderPDF" alt="Release"></a>
  <a href="https://github.com/FelixNgH/TorreaderPDF/releases"><img src="https://img.shields.io/github/downloads/FelixNgH/TorreaderPDF/total" alt="Downloads"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/FelixNgH/TorreaderPDF?v=2" alt="License: MIT"></a>
  <img src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux-blue" alt="Platform">
</p>

A free, portable PDF reader and editor for Windows and Linux, built for people who work with
large technical documents — drawing sets, tender packages, scanned reports — often on machines
where installing software is awkward or not permitted.

No installer, no account, no upload, no internet required. A **300-page A1 CAD set** opens in
one to two seconds and scrolls without freezing: pages render in short interruptible slices
backed by a memory + disk cache, and off-screen pages are evicted so RAM stays flat.

![TorReader PDF 2.5 — drawing set with the Tools panel](docs/screenshots/2.5/viewer.png)

### ✨ What's new in 2.5

TorReader PDF stays light and smooth on large drawing sets — and 2.5 adds a full set of everyday
PDF tools, all free, portable and offline:

- **Compare two documents** — see what changed between two revisions of a drawing or report.
- **OCR for scanned documents** — make scanned pages searchable and selectable (10 languages, offline).
- **Digital signatures** — sign with your own certificate (`.pfx` / `.p12`) and verify existing signatures.
- **Compress & repair** — shrink large PDFs and fix damaged files.
- **Convert** — export pages to images, Excel and SVG; convert to and from TIFF.
- **True redaction** — permanently remove sensitive content, not just cover it.
- **TorReader PDF virtual printer** — print from any app straight into a PDF.
- **Safe Mode launcher** (`Run_TorReader_SafeMode.bat`) for older graphics drivers that show a blank window.

Full notes: [Release 2.5.0](https://github.com/FelixNgH/TorreaderPDF/releases/tag/v2.5.0)

### 🧩 The TorReader suite

| | |
|---|---|
| **TorReader PDF** (this repo) | Desktop PDF reader/editor for Windows and Linux — free, portable, offline. |
| **[TorReader PDF Online](https://drive.torreader.cloud)** | Your PDFs in the browser: view, search and mark up large drawing sets, and let **Claude or ChatGPT** read them through a connector. |
| **[TorSlides](https://torreader.cloud/torslides.html)** | Present PDF drawings as slides — no PowerPoint needed. |
| **[TorReader 3D](https://torreader.cloud/torreader-3d.html)** | Open SketchUp, GLB and IFC models (even 1 GB), measure, cut sections and export elevations to DXF. |

<details>
<summary>Earlier releases (2.4.x)</summary>

#### 2.4

![What's new in TorReader PDF 2.4](docs/screenshots/whats_new_2.4.png)

- **New interface** — high-contrast light and dark themes, consistent borders and selection
  states, and a neutral desk so the page edge is always visible.
- **OCR for scanned documents — 10 languages.** Vietnamese, English, Chinese (Simplified and
  Traditional), Japanese, Korean, French, Russian, Portuguese, Spanish. Bundled in the app, fully
  offline, and **your file is never modified** — the recognised text lives in memory only.
- **Select, find and copy text — in PDFs and in scans.** Character-level selection across lines
  and pages, double-click for a word, triple-click for a line. Search ignores diacritics by
  default, so `MAT` also finds `MẶT`. Results scroll straight to the match.
- **Links work** — internal links jump and briefly outline the target; external links show the
  full address and ask before opening.
- **Faster** — one shared page cache means a page is parsed once instead of several times.

Full notes: [`RELEASE_NOTES_2.4.md`](RELEASE_NOTES_2.4.md)

**Point releases since 2.4**

- **2.4.3** — stability with several large drawings open: closing a tab no longer crashes, switching
  tabs keeps your page, zoom and markups, long freezes on dense CAD pages are gone, and memory with
  three large files open drops to about 1 GB. In continuous mode, clicking a comment jumps to it in
  the comment list. ([`RELEASE_NOTES_2.4.3.md`](RELEASE_NOTES_2.4.3.md))
- **2.4.2** — the Text tool now writes a real FreeText annotation, so text you add is a proper PDF
  comment that Acrobat and other PDF software can read and edit. Vietnamese types correctly into
  annotations with any input method, text wraps to its box, and the box resizes by dragging a
  corner. Fixes striped text over vector pages and a crash when closing a tab.
  ([`RELEASE_NOTES_2.4.2.md`](RELEASE_NOTES_2.4.2.md))
- **2.4.1** — markups appear the instant you draw them instead of re-rendering the page, and stay
  visible through zoom and in continuous mode. Comments written in other PDF software keep their
  own font and background. Heavy CAD drawings reopen in a fraction of a second.
  ([`RELEASE_NOTES_2.4.1.md`](RELEASE_NOTES_2.4.1.md))

</details>

<details>
<summary>More screenshots (2.5 markup &amp; comments · 2.4 dark mode, search, OCR, merge)</summary>
<br>

| | |
|---|---|
| ![Markup and comments — 2.5](docs/screenshots/2.5/markup.png) | ![Dark mode](docs/screenshots/02_dark_mode.png) |
| ![Markup](docs/screenshots/05_markup.png) | ![Full-text search](docs/screenshots/04_search.png) |
| ![OCR](docs/screenshots/10_ocr.png) | ![Merge PDFs](docs/screenshots/09_merge_dialog.png) |

</details>

### ⬇ Download

| Platform | Install |
|----------|---------|
| **Windows** (x64) | [`TorReader_PDF_2.5.0_portable_win64.zip`](https://github.com/FelixNgH/TorreaderPDF/releases/latest) — unzip & run `TorReader.exe` |
| **Windows** (Microsoft Store) | [Get it from the Microsoft Store](https://apps.microsoft.com/detail/9NC25BVNFBGQ) — automatic updates |
| **Ubuntu / Debian** (APT) | `sudo mkdir -p /etc/apt/keyrings`<br>`sudo curl -fsSL https://torreader.cloud/apt/torreader-archive-keyring.gpg -o /etc/apt/keyrings/torreader.gpg`<br>`echo "deb [signed-by=/etc/apt/keyrings/torreader.gpg] https://torreader.cloud/apt stable main" \| sudo tee /etc/apt/sources.list.d/torreader.list`<br>`sudo apt update && sudo apt install torreader` |
| **Ubuntu / Debian** (.deb) | `sudo apt install ./torreader_2.5.0_amd64.deb` |
| **Arch Linux** | `yay -S torreader-bin` *(pending publication on AUR)* |
| **Any distro** (AppImage) | [`TorReaderPDF-2.5.0-x86_64.AppImage`](https://github.com/FelixNgH/TorreaderPDF/releases/latest) — `chmod +x` & run (glibc 2.35+, requires system OpenGL) |

Ships a freedesktop `.desktop` file and AppStream metadata, so it appears in your application
menu and in "Open with" for PDFs.

> **🔐 Only three places publish TorReader PDF:**
> [this repository's Releases](https://github.com/FelixNgH/TorreaderPDF/releases),
> [torreader.cloud](https://torreader.cloud) and the [Microsoft Store](https://apps.microsoft.com/detail/9NC25BVNFBGQ). Anything else is not ours — we have seen this
> project's name and description reused to push generic `Application-x.y.zip` archives on
> third-party sites. Two checks settle it: the link must be on `github.com/FelixNgH/...` or
> `torreader.cloud`, and the file name carries the product name and version
> (`TorReader_PDF_2.5.0_portable_win64.zip`), never a bare `setup.exe`.
> Found a copy elsewhere? [Open an issue](https://github.com/FelixNgH/TorreaderPDF/issues).

## Features

| | |
|---|---|
| **Fast viewer** | Memory-mapped loading; 900MB files in 1–2s. Progressive interruptible rendering, two-layer cache, RAM-efficient continuous scroll, sharp at every zoom with mixed page sizes (A4 + A0–A3 in one file). |
| **OCR** | 10 languages, bundled and offline. Recognised text is searchable, selectable and copyable; the file on disk is untouched. |
| **Text** | Character-level select, diacritic-insensitive find, copy. Works the same in scans after OCR. |
| **Merge** | Combines files **keeping every bookmark**, remapped to new page numbers — most free tools drop them. |
| **Split / Extract / Insert** | Split by page count or size; pull out any range; right-click a thumbnail to insert pages from another PDF, with bookmarks renumbered. |
| **Sign** | PKCS#7 detached, SHA-256, your own `.pfx`/`.p12`. Optional visible stamp placed by dragging. |
| **Markup** | Line, arrow, rectangle, ellipse, cloud, text box, sticky note, freehand, highlight. Colour, width and fill controls; select, move, undo/redo. Correct on rotated pages. |
| **Translate** | Alt+drag over text to translate in place, cached locally. |
| **Pages & bookmarks** | Delete, reorder, rotate; reorder bookmarks. |
| **Compare** | Find what changed between two revisions of a drawing or report. |
| **Compress & repair** | Shrink large PDFs and fix damaged files. |
| **Convert** | Export pages to images, Excel and SVG; convert to and from TIFF. |
| **Redact** | True redaction — sensitive content is permanently removed, not just covered. |
| **Virtual printer** | Print from any app straight into a PDF. |
| **Safe save** | Edits apply to an in-memory working copy; your original is overwritten only on **Ctrl+S**. |

Dark mode throughout, and full keyboard shortcuts — press **F1** in-app for the list.

## How it compares

An objective look at **24 PDF apps** — paid suites, open-source desktop viewers, self-hosted
toolkits and web tools — across twelve everyday jobs. Sorted A–Z within each group;
TorReader PDF is listed in its category, not on a pedestal.

<details>
<summary><b>Full comparison table — 24 tools × 12 jobs</b> (click to expand)</summary>
<br>

| Tool | Free | OSS | Port | Off | CAD | Merge | Split | Sign | Mark | Tr | Lnx | OCR |
|:---|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| **Commercial** | | | | | | | | | | | | |
| ABBYY FineReader PDF | ○ | ○ | ○ | ● | ◐ | ● | ● | ● | ● | ○ | ◐ | ● |
| Adobe Acrobat Pro | ○ | ○ | ○ | ● | ◐ | ● | ● | ● | ● | ○ | ○ | ● |
| Bluebeam Revu | ○ | ○ | ○ | ● | ● | ● | ◐ | ● | ● | ○ | ○ | ● |
| Foxit PDF Editor | ○ | ○ | ○ | ● | ◐ | ● | ● | ● | ● | ○ | ◐ | ● |
| Kofax Power PDF | ○ | ○ | ○ | ● | ◐ | ● | ● | ● | ● | ○ | ◐ | ● |
| Nitro PDF Pro | ○ | ○ | ○ | ● | ◐ | ● | ● | ● | ● | ○ | ○ | ● |
| PDF-XChange Editor | ◐ | ○ | ◐ | ● | ● | ● | ● | ● | ● | ○ | ○ | ● |
| Wondershare PDFelement | ○ | ○ | ○ | ● | ◐ | ● | ● | ● | ● | ◐ | ◐ | ● |
| **Open-source** | | | | | | | | | | | | |
| Evince / GNOME | ● | ● | ○ | ● | ◐ | ○ | ○ | ○ | ◐ | ○ | ◐ | ○ |
| MuPDF | ● | ● | ● | ● | ● | ◐ | ◐ | ○ | ○ | ○ | ● | ○ |
| Okular (KDE) | ● | ● | ◐ | ● | ◐ | ○ | ○ | ◐ | ● | ○ | ● | ○ |
| Qoppa Studio Viewer | ● | ○ | ○ | ● | ◐ | ○ | ○ | ◐ | ● | ○ | ● | ○ |
| Sumatra PDF | ● | ● | ● | ● | ● | ○ | ○ | ○ | ○ | ○ | ○ | ○ |
| **TorReader PDF** | ● | ● | ● | ● | ● | ● | ● | ● | ● | ● | ● | ● |
| Xodo PDF | ● | ○ | ○ | ◐ | ◐ | ● | ● | ● | ● | ○ | ◐ | ◐ |
| **Self-hosted** | | | | | | | | | | | | |
| PDF Arranger | ● | ● | ◐ | ● | ○ | ● | ● | ○ | ○ | ○ | ◐ | ○ |
| pdfcpu | ● | ● | ● | ● | ◐ | ● | ● | ◐ | ○ | ○ | ● | ○ |
| PDFsam Basic | ● | ● | ◐ | ● | ◐ | ● | ● | ○ | ○ | ○ | ● | ○ |
| Stirling-PDF | ● | ● | ◐ | ● | ◐ | ● | ● | ● | ◐ | ○ | ● | ● |
| **Web** | | | | | | | | | | | | |
| Chrome / Edge | ● | ◐ | ○ | ● | ◐ | ○ | ○ | ○ | ◐ | ○ | ● | ○ |
| iLovePDF | ◐ | ○ | ○ | ○ | ◐ | ● | ● | ● | ◐ | ○ | ● | ◐ |
| PDF24 Tools | ● | ○ | ◐ | ◐ | ◐ | ● | ● | ● | ◐ | ○ | ◐ | ● |
| Sejda | ◐ | ○ | ○ | ◐ | ◐ | ● | ● | ● | ● | ○ | ● | ◐ |
| Smallpdf | ◐ | ○ | ○ | ○ | ◐ | ● | ● | ● | ◐ | ○ | ● | ◐ |

</details>

<sub>Port = portable · Off = works offline · CAD = opens large CAD/A0 · Mark = markup · Tr = translate · Lnx = Windows + Linux.<br>● full · ◐ partial, limited or paid-tier only · ○ not available. Positioning as of 2026 —
feature sets vary by version and licence tier; verify the current release before deciding.
Source data: [`docs/compare_matrix.csv`](docs/compare_matrix.csv).</sub>

## FAQ

**Is it free?** Yes — free and open-source (MIT). No ads, no account, no watermark.

**Do I need to install it?** No. Unzip and run on Windows; `chmod +x` the AppImage on Linux.

**Does it work offline?** Yes, including OCR. Only the optional translate feature calls an
online service, and only when you use it.

**Can it merge without losing bookmarks?** Yes — merging and inserting keep every bookmark and
remap it to the new page numbers.

**What does OCR do?** It turns a scanned page into text you can search, select and copy —
10 languages, entirely offline, and your file is never modified. Table structure recognition is
on the roadmap.

**A free alternative to Adobe Acrobat, PDFsam or Foxit?** For viewing, OCR, merging, splitting,
extracting, inserting, signing and translating — yes, in one lightweight portable app.

## Building from source

> **2.5 source layout.** Starting with 2.5, this repository publishes the application shell —
> UI, editing tools, packaging and resources. Some 2.5 components (rendering engine and caches,
> compare, OCR pipeline, translation, Google sign-in) are closed, so `main` does not build on its own.
> The last fully buildable open-source release is tag [`v2.4.3`](https://github.com/FelixNgH/TorreaderPDF/tree/v2.4.3);
> the instructions below apply to it. Free 2.5 binaries are on the [Releases](https://github.com/FelixNgH/TorreaderPDF/releases) page.

**Requirements:** CMake ≥ 3.25 · Qt 6 (Core, Widgets, Gui, Concurrent, PrintSupport, OpenGL,
OpenGLWidgets, Network) · QPDF ≥ 11 · **PDFium** prebuilt from
[bblanchon/pdfium-binaries](https://github.com/bblanchon/pdfium-binaries/releases) extracted into
`third_party/pdfium/` · *optional* OpenSSL (enables Sign PDF) · *optional* Tesseract (enables OCR).
Optional dependencies are skipped cleanly when absent.

```powershell
# Windows — Visual Studio Build Tools 2022 + vcpkg
vcpkg install qpdf openssl
cmake -B build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release      # -> build/bin/Release/TorReader.exe
```

```bash
# Debian / Ubuntu
sudo apt install cmake qt6-base-dev libqt6opengl6-dev libqt6openglwidgets6 \
                 libqpdf-dev liblcms2-dev libssl-dev libtesseract-dev
cmake -B build && cmake --build build -j$(nproc)   # -> build/bin/TorReader
```

## Architecture

- **Rendering & structural editing** — [PDFium](https://pdfium.googlesource.com/pdfium/)
  (BSD 3-Clause): merge, split, insert, extract, reorder, rotate.
- **Bookmarks & compression** — [QPDF](https://github.com/qpdf/qpdf) (Apache-2.0), lossless
  object-stream compression on save.
- **OCR** — [Tesseract](https://github.com/tesseract-ocr/tesseract) (Apache-2.0); recognised text
  is inserted as invisible text objects into the in-memory document only.
- **UI** — Qt 6 Widgets + OpenGL (`PdfGpuView` single page, `ContinuousView` scroll strip).
- All `FPDF_*` calls are serialized behind a global mutex — PDFium is not thread-safe.

See `THIRD_PARTY_NOTICES.md` for the full dependency list and licences.

## License

MIT for the TorReader PDF source published in this repository ([LICENSE](LICENSE)); third-party
dependencies keep theirs. The 2.5 release binaries are free to use; some 2.5 components (rendering
engine, compare, OCR pipeline, translation) are not part of the public source.

## Author

**Felix Nguyen Huy ([@FelixNgH](https://github.com/FelixNgH))** ·
[torreader.cloud](https://torreader.cloud) ·
[BIMServer.cloud](https://bimserver.cloud) — BIM infrastructure for architecture firms ·
[@FelixNgHuy](https://twitter.com/FelixNgHuy)

Issues and pull requests welcome.
