<p align="center">
  <img src="docs/logo_2.5.png" alt="TorReader PDF" width="128">
</p>
<h1 align="center">TorReader PDF</h1>
<p align="center">
  <a href="https://github.com/FelixNgH/TorreaderPDF/releases/latest"><img src="https://raw.githubusercontent.com/FelixNgH/TorreaderPDF/badges/release.svg" alt="Release"></a>
  <a href="https://github.com/FelixNgH/TorreaderPDF/releases"><img src="https://raw.githubusercontent.com/FelixNgH/TorreaderPDF/badges/downloads.svg" alt="Downloads"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/FelixNgH/TorreaderPDF?v=2" alt="License: MIT"></a>
  <img src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux-blue" alt="Platform">
</p>

A free, portable PDF reader and editor for Windows and Linux, built for people who work with
large technical documents — drawing sets, tender packages, scanned reports — often on machines
where installing software is awkward or not permitted.

No installer, no account, no upload, no internet required. A **300-page A1 CAD set** opens in
one to two seconds and scrolls without freezing: pages render in short interruptible slices
backed by a memory + disk cache, and off-screen pages are evicted so RAM stays flat.

![TorReader PDF 2.6 — a drawing set with page thumbnails](docs/screenshots/2.6/viewer.png)

### ✨ What's new in 2.6

<details open>
<summary><b>Viewer and markup</b></summary>

- Smoother markup on heavy drawing pages: placing, moving and undo respond without stalling.
- A tidier **Help** menu.

![Markup on a drawing](docs/screenshots/2.6/markup.png)

</details>

<details>
<summary><b>Edit PDF Pro — edit text and objects (optional module)</b></summary>

- Edit text lines and graphic objects directly on the page, with undo/redo, then save.
- Free for 7 days at a time by publishing one public post; viewing, comments and printing are always free.
- Edit PDF Pro is a separate module shipped in the packages. **Its source is not part of this repository.**

</details>

<details>
<summary><b>Everyday tools (since 2.5)</b></summary>

- **Compare two documents**, **OCR** for scans (offline), **digital signatures**, **compress & repair**.
- **Convert** pages to images, Excel and SVG; to and from TIFF. **True redaction**.
- **TorReader PDF virtual printer** and a **Safe Mode launcher** for older graphics drivers.

</details>

### ⬇ Download

Packages are on the [Releases](https://github.com/FelixNgH/TorreaderPDF/releases) page. The latest published
release is **2.5.0**; 2.6.0 packages are not published yet.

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
| **TorReader PDF** | ● | ◐ | ● | ● | ● | ● | ● | ● | ● | ● | ● | ● |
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

**Is it free?** Yes — free to use, no ads, no account, no watermark. The application source is in this
repository (MIT); the Edit PDF Pro module is closed (see [License](#license)).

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

> **2.6 source.** This repository holds the whole application — viewer, rendering engine and caches,
> markup, compare, OCR, translation — except the **Edit PDF Pro** module, so it builds on its own.
> Built from this source, redaction uses the 2.5 implementation.

**Requirements:** CMake ≥ 3.25 · Qt 6 (Core, Widgets, Gui, Concurrent, PrintSupport, OpenGL,
OpenGLWidgets, Network) · QPDF ≥ 11 · **PDFium** prebuilt from
[bblanchon/pdfium-binaries](https://github.com/bblanchon/pdfium-binaries/releases) extracted into
`third_party/pdfium/` · *optional* OpenSSL (enables Sign PDF) · *optional* Tesseract (enables OCR).
Optional dependencies are skipped cleanly when absent.

```powershell
# Windows — Visual Studio Build Tools 2022 + vcpkg
vcpkg install qpdf openssl
# PDFium: extract a bblanchon/pdfium-binaries build into third_party/pdfium first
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

MIT for the source published in this repository ([LICENSE](LICENSE)); third-party dependencies keep
theirs. The release binaries are free to use; the Edit PDF Pro module inside them is not open source.

## Author

**Felix Nguyen Huy ([@FelixNgH](https://github.com/FelixNgH))** ·
[torreader.cloud](https://torreader.cloud) ·
[BIMServer.cloud](https://bimserver.cloud) — BIM infrastructure for architecture firms ·
[@FelixNgHuy](https://twitter.com/FelixNgHuy)

Issues and pull requests welcome.
