#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#endif
#include "PdfCompare.h"
#include "PdfiumLock.h"
#include "PdfiumLock.h"

#include "PdfiumLock.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QPainter>
#include <QPolygonF>
#include <QQueue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <fpdfview.h>
#include <fpdf_doc.h>
#include <fpdf_edit.h>
#include <fpdf_annot.h>
#include <fpdf_save.h>
#include <fpdf_text.h>

namespace pdfcmp {
namespace {

QByteArray fingerprint(QFile& file) {
    if (!file.seek(0)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return hash.addData(&file) ? hash.result() : QByteArray();
}

QByteArray fingerprint(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? fingerprint(file) : QByteArray();
}

int readPdfBlock(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
    auto* f = static_cast<QFile*>(param);
    if (!f || !f->seek(static_cast<qint64>(pos))) return 0;
    const qint64 n = f->read(reinterpret_cast<char*>(buf), static_cast<qint64>(size));
    return n == static_cast<qint64>(size) ? 1 : 0;
}

// ── một tài liệu đang mở, kèm các phép đọc cần cho việc so sánh ─────────────
struct Doc {
    QFile            file;
    FPDF_FILEACCESS  access{};
    FPDF_DOCUMENT    rawDoc = nullptr;
    QString          path;
    QByteArray       pwd;
    int              n = 0;

    ~Doc() { close(); }

    void close() {
        if (rawDoc) {
            QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
            FPDF_CloseDocument(rawDoc);
            rawDoc = nullptr;
        }
        if (file.isOpen()) file.close();
        n = 0;
    }

    FPDF_DOCUMENT raw() const { return rawDoc; }

    bool open(QString* err) {
        close();
        file.setFileName(path);
        if (!file.open(QIODevice::ReadOnly)) {
            if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
            return false;
        }
        const qint64 sz = file.size();
        if (sz <= 0) {
            if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
            close();
            return false;
        }
        access = {static_cast<unsigned long>(sz), readPdfBlock, &file};
        {
            QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
            rawDoc = FPDF_LoadCustomDocument(&access, pwd.isEmpty() ? nullptr : pwd.constData());
            if (!rawDoc) {
                if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
                lk.unlock();
                close();
                return false;
            }
            n = FPDF_GetPageCount(rawDoc);
        }
        if (n <= 0) {
            if (err) *err = QStringLiteral("%1 has no pages").arg(QFileInfo(path).fileName());
            close();
            return false;
        }
        return true;
    }

    // Kích thước trang theo point, ĐÃ tính /Rotate (đúng như khi hiển thị).
    QSizeF size(int i) {
        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
        FPDF_PAGE pg = FPDF_LoadPage(rawDoc, i);
        if (!pg) return QSizeF();
        const QSizeF s(FPDF_GetPageWidth(pg), FPDF_GetPageHeight(pg));
        FPDF_ClosePage(pg);
        return s;
    }

    QImage render(int i, int dpi, const QRectF& region = QRectF(0, 0, 1, 1), bool tile = false) {
        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
        FPDF_PAGE pg = FPDF_LoadPage(rawDoc, i);
        if (!pg) return QImage();
        const double wpt = FPDF_GetPageWidth(pg), hpt = FPDF_GetPageHeight(pg);
        double sc = std::clamp(dpi, 1, 600) / 72.0;
        if (tile) sc = std::min({sc, 2048.0 / (wpt * region.width()), 2048.0 / (hpt * region.height())});
        const int fullW = std::max(1, int(std::lround(wpt * sc)));
        const int fullH = std::max(1, int(std::lround(hpt * sc)));
        const int bw = std::max(1, int(std::lround(fullW * region.width())));
        const int bh = std::max(1, int(std::lround(fullH * region.height())));
        QImage img(bw, bh, QImage::Format_RGB32);
        if (img.isNull()) { FPDF_ClosePage(pg); return {}; }
        img.fill(Qt::white);
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(bw, bh, FPDFBitmap_BGRA, img.bits(),
                                              img.bytesPerLine());
        if (!bmp) {
            FPDF_ClosePage(pg);
            return QImage();
        }
        FPDFBitmap_FillRect(bmp, 0, 0, bw, bh, 0xFFFFFFFF);
        FPDF_RenderPageBitmap(bmp, pg, -int(std::lround(region.x() * fullW)),
                              -int(std::lround(region.y() * fullH)), fullW, fullH, 0, FPDF_ANNOT);
        FPDFBitmap_Destroy(bmp);
        FPDF_ClosePage(pg);
        return img;
    }

    // Lớp chữ: tách thành từng dòng kèm hộp bao, đưa về hệ NHÌN (gốc trên-trái).
    QVector<TextLine> lines(int i) {
        QVector<TextLine> out;
        QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
        FPDF_PAGE pg = FPDF_LoadPage(rawDoc, i);
        if (!pg) return out;
        const int rotation = FPDFPage_GetRotation(pg);
        // PDFium can reverse character order (and insert spurious spaces) when
        // parsing a page displayed at 180 degrees. Parse in its original reading
        // orientation, then restore /Rotate for the view-coordinate conversion.
        if (rotation) FPDFPage_SetRotation(pg, 0);
        FPDF_TEXTPAGE tp = FPDFText_LoadPage(pg);
        if (rotation) FPDFPage_SetRotation(pg, rotation);
        if (!tp) {
            FPDF_ClosePage(pg);
            return out;
        }
        const int cnt = FPDFText_CountChars(tp);
        const double W = FPDF_GetPageWidth(pg), H = FPDF_GetPageHeight(pg);
        if (cnt > 0) {
            QString cur;
            bool vertical = false;
            double l0 = 1e9, b0 = 1e9, r0 = -1e9, t0 = -1e9;
            auto flush = [&] {
                const QString s = cur.simplified();
                cur.clear();
                if (s.isEmpty() || r0 <= l0) {
                    l0 = 1e9; b0 = 1e9; r0 = -1e9; t0 = -1e9;
                    return;
                }
                // Bốn góc hộp chữ (hệ trang, y hướng lên) → hệ nhìn.
                QRectF box;
                const double xs[4] = {l0, r0, l0, r0};
                const double ys[4] = {b0, b0, t0, t0};
                double mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
                for (int k = 0; k < 4; ++k) {
                    int dx = 0, dy = 0;
                    FPDF_PageToDevice(pg, 0, 0, int(std::lround(W * 100)), int(std::lround(H * 100)),
                                      0, xs[k], ys[k], &dx, &dy);
                    const double vx = dx / 100.0, vy = dy / 100.0;
                    mnx = std::min(mnx, vx); mxx = std::max(mxx, vx);
                    mny = std::min(mny, vy); mxy = std::max(mxy, vy);
                }
                box = QRectF(mnx, mny, std::max(0.5, mxx - mnx), std::max(0.5, mxy - mny));
                out.append(TextLine{s, box, vertical});
                l0 = 1e9; b0 = 1e9; r0 = -1e9; t0 = -1e9;
            };

            for (int k = 0; k < cnt; ++k) {
                const char32_t u = FPDFText_GetUnicode(tp, k);
                if (u == '\r' || u == '\n' || u == 0) {
                    flush();
                    continue;
                }
                double l, r, b, t;
                if (!FPDFText_GetCharBox(tp, k, &l, &r, &b, &t)) continue;
                if (cur.isEmpty()) {
                    const double angle = FPDFText_GetCharAngle(tp, k) + rotation * 1.5707963267948966;
                    vertical = std::abs(std::sin(angle)) > std::abs(std::cos(angle));
                }
                cur.append(QString::fromUcs4(&u, 1));
                l0 = std::min(l0, l); b0 = std::min(b0, b);
                r0 = std::max(r0, r); t0 = std::max(t0, t);
            }
            flush();
        }
        FPDFText_ClosePage(tp);
        FPDF_ClosePage(pg);
        return out;
    }
};

// ── mã tờ ───────────────────────────────────────────────────────────────────
QString compactCode(const QString& s) {
    QString t = s.trimmed().toUpper();
    t.remove(QLatin1Char(' '));
    t.remove(QLatin1Char('-'));
    t.remove(QLatin1Char('_'));
    return t;
}

// Nhận "A-101", "A101", "S 201", "E-001A"… Trả về dạng hiển thị (giữ gạch nối).
QString asSheetCode(const QString& raw) {
    const QString t = raw.trimmed().toUpper();
    if (t.isEmpty() || t.size() > 12) return QString();
    static const QRegularExpression re(QStringLiteral("^[A-Z]{1,3}[-_ ]?\\d{1,4}[A-Z]?$"));
    if (!re.match(t).hasMatch()) return QString();
    return t;
}

QString sheetOf(const QVector<TextLine>& ls) {
    // 1) Quy ước title block: dòng "SHEET" rồi dòng kế tiếp là mã tờ.
    for (int i = 0; i + 1 < ls.size(); ++i) {
        const QString t = ls[i].text.trimmed();
        if (t.compare(QLatin1String("sheet"), Qt::CaseInsensitive) == 0 ||
            t.compare(QLatin1String("sheet no"), Qt::CaseInsensitive) == 0 ||
            t.compare(QLatin1String("sheet no."), Qt::CaseInsensitive) == 0 ||
            t.compare(QLatin1String("drawing no"), Qt::CaseInsensitive) == 0 ||
            t.compare(QLatin1String("drawing no."), Qt::CaseInsensitive) == 0) {
            const QString c = asSheetCode(ls[i + 1].text);
            if (!c.isEmpty()) return c;
        }
    }
    // 2) Dòng nào đúng dạng mã tờ.
    for (const TextLine& l : ls) {
        const QString c = asSheetCode(l.text);
        if (!c.isEmpty()) return c;
    }
    return QString();
}

// ── so chữ ──────────────────────────────────────────────────────────────────
QString normText(const QString& s) { return s.simplified(); }

// Độ giống nhau Dice trên tập từ — dùng để nhận ra "SỬA" khi vị trí hơi lệch
// (bản vẽ hay dời/nhích dòng chữ trong title block).
double wordSimilarity(const QString& x, const QString& y) {
    static const QRegularExpression sep(QStringLiteral("[^\\p{L}\\p{N}]+"));
    const QStringList ax = x.toLower().split(sep, Qt::SkipEmptyParts);
    const QStringList by = y.toLower().split(sep, Qt::SkipEmptyParts);
    if (ax.isEmpty() || by.isEmpty()) return 0.0;
    QSet<QString> sa, sb;
    for (const QString& s : ax) sa.insert(s);
    for (const QString& s : by) sb.insert(s);
    int inter = 0;
    for (const QString& s : sa)
        if (sb.contains(s)) ++inter;
    const int total = sa.size() + sb.size();
    return total > 0 ? (2.0 * inter / total) : 0.0;
}

void diffText(const QVector<TextLine>& A, const QVector<TextLine>& B,
              const QSizeF& sizeA, const QSizeF& sizeB, QVector<Change>* out,
              int* added, int* removed, int* changed) {
    struct Item { QString t; QRectF box; bool vertical = false; bool used = false; };
    QVector<Item> a, b;
    a.reserve(A.size()); b.reserve(B.size());
    for (const TextLine& l : A) a.append(Item{normText(l.text), l.box, l.vertical});
    const double vw = sizeA.width() > 0 ? sizeA.width() : 1.0;
    const double vh = sizeA.height() > 0 ? sizeA.height() : 1.0;
    const double sx = sizeB.width() > 0 ? vw / sizeB.width() : 1.0;
    const double sy = sizeB.height() > 0 ? vh / sizeB.height() : 1.0;
    for (const TextLine& l : B)
        b.append(Item{normText(l.text), QRectF(l.box.x() * sx, l.box.y() * sy,
                                              l.box.width() * sx, l.box.height() * sy), l.vertical});
    auto norm = [&](const QRectF& r) {
        return QRectF(r.x() / vw, r.y() / vh, r.width() / vw, r.height() / vh);
    };
    auto centreDist = [](const QRectF& p, const QRectF& q) {
        const QPointF c1 = p.center(), c2 = q.center();
        return std::hypot(c1.x() - c2.x(), c1.y() - c2.y());
    };
    auto editDist = [&](const Item& first, const Item& second) {
        const double center = centreDist(first.box, second.box);
        if (first.vertical != second.vertical) return center;
        // Row thickness is perpendicular to the baseline, including on pages
        // displayed at 90/270 degrees. Text length must not widen the row match.
        const QRectF p = first.vertical ? QRectF(first.box.y(), first.box.x(), first.box.height(), first.box.width())
                                       : first.box;
        const QRectF q = second.vertical ? QRectF(second.box.y(), second.box.x(), second.box.height(), second.box.width())
                                        : second.box;
        const double rowHeight = std::min(p.height(), q.height());
        const double overlap = std::min(p.bottom(), q.bottom()) - std::max(p.top(), q.top());
        if (rowHeight <= 0 || overlap < rowHeight * 0.5) return center;
        // A replacement may grow or shrink without moving its aligned edge.
        // Require the same text row so nearby added/removed rows stay separate.
        const double edge = std::min(std::abs(p.left() - q.left()), std::abs(p.right() - q.right()));
        if (edge > std::max(2.0, rowHeight * 0.25)) return center;
        return std::min(center, std::hypot(edge, p.center().y() - q.center().y()));
    };

    // Lượt 1 — dòng giống HỆT nhau: ghép cặp (ưu tiên gần nhau về vị trí).
    for (int i = 0; i < a.size(); ++i) {
        int best = -1;
        double bestD = 1e18;
        double nearestD = 1e18;
        for (int j = 0; j < b.size(); ++j) {
            if (b[j].used) continue;
            const double d = editDist(a[i], b[j]);
            nearestD = std::min(nearestD, d);
            if (b[j].t == a[i].t && d < bestD) { bestD = d; best = j; }
        }
        // Equal strings elsewhere must not hide a replacement at this location
        // (for example, 100/200 or room names swapped between two rows). Allow
        // small position jitter; otherwise leave the local pair for pass 2.
        if (best >= 0 && bestD <= nearestD + 2.0) {
            a[i].used = true;
            b[best].used = true;
        }
    }

    // Lượt 2 — còn lại mà gần nhau về vị trí ⇒ SỬA.
    for (int i = 0; i < a.size(); ++i) {
        if (a[i].used) continue;
        const double rowHeight = a[i].vertical ? a[i].box.width() : a[i].box.height();
        const double limit = std::max(16.0, std::max(rowHeight, 1.0) * 2.0 + 6.0);
        int best = -1;
        double bestD = 1e18;
        for (int j = 0; j < b.size(); ++j) {
            if (b[j].used) continue;
            const double d = editDist(a[i], b[j]);
            if (d > limit) continue;
            if (d < bestD) { bestD = d; best = j; }
        }
        if (best >= 0) {
            a[i].used = true;
            b[best].used = true;
            Change c;
            c.kind = Change::Changed;
            c.a = a[i].t;
            c.b = b[best].t;
            c.where = norm(a[i].box.united(b[best].box));
            out->append(c);
            ++(*changed);
        }
    }

    // Lượt 2b — chữ đã bị SỬA nhưng dời chỗ: ghép theo độ giống nhau của từ.
    // Ví dụ "GROUND FLOOR PLAN" → "LEVEL 1 FLOOR PLAN" (2/3 từ chung).
    for (int i = 0; i < a.size(); ++i) {
        if (a[i].used) continue;
        int best = -1;
        double bestS = 0.0;
        double bestD = 1e18;
        for (int j = 0; j < b.size(); ++j) {
            if (b[j].used) continue;
            const double s = wordSimilarity(a[i].t, b[j].t);
            if (s < 0.5) continue;
            const double d = centreDist(a[i].box, b[j].box);
            if (s > bestS + 1e-9 || (std::fabs(s - bestS) <= 1e-9 && d < bestD)) {
                bestS = s;
                bestD = d;
                best = j;
            }
        }
        if (best >= 0) {
            a[i].used = true;
            b[best].used = true;
            Change c;
            c.kind = Change::Changed;
            c.a = a[i].t;
            c.b = b[best].t;
            c.where = norm(a[i].box.united(b[best].box));
            out->append(c);
            ++(*changed);
        }
    }

    // Lượt 3 — còn lại ⇒ XOÁ (chỉ có ở A) / THÊM (chỉ có ở B).
    for (int i = 0; i < a.size(); ++i) {
        if (a[i].used) continue;
        Change c;
        c.kind = Change::Removed;
        c.a = a[i].t;
        c.where = norm(a[i].box);
        out->append(c);
        ++(*removed);
    }
    for (int j = 0; j < b.size(); ++j) {
        if (b[j].used) continue;
        Change c;
        c.kind = Change::Added;
        c.b = b[j].t;
        c.where = norm(b[j].box);
        out->append(c);
        ++(*added);
    }
}

// ── so hình ─────────────────────────────────────────────────────────────────
QImage toGray(const QImage& src) {
    if (src.isNull()) return QImage();
    return src.convertToFormat(QImage::Format_Grayscale8);
}

struct RawRegion {
    QRect rect;
    int addedPixels = 0;
    int removedPixels = 0;
    int changedPixels = 0;
    Change::Kind kind = Change::Changed;
};

// Threshold raster differences, ignore small matching translations, then join
// nearby connected components into one cloud with a dominant change kind.
QVector<RawRegion> regionsOf(const QImage& a, const QImage& b, const Options& options,
                             bool* sizeMismatch) {
    QVector<RawRegion> out;
    if (a.isNull() || b.isNull()) return out;

    QImage gb = b;
    if (a.size() != b.size()) {
        gb = b.scaled(a.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (sizeMismatch) *sizeMismatch = true;
    }
    const QImage colorA = a.convertToFormat(QImage::Format_RGB32);
    const QImage colorB = gb.convertToFormat(QImage::Format_RGB32);
    const QImage ga = toGray(colorA);
    const QImage g2 = toGray(colorB);
    if (ga.isNull() || g2.isNull()) return out;

    const int W = ga.width(), H = ga.height();
    const int BS = 8;
    const int bw = (W + BS - 1) / BS, bh = (H + BS - 1) / BS;
    QVector<uchar> mark(size_t(bw) * size_t(bh), 0);
    struct PixelCounts { int added = 0, removed = 0, changed = 0; };
    QVector<PixelCounts> counts(size_t(bw) * size_t(bh));
    QVector<signed char> pixelKind(size_t(W) * size_t(H), 0);
    const int need = std::max(1, int(BS * BS * options.blockInk));
    const int threshold = std::clamp(options.pixelThreshold, 0, 255);
    const int shift = std::clamp(options.shiftTolerancePx, 0, 8);

    // First record signed pixel changes. A translation produces adjacent
    // opposite-sign edges; pair those within tolerance before forming clouds.
    for (int y = 0; y < H; ++y) {
        const uchar* r1 = ga.constScanLine(y);
        const uchar* r2 = g2.constScanLine(y);
        const auto* ca = reinterpret_cast<const QRgb*>(colorA.constScanLine(y));
        const auto* cb = reinterpret_cast<const QRgb*>(colorB.constScanLine(y));
        for (int x = 0; x < W; ++x) {
            const int dr = qRed(cb[x]) - qRed(ca[x]);
            const int dg = qGreen(cb[x]) - qGreen(ca[x]);
            const int db = qBlue(cb[x]) - qBlue(ca[x]);
            if (std::max({std::abs(dr), std::abs(dg), std::abs(db)}) <= threshold) continue;
            const bool bothInk = std::min({qRed(ca[x]), qGreen(ca[x]), qBlue(ca[x])}) < 255 - threshold &&
                                 std::min({qRed(cb[x]), qGreen(cb[x]), qBlue(cb[x])}) < 255 - threshold;
            const bool colorChange = bothInk &&
                                    std::max({dr, dg, db}) - std::min({dr, dg, db}) > threshold;
            pixelKind[size_t(y) * size_t(W) + size_t(x)] = colorChange ? 2 : (r2[x] < r1[x] ? 1 : -1);
        }
    }

    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            PixelCounts cell;
            for (int y = by * BS; y < std::min(H, by * BS + BS); ++y) {
                for (int x = bx * BS; x < std::min(W, bx * BS + BS); ++x) {
                    const signed char kind = pixelKind[size_t(y) * size_t(W) + size_t(x)];
                    if (kind == 0) continue;
                    if (kind == 2) { ++cell.changed; continue; }
                    bool translationEdge = false;
                    for (int dy = -shift; dy <= shift && !translationEdge; ++dy) {
                        const int yy = y + dy;
                        if (yy < 0 || yy >= H) continue;
                        for (int dx = -shift; dx <= shift; ++dx) {
                            const int xx = x + dx;
                            if (xx < 0 || xx >= W || (dx == 0 && dy == 0)) continue;
                            if (pixelKind[size_t(yy) * size_t(W) + size_t(xx)] == -kind) {
                                translationEdge = true;
                                break;
                            }
                        }
                    }
                    if (translationEdge) continue;
                    if (kind > 0) ++cell.added;
                    else if (kind < 0) ++cell.removed;
                    else ++cell.changed;
                }
            }
            const size_t idx = size_t(by) * size_t(bw) + size_t(bx);
            const int hits = cell.added + cell.removed + cell.changed;
            if (hits >= need) {
                mark[idx] = 1;
                counts[idx] = cell;
            }
        }
    }

    // Liên thông 4 hướng trên lưới ô.
    QVector<uchar> seen(mark.size(), 0);
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            const size_t idx = size_t(by) * size_t(bw) + size_t(bx);
            if (!mark[idx] || seen[idx]) continue;
            int x0 = bx, x1 = bx, y0 = by, y1 = by;
            PixelCounts sum;
            QQueue<QPoint> q;
            q.enqueue(QPoint(bx, by));
            seen[idx] = 1;
            while (!q.isEmpty()) {
                const QPoint p = q.dequeue();
                const size_t cellIdx = size_t(p.y()) * size_t(bw) + size_t(p.x());
                sum.added += counts[cellIdx].added;
                sum.removed += counts[cellIdx].removed;
                sum.changed += counts[cellIdx].changed;
                x0 = std::min(x0, p.x()); x1 = std::max(x1, p.x());
                y0 = std::min(y0, p.y()); y1 = std::max(y1, p.y());
                static const int dx[4] = {1, -1, 0, 0};
                static const int dy[4] = {0, 0, 1, -1};
                for (int d = 0; d < 4; ++d) {
                    const int nx = p.x() + dx[d], ny = p.y() + dy[d];
                    if (nx < 0 || ny < 0 || nx >= bw || ny >= bh) continue;
                    const size_t ni = size_t(ny) * size_t(bw) + size_t(nx);
                    if (mark[ni] && !seen[ni]) {
                        seen[ni] = 1;
                        q.enqueue(QPoint(nx, ny));
                    }
                }
            }
            RawRegion region;
            region.rect = QRect(x0 * BS, y0 * BS,
                                std::min(W, (x1 + 1) * BS) - x0 * BS,
                                std::min(H, (y1 + 1) * BS) - y0 * BS);
            region.addedPixels = sum.added;
            region.removedPixels = sum.removed;
            region.changedPixels = sum.changed;
            out.append(region);
        }
    }

    // Merge neighbouring components into a single cloud so one drawing change
    // is not split into dozens of tiny boxes. Keep the same distance on paper
    // at every render resolution; the option is measured at the default 100 dpi.
    const double dpiScale = std::clamp(options.dpi, 1, 600) / 100.0;
    const int mergeGap = std::max(0, int(std::lround(options.mergeGapPx * dpiScale)));
    bool merged = true;
    while (merged) {
        merged = false;
        for (int i = 0; i < out.size() && !merged; ++i) {
            for (int j = i + 1; j < out.size(); ++j) {
                if (out[i].rect.adjusted(-mergeGap, -mergeGap, mergeGap, mergeGap)
                        .intersects(out[j].rect)) {
                    out[i].rect = out[i].rect.united(out[j].rect);
                    out[i].addedPixels += out[j].addedPixels;
                    out[i].removedPixels += out[j].removedPixels;
                    out[i].changedPixels += out[j].changedPixels;
                    out.removeAt(j);
                    merged = true;
                    break;
                }
            }
        }
    }

    QVector<RawRegion> filtered;
    for (RawRegion& region : out) {
        const int total = region.addedPixels + region.removedPixels + region.changedPixels;
        if (total < std::max(1, options.minRegionPixels)) continue;
        if (region.addedPixels >= total * 0.8 && region.removedPixels <= total * 0.15)
            region.kind = Change::Added;
        else if (region.removedPixels >= total * 0.8 && region.addedPixels <= total * 0.15)
            region.kind = Change::Removed;
        else
            region.kind = Change::Changed;
        filtered.append(region);
    }
    return filtered;
}

QVector<DiffRegion> regionsWithTextChanges(const PageDiff& page) {
    QVector<DiffRegion> regions = page.diffRegions;
    if (regions.isEmpty())
        for (const auto& rect : page.regions) regions.append(DiffRegion{rect});
    for (const Change& change : page.changes) {
        if (change.where.isEmpty()) continue;
        DiffRegion combined{change.where, change.kind};
        // One edited line can contain several disconnected raster components.
        // Keep its full old/new bounds in one cloud in both the viewer and PDF.
        for (int i = regions.size() - 1; i >= 0; --i) {
            const auto& region = regions.at(i);
            if (!region.rect.intersects(change.where)) continue;
            combined.rect = combined.rect.united(region.rect);
            if (combined.kind != region.kind) combined.kind = Change::Changed;
            combined.addedPixels += region.addedPixels;
            combined.removedPixels += region.removedPixels;
            regions.removeAt(i);
        }
        regions.append(combined);
    }
    return regions;
}

}  // namespace

namespace {
QPolygonF cloudOutline(const QRectF& rect, double diameter) {
    QPolygonF points;
    const QPointF corners[]{rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()};
    const QPointF normals[]{QPointF(0, -1), QPointF(1, 0), QPointF(0, 1), QPointF(-1, 0)};
    for (int edge = 0; edge < 4; ++edge) {
        const QPointF delta = corners[(edge + 1) % 4] - corners[edge];
        const double length = std::hypot(delta.x(), delta.y());
        const int bumps = std::max(1, int(std::ceil(length / diameter)));
        const double radius = length / (2 * bumps);
        for (int bump = 0; bump < bumps; ++bump)
            for (int step = 0; step < 9; ++step) {
                const double t = step / 8.0;
                points.append(corners[edge] + delta * ((bump + t) / bumps) +
                              normals[edge] * (std::sin(t * 3.141592653589793) * radius));
            }
    }
    if (!points.isEmpty()) points.append(points.first());
    return points;
}
}

// One continuous scalloped outline, shared by the viewer and exported annotations.
void drawCloud(QPainter& p, const QRectF& r, const QColor& c, double lineW) {
    if (r.width() < 2 || r.height() < 2) return;
    p.save();
    p.setPen(QPen(c, lineW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(cloudOutline(r, std::clamp(std::min(r.width(), r.height()) / 4.0, 6.0, 22.0)));
    p.restore();
}

QImage renderPage(const QString& path, int pageIndex, int dpi, const QByteArray& pwd) {
    Doc d;
    d.path = path;
    d.pwd = pwd;
    QString e;
    if (!d.open(&e)) return QImage();
    if (pageIndex < 0 || pageIndex >= d.n) return QImage();
    return d.render(pageIndex, dpi);
}

QImage renderRegion(const QString& path, int pageIndex, int dpi, const QRectF& normalizedRegion,
                    const QByteArray& pwd) {
    const QRectF rect = normalizedRegion.intersected(QRectF(0, 0, 1, 1));
    if (rect.isEmpty()) return {};
    Doc doc;
    doc.path = path;
    doc.pwd = pwd;
    if (!doc.open(nullptr) || pageIndex < 0 || pageIndex >= doc.n) return {};
    return doc.render(pageIndex, dpi, rect, true);
}

QString sheetCodeOf(const QString& path, int pageIndex, const QByteArray& pwd) {
    Doc d;
    d.path = path;
    d.pwd = pwd;
    QString e;
    if (!d.open(&e)) return QString();
    if (pageIndex < 0 || pageIndex >= d.n) return QString();
    return sheetOf(d.lines(pageIndex));
}

// ── so sánh ─────────────────────────────────────────────────────────────────
Result compare(const QString& pathA, const QString& pathB, const Options& opt,
               const QByteArray& pwdA, const QByteArray& pwdB) {
    QElapsedTimer t0;
    t0.start();
    Result r;
    Doc A, B;
    A.path = pathA; A.pwd = pwdA;
    B.path = pathB; B.pwd = pwdB;
    QString err;
    if (!A.open(&err)) { r.message = err; return r; }
    if (!B.open(&err)) { r.message = err; return r; }
    r.sourceHashA = fingerprint(A.file);
    r.sourceHashB = fingerprint(B.file);
    if (r.sourceHashA.isEmpty() || r.sourceHashB.isEmpty()) {
        r.message = QStringLiteral("Cannot read the source PDFs for comparison");
        return r;
    }
    r.pagesA = A.n;
    r.pagesB = B.n;
    // Gioi han so trang (tep lon): r.pagesA/B van la so trang that, chi so trang duoc so sanh.
    if (opt.maxPages > 0) { A.n = std::min(A.n, opt.maxPages); B.n = std::min(B.n, opt.maxPages); }

    // ── mã tờ từng trang ───────────────────────────────────────────────────
    QVector<QString> sa(A.n), sb(B.n);
    QVector<QVector<TextLine>> la(A.n), lb(B.n);
    QElapsedTimer tprof; tprof.start();   // [cmp-prof] DO: pha trich chu
    for (int i = 0; i < A.n; ++i) {
        la[i] = A.lines(i);
        sa[i] = sheetOf(la[i]);
    }
    for (int j = 0; j < B.n; ++j) {
        lb[j] = B.lines(j);
        sb[j] = sheetOf(lb[j]);
    }
    qInfo().noquote() << "[cmp-prof] lines ms=" << tprof.elapsed() << "A.n=" << A.n << "B.n=" << B.n;

    // ── ghép trang ─────────────────────────────────────────────────────────
    QVector<QPair<int, int>> pairs;      // (a, b)
    QVector<bool> usedB(B.n, false);
    QVector<bool> usedA(A.n, false);

    QMap<QString, QQueue<int>> byCode;
    for (int j = 0; j < B.n; ++j)
        if (!sb[j].isEmpty()) byCode[compactCode(sb[j])].enqueue(j);

    int codedA = 0;
    for (int i = 0; i < A.n; ++i) if (!sa[i].isEmpty()) ++codedA;
    int codedB = 0;
    for (int j = 0; j < B.n; ++j) if (!sb[j].isEmpty()) ++codedB;

    // A shared code is enough to align a single drawing around inserted covers.
    // Without a shared anchor, keep the existing page-order fallback for sparse codes.
    const bool sharedCode = std::any_of(sa.cbegin(), sa.cend(), [&](const QString& code) {
        return !code.isEmpty() && byCode.contains(compactCode(code));
    });
    if (opt.bySheet && (sharedCode || (codedA >= 2 && codedB >= 2))) {
        r.matchedBySheet = true;
        for (int i = 0; i < A.n; ++i) {
            if (sa[i].isEmpty()) continue;
            auto it = byCode.find(compactCode(sa[i]));
            if (it == byCode.end() || it.value().isEmpty()) continue;
            // Pair repeated sheet codes in occurrence order, using each page once.
            const int j = it.value().dequeue();
            pairs.append({i, j});
            usedA[i] = true;
            usedB[j] = true;
        }
        // Only pair uncoded pages by their remaining order. A recognized code
        // without a counterpart is an added/removed sheet, not an uncoded page.
        for (int i = 0; i < A.n; ++i) {
            if (usedA[i] || !sa[i].isEmpty()) continue;
            int j = 0;
            while (j < B.n && (usedB[j] || !sb[j].isEmpty())) ++j;
            if (j < B.n) {
                pairs.append({i, j});
                usedA[i] = true;
                usedB[j] = true;
                ++j;
            }
        }
    } else {
        const int m = std::min(A.n, B.n);
        for (int i = 0; i < m; ++i) {
            pairs.append({i, i});
            usedA[i] = true;
            usedB[i] = true;
        }
    }

    std::sort(pairs.begin(), pairs.end(),
              [](const QPair<int, int>& x, const QPair<int, int>& y) { return x.first < y.first; });

    // ── so từng cặp trang ──────────────────────────────────────────────────
    for (const auto& pr : pairs) {
        PageDiff pd;
        pd.a = pr.first;
        pd.b = pr.second;
        pd.sheet = sa[pd.a].isEmpty() ? sb[pd.b] : sa[pd.a];
        pd.sizeA = A.size(pd.a);
        pd.sizeB = B.size(pd.b);
        if (std::fabs(pd.sizeA.width() - pd.sizeB.width()) > 1.0 ||
            std::fabs(pd.sizeA.height() - pd.sizeB.height()) > 1.0)
            pd.sizeMismatch = true;

        if (opt.compareText) {
            const QVector<TextLine>& a = la[pd.a];
            const QVector<TextLine>& b = lb[pd.b];
            if (a.isEmpty() && b.isEmpty()) pd.noTextLayer = true;
            diffText(a, b, pd.sizeA, pd.sizeB, &pd.changes, &pd.added, &pd.removed, &pd.changed);
        }

        if (opt.compareImages) {
            QElapsedTimer tr; tr.start();   // [cmp-prof] DO: pha render 2 trang
            const QImage ia = A.render(pd.a, opt.dpi);
            const qint64 msRenderA = tr.restart();
            const QImage ib = B.render(pd.b, opt.dpi);
            const qint64 msRenderB = tr.restart();
            if (ia.isNull() || ib.isNull()) {
                r.message = QStringLiteral("Cannot render compared pages A%1 / B%2").arg(pd.a + 1).arg(pd.b + 1);
                return r;
            }
            bool mm = false;
            QVector<RawRegion> px = regionsOf(ia, ib, opt, &mm);
            qInfo().noquote() << "[cmp-prof] render A ms=" << msRenderA << "B ms=" << msRenderB
                              << "regionsOf ms=" << tr.elapsed() << "px=" << ia.width() << "x" << ia.height();
            if (mm) pd.sizeMismatch = true;
            // Never discard real changes because a page has more than 80 regions.
            // Noise is filtered by pixel support before this point.
            const double iw = ia.width() > 0 ? ia.width() : 1;
            const double ih = ia.height() > 0 ? ia.height() : 1;
            for (const RawRegion& q : px) {
                const QRectF nr(q.rect.x() / iw, q.rect.y() / ih,
                                q.rect.width() / iw, q.rect.height() / ih);
                pd.regions.append(nr);
                pd.diffRegions.append(DiffRegion{nr, q.kind, q.addedPixels, q.removedPixels});
            }
        }
        if (!pd.changes.isEmpty()) {
            pd.diffRegions = regionsWithTextChanges(pd);
            pd.regions.clear();
            pd.regions.reserve(pd.diffRegions.size());
            for (const auto& region : pd.diffRegions) pd.regions.append(region.rect);
        }

        r.totalAdded += pd.added;
        r.totalRemoved += pd.removed;
        r.totalChanged += pd.changed;
        r.totalRegions += pd.regions.size();
        if (!pd.identical()) ++r.changedPages;
        r.pages.append(pd);
    }

    // Unmatched pages are concrete, navigable changes too.
    auto unmatched = [&](bool before, int index) {
        PageDiff pd;
        pd.a = before ? index : -1;
        pd.b = before ? -1 : index;
        pd.sheet = before ? sa[index] : sb[index];
        const QSizeF size = before ? A.size(index) : B.size(index);
        if (before) pd.sizeA = size; else pd.sizeB = size;
        const auto kind = before ? Change::Removed : Change::Added;
        pd.regions.append(QRectF(0, 0, 1, 1));
        pd.diffRegions.append(DiffRegion{QRectF(0, 0, 1, 1), kind});
        if (opt.compareText) {
            const auto& lines = before ? la[index] : lb[index];
            for (const TextLine& line : lines) {
                Change c;
                c.kind = kind;
                if (before) c.a = line.text; else c.b = line.text;
                c.where = QRectF(line.box.x() / size.width(), line.box.y() / size.height(),
                                 line.box.width() / size.width(), line.box.height() / size.height());
                pd.changes.append(c);
            }
            if (before) pd.removed = pd.changes.size(); else pd.added = pd.changes.size();
        }
        const QString label = pd.sheet.isEmpty() ? QStringLiteral("page %1").arg(index + 1) : pd.sheet;
        if (before) r.onlyA.append(label); else r.onlyB.append(label);
        r.totalAdded += pd.added;
        r.totalRemoved += pd.removed;
        ++r.totalRegions;
        ++r.changedPages;
        r.pages.append(pd);
    };
    for (int i = 0; i < A.n; ++i) if (!usedA[i]) unmatched(true, i);
    for (int j = 0; j < B.n; ++j) if (!usedB[j]) unmatched(false, j);
    std::stable_sort(r.pages.begin(), r.pages.end(), [](const PageDiff& x, const PageDiff& y) {
        if (x.a < 0 || y.a < 0) return x.a >= 0 && y.a < 0;
        return x.a < y.a;
    });

    if (fingerprint(pathA) != r.sourceHashA || fingerprint(pathB) != r.sourceHashB) {
        r.message = QStringLiteral("The source PDFs changed while comparing. Press Compare again.");
        return r;
    }
    r.ok = true;
    r.elapsedMs = t0.elapsed();
    return r;
}

// ── báo cáo PDF ─────────────────────────────────────────────────────────────
bool exportReport(const Result& r, const QString& pathA, const QString& pathB,
                  const QString& outPdf, QString* err, bool* sourcesChanged) {
    if (sourcesChanged) *sourcesChanged = false;
    if (!r.ok) {
        if (err) *err = QStringLiteral("nothing to report — run the comparison first");
        return false;
    }
    if (err) err->clear();
    auto fail = [&](const QString& message) { if (err) *err = message; return false; };
    auto stale = [&] {
        if (sourcesChanged) *sourcesChanged = true;
        return fail(QStringLiteral("The source PDFs have changed or cannot be read. Press Compare again before exporting."));
    };
    auto sameFile = [](const QString& a, const QString& b) {
        const QFileInfo x(a), y(b);
#ifdef Q_OS_WIN
        constexpr auto cs = Qt::CaseInsensitive;
#else
        constexpr auto cs = Qt::CaseSensitive;
#endif
        return x.absoluteFilePath().compare(y.absoluteFilePath(), cs) == 0 ||
               (!x.canonicalFilePath().isEmpty() && !y.canonicalFilePath().isEmpty() &&
                x.canonicalFilePath().compare(y.canonicalFilePath(), cs) == 0);
    };
    if (outPdf.isEmpty() || sameFile(outPdf, pathA) || sameFile(outPdf, pathB))
        return fail(QStringLiteral("Choose a new report file; the original PDFs are read-only"));

    Doc after;
    after.path = pathB;
    if (r.sourceHashA.isEmpty() || r.sourceHashB.isEmpty() || !after.open(nullptr) ||
        after.n != r.pagesB || fingerprint(pathA) != r.sourceHashA || fingerprint(after.file) != r.sourceHashB)
        return stale();
    QSaveFile output(outPdf);
    if (!output.open(QIODevice::WriteOnly)) return fail(output.errorString());

    auto setString = [](FPDF_ANNOTATION annot, const char* key, const QString& value) {
        return FPDFAnnot_SetStringValue(annot, key, reinterpret_cast<FPDF_WIDESTRING>(value.utf16()));
    };
    for (const PageDiff& pd : r.pages) {
        if (pd.b < 0 || pd.identical()) continue;
        QMutexLocker lock(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
        FPDF_PAGE page = FPDF_LoadPage(after.raw(), pd.b);
        if (!page) return fail(QStringLiteral("Cannot open revised page %1").arg(pd.b + 1));
        const double width = FPDF_GetPageWidth(page), height = FPDF_GetPageHeight(page);
        const QVector<DiffRegion> regions = regionsWithTextChanges(pd);
        bool pageOk = true;
        for (int i = 0; i < regions.size() && pageOk; ++i) {
            const auto& region = regions[i];
            const QRectF norm = region.rect.intersected(QRectF(0, 0, 1, 1));
            if (norm.isEmpty()) continue;
            const QRectF box = QRectF(norm.x() * width, norm.y() * height,
                                      norm.width() * width, norm.height() * height)
                                   .adjusted(-3, -3, 3, 3)
                                   .intersected(QRectF(0, 0, width, height));
            const auto outline = cloudOutline(box, 12.0);
            std::vector<FS_POINTF> points;
            float left = 1e9f, bottom = 1e9f, right = -1e9f, top = -1e9f;
            for (const auto& point : outline) {
                double x = 0, y = 0;
                FPDF_DeviceToPage(page, 0, 0, int(std::lround(width * 100)), int(std::lround(height * 100)),
                                  0, int(std::lround(point.x() * 100)), int(std::lround(point.y() * 100)), &x, &y);
                points.push_back(FS_POINTF{float(x), float(y)});
                left = std::min(left, float(x)); right = std::max(right, float(x));
                bottom = std::min(bottom, float(y)); top = std::max(top, float(y));
            }
            FPDF_ANNOTATION annot = FPDFPage_CreateAnnot(page, FPDF_ANNOT_INK);
            if (!annot) { pageOk = false; break; }
            const QColor color = kindColor(region.kind);
            const QString kind = region.kind == Change::Added ? QStringLiteral("Added") :
                                 region.kind == Change::Removed ? QStringLiteral("Removed") : QStringLiteral("Changed");
            QString contents = QStringLiteral("%1 region %2\nBefore: %3\nAfter: %4\n")
                                   .arg(kind).arg(i + 1).arg(QFileInfo(pathA).fileName(), QFileInfo(pathB).fileName());
            for (const auto& change : pd.changes) {
                if (!norm.intersects(change.where)) continue;
                contents += change.kind == Change::Changed ? change.a + QStringLiteral(" → ") + change.b :
                            change.kind == Change::Added ? QStringLiteral("Added: ") + change.b : QStringLiteral("Removed: ") + change.a;
                contents += QLatin1Char('\n');
            }
            const FS_RECTF bounds{left - 2, top + 2, right + 2, bottom - 2};
            pageOk = FPDFAnnot_AddInkStroke(annot, points.data(), points.size()) >= 0 &&
                     FPDFAnnot_SetRect(annot, &bounds) && FPDFAnnot_SetBorder(annot, 0, 0, 1.4f) &&
                     FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_Color, color.red(), color.green(), color.blue(), 255) &&
                     FPDFAnnot_SetFlags(annot, FPDF_ANNOT_FLAG_PRINT) &&
                     setString(annot, "T", QStringLiteral("TorReader comparison")) &&
                     setString(annot, "Subj", kind) && setString(annot, "Contents", contents) &&
                     setString(annot, "NM", QStringLiteral("TRCMP-%1-%2").arg(pd.b + 1).arg(i + 1));
            // Store an explicit vector appearance for readers that do not synthesize InkList.
            FPDF_PAGEOBJECT path = FPDFPageObj_CreateNewPath(points.front().x, points.front().y);
            if (path) {
                for (size_t k = 1; k < points.size(); ++k) FPDFPath_LineTo(path, points[k].x, points[k].y);
                FPDFPageObj_SetStrokeColor(path, color.red(), color.green(), color.blue(), 255);
                FPDFPageObj_SetStrokeWidth(path, 1.4f);
                FPDFPath_SetDrawMode(path, FPDF_FILLMODE_NONE, 1);
                if (!pageOk || !FPDFAnnot_AppendObject(annot, path)) {
                    FPDFPageObj_Destroy(path);
                    pageOk = false;
                }
            } else pageOk = false;
            FPDFPage_CloseAnnot(annot);
        }
        FPDF_ClosePage(page);
        if (!pageOk) return fail(QStringLiteral("Cannot create comparison clouds on revised page %1").arg(pd.b + 1));
    }
    if (!r.onlyA.isEmpty()) {
        QMutexLocker lock(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
        FPDF_PAGE page = FPDF_LoadPage(after.raw(), 0);
        FPDF_ANNOTATION note = page ? FPDFPage_CreateAnnot(page, FPDF_ANNOT_TEXT) : nullptr;
        if (!note) { if (page) FPDF_ClosePage(page); return fail(QStringLiteral("Cannot record removed pages")); }
        const FS_RECTF rect{12, 36, 36, 12};
        const bool ok = FPDFAnnot_SetRect(note, &rect) && FPDFAnnot_SetFlags(note, FPDF_ANNOT_FLAG_PRINT) &&
                        setString(note, "T", QStringLiteral("TorReader comparison")) &&
                        setString(note, "Contents", QStringLiteral("Removed from the revised document: %1").arg(r.onlyA.join(QStringLiteral(", "))));
        FPDFPage_CloseAnnot(note);
        FPDF_ClosePage(page);
        if (!ok) return fail(QStringLiteral("Cannot record removed pages"));
    }
    struct Writer {
        FPDF_FILEWRITE api{};
        QSaveFile* file = nullptr;
        static int write(FPDF_FILEWRITE* api, const void* data, unsigned long size) {
            return reinterpret_cast<Writer*>(api)->file->write(static_cast<const char*>(data), size) == size;
        }
    } writer;
    writer.api.version = 1;
    writer.api.WriteBlock = Writer::write;
    writer.file = &output;
    {
        QMutexLocker lock(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    TR_HOLDER_TAG();
        if (!FPDF_SaveAsCopy(after.raw(), &writer.api, FPDF_NO_INCREMENTAL))
            return fail(QStringLiteral("Cannot save comparison report"));
    }
    // Check the paths again after saving to the temporary output. If an external
    // save replaced either source meanwhile, QSaveFile leaves any old report intact.
    if (fingerprint(pathA) != r.sourceHashA || fingerprint(pathB) != r.sourceHashB) return stale();
    if (!output.commit()) return fail(output.errorString());
    return true;
}

QColor kindColor(Change::Kind kind) {
    switch (kind) {
    case Change::Added: return QColor(24, 96, 224);
    case Change::Removed: return QColor(215, 38, 38);
    case Change::Changed: return QColor(214, 118, 0);
    }
    return QColor(214, 118, 0);
}

QImage composeOverlay(const QImage& imgA, const QImage& imgB, double opacityB) {
    if (imgA.isNull() && imgB.isNull()) return QImage();
    const QSize size = imgA.isNull() ? imgB.size() : imgA.size();
    QImage a = imgA.isNull() ? QImage(size, QImage::Format_ARGB32)
                             : imgA.convertToFormat(QImage::Format_ARGB32);
    if (imgA.isNull()) a.fill(Qt::white);
    QImage b = imgB.isNull() ? QImage(size, QImage::Format_ARGB32)
                             : imgB.convertToFormat(QImage::Format_ARGB32);
    if (imgB.isNull()) b.fill(Qt::white);
    if (b.size() != size) b = b.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    const double opacity = std::clamp(opacityB, 0.0, 1.0);
    QImage out(size, QImage::Format_ARGB32);
    for (int y = 0; y < size.height(); ++y) {
        const auto* rowA = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* rowB = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        auto* result = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const QRgb pa = imgA.isNull() ? qRgb(255, 255, 255) : rowA[x];
            const QRgb pb = imgB.isNull() ? qRgb(255, 255, 255) : rowB[x];
            const double inkA = (255 - std::min({qRed(pa), qGreen(pa), qBlue(pa)})) / 255.0;
            const double inkB = (255 - std::min({qRed(pb), qGreen(pb), qBlue(pb)})) / 255.0 * opacity;
            const double common = std::min(inkA, inkB);
            const double onlyA = std::max(0.0, inkA - common);
            const double onlyB = std::max(0.0, inkB - common);
            const int red = std::clamp(int(std::lround(255 - common * 195 - onlyA * 35 - onlyB * 230)), 0, 255);
            const int green = std::clamp(int(std::lround(255 - common * 195 - onlyA * 220 - onlyB * 160)), 0, 255);
            const int blue = std::clamp(int(std::lround(255 - common * 195 - onlyA * 220 - onlyB * 30)), 0, 255);
            result[x] = qRgb(red, green, blue);
        }
    }
    return out;
}

DateInfo detectDocumentDate(const QString& path, const QByteArray& pwd) {
    DateInfo result;
    if (path.isEmpty()) return result;

    auto parseDate = [](const QString& text) -> QDate {
        static const QRegularExpression ymdCompact(
            QStringLiteral("(?<!\\d)(20\\d{2})(0[1-9]|1[0-2])(0[1-9]|[12]\\d|3[01])(?!\\d)"));
        static const QRegularExpression ymd(
            QStringLiteral("(?<!\\d)(20\\d{2})[-_./ ](0?[1-9]|1[0-2])[-_./ ](0?[1-9]|[12]\\d|3[01])(?!\\d)"));
        static const QRegularExpression dmy(
            QStringLiteral("(?<!\\d)(0?[1-9]|[12]\\d|3[01])[-_./ ](0?[1-9]|1[0-2])[-_./ ](20\\d{2})(?!\\d)"));
        static const QRegularExpression yymmdd(
            QStringLiteral("(?<!\\d)([0-4]\\d)(0[1-9]|1[0-2])(0[1-9]|[12]\\d|3[01])(?!\\d)"));
        const QRegularExpression* formats[]{&ymdCompact, &ymd, &dmy, &yymmdd};
        QDate latest;
        for (int format = 0; format < 4; ++format) {
            auto matches = formats[format]->globalMatch(text);
            while (matches.hasNext()) {
                const auto match = matches.next();
                const int year = match.captured(format == 2 ? 3 : 1).toInt() + (format == 3 ? 2000 : 0);
                const QDate candidate(year, match.captured(2).toInt(),
                                      match.captured(format == 2 ? 1 : 3).toInt());
                if (candidate.isValid() && (!latest.isValid() || candidate > latest)) latest = candidate;
            }
        }
        return latest;
    };

    const QFileInfo info(path);
    QDate date = parseDate(info.completeBaseName());
    if (date.isValid()) {
        result.timestamp = QDateTime(date, QTime(12, 0));
        result.source = QStringLiteral("filename");
        return result;
    }

    // Drawing issue dates are commonly printed in the lower-right title block.
    // Use the latest valid issue in its revision history, before the filesystem date.
    Doc doc;
    doc.path = path;
    doc.pwd = pwd;
    QString error;
    if (doc.open(&error)) {
        const QSizeF page = doc.size(0);
        for (const TextLine& line : doc.lines(0)) {
            const QPointF center = line.box.center();
            if (page.width() > 0 && page.height() > 0 &&
                (center.x() < page.width() * 0.5 || center.y() < page.height() * 0.5))
                continue;
            const QDate candidate = parseDate(line.text);
            if (candidate.isValid() && (!date.isValid() || candidate > date)) date = candidate;
        }
        if (date.isValid()) {
            result.timestamp = QDateTime(date, QTime(12, 0));
            result.source = QStringLiteral("title block");
            return result;
        }
    }

    if (info.exists() && info.lastModified().isValid()) {
        result.timestamp = info.lastModified();
        result.source = QStringLiteral("file date");
    }
    return result;
}

bool shouldSwapToChronological(const QString& pathA, const QString& pathB,
                               const QByteArray& pwdA, const QByteArray& pwdB,
                               QString* reason) {
    const DateInfo dateA = detectDocumentDate(pathA, pwdA);
    const DateInfo dateB = detectDocumentDate(pathB, pwdB);
    if (!dateA.valid() || !dateB.valid()) return false;

    // Encoded issue dates are more reliable than a filesystem timestamp. Do not
    // compare unlike sources when one side only has an mtime fallback.
    const bool fileDateA = dateA.source == QStringLiteral("file date");
    const bool fileDateB = dateB.source == QStringLiteral("file date");
    if (fileDateA != fileDateB) return false;

    const qint64 secondsA = dateA.timestamp.toSecsSinceEpoch();
    const qint64 secondsB = dateB.timestamp.toSecsSinceEpoch();
    if (secondsA <= secondsB) return false;
    if (fileDateA && secondsA - secondsB <= 2) return false;
    if (reason) {
        *reason = QStringLiteral("%1 is newer than %2 (%3)")
                      .arg(dateA.timestamp.date().toString(QStringLiteral("yyyy-MM-dd")),
                           dateB.timestamp.date().toString(QStringLiteral("yyyy-MM-dd")),
                           dateA.source == dateB.source ? dateA.source : QStringLiteral("date"));
    }
    return true;
}

}  // namespace pdfcmp
