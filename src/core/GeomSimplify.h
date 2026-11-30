#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-AG6 A3b — LÀM GỌN HÌNH HỌC VECTOR CHO AI ĐỌC
// ══════════════════════════════════════════════════════════════════════════════
// Đầu vào là danh sách đối tượng vẽ thô của PdfStruct (mỗi đối tượng là vài subpath
// điểm, đã áp CTM, đã rút đường cong thành đoạn). Đầu ra là **hình đã làm gọn**:
//
//   1. cắt subpath thành ĐOẠN thẳng;
//   2. BỎ ĐOẠN TRÙNG (bản vẽ hay vẽ đè một nét hai lần);
//   3. NỐI đoạn liền nhau tại điểm nối bậc 2 ⇒ polyline (giữ đỉnh ở chỗ gãy);
//   4. BỎ ĐỈNH THẲNG HÀNG (lệch < 0,35 pt) ⇒ polyline không bị "rác đỉnh";
//   5. nhận HÌNH KHÉP KÍN: chữ nhật, hình tròn, đa giác (kèm số cạnh);
//   6. đánh số ổn định (cùng một trang ⇒ cùng một số giữa các lượt gọi);
//   7. quan hệ không gian: hình nào NẰM TRONG hình nào, chữ nào NẰM TRONG / GẦN hình nào.
//
// ⛔ KHÔNG tính diện tích/chu vi, KHÔNG suy luận phòng, KHÔNG đọc khung tên/tỉ lệ
// (owner 09/11 bỏ phần chuyên ngành). Chỉ hình học chuẩn + chữ/số đúng.
#include <QColor>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>

#include "PdfStruct.h"

namespace geoms {

struct Shape {
    int     id = 0;            // 1..N trong trang — ỔN ĐỊNH giữa các lượt gọi
    QString kind;              // rect | circle | polygon | polyline | line | area
    QVector<QPointF> pts;      // đỉnh (đã nối, đã bỏ đỉnh thẳng hàng)
    QRectF  box;
    bool    closed = false;
    int     sides = 0;         // số cạnh của hình khép kín (0 nếu không khép kín)
    QPointF center;            // chỉ cho circle
    double  radius = 0;
    QString layer, dash;
    QColor  stroke, fill;
    double  width = 1.0;
    bool    filled = false;
    bool    curve = false;     // có phần cong (đã rút thành đoạn)
    int     group = -1;        // nhóm theo vùng
    int     parent = -1;       // hình bao trực tiếp (chỉ số 0-based, -1 = không)
    QVector<int> children;     // các hình nằm trọn trong hình này
    QVector<int> text;         // các dòng chữ nằm trong hình này
    int     segCount = 0;      // số đoạn gốc đã gộp vào hình này
};

struct Result {
    QVector<Shape> shapes;
    QVector<int>   textShape;     // mỗi dòng chữ → hình nhỏ nhất chứa nó (-1)
    QVector<QVector<int>> nearText;  // mỗi hình → dòng chữ GẦN (≤ 12 pt) nhưng ở ngoài
    int segmentsIn = 0;
    int segmentsAfterDedupe = 0;
    int segmentsDropped = 0;
    // ── KIỂM ĐỘ ĐÚNG (không đưa ra cho AI; chỉ dùng để chứng minh) ──────────
    // Tổng độ dài các đoạn SAU khi bỏ trùng phải bằng tổng độ dài các polyline
    // SAU khi nối: nối không được làm mất hay nhân đôi một đoạn nào.
    double lenIn = 0;        // tổng độ dài đoạn duy nhất (trước khi nối)
    double lenOut = 0;       // tổng độ dài polyline (sau khi nối + bỏ đỉnh)
    int segmentsOut = 0;     // số đoạn của các polyline sau khi nối
    int ms = 0;
};

// `textBoxes` = hộp bao từng dòng chữ (toạ độ trang, pt). Thứ tự phải khớp với
// danh sách dòng của trang để nơi gọi ánh xạ ngược lại.
Result build(const pdfstruct::RawDoc::PageGfx& gfx,
             const QVector<QRectF>& textBoxes,
             const QRectF& pageBox);

// Điểm có nằm trong đa giác không (ray casting). Dùng cho objects_at + quan hệ chứa.
bool pointInPolygon(const QVector<QPointF>& poly, const QPointF& p);

} // namespace geoms
