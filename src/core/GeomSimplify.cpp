#include "GeomSimplify.h"

#include <QElapsedTimer>
#include <QHash>
#include <QLineF>
#include <QSet>
#include <QString>
#include <algorithm>
#include <functional>
#include <cmath>

namespace geoms {

namespace {

// Toạ độ đã "bắt dính" về lưới 0,5 pt: hai nét vẽ cùng một chỗ nhưng lệch 0,05 pt
// (do CTM khác nhau) phải được coi là CÙNG một điểm nối.
inline long snap(double v) { return std::lround(v * 2.0); }
inline QPointF unsnap(long x, long y) { return QPointF(double(x) / 2.0, double(y) / 2.0); }

QString ptKey(long x, long y) {
    return QString::number(x) + QLatin1Char(',') + QString::number(y);
}

struct Seg {
    long ax = 0, ay = 0, bx = 0, by = 0;   // đã snap
    int  style = 0;
    bool curve = false;
    bool used = false;
};

struct StyleInfo {
    QString layer, dash;
    QColor  stroke, fill;
    double  width = 1.0;
    int     op = 0;         // 0 nét, 1 tô, 2 cả hai
    bool    curve = false;
};

double distToLine(const QPointF& p, const QPointF& a, const QPointF& b) {
    const double dx = b.x() - a.x(), dy = b.y() - a.y();
    const double len2 = dx * dx + dy * dy;
    if (len2 < 1e-9) return QLineF(a, p).length();
    const double t = ((p.x() - a.x()) * dx + (p.y() - a.y()) * dy) / len2;
    const double tc = qBound(0.0, t, 1.0);
    return std::hypot(p.x() - (a.x() + tc * dx), p.y() - (a.y() + tc * dy));
}

bool isAxisAlignedRect(const QVector<QPointF>& p) {
    if (p.size() != 4) return false;
    for (int i = 0; i < 4; ++i) {
        const QPointF& a = p[i];
        const QPointF& b = p[(i + 1) % 4];
        if (qAbs(a.x() - b.x()) > 0.8 && qAbs(a.y() - b.y()) > 0.8) return false;
    }
    return true;
}

// Hình tròn: mọi đỉnh cách tâm gần bằng nhau. Điểm điều khiển Bezier KHÔNG còn
// trong danh sách (đã rút cung thành đoạn) nên phép thử này đúng.
QRectF boxOf(const QVector<QPointF>& pts) {
    if (pts.isEmpty()) return QRectF();
    double x0 = pts[0].x(), x1 = x0, y0 = pts[0].y(), y1 = y0;
    for (const QPointF& p : pts) {
        x0 = qMin(x0, p.x()); x1 = qMax(x1, p.x());
        y0 = qMin(y0, p.y()); y1 = qMax(y1, p.y());
    }
    return QRectF(x0, y0, x1 - x0, y1 - y0);
}

bool asCircle(const QVector<QPointF>& p, QPointF* center, double* radius) {
    if (p.size() < 10) return false;
    // 🔴 Tâm phải lấy từ HỘP BAO, không phải TRUNG BÌNH CỘNG các đỉnh: sau khi bỏ
    // đỉnh thẳng hàng, các đỉnh còn lại KHÔNG đối xứng (13 đỉnh lệch 0,92 pt) ⇒
    // trung bình cộng lệch khỏi tâm thật, phương sai bán kính vượt ngưỡng và hình
    // tròn bị gọi là "đa giác 13 cạnh" (đo được trên sheet A-101).
    const QRectF bb = boxOf(p);
    if (bb.width() < 2.0) return false;
    if (qAbs(bb.width() - bb.height()) > qMax(1.0, bb.width() * 0.06)) return false;
    double cx = bb.center().x(), cy = bb.center().y();
    double rsum = 0;
    for (const QPointF& q : p) rsum += std::hypot(q.x() - cx, q.y() - cy);
    const double r = rsum / p.size();
    if (r < 2.0) return false;
    const double tol = qMax(0.6, r * 0.04);
    for (const QPointF& q : p) {
        if (qAbs(std::hypot(q.x() - cx, q.y() - cy) - r) > tol) return false;
    }
    *center = QPointF(cx, cy);
    *radius = r;
    return true;
}

} // namespace

bool pointInPolygon(const QVector<QPointF>& poly, const QPointF& p) {
    if (poly.size() < 3) return false;
    bool in = false;
    for (int i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const QPointF& a = poly[i];
        const QPointF& b = poly[j];
        if (((a.y() > p.y()) != (b.y() > p.y()))
            && (p.x() < (b.x() - a.x()) * (p.y() - a.y()) / (b.y() - a.y() + 1e-12) + a.x()))
            in = !in;
    }
    return in;
}

Result build(const pdfstruct::RawDoc::PageGfx& gfx,
             const QVector<QRectF>& textBoxes,
             const QRectF& pageBox) {
    QElapsedTimer timer;
    timer.start();
    Result res;

    // ── 1. bảng kiểu vẽ + cắt subpath thành đoạn ─────────────────────────────
    QVector<StyleInfo> styles;
    QHash<QString, int> styleIndex;
    auto styleOf = [&](const pdfstruct::VecItem& v) -> int {
        const QString key = QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
                                .arg(v.layer)
                                .arg(v.strokeColor.name(QColor::HexArgb))
                                .arg(v.fillColor.isValid() ? v.fillColor.name(QColor::HexArgb) : QString())
                                .arg(qRound(v.lineWidth * 10))
                                .arg(v.dash)
                                .arg(v.op)
                                .arg(v.hasCurve ? 1 : 0);
        auto it = styleIndex.constFind(key);
        if (it != styleIndex.constEnd()) return it.value();
        StyleInfo si;
        si.layer = v.layer;
        si.dash = v.dash;
        si.stroke = v.strokeColor;
        si.fill = v.fillColor;
        si.width = v.lineWidth;
        si.op = v.op;
        si.curve = v.hasCurve;
        styles.append(si);
        styleIndex.insert(key, int(styles.size()) - 1);
        return int(styles.size()) - 1;
    };

    QVector<Seg> segs;
    for (const pdfstruct::VecItem& v : gfx.vecs) {
        const int st = styleOf(v);
        for (const QVector<QPointF>& sp : v.paths) {
            for (int i = 0; i + 1 < sp.size(); ++i) {
                Seg s;
                s.ax = snap(sp[i].x());     s.ay = snap(sp[i].y());
                s.bx = snap(sp[i + 1].x()); s.by = snap(sp[i + 1].y());
                if (s.ax == s.bx && s.ay == s.by) continue;      // đoạn rỗng
                s.style = st;
                s.curve = v.hasCurve;
                segs.append(s);
            }
            // subpath khép kín: thêm đoạn nối điểm cuối về điểm đầu
            if (v.closed && sp.size() > 2) {
                Seg s;
                s.ax = snap(sp.last().x());  s.ay = snap(sp.last().y());
                s.bx = snap(sp.first().x()); s.by = snap(sp.first().y());
                if (!(s.ax == s.bx && s.ay == s.by)) {
                    s.style = st;
                    s.curve = v.hasCurve;
                    segs.append(s);
                }
            }
        }
    }
    res.segmentsIn = segs.size();

    // ── 2. bỏ đoạn TRÙNG (cùng hai đầu, cùng kiểu) ───────────────────────────
    QSet<QString> seen;
    QVector<Seg> uniq;
    uniq.reserve(segs.size());
    for (const Seg& s : segs) {
        const bool flip = (s.ax > s.bx) || (s.ax == s.bx && s.ay > s.by);
        const QString key = (flip
            ? ptKey(s.bx, s.by) + QLatin1Char('>') + ptKey(s.ax, s.ay)
            : ptKey(s.ax, s.ay) + QLatin1Char('>') + ptKey(s.bx, s.by))
            + QLatin1Char('#') + QString::number(s.style);
        if (seen.contains(key)) continue;
        seen.insert(key);
        uniq.append(s);
    }
    res.segmentsAfterDedupe = uniq.size();
    res.segmentsDropped = res.segmentsIn - uniq.size();
    for (const Seg& s : uniq)
        res.lenIn += std::hypot(double(s.bx - s.ax), double(s.by - s.ay)) / 2.0;

    // ── 3. nối đoạn tại điểm nối bậc 2 ───────────────────────────────────────
    QHash<QString, QVector<int>> atNode;      // điểm → các đoạn chạm điểm đó
    for (int i = 0; i < uniq.size(); ++i) {
        atNode[ptKey(uniq[i].ax, uniq[i].ay)].append(i);
        atNode[ptKey(uniq[i].bx, uniq[i].by)].append(i);
    }
    auto other = [&](const Seg& s, long x, long y) {
        return (s.ax == x && s.ay == y) ? QPointF(double(s.bx) / 2.0, double(s.by) / 2.0)
                                        : QPointF(double(s.ax) / 2.0, double(s.ay) / 2.0);
    };

    QVector<QVector<QPointF>> chains;
    QVector<int> chainStyle, chainSegCount;
    QVector<bool> chainCurve;
    QVector<char> chainClosed;

    auto walk = [&](int startSeg, long sx, long sy) {
        QVector<QPointF> pts;
        pts.append(unsnap(sx, sy));
        int cur = startSeg;
        long cx = sx, cy = sy;
        int used = 0;
        bool closed = false;
        bool curve = false;
        QPointF lastPt = unsnap(sx, sy);
        while (cur >= 0 && !uniq[cur].used) {
            uniq[cur].used = true;
            ++used;
            curve = curve || uniq[cur].curve;
            const QPointF nxt = other(uniq[cur], cx, cy);
            pts.append(nxt);
            const long nx = snap(nxt.x()), ny = snap(nxt.y());
            if (nx == sx && ny == sy && pts.size() > 2) { closed = true; break; }
            // 🔴 ĐI QUA NGÃ BA/NGÃ TƯ: bản vẽ thật (Revit/AutoCAD) vẽ tường thành
            // nhiều đoạn gặp nhau ở mối nối bậc 3-4. Dừng ở đó thì MỖI PHÒNG bị cắt
            // thành nhiều polyline HỞ ⇒ không nhận ra hình khép kín (đo trên bản vẽ
            // thật: 23 657 hình mà chỉ 5 hình kín). Nay: tại mối nối nhiều nhánh,
            // chọn nhánh **đi thẳng nhất** (góc lệch ≤ 45°) — đúng cách mắt người
            // nối một bức tường qua chỗ có vách khác cắm vào.
            const QVector<int>& lst = atNode.value(ptKey(nx, ny));
            QVector<int> freeSegs;
            for (int s : lst)
                if (!uniq[s].used) freeSegs.append(s);
            if (freeSegs.isEmpty()) break;
            int nxtSeg = freeSegs.first();
            if (freeSegs.size() > 1) {
                const QPointF in = nxt - lastPt;
                const double inLen = std::hypot(in.x(), in.y());
                double bestCos = 0.70710678;      // cos 45°
                int best = -1;
                for (int s : freeSegs) {
                    const QPointF out = other(uniq[s], nx, ny) - nxt;
                    const double outLen = std::hypot(out.x(), out.y());
                    if (inLen < 1e-6 || outLen < 1e-6) continue;
                    const double cs = (in.x() * out.x() + in.y() * out.y()) / (inLen * outLen);
                    if (cs > bestCos) { bestCos = cs; best = s; }
                }
                if (best < 0) break;              // mọi nhánh đều gãy > 45° ⇒ dừng
                nxtSeg = best;
            }
            lastPt = nxt;
            cx = nx; cy = ny;
            cur = nxtSeg;
        }
        if (pts.size() >= 2) {
            chains.append(pts);
            chainStyle.append(uniq[startSeg].style);
            chainSegCount.append(used);
            chainCurve.append(curve);
            chainClosed.append(closed ? 1 : 0);
        }
    };

    // bắt đầu từ điểm nối bậc ≠ 2 (đầu hở, ngã ba) trước
    for (int i = 0; i < uniq.size(); ++i) {
        if (uniq[i].used) continue;
        const QVector<int>& la = atNode.value(ptKey(uniq[i].ax, uniq[i].ay));
        const QVector<int>& lb = atNode.value(ptKey(uniq[i].bx, uniq[i].by));
        if (la.size() != 2) { walk(i, uniq[i].ax, uniq[i].ay); continue; }
        if (lb.size() != 2) { walk(i, uniq[i].bx, uniq[i].by); continue; }
        // bậc 2 cả hai đầu: để vòng sau (có thể là chu trình kín)
    }
    for (int i = 0; i < uniq.size(); ++i) {
        if (uniq[i].used) continue;
        walk(i, uniq[i].ax, uniq[i].ay);
    }

    // ── 4. bỏ đỉnh thẳng hàng + 5. phân loại ────────────────────────────────
    res.shapes.reserve(chains.size());
    for (int ci = 0; ci < chains.size(); ++ci) {
        QVector<QPointF> p = chains[ci];
        const bool closed = chainClosed[ci] != 0;
        if (closed && p.size() > 2) p.removeLast();       // điểm cuối trùng điểm đầu
        // bỏ đỉnh nằm giữa hai đỉnh thẳng hàng
        QVector<QPointF> simp;
        for (int i = 0; i < p.size(); ++i) {
            if (!simp.isEmpty() && i + 1 < p.size()) {
                const QPointF& a = simp.last();
                const QPointF& b = p[i];
                const QPointF& c = p[i + 1];
                if (distToLine(b, a, c) < 0.35
                    && QLineF(a, b).length() + QLineF(b, c).length() <= QLineF(a, c).length() + 0.6)
                    continue;                              // b nằm trên đoạn a→c
            }
            simp.append(p[i]);
        }
        if (closed && simp.size() > 3) {
            // đỉnh đầu/cuối cũng có thể thẳng hàng qua điểm nối vòng
            const QPointF a = simp[simp.size() - 2];
            const QPointF b = simp.last();
            const QPointF c = simp[0];
            if (distToLine(b, a, c) < 0.35) simp.removeLast();
        }
        if (simp.size() < 2) continue;

        Shape sh;
        sh.pts = simp;
        sh.box = boxOf(simp);
        sh.closed = closed;
        sh.layer = styles[chainStyle[ci]].layer;
        sh.dash = styles[chainStyle[ci]].dash;
        sh.stroke = styles[chainStyle[ci]].stroke;
        sh.fill = styles[chainStyle[ci]].fill;
        sh.width = styles[chainStyle[ci]].width;
        sh.filled = (styles[chainStyle[ci]].op != 0) && sh.fill.isValid();
        sh.curve = chainCurve[ci];
        sh.segCount = chainSegCount[ci];

        if (closed) {
            QPointF c;
            double r = 0;
            if (asCircle(simp, &c, &r)) {
                sh.kind = QStringLiteral("circle");
                sh.center = c;
                sh.radius = r;
                sh.sides = 0;
            } else if (isAxisAlignedRect(simp)) {
                sh.kind = QStringLiteral("rect");
                sh.sides = 4;
            } else {
                sh.kind = QStringLiteral("polygon");
                sh.sides = simp.size();
            }
        } else if (simp.size() == 2) {
            sh.kind = QStringLiteral("line");
        } else if (sh.filled) {
            sh.kind = QStringLiteral("area");
        } else {
            sh.kind = QStringLiteral("polyline");
        }
        for (int k = 0; k + 1 < sh.pts.size(); ++k) {
            res.lenOut += QLineF(sh.pts[k], sh.pts[k + 1]).length();
            ++res.segmentsOut;
        }
        if (sh.closed && sh.pts.size() > 2) {
            res.lenOut += QLineF(sh.pts.last(), sh.pts.first()).length();
            ++res.segmentsOut;
        }
        res.shapes.append(sh);
    }

    // ── 6. đánh số ỔN ĐỊNH: cùng một trang ⇒ cùng thứ tự giữa các lượt gọi ──
    std::stable_sort(res.shapes.begin(), res.shapes.end(), [](const Shape& a, const Shape& b) {
        if (a.layer != b.layer) return a.layer < b.layer;
        if (qAbs(a.box.top() - b.box.top()) > 0.6) return a.box.top() > b.box.top();
        if (qAbs(a.box.left() - b.box.left()) > 0.6) return a.box.left() < b.box.left();
        if (a.kind != b.kind) return a.kind < b.kind;
        return a.pts.size() < b.pts.size();
    });
    for (int i = 0; i < res.shapes.size(); ++i) res.shapes[i].id = i + 1;

    // ── 7. nhóm theo vùng (gần nhau ≤ 3 pt) ─────────────────────────────────
    const int n = res.shapes.size();
    if (n > 0 && n <= 2000) {
        QVector<int> parent(n);
        for (int i = 0; i < n; ++i) parent[i] = i;
        std::function<int(int)> find = [&](int x) {
            while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
            return x;
        };
        const double cell = 48.0;
        QHash<qint64, QVector<int>> grid;
        auto keyOf = [](int gx, int gy) { return (qint64(gx) << 32) ^ quint32(gy); };
        for (int i = 0; i < n; ++i) {
            const int gx = int(std::floor(res.shapes[i].box.center().x() / cell));
            const int gy = int(std::floor(res.shapes[i].box.center().y() / cell));
            grid[keyOf(gx, gy)].append(i);
        }
        for (int i = 0; i < n; ++i) {
            const QRectF gi = res.shapes[i].box.adjusted(-3, -3, 3, 3);
            const int gx = int(std::floor(res.shapes[i].box.center().x() / cell));
            const int gy = int(std::floor(res.shapes[i].box.center().y() / cell));
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy) {
                    auto it = grid.constFind(keyOf(gx + dx, gy + dy));
                    if (it == grid.constEnd()) continue;
                    for (int j : it.value()) {
                        if (j <= i) continue;
                        if (!gi.intersects(res.shapes[j].box)) continue;
                        const int a = find(i), b = find(j);
                        if (a != b) parent[a] = b;
                    }
                }
        }
        QHash<int, int> groupNo;
        for (int i = 0; i < n; ++i) {
            const int r = find(i);
            if (!groupNo.contains(r)) groupNo.insert(r, groupNo.size());
            res.shapes[i].group = groupNo.value(r);
        }
    }

    // ── 8. quan hệ CHỨA (hình trong hình, chữ trong hình) ───────────────────
    res.textShape.fill(-1, textBoxes.size());
    res.nearText.resize(res.shapes.size());
    if (n > 0 && n <= 1200) {
        // lưới thưa để không phải so O(n²) trên trang CAD dày
        const double cell = 96.0;
        QHash<qint64, QVector<int>> grid;
        auto keyOf = [](int gx, int gy) { return (qint64(gx) << 32) ^ quint32(gy); };
        for (int i = 0; i < n; ++i) {
            if (!res.shapes[i].closed) continue;
            const QRectF& b = res.shapes[i].box;
            const int gx0 = int(std::floor(b.left() / cell)), gx1 = int(std::floor(b.right() / cell));
            const int gy0 = int(std::floor(b.top() / cell)), gy1 = int(std::floor(b.bottom() / cell));
            for (int gx = gx0; gx <= gx1; ++gx)
                for (int gy = gy0; gy <= gy1; ++gy) grid[keyOf(gx, gy)].append(i);
        }
        auto candidatesAt = [&](const QPointF& p) {
            QVector<int> out;
            auto it = grid.constFind(keyOf(int(std::floor(p.x() / cell)), int(std::floor(p.y() / cell))));
            if (it != grid.constEnd()) out = it.value();
            return out;
        };
        // hình trong hình
        for (int i = 0; i < n; ++i) {
            if (!res.shapes[i].closed) continue;
            const QVector<int> cand = candidatesAt(res.shapes[i].box.center());
            // Chọn hình bao NHỎ NHẤT bằng so (rộng, cao) — KHÔNG dùng diện tích
            // (owner 09/11: không tính diện tích, kể cả để xếp thứ tự).
            int best = -1;
            double bestW = 1e18, bestH = 1e18;
            for (int j : cand) {
                if (j == i) continue;
                const Shape& host = res.shapes[j];
                if (!host.box.contains(res.shapes[i].box)) continue;
                if (!pointInPolygon(host.pts, res.shapes[i].box.center())) continue;
                const double w = host.box.width(), h = host.box.height();
                if (w < bestW - 1e-9 || (qAbs(w - bestW) <= 1e-9 && h < bestH)) {
                    bestW = w; bestH = h; best = j;
                }
            }
            res.shapes[i].parent = best;
            if (best >= 0) res.shapes[best].children.append(i);
        }
        // chữ trong hình / gần hình
        for (int t = 0; t < textBoxes.size(); ++t) {
            const QPointF c = textBoxes[t].center();
            int best = -1;
            double bestW = 1e18, bestH = 1e18;
            for (int j : candidatesAt(c)) {
                const Shape& host = res.shapes[j];
                if (!host.box.contains(textBoxes[t])) continue;
                if (!pointInPolygon(host.pts, c)) continue;
                const double w = host.box.width(), h = host.box.height();
                if (w < bestW - 1e-9 || (qAbs(w - bestW) <= 1e-9 && h < bestH)) {
                    bestW = w; bestH = h; best = j;
                }
            }
            res.textShape[t] = best;
            if (best >= 0) res.shapes[best].text.append(t);
        }
        for (int i = 0; i < n; ++i) {
            const QRectF grown = res.shapes[i].box.adjusted(-12, -12, 12, 12);
            for (int t = 0; t < textBoxes.size(); ++t) {
                if (res.textShape[t] == i) continue;
                if (!grown.intersects(textBoxes[t])) continue;
                res.nearText[i].append(t);
                if (res.nearText[i].size() >= 6) break;
            }
        }
    } else if (!textBoxes.isEmpty()) {
        res.textShape.fill(-1, textBoxes.size());
        res.nearText.resize(res.shapes.size());
    }

    res.ms = int(timer.elapsed());
    return res;
}

} // namespace geoms
