#pragma once

#include <QString>
#include <QJsonObject>
#include <QRegularExpression>
#include <vector>
#include <fpdfview.h>
#include <fpdf_edit.h>
#include <fpdf_transformpage.h>
#include <fpdf_text.h>
#include "OcrEngine.h"

// Caller owns the PDFium lock and page/text-page lifetime.
inline QString sheetCatalogText(FPDF_PAGE page, FPDF_TEXTPAGE textPage) {
    float l = 0, b = 0, r = 0, t = 0;
    if (!FPDFPage_GetCropBox(page, &l, &b, &r, &t)
        && !FPDFPage_GetMediaBox(page, &l, &b, &r, &t)) return {};
    const double w = r - l, h = t - b;
    if (w <= 0 || h <= 0) return {};
    const int rotation = (FPDFPage_GetRotation(page) % 4 + 4) % 4;
    double left = l, bottom = b, right = r, top = t;
    switch (rotation) {
    case 1: left = l + w * .50; bottom = b + h * .82; break;
    case 2: right = l + w * .18; bottom = b + h * .70; break;
    case 3: right = l + w * .50; top = b + h * .18; break;
    default: left = l + w * .82; top = b + h * .30; break;
    }
    const int count = FPDFText_GetBoundedText(textPage, left, top, right, bottom, nullptr, 0);
    if (count <= 0) return {};
    std::vector<unsigned short> chars(size_t(count) + 1, 0);
    const int n = FPDFText_GetBoundedText(textPage, left, top, right, bottom, chars.data(), count + 1);
    return QString::fromUtf16(reinterpret_cast<const char16_t*>(chars.data()), qMax(0, n))
        .remove(QChar(0)).normalized(QString::NormalizationForm_C);
}

inline QJsonObject sheetCatalogFields(const QString& raw) {
    static const QRegularExpression sheetCode(QStringLiteral("\\b(?:DD_)?TW[A-Z]_([A-Z]{2})_[A-Z]{2}[_-]\\s*\\d+[a-z]?\\b"));
    const auto code = sheetCode.match(raw);
    QString number = code.captured().remove(QRegularExpression(QStringLiteral("\\s+")));
    if (!number.isEmpty() && !number.startsWith(QStringLiteral("DD_")) && raw.contains(QStringLiteral("DD_")))
        number.prepend(QStringLiteral("DD_"));
    const auto lines = raw.split(QRegularExpression(QStringLiteral("[\\r\\n]+")), Qt::SkipEmptyParts);
    QStringList title;
    bool collecting = false;
    for (const auto& line : lines) {
        const QString value = line.trimmed();
        if (QRegularExpression(QStringLiteral("^(MẶT BẰNG|MẶT CẮT|MB KÝ HIỆU|KHỐI [A-Z][- ]|CHI TIẾT|THỐNG KÊ)"))
                .match(value).hasMatch()) collecting = true;
        if (!collecting) continue;
        const auto inlineCode = sheetCode.match(value);
        if (inlineCode.hasMatch()) {
            const QString prefix = value.left(inlineCode.capturedStart()).trimmed();
            if (!prefix.isEmpty()) title.append(prefix);
            break;
        }
        if (value == QStringLiteral("DD_")
            || value == QStringLiteral("THÁP A") || value == QStringLiteral("TOWER A")
            || value == QStringLiteral("THÁP B") || value == QStringLiteral("TOWER B")
            || value.startsWith(QStringLiteral("Tl:")) || value.startsWith(QStringLiteral("Sc:"))
            || value.startsWith(QStringLiteral("LÊ THANH"))) break;
        title.append(value);
    }
    // Preserve the literal discipline token; do not expand AR to a name absent from the crop.
    return QJsonObject{{"drawing_no", number}, {"title", title.join(QLatin1Char(' '))},
                       {"discipline", raw.contains(QStringLiteral("KIẾN TRÚC"))
                           ? QStringLiteral("KIẾN TRÚC") : code.captured(1)}};
}

// Called with the PDFium lock held. Look for a small vector glyph immediately
// after a horizontal identifier; text-only identifiers do not need raster OCR.
inline QRectF sheetCatalogVectorCodeRegion(FPDF_PAGE page, FPDF_TEXTPAGE tp,
                                           const QJsonObject& fields) {
    const QString code = fields.value("drawing_no").toString();
    if (!page || !tp || code.isEmpty()) return {};
    const FPDF_SCHHANDLE search = FPDFText_FindStart(tp,
        reinterpret_cast<FPDF_WIDESTRING>(code.utf16()), 0, 0);
    if (!search) return {};
    QRectF box;
    if (FPDFText_FindNext(search)) {
        const int first = FPDFText_GetSchResultIndex(search);
        const int count = FPDFText_GetSchCount(search);
        for (int i = first; i < first + count; ++i) {
            double l, r, b, t;
            if (FPDFText_GetCharBox(tp, i, &l, &r, &b, &t))
                box = box.united(QRectF(l, b, r-l, t-b));
        }
    }
    FPDFText_FindClose(search);
    if (box.isEmpty() || box.width() < box.height()*3) return {};
    const QRectF tail(box.right()-.5, box.top()-1, 12, box.height()+2);
    bool found = false;
    for (int i = 0; i < FPDFPage_CountObjects(page); ++i) {
        FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
        if (FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_PATH) continue;
        float l, b, r, t;
        if (!FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) continue;
        const QRectF path(l,b,r-l,t-b);
        if (path.width() <= 12 && path.height() <= box.height()*1.5
            && path.intersects(tail)) { found = true; break; }
    }
    return found ? box.adjusted(-2,-2,12,2) : QRectF();
}

// No PDFium lock may be held here: recognizeRegion owns its render lock.
inline QJsonObject sheetCatalogCompleteVectorCode(FPDF_DOCUMENT doc, int index,
                                                   QJsonObject fields, const QRectF& region) {
    if (region.isEmpty() || !OcrEngine::available(nullptr)) return fields;
    const QString original = fields.value("drawing_no").toString();
    QString compactOriginal = original;
    compactOriginal.remove(QRegularExpression(QStringLiteral("[_\\s-]+")));
    const auto words = OcrEngine::recognizeRegion(doc, index, region, QStringLiteral("eng"), 400, nullptr);
    QString joined;
    for (const auto& word : words) joined += word.text;
    joined = joined.toUpper();
    joined.remove(QRegularExpression(QStringLiteral("[_\\s-]+")));
    const int start = joined.indexOf(compactOriginal);
    if (start >= 0) {
        const QString suffix = joined.mid(start + compactOriginal.size());
        if (QRegularExpression(QStringLiteral("^\\d$")).match(suffix).hasMatch()) {
            fields.insert("drawing_no", original + suffix);
            fields.insert("drawing_no_text", original);
            fields.insert("drawing_no_source", QStringLiteral("text+region_ocr"));
        }
    }
    return fields;
}
