#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 (2.5.0) — NHÓM "COMPARE & INSPECT" phần 1: SO SÁNH 2 TÀI LIỆU PDF.
//
//   · So CHỮ: lấy lớp chữ của PDFium, ghép thành dòng có toạ độ, rồi phân loại
//     THÊM / XOÁ / SỬA cho từng trang.
//   · So HÌNH: kết xuất hai trang bằng PDFium ở CÙNG DPI, trừ điểm ảnh, gom
//     khối khác nhau thành vùng, khoanh bằng "mây" đỏ/xanh.
//   · Khớp trang theo SỐ TỜ / TÊN TỜ (title block), không chỉ theo thứ tự —
//     bộ bản vẽ nhiều tờ bị chèn/xoá/đảo trang vẫn so đúng.
//
// Mọi lời gọi PDFium đều giữ s_pdfiumMutex (xem PdfiumLock.h).
// ══════════════════════════════════════════════════════════════════════════════

#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QVector>

class QPainter;

namespace pdfcmp {

// Một dòng chữ trên trang. `box` theo hệ NHÌN: gốc trên-trái, đơn vị point.
struct TextLine {
    QString text;
    QRectF  box;
    bool    vertical = false; // baseline direction in the displayed page
};

struct Change {
    enum Kind { Added = 1, Removed = 2, Changed = 3 };
    Kind    kind = Changed;
    QString a;          // chữ bên A (rỗng nếu Added)
    QString b;          // chữ bên B (rỗng nếu Removed)
    QRectF  where;      // chuẩn hoá 0..1 trong trang (A nếu có, ngược lại B)
};

struct DiffRegion {
    QRectF       rect;
    Change::Kind kind = Change::Changed;
    int          addedPixels = 0;
    int          removedPixels = 0;
};

struct PageDiff {
    int     a = -1;     // chỉ số trang bên A (-1 = không có)
    int     b = -1;
    QString sheet;      // mã tờ dùng để khớp, ví dụ "A-101"
    int     added = 0, removed = 0, changed = 0;
    QVector<Change>     changes;
    QVector<QRectF>     regions;      // vùng khác nhau (chuẩn hoá 0..1)
    QVector<DiffRegion> diffRegions;  // vùng phân loại Added / Removed / Changed
    QSizeF  sizeA, sizeB;
    bool    sizeMismatch = false;
    bool    noTextLayer  = false;

    bool identical() const {
        return a >= 0 && b >= 0 && added == 0 && removed == 0 && changed == 0 &&
               regions.isEmpty() && diffRegions.isEmpty() && !sizeMismatch;
    }
};

struct Options {
    int    dpi              = 100;     // DPI kết xuất để so hình
    int    pixelThreshold   = 28;      // lệch sáng tối tối thiểu (0..255)
    double blockInk         = 0.006;   // tỉ lệ điểm ảnh khác trong một ô 8×8
    int    shiftTolerancePx = 4;       // bù lệch 1–2 px cùng sai khác anti-aliasing khi raster
    int    mergeGapPx       = 28;      // khoảng gộp ở 100 dpi (px), tự tỉ lệ theo DPI kết xuất
    int    minRegionPixels  = 12;      // lọc nhiễu vùng quá nhỏ
    bool   bySheet          = true;    // khớp trang theo số tờ
    bool   compareText      = true;
    bool   compareImages    = true;
    int    maxPages         = 0;       // 0 = so tat ca trang; >0 = chi so N trang dau (do nhanh tep lon)
};

struct DateInfo {
    QDateTime timestamp;
    QString   source;
    bool valid() const { return timestamp.isValid(); }
};

struct Result {
    bool ok = false;
    QString message;
    QByteArray sourceHashA, sourceHashB; // SHA-256 of the source contents used by this comparison
    int pagesA = 0, pagesB = 0;
    QList<PageDiff> pages;           // theo thứ tự bên A, rồi các trang chỉ có ở B
    QStringList onlyA, onlyB;        // mã tờ chỉ có một bên
    int totalAdded = 0, totalRemoved = 0, totalChanged = 0, totalRegions = 0;
    int changedPages = 0;
    bool matchedBySheet = false;
    qint64 elapsedMs = 0;
};

// So sánh hai tệp. Chạy được trên luồng nền (tự khoá PDFium từng lời gọi).
Result compare(const QString& pathA, const QString& pathB, const Options& opt,
               const QByteArray& pwdA = QByteArray(), const QByteArray& pwdB = QByteArray());

// Màu hiển thị cho từng loại thay đổi (Added / Removed / Changed).
QColor kindColor(Change::Kind kind);

// Trộn chồng lớp Overlay: nét riêng A đỏ, nét riêng B xanh dương, nét trùng xám đen.
QImage composeOverlay(const QImage& imgA, const QImage& imgB, double opacityB = 1.0);

// Phát hiện ngày phiên bản từ tên tệp, khung tên (ngày hợp lệ mới nhất), rồi thời gian sửa tệp.
DateInfo detectDocumentDate(const QString& path, const QByteArray& pwd = QByteArray());

// True nếu A mới hơn B theo thứ tự thời gian ⇒ nên đảo về A (cũ) -> B (mới).
bool shouldSwapToChronological(const QString& pathA, const QString& pathB,
                               const QByteArray& pwdA = QByteArray(),
                               const QByteArray& pwdB = QByteArray(),
                               QString* reason = nullptr);

// Kết xuất một trang ra QImage (dùng cho hộp thoại và báo cáo).
QImage renderPage(const QString& path, int pageIndex, int dpi,
                   const QByteArray& pwd = QByteArray());

// Render only the visible part at the requested resolution, bounded to a 2048px tile.
QImage renderRegion(const QString& path, int pageIndex, int dpi, const QRectF& normalizedRegion,
                    const QByteArray& pwd = QByteArray());

// Mã tờ của một trang ("" nếu không nhận ra). Dùng lại được cho nơi khác.
QString sheetCodeOf(const QString& path, int pageIndex, const QByteArray& pwd = QByteArray());

// Vẽ đường "mây" bao quanh một vùng (dùng chung cho hộp thoại và báo cáo PDF).
void drawCloud(QPainter& p, const QRectF& r, const QColor& c, double lineW = 1.6);

// Copy all revised pages, preserving vector/text content, and add colored cloud
// annotations with the concrete old/new text. Refuse to overwrite either input
// or export stale results after either source's contents changed.
bool exportReport(const Result& r, const QString& pathA, const QString& pathB,
                  const QString& outPdf, QString* err, bool* sourcesChanged = nullptr);

}  // namespace pdfcmp
