// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 — Redact: xoá thật đối tượng nằm trong vùng chọn
// ══════════════════════════════════════════════════════════════════════════════
#ifdef _WIN32
#  define NOMINMAX
#  define WIN32_LEAN_AND_MEAN
#endif
#include "PdfRedact.h"
#include "PdfDocument.h"
#include "PdfiumLock.h"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QSaveFile>
#include <QTextStream>

#include <fpdfview.h>
#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdf_save.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pdfredact {

namespace {

struct MemWriter : public FPDF_FILEWRITE {
    QByteArray data;
};

int writeBlock(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    auto* w = static_cast<MemWriter*>(self);
    w->data.append(static_cast<const char*>(data), int(size));
    return 1;
}

bool rectsIntersect(const QRectF& a, const QRectF& b) {
    return a.intersects(b);
}

// Hộp bao của một đối tượng trang, ở toạ độ trang (point).
bool objBounds(FPDF_PAGEOBJECT obj, QRectF* out) {
    float l = 0, b = 0, r = 0, t = 0;
    if (!FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) return false;
    *out = QRectF(QPointF(l, b), QPointF(r, t)).normalized();
    return out->width() > 0.01 || out->height() > 0.01;
}

// Vẽ ô đen lên trang bằng một đối tượng đường.
void addBlackBox(FPDF_PAGE page, const QRectF& r) {
    FPDF_PAGEOBJECT obj = FPDFPageObj_CreateNewRect(float(r.left()), float(r.top()),
                                                    float(r.width()), float(r.height()));
    if (!obj) return;
    FPDFPageObj_SetFillColor(obj, 0, 0, 0, 255);
    FPDFPath_SetDrawMode(obj, FPDF_FILLMODE_ALTERNATE, false);
    FPDFPage_InsertObject(page, obj);
}

}  // namespace

QVector<Hit> findText(const QString& path, const QString& query, bool matchCase, QString* err,
                      int maxHits) {
    QVector<Hit> hits;
    if (query.isEmpty()) return hits;
    PdfDocument doc;
    if (!doc.open(path, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
        return hits;
    }
    QMutexLocker lk(&s_pdfiumMutex);
    for (int p = 0; p < doc.pageCount(); ++p) {
        FPDF_PAGE page = FPDF_LoadPage(doc.raw(), p);
        if (!page) continue;
        FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
        if (tp) {
            // Dựng chuỗi trang 1:1 với chỉ số ký tự của PDFium.
            // KHÔNG dùng FPDFText_GetText: hàm đó chèn CR/LF vào chuỗi nên
            // chỉ số chuỗi lệch với chỉ số ký tự, ghép hộp bao sẽ sai.
            const int n = FPDFText_CountChars(tp);
            QString flat;
            flat.reserve(n);
            for (int i = 0; i < n; ++i) {
                const unsigned int u = FPDFText_GetUnicode(tp, i);
                flat.append((u == 0 || u == '\r' || u == '\n') ? QLatin1Char(' ')
                                                              : QChar(char16_t(u)));
            }
            const Qt::CaseSensitivity cs = matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
            int from = 0;
            while (hits.size() < maxHits) {
                const int at = flat.indexOf(query, from, cs);
                if (at < 0) break;
                from = at + std::max<int>(1, int(query.size()));
                // CountRects/GetRect tự gộp các ô ký tự cùng dòng ⇒ mỗi
                // dòng của đoạn khớp là một hình chữ nhật gọn.
                const int nr = FPDFText_CountRects(tp, at, int(query.size()));
                for (int ri = 0; ri < nr && hits.size() < maxHits; ++ri) {
                    double l = 0, t = 0, r = 0, b = 0;
                    if (!FPDFText_GetRect(tp, ri, &l, &t, &r, &b)) continue;
                    Hit h;
                    h.page = p;
                    h.rectPt = QRectF(QPointF(l, t), QPointF(r, b)).normalized();
                    if (h.rectPt.width() <= 0.0 || h.rectPt.height() <= 0.0) continue;
                    h.text = flat.mid(at, int(query.size()));
                    hits.append(h);
                }
            }
            FPDFText_ClosePage(tp);
        }
        FPDF_ClosePage(page);
    }
    return hits;
}

int textCharsIn(const QString& path, int pageIndex, const QRectF& rectPt, QString* err) {
    PdfDocument doc;
    if (!doc.open(path, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
        return -1;
    }
    if (pageIndex < 0 || pageIndex >= doc.pageCount()) return -1;
    int inside = 0;
    QMutexLocker lk(&s_pdfiumMutex);
    FPDF_PAGE page = FPDF_LoadPage(doc.raw(), pageIndex);
    if (!page) return -1;
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
    if (tp) {
        const int n = FPDFText_CountChars(tp);
        for (int i = 0; i < n; ++i) {
            // Thứ tự tham số của PDFium là (left, right, bottom, top).
            double l = 0, r = 0, b = 0, t = 0;
            if (!FPDFText_GetCharBox(tp, i, &l, &r, &b, &t)) continue;
            const QRectF cb(QPointF(l, b), QPointF(r, t));
            if (rectPt.contains(cb.center())) ++inside;
        }
        FPDFText_ClosePage(tp);
    }
    FPDF_ClosePage(page);
    return inside;
}

bool apply(const QString& src, const QVector<Box>& boxes, bool drawBlack, const QString& out,
           Report* rep, QString* err) {
    if (boxes.isEmpty()) {
        if (err) *err = QStringLiteral("no area selected");
        return false;
    }
    PdfDocument doc;
    if (!doc.open(src, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(src).fileName());
        return false;
    }
    Report local;

    {
        QMutexLocker lk(&s_pdfiumMutex);
        // Gom vùng theo trang.
        QHash<int, QVector<QRectF>> perPage;
        for (const Box& b : boxes) {
            if (b.page >= 0 && b.page < doc.pageCount())
                perPage[b.page].append(b.rectPt.normalized());
        }

        for (auto it = perPage.constBegin(); it != perPage.constEnd(); ++it) {
            const int p = it.key();
            const QVector<QRectF>& rects = it.value();
            FPDF_PAGE page = FPDF_LoadPage(doc.raw(), p);
            if (!page) continue;

            // Lượt 1: có ảnh chồng lấn không? (ảnh không cắt được từng phần)
            bool needFlatten = false;
            const int nObj = FPDFPage_CountObjects(page);
            for (int i = 0; i < nObj && !needFlatten; ++i) {
                FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
                if (!obj || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE) continue;
                QRectF ob;
                if (!objBounds(obj, &ob)) continue;
                for (const QRectF& r : rects)
                    if (rectsIntersect(ob, r)) { needFlatten = true; break; }
            }

            if (needFlatten) {
                // Raster hoá cả trang rồi vẽ ô đen vào ảnh: lớp chữ của trang mất
                // hoàn toàn nên chắc chắn không còn nội dung bên dưới.
                const double W = FPDF_GetPageWidth(page);
                const double H = FPDF_GetPageHeight(page);
                const int dpi = 200;
                const double sc = dpi / 72.0;
                const int pxW = std::max(1, int(std::lround(W * sc)));
                const int pxH = std::max(1, int(std::lround(H * sc)));
                QImage img(pxW, pxH, QImage::Format_RGB32);
                img.fill(Qt::white);
                FPDF_BITMAP bmp = FPDFBitmap_CreateEx(pxW, pxH, FPDFBitmap_BGR,
                                                      img.bits(), img.bytesPerLine());
                if (bmp) {
                    FPDFBitmap_FillRect(bmp, 0, 0, pxW, pxH, 0xFFFFFFFF);
                    FPDF_RenderPageBitmap(bmp, page, 0, 0, pxW, pxH, 0, FPDF_ANNOT);
                    FPDFBitmap_Destroy(bmp);
                }
                {
                    QPainter pt(&img);
                    pt.setPen(Qt::NoPen);
                    pt.setBrush(Qt::black);
                    for (const QRectF& r : rects) {
                        // toạ độ trang (gốc dưới-trái) → pixel ảnh (gốc trên-trái)
                        const QRectF pr((r.left()) * sc, (H - r.top()) * sc,
                                        r.width() * sc, r.height() * sc);
                        pt.drawRect(pr);
                    }
                    pt.end();
                }
                // Bỏ hết đối tượng cũ, thay bằng một ảnh duy nhất.
                while (FPDFPage_CountObjects(page) > 0)
                    FPDFPage_RemoveObject(page, FPDFPage_GetObject(page, 0));
                FPDF_PAGEOBJECT imgObj = FPDFPageObj_NewImageObj(doc.raw());
                if (imgObj) {
                    FPDF_BITMAP nb = FPDFBitmap_CreateEx(pxW, pxH, FPDFBitmap_BGR,
                                                         img.bits(), img.bytesPerLine());
                    if (nb) {
                        FPDFImageObj_SetBitmap(&page, 1, imgObj, nb);
                        FPDFBitmap_Destroy(nb);
                    }
                    FS_MATRIX m{float(W / pxW), 0, 0, float(H / pxH), 0, 0};
                    FPDFPageObj_SetMatrix(imgObj, &m);
                    FPDFPage_InsertObject(page, imgObj);
                }
                FPDFPage_GenerateContent(page);
                ++local.pagesFlattened;
                ++local.pagesTouched;
                local.notes.append(QStringLiteral("page %1: flattened (image overlap)").arg(p + 1));
                FPDF_ClosePage(page);
                continue;
            }

            // Lượt 2: xoá từng đối tượng chữ/đường nằm trong vùng.
            int removedHere = 0;
            for (int i = FPDFPage_CountObjects(page) - 1; i >= 0; --i) {
                FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
                if (!obj) continue;
                const int type = FPDFPageObj_GetType(obj);
                if (type != FPDF_PAGEOBJ_TEXT && type != FPDF_PAGEOBJ_PATH) continue;
                QRectF ob;
                if (!objBounds(obj, &ob)) continue;
                bool hit = false;
                for (const QRectF& r : rects)
                    if (rectsIntersect(ob, r)) { hit = true; break; }
                if (!hit) continue;
                // Chỉ xoá khi đối tượng nằm PHẦN LỚN trong vùng (tránh xoá cả bản vẽ
                // vì một nét kẻ dài chạy ngang qua vùng chọn).
                double area = ob.width() * ob.height();
                double inside = 0;
                for (const QRectF& r : rects) {
                    const QRectF in = ob.intersected(r);
                    if (!in.isEmpty()) inside += in.width() * in.height();
                }
                if (area > 0.01 && inside / area < 0.45) continue;
                if (type == FPDF_PAGEOBJ_TEXT) ++local.textRemoved;
                else ++local.pathsRemoved;
                FPDFPage_RemoveObject(page, obj);
                ++removedHere;
            }
            if (drawBlack) {
                for (const QRectF& r : rects) {
                    addBlackBox(page, r);
                    ++local.boxesDrawn;
                }
            }
            FPDFPage_GenerateContent(page);
            if (removedHere > 0 || drawBlack) {
                ++local.pagesTouched;
                local.notes.append(QStringLiteral("page %1: %2 object(s) removed")
                                       .arg(p + 1).arg(removedHere));
            }
            FPDF_ClosePage(page);
        }

        // Ghi ra tệp mới.
        MemWriter w{};
        w.version = 1;
        w.WriteBlock = &writeBlock;
        if (!FPDF_SaveAsCopy(doc.raw(), &w, FPDF_NO_INCREMENTAL)) {
            if (err) *err = QStringLiteral("cannot save the redacted file");
            return false;
        }
        QSaveFile f(out);
        if (!f.open(QIODevice::WriteOnly) || f.write(w.data) != w.data.size() || !f.commit()) {
            if (err) *err = QStringLiteral("cannot write %1").arg(QFileInfo(out).fileName());
            return false;
        }
    }

    if (rep) *rep = local;
    return local.pagesTouched > 0;
}

}  // namespace pdfredact
