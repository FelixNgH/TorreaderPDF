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
#include "edit/EditRedact.h"

#include <QFileInfo>

#include <fpdfview.h>
#include <fpdf_text.h>

#include <algorithm>

namespace pdfredact {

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
    for (int p = 0; p < doc.pageCount() && hits.size() < maxHits; ++p) {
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
            if (FPDFText_IsGenerated(tp, i) == 1) continue;
            // Thứ tự tham số của PDFium là (left, right, bottom, top).
            double l = 0, r = 0, b = 0, t = 0;
            if (!FPDFText_GetCharBox(tp, i, &l, &r, &b, &t)) continue;
            const QRectF cb(QPointF(l, b), QPointF(r, t));
            if (rectPt.intersects(cb.normalized())) ++inside;
        }
        FPDFText_ClosePage(tp);
    }
    FPDF_ClosePage(page);
    return inside;
}

bool apply(const QString& src, const QVector<Box>& boxes, bool drawBlack, const QString& out,
           Report* rep, QString* err) {
    QMutexLocker lock(&s_pdfiumMutex);
    auto session = tr::edit::EditDocument::openCopy(src, err);
    if (!session) return false;
    auto operation = std::make_unique<tr::edit::Redact>(boxes, drawBlack);
    const auto* result = operation.get();
    if (!session->opLog().execute(std::move(operation), err)
        || !session->saveAs(out, tr::edit::SaveMode::NewFile, err)) return false;
    if (rep) *rep = result->report();
    return true;
}

}  // namespace pdfredact
