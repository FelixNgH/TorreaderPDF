#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 (2.5.0) — Convert to PDF / Convert from PDF
// ══════════════════════════════════════════════════════════════════════════════
// Chiều VÀO: ảnh (JPG/PNG/BMP/GIF/WebP/TIFF/SVG) → PDF một tệp nhiều trang;
//            Text / Markdown → PDF (dàn trang bằng QTextDocument).
// Chiều RA:  PNG/JPG/WebP/TIFF/BMP (chọn DPI + dải trang), Text, SVG (đường
//            vector THẬT lấy từ đối tượng path của PDFium), CSV/xlsx (bảng).
//
// Giấy phép thư viện dùng thêm ở đây:
//   · libtiff  (LibTIFF license, kiểu BSD)  — đọc/ghi TIFF
//   · libwebp  (BSD-3-Clause)               — đọc/ghi WebP
//   · QtSvg    (LGPL-3.0, liên kết động)    — đọc SVG
//   · Qt Gui   (LGPL-3.0, liên kết động)    — QTextDocument::setMarkdown, PNG/JPG/BMP
// Không có thư viện GPL/AGPL nào.
#include <QString>
#include <QStringList>
#include <QImage>
#include <QVector>
#include <QRectF>

namespace pdfconv {

// ── khổ giấy cho chiều VÀO ───────────────────────────────────────────────────
enum class Sheet { FitImage, A4, A3, A5, Letter, Legal };

struct ToPdfOptions {
    Sheet  sheet      = Sheet::A4;
    bool   landscape  = false;   // chỉ áp dụng khi sheet != FitImage
    double marginMm   = 10.0;    // lề đều bốn phía
    bool   fitPage    = true;    // thu ảnh cho vừa trang (giữ tỉ lệ); false = đúng cỡ ảnh
    int    jpegQuality = 92;     // khi phải nén ảnh lớn
    bool   grayscale  = false;
    // Dàn trang văn bản
    QString fontFamily = QStringLiteral("Segoe UI");
    int     fontSizePt = 11;
    double  lineHeight = 1.35;
};

// Nạp MỘT ảnh bất kỳ về QImage (ARGB32). Tự chọn đường giải mã theo đuôi tệp.
bool loadImage(const QString& path, QImage* out, QString* err);

// Ảnh → PDF. `files` giữ nguyên thứ tự; mỗi tệp một trang (hoặc nhiều trang nếu
// TIFF nhiều khung). Trả về số trang đã ghi qua `pagesOut`.
bool imagesToPdf(const QStringList& files, const ToPdfOptions& opt, const QString& out,
                 QString* err, int* pagesOut = nullptr);

// Văn bản thuần / Markdown → PDF.
bool textToPdf(const QString& text, const QString& title, const ToPdfOptions& opt,
               const QString& out, QString* err);
bool markdownToPdf(const QString& markdown, const QString& title, const ToPdfOptions& opt,
                   const QString& out, QString* err);

// Tự nhận loại theo đuôi tệp (.md/.markdown/.txt hoặc ảnh) rồi gọi hàm trên.
bool fileToPdf(const QString& src, const ToPdfOptions& opt, const QString& out, QString* err);

// Đuôi tệp có phải ảnh mà app đọc được không (dùng cho hộp thoại).
bool isImageFile(const QString& path);
QStringList imageNameFilters();

// ── chiều RA ────────────────────────────────────────────────────────────────
enum class ImageFmt { Png, Jpg, Webp, Tiff, Bmp };

struct ImageExportOptions {
    QVector<int> pages;        // rỗng = tất cả
    int          dpi = 150;
    ImageFmt     fmt = ImageFmt::Png;
    int          quality = 90;  // JPG/WebP (WebP dùng lossless khi quality>=100)
    bool         grayscale = false;
    QString      stem;          // tiền tố tên tệp; rỗng = tên tệp nguồn
};

bool pdfToImages(const QString& src, const ImageExportOptions& opt, const QString& outDir,
                 QStringList* written, QString* err);

// Chữ của toàn bộ tài liệu (có dấu phân trang) hoặc chỉ một dải trang.
bool pdfToText(const QString& src, const QVector<int>& pages, bool pageMarkers,
               const QString& out, QString* err, int* charsOut = nullptr);

// SVG vector: path + text lấy từ PDFium. `page` tính từ 0.
bool pdfToSvg(const QString& src, int page, const QString& out, QString* err,
              int* pathsOut = nullptr, int* textsOut = nullptr);

// Bảng → CSV hoặc .xlsx (dùng lại tablex của check_schedule).
bool pdfTables(const QString& src, const QVector<int>& pages, bool asXlsx,
               const QString& out, QString* err, int* rowsOut = nullptr, int* tablesOut = nullptr);

// Tên tệp an toàn (bỏ ký tự Windows cấm).
QString safeFileName(const QString& raw);
QString fmtExt(ImageFmt f);

}  // namespace pdfconv
