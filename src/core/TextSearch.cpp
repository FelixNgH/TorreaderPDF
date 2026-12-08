#include "TextSearch.h"
#include "PdfCoords.h"
#include "PdfiumLock.h"
#include "DocTaskGate.h"
#include "Bisect.h"
#include <QtConcurrent>
#include <QMutex>
#include <QThread>
#include <QVector>
#include <algorithm>
#include <vector>
#include <fpdf_text.h>
#include <fpdf_edit.h>

extern QMutex s_pdfiumMutex;

TextSearch::TextSearch(QObject* parent) : QObject(parent) {}

void TextSearch::cancel() { m_cancelled.storeRelaxed(1); }

namespace {

// Bang anh xa chuoi da gap (bo dau) -> chi so ky tu GOC. Mot ky tu goc co the
// No RA nhieu diem sau NFD (vd "Ặ" -> A + dau to hop), nen bang nay ghi theo
// TUNG diem ma da gap (sau khi bo dau to hop Mn + thuong) ve chi so ky tu goc.
// 'd'/'D' (U+0111/U+0110) khong phai dau to hop — dich tay sang d/D.
struct FoldMap {
    QString folded;            // chuoi da gap: bo dau + thuong
    QVector<int> foldedToOrig; // folded[i] thuoc ky tu GOC nao
};

FoldMap buildFoldMap(const QString& text) {
    FoldMap out;
    out.foldedToOrig.reserve(text.size());
    for (int i = 0; i < text.size(); ) {
        const int origIdx = i;
        uint cp = text.at(i).unicode();
        int step = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size()
            && text.at(i + 1).unicode() >= 0xDC00 && text.at(i + 1).unicode() <= 0xDFFF) {
            cp = QChar::surrogateToUcs4(text.at(i), text.at(i + 1));
            step = 2;
        }
        if (cp == 0x0111) cp = 0x0064;      // d
        else if (cp == 0x0110) cp = 0x0044; // D

        // PDFium FindStart BO QUA ky tu xuong dong khi so khop (PDFium chen
        // \r\n vao char list giua cac text run). Giong vay de khong sot ket
        // qua bi tach dong (CAD hay tach "MẶT" thanh "M\r\nẶT").
        if (cp == 0x000D || cp == 0x000A) { i += step; continue; }

        const char32_t oneCp = char32_t(cp);
        const QString nfd = QString::fromUcs4(&oneCp, 1).normalized(QString::NormalizationForm_D);
        for (const QChar& c : nfd) {
            if (QChar::category(c.unicode()) == QChar::Mark_NonSpacing)
                continue;
            const QString lower = QString(c).toLower();
            for (const QChar& lc : lower) {
                out.folded.append(lc);
                out.foldedToOrig.append(origIdx);
            }
        }
        i += step;
    }
    return out;
}

} // namespace (FoldMap)

// Z4 vong 2 (GOP_Y vong 15 muc 8a): HIGHLIGHT THIEU KY TU — FPDFText_CountRects
// voi van ban CAD (chu dat theo tung ky tu) tra ve rect SAI: do voi 3FL.pdf, tu
// "AJINOMOTO" (charCount=9 dung) tra 2 rect — mot manh 2.9pt lech cho khac va mot
// rect chi ~7/9 ky tu → highlight chỉ phủ "AJINOM". Sửa: tự tính rect theo TỪNG
// KY TU bang FPDFText_GetCharBox roi gop theo DONG (nhom theo bottom), khong tin
// CountRects. Khong doi ket qua tim (charIdx/charCount/snippet giu nguyen).
namespace {

QVector<QRectF> buildRectsForRange(FPDF_TEXTPAGE textPage, int charIdx, int charCount,
                                   double dispW, double dispH, int pageRot,
                                   const QPointF& box) {
    struct LineGroup {
        double l = 0, r = 0, b = 0, t = 0;
        QVector<int> chars;   // TAT CA ky tu thuoc nhom (kem ky tu nuoi)
        QVector<int> pos;     // ky tu co box VI TRI THAT da gop vao l/r/b/t
    };
    QVector<LineGroup> groups;
    QVector<int> orphan;      // ky tu khong co box dung (box rong/lac) — xet rieng
    for (int c = charIdx; c < charIdx + charCount; ++c) {
        double l = 0, r = 0, b = 0, t = 0;
        if (!FPDFText_GetCharBox(textPage, c, &l, &r, &b, &t)) { orphan.append(c); continue; }
        // Vong 16 (Z4): CAD PDF co ky tu co box LAT (right < left) — chuan hoa
        // min/max; chi bo khi box do rong/cao ~0 (ky tu ao \r\n hoac glyph khai
        // thieu vi tri — 3FL.pdf: 'A','J','I' cua "AJINOMOTO").
        if (l > r) std::swap(l, r);
        if (b > t) std::swap(b, t);
        if (r - l <= 0.01 || t - b <= 0.01) { orphan.append(c); continue; }
        bool merged = false;
        for (auto& g : groups) {
            const double halfH = qMax(1.0, (t - b)) * 0.5;
            if (qAbs(b - g.b) <= halfH || qAbs(t - g.t) <= halfH) {
                g.l = qMin(g.l, l); g.r = qMax(g.r, r);
                g.b = qMin(g.b, b); g.t = qMax(g.t, t);
                g.chars.append(c);
                g.pos.append(c);
                merged = true;
                break;
            }
        }
        if (!merged) groups.append({l, r, b, t, {c}, {c}});
    }
    // Gán ký tự mồ côi / nhóm 1 ký tự lạc vào nhóm GẦN NHẤT theo chỉ số ký tự:
    // vd 3FL.pdf 'A' có box lạc (577,725) còn 'J','I' box rỗng — cả 3 thuộc từ ở
    // dòng chính (ký tự 377-382). Giới hạn: chỉ nhận khi khoảng cách chỉ số
    // <= charCount (không chạy ra ngoài phạm vi match).
    const int last = charIdx + charCount - 1;
    QVector<LineGroup> main;              // nhom duoc giu
    for (int gi = 0; gi < groups.size(); ++gi) {
        auto g = groups[gi];
        if (g.chars.size() > 1 || groups.size() == 1) { main.append(g); continue; }
        // nhom 1 ky tu: tim nhom khac co thanh vien gan nhat
        int best = -1, bestDist = charCount + 2;
        for (int gj = 0; gj < groups.size(); ++gj) {
            if (gj == gi || groups[gj].chars.size() < 2) continue;
            for (int m : groups[gj].chars)
                for (int c : g.chars) {
                    const int d = qAbs(m - c);
                    if (d < bestDist) { bestDist = d; best = gj; }
                }
        }
        if (best >= 0) orphan.append(g.chars[0]);   // nhap lai o duoi
        else main.append(g);                        // khong co nhom nao gan — giu nguyen
    }
    for (int c : orphan) {
        int best = -1, bestDist = charCount + 2;
        for (int gi = 0; gi < main.size(); ++gi)
            for (int m : main[gi].chars) {
                const int d = qAbs(m - c);
                if (d < bestDist) { bestDist = d; best = gi; }
            }
        if (best >= 0) main[best].chars.append(c);
    }
    // Vuot box cho phan ky tu bi mat vi tri: PDF CAD nay dat cac glyph bang vi tri
    // tuyet doi nhung PDFium lap chi so ky tu LECH so voi glyph (do 3FL.pdf: 9 ky tu
    // "AJINOMOTO" nhung box dung chi cho 6 ky tu DAU — box cua 6 ky tu sau do nam o
    // 3 chi so LIEN SAU match). Neu co orphan: keo them box cua (so orphan) chi so
    // lien sau lastValid vao nhom chinh — la vi tri that cua cac chu con thieu.
    int nOrph = 0;
    for (auto& g : main) nOrph += g.chars.size() - g.pos.size();
    if (nOrph > 0) {
        for (auto& g : main) {
            if (g.pos.isEmpty()) continue;
            int lastValid = *std::max_element(g.pos.constBegin(), g.pos.constEnd());
            for (int k = 1; k <= nOrph; ++k) {
                double l = 0, r = 0, b = 0, t = 0;
                if (!FPDFText_GetCharBox(textPage, lastValid + k, &l, &r, &b, &t)) break;
                if (l > r) std::swap(l, r);
                if (b > t) std::swap(b, t);
                if (r - l <= 0.01 || t - b <= 0.01) break;
                // chi nhan box gan nhom (cung dong: lech y khong qua 1.5x cao chu)
                if (qAbs(b - g.b) > qMax(1.5, (g.t - g.b)) * 1.5) break;
                g.l = qMin(g.l, l); g.r = qMax(g.r, r);
                g.b = qMin(g.b, b); g.t = qMax(g.t, t);
            }
        }
    }
    QVector<QRectF> rects;
    rects.reserve(main.size());
    // Thu tu doc: dong tu tren xuong (y-up: b lon truoc), trong dong tu trai sang.
    std::sort(main.begin(), main.end(), [](const LineGroup& a, const LineGroup& b) {
        if (qAbs(a.b - b.b) > 1.0) return a.b > b.b;
        return a.l < b.l;
    });
    for (const auto& g : main)
        rects.append(pdfRectToDisp(QRectF(g.l, g.b, g.r - g.l, g.t - g.b),
                                   dispW, dispH, pageRot, box.x(), box.y()));
    return rects;
}

} // namespace

QString TextSearch::foldForMatch(const QString& text) {
    return buildFoldMap(text).folded;
}

void TextSearch::search(PdfDocument* doc, const QString& query, Qt::CaseSensitivity cs,
                        bool matchDiacritics) {
    if (!doc || !doc->isOpen() || query.isEmpty()) return;
    // 0927 LƯỢT 10 (--no-textpage): KHONG tim bang PDFium text. searchPageExact (FPDFText_
    // LoadPage tai :112) va searchPageFolded (:165) deu la private va CHI co
    // lambda ben duoi goi ⇒ chan o day la chan ca hai, khong can dong vao từng hàm.
    if (trNoTextPage()) { emit searchComplete(0); return; }
    m_cancelled.storeRelaxed(0);

    FPDF_DOCUMENT rawDoc = doc->raw();
    int totalPages = doc->pageCount();

    // 🔴 0928 LƯỢT 22 (reviewer mục 2): token ĐĂNG KÝ LÚC SPAWN (UI thread) + RAII
    // move — beginClose thấy cả task còn xếp hàng.
    // 0928 LƯỢT 14: searchPageExact/Folded tự FPDF_LoadPage + FPDFText_LoadPage
    // (ngoài PageCache) và QFuture bị bỏ rơi ⇒ không chờ được. Token sổ giữ
    // doc cho tới khi vòng lặp trang cuối xong.
    trdoc::Task task(rawDoc, "TextSearch::search");
    QtConcurrent::run([task = std::move(task), this, rawDoc, query, cs, matchDiacritics, totalPages]() {
        int total = 0;
        const int kMaxMatches = 2000;
        for (int i = 0; i < totalPages && !m_cancelled.loadRelaxed()
             && !task.cancelled() && total < kMaxMatches; ++i) {
            auto results = matchDiacritics ? searchPageExact(rawDoc, i, query, cs)
                                           : searchPageFolded(rawDoc, i, query, cs);
            for (auto& r : results) {
                if (total >= kMaxMatches) break;
                emit found(r);
                ++total;
            }
            emit progress(i + 1, totalPages);
            QThread::yieldCurrentThread();
        }
        emit searchComplete(total);
    });
}

// Duong cu: FPDFText_FindStart, khop UTF-16 tho. Dung cho che do "Match
// diacritics" (khop chinh xac).
QList<SearchResult> TextSearch::searchPageExact(FPDF_DOCUMENT doc, int pageIndex,
                                                const QString& query, Qt::CaseSensitivity cs) {
    QList<SearchResult> results;
    TimedPdfiumLock lock(__FILE__, __LINE__);
    FPDF_PAGE page = FPDF_LoadPage(doc, pageIndex);
    if (!page) return results;

    int pageRot = FPDFPage_GetRotation(page);
    double dispW = FPDF_GetPageWidth(page);
    double dispH = FPDF_GetPageHeight(page);
    const QPointF box = pdfBoxOrigin(page);

    FPDF_TEXTPAGE textPage = FPDFText_LoadPage(page);
    if (!textPage) { FPDF_ClosePage(page); return results; }

    unsigned long flags = cs == Qt::CaseSensitive ? FPDF_MATCHCASE : 0;
    FPDF_SCHHANDLE search = FPDFText_FindStart(
        textPage, reinterpret_cast<FPDF_WIDESTRING>(query.utf16()), flags, 0);

    while (FPDFText_FindNext(search)) {
        int charIdx = FPDFText_GetSchResultIndex(search);
        int charCount = FPDFText_GetSchCount(search);

        // Z4 vong 2: rect theo tung ky tu (gop theo dong) — CountRects sai voi
        // van ban CAD (xem buildRectsForRange).
        QVector<QRectF> rects = buildRectsForRange(textPage, charIdx, charCount,
                                                   dispW, dispH, pageRot, box);
        if (rects.isEmpty())
            continue;

        int snippetStart = qMax(0, charIdx - 20);
        int snippetLen = charCount + 40;
        std::vector<unsigned short> buf(snippetLen + 1, 0);
        FPDFText_GetText(textPage, snippetStart, snippetLen, buf.data());
        QString snippet = QString::fromUtf16(buf.data());

        results.append({pageIndex, rects, snippet.trimmed(), charIdx, charCount});
    }

    FPDFText_FindClose(search);
    FPDFText_ClosePage(textPage);
    FPDF_ClosePage(page);
    return results;
}

// Che do bo dau: lay toan van trang, gap ve dang so khop (bo dau + thuong),
// gio bang anh xa chi so GAP -> chi so GOC, tim tren chuoi da gap, roi doi
// nguoc ra charIdx/charCount de FPDFText_CountRects/GetRect nhu binh thuong.
QList<SearchResult> TextSearch::searchPageFolded(FPDF_DOCUMENT doc, int pageIndex,
                                                 const QString& query, Qt::CaseSensitivity cs) {
    QList<SearchResult> results;
    TimedPdfiumLock lock(__FILE__, __LINE__);
    FPDF_PAGE page = FPDF_LoadPage(doc, pageIndex);
    if (!page) return results;

    int pageRot = FPDFPage_GetRotation(page);
    double dispW = FPDF_GetPageWidth(page);
    double dispH = FPDF_GetPageHeight(page);
    const QPointF box = pdfBoxOrigin(page);

    FPDF_TEXTPAGE textPage = FPDFText_LoadPage(page);
    if (!textPage) { FPDF_ClosePage(page); return results; }

    const int nChars = FPDFText_CountChars(textPage);
    if (nChars <= 0) {
        FPDFText_ClosePage(textPage);
        FPDF_ClosePage(page);
        return results;
    }

    std::vector<unsigned short> buf(static_cast<size_t>(nChars) + 1, 0);
    FPDFText_GetText(textPage, 0, nChars, buf.data());
    const QString fullText = QString::fromUtf16(buf.data());

    const FoldMap pageFold = buildFoldMap(fullText);
    const FoldMap queryFold = buildFoldMap(query);
    const QString q = queryFold.folded;
    const int qLen = q.size();

    int pos = 0;
    while (qLen > 0 && (pos = pageFold.folded.indexOf(q, pos, cs)) >= 0) {
        const int end = pos + qLen;
        if (pos >= pageFold.foldedToOrig.size() || end > pageFold.foldedToOrig.size())
            break;
        const int charIdx = pageFold.foldedToOrig.at(pos);
        const int lastOrig = pageFold.foldedToOrig.at(end - 1);
        const int charCount = lastOrig - charIdx + 1;

        // Z4 vong 2: rect theo tung ky tu (gop theo dong) — CountRects sai voi
        // van ban CAD (xem buildRectsForRange).
        QVector<QRectF> rects = buildRectsForRange(textPage, charIdx, charCount,
                                                   dispW, dispH, pageRot, box);
        if (rects.isEmpty()) { pos = end; continue; }

        int snippetStart = qMax(0, charIdx - 20);
        int snippetLen = charCount + 40;
        std::vector<unsigned short> sbuf(static_cast<size_t>(snippetLen) + 1, 0);
        FPDFText_GetText(textPage, snippetStart, snippetLen, sbuf.data());
        QString snippet = QString::fromUtf16(sbuf.data());

        results.append({pageIndex, rects, snippet.trimmed(), charIdx, charCount});
        pos = end;
    }

    FPDFText_ClosePage(textPage);
    FPDF_ClosePage(page);
    return results;
}
