#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-AG6 A3/A4 — Bộ đọc CẤU TRÚC THÔ của tệp PDF (không gọi mạng, không gửi gì đi)
// ══════════════════════════════════════════════════════════════════════════════
// Vì sao cần lớp này: PDFium (bản 151 trong third_party) KHÔNG có API công khai
// cho OCG (optional content group = "lớp" của bản vẽ), cũng không trả XMP thô hay
// /PageLabels. Muốn AI trả lời được "hình này thuộc lớp nào", "lớp nào đang tắt"
// thì phải đọc chính cú pháp PDF: /OCProperties, /Resources /Properties và các
// khối marked-content `/OC /MC0 BDC … EMC` trong content stream.
//
// Phạm vi có ý thức (không phải trình đọc PDF đầy đủ):
//   • Quét object bằng mẫu "N G obj" trên toàn tệp (chịu được xref hỏng, tệp cắt
//     cụt, incremental update — bản ghi SAU thắng), mở rộng thêm object stream
//     (/Type/ObjStm) để không mất object nén.
//   • Giải nén FlateDecode + predictor PNG/TIFF. Bộ lọc khác (LZW, JPEG2000…) trả
//     rỗng — nơi gọi phải chịu được dữ liệu rỗng.
//   • Thông dịch content stream ĐỦ để lấy hình học vector + nét + màu + LỚP:
//     q/Q/cm/w/RG/rg/K/k/G/g/d/J/j/gs, m/l/c/v/y/re/h, S/s/f/F/f*/B/B*/b/b*/n,
//     Do (XObject ảnh + Form), BDC/EMC, BI…ID…EI (ảnh nội tuyến).
//     Chữ (BT…ET, Tj/TJ) chỉ ĐẾM, không dựng hình học — hình học chữ lấy từ
//     PDFium (chính xác hơn, đã xử lý font/phông thiếu).
#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVector>
#include <memory>

namespace pdfstruct {

enum class VType { Null, Bool, Number, String, Name, Array, Dict, Ref, Stream };

struct Value;
using ValuePtr = std::shared_ptr<Value>;

struct Value {
    VType type = VType::Null;
    bool  b = false;
    double num = 0;
    QByteArray bytes;                        // String / Name
    QVector<ValuePtr> arr;                   // Array
    QMap<QByteArray, ValuePtr> dict;         // Dict / Stream (từ điển của stream)
    int refNum = 0, refGen = 0;              // Ref
    QByteArray stream;                       // Stream: dữ liệu ĐÃ giải nén

    bool isNum()   const { return type == VType::Number; }
    bool isName()  const { return type == VType::Name; }
    bool isDict()  const { return type == VType::Dict || type == VType::Stream; }
    double toNum(double def = 0) const { return type == VType::Number ? num : def; }
    QString name() const { return QString::fromLatin1(bytes); }
    ValuePtr get(const char* key) const;
};

// Một đối tượng vector đã vẽ ra (đã áp CTM) — đơn vị: point, gốc dưới-trái trang.
struct VecItem {
    // 0 = chỉ nét, 1 = chỉ tô, 2 = vừa tô vừa nét
    int op = 0;
    QVector<QVector<QPointF>> paths;   // các subpath (điểm đã áp CTM)
    QRectF box;                        // hộp bao gồm cả bề dày nét
    double lineWidth = 1.0;            // đã nhân scale của CTM
    QColor strokeColor = Qt::black;
    QColor fillColor = Qt::transparent;
    QString dash = QStringLiteral("solid");
    QString layer;                     // tên OCG, rỗng = không thuộc lớp nào
    bool   hasCurve = false;
    bool   closed = false;
};

// Một lần vẽ ảnh (XObject /Subtype/Image hoặc ảnh nội tuyến BI…EI).
struct ImgItem {
    QRectF  box;
    QString layer;
    QString name;        // /Im1 … hoặc "<inline>"
    int     pxW = 0, pxH = 0;
};

// Một lần hiện chữ (BT…ET) — chỉ để ĐẾM và gán lớp, không dựng hình học.
struct TextShow {
    QRectF  box;         // hộp bao ước lượng từ Tm/Td + cỡ chữ
    QString layer;
};

// TR-AG7 muc 3 — MỘT LẦN HIỆN CHỮ kèm MÃ NGUYÊN VĂN.
// Vì sao cần: PDFium bỏ hẳn những ký tự nó không ánh xạ được (phông không có
// /ToUnicode) ⇒ cả một dòng biến mất khỏi lớp chữ, không chỉ ra chữ rác. Muốn
// đọc lại thì phải có chính các BYTE trong content stream rồi tự giải mã bằng
// bảng mã của phông nhúng (FontMap).
struct TextRun {
    QRectF     box;          // hộp bao ước lượng (point, gốc dưới-trái)
    QByteArray bytes;        // mã chữ nguyên văn của Tj/TJ
    QString    fontRes;      // tên tài nguyên phông: "F1", "F2"…
    double     fontSize = 0;
    double     angleDeg = 0; // góc xoay của chữ (0 = nằm ngang, 90 = dọc)
    QString    layer;
};

struct LayerInfo {
    QString name;
    int     objNum = 0;
    bool    visible = true;
    int     markedOps = 0;   // số toán tử vẽ nằm trong lớp này (toàn tài liệu)
};

// ── TR-AG7 muc 3 — BẢNG MÃ PHÔNG (CMap dự phòng) ────────────────────────────
// Phông nhúng kiểu TrueType/OpenType có bảng `cmap` (glyph id → unicode). Khi
// tệp PDF KHÔNG kèm /ToUnicode, PDFium không đọc được chữ ⇒ ta đọc bảng cmap của
// CHÍNH phông đó rồi tra ngược: với phông Type0 / Identity-H thì CID chính là
// glyph id (khi /CIDToGIDMap = /Identity), nên mã 2 byte trong content stream
// tra thẳng ra chữ.
class FontMap {
public:
    bool    usable() const { return m_usable; }
    bool    twoByte() const { return m_twoByte; }
    QString how() const { return m_how; }       // "cmap" | "differences" | ""
    QString fontName() const { return m_name; }
    int     size() const { return m_gid2u.size(); }
    // Giải một chuỗi byte của content stream thành chữ (rỗng nếu không giải được).
    QString decode(const QByteArray& bytes) const;

    static std::shared_ptr<FontMap> build(const class RawDoc& doc, const ValuePtr& fontDict);
private:
    bool m_usable = false;
    bool m_twoByte = true;
    bool m_hasToUnicode = false;    // phông có /ToUnicode (có thể HỎNG — xem build)
    QString m_name, m_how;
    QHash<int, QString> m_gid2u;    // glyph id (hoặc mã byte) → chữ
};

class RawDoc {
public:
    RawDoc();
    ~RawDoc();
    bool load(const QString& path, QString* err = nullptr);
    bool ok() const { return m_ok; }
    const QString& path() const { return m_path; }
    qint64 fileSize() const { return qint64(m_data.size()); }
    int pdfMajor() const { return m_verMajor; }
    int pdfMinor() const { return m_verMinor; }

    ValuePtr resolve(const ValuePtr& v) const;
    ValuePtr obj(int num) const;
    ValuePtr catalog() const;
    ValuePtr info() const;

    int      pageCount() const;
    ValuePtr pageDict(int idx) const;
    ValuePtr pageResources(int idx) const;      // có thừa kế từ /Pages
    QByteArray pageContents(int idx) const;     // các stream nội dung đã nối + giải nén
    // TR-AG7 muc 2 — cỡ NÉN của content stream (chỉ đọc /Length, KHÔNG giải nén).
    // Dùng làm "trang này nặng hay nhẹ" với giá gần 0; quickStats() thì phải giải
    // nén cả trang (đo trên bộ 75 trang: ~0,24 s/trang ⇒ 18 s cho cả tài liệu).
    qint64   rawContentBytes(int idx) const;
    QRectF   mediaBox(int idx) const;
    QRectF   cropBox(int idx) const;
    int      rotate(int idx) const;

    // /OCProperties → danh sách lớp (đã tính cả /D /OFF, /BaseState)
    QVector<LayerInfo> layers() const;
    // /PageLabels → nhãn trang (rỗng nếu không có)
    QStringList pageLabels() const;
    // XMP thô (catalog /Metadata), rỗng nếu không có
    QByteArray xmp() const;

    // Thông dịch trang: vector + ảnh + số lần hiện chữ, kèm LỚP cho từng đối tượng.
    struct PageGfx {
        QVector<VecItem> vecs;
        QVector<ImgItem> images;
        QVector<TextShow> texts;
        QVector<TextRun>  textRuns;      // TR-AG7: chữ kèm mã nguyên văn
        QMap<QString, int> layerOps;      // tên lớp → số đối tượng vector đã vẽ
        QMap<QString, int> layerTexts;    // tên lớp → số lần hiện chữ
        int  textShows = 0;
        int  pathPaints = 0;
        int  imageDraws = 0;
        int  markedSections = 0;
        int  contentBytes = 0;
        bool truncated = false;      // vượt trần toán tử ⇒ dừng (trang quá nặng)
        QString error;
    };
    // `clip` (tuỳ chọn): chỉ GIỮ đối tượng giao với vùng này — dùng để đọc được
    // khung tên trên trang có content stream khổng lồ (nếu không sẽ chạm trần ops
    // và mất phần cuối trang, đúng chỗ khung tên được vẽ).
    // `textOnly` (TR-AG7 muc 1): KHÔNG dựng đối tượng nét (VecItem) — chỉ chạy
    // toán tử và gom TextRun. Trang bản vẽ Revit có 90k nét khép kín/trang; dựng
    // đủ nét là phần đắt nhất của cả trang, mà get_text chỉ cần CHỮ. Đo trên trang
    // 5 tệp A: dựng đủ > 20 s, chỉ chữ ~1 s.
    PageGfx interpretPage(int idx, const QRectF& clip = QRectF(), bool textOnly = false) const;

    // TR-AG7 muc 3 — bảng mã phông cho một tài nguyên phông của trang ("F1"…).
    // Trả nullptr nếu phông có /ToUnicode (PDFium đã lo) hoặc không đọc được cmap.
    std::shared_ptr<FontMap> fontMap(int pageIdx, const QString& resName) const;

    // Thống kê thô (rẻ) — dùng cho bản đồ tài liệu khi không muốn dựng cả trang.
    struct QuickStats {
        int textShows = 0;
        int pathPaints = 0;
        int imageDraws = 0;
        int contentBytes = 0;
        bool ok = false;
    };
    QuickStats quickStats(int idx) const;

private:
    bool scanObjects(QString* err);
    bool expandObjectStreams();
    ValuePtr parseValueAt(int* pos) const;
    ValuePtr parseObjectAt(int pos, int* endPos) const;
    QByteArray decodeStream(const ValuePtr& streamDict, const QByteArray& raw) const;
    void collectPages(const ValuePtr& node, QVector<ValuePtr>* out, int depth) const;
    void inheritResources(const ValuePtr& node, ValuePtr* res, ValuePtr* mediaBox,
                          ValuePtr* cropBox, ValuePtr* rotate, int depth) const;

    QByteArray m_data;
    QString    m_path;
    bool       m_ok = false;
    int        m_verMajor = 1, m_verMinor = 4;
    mutable QHash<int, int> m_objOffsets;    // num → offset của "obj"
    mutable QHash<int, ValuePtr> m_cache;
    mutable QHash<int, QByteArray> m_decoded; // cache stream đã giải nén theo num
    mutable QVector<ValuePtr> m_pages;
    mutable bool m_pagesBuilt = false;
    mutable QHash<QString, std::shared_ptr<FontMap>> m_fontMaps;   // "trang|F1" → bảng mã
    mutable QMutex m_fontMu;
};

} // namespace pdfstruct
