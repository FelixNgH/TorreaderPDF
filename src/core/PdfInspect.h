#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 (2.5.0) — NHÓM "COMPARE & INSPECT" phần 2 & 3:
//   · Đọc metadata tài liệu: tiêu đề, tác giả, phần mềm tạo, ngày, khổ trang,
//     phiên bản PDF, phông nhúng.
//   · Tệp đính kèm (embedded files): liệt kê, trích ra, thêm, xoá.
// Toàn bộ chạy trên qpdf, không gọi PDFium ⇒ không cần khoá PDFium.
// ══════════════════════════════════════════════════════════════════════════════

#include <QList>
#include <QString>
#include <QStringList>
#include <QByteArray>

namespace pdfin {

struct FontInfo {
    QString name;        // /BaseFont, đã bỏ tiền tố subset "ABCDEF+"
    QString type;        // Type1 / TrueType / Type0 / Type3 …
    QString encoding;    // WinAnsiEncoding / Identity-H …
    bool    embedded = false;
    bool    subset   = false;
    int     pages    = 0;   // số trang dùng phông này
};

struct Meta {
    QString path;
    qint64  bytes = 0;
    int     pages = 0;
    QString pdfVersion;      // "1.7"
    bool    encrypted = false;
    bool    linearized = false;

    QString title, author, subject, keywords, creator, producer;
    QString createdRaw, createdPretty;
    QString modifiedRaw, modifiedPretty;

    QStringList pageSizes;   // khổ trang duy nhất, ví dụ "595 × 842 pt (A4)"
    QList<FontInfo> fonts;

    QStringList warnings;
};

// Đọc metadata + danh sách phông. Trả false chỉ khi KHÔNG mở được tệp.
bool readMeta(const QString& path, const QByteArray& pwd, Meta* out, QString* err);

// ── ghi metadata (TR-T2) ────────────────────────────────────────────────────
// `Info` giữ nguyên chuỗi người dùng nhập; chuỗi rỗng = XOÁ khoá đó.
// Riêng ngày tháng: truyền chuỗi PDF sẵn ("D:2026...") hoặc rỗng.
struct InfoEdit {
    QString title, author, subject, keywords, creator, producer;
    QString createdRaw, modifiedRaw;   // rỗng = không đổi; "-" = xoá
};
bool writeMeta(const QString& src, const InfoEdit& e, const QString& out,
               const QByteArray& pwd, QString* err);

// ── tệp đính kèm ────────────────────────────────────────────────────────────
struct Attachment {
    QString name;         // tên hiển thị (/UF ưu tiên /F)
    QString description;  // /Desc
    QString mime;         // /Subtype của embedded stream
    qint64  bytes = 0;
};

QList<Attachment> listAttachments(const QString& path, const QByteArray& pwd, QString* err);

// Trích một tệp đính kèm ra `outPath`. Nếu outPath rỗng ⇒ trả dữ liệu qua `data`.
bool extractAttachment(const QString& path, const QString& name, const QString& outPath,
                       QByteArray* data, const QByteArray& pwd, QString* err);

// Trích TẤT CẢ vào thư mục `outDir` (tên tệp được làm sạch, không ghi đè).
bool extractAll(const QString& path, const QString& outDir, QStringList* written,
                const QByteArray& pwd, QString* err);

// Thêm tệp `file` vào tài liệu, ghi ra `out`. `name` rỗng ⇒ lấy tên tệp.
bool addAttachment(const QString& src, const QString& file, const QString& name,
                   const QString& description, const QString& out,
                   const QByteArray& pwd, QString* err);

// Xoá tệp đính kèm theo tên, ghi ra `out`.
bool removeAttachment(const QString& src, const QString& name, const QString& out,
                      const QByteArray& pwd, QString* err);

// Tên tệp an toàn trên Windows (bỏ ký tự cấm, cắt dài).
QString safeFileName(const QString& raw);

// "D:20260617120000+07'00'" ⇒ "2026-06-17 12:00:00 +07:00"
QString prettyPdfDate(const QString& raw);

}  // namespace pdfin
