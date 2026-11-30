#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 (2.5.0) — Bộ công cụ PDF cho menu Tools.
//   • Việc CẤU TRÚC (tách trang, xoay, nén, sửa, tuyến tính hoá, mã hoá, làm
//     phẳng, bỏ chú thích, đảo thứ tự) → qpdf 12.3.2 (Apache-2.0).
//   • Việc VẼ THÊM NỘI DUNG (số trang, đầu/chân trang, watermark, Bates) →
//     PDFium (BSD-3) tạo một PDF "lớp phủ" rồi qpdf dán lên từng trang.
//   • Việc DÀN TRANG (N-up, booklet, xoay góc tuỳ ý) → qpdf dựng trang mới và
//     đặt trang gốc thành XObject.
//
// LUẬT CHUNG: KHÔNG BAO GIỜ ghi đè tệp gốc. Mọi hàm ghi ra tệp MỚI trong
// `outDir` (mặc định: cùng thư mục tệp gốc) và trả danh sách tệp đã tạo.
// ══════════════════════════════════════════════════════════════════════════════

#include <QString>
#include <QStringList>
#include <QVariantMap>

namespace pdftk {

struct Result {
    bool        ok = false;
    QString     message;    // tiếng Anh, hiện thẳng cho người dùng
    QStringList outputs;    // đường dẫn tuyệt đối các tệp đã tạo
    QVariantMap info;       // số liệu để báo cáo (pages, bytesBefore/After…)
};

// Mã việc — chuỗi ổn định, dùng chung cho menu, sidebar, hộp thoại và probe.
namespace op {
inline const char* SplitPages    = "split.pages";
inline const char* SplitRanges   = "split.ranges";
inline const char* Rotate        = "rotate.any";
inline const char* RemoveBlank   = "pages.blank";
inline const char* Reverse       = "pages.reverse";
inline const char* Compress      = "opt.compress";
inline const char* Repair        = "opt.repair";
inline const char* Linearize     = "opt.linearize";
inline const char* Encrypt       = "protect.encrypt";
inline const char* Decrypt       = "protect.decrypt";
inline const char* Flatten       = "opt.flatten";
inline const char* RemoveAnnots  = "opt.removeannots";
inline const char* PageNumbers   = "add.pagenum";
inline const char* HeaderFooter  = "add.headerfooter";
inline const char* Watermark     = "add.watermark";
inline const char* WatermarkImg  = "add.watermarkimg";
inline const char* Bates         = "add.bates";
inline const char* Crop          = "layout.crop";
inline const char* NUp           = "layout.nup";
inline const char* Booklet       = "layout.booklet";
}  // namespace op

// Chạy một việc. `srcPath` là tệp đang mở (chỉ ĐỌC).
// `pwd` = mật khẩu mở tệp (rỗng nếu không khoá).
Result run(const QString& srcPath, const QString& opId, const QVariantMap& params,
           const QString& outDir = QString(), const QByteArray& pwd = QByteArray());

// Số trang của tệp (0 nếu không mở được) — dùng cho hộp thoại hiện "of N pages".
int pageCount(const QString& srcPath, const QByteArray& pwd = QByteArray());

// Kiểm tra tệp có mật khẩu mở hay không.
bool isEncrypted(const QString& srcPath);

}  // namespace pdftk
