#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 — DANH MỤC TOOL (một nguồn chân lý cho MENU Tools và SIDEBAR Tools).
//   Chỉ khai báo tool ĐÃ CÓ. Nhóm không có tool nào thì không xuất hiện ⇒
//   không có nút chết (SPEC_TOOLS_MENU_250 §1).
// ══════════════════════════════════════════════════════════════════════════════

#include <QList>
#include <QString>

namespace toolcat {

enum class Kind {
    PdfTool,    // mở hộp thoại tham số rồi chạy pdftk::run
    Command,    // chạy lệnh có sẵn của app (mã TrCmd)
    Printer,    // hành động máy in ảo (MainWindow xử lý)
    Inspect,    // hộp thoại Compare / Metadata / Attachments (MainWindow xử lý)
    Dialog,     // hộp thoại của TR-T2 (chuyển đổi / redact / form) — MainWindow xử lý
    T3          // TR-T3: hộp thoại tham số / bookmark / kiểm chữ ký — MainWindow xử lý
};

struct Entry {
    QString id;       // mã op pdftk, mã TrCmd, hoặc "printer.*"
    QString label;    // cấp 2 trong menu / dòng trong sidebar
    QString hint;     // tooltip
    Kind    kind = Kind::PdfTool;
    bool    needsDoc = true;
};

struct Group {
    QString      id;
    QString      label;   // cấp 1 trong menu
    QString      icon;    // tên icon BrandTheme
    QList<Entry> tools;
};

// Danh sách nhóm ĐÃ CÓ tool (đã lọc theo bản Store).
const QList<Group>& groups();

// Tìm entry theo id (nullptr nếu không có).
const Entry* find(const QString& id);

// Nhóm chứa entry (dùng cho tiêu đề hộp thoại).
QString groupLabelOf(const QString& entryId);

}  // namespace toolcat
