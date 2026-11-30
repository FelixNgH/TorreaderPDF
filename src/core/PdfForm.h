#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 (2.5.0) — Forms: liệt kê field + điền + lưu
// ══════════════════════════════════════════════════════════════════════════════
// Dùng môi trường form-fill của PDFium (FPDFDOC_InitFormFillEnvironment) để đọc
// tên/loại/giá trị của widget. Ghi giá trị thì làm bằng qpdf trên CHÍNH từ điển
// trường (/V), vì form thật thường tách widget (/Parent) khỏi trường — đặt /V
// lên widget là mất hút.
#include <QImage>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QRectF>
#include <QVector>

namespace pdfform {

struct Field {
    QString name;
    QString value;
    QString tooltip;      // /TU
    int     page = 0;
    int     type = 0;     // FPDF_FORMFIELD_* (6 = text, 2 = checkbox, …)
    QRectF  rectPt;       // hộp widget, toạ độ trang (point, gốc dưới-trái)
    QStringList options;  // combo/list box
    bool    readOnly = false;
    bool    multiline = false;
};

QString typeName(int type);

QVector<Field> listFields(const QString& path, QString* err);

struct FillResult {
    int filled = 0;
    int skipped = 0;
    QStringList notes;
    bool ok() const { return filled > 0; }
};

// `values`: tên field → giá trị mới. Chỉ những field có trong map mới bị đổi.
bool fill(const QString& src, const QMap<QString, QString>& values, const QString& out,
          FillResult* res, QString* err);

// Đọc lại giá trị của một field trong tệp (để chứng minh đã lưu đúng).
QString fieldValue(const QString& path, const QString& name, QString* err);

// Kết xuất trang CÓ vẽ widget của form (FPDF_FFLDraw). FPDF_RenderPageBitmap
// thường không vẽ widget nên ảnh chụp sẽ trắng nếu thiếu hàm này.
QImage renderPageWithFields(const QString& path, int pageIndex, int dpi, QString* err);

}  // namespace pdfform
