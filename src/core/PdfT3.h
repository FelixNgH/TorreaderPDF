#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T3 (2.5.0) — các công cụ PDF còn thiếu cho menu Tools.
//
//   Nhóm Page Layout      : Poster/Tile, Divide page, Combine to single page,
//                           Fix page size, Page dimensions
//   Nhóm Add to Pages     : Stamp, Table of contents, Edit bookmarks
//   Nhóm Optimize & Repair: Sanitize (JS / tệp nhúng / metadata ẩn)
//   Nhóm Protect & Sign   : chèn ảnh chữ ký, kiểm tra chữ ký số
//   Nhóm Scan & OCR       : Deskew, Denoise/binarize, Scanner effect, Verify OCR
//   Nhóm Convert from PDF : Greyscale, JSON
//
// Thư viện: qpdf 12.3.2 (Apache-2.0) · PDFium (BSD-3-Clause) ·
//           Leptonica 1.87.0 (BSD-2-Clause) · Tesseract 5.5.2 (Apache-2.0) ·
//           OpenSSL 3.6.2 (Apache-2.0).
// KHÔNG có thư viện GPL/AGPL.
//
// LUẬT: tệp gốc CHỈ ĐỌC; mọi kết quả ghi ra tệp mới. Việc nặng chạy ở luồng
// gọi (MainWindow dùng QtConcurrent) và kiểm tra `cancelled` giữa các trang.
// ══════════════════════════════════════════════════════════════════════════════

#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>
#include <functional>

namespace trt3 {

struct Result {
    bool        ok = false;
    QString     message;     // tiếng Anh, hiện thẳng cho người dùng
    QStringList outputs;     // đường dẫn tuyệt đối
    QVariantMap info;        // số liệu + "report" (bảng nhiều dòng) cho hộp thoại
};

// Mã việc — chuỗi ổn định dùng chung cho menu, sidebar, hộp thoại và probe.
namespace op {
inline const char* Poster       = "layout.poster";
inline const char* Divide       = "layout.divide";
inline const char* Combine      = "layout.combine";
inline const char* FixSize      = "layout.fixsize";
inline const char* Dimensions   = "layout.dimensions";
inline const char* Stamp        = "add.stamp";
inline const char* Toc          = "add.toc";
inline const char* Bookmarks    = "bookmarks.edit";
inline const char* Sanitize     = "opt.sanitize";
inline const char* SignImage    = "sign.image";
inline const char* ValidateSign = "sign.validate";
inline const char* Deskew       = "scan.deskew";
inline const char* Denoise      = "scan.denoise";
inline const char* ScanEffect   = "scan.effect";
inline const char* VerifyOcr    = "scan.verifyocr";
inline const char* Greyscale    = "conv.greyscale";
inline const char* Json         = "conv.json";
}  // namespace op

// Chạy một công cụ. `cancelled` được gọi giữa các trang; trả true ⇒ dừng và
// xoá tệp dở. Rỗng nghĩa là không huỷ được.
Result run(const QString& srcPath, const QString& opId, const QVariantMap& params,
           const QString& outDir = QString(),
           std::function<bool()> cancelled = nullptr);

// ── tiện ích dùng chung cho hộp thoại ───────────────────────────────────────
bool ocrAvailable(QString* whyNot);     // Tesseract + traineddata
bool imageToolsAvailable(QString* whyNot);  // Leptonica

struct Bookmark {
    QString title;
    int     page = 1;      // 1-based
    int     level = 0;     // 0 = cấp 1
};

QVector<Bookmark> readBookmarks(const QString& path, QString* err = nullptr);
bool writeBookmarks(const QString& srcPath, const QVector<Bookmark>& items,
                    const QString& dstPath, QString* err);

struct SignatureInfo3 {
    QString signer;
    QString reason;
    QString time;
    QString error;
    bool    cryptoValid = false;
    bool    chainTrusted = false;
    int     page = -1;      // 1-based, -1 nếu không xác định
};

QVector<SignatureInfo3> validateSignatures(const QString& path, QString* err);

struct PageDim {
    int     page = 1;
    double  wPt = 0, hPt = 0;      // khổ nhìn (đã tính /Rotate)
    double  cropW = 0, cropH = 0;
    int     rotate = 0;
    QString paper;                  // "A4", "A1", "Custom"…
};
QVector<PageDim> pageDimensions(const QString& path, QString* err = nullptr);

// Tên khổ giấy theo point ("" nếu không khớp khổ chuẩn nào).
QString paperName(double wPt, double hPt);

}  // namespace trt3
