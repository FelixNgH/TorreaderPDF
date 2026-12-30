// DE 26/12 14h20 (muc 2): thu nho net manh bang lay pixel TOI (tong do sang thap nhat) trong moi khoi,
// thay vi trung binh. Net den mong 1 px khong bi pha loang thanh xam khi thu ve 50 %.
#pragma once
#include <QImage>
#include <QPainter>
#include <QSize>
#include <QtGlobal>
#include <vector>

namespace tr::core {

// Chi xu ly ARGB32/RGB32 (dinh dang anh render). Tra ve anh rong neu sai dau vao.
inline QImage thinStrokeDownscale(const QImage& src, int dstW, int dstH) {
    if (src.isNull() || dstW <= 0 || dstH <= 0) return {};
    if (src.format() != QImage::Format_RGB32 && src.format() != QImage::Format_ARGB32) return {};
    QImage out(dstW, dstH, QImage::Format_RGB32);
    const int sw = src.width(), sh = src.height();
    // Tich phan so pixel TOI (luma < 128) de tinh ti le toi cua CUA SO quanh khoi (O(1) moi khoi).
    const int iw = sw + 1;
    std::vector<int> integ(size_t(iw) * size_t(sh + 1), 0);
    for (int y = 0; y < sh; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        int run = 0;
        for (int x = 0; x < sw; ++x) {
            const QRgb p = row[x];
            const int l = (qRed(p) * 77 + qGreen(p) * 150 + qBlue(p) * 29) >> 8;
            if (l < 128) ++run;
            integ[size_t(y + 1) * iw + (x + 1)] = integ[size_t(y) * iw + (x + 1)] + run;
        }
    }
    auto darkCount = [&](int xa, int ya, int xb, int yb) {   // [xa,xb) x [ya,yb), da cat bien
        xa = qBound(0, xa, sw); xb = qBound(0, xb, sw);
        ya = qBound(0, ya, sh); yb = qBound(0, yb, sh);
        if (xb <= xa || yb <= ya) return 0;
        return integ[size_t(yb) * iw + xb] - integ[size_t(ya) * iw + xb]
             - integ[size_t(yb) * iw + xa] + integ[size_t(ya) * iw + xa];
    };
    for (int dy = 0; dy < dstH; ++dy) {
        const int y0 = int(qint64(dy) * sh / dstH);
        int y1 = int(qint64(dy + 1) * sh / dstH);
        if (y1 <= y0) y1 = y0 + 1;
        QRgb* outRow = reinterpret_cast<QRgb*>(out.scanLine(dy));
        for (int dx = 0; dx < dstW; ++dx) {
            const int x0 = int(qint64(dx) * sw / dstW);
            int x1 = int(qint64(dx + 1) * sw / dstW);
            if (x1 <= x0) x1 = x0 + 1;
            // Khoi day (gach dac, trung binh sang < 100): lay TRUNG BINH de khong thanh mang den dac.
            // Khoi thuong (net manh tren nen trang): lay pixel TOI nhat de net khong bi loang.
            QRgb best = 0xffffffffu;
            int bestL = 256;
            qint64 sumR = 0, sumG = 0, sumB = 0, sumL = 0;
            int n = 0;
            for (int y = y0; y < y1 && y < sh; ++y) {
                const QRgb* row = reinterpret_cast<const QRgb*>(src.constScanLine(y));
                for (int x = x0; x < x1 && x < sw; ++x) {
                    const QRgb p = row[x];
                    const int l = (qRed(p) * 77 + qGreen(p) * 150 + qBlue(p) * 29) >> 8;
                    if (l < bestL) { bestL = l; best = p; }
                    sumR += qRed(p); sumG += qGreen(p); sumB += qBlue(p); sumL += l;
                    ++n;
                }
            }
            // DE 26/12 15h09 (muc 2, lan 3): gach day chua hoa ca khoi "thua" (chua du toi). Cua so quanh khoi
            // (1 khoi moi phia) >= 1/2 pixel toi ⇒ vung gach day ⇒ TRUNG BINH. Net manh don le co cua so it toi ⇒ pixel toi.
            const int bw = x1 - x0, bh = y1 - y0;
            const int wArea = (2 * bw + bw) * (2 * bh + bh) ;   // xap xi 3x3 khoi
            const int wDark = darkCount(x0 - bw, y0 - bh, x1 + bw, y1 + bh);
            const bool hatchWindow = wArea > 0 && wDark * 2 >= wArea;
            if (n > 0 && (sumL / n < 100 || hatchWindow)) {
                outRow[dx] = qRgb(int(sumR / n), int(sumG / n), int(sumB / n));
            } else {
                outRow[dx] = qRgb(qRed(best), qGreen(best), qBlue(best));
            }
        }
    }
    return out;
}

// DE 26/12 15h09 (muc 2): MOT nguon cho moi duong thu nho anh (o tile, vung lat, patch, tap).
// Ti le <= 0,7: pixel TOI (thinStrokeDownscale), KHONG con cận 0,2 (cận cũ tạo đường ranh x≈600 giữa
// ô 0,25 và ô 0,15). Ô có alpha được hợp lên nền trắng trước. Phóng to / ≥ 0,7 hoặc sai định dạng ⇒ Smooth.
inline QImage thinAwareScale(const QImage& in, const QSize& to) {
    if (in.isNull() || to.isEmpty() || in.size() == to) return in;
    const double ratio = double(to.width()) / double(in.width());
    if (ratio > 0.7) return in.scaled(to, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage src = in;
    if (src.format() == QImage::Format_ARGB32 || src.format() == QImage::Format_ARGB32_Premultiplied) {
        QImage flat(in.size(), QImage::Format_RGB32);
        flat.fill(Qt::white);
        QPainter fp(&flat);
        fp.drawImage(0, 0, in);
        fp.end();
        src = flat;
    } else if (src.format() != QImage::Format_RGB32) {
        return in.scaled(to, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    QImage out = thinStrokeDownscale(src, to.width(), to.height());
    return out.isNull() ? in.scaled(to, Qt::IgnoreAspectRatio, Qt::SmoothTransformation) : out;
}

} // namespace tr::core
