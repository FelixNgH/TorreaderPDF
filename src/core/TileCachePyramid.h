#pragma once

// DE 20/12 (muc 1a): kim tu thap o cache dia — ham thuan, khong dung PDFium/GUI.
//  - o 512 px o 3 muc DPI;
//  - khoa cache = md5(noi dung tep) + trang + muc + chi so o (ten tep, khong trung giua PDF);
//  - ke hoach xoa: cu nhat truoc den khi tong <= tran (2 GB).

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QRect>
#include <QSet>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>
#include <cmath>

namespace tr::core {

inline constexpr int kTilePixels = 512;
inline constexpr qint64 kTileCacheCapBytes = 2LL * 1024 * 1024 * 1024;   // tran 2 GB
inline constexpr int kPyramidDpi[3] = {72, 144, 288};                    // 3 muc DPI

// md5 noi dung tep (chuoi hex). Chuoi rong neu khong doc duoc tep.
// DE 21/12 (muc 1+3): md5 tep ~46 MB ~0,3 s ⇒ KHONG goi tren luong UI. Ket qua duoc ghi nho theo
// (duong dan, co, mtime); luong UI chi doc ban ghi nho (pyramidFileMd5Peek), chua co thi bam nen.
inline QMutex& pyramidMd5MemoMx() { static QMutex m; return m; }
inline QHash<QString, QString>& pyramidMd5Memo() { static QHash<QString, QString> h; return h; }
inline QSet<QString>& pyramidMd5Pending() { static QSet<QString> s; return s; }
inline QString pyramidMd5MemoKey(const QString& path) {
    const QFileInfo fi(path);
    return path + QLatin1Char('|') + QString::number(fi.size()) + QLatin1Char('|')
           + QString::number(fi.lastModified().toMSecsSinceEpoch());
}
inline QString pyramidFileMd5(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        QMutexLocker lk(&pyramidMd5MemoMx());
        pyramidMd5Pending().remove(path);
        return QString();
    }
    QCryptographicHash h(QCryptographicHash::Md5);
    const bool ok = h.addData(&f);
    const QString md5 = ok ? QString::fromLatin1(h.result().toHex()) : QString();
    const QString key = pyramidMd5MemoKey(path);
    QMutexLocker lk(&pyramidMd5MemoMx());
    if (!md5.isEmpty()) pyramidMd5Memo().insert(key, md5);
    pyramidMd5Pending().remove(path);
    return md5;
}
// Chi doc ban ghi nho (khong doc tep). Rong = chua co.
inline QString pyramidFileMd5Peek(const QString& path) {
    const QString key = pyramidMd5MemoKey(path);
    QMutexLocker lk(&pyramidMd5MemoMx());
    return pyramidMd5Memo().value(key);
}
// Tra true neu VUA dat yeu cau bam nen (chua co trong hang cho). Goi QtConcurrent::run(pyramidFileMd5) khi true.
inline bool pyramidMd5Kick(const QString& path) {
    QMutexLocker lk(&pyramidMd5MemoMx());
    if (pyramidMd5Pending().contains(path)) return false;
    pyramidMd5Pending().insert(path);
    return true;
}
// Dang bam nen (chua xong) cho tep nay.
inline bool pyramidMd5Busy(const QString& path) {
    QMutexLocker lk(&pyramidMd5MemoMx());
    return pyramidMd5Pending().contains(path);
}

// Ten tep o: <md5>_p<trang>_d<dpi>_<cot>_<hang>.png
inline QString pyramidTileFileName(const QString& md5, int page, int dpi, int col, int row) {
    return QStringLiteral("%1_p%2_d%3_%4_%5.png").arg(md5).arg(page).arg(dpi).arg(col).arg(row);
}

// So o theo cot/hang cho khung trang co cho pixel (lam tron len).
struct PyramidGrid { int cols = 0; int rows = 0; };
inline PyramidGrid pyramidGrid(QSize pagePixels, int tile = kTilePixels) {
    if (pagePixels.isEmpty() || tile <= 0) return {};
    return { (pagePixels.width() + tile - 1) / tile, (pagePixels.height() + tile - 1) / tile };
}

// Muc DPI gan nhat trong 3 muc cho dpi yeu cau (dung de chon o thay the khi chua co o dung muc).
inline int nearestPyramidDpi(double wantedDpi) {
    int best = kPyramidDpi[0];
    for (int d : kPyramidDpi)
        if (std::fabs(d - wantedDpi) < std::fabs(best - wantedDpi)) best = d;
    return best;
}

struct PyramidCacheEntry {
    QString path;
    qint64 bytes = 0;
    qint64 lastUsedMs = 0;
};

// Duong dan can xoa (cu nhat truoc) de tong con <= capBytes. Khong xoa neu da trong tran.
inline QStringList pyramidTrimPlan(QList<PyramidCacheEntry> entries, qint64 capBytes = kTileCacheCapBytes) {
    qint64 total = 0;
    for (const auto& e : entries) total += e.bytes;
    std::stable_sort(entries.begin(), entries.end(),
                     [](const PyramidCacheEntry& a, const PyramidCacheEntry& b) {
                         return a.lastUsedMs < b.lastUsedMs;
                     });
    QStringList out;
    for (const auto& e : entries) {
        if (total <= capBytes) break;
        out << e.path;
        total -= e.bytes;
    }
    return out;
}

// Trang "nang": so doi tuong vuot nguong (DE 20/12: >200k doi tuong) ⇒ dung kim tu thap o.
inline constexpr qint64 kHeavyPageObjectThreshold = 200000;
inline bool isHeavyPage(qint64 objectCount) { return objectCount > kHeavyPageObjectThreshold; }

// DE 20/12 16h58: khi trang chinh nang va da co anh cu, vong settle KHONG ve lai ca trang trong UI
// (giu s_pdfiumMutex 25–40 s). Tra KeepOldImage; con lai giu duong ve cu (FullPage).
enum class HeavySettleDraw { FullPage, KeepOldImage };
inline HeavySettleDraw heavySettleDraw(bool heavy, bool hasImage) {
    return (heavy && hasImage) ? HeavySettleDraw::KeepOldImage : HeavySettleDraw::FullPage;
}

struct PyramidTileJob {
    int dpi = 0;
    int col = 0;
    int row = 0;
    QString fileName;
};

// Ke hoach dung o cho mot trang: o giao vung nhin (pageRect o he toa do 72 dpi) xep truoc,
// roi phan con lai; muc DPI thap (72) truoc de co net tho som. Bo qua ten da co trong `existing`.
inline QList<PyramidTileJob> pyramidBuildPlan(const QString& md5, int page, QSize pagePts72,
                                              QRect viewportPts72, const QSet<QString>& existing = {}) {
    QList<PyramidTileJob> first, rest;
    for (int dpi : kPyramidDpi) {
        const double s = dpi / 72.0;
        const QSize px(qRound(pagePts72.width() * s), qRound(pagePts72.height() * s));
        const PyramidGrid g = pyramidGrid(px);
        const QRect vpPx(qRound(viewportPts72.x() * s), qRound(viewportPts72.y() * s),
                         qRound(viewportPts72.width() * s), qRound(viewportPts72.height() * s));
        for (int r = 0; r < g.rows; ++r)
            for (int c = 0; c < g.cols; ++c) {
                const QString name = pyramidTileFileName(md5, page, dpi, c, r);
                if (existing.contains(name)) continue;
                const QRect tile(c * kTilePixels, r * kTilePixels, kTilePixels, kTilePixels);
                PyramidTileJob j{dpi, c, r, name};
                (tile.intersects(vpPx) ? first : rest).append(j);
            }
    }
    return first + rest;
}

// Thu muc cache o dia: LOCALAPPDATA/TorReader/tilecache (o C, khong dung o D).
inline QString pyramidCacheRoot() {
    QString base = qEnvironmentVariable("LOCALAPPDATA");
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/AppData/Local");
    return QDir::cleanPath(base + QStringLiteral("/TorReader/tilecache"));
}

// Quet thu muc cache, xoa tep cu nhat (theo thoi gian ghi cuoi) den khi tong <= capBytes.
// Tra so tep da xoa (-1 neu thu muc khong ton tai). Chi xoa tep trong root (khong de quy).
inline int pyramidTrimDir(const QString& root, qint64 capBytes = kTileCacheCapBytes) {
    QDir dir(root);
    if (!dir.exists()) return -1;
    QList<PyramidCacheEntry> entries;
    const auto infos = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo& fi : infos) {
        PyramidCacheEntry e;
        e.path = fi.absoluteFilePath();
        e.bytes = fi.size();
        e.lastUsedMs = fi.lastModified().toMSecsSinceEpoch();
        entries.append(e);
    }
    int removed = 0;
    for (const QString& p : pyramidTrimPlan(entries, capBytes))
        if (QFile::remove(p)) ++removed;
    return removed;
}

// DE 20/12 (muc 3a): tu vung nhin (regionPx o ti le scale, 1.0 = 72 dpi) chon muc DPI
// kim tu thap NHO NHAT >= ti le (net it nhat bang vung can), roi liet ke o giao vung.
// Tra level dpi (0 neu scale <= 0) va danh sach (col,row) o muc do.
struct PyramidCover {
    int dpi = 0;
    QList<QPair<int, int>> tiles;   // (col,row)
};
inline PyramidCover pyramidCoverFor(QSizeF pagePts72, double scale, QRect regionPx) {
    PyramidCover out;
    if (scale <= 0.0 || regionPx.isEmpty()) return out;
    out.dpi = kPyramidDpi[2];
    for (int d : kPyramidDpi)
        if (d / 72.0 + 1e-9 >= scale) { out.dpi = d; break; }
    // regionPx o ti le scale ⇒ doi ve he toa do cua muc out.dpi.
    const double k = (out.dpi / 72.0) / scale;   // ti le quy doi (scale -> muc dpi)
    const QRect r(qFloor(regionPx.x() * k), qFloor(regionPx.y() * k),
                  qCeil(regionPx.width() * k), qCeil(regionPx.height() * k));
    const double s = out.dpi / 72.0;
    const PyramidGrid g = pyramidGrid(QSize(qRound(pagePts72.width() * s), qRound(pagePts72.height() * s)));
    for (int row = 0; row < g.rows; ++row)
        for (int col = 0; col < g.cols; ++col) {
            const QRect t(col * kTilePixels, row * kTilePixels, kTilePixels, kTilePixels);
            if (t.intersects(r)) out.tiles.append({col, row});
        }
    return out;
}

// DE 21/12 (muc 1b): o THIEU trong vung nhin cover (ti le dpi cua cover). Chi xin cac o nay
// (khong ve ca trang). existingNames = ten tep o da co tren dia (pyramidTileFileName).
inline QList<QPair<int, int>> pyramidMissingTiles(const QString& md5, int page,
                                                  const PyramidCover& cover,
                                                  const QSet<QString>& existingNames) {
    QList<QPair<int, int>> missing;
    for (const auto& rc : cover.tiles) {
        const QString name = pyramidTileFileName(md5, page, cover.dpi, rc.first, rc.second);
        if (!existingNames.contains(name)) missing.append(rc);
    }
    return missing;
}

} // namespace tr::core
