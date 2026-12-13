// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 — Convert FROM PDF: ảnh / text / SVG / bảng
// ══════════════════════════════════════════════════════════════════════════════
#ifdef _WIN32
#  define NOMINMAX
#  define WIN32_LEAN_AND_MEAN
#endif
#include "PdfConvert.h"
#include "PdfiumLock.h"
#include "PdfCompare.h"     // pdfcmp::renderPage — dùng lại đường render đã kiểm
#include "PdfDocument.h"
#include "PdfiumLock.h"
#ifdef TORREADER_PRIVATE
#include "TableExtract.h"    // TR-AG19 mục 7: tách nhận diện sang TorReader_private
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QBuffer>
#include <QSaveFile>
#include <QXmlStreamWriter>

#include <webp/encode.h>
#include <tiffio.h>

#include <fpdfview.h>
#include <fpdf_text.h>
#include <fpdf_edit.h>
#include <fpdf_transformpage.h>

#include <algorithm>
#include <cmath>

namespace pdfconv {

// ── ghi ảnh ─────────────────────────────────────────────────────────────────

static bool saveWebp(const QImage& img, const QString& path, int quality, QString* err) {
    QImage src = img.convertToFormat(QImage::Format_RGB888);
    uint8_t* out = nullptr;
    size_t n = 0;
    if (quality >= 100) {
        n = WebPEncodeLosslessRGB(reinterpret_cast<const uint8_t*>(src.constBits()),
                                  src.width(), src.height(), src.bytesPerLine(), &out);
    } else {
        n = WebPEncodeRGB(reinterpret_cast<const uint8_t*>(src.constBits()),
                          src.width(), src.height(), src.bytesPerLine(),
                          float(std::clamp(quality, 1, 100)), &out);
    }
    if (n == 0 || !out) {
        if (err) *err = QStringLiteral("WebP encode failed");
        return false;
    }
    QSaveFile f(path);
    bool ok = f.open(QIODevice::WriteOnly);
    if (ok) ok = (f.write(reinterpret_cast<const char*>(out), qint64(n)) == qint64(n));
    if (ok) ok = f.commit();
    WebPFree(out);
    if (!ok && err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(path).fileName());
    return ok;
}

static bool saveTiff(const QImage& img, const QString& path, bool gray, QString* err) {
    const QByteArray native = QFile::encodeName(path);
    TIFF* tif = TIFFOpen(native.constData(), "w");
    if (!tif) {
        if (err) *err = QStringLiteral("cannot create %1").arg(QFileInfo(path).fileName());
        return false;
    }
    const QImage src = gray ? img.convertToFormat(QImage::Format_Grayscale8)
                            : img.convertToFormat(QImage::Format_RGB888);
    const int w = src.width(), h = src.height();
    const int spp = gray ? 1 : 3;
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(w));
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(h));
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(spp));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(8));
    TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, gray ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t(TIFFDefaultStripSize(tif, 0)));

    QByteArray row(size_t(w) * size_t(spp), Qt::Uninitialized);
    for (int y = 0; y < h; ++y) {
        const uchar* srcRow = src.constScanLine(y);
        if (src.bytesPerLine() == w * spp) {
            memcpy(row.data(), srcRow, size_t(w) * size_t(spp));
        } else {
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < spp; ++c)
                    row[size_t(x) * size_t(spp) + size_t(c)] = char(srcRow[x * spp + c]);
        }
        if (TIFFWriteScanline(tif, row.data(), uint32_t(y), 0) < 0) {
            TIFFClose(tif);
            if (err) *err = QStringLiteral("TIFF write failed at row %1").arg(y);
            return false;
        }
    }
    TIFFClose(tif);
    return true;
}

static bool saveImage(const QImage& img, const QString& path, ImageFmt fmt, int quality,
                      bool gray, QString* err) {
    switch (fmt) {
    case ImageFmt::Webp: return saveWebp(img, path, quality, err);
    case ImageFmt::Tiff: return saveTiff(img, path, gray, err);
    case ImageFmt::Jpg: {
        QImage s = gray ? img.convertToFormat(QImage::Format_Grayscale8) : img;
        if (!s.save(path, "JPG", std::clamp(quality, 1, 100))) {
            if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(path).fileName());
            return false;
        }
        return true;
    }
    case ImageFmt::Bmp:
        if (!img.save(path, "BMP")) {
            if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(path).fileName());
            return false;
        }
        return true;
    case ImageFmt::Png:
    default:
        if (!img.save(path, "PNG")) {
            if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(path).fileName());
            return false;
        }
        return true;
    }
}

bool pdfToImages(const QString& src, const ImageExportOptions& opt, const QString& outDir,
                 QStringList* written, QString* err) {
    PdfDocument doc;
    if (!doc.open(src, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(src).fileName());
        return false;
    }
    const int n = doc.pageCount();
    if (n <= 0) {
        if (err) *err = QStringLiteral("document has no page");
        return false;
    }
    QVector<int> pages = opt.pages;
    if (pages.isEmpty())
        for (int i = 0; i < n; ++i) pages.append(i);
    for (int p : pages) {
        if (p < 0 || p >= n) {
            if (err) *err = QStringLiteral("page %1 out of range (1..%2)").arg(p + 1).arg(n);
            return false;
        }
    }
    QDir().mkpath(outDir);
    const QString stem = safeFileName(opt.stem.isEmpty() ? QFileInfo(src).completeBaseName()
                                                         : opt.stem);
    const QString ext = fmtExt(opt.fmt);
    const int digits = std::max(3, int(QString::number(n).size()));

    for (int p : pages) {
        QImage img = pdfcmp::renderPage(src, p, opt.dpi);
        if (img.isNull()) {
            if (err) *err = QStringLiteral("cannot render page %1").arg(p + 1);
            return false;
        }
        const QString path = QDir(outDir).filePath(
            QStringLiteral("%1_p%2.%3").arg(stem)
                .arg(p + 1, digits, 10, QLatin1Char('0')).arg(ext));
        if (!saveImage(img, path, opt.fmt, opt.quality, opt.grayscale, err)) return false;
        if (written) written->append(path);
    }
    return true;
}

// ── chữ ─────────────────────────────────────────────────────────────────────

bool pdfToText(const QString& src, const QVector<int>& pages, bool pageMarkers,
               const QString& out, QString* err, int* charsOut) {
    PdfDocument doc;
    if (!doc.open(src, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(src).fileName());
        return false;
    }
    const int n = doc.pageCount();
    QVector<int> list = pages;
    if (list.isEmpty())
        for (int i = 0; i < n; ++i) list.append(i);

    QSaveFile f(out);
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(out).fileName());
        return false;
    }
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    int total = 0;
    for (int p : list) {
        if (p < 0 || p >= n) continue;
        QString pageText;
        {
            QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
            FPDF_PAGE page = FPDF_LoadPage(doc.raw(), p);
            if (page) {
                FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
                if (tp) {
                    const int count = FPDFText_CountChars(tp);
                    if (count > 0) {
                        QVector<ushort> buf(count + 1, 0);
                        const int got = FPDFText_GetText(tp, 0, count, buf.data());
                        pageText = QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.constData()),
                                                      std::max(0, got - 1));
                    }
                    FPDFText_ClosePage(tp);
                }
                FPDF_ClosePage(page);
            }
        }
        total += pageText.size();
        if (pageMarkers)
            ts << "=== page " << (p + 1) << " ===\n";
        ts << pageText;
        if (!pageText.endsWith(QLatin1Char('\n'))) ts << '\n';
        if (pageMarkers) ts << '\n';
    }
    ts.flush();
    if (!f.commit()) {
        if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(out).fileName());
        return false;
    }
    if (charsOut) *charsOut = total;
    return true;
}

// ── SVG vector ──────────────────────────────────────────────────────────────

bool pdfToSvg(const QString& src, int pageIndex, const QString& out, QString* err,
              int* pathsOut, int* textsOut) {
    PdfDocument doc;
    if (!doc.open(src, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(src).fileName());
        return false;
    }
    if (pageIndex < 0 || pageIndex >= doc.pageCount()) {
        if (err) *err = QStringLiteral("page %1 out of range").arg(pageIndex + 1);
        return false;
    }

    QString svg;
    int nPaths = 0, nTexts = 0;
    {
        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
        FPDF_PAGE page = FPDF_LoadPage(doc.raw(), pageIndex);
        if (!page) {
            if (err) *err = QStringLiteral("cannot load page %1").arg(pageIndex + 1);
            return false;
        }
        const double Wd = FPDF_GetPageWidth(page);    // khổ ĐÃ xoay
        const double Hd = FPDF_GetPageHeight(page);
        const int rot = FPDFPage_GetRotation(page);   // 0..3
        const double Wu = (rot == 1 || rot == 3) ? Hd : Wd;   // khổ CHƯA xoay
        const double Hu = (rot == 1 || rot == 3) ? Wd : Hd;

        // (x,y) trong không gian nội dung [gốc dưới-trái, y hướng lên]
        //   → (X,Y) trong SVG [gốc trên-trái, y hướng xuống]
        auto mapPt = [&](double x, double y, double* X, double* Y) {
            switch (rot) {
            case 1:  *X = y;        *Y = x;        break;   // /Rotate 90
            case 2:  *X = Wu - x;   *Y = y;        break;   // 180
            case 3:  *X = Hu - y;   *Y = Wu - x;   break;   // 270
            default: *X = x;        *Y = Hu - y;   break;   // 0
            }
        };

        QTextStream ts(&svg);
        ts.setEncoding(QStringConverter::Utf8);
        ts << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        ts << "<svg xmlns=\"http://www.w3.org/2000/svg\" version=\"1.1\" "
              "width=\"" << Wd << "\" height=\"" << Hd << "\" "
              "viewBox=\"0 0 " << Wd << " " << Hd << "\">\n";
        ts << "<title>" << QFileInfo(src).fileName().toHtmlEscaped()
           << " — page " << (pageIndex + 1) << "</title>\n";
        ts << "<rect x=\"0\" y=\"0\" width=\"" << Wd << "\" height=\"" << Hd
           << "\" fill=\"#ffffff\"/>\n";

        // ── đường vector ────────────────────────────────────────────────────
        ts << "<g fill=\"none\" stroke=\"#000000\">\n";
        const int nObj = FPDFPage_CountObjects(page);
        for (int i = 0; i < nObj; ++i) {
            FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
            if (!obj || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_PATH) continue;
            const int nSeg = FPDFPath_CountSegments(obj);
            if (nSeg <= 0) continue;

            QString d;
            d.reserve(nSeg * 24);
            bool open = false;
            double sx = 0, sy = 0, lastX = 0, lastY = 0;
            auto put = [&](double x, double y) {
                double X, Y;
                mapPt(x, y, &X, &Y);
                d += QStringLiteral("%1 %2 ").arg(X, 0, 'f', 2).arg(Y, 0, 'f', 2);
            };
            for (int s = 0; s < nSeg; ++s) {
                FPDF_PATHSEGMENT seg = FPDFPath_GetPathSegment(obj, s);
                if (!seg) continue;
                float x = 0, y = 0;
                if (!FPDFPathSegment_GetPoint(seg, &x, &y)) continue;
                const int type = FPDFPathSegment_GetType(seg);
                if (type == FPDF_SEGMENT_MOVETO) {
                    if (open) d += QStringLiteral("Z ");
                    d += QStringLiteral("M ");
                    put(x, y);
                    open = true;
                    sx = x; sy = y;
                } else if (type == FPDF_SEGMENT_LINETO) {
                    if (!open) { d += QStringLiteral("M "); put(x, y); open = true; sx = x; sy = y; }
                    else { d += QStringLiteral("L "); put(x, y); }
                } else {   // BEZIERTO — 3 điểm liên tiếp
                    if (!open) { d += QStringLiteral("M "); put(x, y); open = true; }
                    else {
                        d += QStringLiteral("C ");
                        put(x, y);
                        if (s + 1 < nSeg) {
                            FPDF_PATHSEGMENT s2 = FPDFPath_GetPathSegment(obj, s + 1);
                            float x2 = 0, y2 = 0;
                            if (s2 && FPDFPathSegment_GetPoint(s2, &x2, &y2)) { put(x2, y2); ++s; }
                        }
                        if (s + 1 < nSeg) {
                            FPDF_PATHSEGMENT s3 = FPDFPath_GetPathSegment(obj, s + 1);
                            float x3 = 0, y3 = 0;
                            if (s3 && FPDFPathSegment_GetPoint(s3, &x3, &y3)) { put(x3, y3); ++s; }
                        }
                    }
                }
                lastX = x; lastY = y;
            }
            if (open && (std::fabs(lastX - sx) > 0.01 || std::fabs(lastY - sy) > 0.01))
                d += QStringLiteral("Z");
            if (d.isEmpty()) continue;

            unsigned int fr = 0, fg = 0, fb = 0, fa = 255;
            const bool hasFill = FPDFPageObj_GetFillColor(obj, &fr, &fg, &fb, &fa) != 0;
            unsigned int sr = 0, sg = 0, sb = 0, sa = 255;
            const bool hasStroke = FPDFPageObj_GetStrokeColor(obj, &sr, &sg, &sb, &sa) != 0;
            float lw = 0;
            FPDFPageObj_GetStrokeWidth(obj, &lw);

            QString style;
            if (hasFill && fa > 0)
                style += QStringLiteral("fill=\"#%1%2%3\" fill-opacity=\"%4\" ")
                             .arg(fr, 2, 16, QLatin1Char('0'))
                             .arg(fg, 2, 16, QLatin1Char('0'))
                             .arg(fb, 2, 16, QLatin1Char('0'))
                             .arg(fa / 255.0, 0, 'f', 2);
            else
                style += QStringLiteral("fill=\"none\" ");
            if (hasStroke && sa > 0)
                style += QStringLiteral("stroke=\"#%1%2%3\" stroke-opacity=\"%4\" ")
                             .arg(sr, 2, 16, QLatin1Char('0'))
                             .arg(sg, 2, 16, QLatin1Char('0'))
                             .arg(sb, 2, 16, QLatin1Char('0'))
                             .arg(sa / 255.0, 0, 'f', 2);
            else
                style += QStringLiteral("stroke=\"none\" ");
            if (lw > 0) style += QStringLiteral("stroke-width=\"%1\" ").arg(lw, 0, 'f', 2);

            ts << "<path " << style << "d=\"" << d.trimmed() << "\"/>\n";
            ++nPaths;
        }
        ts << "</g>\n";

        // ── chữ ─────────────────────────────────────────────────────────────
        ts << "<g fill=\"#000000\">\n";
        FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
        if (tp) {
            const int count = FPDFText_CountChars(tp);
            int i = 0;
            while (i < count) {
                // Gom các ký tự cùng hàng (cùng baseline) thành một <text>.
                // Thứ tự tham số PDFium là (left, right, bottom, top).
                double l = 0, b = 0, r = 0, t = 0;
                if (!FPDFText_GetCharBox(tp, i, &l, &r, &b, &t)) { ++i; continue; }
                const double baseline = b;
                QString run;
                double runL = l, runR = r, runT = t, runB = b;
                int j = i;
                while (j < count) {
                    double cl = 0, cb = 0, cr = 0, ct = 0;
                    if (!FPDFText_GetCharBox(tp, j, &cl, &cr, &cb, &ct)) break;
                    if (std::fabs(cb - baseline) > std::max(1.0, (t - b) * 0.4)) break;
                    unsigned int ch = FPDFText_GetUnicode(tp, j);
                    if (ch == 0) { ++j; continue; }
                    if (ch == '\r' || ch == '\n') { ++j; break; }
                    run += QString::fromUcs4(&ch, 1);
                    runR = cr;
                    runT = std::max(runT, ct);
                    runB = std::min(runB, cb);
                    ++j;
                }
                if (!run.trimmed().isEmpty()) {
                    double X, Y;
                    mapPt(runL, baseline, &X, &Y);
                    const double fs = std::max(1.0, runT - runB);
                    ts << "<text x=\"" << X << "\" y=\"" << Y << "\" font-size=\"" << fs
                       << "\" font-family=\"Helvetica, Arial, sans-serif\">"
                       << run.toHtmlEscaped() << "</text>\n";
                    ++nTexts;
                }
                i = std::max(j, i + 1);
            }
            FPDFText_ClosePage(tp);
        }
        ts << "</g>\n</svg>\n";
        FPDF_ClosePage(page);
    }

    QSaveFile f(out);
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(out).fileName());
        return false;
    }
    const QByteArray data = svg.toUtf8();
    if (f.write(data) != data.size() || !f.commit()) {
        if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(out).fileName());
        return false;
    }
    if (pathsOut) *pathsOut = nPaths;
    if (textsOut) *textsOut = nTexts;
    return true;
}

// ── bảng → CSV / xlsx ───────────────────────────────────────────────────────
// TR-AG19 mục 7: TableExtract thuộc mã nhận diện (TorReader_private). Bản công
// khai thiếu private dir ⇒ pdfTables trả lỗi có lý do thay vì không build được.
bool pdfTables(const QString& src, const QVector<int>& pages, bool asXlsx,
               const QString& out, QString* err, int* rowsOut, int* tablesOut) {
#ifdef TORREADER_PRIVATE
    PdfDocument doc;
    if (!doc.open(src, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(src).fileName());
        return false;
    }
    const int n = doc.pageCount();
    QVector<int> list = pages;
    if (list.isEmpty())
        for (int i = 0; i < n; ++i) list.append(i);

    tablex::Grid merged;
    int tables = 0;
    for (int p : list) {
        if (p < 0 || p >= n) continue;
        // Table extraction accepts native PDF coordinates, not rotated display size.
        QRectF region;
        {
            TimedPdfiumLock lock(__FILE__, __LINE__, p);
            FPDF_PAGE page = FPDF_LoadPage(doc.raw(), p);
            float left = 0, bottom = 0, right = 0, top = 0;
            if (page) {
                if (FPDFPage_GetCropBox(page, &left, &bottom, &right, &top) ||
                    FPDFPage_GetMediaBox(page, &left, &bottom, &right, &top))
                    region = QRectF(left, bottom, right - left, top - bottom);
                FPDF_ClosePage(page);
            }
        }
        if (region.isEmpty()) continue;
        tablex::Result r = tablex::extractRegion(doc.raw(), p, region, false);
        if (!r.ok()) continue;
        ++tables;
        if (list.size() > 1)
            merged.rows.append(QVector<QString>{QStringLiteral("# page %1").arg(p + 1)});
        for (const auto& row : r.grid.rows) merged.rows.append(row);
    }
    if (merged.rows.isEmpty()) {
        if (err) *err = QStringLiteral("no table found on the selected page(s)");
        return false;
    }
    bool ok = asXlsx ? tablex::writeXlsx(out, merged, err)
                     : [&] {
                           QSaveFile f(out);
                           if (!f.open(QIODevice::WriteOnly)) return false;
                           const QByteArray d = tablex::toCsv(merged).toUtf8();
                           const bool w = f.write(d) == d.size() && f.commit();
                           return w;
                       }();
    if (!ok && err && err->isEmpty())
        *err = QStringLiteral("cannot write %1").arg(QFileInfo(out).fileName());
    if (rowsOut) *rowsOut = merged.rows.size();
    if (tablesOut) *tablesOut = tables;
    return ok;
#else
    Q_UNUSED(src); Q_UNUSED(pages); Q_UNUSED(asXlsx); Q_UNUSED(out);
    if (err) *err = QStringLiteral("table extraction is not included in this public build");
    return false;
#endif
}

}  // namespace pdfconv
