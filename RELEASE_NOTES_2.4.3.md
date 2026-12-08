# TorReader PDF 2.4.3

2.4.3 is the current build (`project(TorReader VERSION 2.4.3)`). It carries everything from 2.4.0
(see `RELEASE_NOTES_2.4.md`) plus the changes below. Every line can be checked against this build:
the log marker or the probe that shows it is given in brackets.

## Heavy drawings (CAD exports with millions of objects per page)

- **A page with millions of objects is no longer parsed again and again behind the page you are
  looking at.** Link scanning, thumbnails and the sharp-region renderer wait for the first frame
  instead of each holding the PDFium lock for ~6 s in turn (the previous build logged four such holds
  of 6.2 s while opening `COMBINE.pdf`). [`[lockhold] ms=` stays below 5000 on Windows #2 with `COMBINE.pdf`
  and `PHANNGAM.pdf`]
- **A rough preview replaces the blank "Loading…" page** while the sharp render of a heavy first page
  is still running, so the window shows the drawing as soon as the first slice is ready.
  [`[preview] ban ve do dang`]
- **The thumbnail of a heavy first page no longer waits for the full render.** It shows the same rough
  preview until the real thumbnail arrives. The interface thread no longer draws a vector page into its
  own thumbnail (0.2-0.7 s of frozen window each time on the test PC); the background thumbnail worker
  supplies it. [`[thumb] NHAP tu ban ve do dang page= 0`, `[thumb] SKIP GPU thumbnail`, no `[vecthumb]` line]
- **Opening a file from the command line (double-click, "Open with") starts parsing page 1 before the
  window exists**, overlapping the ~1.4 s start-up. The window then adopts that same document (one
  handle, closed once). [`[early] open ok=`, `[early] openFile dung doc mo som`]
- **Re-opening a file you have already viewed shows its first pages at once.** The first three pages
  are kept as 400 px previews in a disk cache (`%LOCALAPPDATA%\Loc Nguyen Huy\TorReader PDF\cache\preview`
  on Windows), keyed by full path + size + modification time, capped at 100 MB, entries older than
  30 days are deleted. A file that was edited (size or time differs) never shows its old preview;
  password-protected and encrypted files are never cached; a damaged or unwritable cache is ignored.
  The preview is replaced by the sharp page when it is ready. [`[preview] tim cache dia: TRUNG`;
  `COMBINE.pdf` re-open: first content 2.0-2.3 s]
- **Windows only: if Explorer already has a thumbnail of the file in its cache it is used as the
  temporary picture** (never requested from Explorer if absent, so it cannot delay opening).
  [`[preview] thumbnail he thong`] Not measurable on the test PC (it has no PDF thumbnail provider).
- **The first page of a very heavy file shows a rough picture within 3 s, even on the very first open.**
  While PDFium is still parsing page 1 (~6.8 s for `COMBINE.pdf`, 2.5 million objects, on the test PC),
  the first content streams of that page are extracted separately and drawn at low resolution in a
  background task, so the window shows the real drawing after 2.5-2.7 s measured from
  the start of the open (`COMBINE.pdf` x3, cache cleared, final test package: 2677 / 2667 / 2369 ms;
  re-open from the disk cache: 2487 / 2418 / 2591 ms). [`[preview] VE LAN DAU`]
  **Known limit:** the sharp full-resolution page still needs the full PDFium parse plus the render
  (~22 s, once ~49 s, on the test PC for this file); PDFium cannot draw a page that is still being parsed.
  A re-open shows the cached picture at once but not under 1 s: ~1.5-1.9 s of every launch is start-up.
- **Fewer long freezes.** `Ctrl+S` on a file with hundreds of comments is split into two short steps
  (write the file, then patch the appearance streams), the Comments list keeps unchanged rows when a
  markup is added or deleted, texture upload for text/image tiles is spread over several frames, and the
  start-up stall report no longer counts window creation as a freeze. [`TORREADER_STALL_WATCH=200`:
  no `[stall]` line during normal use; start-up time is reported separately as `[startup]`]

## Comments and markup

- **Drawing a Rectangle, Ellipse, Line, Arrow, Cloud or Freehand markup on a page that already holds
  comments from other software no longer re-renders the page.** The new shape is painted by the overlay
  and the other software's comments stay where PDFium draws them. [`markup FAST path`, no
  `markup SLOW path`, no `render done page=` after drawing]
- **Undoing the deletion of a Cloud, Arrow or Line brings it back with the correct type** in the
  Comments list (it used to come back as Freehand).
- Drawing a shape updates the Comments list once (it used to be rebuilt twice, ~0.25 s of freeze per
  shape on a 258-comment file). [one `[comments] setComments xong` per drawn shape]
- The Comments panel realises only the rows around the visible area, so the list of the 256 comments
  in `3FL.pdf` is ready in ~60-75 ms on Windows. [`[comments] setComments xong ms= ... hang= 256`]
- Long Text comments are shown in full; opening a comment popup and pressing OK without editing no
  longer overwrites it. `Ctrl+A` / `Ctrl+C` inside a comment box no longer select the PDF text.

## Memory and stability

- **Fixed a page-handle leak.** A page whose memory address was reused after an earlier close was
  mistaken for a double close and never released. [`--memcycle-probe`: pages opened = pages closed;
  no `PAGE-CLOSE-LAI` line]
- The handle counters now count every page opened through the shared tracer, so the three levels
  (documents, pool documents, pages) balance. [`--memcycle-probe` prints `tai lieu`, `pool`, `trang`]
- The memory report (`--twotab-probe`) lists each store separately — page images, tile cache, overlay
  layers, thumbnails, PDFium internals of pool documents and cached pages, free heap — and prints
  what is left unexplained. [`BANGKE` lines]

## Interface

- `Ctrl+Tab` / `Ctrl+Shift+Tab` switch between tabs. [Window menu, `MainWindow.cpp` next/previous tab actions]
- Search no longer runs each query twice (results used to repeat or come out of order); the empty
  Search and Signatures panels explain what to do.
- `File → Open` works with Vietnamese file names.

---

Windows: portable ZIP, no installer, no admin rights.
