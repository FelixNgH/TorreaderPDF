#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 (2.5.0) — Redact: xoá THẬT nội dung nằm dưới vùng chọn
// ══════════════════════════════════════════════════════════════════════════════
// Lõi L5 chạy qua op-log: xoá ký tự, cắt vector, sửa pixel cục bộ, quét Form/OCG.
// Lưu bản mới và kiểm lại chữ sau mở lại trước khi xuất.
#include <QString>
#include <QRectF>
#include <QVector>

namespace pdfredact {

// Vùng cần xoá. `rectPt` ở toạ độ TRANG (point, gốc dưới-trái) — cùng hệ với
// FPDF_GetPageWidth/Height sau khi đã áp /Rotate.
struct Box {
    int    page = 0;
    QRectF rectPt;
};

struct Hit {
    int     page = 0;
    QRectF  rectPt;
    QString text;
};

struct Report {
    int pagesTouched = 0;
    int textRemoved = 0;
    int pathsRemoved = 0;
    int pagesFlattened = 0;   // giữ tương thích báo cáo; lõi L5 luôn bằng 0
    int boxesDrawn = 0;
    QStringList notes;
    bool ok() const { return pagesTouched > 0; }
};

// Tìm mọi lần xuất hiện của `query` (so khớp nguyên văn, tuỳ chọn phân biệt hoa thường).
QVector<Hit> findText(const QString& path, const QString& query, bool matchCase,
                      QString* err, int maxHits = 500);

// Áp dụng xoá. `drawBlack` = vẽ ô đen đè lên (mặc định nên bật cho dễ thấy).
bool apply(const QString& src, const QVector<Box>& boxes, bool drawBlack,
           const QString& out, Report* rep, QString* err);

// Đếm số ký tự còn lại trong một vùng của tệp — dùng để CHỨNG MINH đã xoá sạch.
int textCharsIn(const QString& path, int page, const QRectF& rectPt, QString* err);

}  // namespace pdfredact
