// ══════════════════════════════════════════════════════════════════════════════
// TR-T3 — PdfT3.cpp
//   qpdf 12.3.2 (Apache-2.0) · PDFium (BSD-3-Clause) · Leptonica 1.87.0
//   (BSD-2-Clause) · Tesseract 5.5.2 (Apache-2.0) · OpenSSL 3.6.2 (Apache-2.0)
// ══════════════════════════════════════════════════════════════════════════════
#ifdef _WIN32
#  define NOMINMAX
#  define WIN32_LEAN_AND_MEAN
#endif

#include "PdfT3.h"
#include "PdfiumLock.h"

#include "OcrEngine.h"
#include "PdfCompare.h"      // pdfcmp::renderPage (đường render đã kiểm)
#include "PdfDocument.h"     // PdfDocument::libAddRef cho probe/hộp thoại độc lập
#include "PdfSigner.h"
#include "PdfiumLock.h"

#include <QBuffer>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QPainter>
#include <QPen>
#include <QRadialGradient>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringConverter>
#include <QTextStream>
#include <QTransform>
#include <QtMath>

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFOutlineDocumentHelper.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdf_text.h>
#include <fpdfview.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#ifdef FELIXPDF_ENABLE_OCR
#include <leptonica/allheaders.h>
#endif

namespace trt3 {
namespace {

QString u8(const std::string& s) { return QString::fromUtf8(s.c_str()); }
QByteArray num(double v) { return QByteArray::number(v, 'f', 3); }

struct PageBox {
    double w = 612, h = 792;
    double x0 = 0, y0 = 0;
    double cw = 612, ch = 792;     // CropBox
    int    rot = 0;
};

int effRotate(QPDFObjectHandle page) {
    for (int d = 0; d < 64 && page.isDictionary(); ++d) {
        QPDFObjectHandle r = page.getKey("/Rotate");
        if (r.isInteger()) return int((((r.getIntValue() % 360) + 360) % 360) / 90);
        page = page.getKey("/Parent");
    }
    return 0;
}

QPDFObjectHandle inheritedKey(QPDFObjectHandle page, const char* key) {
    for (int d = 0; d < 64 && page.isDictionary(); ++d) {
        QPDFObjectHandle v = page.getKey(key);
        if (v.isInitialized() && !v.isNull()) return v;
        page = page.getKey("/Parent");
    }
    return QPDFObjectHandle::newNull();
}

bool openPdf(QPDF& pdf, const QString& path, const QByteArray& pwd, QString* err) {
    try {
        const QByteArray p = path.toUtf8();
        if (pwd.isEmpty()) pdf.processFile(p.constData());
        else               pdf.processFile(p.constData(), pwd.constData());
        return true;
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

bool writePdf(QPDF& pdf, const QString& out, QString* err) {
    try {
        QPDFWriter w(pdf, out.toUtf8().constData());
        w.setObjectStreamMode(qpdf_o_preserve);
        w.setStreamDataMode(qpdf_s_preserve);
        w.write();
        return true;
    } catch (const std::exception& e) {
        QFile::remove(out);
        if (err) *err = u8(e.what());
        return false;
    }
}

QString uniqueOut(const QString& dir, const QString& stem, const QString& suffix,
                  const QString& ext = QStringLiteral("pdf")) {
    const QString clean = stem.isEmpty() ? QStringLiteral("document") : stem;
    QString p = QDir(dir).filePath(QStringLiteral("%1 (%2).%3").arg(clean, suffix, ext));
    int n = 2;
    while (QFile::exists(p))
        p = QDir(dir).filePath(QStringLiteral("%1 (%2 %3).%4").arg(clean, suffix).arg(n++).arg(ext));
    return p;
}

bool readPages(const QString& path, const QByteArray& pwd, QVector<PageBox>* out, QString* err) {
    QPDF pdf;
    if (!openPdf(pdf, path, pwd, err)) return false;
    try {
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        out->clear();
        for (auto& ph : pages) {
            QPDFObjectHandle oh = ph.getObjectHandle();
            PageBox b;
            QPDFObjectHandle mb = inheritedKey(oh, "/MediaBox");
            if (mb.isArray() && mb.getArrayNItems() == 4) {
                const double x0 = mb.getArrayItem(0).getNumericValue();
                const double y0 = mb.getArrayItem(1).getNumericValue();
                const double x1 = mb.getArrayItem(2).getNumericValue();
                const double y1 = mb.getArrayItem(3).getNumericValue();
                b.x0 = std::min(x0, x1); b.y0 = std::min(y0, y1);
                b.w = std::fabs(x1 - x0); b.h = std::fabs(y1 - y0);
            }
            b.cw = b.w; b.ch = b.h;
            QPDFObjectHandle cb = inheritedKey(oh, "/CropBox");
            if (cb.isArray() && cb.getArrayNItems() == 4) {
                b.cw = std::fabs(cb.getArrayItem(2).getNumericValue() - cb.getArrayItem(0).getNumericValue());
                b.ch = std::fabs(cb.getArrayItem(3).getNumericValue() - cb.getArrayItem(1).getNumericValue());
            }
            b.rot = effRotate(oh);
            out->append(b);
        }
        return true;
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

double visW(const PageBox& b) { return (b.rot & 1) ? b.h : b.w; }
double visH(const PageBox& b) { return (b.rot & 1) ? b.w : b.h; }

// Điểm theo mắt nhìn → toạ độ trang + 2 véc-tơ cơ sở.
void visToPage(int rot, double w, double h, double vx, double vy,
               double* x, double* y,
               double* a0, double* b0, double* c0, double* d0) {
    switch (rot & 3) {
    case 1:  *x = vy;      *y = vx;      *a0 = 0;  *b0 = 1;  *c0 = -1; *d0 = 0;  break;
    case 2:  *x = w - vx;  *y = vy;      *a0 = -1; *b0 = 0;  *c0 = 0;  *d0 = -1; break;
    case 3:  *x = w - vy;  *y = h - vx;  *a0 = 0;  *b0 = -1; *c0 = 1;  *d0 = 0;  break;
    default: *x = vx;      *y = h - vy;  *a0 = 1;  *b0 = 0;  *c0 = 0;  *d0 = 1;  break;
    }
}

QSizeF paperSize(const QString& name, bool landscape) {
    QString n = name.trimmed().toLower();
    double w = 595.276, h = 841.89;                 // A4
    if (n.contains(QLatin1String("letter")))      { w = 612; h = 792; }
    else if (n.contains(QLatin1String("legal")))  { w = 612; h = 1008; }
    else if (n.contains(QLatin1String("a3")))     { w = 841.89; h = 1190.55; }
    else if (n.contains(QLatin1String("a5")))     { w = 419.528; h = 595.276; }
    else if (n.contains(QLatin1String("a2")))     { w = 1190.55; h = 1683.78; }
    else if (n.contains(QLatin1String("a1")))     { w = 1683.78; h = 2383.94; }
    else if (n.contains(QLatin1String("a0")))     { w = 2383.94; h = 3370.39; }
    if (landscape) std::swap(w, h);
    return QSizeF(w, h);
}

// ── tham số ─────────────────────────────────────────────────────────────────
int pInt(const QVariantMap& p, const char* k, int def) {
    return p.contains(QLatin1String(k)) ? p.value(QLatin1String(k)).toInt() : def;
}
double pDouble(const QVariantMap& p, const char* k, double def) {
    return p.contains(QLatin1String(k)) ? p.value(QLatin1String(k)).toDouble() : def;
}
QString pStr(const QVariantMap& p, const char* k, const QString& def = QString()) {
    return p.contains(QLatin1String(k)) ? p.value(QLatin1String(k)).toString() : def;
}
bool pBool(const QVariantMap& p, const char* k, bool def) {
    return p.contains(QLatin1String(k)) ? p.value(QLatin1String(k)).toBool() : def;
}

QList<int> parseRanges(const QString& spec, int pageCount) {
    QList<int> out;
    const QStringList parts = spec.split(QRegularExpression(QStringLiteral("[,;\\s]+")),
                                         Qt::SkipEmptyParts);
    for (const QString& raw : parts) {
        const QString s = raw.trimmed();
        if (s.isEmpty()) continue;
        const int dash = s.indexOf(QLatin1Char('-'));
        if (dash > 0) {
            bool ok1 = false, ok2 = false;
            int a = s.left(dash).trimmed().toInt(&ok1);
            int b = s.mid(dash + 1).trimmed().toInt(&ok2);
            if (!ok1 || !ok2) continue;
            const int step = a <= b ? 1 : -1;
            for (int i = a; ; i += step) {
                if (i >= 1 && i <= pageCount) out.append(i - 1);
                if (i == b) break;
            }
        } else {
            bool ok = false;
            const int a = s.toInt(&ok);
            if (ok && a >= 1 && a <= pageCount) out.append(a - 1);
        }
    }
    return out;
}

QList<int> pagesParam(const QVariantMap& p, int n) {
    const QString s = pStr(p, "pages", QStringLiteral("all")).trimmed();
    if (s.isEmpty() || s.compare(QLatin1String("all"), Qt::CaseInsensitive) == 0) {
        QList<int> all;
        for (int i = 0; i < n; ++i) all.append(i);
        return all;
    }
    if (s.compare(QLatin1String("last"), Qt::CaseInsensitive) == 0) {
        return n > 0 ? QList<int>{n - 1} : QList<int>{};
    }
    return parseRanges(s, n);
}

// ── PDFium: lưu / nạp ───────────────────────────────────────────────────────

struct SaveWriter {
    FPDF_FILEWRITE fileWrite;
    QSaveFile*     file;
    static int writeBlock(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
        auto* w = reinterpret_cast<SaveWriter*>(self);
        return w->file->write(reinterpret_cast<const char*>(data), qint64(size)) == qint64(size) ? 1 : 0;
    }
};

bool savePdfiumDoc(FPDF_DOCUMENT doc, const QString& path, QString* err) {
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly)) {
        if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(path).fileName());
        return false;
    }
    SaveWriter sw;
    std::memset(&sw.fileWrite, 0, sizeof(sw.fileWrite));
    sw.fileWrite.WriteBlock = SaveWriter::writeBlock;
    sw.file = &sf;
    if (!FPDF_SaveAsCopy(doc, &sw.fileWrite, FPDF_NO_INCREMENTAL)) {
        sf.cancelWriting();
        if (err) *err = QStringLiteral("PDFium could not save the file");
        return false;
    }
    if (!sf.commit()) {
        sf.cancelWriting();
        if (err) *err = QStringLiteral("cannot commit the file");
        return false;
    }
    return true;
}

QByteArray embeddedFont() {
    QFile f(QStringLiteral(":/fonts/DejaVuSans.ttf"));
    if (f.open(QIODevice::ReadOnly)) return f.readAll();
    return QByteArray();
}

QFont metricsFont(double sizePt) {
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(qMax(1, int(std::lround(sizePt))));
    return f;
}

double textWidth(const QString& s, double sizePt) {
    QFontMetricsF fm(metricsFont(sizePt));
    return fm.horizontalAdvance(s);
}

// ── lớp phủ (stamp / chữ ký ảnh / TOC) ──────────────────────────────────────

struct Mark {
    enum Kind { Text, Image, Rect } kind = Text;
    QString text;
    QString image;
    double  size = 12;
    QColor  color = QColor(0, 0, 0);
    double  opacity = 1.0;
    double  x = 0, y = 0, w = 0, h = 0;   // theo mắt nhìn, y từ trên
    bool    filled = false;
    double  strokeW = 1.0;
};

bool buildMarksPdf(const QString& outPath, const QVector<PageBox>& boxes,
                   const QVector<QList<Mark>>& perPage, QString* err) {
    QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    if (!doc) {
        if (err) *err = QStringLiteral("PDFium could not create a document");
        return false;
    }
    const QByteArray fontData = embeddedFont();
    FPDF_FONT font = nullptr;
    if (!fontData.isEmpty())
        font = FPDFText_LoadFont(doc, reinterpret_cast<const uint8_t*>(fontData.constData()),
                                 uint32_t(fontData.size()), FPDF_FONT_TRUETYPE, 1);

    bool ok = true;
    for (int i = 0; i < boxes.size() && ok; ++i) {
        const PageBox& b = boxes[i];
        FPDF_PAGE page = FPDFPage_New(doc, i, b.w, b.h);
        if (!page) { ok = false; if (err) *err = QStringLiteral("PDFium page create failed"); break; }
        const QList<Mark> marks = i < perPage.size() ? perPage[i] : QList<Mark>();
        for (const Mark& it : marks) {
            if (it.kind == Mark::Text && !it.text.isEmpty()) {
                FPDF_PAGEOBJECT t = font ? FPDFPageObj_CreateTextObj(doc, font, float(it.size))
                                         : FPDFPageObj_NewTextObj(doc, "Helvetica", float(it.size));
                if (!t) continue;
                FPDFText_SetText(t, reinterpret_cast<FPDF_WIDESTRING>(it.text.utf16()));
                double x, y, a0, b0, c0, d0;
                visToPage(b.rot, b.w, b.h, it.x, it.y + it.size * 0.80,
                          &x, &y, &a0, &b0, &c0, &d0);
                FS_MATRIX m;
                m.a = float(a0); m.b = float(b0); m.c = float(c0); m.d = float(d0);
                m.e = float(x);  m.f = float(y);
                FPDFPageObj_SetMatrix(t, &m);
                FPDFPageObj_SetFillColor(t, unsigned(it.color.red()), unsigned(it.color.green()),
                                         unsigned(it.color.blue()),
                                         unsigned(std::lround(255 * std::clamp(it.opacity, 0.0, 1.0))));
                FPDFPage_InsertObject(page, t);
            } else if (it.kind == Mark::Rect && it.w > 0 && it.h > 0) {
                auto pt = [&](double vx, double vy, double* px, double* py) {
                    double ax = 0, ay = 0, ba = 0, bb = 0, bc = 0, bd = 0;
                    visToPage(b.rot, b.w, b.h, vx, vy, &ax, &ay, &ba, &bb, &bc, &bd);
                    *px = ax; *py = ay;
                };
                double p1x, p1y, p2x, p2y, p3x, p3y, p4x, p4y;
                pt(it.x, it.y, &p1x, &p1y);
                pt(it.x + it.w, it.y, &p2x, &p2y);
                pt(it.x + it.w, it.y + it.h, &p3x, &p3y);
                pt(it.x, it.y + it.h, &p4x, &p4y);
                FPDF_PAGEOBJECT path = FPDFPageObj_CreateNewPath(float(p1x), float(p1y));
                if (!path) continue;
                FPDFPath_LineTo(path, float(p2x), float(p2y));
                FPDFPath_LineTo(path, float(p3x), float(p3y));
                FPDFPath_LineTo(path, float(p4x), float(p4y));
                FPDFPath_Close(path);
                FPDFPath_SetDrawMode(path, it.filled ? FPDF_FILLMODE_ALTERNATE : FPDF_FILLMODE_NONE,
                                     it.strokeW > 0 ? 1 : 0);
                FPDFPageObj_SetFillColor(path, unsigned(it.color.red()), unsigned(it.color.green()),
                                         unsigned(it.color.blue()),
                                         unsigned(std::lround(255 * std::clamp(it.opacity, 0.0, 1.0))));
                FPDFPageObj_SetStrokeColor(path, unsigned(it.color.red()), unsigned(it.color.green()),
                                           unsigned(it.color.blue()),
                                           unsigned(std::lround(255 * std::clamp(it.opacity, 0.0, 1.0))));
                FPDFPageObj_SetStrokeWidth(path, float(qMax(0.1, it.strokeW)));
                FPDFPage_InsertObject(page, path);
            } else if (it.kind == Mark::Image && !it.image.isEmpty()) {
                QImage img(it.image);
                if (img.isNull()) continue;
                img = img.convertToFormat(QImage::Format_ARGB32);
                const double iw = it.w > 0 ? it.w : visW(b) * 0.3;
                const double ih = it.h > 0 ? it.h
                                           : iw * double(img.height()) / double(qMax(1, img.width()));
                double x, y, a0, b0, c0, d0;
                visToPage(b.rot, b.w, b.h, it.x, it.y + ih, &x, &y, &a0, &b0, &c0, &d0);
                FPDF_BITMAP bmp = FPDFBitmap_CreateEx(img.width(), img.height(), FPDFBitmap_BGRA,
                                                      img.bits(), img.bytesPerLine());
                if (!bmp) continue;
                FPDF_PAGEOBJECT io = FPDFPageObj_NewImageObj(doc);
                if (!io) { FPDFBitmap_Destroy(bmp); continue; }
                FPDFImageObj_SetBitmap(&page, 1, io, bmp);
                FS_MATRIX m;
                m.a = float(iw * a0); m.b = float(iw * b0);
                m.c = float(ih * c0); m.d = float(ih * d0);
                m.e = float(x);       m.f = float(y);
                FPDFPageObj_SetMatrix(io, &m);
                FPDFPage_InsertObject(page, io);
                FPDFBitmap_Destroy(bmp);
            }
        }
        FPDFPage_GenerateContent(page);
        FPDF_ClosePage(page);
    }
    if (ok) ok = savePdfiumDoc(doc, outPath, err);
    FPDF_CloseDocument(doc);
    if (!ok) QFile::remove(outPath);
    return ok;
}

bool applyOverlay(const QString& basePath, const QString& ovPath, const QString& dst,
                  const QByteArray& pwd, QString* err) {
    QPDF base;
    if (!openPdf(base, basePath, pwd, err)) return false;
    QPDF ov;
    if (!openPdf(ov, ovPath, QByteArray(), err)) return false;
    try {
        auto bpages = QPDFPageDocumentHelper(base).getAllPages();
        auto opages = QPDFPageDocumentHelper(ov).getAllPages();
        if (bpages.size() != opages.size()) {
            if (err) *err = QStringLiteral("overlay page count does not match");
            return false;
        }
        for (size_t i = 0; i < bpages.size(); ++i) {
            QPDFObjectHandle page = bpages[i].getObjectHandle();
            QPDFObjectHandle fo = opages[i].getFormXObjectForPage(true);
            fo = base.copyForeignObject(fo);
            QPDFObjectHandle srcRes = inheritedKey(page, "/Resources");
            QPDFObjectHandle res = QPDFObjectHandle::newDictionary();
            if (srcRes.isDictionary()) {
                for (const std::string& k : srcRes.getKeys())
                    if (k != "/XObject") res.replaceKey(k, srcRes.getKey(k));
            }
            QPDFObjectHandle xo = QPDFObjectHandle::newDictionary();
            if (srcRes.isDictionary() && srcRes.getKey("/XObject").isDictionary())
                xo = srcRes.getKey("/XObject").shallowCopy();
            const std::string name = "/TrT3ov" + std::to_string(i);
            xo.replaceKey(name, fo);
            res.replaceKey("/XObject", xo);
            page.replaceKey("/Resources", res);
            QPDFObjectHandle mb = inheritedKey(page, "/MediaBox");
            double ox = 0, oy = 0;
            if (mb.isArray() && mb.getArrayNItems() == 4) {
                ox = std::min(mb.getArrayItem(0).getNumericValue(), mb.getArrayItem(2).getNumericValue());
                oy = std::min(mb.getArrayItem(1).getNumericValue(), mb.getArrayItem(3).getNumericValue());
            }
            std::string content = "q 1 0 0 1 " + num(ox).toStdString() + " " +
                                  num(oy).toStdString() + " cm " + name + " Do Q\n";
            page.addPageContents(base.newStream(content), false);
        }
        return writePdf(base, dst, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

// ── dàn trang tuỳ biến (poster / divide / combine / fix size) ────────────────

struct Place {
    int    page = -1;
    int    sheet = 0;
    double x = 0, y = 0;      // góc dưới-trái của ô đích trên tờ (point)
    double w = 0, h = 0;      // kích thước ô đích
    double ox = 0, oy = 0;    // góc dưới-trái của vùng nguồn trên trang (point)
    double sw = 0, sh = 0;    // kích thước vùng nguồn (0 = cả trang)
};

bool composeCustom(const QString& src, const QByteArray& pwd, const QVector<Place>& places,
                   const QVector<QSizeF>& sheets, const QString& dst,
                   const QVector<QByteArray>& extra, QString* err) {
    QPDF in;
    if (!openPdf(in, src, pwd, err)) return false;
    try {
        QPDF out;
        out.emptyPDF();
        auto pages = QPDFPageDocumentHelper(in).getAllPages();
        QVector<QByteArray> content(sheets.size());
        QVector<QMap<std::string, QPDFObjectHandle>> resMap(sheets.size());
        QMap<int, QPDFObjectHandle> forms;

        for (const Place& p : places) {
            if (p.page < 0 || p.page >= int(pages.size())) continue;
            if (p.sheet < 0 || p.sheet >= sheets.size()) continue;
            if (!forms.contains(p.page)) {
                QPDFObjectHandle fo = pages[size_t(p.page)].getFormXObjectForPage(true);
                forms.insert(p.page, out.copyForeignObject(fo));
            }
            PageBox b;
            {
                QPDFObjectHandle oh = pages[size_t(p.page)].getObjectHandle();
                QPDFObjectHandle mb = inheritedKey(oh, "/MediaBox");
                if (mb.isArray() && mb.getArrayNItems() == 4) {
                    b.w = std::fabs(mb.getArrayItem(2).getNumericValue() - mb.getArrayItem(0).getNumericValue());
                    b.h = std::fabs(mb.getArrayItem(3).getNumericValue() - mb.getArrayItem(1).getNumericValue());
                }
                b.rot = effRotate(oh);
            }
            const double fw = qMax(1.0, visW(b));
            const double fh = qMax(1.0, visH(b));
            const double sw = p.sw > 0 ? p.sw : fw;
            const double sh = p.sh > 0 ? p.sh : fh;
            const double sx = p.w / qMax(1.0, sw);
            const double sy = p.h / qMax(1.0, sh);
            const std::string name = "/TrT3p" + std::to_string(p.page);
            resMap[p.sheet].insert(name, forms.value(p.page));
            // Cắt đúng ô đích (re W n) rồi đặt vùng nguồn (ox,oy,sw,sh) vào đó.
            content[p.sheet] += "q " + num(p.x).toStdString() + " " + num(p.y).toStdString() + " " +
                                num(p.w).toStdString() + " " + num(p.h).toStdString() + " re W n " +
                                num(sx).toStdString() + " 0 0 " + num(sy).toStdString() + " " +
                                num(p.x - p.ox * sx).toStdString() + " " +
                                num(p.y - p.oy * sy).toStdString() + " cm " + name + " Do Q\n";
        }
        for (int s = 0; s < sheets.size(); ++s) {
            QPDFObjectHandle res = QPDFObjectHandle::newDictionary();
            QPDFObjectHandle xo  = QPDFObjectHandle::newDictionary();
            for (auto it = resMap[s].constBegin(); it != resMap[s].constEnd(); ++it)
                xo.replaceKey(it.key(), it.value());
            res.replaceKey("/XObject", xo);
            std::string body = content[s].toStdString();
            if (s < extra.size()) body += extra[s].toStdString();
            QPDFObjectHandle page = out.makeIndirectObject(QPDFObjectHandle::newDictionary());
            page.replaceKey("/Type", QPDFObjectHandle::newName("/Page"));
            page.replaceKey("/MediaBox", QPDFObjectHandle::newFromRectangle(
                QPDFObjectHandle::Rectangle(0, 0, sheets[s].width(), sheets[s].height())));
            page.replaceKey("/Resources", res);
            page.replaceKey("/Contents", out.makeIndirectObject(out.newStream(body)));
            out.addPage(page, false);
        }
        return writePdf(out, dst, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

// ── ảnh → PDF (giữ đúng khổ từng trang) ────────────────────────────────────

bool imagesToPdfPdfium(const QVector<QImage>& imgs, const QVector<QSizeF>& sizes,
                       const QString& out, QString* err) {
    QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    if (!doc) {
        if (err) *err = QStringLiteral("PDFium could not create a document");
        return false;
    }
    bool ok = true;
    for (int i = 0; i < imgs.size() && ok; ++i) {
        const QImage& img = imgs[i];
        if (img.isNull()) continue;
        const double wPt = sizes[i].width() > 0 ? sizes[i].width() : img.width() * 72.0 / 150.0;
        const double hPt = sizes[i].height() > 0 ? sizes[i].height() : img.height() * 72.0 / 150.0;
        FPDF_PAGE page = FPDFPage_New(doc, i, wPt, hPt);
        if (!page) { ok = false; break; }
        const QImage src = img.convertToFormat(QImage::Format_Grayscale8);
        // Bitmap do PDFium sở hữu (không bọc bộ đệm ngoài) rồi chép từng dòng
        // sang — cách bọc QImage::bits() cho ra ảnh trắng khi lưu.
        FPDF_BITMAP bmp = FPDFBitmap_Create(src.width(), src.height(), 0);
        if (!bmp) { FPDF_ClosePage(page); ok = false; break; }
        FPDFBitmap_FillRect(bmp, 0, 0, src.width(), src.height(), 0xFFFFFFFF);
        uchar* dbuf = static_cast<uchar*>(FPDFBitmap_GetBuffer(bmp));
        const int dstride = FPDFBitmap_GetStride(bmp);
        for (int y = 0; y < src.height(); ++y) {
            const uchar* srow = src.constScanLine(y);
            uchar* drow = dbuf + qint64(y) * dstride;
            for (int x = 0; x < src.width(); ++x) {
                const uchar v = srow[x];
                drow[x * 4 + 0] = v;
                drow[x * 4 + 1] = v;
                drow[x * 4 + 2] = v;
                drow[x * 4 + 3] = 255;
            }
        }
        FPDF_PAGEOBJECT io = FPDFPageObj_NewImageObj(doc);
        if (io) {
            FPDFImageObj_SetBitmap(&page, 1, io, bmp);
            // Đối tượng ảnh của PDFium là hình vuông đơn vị 1×1 ⇒ ma trận là
            // KÍCH THƯỚC ĐÍCH (point), không chia cho số pixel.
            FS_MATRIX m;
            m.a = float(wPt);
            m.b = 0; m.c = 0;
            m.d = float(hPt);
            m.e = 0; m.f = 0;
            FPDFPageObj_SetMatrix(io, &m);
            FPDFPage_InsertObject(page, io);
            FPDFPage_GenerateContent(page);
        }
        FPDFBitmap_Destroy(bmp);
        FPDF_ClosePage(page);
    }
    if (ok) ok = savePdfiumDoc(doc, out, err);
    FPDF_CloseDocument(doc);
    if (!ok) QFile::remove(out);
    return ok;
}

// ── ảnh → PDF bằng JPEG (DCTDecode, qpdf) ──────────────────────────────────
// Dùng cho trang "giống bản scan": ảnh nhiều tông xám nén Flate rất kém
// (một trang A1 @200 dpi lên tới ~20 MB), JPEG xuống còn vài trăm KB.

bool imagesToPdfJpeg(const QVector<QImage>& imgs, const QVector<QSizeF>& sizes,
                     const QString& out, int quality, QString* err) {
    try {
        QPDF pdf;
        pdf.emptyPDF();
        for (int i = 0; i < imgs.size(); ++i) {
            const QImage& img = imgs[i];
            if (img.isNull()) continue;
            const bool gray = img.format() == QImage::Format_Grayscale8;
            QByteArray jpg;
            {
                QBuffer buf(&jpg);
                buf.open(QIODevice::WriteOnly);
                if (!img.save(&buf, "JPEG", quality)) {
                    if (err) *err = QStringLiteral("JPEG encode failed");
                    return false;
                }
            }
            if (jpg.isEmpty()) {
                if (err) *err = QStringLiteral("JPEG encode produced no data");
                return false;
            }
            // Khoá phải đặt lên TỪ ĐIỂN CỦA LUỒNG (getDict()); replaceKey() trên
            // chính handle luồng là no-op và cho ra ảnh chỉ có /Length.
            QPDFObjectHandle im = pdf.makeIndirectObject(
                QPDFObjectHandle::newStream(&pdf, std::string(jpg.constData(), size_t(jpg.size()))));
            QPDFObjectHandle imd = im.getDict();
            imd.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
            imd.replaceKey("/Subtype", QPDFObjectHandle::newName("/Image"));
            imd.replaceKey("/Width", QPDFObjectHandle::newInteger(img.width()));
            imd.replaceKey("/Height", QPDFObjectHandle::newInteger(img.height()));
            imd.replaceKey("/ColorSpace", QPDFObjectHandle::newName(gray ? "/DeviceGray"
                                                                        : "/DeviceRGB"));
            imd.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
            imd.replaceKey("/Filter", QPDFObjectHandle::newName("/DCTDecode"));
            QPDFObjectHandle xo = QPDFObjectHandle::newDictionary();
            xo.replaceKey("/Im0", im);
            QPDFObjectHandle res = QPDFObjectHandle::newDictionary();
            res.replaceKey("/XObject", xo);
            const double w = sizes.value(i).width() > 0 ? sizes[i].width()
                                                        : img.width() * 72.0 / 150.0;
            const double h = sizes.value(i).height() > 0 ? sizes[i].height()
                                                         : img.height() * 72.0 / 150.0;
            const std::string body = "q " + num(w).toStdString() + " 0 0 " +
                                     num(h).toStdString() + " 0 0 cm /Im0 Do Q\n";
            QPDFObjectHandle page = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
            page.replaceKey("/Type", QPDFObjectHandle::newName("/Page"));
            page.replaceKey("/MediaBox", QPDFObjectHandle::newFromRectangle(
                QPDFObjectHandle::Rectangle(0, 0, w, h)));
            page.replaceKey("/Resources", res);
            page.replaceKey("/Contents", pdf.makeIndirectObject(pdf.newStream(body)));
            pdf.addPage(page, false);
        }
        return writePdf(pdf, out, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

// ── chữ của trang (PDFium) ─────────────────────────────────────────────────

QString pageText(FPDF_PAGE page) {
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
    if (!tp) return QString();
    const int n = FPDFText_CountChars(tp);
    QString s;
    if (n > 0) {
        std::vector<unsigned short> buf(size_t(n) + 2, 0);
        const int got = FPDFText_GetText(tp, 0, n, buf.data());
        if (got > 0)
            s = QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.data()), got);
    }
    FPDFText_ClosePage(tp);
    return s;
}

QString firstLineOf(const QString& text) {
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("[\\r\\n]+")),
                                         Qt::SkipEmptyParts);
    for (const QString& l : lines) {
        const QString t = l.simplified();
        if (t.size() >= 2) return t;
    }
    return QString();
}

// Dòng "tiêu đề" của trang = dòng có cỡ chữ LỚN NHẤT (bản vẽ: mã hiệu ở khung
// tên thường to nhất). Nếu dòng đó chỉ là mã hiệu (A-101, 202…) thì nối thêm
// dòng chữ lớn kế tiếp — cho ra "A-101 · LEVEL ONE FLOOR PLAN".
QString headingLineOf(FPDF_PAGE page) {
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
    if (!tp) return QString();
    struct Line { double y = 0; double size = 0; QString text; };
    QVector<Line> lines;
    const int n = FPDFText_CountChars(tp);
    for (int i = 0; i < n; ++i) {
        const unsigned int ch = FPDFText_GetUnicode(tp, i);
        double l = 0, r = 0, b = 0, t = 0;
        if (!FPDFText_GetCharBox(tp, i, &l, &r, &b, &t)) continue;
        if (lines.isEmpty() || std::fabs(b - lines.last().y) > 2.5) {
            Line nl;
            nl.y = b;
            lines.append(nl);
        }
        Line& cur = lines.last();
        if (ch >= 32 && ch < 0xFFFD) cur.text.append(QChar(ushort(ch)));
        cur.size = qMax(cur.size, double(FPDFText_GetFontSize(tp, i)));
    }
    FPDFText_ClosePage(tp);

    int bestIdx = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].text.simplified().size() < 2) continue;
        if (bestIdx < 0 || lines[i].size > lines[bestIdx].size + 0.5) bestIdx = i;
    }
    if (bestIdx < 0) return QString();
    QString best = lines[bestIdx].text.simplified();
    static const QRegularExpression sheetCode(QStringLiteral("^[A-Za-z]{0,4}[- _]?\\d{1,4}$"));
    if (sheetCode.match(best).hasMatch()) {
        int nextIdx = -1;
        for (int i = 0; i < lines.size(); ++i) {
            if (i == bestIdx) continue;
            const QString t = lines[i].text.simplified();
            if (t.size() < 3) continue;
            if (!t.contains(QRegularExpression(QStringLiteral("[A-Za-z]")))) continue;
            if (nextIdx < 0 || lines[i].size > lines[nextIdx].size + 0.5) nextIdx = i;
        }
        if (nextIdx >= 0) best += QStringLiteral(" · ") + lines[nextIdx].text.simplified().left(90);
    }
    return best.left(120);
}

// ── sanitize ────────────────────────────────────────────────────────────────

bool isJsAction(QPDFObjectHandle a) {
    if (!a.isDictionary()) return false;
    QPDFObjectHandle s = a.getKey("/S");
    if (!s.isName()) return false;
    const std::string n = s.getName();
    return n == "/JavaScript" || n == "/Launch" || n == "/SubmitForm" || n == "/ImportData";
}

}  // namespace

// ══════════════════════════════════════════════════════════════════════════════
// API công khai
// ══════════════════════════════════════════════════════════════════════════════

QString paperName(double wPt, double hPt) {
    const double w = qMin(wPt, hPt), h = qMax(wPt, hPt);
    struct P { const char* n; double w, h; };
    static const P k[] = {
        {"A0", 2383.94, 3370.39}, {"A1", 1683.78, 2383.94}, {"A2", 1190.55, 1683.78},
        {"A3", 841.89, 1190.55},  {"A4", 595.276, 841.89},  {"A5", 419.528, 595.276},
        {"Letter", 612, 792},     {"Legal", 612, 1008},
    };
    for (const P& p : k)
        if (std::fabs(w - p.w) < 2.0 && std::fabs(h - p.h) < 2.0) return QString::fromLatin1(p.n);
    return QStringLiteral("Custom");
}

bool ocrAvailable(QString* whyNot) { return OcrEngine::available(whyNot); }

bool imageToolsAvailable(QString* whyNot) {
#ifdef FELIXPDF_ENABLE_OCR
    Q_UNUSED(whyNot);
    return true;
#else
    if (whyNot) *whyNot = QStringLiteral(
        "Image tools need Leptonica, which was not found at build time.");
    return false;
#endif
}

QVector<PageDim> pageDimensions(const QString& path, QString* err) {
    QVector<PageDim> out;
    QVector<PageBox> boxes;
    if (!readPages(path, QByteArray(), &boxes, err)) return out;
    for (int i = 0; i < boxes.size(); ++i) {
        PageDim d;
        d.page = i + 1;
        d.wPt = visW(boxes[i]);
        d.hPt = visH(boxes[i]);
        d.cropW = (boxes[i].rot & 1) ? boxes[i].ch : boxes[i].cw;
        d.cropH = (boxes[i].rot & 1) ? boxes[i].cw : boxes[i].ch;
        d.rotate = boxes[i].rot * 90;
        d.paper = paperName(d.wPt, d.hPt);
        out.append(d);
    }
    return out;
}

// ── bookmarks ───────────────────────────────────────────────────────────────

QVector<Bookmark> readBookmarks(const QString& path, QString* err) {
    QVector<Bookmark> out;
    QPDF pdf;
    if (!openPdf(pdf, path, QByteArray(), err)) return out;
    try {
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        QMap<QPDFObjGen, int> pageIndex;
        for (size_t i = 0; i < pages.size(); ++i)
            pageIndex.insert(pages[i].getObjectHandle().getObjGen(), int(i) + 1);

        QPDFOutlineDocumentHelper dh(pdf);
        if (!dh.hasOutlines()) return out;
        std::function<void(QPDFOutlineObjectHelper&, int)> walk =
            [&](QPDFOutlineObjectHelper& item, int level) {
                Bookmark b;
                b.title = u8(item.getTitle());
                b.level = level;
                b.page = 1;
                QPDFObjectHandle dp = item.getDestPage();
                if (dp.isInitialized() && !dp.isNull() && dp.isDictionary()) {
                    const int idx = pageIndex.value(dp.getObjGen(), 1);
                    b.page = idx;
                }
                out.append(b);
                for (auto& kid : item.getKids()) walk(kid, level + 1);
            };
        for (auto& top : dh.getTopLevelOutlines()) walk(top, 0);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        out.clear();
    }
    return out;
}

namespace {

// Cây bookmark dùng con trỏ ổn định (unique_ptr) — QVector có thể cấp phát lại
// và làm hỏng con trỏ tới phần tử.
struct BmNode {
    Bookmark bm;
    std::vector<std::unique_ptr<BmNode>> kids;
};

std::vector<std::unique_ptr<BmNode>> buildTree(const QVector<Bookmark>& items) {
    std::vector<std::unique_ptr<BmNode>> roots;
    std::vector<BmNode*> stack;      // node cuối ở từng mức
    for (const Bookmark& b : items) {
        int lvl = qBound(0, b.level, int(stack.size()));
        auto n = std::make_unique<BmNode>();
        n->bm = b;
        BmNode* raw = n.get();
        if (lvl == 0) {
            roots.push_back(std::move(n));
            stack.clear();
        } else {
            stack[size_t(lvl - 1)]->kids.push_back(std::move(n));
            stack.resize(size_t(lvl));
        }
        stack.push_back(raw);
    }
    return roots;
}

QPDFObjectHandle makeOutlineItems(QPDF& out, std::vector<std::unique_ptr<BmNode>>& nodes,
                                  QPDFObjectHandle parent,
                                  const QVector<QPDFObjectHandle>& pages, int* totalCount) {
    QVector<QPDFObjectHandle> handles;
    for (auto& np : nodes) {
        BmNode& n = *np;
        QPDFObjectHandle d = out.makeIndirectObject(QPDFObjectHandle::newDictionary());
        d.replaceKey("/Title", QPDFObjectHandle::newUnicodeString(n.bm.title.toStdString()));
        d.replaceKey("/Parent", parent);
        const int p = qBound(1, n.bm.page, int(pages.size()));
        QPDFObjectHandle dest = QPDFObjectHandle::newArray();
        dest.appendItem(pages[size_t(p - 1)]);
        dest.appendItem(QPDFObjectHandle::newName("/Fit"));
        d.replaceKey("/Dest", dest);
        handles.append(d);
    }
    for (int i = 0; i < handles.size(); ++i) {
        if (i > 0) handles[i].replaceKey("/Prev", handles[i - 1]);
        if (i + 1 < handles.size()) handles[i].replaceKey("/Next", handles[i + 1]);
    }
    for (int i = 0; i < int(nodes.size()); ++i) {
        if (nodes[size_t(i)]->kids.empty()) continue;
        int kids = 0;
        QPDFObjectHandle first = makeOutlineItems(out, nodes[size_t(i)]->kids, handles[i], pages, &kids);
        QPDFObjectHandle last = first;
        while (last.getKey("/Next").isDictionary()) last = last.getKey("/Next");
        handles[i].replaceKey("/First", first);
        handles[i].replaceKey("/Last", last);
        handles[i].replaceKey("/Count", QPDFObjectHandle::newInteger(kids + int(nodes[size_t(i)]->kids.size())));
        *totalCount += kids + int(nodes[size_t(i)]->kids.size());
    }
    return handles.isEmpty() ? QPDFObjectHandle::newNull() : handles.first();
}

bool writeOutline(QPDF& out, const QVector<Bookmark>& items,
                  const QVector<QPDFObjectHandle>& pages, QString* err) {
    try {
        if (items.isEmpty()) {
            out.getRoot().removeKey("/Outlines");
            return true;
        }
        std::vector<std::unique_ptr<BmNode>> tree = buildTree(items);
        QPDFObjectHandle rootOut = out.makeIndirectObject(QPDFObjectHandle::newDictionary());
        rootOut.replaceKey("/Type", QPDFObjectHandle::newName("/Outlines"));
        int total = 0;
        QPDFObjectHandle first = makeOutlineItems(out, tree, rootOut, pages, &total);
        if (!first.isDictionary()) return true;
        QPDFObjectHandle last = first;
        while (last.getKey("/Next").isDictionary()) last = last.getKey("/Next");
        rootOut.replaceKey("/First", first);
        rootOut.replaceKey("/Last", last);
        rootOut.replaceKey("/Count", QPDFObjectHandle::newInteger(total + int(tree.size())));
        out.getRoot().replaceKey("/Outlines", rootOut);
        out.getRoot().replaceKey("/PageMode", QPDFObjectHandle::newName("/UseOutlines"));
        return true;
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

}  // namespace

bool writeBookmarks(const QString& srcPath, const QVector<Bookmark>& items,
                    const QString& dstPath, QString* err) {
    QPDF in;
    if (!openPdf(in, srcPath, QByteArray(), err)) return false;
    try {
        QPDF out;
        out.emptyPDF();
        auto pages = QPDFPageDocumentHelper(in).getAllPages();
        for (auto& ph : pages) out.addPage(ph.getObjectHandle(), false);
        auto outPages = QPDFPageDocumentHelper(out).getAllPages();
        QVector<QPDFObjectHandle> handles;
        for (auto& ph : outPages) handles.append(ph.getObjectHandle());
        if (!writeOutline(out, items, handles, err)) return false;
        return writePdf(out, dstPath, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

// ── chữ ký số ───────────────────────────────────────────────────────────────

QVector<SignatureInfo3> validateSignatures(const QString& path, QString* err) {
    QVector<SignatureInfo3> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = QStringLiteral("cannot open the file");
        return out;
    }
    const QByteArray bytes = f.readAll();
    f.close();

    QVector<int> fieldPages;
    {
        QPDF pdf;
        QString e;
        if (openPdf(pdf, path, QByteArray(), &e)) {
            try {
                auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
                QMap<QPDFObjGen, int> pageIndex;
                for (size_t i = 0; i < pages.size(); ++i)
                    pageIndex.insert(pages[i].getObjectHandle().getObjGen(), int(i) + 1);
                QPDFObjectHandle acro = pdf.getRoot().getKey("/AcroForm");
                QPDFObjectHandle fields = acro.isDictionary() ? acro.getKey("/Fields")
                                                             : QPDFObjectHandle::newNull();
                std::function<void(QPDFObjectHandle)> walk = [&](QPDFObjectHandle fld) {
                    if (!fld.isDictionary()) return;
                    QPDFObjectHandle ft = fld.getKey("/FT");
                    if (!ft.isName()) ft = fld.getKey("/Parent").getKey("/FT");
                    if (ft.isName() && ft.getName() == "/Sig") {
                        QPDFObjectHandle p = fld.getKey("/P");
                        if (!p.isDictionary()) {
                            QPDFObjectHandle kids = fld.getKey("/Kids");
                            if (kids.isArray() && kids.getArrayNItems() > 0)
                                p = kids.getArrayItem(0).getKey("/P");
                        }
                        fieldPages.append(p.isDictionary() ? pageIndex.value(p.getObjGen(), -1) : -1);
                    }
                    QPDFObjectHandle kids = fld.getKey("/Kids");
                    if (kids.isArray())
                        for (int i = 0; i < kids.getArrayNItems(); ++i) walk(kids.getArrayItem(i));
                };
                if (fields.isArray())
                    for (int i = 0; i < fields.getArrayNItems(); ++i) walk(fields.getArrayItem(i));
            } catch (...) {
            }
        }
    }

    PdfDocument::libAddRef();
    FPDF_DOCUMENT doc = nullptr;
    {
        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
        doc = FPDF_LoadMemDocument(bytes.constData(), int(bytes.size()), nullptr);
    }
    if (!doc) {
        PdfDocument::libRelease();
        if (err) *err = QStringLiteral("PDFium could not open the file");
        return out;
    }
    QList<SignatureInfo> sigs;
    {
        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
        sigs = PdfSigner::readAndVerify(doc, path);
        FPDF_CloseDocument(doc);
    }
    PdfDocument::libRelease();

    // Chuỗi đọc từ tệp hay dính NUL/ô vuông ở cuối (ký tự điều khiển lẫn vào
    // chuỗi PDF) — cắt sạch trước khi hiển thị.
    auto clean = [](QString s) {
        s.remove(QChar(0));
        while (!s.isEmpty()) {
            const QChar c = s.at(s.size() - 1);
            if (c.isSpace() || c.unicode() < 32 || c.unicode() == 0xFFFD
                || c.unicode() == 0x25A1) s.chop(1);
            else break;
        }
        return s.simplified();
    };

    for (int i = 0; i < sigs.size(); ++i) {
        const SignatureInfo& s = sigs[i];
        SignatureInfo3 o;
        o.signer = clean(s.signerName);
        o.reason = clean(s.reason);
        o.time = clean(s.signingTime);
        o.error = clean(s.errorMsg);
        o.cryptoValid = s.cryptoValid;
        o.chainTrusted = s.chainTrusted;
        o.page = i < fieldPages.size() ? fieldPages[i] : -1;
        out.append(o);
    }
    return out;
}

// ══════════════════════════════════════════════════════════════════════════════
// run()
// ══════════════════════════════════════════════════════════════════════════════

Result run(const QString& srcPath, const QString& opId, const QVariantMap& params,
           const QString& outDirIn, std::function<bool()> cancelled) {
    Result r;
    const QFileInfo fi(srcPath);
    if (!fi.exists() || !fi.isFile()) {
        r.message = QStringLiteral("The file no longer exists.");
        return r;
    }
    const QString outDir = outDirIn.isEmpty() ? fi.absolutePath() : outDirIn;
    QDir().mkpath(outDir);
    const QString stem = fi.completeBaseName();

    QVector<PageBox> boxes;
    QString err;
    if (!readPages(srcPath, QByteArray(), &boxes, &err)) {
        r.message = QStringLiteral("Cannot open the PDF: %1").arg(err);
        return r;
    }
    const int n = boxes.size();
    if (n <= 0) { r.message = QStringLiteral("The PDF has no pages."); return r; }
    auto stop = [&]() { return cancelled && cancelled(); };
    auto aborted = [&]() {
        r.message = QStringLiteral("Cancelled — no file was written.");
        return r;
    };

    // ── 1. Poster / Tile ───────────────────────────────────────────────────
    if (opId == QLatin1String(op::Poster)) {
        const int cols = qBound(1, pInt(params, "cols", 2), 8);
        const int rows = qBound(1, pInt(params, "rows", 2), 8);
        const double scale = qBound(0.1, pDouble(params, "scale", 100) / 100.0, 8.0);
        const double ov = qMax(0.0, pDouble(params, "overlap", 0));
        const bool marks = pBool(params, "marks", true);
        const QList<int> sel = pagesParam(params, n);
        QVector<Place> places;
        QVector<QSizeF> sheets;
        QVector<QByteArray> extra;
        for (int idx : sel) {
            if (stop()) return aborted();
            const PageBox& b = boxes[idx];
            const double vw = visW(b), vh = visH(b);
            const double cw = vw / cols, ch = vh / rows;
            for (int rr = 0; rr < rows; ++rr) {
                for (int cc = 0; cc < cols; ++cc) {
                    Place p;
                    p.page = idx;
                    p.sheet = sheets.size();
                    // Ô đích = mảnh cắt phóng theo scale, cộng phần chồng lấn.
                    p.w = cw * scale + ov;
                    p.h = ch * scale + ov;
                    p.ox = cc * cw - (ov / 2.0) / scale;
                    p.oy = vh - (rr + 1) * ch - (ov / 2.0) / scale;
                    p.sw = cw + ov / scale;
                    p.sh = ch + ov / scale;
                    places.append(p);
                    sheets.append(QSizeF(cw * scale + ov, ch * scale + ov));
                    QByteArray ex;
                    if (marks) {
                        const double W = cw * scale + ov, H = ch * scale + ov;
                        const double m = qMin(10.0, qMin(W, H) * 0.08);
                        auto line = [&](double x1, double y1, double x2, double y2) {
                            ex += "q 0.35 w 0 0 0 RG " + num(x1) + " " + num(y1) + " m " +
                                  num(x2) + " " + num(y2) + " l S Q\n";
                        };
                        line(0, 0, m, 0); line(0, 0, 0, m);
                        line(W, 0, W - m, 0); line(W, 0, W, m);
                        line(0, H, m, H); line(0, H, 0, H - m);
                        line(W, H, W - m, H); line(W, H, W, H - m);
                    }
                    extra.append(ex);
                }
            }
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("poster %1x%2").arg(cols).arg(rows));
        if (!composeCustom(srcPath, QByteArray(), places, sheets, dst, extra, &err)) {
            r.message = QStringLiteral("Poster failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 page(s) → %2 tile sheets (%3×%4, %5%).")
                        .arg(sel.size()).arg(sheets.size()).arg(cols).arg(rows)
                        .arg(int(scale * 100));
        r.info.insert("sheets", sheets.size());
        return r;
    }

    // ── 2. Divide page ─────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Divide)) {
        const int cols = qBound(1, pInt(params, "cols", 2), 6);
        const int rows = qBound(1, pInt(params, "rows", 1), 6);
        const QList<int> sel = pagesParam(params, n);
        QVector<Place> places;
        QVector<QSizeF> sheets;
        for (int idx : sel) {
            if (stop()) return aborted();
            const PageBox& b = boxes[idx];
            const double vw = visW(b), vh = visH(b);
            const double cw = vw / cols, ch = vh / rows;
            for (int rr = 0; rr < rows; ++rr) {
                for (int cc = 0; cc < cols; ++cc) {
                    Place p;
                    p.page = idx;
                    p.sheet = sheets.size();
                    p.w = cw;
                    p.h = ch;
                    p.ox = cc * cw;
                    p.oy = vh - (rr + 1) * ch;
                    p.sw = cw;
                    p.sh = ch;
                    places.append(p);
                    sheets.append(QSizeF(cw, ch));
                }
            }
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("divided %1x%2").arg(cols).arg(rows));
        if (!composeCustom(srcPath, QByteArray(), places, sheets, dst, {}, &err)) {
            r.message = QStringLiteral("Divide failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 page(s) → %2 pages (%3 column(s) × %4 row(s)).")
                        .arg(sel.size()).arg(sheets.size()).arg(cols).arg(rows);
        return r;
    }

    // ── 3. Combine to single page ──────────────────────────────────────────
    if (opId == QLatin1String(op::Combine)) {
        const QString layout = pStr(params, "layout", QStringLiteral("grid")).toLower();
        const double gap = qMax(0.0, pDouble(params, "gap", 8));
        const double maxSide = qMax(200.0, pDouble(params, "maxSide", 14400));
        QVector<double> vw(n), vh(n);
        double maxW = 1, maxH = 1, sumH = 0, sumW = 0;
        for (int i = 0; i < n; ++i) {
            vw[i] = visW(boxes[i]);
            vh[i] = visH(boxes[i]);
            maxW = qMax(maxW, vw[i]);
            maxH = qMax(maxH, vh[i]);
            sumH += vh[i];
            sumW += vw[i];
        }
        QVector<Place> places;
        QSizeF sheet;
        if (layout == QLatin1String("vertical")) {
            sheet = QSizeF(maxW, sumH + gap * (n - 1));
            double s = qMin(1.0, maxSide / qMax(sheet.width(), sheet.height()));
            sheet *= s;
            double y = sheet.height();
            for (int i = 0; i < n; ++i) {
                Place p;
                p.page = i;
                p.w = vw[i] * s;
                p.h = vh[i] * s;
                p.x = (sheet.width() - p.w) / 2.0;
                y -= p.h;
                p.y = y;
                y -= gap * s;
                places.append(p);
            }
        } else if (layout == QLatin1String("horizontal")) {
            sheet = QSizeF(sumW + gap * (n - 1), maxH);
            double s = qMin(1.0, maxSide / qMax(sheet.width(), sheet.height()));
            sheet *= s;
            double x = 0;
            for (int i = 0; i < n; ++i) {
                Place p;
                p.page = i;
                p.w = vw[i] * s;
                p.h = vh[i] * s;
                p.x = x;
                p.y = (sheet.height() - p.h) / 2.0;
                x += p.w + gap * s;
                places.append(p);
            }
        } else {
            int cols = pInt(params, "columns", 0);
            if (cols <= 0) cols = int(std::ceil(std::sqrt(double(n))));
            cols = qBound(1, cols, 50);
            const int rows = (n + cols - 1) / cols;
            sheet = QSizeF(cols * maxW + gap * (cols - 1), rows * maxH + gap * (rows - 1));
            double s = qMin(1.0, maxSide / qMax(sheet.width(), sheet.height()));
            sheet *= s;
            for (int i = 0; i < n; ++i) {
                const int c = i % cols, rr = i / cols;
                Place p;
                p.page = i;
                p.w = vw[i] * s;
                p.h = vh[i] * s;
                p.x = c * (maxW + gap) * s + (maxW - vw[i]) * s / 2.0;
                p.y = sheet.height() - (rr + 1) * (maxH + gap) * s + (maxH - vh[i]) * s / 2.0;
                places.append(p);
            }
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("combined"));
        QVector<QSizeF> sheets{sheet};
        if (!composeCustom(srcPath, QByteArray(), places, sheets, dst, {}, &err)) {
            r.message = QStringLiteral("Combine failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 pages on one %2 × %3 pt sheet.")
                        .arg(n).arg(int(sheet.width())).arg(int(sheet.height()));
        r.info.insert("sheetW", sheet.width());
        r.info.insert("sheetH", sheet.height());
        return r;
    }

    // ── 4. Fix page size ───────────────────────────────────────────────────
    if (opId == QLatin1String(op::FixSize)) {
        const QString paper = pStr(params, "paper", QStringLiteral("A4"));
        const QString orient = pStr(params, "orientation", QStringLiteral("auto")).toLower();
        const double margin = qMax(0.0, pDouble(params, "margin", 0));
        const bool stretch = pStr(params, "mode", QStringLiteral("fit")).toLower() == QLatin1String("stretch");
        int landscapeCount = 0;
        for (int i = 0; i < n; ++i) if (visW(boxes[i]) > visH(boxes[i])) ++landscapeCount;
        bool land = landscapeCount * 2 > n;
        if (orient == QLatin1String("portrait")) land = false;
        else if (orient == QLatin1String("landscape")) land = true;
        const QSizeF target = paperSize(paper, land);
        if (target.width() <= 2 * margin || target.height() <= 2 * margin) {
            r.message = QStringLiteral("The margin is larger than the chosen paper.");
            return r;
        }
        QVector<Place> places;
        QVector<QSizeF> sheets;
        for (int i = 0; i < n; ++i) {
            if (stop()) return aborted();
            const double availW = target.width() - 2 * margin;
            const double availH = target.height() - 2 * margin;
            const double sx = availW / qMax(1.0, visW(boxes[i]));
            const double sy = availH / qMax(1.0, visH(boxes[i]));
            const double s = stretch ? 1.0 : qMin(sx, sy);
            Place p;
            p.page = i;
            p.sheet = i;
            p.w = visW(boxes[i]) * (stretch ? sx : s);
            p.h = visH(boxes[i]) * (stretch ? sy : s);
            p.x = (target.width() - p.w) / 2.0;
            p.y = (target.height() - p.h) / 2.0;
            places.append(p);
            sheets.append(target);
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("fixed %1").arg(paper));
        if (!composeCustom(srcPath, QByteArray(), places, sheets, dst, {}, &err)) {
            r.message = QStringLiteral("Fix page size failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 pages set to %2 %3 (%4 × %5 pt).")
                        .arg(n).arg(paper, land ? QStringLiteral("landscape") : QStringLiteral("portrait"))
                        .arg(int(target.width())).arg(int(target.height()));
        return r;
    }

    // ── 5. Page dimensions ─────────────────────────────────────────────────
    if (opId == QLatin1String(op::Dimensions)) {
        const QString unit = pStr(params, "unit", QStringLiteral("mm")).toLower();
        const QList<int> sel = pagesParam(params, n);
        const double f = unit == QLatin1String("in") ? 1.0 / 72.0
                        : (unit == QLatin1String("pt") ? 1.0 : 25.4 / 72.0);
        const QString un = unit == QLatin1String("in") ? QStringLiteral("in")
                          : (unit == QLatin1String("pt") ? QStringLiteral("pt") : QStringLiteral("mm"));
        QString csv = QStringLiteral("page,width_pt,height_pt,width_%1,height_%1,rotate,paper\n").arg(un);
        QString rep = QStringLiteral("Page   Width×Height (%1)      Rotate  Paper\n").arg(un);
        QMap<QString, int> sizes;
        for (int idx : sel) {
            const PageBox& b = boxes[idx];
            const double w = visW(b), h = visH(b);
            csv += QStringLiteral("%1,%2,%3,%4,%5,%6,%7\n")
                       .arg(idx + 1).arg(w, 0, 'f', 2).arg(h, 0, 'f', 2)
                       .arg(w * f, 0, 'f', 1).arg(h * f, 0, 'f', 1)
                       .arg(b.rot * 90).arg(paperName(w, h));
            if (rep.count(QLatin1Char('\n')) < 45)
                rep += QStringLiteral("%1     %2 × %3 %4          %5°     %6\n")
                           .arg(idx + 1, 4)
                           .arg(w * f, 0, 'f', 1).arg(h * f, 0, 'f', 1).arg(un)
                           .arg(b.rot * 90).arg(paperName(w, h));
            sizes[paperName(w, h)]++;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("page dimensions"), QStringLiteral("csv"));
        QSaveFile sf(dst);
        if (!sf.open(QIODevice::WriteOnly)) {
            r.message = QStringLiteral("Cannot write the report.");
            return r;
        }
        sf.write(csv.toUtf8());
        if (!sf.commit()) {
            r.message = QStringLiteral("Cannot write the report.");
            return r;
        }
        QStringList kinds;
        for (auto it = sizes.constBegin(); it != sizes.constEnd(); ++it)
            kinds << QStringLiteral("%1×%2").arg(it.key()).arg(it.value());
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 page(s): %2.").arg(sel.size()).arg(kinds.join(QStringLiteral(", ")));
        r.info.insert("report", rep);
        return r;
    }

    // ── 6. Stamp ───────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Stamp)) {
        const QString style = pStr(params, "style", QStringLiteral("APPROVED"));
        const QString text = pStr(params, "text", style).trimmed().isEmpty() ? style
                                                                            : pStr(params, "text", style).trimmed();
        const QString colorName = pStr(params, "color", QStringLiteral("red")).toLower();
        QColor col(200, 30, 30);
        if (colorName == QLatin1String("blue"))  col = QColor(20, 70, 160);
        if (colorName == QLatin1String("green")) col = QColor(20, 120, 60);
        if (colorName == QLatin1String("black")) col = QColor(20, 20, 20);
        const double size = qBound(6.0, pDouble(params, "size", 22), 120.0);
        const bool date = pBool(params, "date", true);
        const bool border = pBool(params, "border", true);
        const QString image = pStr(params, "image");
        const QList<int> sel = pagesParam(params, n);
        const double margin = qMax(4.0, pDouble(params, "margin", 36));
        const QString pos = pStr(params, "position", QStringLiteral("bottom-right"));
        auto anchor = [&](double vw, double vh, double bw, double bh, double* x, double* y) {
            const QString k = pos.toLower();
            *x = k.contains(QLatin1String("left")) ? margin
               : k.contains(QLatin1String("right")) ? vw - margin - bw
                                                    : (vw - bw) / 2.0;
            *y = k.contains(QLatin1String("top")) ? margin
               : k.contains(QLatin1String("middle")) ? (vh - bh) / 2.0
                                                     : vh - margin - bh;
        };
        QVector<QList<Mark>> perPage(n);
        const QString dateStr = QDate::currentDate().toString(QStringLiteral("dd MMM yyyy")).toUpper();
        for (int idx : sel) {
            const double vw = visW(boxes[idx]), vh = visH(boxes[idx]);
            if (!image.isEmpty()) {
                QImage img(image);
                if (img.isNull()) { r.message = QStringLiteral("Cannot read the stamp image."); return r; }
                const double w = qBound(20.0, pDouble(params, "width", 30) / 100.0 * vw, vw * 0.9);
                const double h = w * double(img.height()) / double(qMax(1, img.width()));
                Mark m;
                m.kind = Mark::Image;
                m.image = image;
                m.w = w;
                m.h = h;
                anchor(vw, vh, w, h, &m.x, &m.y);
                perPage[idx].append(m);
                if (date) {
                    Mark t;
                    t.kind = Mark::Text;
                    t.text = dateStr;
                    t.size = qMax(7.0, size * 0.45);
                    t.color = col;
                    t.x = m.x;
                    t.y = m.y + h + 4;
                    perPage[idx].append(t);
                }
                continue;
            }
            const double tw = textWidth(text, size);
            const double bw = tw + size * 1.6;
            const double bh = size * (date ? 2.5 : 1.9);
            Mark box;
            box.kind = Mark::Rect;
            box.w = bw;
            box.h = bh;
            anchor(vw, vh, bw, bh, &box.x, &box.y);
            box.color = col;
            box.strokeW = border ? qMax(1.0, size * 0.09) : 0.0;
            box.filled = false;
            perPage[idx].append(box);

            Mark t;
            t.kind = Mark::Text;
            t.text = text;
            t.size = size;
            t.color = col;
            t.x = box.x + (bw - tw) / 2.0;
            t.y = box.y + bh * 0.22;
            perPage[idx].append(t);
            if (date) {
                Mark d;
                d.kind = Mark::Text;
                d.text = dateStr;
                d.size = qMax(6.0, size * 0.42);
                d.color = col;
                const double dw = textWidth(dateStr, d.size);
                d.x = box.x + (bw - dw) / 2.0;
                d.y = box.y + bh * 0.66;
                perPage[idx].append(d);
            }
        }
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt3-stamp.pdf"));
        if (!buildMarksPdf(ov, boxes, perPage, &err)) {
            r.message = QStringLiteral("Stamp failed: %1").arg(err);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("stamped"));
        const bool ok = applyOverlay(srcPath, ov, dst, QByteArray(), &err);
        QFile::remove(ov);
        if (!ok) {
            r.message = QStringLiteral("Stamp failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Stamped “%1” on %2 page(s).").arg(text).arg(sel.size());
        return r;
    }

    // ── 7. Table of contents ───────────────────────────────────────────────
    if (opId == QLatin1String(op::Toc)) {
        const QString source = pStr(params, "source", QStringLiteral("bookmarks")).toLower();
        const QString title = pStr(params, "title", QStringLiteral("Contents"));
        const double fontSize = qBound(7.0, pDouble(params, "size", 11), 24.0);
        const int maxEntries = qBound(1, pInt(params, "maxEntries", 250), 2000);
        const bool links = pBool(params, "links", true);

        QVector<Bookmark> entries = readBookmarks(srcPath);
        if (source == QLatin1String("firstline") || entries.isEmpty()) {
            entries.clear();
            PdfDocument::libAddRef();
            QFile f(srcPath);
            if (f.open(QIODevice::ReadOnly)) {
                const QByteArray bytes = f.readAll();
                f.close();
                QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
                FPDF_DOCUMENT doc = FPDF_LoadMemDocument(bytes.constData(), int(bytes.size()), nullptr);
                if (doc) {
                    for (int i = 0; i < n && i < maxEntries; ++i) {
                        if (stop()) { FPDF_CloseDocument(doc); PdfDocument::libRelease(); return aborted(); }
                        FPDF_PAGE page = FPDF_LoadPage(doc, i);
                        if (!page) continue;
                        QString line = headingLineOf(page);
                        if (line.isEmpty()) line = firstLineOf(pageText(page));
                        FPDF_ClosePage(page);
                        if (!line.isEmpty()) entries.append(Bookmark{line, i + 1, 0});
                    }
                    FPDF_CloseDocument(doc);
                }
            }
            PdfDocument::libRelease();
        }
        if (entries.isEmpty()) {
            r.message = QStringLiteral("No headings were found — add bookmarks first or choose “first line of each page”.");
            return r;
        }
        if (entries.size() > maxEntries) entries = entries.mid(0, maxEntries);

        const QSizeF A4 = paperSize(QStringLiteral("A4"), false);
        const double marginX = 56, marginTop = 64, lineH = fontSize * 1.75;
        const int perPage = qMax(1, int((A4.height() - marginTop - 56) / lineH));
        const int tocPages = (entries.size() + perPage - 1) / perPage;

        QVector<QImage> unused;
        QVector<QSizeF> sizes;
        for (int i = 0; i < tocPages; ++i) sizes.append(A4);
        QVector<QList<Mark>> marks(tocPages);
        struct LinkBox { int tocPage; double x, y, w, h; int targetPage; };
        QVector<LinkBox> linkBoxes;

        {
            Mark head;
            head.kind = Mark::Text;
            head.text = title;
            head.size = fontSize * 1.7;
            head.color = QColor(20, 20, 20);
            head.x = marginX;
            head.y = 40;
            marks[0].append(head);
        }
        for (int i = 0; i < entries.size(); ++i) {
            const int tp = i / perPage;
            const int row = i % perPage;
            const double y = marginTop + row * lineH;
            const Bookmark& b = entries[i];
            const double indent = marginX + qMin(3, b.level) * 14.0;
            QString t = b.title.simplified();
            const double maxW = A4.width() - indent - 96;
            while (t.size() > 3 && textWidth(t, fontSize) > maxW) t.chop(1);
            if (t != b.title.simplified()) t += QLatin1String("…");
            Mark m;
            m.kind = Mark::Text;
            m.text = t;
            m.size = fontSize;
            m.color = QColor(30, 30, 30);
            m.x = indent;
            m.y = y;
            marks[tp].append(m);

            const QString pg = QString::number(b.page);
            Mark pn;
            pn.kind = Mark::Text;
            pn.text = pg;
            pn.size = fontSize;
            pn.color = QColor(30, 30, 30);
            pn.x = A4.width() - marginX - textWidth(pg, fontSize);
            pn.y = y;
            marks[tp].append(pn);

            LinkBox lb;
            lb.tocPage = tp;
            lb.x = indent - 2;
            lb.y = A4.height() - y - fontSize * 1.2;
            lb.w = A4.width() - marginX - indent;
            lb.h = lineH;
            lb.targetPage = b.page;
            linkBoxes.append(lb);
        }

        const QString tocPdf = QDir(outDir).filePath(stem + QStringLiteral(".trt3-toc.pdf"));
        if (!buildMarksPdf(tocPdf, QVector<PageBox>(tocPages, PageBox{A4.width(), A4.height(), 0, 0,
                                                                     A4.width(), A4.height(), 0}),
                           marks, &err)) {
            r.message = QStringLiteral("Table of contents failed: %1").arg(err);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("with contents"));
        {
            QPDF toc;
            QPDF src;
            QString e;
            if (!openPdf(toc, tocPdf, QByteArray(), &e) || !openPdf(src, srcPath, QByteArray(), &e)) {
                r.message = QStringLiteral("Table of contents failed: %1").arg(e);
                return r;
            }
            try {
                QPDF out;
                out.emptyPDF();
                auto tp = QPDFPageDocumentHelper(toc).getAllPages();
                auto sp = QPDFPageDocumentHelper(src).getAllPages();
                for (auto& ph : tp) out.addPage(ph.getObjectHandle(), false);
                for (auto& ph : sp) out.addPage(ph.getObjectHandle(), false);
                auto op = QPDFPageDocumentHelper(out).getAllPages();
                if (links) {
                    for (const LinkBox& lb : linkBoxes) {
                        if (lb.tocPage < 0 || lb.tocPage >= int(op.size())) continue;
                        const int target = tocPages + lb.targetPage - 1;   // bù số trang TOC
                        if (target < 0 || target >= int(op.size())) continue;
                        QPDFObjectHandle page = op[size_t(lb.tocPage)].getObjectHandle();
                        QPDFObjectHandle annot = QPDFObjectHandle::newDictionary();
                        annot.replaceKey("/Type", QPDFObjectHandle::newName("/Annot"));
                        annot.replaceKey("/Subtype", QPDFObjectHandle::newName("/Link"));
                        annot.replaceKey("/Rect", QPDFObjectHandle::newFromRectangle(
                            QPDFObjectHandle::Rectangle(lb.x, lb.y, lb.x + lb.w, lb.y + lb.h)));
                        annot.replaceKey("/Border", QPDFObjectHandle::newArray());
                        QPDFObjectHandle dest = QPDFObjectHandle::newArray();
                        dest.appendItem(op[size_t(target)].getObjectHandle());
                        dest.appendItem(QPDFObjectHandle::newName("/Fit"));
                        annot.replaceKey("/Dest", dest);
                        QPDFObjectHandle arr = page.getKey("/Annots");
                        if (!arr.isArray()) arr = QPDFObjectHandle::newArray();
                        arr.appendItem(out.makeIndirectObject(annot));
                        page.replaceKey("/Annots", arr);
                    }
                }
                if (!writePdf(out, dst, &e)) {
                    r.message = QStringLiteral("Table of contents failed: %1").arg(e);
                    return r;
                }
            } catch (const std::exception& ex) {
                r.message = QStringLiteral("Table of contents failed: %1").arg(u8(ex.what()));
                return r;
            }
        }
        QFile::remove(tocPdf);
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Contents: %1 entries on %2 page(s), added before page 1.")
                        .arg(entries.size()).arg(tocPages);
        r.info.insert("entries", entries.size());
        return r;
    }

    // ── 8. Sanitize ────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Sanitize)) {
        const bool rmJs = pBool(params, "removeJs", true);
        const bool rmEmb = pBool(params, "removeEmbedded", true);
        const bool rmXmp = pBool(params, "removeXmp", true);
        const bool clearInfo = pBool(params, "clearInfo", false);
        const bool rmAnnots = pBool(params, "removeAnnotActions", true);
        QPDF pdf;
        if (!openPdf(pdf, srcPath, QByteArray(), &err)) { r.message = err; return r; }
        int js = 0, actions = 0, emb = 0, xmp = 0, annots = 0, metaKeys = 0;
        try {
            QPDFObjectHandle root = pdf.getRoot();
            auto dropKey = [&](QPDFObjectHandle d, const char* k) {
                if (d.isDictionary() && d.getKey(k).isInitialized() && !d.getKey(k).isNull()) {
                    d.removeKey(k);
                    return true;
                }
                return false;
            };
            if (rmJs) {
                if (dropKey(root, "/OpenAction")) ++actions;
                if (dropKey(root, "/AA")) ++actions;
                QPDFObjectHandle names = root.getKey("/Names");
                if (names.isDictionary()) {
                    if (dropKey(names, "/JavaScript")) ++js;
                    if (rmEmb && dropKey(names, "/EmbeddedFiles")) ++emb;
                    if (names.getKeys().empty()) root.removeKey("/Names");
                }
            }
            if (rmEmb) {
                if (dropKey(root, "/AF")) ++emb;
                QPDFObjectHandle names = root.getKey("/Names");
                if (names.isDictionary() && dropKey(names, "/EmbeddedFiles")) ++emb;
            }
            if (rmXmp && dropKey(root, "/Metadata")) ++xmp;
            if (dropKey(root, "/PieceInfo")) ++metaKeys;
            QPDFObjectHandle acro = root.getKey("/AcroForm");
            if (acro.isDictionary()) {
                if (dropKey(acro, "/XFA")) ++xmp;
                if (rmJs && dropKey(acro, "/NeedAppearances")) { /* không phải JS, giữ */ }
            }
            for (QPDFObjectHandle obj : pdf.getAllObjects()) {
                if (!obj.isDictionary()) continue;
                if (rmJs) {
                    if (dropKey(obj, "/JS")) ++js;
                    if (dropKey(obj, "/JavaScript")) ++js;
                    if (dropKey(obj, "/AA")) ++actions;
                    QPDFObjectHandle a = obj.getKey("/A");
                    if (isJsAction(a)) { obj.removeKey("/A"); ++actions; }
                }
            }
            if (rmAnnots) {
                auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
                for (auto& ph : pages) {
                    QPDFObjectHandle page = ph.getObjectHandle();
                    QPDFObjectHandle arr = page.getKey("/Annots");
                    if (!arr.isArray()) continue;
                    QPDFObjectHandle keep = QPDFObjectHandle::newArray();
                    bool changed = false;
                    for (int i = 0; i < arr.getArrayNItems(); ++i) {
                        QPDFObjectHandle a = arr.getArrayItem(i);
                        bool bad = false;
                        if (a.isDictionary()) {
                            if (isJsAction(a.getKey("/A"))) bad = true;
                            if (a.getKey("/AA").isDictionary()) bad = true;
                            if (a.getKey("/JS").isInitialized()) bad = true;
                        }
                        if (bad) { ++annots; changed = true; }
                        else keep.appendItem(a);
                    }
                    if (changed) page.replaceKey("/Annots", keep);
                }
            }
            if (clearInfo && dropKey(pdf.getTrailer(), "/Info")) ++metaKeys;
            const QString dst = uniqueOut(outDir, stem, QStringLiteral("sanitized"));
            if (!writePdf(pdf, dst, &err)) { r.message = err; return r; }
            r.ok = true;
            r.outputs << dst;
            r.message = QStringLiteral("Removed %1 script(s), %2 action(s), %3 embedded item(s), "
                                       "%4 metadata block(s), %5 annotation(s).")
                           .arg(js).arg(actions).arg(emb).arg(xmp + metaKeys).arg(annots);
            r.info.insert("js", js);
            r.info.insert("actions", actions);
            r.info.insert("embedded", emb);
            r.info.insert("metadata", xmp + metaKeys);
            r.info.insert("annots", annots);
            return r;
        } catch (const std::exception& ex) {
            r.message = QStringLiteral("Sanitize failed: %1").arg(u8(ex.what()));
            return r;
        }
    }

    // ── 9. Chèn ảnh chữ ký ─────────────────────────────────────────────────
    if (opId == QLatin1String(op::SignImage)) {
        const QString image = pStr(params, "image");
        if (image.isEmpty() || !QFile::exists(image)) {
            r.message = QStringLiteral("Choose a signature image first.");
            return r;
        }
        QImage img(image);
        if (img.isNull()) { r.message = QStringLiteral("Cannot read the image."); return r; }
        const QList<int> sel = pagesParam(params, n);
        const QString pos = pStr(params, "position", QStringLiteral("bottom-right"));
        const QString name = pStr(params, "name");
        const bool date = pBool(params, "date", true);
        const double margin = qMax(4.0, pDouble(params, "margin", 48));
        QVector<QList<Mark>> perPage(n);
        for (int idx : sel) {
            const double vw = visW(boxes[idx]), vh = visH(boxes[idx]);
            double w = qBound(20.0, pDouble(params, "width", 28) / 100.0 * vw, vw * 0.8);
            double h = w * double(img.height()) / double(qMax(1, img.width()));
            double x = pos.contains(QLatin1String("left")) ? margin
                     : pos.contains(QLatin1String("right")) ? vw - margin - w
                                                            : (vw - w) / 2.0;
            double y = pos.contains(QLatin1String("top")) ? margin
                     : pos.contains(QLatin1String("middle")) ? (vh - h) / 2.0
                                                             : vh - margin - h;
            Mark m;
            m.kind = Mark::Image;
            m.image = image;
            m.x = x; m.y = y; m.w = w; m.h = h;
            perPage[idx].append(m);
            double ty = y + h + 4;
            if (!name.trimmed().isEmpty()) {
                Mark t;
                t.kind = Mark::Text;
                t.text = name.trimmed();
                t.size = 10;
                t.color = QColor(30, 30, 30);
                t.x = x;
                t.y = ty;
                perPage[idx].append(t);
                ty += 14;
            }
            if (date) {
                Mark t;
                t.kind = Mark::Text;
                t.text = QStringLiteral("Signed %1")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("dd MMM yyyy HH:mm")));
                t.size = 9;
                t.color = QColor(60, 60, 60);
                t.x = x;
                t.y = ty;
                perPage[idx].append(t);
            }
        }
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt3-sign.pdf"));
        if (!buildMarksPdf(ov, boxes, perPage, &err)) {
            r.message = QStringLiteral("Signature failed: %1").arg(err);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("signed image"));
        const bool ok = applyOverlay(srcPath, ov, dst, QByteArray(), &err);
        QFile::remove(ov);
        if (!ok) { r.message = QStringLiteral("Signature failed: %1").arg(err); return r; }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Signature image placed on %1 page(s).").arg(sel.size());
        return r;
    }

    // ── 10. Deskew ─────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Deskew) || opId == QLatin1String(op::Denoise) ||
        opId == QLatin1String(op::ScanEffect)) {
        QString why;
        if (!imageToolsAvailable(&why)) { r.message = why; return r; }
        const int dpi = qBound(100, pInt(params, "dpi", 200), 400);
        const QList<int> sel = pagesParam(params, n);
        QVector<QImage> imgs;
        QVector<QSizeF> sizes;
        QVector<QString> notes;
        for (int idx : sel) {
            if (stop()) return aborted();
            QImage src = pdfcmp::renderPage(srcPath, idx, dpi);
            if (src.isNull()) continue;
            QImage outImg = src;
            QString note;
            if (opId == QLatin1String(op::Deskew)) {
                const double maxAngle = qBound(1.0, pDouble(params, "maxAngle", 15), 45.0);
#ifdef FELIXPDF_ENABLE_OCR
                QImage g = src.convertToFormat(QImage::Format_Grayscale8);
                PIX* pix = pixCreate(g.width(), g.height(), 8);
                for (int y = 0; y < g.height(); ++y)
                    memcpy(pixGetData(pix) + size_t(y) * size_t(pixGetWpl(pix)),
                           g.constScanLine(y), size_t(g.width()));
                PIX* bin = pixConvertTo1(pix, 128);
                l_float32 angle = 0, conf = 0;
                if (bin && pixFindSkew(bin, &angle, &conf) == 0 && conf > 0.5 &&
                    std::fabs(double(angle)) <= maxAngle && std::fabs(double(angle)) > 0.05) {
                    PIX* rot = pixRotate(pix, -qDegreesToRadians(double(angle)), L_ROTATE_AREA_MAP,
                                         L_BRING_IN_WHITE, g.width(), g.height());
                    if (rot) {
                        QImage g2(pixGetWidth(rot), pixGetHeight(rot), QImage::Format_Grayscale8);
                        for (int y = 0; y < g2.height(); ++y)
                            memcpy(g2.scanLine(y), pixGetData(rot) + size_t(y) * size_t(pixGetWpl(rot)),
                                   size_t(g2.width()));
                        outImg = g2.copy();
                        note = QStringLiteral("%1°").arg(double(angle), 0, 'f', 2);
                        pixDestroy(&rot);
                    }
                } else {
                    outImg = g;
                    note = QStringLiteral("0.00°");
                }
                if (bin) pixDestroy(&bin);
                if (pix) pixDestroy(&pix);
#else
                note = QStringLiteral("no Leptonica");
#endif
            } else if (opId == QLatin1String(op::Denoise)) {
                const QString mode = pStr(params, "mode", QStringLiteral("sauvola")).toLower();
#ifdef FELIXPDF_ENABLE_OCR
                QImage g = src.convertToFormat(QImage::Format_Grayscale8);
                // Trang nền tối (bìa màu, bản vẽ nền đen): đảo cực tính để kết
                // quả vẫn là "mực đen trên giấy trắng" thay vì một khối đen.
                {
                    quint64 sum = 0; quint64 cnt = 0;
                    for (int y = 0; y < g.height(); y += 7) {
                        const uchar* l = g.constScanLine(y);
                        for (int x = 0; x < g.width(); x += 7) { sum += l[x]; ++cnt; }
                    }
                    if (cnt && sum / cnt < 110) g.invertPixels();
                }
                PIX* pix = pixCreate(g.width(), g.height(), 8);
                for (int y = 0; y < g.height(); ++y)
                    memcpy(pixGetData(pix) + size_t(y) * size_t(pixGetWpl(pix)),
                           g.constScanLine(y), size_t(g.width()));
                PIX* work = pix;
                PIX* med = nullptr;
                if (mode == QLatin1String("denoise")) {
                    med = pixMedianFilter(pix, 3, 3);
                    if (med) work = med;
                }
                PIX* out1 = nullptr;
                if (mode == QLatin1String("otsu")) {
                    PIX* th = nullptr;
                    pixOtsuAdaptiveThreshold(work, 200, 200, 0, 0, 0.1f, &th, &out1);
                    if (th) pixDestroy(&th);
                } else {
                    PIX *m = nullptr, *sd = nullptr, *th = nullptr;
                    pixSauvolaBinarize(work, qMax(7, pixGetWidth(work) / 100), 0.34f, 1, &m, &sd, &th, &out1);
                    if (m) pixDestroy(&m);
                    if (sd) pixDestroy(&sd);
                    if (th) pixDestroy(&th);
                }
                if (out1) {
                    PIX* g8 = pixConvertTo8(out1, 0);
                    if (g8) {
                        QImage g2(pixGetWidth(g8), pixGetHeight(g8), QImage::Format_Grayscale8);
                        for (int y = 0; y < g2.height(); ++y)
                            memcpy(g2.scanLine(y), pixGetData(g8) + size_t(y) * size_t(pixGetWpl(g8)),
                                   size_t(g2.width()));
                        outImg = g2.copy();
                        pixDestroy(&g8);
                    }
                    pixDestroy(&out1);
                }
                if (med) pixDestroy(&med);
                if (pix) pixDestroy(&pix);
                note = mode;
#else
                note = QStringLiteral("no Leptonica");
#endif
            } else {
                // Scanner effect: giấy trắng hơi xám + tương phản + nhiễu nhẹ
                // + vignette + nghiêng rất nhỏ. Xoay trên khung CÙNG kích thước
                // trang (nền giấy trắng) để không đổi khổ và không lộ góc đen.
                const int strength = qBound(0, pInt(params, "strength", 55), 100);
                const double angle = pDouble(params, "tilt", 0.25);
                QImage g(src.size(), QImage::Format_Grayscale8);
                g.fill(252);
                {
                    const QImage s = src.convertToFormat(QImage::Format_Grayscale8);
                    QPainter p(&g);
                    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    p.translate(g.width() / 2.0, g.height() / 2.0);
                    p.rotate(angle);
                    p.drawImage(QPointF(-s.width() / 2.0, -s.height() / 2.0), s);
                    p.end();
                }
                const int noise = qBound(0, pInt(params, "noise", 6), 40);
                // Hạt nhiễu tần số THẤP (sinh ở 1/3 kích thước rồi phóng lên):
                // trông như hạt giấy/máy scan mà vẫn nén tốt — nhiễu từng điểm
                // ảnh làm tệp phình gấp hàng chục lần.
                QImage grain(qMax(1, g.width() / 3), qMax(1, g.height() / 3),
                             QImage::Format_Grayscale8);
                quint32 seed = 0x9E3779B9u;
                for (int y = 0; y < grain.height(); ++y) {
                    uchar* gl = grain.scanLine(y);
                    for (int x = 0; x < grain.width(); ++x) {
                        seed = seed * 1664525u + 1013904223u;
                        gl[x] = uchar((seed >> 16) & 0xFF);
                    }
                }
                grain = grain.scaled(g.width(), g.height(), Qt::IgnoreAspectRatio,
                                     Qt::SmoothTransformation);
                for (int y = 0; y < g.height(); ++y) {
                    uchar* line = g.scanLine(y);
                    const uchar* gl = grain.constScanLine(y);
                    for (int x = 0; x < g.width(); ++x) {
                        int v = line[x];
                        v = int((v - 128) * (0.85 + strength / 250.0) + 128);
                        v += (int(gl[x]) - 128) * noise / 40;
                        line[x] = uchar(qBound(0, v, 255));
                    }
                }
                QPainter p(&g);
                QRadialGradient rg(g.width() / 2.0, g.height() / 2.0,
                                   qMax(g.width(), g.height()) * 0.72);
                rg.setColorAt(0.60, QColor(255, 255, 255, 0));
                rg.setColorAt(1.0, QColor(0, 0, 0, 55));
                p.fillRect(g.rect(), rg);
                p.end();
                outImg = g;
                note = QStringLiteral("tilt %1°").arg(angle, 0, 'f', 2);
            }
            imgs.append(outImg);
            sizes.append(QSizeF(visW(boxes[idx]), visH(boxes[idx])));
            notes.append(QStringLiteral("p%1 %2").arg(idx + 1).arg(note));
        }
        if (imgs.isEmpty()) { r.message = QStringLiteral("No page could be processed."); return r; }
        const QString suffix = opId == QLatin1String(op::Deskew) ? QStringLiteral("deskewed")
                             : opId == QLatin1String(op::Denoise) ? QStringLiteral("clean scan")
                                                                  : QStringLiteral("scanned look");
        const QString dst = uniqueOut(outDir, stem, suffix);
        // "Scanner effect" là ảnh nhiều tông ⇒ ghi JPEG cho nhẹ; deskew/denoise
        // là nét vẽ/nhị phân ⇒ Flate giữ nét và còn nhỏ hơn.
        const bool jpeg = opId == QLatin1String(op::ScanEffect);
        const bool wrote = jpeg ? imagesToPdfJpeg(imgs, sizes, dst, 80, &err)
                                : imagesToPdfPdfium(imgs, sizes, dst, &err);
        if (!wrote) {
            r.message = QStringLiteral("Write failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 page(s) processed at %2 dpi.").arg(imgs.size()).arg(dpi);
        r.info.insert("report", notes.join(QStringLiteral("\n")));
        return r;
    }

    // ── 11. Verify OCR ─────────────────────────────────────────────────────
    if (opId == QLatin1String(op::VerifyOcr)) {
        QString why;
        if (!OcrEngine::available(&why)) { r.message = why; return r; }
        const QString langs = pStr(params, "langs", QStringLiteral("vie+eng"));
        const int dpi = qBound(150, pInt(params, "dpi", 300), 400);
        const double minConf = qBound(0.0, pDouble(params, "minConf", 70), 100.0);
        const QList<int> sel = pagesParam(params, n);
        QFile csv(QDir(outDir).filePath(stem + QStringLiteral(" (OCR confidence).csv")));
        if (!csv.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            r.message = QStringLiteral("Cannot write the report.");
            return r;
        }
        QTextStream cs(&csv);
        cs.setEncoding(QStringConverter::Utf8);
        cs << "page,confidence,word,left_pt,bottom_pt,width_pt,height_pt\n";
        int totalWords = 0, lowWords = 0;
        double sumConf = 0;
        QStringList shots;
        QStringList worst;
        for (int idx : sel) {
            if (stop()) { csv.close(); return aborted(); }
            QImage pageImg = pdfcmp::renderPage(srcPath, idx, 110);
            QVector<OcrWord> words;
            {
                PdfDocument::libAddRef();
                QFile f(srcPath);
                if (f.open(QIODevice::ReadOnly)) {
                    const QByteArray bytes = f.readAll();
                    f.close();
                    FPDF_DOCUMENT doc = nullptr;
                    {
                        // Chỉ giữ khoá trong lúc NẠP; recognizePage tự khoá từng
                        // lời gọi PDFium — giữ khoá bao ngoài sẽ tự deadlock.
                        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
                        doc = FPDF_LoadMemDocument(bytes.constData(), int(bytes.size()), nullptr);
                    }
                    if (doc) {
                        words = OcrEngine::recognizePage(doc, idx, langs, dpi, nullptr, 0.0f);
                        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
                        FPDF_CloseDocument(doc);
                    }
                }
                PdfDocument::libRelease();
            }
            QPainter p(&pageImg);
            const double k = 110.0 / 72.0;
            int pageLow = 0;
            for (const OcrWord& w : words) {
                totalWords++;
                sumConf += w.conf;
                cs << idx + 1 << ',' << QString::number(w.conf, 'f', 1) << ','
                   << QString(w.text).replace(QLatin1Char(','), QLatin1Char(' ')) << ','
                   << QString::number(w.boxPt.left(), 'f', 2) << ','
                   << QString::number(w.boxPt.top(), 'f', 2) << ','
                   << QString::number(w.boxPt.width(), 'f', 2) << ','
                   << QString::number(w.boxPt.height(), 'f', 2) << '\n';
                if (w.conf < minConf) {
                    ++lowWords;
                    ++pageLow;
                    QRectF rr(w.boxPt.left() * k, (visH(boxes[idx]) - w.boxPt.top() - w.boxPt.height()) * k,
                              w.boxPt.width() * k, w.boxPt.height() * k);
                    p.setPen(QPen(w.conf < minConf * 0.6 ? QColor(200, 20, 20) : QColor(220, 130, 20), 1.4));
                    p.drawRect(rr);
                    if (worst.size() < 25)
                        worst << QStringLiteral("p%1 %2 (%3%)").arg(idx + 1).arg(w.text)
                                    .arg(w.conf, 0, 'f', 0);
                }
            }
            p.end();
            const QString shot = QDir(outDir).filePath(
                QStringLiteral("%1 (OCR verify p%2).png").arg(stem).arg(idx + 1, 3, 10, QLatin1Char('0')));
            pageImg.save(shot, "PNG");
            shots << shot;
            if (words.isEmpty()) worst << QStringLiteral("p%1: no text recognised").arg(idx + 1);
            else if (pageLow == 0) worst << QStringLiteral("p%1: all %2 words ≥ %3%")
                                            .arg(idx + 1).arg(words.size()).arg(int(minConf));
        }
        csv.close();
        const double avg = totalWords ? sumConf / totalWords : 0;
        const QString dst = QDir(outDir).filePath(stem + QStringLiteral(" (OCR confidence).csv"));
        r.ok = true;
        r.outputs << dst;
        r.outputs += shots;
        r.message = QStringLiteral("%1 words on %2 page(s) · average confidence %3% · %4 below %5%.")
                        .arg(totalWords).arg(sel.size()).arg(avg, 0, 'f', 1)
                        .arg(lowWords).arg(int(minConf));
        QString rep = QStringLiteral("Average confidence: %1%\nWords: %2 · below %3%: %4\n\n")
                          .arg(avg, 0, 'f', 1).arg(totalWords).arg(int(minConf)).arg(lowWords);
        rep += worst.join(QLatin1Char('\n'));
        r.info.insert("report", rep);
        return r;
    }

    // ── 12. Greyscale ──────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Greyscale)) {
        const int dpi = qBound(72, pInt(params, "dpi", 150), 400);
        const QList<int> sel = pagesParam(params, n);
        QVector<QImage> imgs;
        QVector<QSizeF> sizes;
        for (int idx : sel) {
            if (stop()) return aborted();
            QImage img = pdfcmp::renderPage(srcPath, idx, dpi);
            if (img.isNull()) continue;
            imgs.append(img.convertToFormat(QImage::Format_Grayscale8));
            sizes.append(QSizeF(visW(boxes[idx]), visH(boxes[idx])));
        }
        if (imgs.isEmpty()) { r.message = QStringLiteral("No page could be rendered."); return r; }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("greyscale"));
        if (!imagesToPdfPdfium(imgs, sizes, dst, &err)) {
            r.message = QStringLiteral("Greyscale failed: %1").arg(err);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 page(s) converted to greyscale at %2 dpi.").arg(imgs.size()).arg(dpi);
        return r;
    }

    // ── 13. JSON ───────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Json)) {
        const bool withText = pBool(params, "includeText", true);
        const bool withWords = pBool(params, "includeWords", false);
        const QList<int> sel = pagesParam(params, n);
        QJsonObject root;
        root.insert(QStringLiteral("file"), fi.fileName());
        root.insert(QStringLiteral("pages"), n);
        root.insert(QStringLiteral("bytes"), double(fi.size()));
        {
            QPDF pdf;
            if (openPdf(pdf, srcPath, QByteArray(), &err)) {
                root.insert(QStringLiteral("pdfVersion"), QString::fromStdString(pdf.getPDFVersion()));
                QJsonObject meta;
                QPDFObjectHandle info = pdf.getTrailer().getKey("/Info");
                if (info.isDictionary()) {
                    for (const std::string& k : info.getKeys()) {
                        QPDFObjectHandle v = info.getKey(k);
                        if (v.isString()) meta.insert(QString::fromStdString(k).mid(1), u8(v.getUTF8Value()));
                    }
                }
                root.insert(QStringLiteral("metadata"), meta);
            }
        }
        QJsonArray bms;
        for (const Bookmark& b : readBookmarks(srcPath)) {
            QJsonObject o;
            o.insert(QStringLiteral("title"), b.title);
            o.insert(QStringLiteral("page"), b.page);
            o.insert(QStringLiteral("level"), b.level);
            bms.append(o);
        }
        root.insert(QStringLiteral("bookmarks"), bms);
        QJsonArray sigs;
        for (const SignatureInfo3& s : validateSignatures(srcPath, nullptr)) {
            QJsonObject o;
            o.insert(QStringLiteral("signer"), s.signer);
            o.insert(QStringLiteral("reason"), s.reason);
            o.insert(QStringLiteral("time"), s.time);
            o.insert(QStringLiteral("cryptoValid"), s.cryptoValid);
            o.insert(QStringLiteral("page"), s.page);
            sigs.append(o);
        }
        root.insert(QStringLiteral("signatures"), sigs);

        QJsonArray pageArr;
        PdfDocument::libAddRef();
        {
            QFile f(srcPath);
            if (!f.open(QIODevice::ReadOnly)) {
                PdfDocument::libRelease();
                r.message = QStringLiteral("Cannot read the file.");
                return r;
            }
            const QByteArray bytes = f.readAll();
            f.close();
            QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
            FPDF_DOCUMENT doc = FPDF_LoadMemDocument(bytes.constData(), int(bytes.size()), nullptr);
            if (!doc) {
                PdfDocument::libRelease();
                r.message = QStringLiteral("PDFium could not open the file.");
                return r;
            }
            for (int idx : sel) {
                QJsonObject po;
                po.insert(QStringLiteral("page"), idx + 1);
                po.insert(QStringLiteral("widthPt"), visW(boxes[idx]));
                po.insert(QStringLiteral("heightPt"), visH(boxes[idx]));
                po.insert(QStringLiteral("rotate"), boxes[idx].rot * 90);
                po.insert(QStringLiteral("paper"), paperName(visW(boxes[idx]), visH(boxes[idx])));
                FPDF_PAGE page = FPDF_LoadPage(doc, idx);
                if (page) {
                    if (withText) {
                        const QString t = pageText(page);
                        po.insert(QStringLiteral("text"), t);
                        po.insert(QStringLiteral("chars"), t.size());
                    }
                    if (withWords) {
                        FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
                        QJsonArray lines;
                        if (tp) {
                            const int rc = FPDFText_CountRects(tp, 0, FPDFText_CountChars(tp));
                            for (int i = 0; i < rc; ++i) {
                                double l = 0, t2 = 0, r2 = 0, b2 = 0;
                                if (FPDFText_GetRect(tp, i, &l, &t2, &r2, &b2)) {
                                    QJsonObject lo;
                                    lo.insert(QStringLiteral("x"), l);
                                    lo.insert(QStringLiteral("y"), t2);
                                    lo.insert(QStringLiteral("w"), r2 - l);
                                    lo.insert(QStringLiteral("h"), b2 - t2);
                                    lines.append(lo);
                                }
                            }
                            FPDFText_ClosePage(tp);
                        }
                        po.insert(QStringLiteral("lines"), lines);
                    }
                    FPDF_ClosePage(page);
                }
                pageArr.append(po);
            }
            FPDF_CloseDocument(doc);
        }
        PdfDocument::libRelease();
        root.insert(QStringLiteral("pageData"), pageArr);

        const QString dst = uniqueOut(outDir, stem, QStringLiteral("data"), QStringLiteral("json"));
        QSaveFile sf(dst);
        if (!sf.open(QIODevice::WriteOnly)) {
            r.message = QStringLiteral("Cannot write the JSON file.");
            return r;
        }
        sf.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        if (!sf.commit()) {
            r.message = QStringLiteral("Cannot write the JSON file.");
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("JSON written: %1 page(s), %2 byte(s).")
                        .arg(sel.size()).arg(QFileInfo(dst).size());
        return r;
    }

    r.message = QStringLiteral("Unknown tool: %1").arg(opId);
    return r;
}

}  // namespace trt3
