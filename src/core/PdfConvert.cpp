// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 — Convert TO PDF: ảnh / text / markdown → PDF
// ══════════════════════════════════════════════════════════════════════════════
#ifdef _WIN32
#  define NOMINMAX
#  define WIN32_LEAN_AND_MEAN
#endif
#include "PdfConvert.h"

#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QPageSize>
#include <QPdfWriter>
#include <QTextDocument>
#include <QTextStream>
#include <QDir>
#include <QFile>
#include <QSvgRenderer>
#include <QRegularExpression>

#include <webp/decode.h>
#include <tiffio.h>

#include <algorithm>
#include <cmath>

namespace pdfconv {

// ── tiện ích ────────────────────────────────────────────────────────────────

QString safeFileName(const QString& raw) {
    QString s = raw;
    s.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")),
              QStringLiteral("_"));
    s = s.trimmed();
    while (s.endsWith(QLatin1Char('.'))) s.chop(1);
    if (s.isEmpty()) s = QStringLiteral("output");
    return s;
}

static const double kMmToPt = 72.0 / 25.4;

// Khổ giấy tính bằng point (đã áp hướng).
static QSizeF sheetPoints(Sheet s, bool landscape) {
    double w = 595.0, h = 842.0;   // A4
    switch (s) {
    case Sheet::A3:     w = 842.0;  h = 1191.0; break;
    case Sheet::A5:     w = 420.0;  h = 595.0;  break;
    case Sheet::Letter: w = 612.0;  h = 792.0;  break;
    case Sheet::Legal:  w = 612.0;  h = 1008.0; break;
    case Sheet::A4:
    case Sheet::FitImage:
    default:            w = 595.0;  h = 842.0;  break;
    }
    if (landscape && w < h) std::swap(w, h);
    return QSizeF(w, h);
}

// ── đọc ảnh: WebP / TIFF / SVG / phần còn lại do Qt lo ──────────────────────

static bool loadWebp(const QString& path, QImage* out, QString* err) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
        return false;
    }
    const QByteArray data = f.readAll();
    int w = 0, h = 0;
    if (!WebPGetInfo(reinterpret_cast<const uint8_t*>(data.constData()), size_t(data.size()), &w, &h)
        || w <= 0 || h <= 0) {
        if (err) *err = QStringLiteral("%1 is not a readable WebP").arg(QFileInfo(path).fileName());
        return false;
    }
    QImage img(w, h, QImage::Format_RGBA8888);
    // WebPDecodeRGBA tự cấp bộ đệm; phải copy sang QImage rồi WebPFree.
    int dw = w, dh = h;
    uint8_t* rgba = WebPDecodeRGBA(reinterpret_cast<const uint8_t*>(data.constData()),
                                   size_t(data.size()), &dw, &dh);
    if (!rgba) {
        if (err) *err = QStringLiteral("WebP decode failed: %1").arg(QFileInfo(path).fileName());
        return false;
    }
    img = QImage(dw, dh, QImage::Format_RGBA8888);
    for (int y = 0; y < dh; ++y)
        memcpy(img.scanLine(y), rgba + size_t(y) * size_t(dw) * 4, size_t(dw) * 4);
    WebPFree(rgba);
    *out = img.convertToFormat(QImage::Format_ARGB32);
    return true;
}

// Đọc TIFF (mọi khung). Trả về danh sách khung; rỗng = lỗi.
static QVector<QImage> loadTiffFrames(const QString& path, QString* err) {
    QVector<QImage> frames;
    const QByteArray native = QFile::encodeName(path);
    TIFF* tif = TIFFOpen(native.constData(), "r");
    if (!tif) {
        if (err) *err = QStringLiteral("cannot open TIFF: %1").arg(QFileInfo(path).fileName());
        return frames;
    }
    do {
        uint32_t w = 0, h = 0;
        TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
        TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
        if (w == 0 || h == 0) continue;
        QImage img(int(w), int(h), QImage::Format_ARGB32);
        if (!img.isNull()) {
            // TIFFReadRGBAImage trả RGBA theo thứ tự hàng từ DƯỚI lên.
            if (TIFFReadRGBAImageOriented(tif, w, h,
                                          reinterpret_cast<uint32_t*>(img.bits()),
                                          ORIENTATION_TOPLEFT, 0)) {
                frames.append(img);
            } else if (TIFFReadRGBAImage(tif, w, h,
                                         reinterpret_cast<uint32_t*>(img.bits()), 0)) {
                // Lật dọc cho đúng chiều.
                QImage flipped(int(w), int(h), QImage::Format_ARGB32);
                for (uint32_t y = 0; y < h; ++y) {
                    memcpy(flipped.scanLine(int(y)), img.scanLine(int(h - 1 - y)), size_t(w) * 4);
                }
                frames.append(flipped);
            }
        }
    } while (TIFFReadDirectory(tif));
    TIFFClose(tif);
    if (frames.isEmpty() && err)
        *err = QStringLiteral("TIFF has no readable frame: %1").arg(QFileInfo(path).fileName());
    return frames;
}

static bool loadSvg(const QString& path, QImage* out, QString* err) {
    QSvgRenderer r(path);
    if (!r.isValid()) {
        if (err) *err = QStringLiteral("cannot read SVG: %1").arg(QFileInfo(path).fileName());
        return false;
    }
    QSizeF sz = r.defaultSize();
    if (sz.isEmpty()) sz = QSizeF(595, 842);
    // Vẽ ở ~150 dpi để nét chữ không bị rỗ.
    const double scale = 150.0 / 72.0;
    const int w = std::max(1, int(std::lround(sz.width() * scale)));
    const int h = std::max(1, int(std::lround(sz.height() * scale)));
    QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::white);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    r.render(&p, QRectF(0, 0, w, h));
    p.end();
    *out = img.convertToFormat(QImage::Format_ARGB32);
    return true;
}

bool isImageFile(const QString& path) {
    static const QStringList ok{QStringLiteral("png"), QStringLiteral("jpg"),
                                QStringLiteral("jpeg"), QStringLiteral("bmp"),
                                QStringLiteral("gif"), QStringLiteral("webp"),
                                QStringLiteral("tif"), QStringLiteral("tiff"),
                                QStringLiteral("svg")};
    return ok.contains(QFileInfo(path).suffix().toLower());
}

QStringList imageNameFilters() {
    return {QStringLiteral("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp *.tif *.tiff *.svg)"),
            QStringLiteral("All files (*)")};
}

bool loadImage(const QString& path, QImage* out, QString* err) {
    if (!out) return false;
    const QString suf = QFileInfo(path).suffix().toLower();
    if (suf == QLatin1String("webp")) return loadWebp(path, out, err);
    if (suf == QLatin1String("tif") || suf == QLatin1String("tiff")) {
        const QVector<QImage> f = loadTiffFrames(path, err);
        if (f.isEmpty()) return false;
        *out = f.first();
        return true;
    }
    if (suf == QLatin1String("svg")) return loadSvg(path, out, err);

    QImage img;
    if (!img.load(path)) {
        if (err) *err = QStringLiteral("cannot read image: %1").arg(QFileInfo(path).fileName());
        return false;
    }
    *out = img.convertToFormat(QImage::Format_ARGB32);
    return true;
}

// ── ghi PDF ─────────────────────────────────────────────────────────────────

namespace {

// Bọc QPdfWriter: mọi hình học tính bằng POINT, độ phân giải 300 dpi để ảnh
// không bị hạ mẫu khi nhúng.
struct PdfSink {
    QPdfWriter w;
    QPainter   p;
    double     ptW = 595.0, ptH = 842.0;
    explicit PdfSink(const QString& out, const QSizeF& sheet, const QString& title)
        : w(out) {
        w.setResolution(300);
        w.setPageSize(QPageSize(sheet, QPageSize::Point, QString(), QPageSize::ExactMatch));
        w.setTitle(title);
        w.setCreator(QStringLiteral("TorReader PDF 2.5.0"));
        ptW = sheet.width();
        ptH = sheet.height();
    }
    bool begin() {
        if (!p.begin(&w)) return false;
        p.scale(w.resolution() / 72.0, w.resolution() / 72.0);   // 1 đơn vị = 1 point
        return true;
    }
};

}  // namespace

bool imagesToPdf(const QStringList& files, const ToPdfOptions& opt, const QString& out,
                 QString* err, int* pagesOut) {
    if (files.isEmpty()) {
        if (err) *err = QStringLiteral("no input images");
        return false;
    }
    // Nạp trước để biết khổ khi sheet = FitImage.
    struct Item { QImage img; QString name; };
    QVector<Item> items;
    for (const QString& f : files) {
        const QString suf = QFileInfo(f).suffix().toLower();
        if (suf == QLatin1String("tif") || suf == QLatin1String("tiff")) {
            QString e;
            const QVector<QImage> fr = loadTiffFrames(f, &e);
            if (fr.isEmpty()) {
                if (err) *err = e.isEmpty() ? QStringLiteral("cannot read %1").arg(f) : e;
                return false;
            }
            for (const QImage& im : fr) items.append({im, QFileInfo(f).fileName()});
            continue;
        }
        QImage im;
        QString e;
        if (!loadImage(f, &im, &e)) {
            if (err) *err = e.isEmpty() ? QStringLiteral("cannot read %1").arg(f) : e;
            return false;
        }
        items.append({im, QFileInfo(f).fileName()});
    }
    if (items.isEmpty()) {
        if (err) *err = QStringLiteral("no readable image");
        return false;
    }

    QSizeF sheet = sheetPoints(opt.sheet, opt.landscape);
    if (opt.sheet == Sheet::FitImage) {
        // Trang đúng cỡ ảnh đầu tiên (cộng lề), ảnh khác thu cho vừa.
        const QImage& a = items.first().img;
        sheet = QSizeF(a.width() * 72.0 / 150.0 + 2 * opt.marginMm * kMmToPt,
                       a.height() * 72.0 / 150.0 + 2 * opt.marginMm * kMmToPt);
        sheet = QSizeF(std::max(72.0, sheet.width()), std::max(72.0, sheet.height()));
    }

    const QString title = items.size() == 1 ? items.first().name
                                            : QStringLiteral("%1 images").arg(items.size());
    PdfSink sink(out, sheet, title);
    if (!sink.begin()) {
        if (err) *err = QStringLiteral("cannot start the PDF writer");
        return false;
    }
    const double m = opt.marginMm * kMmToPt;
    const QRectF area(m, m, sink.ptW - 2 * m, sink.ptH - 2 * m);

    int page = 0;
    for (const Item& it : items) {
        if (page > 0 && !sink.w.newPage()) {
            if (err) *err = QStringLiteral("cannot add page %1").arg(page + 1);
            sink.p.end();
            return false;
        }
        ++page;
        QImage img = it.img;
        if (opt.grayscale) img = img.convertToFormat(QImage::Format_Grayscale8);
        // Ảnh trong suốt: đặt trên nền trắng để không ra nền đen.
        if (img.hasAlphaChannel()) {
            QImage flat(img.size(), QImage::Format_ARGB32);
            flat.fill(Qt::white);
            QPainter fp(&flat);
            fp.drawImage(0, 0, img);
            fp.end();
            img = flat;
        }
        QRectF dst = area;
        if (opt.fitPage) {
            const double s = std::min(area.width() / std::max(1, img.width()),
                                      area.height() / std::max(1, img.height()));
            const double w = img.width() * s, h = img.height() * s;
            dst = QRectF(area.x() + (area.width() - w) / 2,
                         area.y() + (area.height() - h) / 2, w, h);
        } else {
            // Giữ đúng số pixel của ảnh ở 150 dpi.
            const double w = img.width() * 72.0 / 150.0, h = img.height() * 72.0 / 150.0;
            dst = QRectF(area.x(), area.y(), w, h);
        }
        sink.p.drawImage(dst, img);
    }
    sink.p.end();
    if (pagesOut) *pagesOut = page;
    return true;
}

// ── văn bản ─────────────────────────────────────────────────────────────────

static bool renderDocument(QTextDocument& doc, const ToPdfOptions& opt, const QString& out,
                           const QString& title, QString* err) {
    QPdfWriter w(out);
    w.setResolution(300);
    w.setPageSize(QPageSize(sheetPoints(opt.sheet == Sheet::FitImage ? Sheet::A4 : opt.sheet,
                                        opt.landscape),
                            QPageSize::Point, QString(), QPageSize::ExactMatch));
    w.setTitle(title);
    w.setCreator(QStringLiteral("TorReader PDF 2.5.0"));
    // Lề: QTextDocument dàn theo khổ của thiết bị; đặt lề bằng page margins.
    const double m = opt.marginMm;
    w.setPageMargins(QMarginsF(m, m, m, m), QPageLayout::Millimeter);

    doc.setDocumentMargin(0);
    doc.print(&w);
    if (err) err->clear();
    return true;
}

// Phải đặt font mặc định TRƯỚC khi nạp nội dung: Qt tính cỡ tương đối của khối
// mã / tiêu đề theo font mặc định LÚC NẠP. Đặt sau thì khối mã co lại còn vài pt.
static void styleDocument(QTextDocument& doc, const ToPdfOptions& opt) {
    QFont f(opt.fontFamily);
    f.setPointSize(opt.fontSizePt);
    doc.setDefaultFont(f);
    doc.setDocumentMargin(0);
}

bool textToPdf(const QString& text, const QString& title, const ToPdfOptions& opt,
               const QString& out, QString* err) {
    QTextDocument doc;
    styleDocument(doc, opt);
    doc.setPlainText(text);
    return renderDocument(doc, opt, out, title, err);
}

bool markdownToPdf(const QString& markdown, const QString& title, const ToPdfOptions& opt,
                   const QString& out, QString* err) {
    QTextDocument doc;
    styleDocument(doc, opt);
    // Chỉ đặt CỠ cho các khối tiêu đề; KHÔNG đặt font-size cho code/pre —
    // Qt đã tự thu nhỏ khối mã, đặt thêm lần nữa thì chữ co còn ~2pt và đè lên
    // dòng phía trên (đã gặp và sửa).
    doc.setDefaultStyleSheet(QStringLiteral(
        "h1 { font-size: 20pt; margin: 10pt 0 6pt 0; }"
        "h2 { font-size: 16pt; margin: 9pt 0 5pt 0; }"
        "h3 { font-size: 13pt; margin: 8pt 0 4pt 0; }"
        "p  { margin: 4pt 0; }"
        "li { margin: 2pt 0; }"
        "table { border-collapse: collapse; }"
        "th, td { border: 1px solid #999; padding: 3pt; }"));
    doc.setMarkdown(markdown, QTextDocument::MarkdownDialectGitHub);
    return renderDocument(doc, opt, out, title, err);
}

bool fileToPdf(const QString& src, const ToPdfOptions& opt, const QString& out, QString* err) {
    const QString suf = QFileInfo(src).suffix().toLower();
    if (suf == QLatin1String("md") || suf == QLatin1String("markdown")) {
        QFile f(src);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            if (err) *err = QStringLiteral("cannot open %1").arg(src);
            return false;
        }
        QTextStream ts(&f);
        ts.setEncoding(QStringConverter::Utf8);
        return markdownToPdf(ts.readAll(), QFileInfo(src).completeBaseName(), opt, out, err);
    }
    if (suf == QLatin1String("txt") || suf == QLatin1String("text")
        || suf == QLatin1String("log") || suf == QLatin1String("csv")) {
        QFile f(src);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            if (err) *err = QStringLiteral("cannot open %1").arg(src);
            return false;
        }
        QTextStream ts(&f);
        ts.setEncoding(QStringConverter::Utf8);
        return textToPdf(ts.readAll(), QFileInfo(src).completeBaseName(), opt, out, err);
    }
    if (isImageFile(src)) return imagesToPdf({src}, opt, out, err);
    if (err) *err = QStringLiteral("unsupported input type: .%1").arg(suf);
    return false;
}

QString fmtExt(ImageFmt f) {
    switch (f) {
    case ImageFmt::Jpg:  return QStringLiteral("jpg");
    case ImageFmt::Webp: return QStringLiteral("webp");
    case ImageFmt::Tiff: return QStringLiteral("tiff");
    case ImageFmt::Bmp:  return QStringLiteral("bmp");
    case ImageFmt::Png:
    default:             return QStringLiteral("png");
    }
}

}  // namespace pdfconv
