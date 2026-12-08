#include "ToolCatalog.h"
#include "core/PdfT3.h"
#include "core/PdfToolKit.h"
#include "core/VirtualPrinter.h"

namespace toolcat {
namespace {

QList<Group> build() {
    QList<Group> gs;

    // ── 1. Organize Pages ───────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("organize");
        g.label = QStringLiteral("Organize Pages");
        g.icon = QStringLiteral("layers");
        g.tools << Entry{QStringLiteral("page.insert"), QStringLiteral("Insert Pages…"),
                         QStringLiteral("Insert pages from another PDF before or after the current page"), Kind::Command, true}
                << Entry{QStringLiteral("page.delete"), QStringLiteral("Delete Pages…"),
                         QStringLiteral("Remove the current page"), Kind::Command, true}
                << Entry{QStringLiteral("page.extract"), QStringLiteral("Extract Pages…"),
                         QStringLiteral("Save the current page to a new PDF"), Kind::Command, true}
                << Entry{QStringLiteral("page.options"), QStringLiteral("Page Options…"),
                         QStringLiteral("Open options for the current page"), Kind::Command, true}
                << Entry{QStringLiteral("org.merge"), QStringLiteral("Merge files…"),
                         QStringLiteral("Combine several PDFs into one new file"), Kind::Command, false}
                << Entry{QStringLiteral("org.extractall"), QStringLiteral("Extract all pages…"),
                         QStringLiteral("Write every page as its own PDF"), Kind::Command, true}
                << Entry{QString::fromLatin1(pdftk::op::SplitPages), QStringLiteral("Split every N…"),
                         QStringLiteral("Cut the file into pieces of N pages"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::SplitRanges), QStringLiteral("Split by ranges…"),
                         QStringLiteral("Cut by ranges such as 1-3, 4-6, 10"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Rotate), QStringLiteral("Rotate pages…"),
                         QStringLiteral("Turn pages by 90/180/270° or any angle"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Reverse), QStringLiteral("Reverse order"),
                         QStringLiteral("Last page becomes the first"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::RemoveBlank), QStringLiteral("Remove blanks"),
                         QStringLiteral("Drop pages that carry no ink"), Kind::PdfTool, true};
        gs << g;
    }

    // ── 2. Page Layout ──────────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("layout");
        g.label = QStringLiteral("Page Layout");
        g.icon = QStringLiteral("rectangle-horizontal");
        g.tools << Entry{QString::fromLatin1(pdftk::op::NUp), QStringLiteral("N-up…"),
                         QStringLiteral("2, 4, 6 or 9 pages on one sheet"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Booklet), QStringLiteral("Booklet…"),
                         QStringLiteral("Saddle-stitch imposition for double-sided printing"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Crop), QStringLiteral("Crop margins…"),
                         QStringLiteral("Trim a margin off every page"), Kind::PdfTool, true}
                // ── TR-T3 ──────────────────────────────────────────────────
                << Entry{QString::fromLatin1(trt3::op::Poster), QStringLiteral("Poster / Tile…"),
                         QStringLiteral("Blow one page up to a grid of printable tiles"),
                         Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Divide), QStringLiteral("Divide page…"),
                         QStringLiteral("Cut a page into 2, 4 or more smaller pages"),
                         Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Combine), QStringLiteral("Combine to single page…"),
                         QStringLiteral("Place every page on one large sheet"),
                         Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::FixSize), QStringLiteral("Fix page size…"),
                         QStringLiteral("Rebuild every page on A4, A3, Letter…"),
                         Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Dimensions), QStringLiteral("Page dimensions…"),
                         QStringLiteral("Measure every page and export a CSV"),
                         Kind::T3, true};
        gs << g;
    }

    // ── 3. Add to Pages ─────────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("add");
        g.label = QStringLiteral("Add to Pages");
        g.icon = QStringLiteral("type");
        g.tools << Entry{QString::fromLatin1(pdftk::op::PageNumbers), QStringLiteral("Page numbers…"),
                         QStringLiteral("Stamp a number in any of nine positions"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::HeaderFooter), QStringLiteral("Header && footer…"),
                         QStringLiteral("Text at the top/bottom of every page"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Watermark), QStringLiteral("Watermark text…"),
                         QStringLiteral("Diagonal text watermark"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::WatermarkImg), QStringLiteral("Watermark image…"),
                         QStringLiteral("Stamp a logo or picture on every page"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Bates), QStringLiteral("Bates numbers…"),
                         QStringLiteral("Sequential legal numbering such as DOC000123"), Kind::PdfTool, true}
                // ── TR-T3 ──────────────────────────────────────────────────
                << Entry{QString::fromLatin1(trt3::op::Stamp), QStringLiteral("Stamp…"),
                         QStringLiteral("APPROVED / DRAFT / VOID — text or picture stamp"),
                         Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Toc), QStringLiteral("Table of contents…"),
                         QStringLiteral("Build a clickable contents page from bookmarks"),
                         Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Bookmarks), QStringLiteral("Edit bookmarks…"),
                         QStringLiteral("Add, rename, reorder and nest bookmarks"),
                         Kind::T3, true};
        gs << g;
    }

    // ── 4. Optimize & Repair ────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("optimize");
        g.label = QStringLiteral("Optimize && Repair");
        g.icon = QStringLiteral("zap");
        g.tools << Entry{QString::fromLatin1(pdftk::op::Compress), QStringLiteral("Compress…"),
                         QStringLiteral("Recompress streams and object streams"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Repair), QStringLiteral("Repair file"),
                         QStringLiteral("Rebuild the file structure, skipping what is broken"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Linearize), QStringLiteral("Linearize"),
                         QStringLiteral("Reorder the file so the first page opens sooner"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Flatten), QStringLiteral("Flatten"),
                         QStringLiteral("Bake comments and form fields into the page"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::RemoveAnnots), QStringLiteral("Remove annotations"),
                         QStringLiteral("Delete every comment, mark-up and form field"), Kind::PdfTool, true}
                // ── TR-T3 ──────────────────────────────────────────────────
                << Entry{QString::fromLatin1(trt3::op::Sanitize), QStringLiteral("Sanitize…"),
                         QStringLiteral("Strip JavaScript, launch actions, attachments and hidden metadata"),
                         Kind::T3, true};
        gs << g;
    }

    // ── 5. Protect & Sign ───────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("protect");
        g.label = QStringLiteral("Protect && Sign");
        g.icon = QStringLiteral("lock");
        g.tools << Entry{QString::fromLatin1(pdftk::op::Encrypt), QStringLiteral("Password && rights…"),
                         QStringLiteral("AES-256 password plus print/copy/edit rights"), Kind::PdfTool, true}
                << Entry{QString::fromLatin1(pdftk::op::Decrypt), QStringLiteral("Remove password"),
                         QStringLiteral("Save an unlocked copy of a protected file"), Kind::PdfTool, true}
                << Entry{QStringLiteral("redact.area"), QStringLiteral("Redact…"),
                         QStringLiteral("Delete text and graphics under the marked areas for real"),
                         Kind::Dialog, true}
                // ── TR-T3 ──────────────────────────────────────────────────
                << Entry{QString::fromLatin1(trt3::op::SignImage), QStringLiteral("Signature image…"),
                         QStringLiteral("Place a picture of your handwritten signature"),
                         Kind::T3, true}
                << Entry{QStringLiteral("sign.digital"), QStringLiteral("Digital signature…"),
                         QStringLiteral("Sign with a PKCS#12 certificate (.pfx)"),
                         Kind::T3, true}
                << Entry{QStringLiteral("sign.finalize"), QStringLiteral("Finalize Signature"),
                         QStringLiteral("Complete placing a digital signature"), Kind::Command, true}
                << Entry{QStringLiteral("sign.cancel"), QStringLiteral("Cancel Signature"),
                         QStringLiteral("Cancel placing a digital signature"), Kind::Command, true}
                << Entry{QString::fromLatin1(trt3::op::ValidateSign), QStringLiteral("Validate signatures…"),
                         QStringLiteral("Check every signature with OpenSSL"),
                         Kind::T3, true};
        gs << g;
    }

    // ── 5b. Convert to PDF (TR-T2) ──────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("convert-in");
        g.label = QStringLiteral("Convert to PDF");
        g.icon = QStringLiteral("file-input");
        g.tools << Entry{QStringLiteral("conv.images"), QStringLiteral("Images to PDF…"),
                         QStringLiteral("JPG, PNG, WebP, BMP, TIFF, SVG — many files into one PDF"),
                         Kind::Dialog, false}
                << Entry{QStringLiteral("conv.text"), QStringLiteral("Text / Markdown to PDF…"),
                         QStringLiteral("Plain text or Markdown, styled and paginated"),
                         Kind::Dialog, false};
        gs << g;
    }

    // ── 5c. Convert from PDF (TR-T2) ────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("convert-out");
        g.label = QStringLiteral("Convert from PDF");
        g.icon = QStringLiteral("file-output");
        g.tools << Entry{QStringLiteral("conv.toimages"), QStringLiteral("Pages to images…"),
                         QStringLiteral("PNG, JPG, WebP, TIFF, BMP — choose DPI and pages"),
                         Kind::Dialog, true}
                << Entry{QStringLiteral("conv.totext"), QStringLiteral("Extract text…"),
                         QStringLiteral("Plain text with optional page markers"), Kind::Dialog, true}
                << Entry{QStringLiteral("conv.tosvg"), QStringLiteral("Page to SVG…"),
                         QStringLiteral("Real vector paths, not a wrapped bitmap"), Kind::Dialog, true}
                << Entry{QStringLiteral("conv.totable"), QStringLiteral("Tables to CSV / Excel…"),
                         QStringLiteral("Detect tables and write CSV or XLSX"), Kind::Dialog, true}
                // ── TR-T3 ──────────────────────────────────────────────────
                << Entry{QString::fromLatin1(trt3::op::Greyscale), QStringLiteral("Greyscale…"),
                         QStringLiteral("Turn every page into greyscale"), Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Json), QStringLiteral("Export JSON…"),
                         QStringLiteral("Metadata, page sizes, text, bookmarks and signatures"),
                         Kind::T3, true};
        gs << g;
    }

    // ── 5d. Forms (TR-T2) ───────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("forms");
        g.label = QStringLiteral("Forms");
        g.icon = QStringLiteral("form-input");
        g.tools << Entry{QStringLiteral("form.fill"), QStringLiteral("Fill form…"),
                         QStringLiteral("List every field, fill it in and save a copy"),
                         Kind::Dialog, true};
        gs << g;
    }

    // ── 6. Scan & OCR ───────────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("scan");
        g.label = QStringLiteral("Scan && OCR");
        g.icon = QStringLiteral("scan-text");
        g.tools                 << Entry{QStringLiteral("ocr.page"), QStringLiteral("OCR…"),
                         QStringLiteral("Turn a scanned page into selectable text"), Kind::Command, true}
                << Entry{QStringLiteral("ocr.all"), QStringLiteral("Recognize whole document"),
                         QStringLiteral("Run OCR on all pages"), Kind::Command, true}
                << Entry{QStringLiteral("tools.translate"), QStringLiteral("Translate selection…"),
                         QStringLiteral("Translate selected text"), Kind::Command, true}
                // ── TR-T3 ──────────────────────────────────────────────────
                << Entry{QString::fromLatin1(trt3::op::Deskew), QStringLiteral("Deskew…"),
                         QStringLiteral("Straighten a crooked scan"), Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::Denoise), QStringLiteral("Denoise / binarize…"),
                         QStringLiteral("Clean a noisy scan into crisp black and white"), Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::ScanEffect), QStringLiteral("Scanner effect…"),
                         QStringLiteral("Make a clean PDF look like a scanned sheet"), Kind::T3, true}
                << Entry{QString::fromLatin1(trt3::op::VerifyOcr), QStringLiteral("Verify OCR…"),
                         QStringLiteral("Per-word confidence report with boxed weak words"), Kind::T3, true};
        gs << g;
    }

    // ── 7. Compare & Inspect ────────────────────────────────────────────────
    {
        Group g;
        g.id = QStringLiteral("inspect");
        g.label = QStringLiteral("Compare && Inspect");
        g.icon = QStringLiteral("info");
        g.tools << Entry{QStringLiteral("inspect.compare"), QStringLiteral("Compare documents…"),
                         QStringLiteral("Text and graphic differences, sheet by sheet"),
                         Kind::Inspect, false}
                << Entry{QStringLiteral("inspect.crosscheck"), QStringLiteral("Cross-Check"),
                         QStringLiteral("Compare two PDFs side by side with linked pins"),
                         Kind::Inspect, false}
                << Entry{QStringLiteral("file.properties"), QStringLiteral("Metadata && fonts…"),
                         QStringLiteral("Title, author, producer, dates, page size, PDF version, fonts"),
                         Kind::Inspect, true}
                << Entry{QStringLiteral("meta.edit"), QStringLiteral("Edit metadata…"),
                         QStringLiteral("Change title, author, subject, keywords, creator and dates"),
                         Kind::Dialog, true}
                << Entry{QStringLiteral("inspect.attach"), QStringLiteral("Attachments…"),
                         QStringLiteral("List, extract, add or remove embedded files"),
                         Kind::Inspect, true};
        gs << g;
    }

    // ── 8. Virtual printer (mục 4 spec) ─────────────────────────────────────
    // Ẩn ở bản MS Store: gói MSIX không tạo được printer/port.
    if (!vprint::isStoreBuild()) {
        Group g;
        g.id = QStringLiteral("printer");
        g.label = QStringLiteral("Virtual printer");
        g.icon = QStringLiteral("printer");
        g.tools << Entry{QStringLiteral("printer.dialog"), QStringLiteral("Printer settings…"),
                         QStringLiteral("Install, remove and see where prints land"), Kind::Printer, false}
                << Entry{QStringLiteral("printer.install"), QStringLiteral("Install printer"),
                         QStringLiteral("Adds the printer (asks for administrator once)"), Kind::Printer, false}
                << Entry{QStringLiteral("printer.remove"), QStringLiteral("Remove printer"),
                         QStringLiteral("Deletes the printer and its port"), Kind::Printer, false}
                << Entry{QStringLiteral("printer.spool"), QStringLiteral("Open spool folder"),
                         QStringLiteral("Folder where printed PDFs are collected"), Kind::Printer, false};
        gs << g;
    }
    for (auto& group : gs) {
        for (auto it = group.tools.begin(); it != group.tools.end();) {
            if (it->id == QLatin1String(trt3::op::VerifyOcr)
#if !defined(TORREADER_PRIVATE)
                || it->id == QLatin1String("conv.totable")
#endif
            ) it = group.tools.erase(it);
            else ++it;
        }
    }
    return gs;
}

}  // namespace

const QList<Group>& groups() {
    static const QList<Group> g = build();
    return g;
}

const Entry* find(const QString& id) {
    for (const Group& g : groups())
        for (const Entry& e : g.tools)
            if (e.id == id) return &e;
    return nullptr;
}

QString groupLabelOf(const QString& entryId) {
    for (const Group& g : groups())
        for (const Entry& e : g.tools)
            if (e.id == entryId) return g.label;
    return QString();
}

}  // namespace toolcat
