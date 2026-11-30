#include "ShellThumb.h"
#include <QDir>

namespace {
// CHI harness: TORREADER_SHELLTHUMB_FAKE=<anh.png> thay cho thumbnail he thong (may do khong co trinh tao thumbnail PDF) de kiem duong
// dan D dau-cuoi. Log ghi ro "GIA LAP"; khong bao gio la nguon that.
QImage fakeFromEnv() {
    const QByteArray p = qgetenv("TORREADER_SHELLTHUMB_FAKE");
    return p.isEmpty() ? QImage() : QImage(QString::fromLocal8Bit(p));
}
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <string>
#include <vector>

namespace {
long g_lastHr = 0;   // HRESULT lan goi cuoi (chi de chan doan qua --shellthumb-probe)
QImage fromHBitmap(HBITMAP hb) {
    BITMAP bm{};
    if (!GetObjectW(hb, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) return {};
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    QImage img(bm.bmWidth, bm.bmHeight, QImage::Format_ARGB32);
    HDC dc = GetDC(nullptr);
    const int got = GetDIBits(dc, hb, 0, bm.bmHeight, img.bits(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (!got) return {};
    // Bitmap shell la PARGB (alpha nhan san). Quy ve nen trang va cat vien trong suot (hop thumbnail vuong, trang nam giua).
    int x0 = img.width(), y0 = img.height(), x1 = -1, y1 = -1;
    bool anyAlpha = false;
    for (int y = 0; y < img.height(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            if (qAlpha(row[x]) != 0) { anyAlpha = true; x0 = qMin(x0, x); x1 = qMax(x1, x); y0 = qMin(y0, y); y1 = qMax(y1, y); }
        }
    }
    if (!anyAlpha) return {};   // toan trong suot / toan 0: coi nhu khong co thumbnail that
    QImage cropped = img.copy(QRect(QPoint(x0, y0), QPoint(x1, y1)));
    QImage out(cropped.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    for (int y = 0; y < cropped.height(); ++y) {
        const QRgb* src = reinterpret_cast<const QRgb*>(cropped.constScanLine(y));
        QRgb* dst = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < cropped.width(); ++x) {
            const int a = qAlpha(src[x]);   // premultiplied: ket qua = c + (255 - a) * 255 / 255
            const int r = qMin(255, qRed(src[x])   + (255 - a));
            const int g = qMin(255, qGreen(src[x]) + (255 - a));
            const int b = qMin(255, qBlue(src[x])  + (255 - a));
            dst[x] = qRgb(r, g, b);
        }
    }
    return out;
}

QImage fetch(const QString& path, int px, unsigned flags) {
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    QImage out;
    IShellItemImageFactory* f = nullptr;
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    const HRESULT hrItem = SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&f));
    if (FAILED(hrItem)) g_lastHr = static_cast<long>(hrItem);
    if (SUCCEEDED(hrItem) && f) {
        HBITMAP hb = nullptr;
        const SIZE sz{px, px};
        const HRESULT hr = f->GetImage(sz, static_cast<SIIGBF>(flags), &hb);
        g_lastHr = static_cast<long>(hr);
        if (hr == S_OK && hb) out = fromHBitmap(hb);
        if (hb) DeleteObject(hb);
        f->Release();
    }
    if (SUCCEEDED(hrInit)) CoUninitialize();
    return out;
}
} // namespace

long ShellThumb::lastHresult() { return g_lastHr; }
QImage ShellThumb::cachedOnly(const QString& path, int px) {
    const QImage f = fakeFromEnv();
    if (!f.isNull()) return f;
    return fetch(path, px, SIIGBF_THUMBNAILONLY | SIIGBF_INCACHEONLY | SIIGBF_BIGGERSIZEOK);
}
QImage ShellThumb::forceGenerate(const QString& path, int px) {
    return fetch(path, px, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK);
}
#else
long ShellThumb::lastHresult() { return 0; }
QImage ShellThumb::cachedOnly(const QString&, int) { return fakeFromEnv(); }
QImage ShellThumb::forceGenerate(const QString&, int) { return {}; }
#endif
