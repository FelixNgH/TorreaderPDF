// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 — PdfToolKit.cpp  ·  qpdf 12.3.2 (Apache-2.0) + PDFium (BSD-3-Clause)
// ══════════════════════════════════════════════════════════════════════════════
// Nguyên tắc:
//   1. Tệp gốc CHỈ ĐỌC. Mọi kết quả ghi ra tệp mới (xem uniqueOut()).
//   2. Việc cấu trúc → qpdf (QPDFJob chạy trong tiến trình, không cần qpdf.exe).
//   3. Việc vẽ nội dung → PDFium tạo PDF lớp phủ cùng số trang, qpdf dán lên.
//   4. Mọi lời gọi PDFium nằm trong s_pdfiumMutex (PDFium không an toàn đa luồng).
// ══════════════════════════════════════════════════════════════════════════════

#ifdef _WIN32
#  define NOMINMAX
#  define WIN32_LEAN_AND_MEAN
#endif

#include "PdfToolKit.h"
#include "PdfiumLock.h"
#include "PdfiumLock.h"

#include <QColor>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QMap>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringList>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <functional>
#include <string>
#include <vector>

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFJob.hh>
#include <qpdf/QPDFMatrix.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdf_text.h>
#include <fpdfview.h>

namespace pdftk {
namespace {

// ── tiện ích chung ───────────────────────────────────────────────────────────

QString u8(const std::string& s) { return QString::fromUtf8(s.c_str()); }

QByteArray num(double v) { return QByteArray::number(v, 'f', 3); }

struct PageBox {
    double w = 612, h = 792;    // kích thước khung trang (point), CHƯA xoay
    double x0 = 0, y0 = 0;      // gốc khung
    int    rot = 0;             // /Rotate đã quy về 0..3 (×90°)
};

// /Rotate có thể kế thừa từ /Pages cha (xem PdfViewRotate.cpp).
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
        const QByteArray outputPath = out.toUtf8();
        QPDFWriter w(pdf, outputPath.constData());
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

// Chạy qpdf bằng chính bộ phân tích của CLI, TRONG tiến trình (không spawn exe).
bool runJob(const QStringList& argsIn, QString* err) {
    std::vector<std::string> store;
    store.reserve(size_t(argsIn.size()) + 2);
    store.push_back("qpdf");
    for (const QString& a : argsIn) store.push_back(a.toStdString());
    std::vector<char*> argv;
    argv.reserve(store.size() + 1);
    for (std::string& s : store) argv.push_back(s.data());
    argv.push_back(nullptr);
    try {
        QPDFJob job;
        job.setMessagePrefix("TorReader");
        job.initializeFromArgv(argv.data());
        job.run();      // ném ngoại lệ nếu lỗi; cảnh báo thì chỉ ghi log
        return true;
    } catch (const std::exception& e) {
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
        out->reserve(int(pages.size()));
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
                b.w  = std::fabs(x1 - x0); b.h = std::fabs(y1 - y0);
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

// Ghi bản sao chỉ gồm các trang trong `idx` (0-based), ĐÚNG thứ tự đã cho.
bool writeSelection(const QString& src, const QByteArray& pwd, const QList<int>& idx,
                    const QString& dst, QString* err) {
    QPDF in;
    if (!openPdf(in, src, pwd, err)) return false;
    try {
        QPDF out;
        out.emptyPDF();
        auto pages = QPDFPageDocumentHelper(in).getAllPages();
        for (int i : idx) {
            if (i < 0 || i >= int(pages.size())) continue;
            out.addPage(pages[size_t(i)].getObjectHandle(), false);
        }
        return writePdf(out, dst, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

// ── PDFium: đọc/ghi ─────────────────────────────────────────────────────────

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
        if (err) *err = QStringLiteral("cannot write %1").arg(path);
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
        if (err) *err = QStringLiteral("cannot commit %1").arg(path);
        return false;
    }
    return true;
}

// Một mẩu cần vẽ lên trang lớp phủ, toạ độ TÍNH THEO MẮT NHÌN (từ trái, từ trên).
struct OvItem {
    enum Kind { Text, Image } kind = Text;
    QString text;
    QString imagePath;
    double  size    = 12;      // cỡ chữ (pt)
    QColor  color   = QColor(0, 0, 0);
    double  opacity = 1.0;     // 0..1
    double  angle   = 0;       // độ, dương = ngược chiều kim đồng hồ trên màn hình
    double  vx = 0, vy = 0;    // điểm neo theo mắt nhìn
    int     align = 0;         // 0 trái · 1 giữa · 2 phải
    double  imgW = 0;          // ảnh: bề rộng theo mắt nhìn (pt), 0 = tự tính
    bool    multiply = false;  // watermark: trộn Multiply cho giống dấu chìm
};

// Điểm theo mắt nhìn → toạ độ trang + 2 véc-tơ cơ sở (phải, lên) trong hệ trang.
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

QFont uiFontForMetrics(double sizePt) {
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(qMax(1, int(std::lround(sizePt))));
    return f;
}

double textWidth(const QString& s, double sizePt) {
    QFontMetricsF fm(uiFontForMetrics(sizePt));
    return fm.horizontalAdvance(s);
}

// Vẽ danh sách mẩu lên một PDF mới cùng số trang, cùng khung trang với tệp gốc.
// `make` trả về các mẩu cho từng trang (gọi trên luồng gọi, không giữ khoá PDFium).
bool buildOverlay(const QString& outPath, const QVector<PageBox>& boxes,
                  const std::function<QList<OvItem>(int, const PageBox&)>& make,
                  QString* err) {
    QList<QList<OvItem>> perPage;
    perPage.reserve(boxes.size());
    for (int i = 0; i < boxes.size(); ++i) perPage.append(make(i, boxes[i]));

    QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    if (!doc) {
        if (err) *err = QStringLiteral("PDFium could not create a document");
        return false;
    }
    // Font Unicode đóng gói sẵn trong app (DejaVu Sans, giấy phép Bitstream Vera).
    QByteArray fontData;
    {
        QFile f(QStringLiteral(":/fonts/DejaVuSans.ttf"));
        if (f.open(QIODevice::ReadOnly)) fontData = f.readAll();
    }
    FPDF_FONT font = nullptr;
    if (!fontData.isEmpty())
        font = FPDFText_LoadFont(doc, reinterpret_cast<const uint8_t*>(fontData.constData()),
                                 uint32_t(fontData.size()), FPDF_FONT_TRUETYPE, 1);

    bool ok = true;
    for (int i = 0; i < boxes.size() && ok; ++i) {
        const PageBox& b = boxes[i];
        FPDF_PAGE page = FPDFPage_New(doc, i, b.w, b.h);
        if (!page) { ok = false; if (err) *err = QStringLiteral("PDFium page create failed"); break; }
        const double vw = (b.rot & 1) ? b.h : b.w;
        const double vh = (b.rot & 1) ? b.w : b.h;

        for (const OvItem& it : perPage[i]) {
            if (it.kind == OvItem::Text && !it.text.isEmpty()) {
                FPDF_PAGEOBJECT t = font ? FPDFPageObj_CreateTextObj(doc, font, float(it.size))
                                         : FPDFPageObj_NewTextObj(doc, "Helvetica", float(it.size));
                if (!t) continue;
                const QString s = it.text;
                FPDFText_SetText(t, reinterpret_cast<FPDF_WIDESTRING>(s.utf16()));
                const double tw = textWidth(s, it.size);
                double vx = it.vx;
                if (it.align == 1)      vx -= tw / 2.0;
                else if (it.align == 2) vx -= tw;
                double x, y, a0, b0, c0, d0;
                visToPage(b.rot, b.w, b.h, vx, it.vy, &x, &y, &a0, &b0, &c0, &d0);
                const double th  = qDegreesToRadians(it.angle);
                const double ca  = std::cos(th), sa = std::sin(th);
                FS_MATRIX m;
                m.a = float(ca * a0 + sa * c0);
                m.b = float(ca * b0 + sa * d0);
                m.c = float(-sa * a0 + ca * c0);
                m.d = float(-sa * b0 + ca * d0);
                m.e = float(x);
                m.f = float(y);
                FPDFPageObj_SetMatrix(t, &m);
                FPDFPageObj_SetFillColor(t, unsigned(it.color.red()), unsigned(it.color.green()),
                                         unsigned(it.color.blue()),
                                         unsigned(std::lround(255 * std::clamp(it.opacity, 0.0, 1.0))));
                if (it.multiply) FPDFPageObj_SetBlendMode(t, "Multiply");
                FPDFPage_InsertObject(page, t);
            } else if (it.kind == OvItem::Image && !it.imagePath.isEmpty()) {
                QImage img(it.imagePath);
                if (img.isNull()) continue;
                img = img.convertToFormat(QImage::Format_ARGB32);
                const double iw = it.imgW > 0 ? it.imgW : vw * 0.35;
                const double ih = iw * double(img.height()) / double(qMax(1, img.width()));
                double x, y, a0, b0, c0, d0;
                visToPage(b.rot, b.w, b.h, it.vx, it.vy + ih, &x, &y, &a0, &b0, &c0, &d0);
                FPDF_BITMAP bmp = FPDFBitmap_CreateEx(img.width(), img.height(), FPDFBitmap_BGRA,
                                                      img.bits(), img.bytesPerLine());
                if (!bmp) continue;
                FPDF_PAGEOBJECT io = FPDFPageObj_NewImageObj(doc);
                if (!io) { FPDFBitmap_Destroy(bmp); continue; }
                FPDFImageObj_SetBitmap(&page, 1, io, bmp);
                const double th = qDegreesToRadians(it.angle);
                const double ca = std::cos(th), sa = std::sin(th);
                FS_MATRIX m;
                m.a = float(iw * (ca * a0 + sa * c0));
                m.b = float(iw * (ca * b0 + sa * d0));
                m.c = float(ih * (-sa * a0 + ca * c0));
                m.d = float(ih * (-sa * b0 + ca * d0));
                m.e = float(x);
                m.f = float(y);
                FPDFPageObj_SetMatrix(io, &m);
                FPDFPage_InsertObject(page, io);
                FPDFBitmap_Destroy(bmp);   // PDFium đã sao dữ liệu vào đối tượng ảnh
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

// Dán lớp phủ lên từng trang của tệp gốc (1-1 theo chỉ số trang).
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

            // /Resources có thể KẾ THỪA từ /Pages và dùng chung cho nhiều trang ⇒
            // dựng một bản riêng cho từng trang để tên lớp phủ không rò sang trang khác.
            QPDFObjectHandle srcRes = inheritedKey(page, "/Resources");
            QPDFObjectHandle res = QPDFObjectHandle::newDictionary();
            if (srcRes.isDictionary()) {
                for (const std::string& k : srcRes.getKeys()) {
                    if (k != "/XObject") res.replaceKey(k, srcRes.getKey(k));
                }
            }
            // Lớp phủ phải nằm trong /Resources/XObject — để thẳng trong /Resources
            // thì mọi bộ dựng hình đều bỏ qua (toán hạng của "Do" tra ở /XObject).
            QPDFObjectHandle xo = QPDFObjectHandle::newDictionary();
            if (srcRes.isDictionary() && srcRes.getKey("/XObject").isDictionary())
                xo = srcRes.getKey("/XObject").shallowCopy();
            const std::string name = "/TrT1ov" + std::to_string(i);
            xo.replaceKey(name, fo);
            res.replaceKey("/XObject", xo);
            page.replaceKey("/Resources", res);
            // Khung trang có thể không bắt đầu ở (0,0) — dời lớp phủ cho khớp.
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

// ── dàn trang (N-up / booklet / xoay góc tuỳ ý) ─────────────────────────────

struct SheetPlace {
    int    page = -1;    // chỉ số trang nguồn
    int    sheet = 0;    // tờ đích (0-based)
    double x = 0, y = 0; // góc dưới-trái của ô trên tờ (point, hệ trang)
    double w = 0, h = 0; // kích thước ô
};

QSizeF paperSize(const QString& name, bool landscape) {
    QString n = name.trimmed().toLower();
    double w = 595.276, h = 841.89;             // A4
    if (n.contains(QLatin1String("letter")))      { w = 612; h = 792; }
    else if (n.contains(QLatin1String("legal")))  { w = 612; h = 1008; }
    else if (n.contains(QLatin1String("a3")))     { w = 841.89; h = 1190.55; }
    else if (n.contains(QLatin1String("a5")))     { w = 419.528; h = 595.276; }
    if (landscape) std::swap(w, h);
    return QSizeF(w, h);
}

bool composeSheets(const QString& src, const QByteArray& pwd, const QVector<SheetPlace>& places,
                   int sheetCount, double sheetW, double sheetH,
                   const QString& dst, QString* err) {
    QPDF in;
    if (!openPdf(in, src, pwd, err)) return false;
    try {
        QPDF out;
        out.emptyPDF();
        auto pages = QPDFPageDocumentHelper(in).getAllPages();

        QVector<std::string> content(sheetCount);
        QVector<QMap<std::string, QPDFObjectHandle>> resMap(sheetCount);
        QMap<int, QPDFObjectHandle> forms;    // trang nguồn → XObject đã sao

        for (const SheetPlace& p : places) {
            if (p.page < 0 || p.page >= int(pages.size())) continue;
            if (p.sheet < 0 || p.sheet >= sheetCount) continue;
            if (!forms.contains(p.page)) {
                QPDFObjectHandle fo = pages[size_t(p.page)].getFormXObjectForPage(true);
                forms.insert(p.page, out.copyForeignObject(fo));
            }
            // Khung trang nguồn (đã chuẩn hoá gốc về 0,0 bởi getFormXObjectForPage).
            PageBox b;
            {
                QPDFObjectHandle oh = pages[size_t(p.page)].getObjectHandle();
                QPDFObjectHandle mb = inheritedKey(oh, "/MediaBox");
                if (mb.isArray() && mb.getArrayNItems() == 4) {
                    b.w = std::fabs(mb.getArrayItem(2).getNumericValue() - mb.getArrayItem(0).getNumericValue());
                    b.h = std::fabs(mb.getArrayItem(3).getNumericValue() - mb.getArrayItem(1).getNumericValue());
                }
            }
            const double sx = b.w > 0 ? p.w / b.w : 1.0;
            const double sy = b.h > 0 ? p.h / b.h : 1.0;
            const std::string name = "/TrT1p" + std::to_string(p.page);
            resMap[p.sheet].insert(name, forms.value(p.page));
            content[p.sheet] += "q " + num(sx).toStdString() + " 0 0 " + num(sy).toStdString() + " " +
                                num(p.x).toStdString() + " " + num(p.y).toStdString() +
                                " cm " + name + " Do Q\n";
        }
        for (int s = 0; s < sheetCount; ++s) {
            QPDFObjectHandle res = QPDFObjectHandle::newDictionary();
            QPDFObjectHandle xo  = QPDFObjectHandle::newDictionary();
            for (auto it = resMap[s].constBegin(); it != resMap[s].constEnd(); ++it)
                xo.replaceKey(it.key(), it.value());
            res.replaceKey("/XObject", xo);
            std::string body = content[s];
            QPDFObjectHandle page = out.makeIndirectObject(QPDFObjectHandle::newDictionary());
            page.replaceKey("/Type", QPDFObjectHandle::newName("/Page"));
            page.replaceKey("/MediaBox",
                            QPDFObjectHandle::newFromRectangle(QPDFObjectHandle::Rectangle(0, 0, sheetW, sheetH)));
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

// ── tham số ────────────────────────────────────────────────────────────────

int    pInt(const QVariantMap& p, const char* k, int def) {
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

// "1-3,5,8-9" → danh sách chỉ số 0-based; mọi mục sai/vượt trang đều bị từ chối.
QList<int> parseRanges(const QString& spec, int pageCount, QString* err) {
    QList<int> out;
    const QStringList parts = spec.split(QRegularExpression(QStringLiteral("[,;\\s]+")),
                                         Qt::SkipEmptyParts);
    for (const QString& raw : parts) {
        const QString s = raw.trimmed();
        if (s.isEmpty()) continue;
        const int dash = s.indexOf(QLatin1Char('-'));
        if (dash > 0) {
            if (s.indexOf(QLatin1Char('-'), dash + 1) >= 0) {
                if (err) *err = QStringLiteral("Invalid page range: %1.").arg(s);
                return {};
            }
            bool ok1 = false, ok2 = false;
            int a = s.left(dash).trimmed().toInt(&ok1);
            int b = s.mid(dash + 1).trimmed().toInt(&ok2);
            if (!ok1 || !ok2 || a < 1 || a > pageCount || b < 1 || b > pageCount) {
                if (err) *err = QStringLiteral("Page range %1 is outside the document (1–%2).")
                                    .arg(s).arg(pageCount);
                return {};
            }
            const int step = a <= b ? 1 : -1;
            for (int i = a; ; i += step) {
                out.append(i - 1);
                if (i == b) break;
            }
        } else {
            bool ok = false;
            const int a = s.toInt(&ok);
            if (!ok) {
                if (err) *err = QStringLiteral("Invalid page range: %1.").arg(s);
                return {};
            }
            if (a < 1 || a > pageCount) {
                if (err) *err = QStringLiteral("Page %1 is outside the document (1–%2).")
                                    .arg(a).arg(pageCount);
                return {};
            }
            out.append(a - 1);
        }
    }
    if (out.isEmpty() && err) *err = QStringLiteral("No valid page range was given.");
    return out;
}

// Vị trí 9 ô: TL TC TR ML MC MR BL BC BR (mặc định BC = dưới giữa).
struct Anchor { int col; int row; };   // col 0..2, row 0..2 (0 = trên)
Anchor anchorOf(const QString& key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("top-left"))      return {0, 0};
    if (k == QLatin1String("top-center"))    return {1, 0};
    if (k == QLatin1String("top-right"))     return {2, 0};
    if (k == QLatin1String("middle-left"))   return {0, 1};
    if (k == QLatin1String("middle-center")) return {1, 1};
    if (k == QLatin1String("middle-right"))  return {2, 1};
    if (k == QLatin1String("bottom-left"))   return {0, 2};
    if (k == QLatin1String("bottom-right"))  return {2, 2};
    return {1, 2};
}

// Đặt một dòng chữ vào ô neo, cách lề `margin` point.
OvItem placeText(const PageBox& b, Anchor a, const QString& text, double size,
                 double margin, const QColor& c, double opacity) {
    const double vw = (b.rot & 1) ? b.h : b.w;
    const double vh = (b.rot & 1) ? b.w : b.h;
    OvItem it;
    it.kind = OvItem::Text;
    it.text = text;
    it.size = size;
    it.color = c;
    it.opacity = opacity;
    const double tw = textWidth(text, size);
    it.vx = (a.col == 0) ? margin : (a.col == 1 ? (vw - tw) / 2.0 : vw - margin - tw);
    it.vy = (a.row == 0) ? margin + size : (a.row == 1 ? (vh + size) / 2.0 : vh - margin);
    return it;
}

}  // namespace

// ══════════════════════════════════════════════════════════════════════════════
// API công khai
// ══════════════════════════════════════════════════════════════════════════════

int pageCount(const QString& srcPath, const QByteArray& pwd) {
    QVector<PageBox> boxes;
    QString err;
    if (!readPages(srcPath, pwd, &boxes, &err)) return 0;
    return boxes.size();
}

bool isEncrypted(const QString& srcPath) {
    try {
        QPDF pdf;
        pdf.processFile(srcPath.toUtf8().constData());
        return pdf.isEncrypted();
    } catch (const QPDFExc& e) {
        return e.getErrorCode() == qpdf_e_password;
    } catch (...) {
        return false;
    }
}

Result run(const QString& srcPath, const QString& opId, const QVariantMap& params,
           const QString& outDirIn, const QByteArray& pwd) {
    Result r;
    const QFileInfo fi(srcPath);
    if (!fi.exists() || !fi.isFile()) {
        r.message = QStringLiteral("The file no longer exists.");
        return r;
    }
    const QString outDir = outDirIn.isEmpty() ? fi.absolutePath() : outDirIn;
    QDir().mkpath(outDir);
    const QString stem = fi.completeBaseName();

    QByteArray readPassword = pwd;
    if (opId == QLatin1String(op::Decrypt) && params.contains(QStringLiteral("password")))
        readPassword = pStr(params, "password").toUtf8();
    QVector<PageBox> boxes;
    QString err;
    if (!readPages(srcPath, readPassword, &boxes, &err)) {
        r.message = QStringLiteral("Cannot open the PDF: %1").arg(err);
        return r;
    }
    const int n = boxes.size();
    if (n <= 0) { r.message = QStringLiteral("The PDF has no pages."); return r; }
    r.info.insert(QStringLiteral("pagesBefore"), n);
    const qint64 bytesBefore = fi.size();
    r.info.insert(QStringLiteral("bytesBefore"), bytesBefore);

    // ── 1. Tách theo số trang ────────────────────────────────────────────────
    if (opId == QLatin1String(op::SplitPages)) {
        const int every = qMax(1, pInt(params, "every", 1));
        const QString pattern = QDir(outDir).filePath(stem + QStringLiteral("-split-%d.pdf"));
        QString e;
        if (!runJob({QStringLiteral("--split-pages=%1").arg(every), srcPath, pattern}, &e)) {
            r.message = QStringLiteral("Split failed: %1").arg(e);
            return r;
        }
        QDir d(outDir);
        const QStringList files = d.entryList({stem + QStringLiteral("-split-*.pdf")},
                                              QDir::Files, QDir::Name);
        for (const QString& f : files) r.outputs << d.filePath(f);
        r.ok = !r.outputs.isEmpty();
        r.message = r.ok ? QStringLiteral("Split into %1 files (%2 pages each).")
                               .arg(r.outputs.size()).arg(every)
                         : QStringLiteral("Split produced no file.");
        r.info.insert(QStringLiteral("files"), r.outputs.size());
        return r;
    }

    // ── 2. Tách theo khoảng ─────────────────────────────────────────────────
    if (opId == QLatin1String(op::SplitRanges)) {
        const QString spec = pStr(params, "ranges").trimmed();
        const QStringList parts = spec.split(QRegularExpression(QStringLiteral("[,;]+")),
                                             Qt::SkipEmptyParts);
        QList<QList<int>> selections;
        for (const QString& part : parts) {
            QString rangeError;
            const QList<int> idx = parseRanges(part, n, &rangeError);
            if (idx.isEmpty()) {
                r.message = rangeError;
                return r;
            }
            selections.append(idx);
        }
        if (selections.isEmpty()) {
            r.message = QStringLiteral("No valid page range was given.");
            return r;
        }

        int k = 0;
        for (const QList<int>& idx : selections) {
            ++k;
            const QString dst = QDir(outDir).filePath(
                QStringLiteral("%1 (part %2, p%3-%4).pdf")
                    .arg(stem).arg(k).arg(idx.first() + 1).arg(idx.last() + 1));
            QString e;
            if (!writeSelection(srcPath, pwd, idx, dst, &e)) {
                r.message = QStringLiteral("Split failed: %1").arg(e);
                for (const QString& f : r.outputs) QFile::remove(f);
                r.outputs.clear();
                return r;
            }
            r.outputs << dst;
        }
        r.ok = !r.outputs.isEmpty();
        r.message = r.ok ? QStringLiteral("Split into %1 files.").arg(r.outputs.size())
                         : QStringLiteral("No valid page range was given.");
        r.info.insert(QStringLiteral("files"), r.outputs.size());
        return r;
    }

    // ── 3. Xoay (90° dùng /Rotate, góc khác dựng trang mới) ─────────────────
    if (opId == QLatin1String(op::Rotate)) {
        int angle = pInt(params, "angle", 90);
        angle = ((angle % 360) + 360) % 360;
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("rotated %1").arg(angle));
        QString e;
        if (angle % 90 == 0) {
            const QString range = pStr(params, "pages", QStringLiteral("all")).trimmed();
            QString rng = QStringLiteral("1-z");
            if (!range.isEmpty() && range.compare(QLatin1String("all"), Qt::CaseInsensitive) != 0)
                rng = range;
            if (!runJob({QStringLiteral("--rotate=+%1:%2").arg(angle).arg(rng), srcPath, dst}, &e)) {
                r.message = QStringLiteral("Rotate failed: %1").arg(e);
                return r;
            }
        } else {
            // Góc tuỳ ý: mỗi trang thành một tờ mới đủ chứa hình đã xoay.
            QVector<double> wOut, hOut;
            const double th = qDegreesToRadians(double(angle));
            const double ca = std::fabs(std::cos(th)), sa = std::fabs(std::sin(th));
            for (int i = 0; i < n; ++i) {
                const PageBox& b = boxes[i];
                const double W = b.w * ca + b.h * sa;
                const double H = b.w * sa + b.h * ca;
                wOut.append(W);
                hOut.append(H);
            }
            // composeSheets dùng MỘT cỡ tờ; ở đây mỗi trang một cỡ riêng nên
            // dựng trực tiếp bằng qpdf.
            QPDF in;
            if (!openPdf(in, srcPath, pwd, &e)) { r.message = e; return r; }
            try {
                QPDF out;
                out.emptyPDF();
                auto pages = QPDFPageDocumentHelper(in).getAllPages();
                for (int i = 0; i < n; ++i) {
                    const PageBox& b = boxes[i];
                    QPDFObjectHandle fo = pages[size_t(i)].getFormXObjectForPage(true);
                    fo = out.copyForeignObject(fo);
                    const double W = wOut[i], H = hOut[i];
                    const double c = std::cos(th), s = std::sin(th);
                    // xoay quanh tâm rồi dời tâm về giữa tờ mới
                    const double cx = b.w / 2.0, cy = b.h / 2.0;
                    const double tx = W / 2.0 - (c * cx - s * cy);
                    const double ty = H / 2.0 - (s * cx + c * cy);
                    QPDFObjectHandle res = QPDFObjectHandle::newDictionary();
                    QPDFObjectHandle xo = QPDFObjectHandle::newDictionary();
                    const std::string name = "/TrT1r";
                    xo.replaceKey(name, fo);
                    res.replaceKey("/XObject", xo);
                    std::string body = "q " + num(c).toStdString() + " " + num(s).toStdString() + " " +
                                       num(-s).toStdString() + " " + num(c).toStdString() + " " +
                                       num(tx).toStdString() + " " + num(ty).toStdString() +
                                       " cm " + name + " Do Q\n";
                    QPDFObjectHandle page = out.makeIndirectObject(QPDFObjectHandle::newDictionary());
                    page.replaceKey("/Type", QPDFObjectHandle::newName("/Page"));
                    page.replaceKey("/MediaBox", QPDFObjectHandle::newFromRectangle(
                        QPDFObjectHandle::Rectangle(0, 0, W, H)));
                    page.replaceKey("/Resources", res);
                    page.replaceKey("/Contents", out.makeIndirectObject(out.newStream(body)));
                    out.addPage(page, false);
                }
                if (!writePdf(out, dst, &e)) { r.message = e; return r; }
            } catch (const std::exception& ex) {
                r.message = QStringLiteral("Rotate failed: %1").arg(u8(ex.what()));
                return r;
            }
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Rotated every page by %1 deg.").arg(angle);
        return r;
    }

    // ── 4. Bỏ trang trắng ───────────────────────────────────────────────────
    if (opId == QLatin1String(op::RemoveBlank)) {
        const double threshold = pDouble(params, "threshold", 0.08);   // % mực
        QVector<double> ink(n, -1.0);
        {
            QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
            FPDF_DOCUMENT doc = FPDF_LoadDocument(srcPath.toUtf8().constData(),
                                                  pwd.isEmpty() ? nullptr : pwd.constData());
            if (!doc) { r.message = QStringLiteral("Cannot open the PDF in the renderer."); return r; }
            for (int i = 0; i < n; ++i) {
                FPDF_PAGE pg = FPDF_LoadPage(doc, i);
                if (!pg) continue;
                const double pw = FPDF_GetPageWidth(pg), ph = FPDF_GetPageHeight(pg);
                const double scale = 200.0 / qMax(1.0, qMax(pw, ph));
                const int bw = qMax(1, int(pw * scale)), bh = qMax(1, int(ph * scale));
                FPDF_BITMAP bmp = FPDFBitmap_Create(bw, bh, 0);
                if (bmp) {
                    FPDFBitmap_FillRect(bmp, 0, 0, bw, bh, 0xFFFFFFFF);
                    FPDF_RenderPageBitmap(bmp, pg, 0, 0, bw, bh, 0, 0);
                    const int stride = FPDFBitmap_GetStride(bmp);
                    const auto* base = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
                    qint64 dark = 0, total = 0;
                    for (int y = 0; y < bh; ++y) {
                        const uchar* row = base + qint64(y) * stride;
                        for (int x = 0; x < bw; ++x) {
                            const uchar bl = row[x * 4 + 0], g = row[x * 4 + 1], r8 = row[x * 4 + 2];
                            if (r8 < 245 || g < 245 || bl < 245) ++dark;
                            ++total;
                        }
                    }
                    ink[i] = total > 0 ? 100.0 * double(dark) / double(total) : 0.0;
                    FPDFBitmap_Destroy(bmp);
                }
                FPDF_ClosePage(pg);
            }
            FPDF_CloseDocument(doc);
        }
        QList<int> keep;
        int removed = 0;
        for (int i = 0; i < n; ++i) {
            if (ink[i] >= 0 && ink[i] < threshold) { ++removed; continue; }
            keep << i;
        }
        if (keep.isEmpty()) { r.message = QStringLiteral("Every page looks blank — nothing was written."); return r; }
        if (removed == 0) {
            r.ok = false;
            r.message = QStringLiteral("No blank page was found (nothing to remove).");
            r.info.insert(QStringLiteral("removed"), 0);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("no blank pages"));
        QString e;
        if (!writeSelection(srcPath, pwd, keep, dst, &e)) {
            r.message = QStringLiteral("Write failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Removed %1 blank page(s); %2 left.").arg(removed).arg(keep.size());
        r.info.insert(QStringLiteral("removed"), removed);
        return r;
    }

    // ── 5. Đảo thứ tự ───────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Reverse)) {
        QList<int> idx;
        for (int i = n - 1; i >= 0; --i) idx << i;
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("reversed"));
        QString e;
        if (!writeSelection(srcPath, pwd, idx, dst, &e)) {
            r.message = QStringLiteral("Reverse failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Page order reversed (%1 pages).").arg(n);
        return r;
    }

    // ── 6. Nén ─────────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Compress)) {
        const int level = std::clamp(pInt(params, "level", 9), 1, 9);
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("compressed"));
        QString e;
        if (!runJob({QStringLiteral("--compression-level=%1").arg(level),
                     QStringLiteral("--object-streams=generate"),
                     QStringLiteral("--recompress-flate"),
                     QStringLiteral("--compress-streams=y"),
                     srcPath, dst}, &e)) {
            r.message = QStringLiteral("Compress failed: %1").arg(e);
            return r;
        }
        const qint64 after = QFileInfo(dst).size();
        r.ok = true;
        r.outputs << dst;
        r.info.insert(QStringLiteral("bytesAfter"), after);
        r.message = QStringLiteral("Compressed: %1 → %2 (%3%).")
                        .arg(bytesBefore / 1024).arg(after / 1024)
                        .arg(bytesBefore > 0 ? int(100.0 * double(after) / double(bytesBefore)) : 0);
        return r;
    }

    // ── 7. Sửa tệp hỏng ────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Repair)) {
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("repaired"));
        QString e;
        try {
            QPDF pdf;
            pdf.setSuppressWarnings(true);
            pdf.setAttemptRecovery(true);
            const QByteArray p = srcPath.toUtf8();
            if (pwd.isEmpty()) pdf.processFile(p.constData());
            else               pdf.processFile(p.constData(), pwd.constData());
            if (!writePdf(pdf, dst, &e)) {
                r.message = QStringLiteral("Repair failed: %1").arg(e);
                return r;
            }
        } catch (const std::exception& ex) {
            QFile::remove(dst);
            r.message = QStringLiteral("Repair failed: %1").arg(u8(ex.what()));
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.info.insert(QStringLiteral("bytesAfter"), QFileInfo(dst).size());
        r.message = QStringLiteral("Rebuilt the file structure (damaged parts skipped where possible).");
        return r;
    }

    // ── 8. Linearize ───────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Linearize)) {
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("linearized"));
        QString e;
        if (!runJob({QStringLiteral("--linearize"), srcPath, dst}, &e)) {
            r.message = QStringLiteral("Linearize failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.info.insert(QStringLiteral("bytesAfter"), QFileInfo(dst).size());
        r.message = QStringLiteral("Optimised for fast web viewing (linearized).");
        return r;
    }

    // ── 9. Mã hoá ──────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Encrypt)) {
        const QString user  = pStr(params, "userPassword");
        const QString owner = pStr(params, "ownerPassword", user);
        const bool allowPrint  = pBool(params, "allowPrint", true);
        const bool allowCopy   = pBool(params, "allowCopy", false);
        const bool allowModify = pBool(params, "allowModify", false);
        const bool allowAnnot  = pBool(params, "allowAnnot", true);
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("protected"));
        QString e;
        QStringList a;
        if (!pwd.isEmpty()) a << QStringLiteral("--password=%1").arg(QString::fromLatin1(pwd));
        a << QStringLiteral("--encrypt")
          << QStringLiteral("--user-password=%1").arg(user)
          << QStringLiteral("--owner-password=%1").arg(owner)
          << QStringLiteral("--bits=256")
          << QStringLiteral("--print=%1").arg(allowPrint ? QStringLiteral("full") : QStringLiteral("none"))
          << QStringLiteral("--extract=%1").arg(allowCopy ? QStringLiteral("y") : QStringLiteral("n"))
          << QStringLiteral("--modify=%1").arg(allowModify ? QStringLiteral("all")
                                                          : (allowAnnot ? QStringLiteral("annotate")
                                                                        : QStringLiteral("none")))
          << QStringLiteral("--accessibility=y")
          << QStringLiteral("--")
          << srcPath << dst;
        if (!runJob(a, &e)) {
            r.message = QStringLiteral("Encrypt failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Encrypted with AES-256 (password required to open).");
        return r;
    }

    // ── 10. Bỏ mã hoá ──────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Decrypt)) {
        if (!isEncrypted(srcPath)) {
            r.message = QStringLiteral("This PDF is not encrypted; no password was removed.");
            return r;
        }
        const QString pw = pStr(params, "password", QString::fromLatin1(pwd));
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("unlocked"));
        QString e;
        QStringList a;
        if (!pw.isEmpty()) a << QStringLiteral("--password=%1").arg(pw);
        a << QStringLiteral("--decrypt") << srcPath << dst;
        if (!runJob(a, &e)) {
            r.message = QStringLiteral("Decrypt failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Password removed (the copy opens without a password).");
        return r;
    }

    // ── 11. Làm phẳng chú thích ────────────────────────────────────────────
    if (opId == QLatin1String(op::Flatten)) {
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("flattened"));
        QString e;
        if (!runJob({QStringLiteral("--flatten-annotations=all"),
                     QStringLiteral("--generate-appearances"), srcPath, dst}, &e)) {
            r.message = QStringLiteral("Flatten failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Annotations and form fields are now part of the page content.");
        return r;
    }

    // ── 12. Bỏ chú thích ───────────────────────────────────────────────────
    // qpdf 12 không có cờ CLI cho việc này ⇒ xoá /Annots từng trang + /AcroForm.
    if (opId == QLatin1String(op::RemoveAnnots)) {
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("no annotations"));
        QPDF pdf;
        QString e;
        if (!openPdf(pdf, srcPath, pwd, &e)) { r.message = e; return r; }
        int removed = 0;
        try {
            auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
            for (auto& ph : pages) {
                QPDFObjectHandle oh = ph.getObjectHandle();
                QPDFObjectHandle an = oh.getKey("/Annots");
                if (an.isArray()) removed += an.getArrayNItems();
                if (oh.hasKey("/Annots")) oh.replaceKey("/Annots", QPDFObjectHandle::newArray());
            }
            QPDFObjectHandle root = pdf.getRoot();
            if (root.hasKey("/AcroForm")) root.removeKey("/AcroForm");
            if (!writePdf(pdf, dst, &e)) { r.message = e; return r; }
        } catch (const std::exception& ex) {
            r.message = QStringLiteral("Remove annotations failed: %1").arg(u8(ex.what()));
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.info.insert(QStringLiteral("removed"), removed);
        r.message = QStringLiteral("Removed %1 comment(s)/annotation(s).").arg(removed);
        return r;
    }

    // ── 13. Số trang ───────────────────────────────────────────────────────
    if (opId == QLatin1String(op::PageNumbers)) {
        const QString pos    = pStr(params, "position", QStringLiteral("bottom-center"));
        const int start      = pInt(params, "start", 1);
        const QString format = pStr(params, "format", QStringLiteral("1"));
        const int size       = std::clamp(pInt(params, "size", 10), 6, 48);
        const int margin     = std::clamp(pInt(params, "margin", 28), 4, 200);
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt1-ov.pdf"));
        QString e;
        const Anchor a = anchorOf(pos);
        if (!buildOverlay(ov, boxes, [&](int i, const PageBox& b) {
                QString txt;
                const int num = start + i;
                if (format == QLatin1String("1 / N"))          txt = QStringLiteral("%1 / %2").arg(num).arg(start + n - 1);
                else if (format == QLatin1String("Page 1 of N")) txt = QStringLiteral("Page %1 of %2").arg(num).arg(start + n - 1);
                else if (format == QLatin1String("- 1 -"))      txt = QStringLiteral("- %1 -").arg(num);
                else                                            txt = QString::number(num);
                return QList<OvItem>{placeText(b, a, txt, size, margin, QColor(0, 0, 0), 1.0)};
            }, &e)) {
            QFile::remove(ov);
            r.message = QStringLiteral("Page numbers failed: %1").arg(e);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("page numbers"));
        const bool ok = applyOverlay(srcPath, ov, dst, pwd, &e);
        QFile::remove(ov);
        if (!ok) { r.message = QStringLiteral("Page numbers failed: %1").arg(e); return r; }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Page numbers added to %1 pages.").arg(n);
        return r;
    }

    // ── 14. Đầu trang / chân trang ─────────────────────────────────────────
    if (opId == QLatin1String(op::HeaderFooter)) {
        const int size   = std::clamp(pInt(params, "size", 9), 6, 36);
        const int margin = std::clamp(pInt(params, "margin", 24), 4, 200);
        const QString hl = pStr(params, "headerLeft"), hc = pStr(params, "headerCenter"),
                      hr = pStr(params, "headerRight");
        const QString fl = pStr(params, "footerLeft"), fc = pStr(params, "footerCenter"),
                      fr = pStr(params, "footerRight");
        if (hl.isEmpty() && hc.isEmpty() && hr.isEmpty() && fl.isEmpty() && fc.isEmpty() && fr.isEmpty()) {
            r.message = QStringLiteral("Type something to add in at least one box.");
            return r;
        }
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt1-ov.pdf"));
        QString e;
        if (!buildOverlay(ov, boxes, [&](int i, const PageBox& b) {
                QList<OvItem> items;
                auto add = [&](const QString& raw, Anchor a) {
                    if (raw.isEmpty()) return;
                    QString t = raw;
                    t.replace(QStringLiteral("{page}"), QString::number(i + 1));
                    t.replace(QStringLiteral("{pages}"), QString::number(n));
                    t.replace(QStringLiteral("{file}"), stem);
                    t.replace(QStringLiteral("{date}"), QDate::currentDate().toString(Qt::ISODate));
                    items << placeText(b, a, t, size, margin, QColor(60, 60, 60), 1.0);
                };
                add(hl, {0, 0}); add(hc, {1, 0}); add(hr, {2, 0});
                add(fl, {0, 2}); add(fc, {1, 2}); add(fr, {2, 2});
                return items;
            }, &e)) {
            QFile::remove(ov);
            r.message = QStringLiteral("Header/footer failed: %1").arg(e);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("header footer"));
        const bool ok = applyOverlay(srcPath, ov, dst, pwd, &e);
        QFile::remove(ov);
        if (!ok) { r.message = QStringLiteral("Header/footer failed: %1").arg(e); return r; }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Header/footer added to %1 pages.").arg(n);
        return r;
    }

    // ── 15. Watermark chữ ──────────────────────────────────────────────────
    if (opId == QLatin1String(op::Watermark)) {
        const QString text = pStr(params, "text", QStringLiteral("CONFIDENTIAL"));
        const int size = std::clamp(pInt(params, "size", 56), 6, 200);
        const int angle = pInt(params, "angle", 45);
        const double opacity = std::clamp(pDouble(params, "opacity", 0.16), 0.02, 1.0);
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt1-ov.pdf"));
        QString e;
        if (!buildOverlay(ov, boxes, [&](int, const PageBox& b) {
                const double vw = (b.rot & 1) ? b.h : b.w;
                const double vh = (b.rot & 1) ? b.w : b.h;
                OvItem it;
                it.kind = OvItem::Text;
                it.text = text;
                it.color = QColor(200, 30, 40);
                it.opacity = opacity;
                it.angle = angle;
                it.multiply = true;
                // Chữ quá dài so với đường chéo trang thì thu nhỏ lại cho vừa,
                // thay vì để nó tràn ra ngoài khung.
                double sz = size;
                const double maxRun = 0.94 * std::hypot(vw, vh);
                const double raw = textWidth(text, sz);
                if (raw > maxRun && raw > 0) sz = std::max(6.0, sz * maxRun / raw);
                it.size = sz;
                // Xoay quanh ĐIỂM ĐẦU của dòng chữ ⇒ lùi điểm neo lại nửa vòng
                // xoay để CẢ dòng chữ nằm giữa trang, không trôi ra ngoài lề.
                const double tw  = textWidth(text, sz);
                const double rad = qDegreesToRadians(double(angle));
                it.vx = vw / 2.0 - (tw / 2.0) * std::cos(rad);
                it.vy = vh / 2.0 + (tw / 2.0) * std::sin(rad) - sz * 0.35;
                return QList<OvItem>{it};
            }, &e)) {
            QFile::remove(ov);
            r.message = QStringLiteral("Watermark failed: %1").arg(e);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("watermark"));
        const bool ok = applyOverlay(srcPath, ov, dst, pwd, &e);
        QFile::remove(ov);
        if (!ok) { r.message = QStringLiteral("Watermark failed: %1").arg(e); return r; }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Text watermark stamped on %1 pages.").arg(n);
        return r;
    }

    // ── 16. Watermark ảnh ──────────────────────────────────────────────────
    if (opId == QLatin1String(op::WatermarkImg)) {
        const QString img = pStr(params, "image");
        if (img.isEmpty() || !QFileInfo::exists(img)) {
            r.message = QStringLiteral("Choose an image file first.");
            return r;
        }
        const QImage watermarkImage(img);
        if (watermarkImage.isNull()) {
            r.message = QStringLiteral("The selected image could not be decoded.");
            return r;
        }
        const double scale = std::clamp(pDouble(params, "scale", 0.35), 0.05, 1.0);
        const double opacity = std::clamp(pDouble(params, "opacity", 0.25), 0.02, 1.0);
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt1-ov.pdf"));
        QString e;
        if (!buildOverlay(ov, boxes, [&](int, const PageBox& b) {
                const double vw = (b.rot & 1) ? b.h : b.w;
                const double vh = (b.rot & 1) ? b.w : b.h;
                const double iw = vw * scale;
                const double ih = iw * double(watermarkImage.height()) / double(watermarkImage.width());
                OvItem it;
                it.kind = OvItem::Image;
                it.imagePath = img;
                it.imgW = iw;
                it.vx = (vw - iw) / 2.0;
                it.vy = (vh - ih) / 2.0;
                it.opacity = opacity;
                return QList<OvItem>{it};
            }, &e)) {
            QFile::remove(ov);
            r.message = QStringLiteral("Watermark failed: %1").arg(e);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("image watermark"));
        const bool ok = applyOverlay(srcPath, ov, dst, pwd, &e);
        QFile::remove(ov);
        if (!ok) { r.message = QStringLiteral("Watermark failed: %1").arg(e); return r; }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Image watermark stamped on %1 pages.").arg(n);
        return r;
    }

    // ── 17. Bates ──────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Bates)) {
        const QString prefix = pStr(params, "prefix", QStringLiteral("DOC"));
        const int start = pInt(params, "start", 1);
        const int digits = std::clamp(pInt(params, "digits", 6), 1, 12);
        const QString pos = pStr(params, "position", QStringLiteral("bottom-right"));
        const int size = std::clamp(pInt(params, "size", 9), 6, 36);
        const int margin = std::clamp(pInt(params, "margin", 24), 4, 200);
        const QString ov = QDir(outDir).filePath(stem + QStringLiteral(".trt1-ov.pdf"));
        QString e;
        const Anchor a = anchorOf(pos);
        if (!buildOverlay(ov, boxes, [&](int i, const PageBox& b) {
                const QString t = QStringLiteral("%1%2").arg(prefix)
                                      .arg(start + i, digits, 10, QLatin1Char('0'));
                return QList<OvItem>{placeText(b, a, t, size, margin, QColor(0, 0, 0), 1.0)};
            }, &e)) {
            QFile::remove(ov);
            r.message = QStringLiteral("Bates numbering failed: %1").arg(e);
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("bates"));
        const bool ok = applyOverlay(srcPath, ov, dst, pwd, &e);
        QFile::remove(ov);
        if (!ok) { r.message = QStringLiteral("Bates numbering failed: %1").arg(e); return r; }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Bates numbers added (%1%2 …).").arg(prefix)
                        .arg(start, digits, 10, QLatin1Char('0'));
        return r;
    }

    // ── 18. Cắt lề (Crop) ──────────────────────────────────────────────────
    if (opId == QLatin1String(op::Crop)) {
        const double l = qMax(0.0, pDouble(params, "left", 0));
        const double t = qMax(0.0, pDouble(params, "top", 0));
        const double rr = qMax(0.0, pDouble(params, "right", 0));
        const double bb = qMax(0.0, pDouble(params, "bottom", 0));
        if (l + rr <= 0 && t + bb <= 0) {
            r.message = QStringLiteral("Set at least one margin to crop.");
            return r;
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("cropped"));
        QPDF pdf;
        QString e;
        if (!openPdf(pdf, srcPath, pwd, &e)) { r.message = e; return r; }
        try {
            auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
            for (auto& ph : pages) {
                QPDFObjectHandle oh = ph.getObjectHandle();
                QPDFObjectHandle mb = inheritedKey(oh, "/MediaBox");
                if (!(mb.isArray() && mb.getArrayNItems() == 4)) continue;
                const double x0 = std::min(mb.getArrayItem(0).getNumericValue(), mb.getArrayItem(2).getNumericValue());
                const double y0 = std::min(mb.getArrayItem(1).getNumericValue(), mb.getArrayItem(3).getNumericValue());
                const double x1 = std::max(mb.getArrayItem(0).getNumericValue(), mb.getArrayItem(2).getNumericValue());
                const double y1 = std::max(mb.getArrayItem(1).getNumericValue(), mb.getArrayItem(3).getNumericValue());
                double cx0 = x0 + l, cy0 = y0 + bb, cx1 = x1 - rr, cy1 = y1 - t;
                if (cx1 - cx0 < 18) cx1 = cx0 + 18;      // giữ tối thiểu 18pt
                if (cy1 - cy0 < 18) cy1 = cy0 + 18;
                oh.replaceKey("/CropBox", QPDFObjectHandle::newFromRectangle(
                    QPDFObjectHandle::Rectangle(cx0, cy0, cx1, cy1)));
            }
            if (!writePdf(pdf, dst, &e)) { r.message = e; return r; }
        } catch (const std::exception& ex) {
            r.message = QStringLiteral("Crop failed: %1").arg(u8(ex.what()));
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Cropped %1 pt (L%2 T%3 R%4 B%5).")
                        .arg(QString::number(l + t + rr + bb)).arg(l).arg(t).arg(rr).arg(bb);
        return r;
    }

    // ── 19. N-up ───────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::NUp)) {
        const int perSheet = pInt(params, "n", 4);
        int cols = 2, rows = 2;
        if (perSheet == 2)      { cols = 2; rows = 1; }
        else if (perSheet == 4) { cols = 2; rows = 2; }
        else if (perSheet == 6) { cols = 3; rows = 2; }
        else if (perSheet == 9) { cols = 3; rows = 3; }
        else                    { cols = 2; rows = 2; }
        const QSizeF sheet = paperSize(pStr(params, "paper", QStringLiteral("A4")),
                                       pBool(params, "landscape", true));
        const double gap = qMax(0.0, pDouble(params, "gap", 8));
        const double margin = qMax(0.0, pDouble(params, "margin", 14));
        const double cw = (sheet.width()  - 2 * margin - gap * (cols - 1)) / cols;
        const double ch = (sheet.height() - 2 * margin - gap * (rows - 1)) / rows;
        const int sheets = (n + cols * rows - 1) / (cols * rows);
        QVector<SheetPlace> places;
        for (int i = 0; i < n; ++i) {
            const int s = i / (cols * rows);
            const int k = i % (cols * rows);
            const int c = k % cols, rrow = k / cols;
            SheetPlace sp;
            sp.page = i;
            sp.sheet = s;
            sp.x = margin + c * (cw + gap);
            sp.y = sheet.height() - margin - (rrow + 1) * ch - rrow * gap;
            sp.w = cw;
            sp.h = ch;
            places.append(sp);
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("%1-up").arg(cols * rows));
        QString e;
        if (!composeSheets(srcPath, pwd, places, sheets, sheet.width(), sheet.height(), dst, &e)) {
            r.message = QStringLiteral("N-up failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("%1 pages per sheet → %2 sheets.").arg(cols * rows).arg(sheets);
        return r;
    }

    // ── 20. Booklet ────────────────────────────────────────────────────────
    if (opId == QLatin1String(op::Booklet)) {
        const QSizeF sheet = paperSize(pStr(params, "paper", QStringLiteral("A4")), true);
        const double gap = qMax(0.0, pDouble(params, "gap", 10));
        const double margin = qMax(0.0, pDouble(params, "margin", 12));
        int padded = ((n + 3) / 4) * 4;
        if (padded < 4) padded = 4;
        const int sheets = padded / 4;
        const double cw = (sheet.width() - 2 * margin - gap) / 2.0;
        const double ch = sheet.height() - 2 * margin;
        QVector<SheetPlace> places;
        auto add = [&](int sheetIdx, bool left, int page1based) {
            if (page1based < 1 || page1based > n) return;   // trang trống thì bỏ
            SheetPlace sp;
            sp.page = page1based - 1;
            sp.sheet = sheetIdx;
            sp.x = left ? margin : (margin + cw + gap);
            sp.y = margin;
            sp.w = cw;
            sp.h = ch;
            places.append(sp);
        };
        for (int k = 0; k < sheets; ++k) {
            // mặt trước: [padded-2k] [2k+1]   — mặt sau: [2k+2] [padded-2k-1]
            add(2 * k,     true,  padded - 2 * k);
            add(2 * k,     false, 2 * k + 1);
            add(2 * k + 1, true,  2 * k + 2);
            add(2 * k + 1, false, padded - 2 * k - 1);
        }
        const QString dst = uniqueOut(outDir, stem, QStringLiteral("booklet"));
        QString e;
        if (!composeSheets(srcPath, pwd, places, sheets * 2, sheet.width(), sheet.height(), dst, &e)) {
            r.message = QStringLiteral("Booklet failed: %1").arg(e);
            return r;
        }
        r.ok = true;
        r.outputs << dst;
        r.message = QStringLiteral("Booklet: %1 pages → %2 sides (print double-sided, flip on short edge).")
                        .arg(n).arg(sheets * 2);
        return r;
    }

    r.message = QStringLiteral("Unknown tool: %1").arg(opId);
    return r;
}

}  // namespace pdftk
