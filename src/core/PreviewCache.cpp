#include "PreviewCache.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>

namespace {
constexpr quint32 kMagic   = 0x54525056;   // 'TRPV'
constexpr quint32 kVersion = 1;
constexpr int     kMaxPngBytes = 8 * 1024 * 1024;
QMutex g_mx;   // tuan tu hoa doc-sua-ghi trong mot tien trinh (QSaveFile giu tep luon nguyen ven giua cac tien trinh)

QString fileFor(const PreviewCache::Key& k) {
    // Ten theo DUONG DAN thoi (khong theo size/mtime): tep doi => ghi de DUNG tep nay, khong de ro cac ban cu.
    const QByteArray h = QCryptographicHash::hash(k.canon.toUtf8(), QCryptographicHash::Sha1).toHex();
    return PreviewCache::dir() + QLatin1Char('/') + QString::fromLatin1(h) + QStringLiteral(".trpv");
}

// Doc tep; tra true neu hop le VA khop khoa. valid ma lech khoa => *stale = true (de noi goi xoa).
bool readRaw(const QString& fn, const PreviewCache::Key& k, QHash<int, QByteArray>& out, bool* stale) {
    if (stale) *stale = false;
    QFile f(fn);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QDataStream ds(&f);
    ds.setVersion(QDataStream::Qt_5_15);
    quint32 magic = 0, ver = 0, n = 0;
    QString canon; qint64 size = -1, mtime = -1;
    ds >> magic >> ver >> canon >> size >> mtime >> n;
    if (ds.status() != QDataStream::Ok || magic != kMagic || ver != kVersion || n > (quint32)PreviewCache::kMaxPages) {
        if (stale) *stale = true;   // hong / khac phien ban: coi nhu cu
        return false;
    }
    // Khop TUYET DOI ca ba — lech mot la bo (spec C ca am).
    if (canon != k.canon || size != k.size || mtime != k.mtime) { if (stale) *stale = true; return false; }
    QHash<int, QByteArray> tmp;
    for (quint32 i = 0; i < n; ++i) {
        qint32 page = -1; QByteArray png;
        ds >> page >> png;
        if (ds.status() != QDataStream::Ok || page < 0 || page >= PreviewCache::kMaxPages
            || png.isEmpty() || png.size() > kMaxPngBytes) { if (stale) *stale = true; return false; }
        tmp.insert(page, png);
    }
    out = tmp;
    return true;
}

bool writeRaw(const QString& fn, const PreviewCache::Key& k, const QHash<int, QByteArray>& pages) {
    QSaveFile f(fn);
    if (!f.open(QIODevice::WriteOnly)) return false;
    QDataStream ds(&f);
    ds.setVersion(QDataStream::Qt_5_15);
    ds << kMagic << kVersion << k.canon << qint64(k.size) << qint64(k.mtime) << quint32(pages.size());
    QList<int> keys = pages.keys(); std::sort(keys.begin(), keys.end());
    for (int p : keys) ds << qint32(p) << pages.value(p);
    if (ds.status() != QDataStream::Ok) { f.cancelWriting(); return false; }
    return f.commit();
}
} // namespace

QString PreviewCache::dir() {
    const QByteArray ov = qgetenv("TORREADER_PREVIEW_DIR");
    if (!ov.isEmpty()) return QString::fromLocal8Bit(ov);
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/preview");
}

PreviewCache::Key PreviewCache::keyFor(const QString& path) {
    Key k;
    const QFileInfo fi(path);
    if (!fi.isFile()) return k;
    k.canon = fi.canonicalFilePath();
    k.size  = fi.size();
    k.mtime = fi.lastModified().toMSecsSinceEpoch();
    return k;
}

QHash<int, QImage> PreviewCache::load(const Key& k) {
    QHash<int, QImage> res;
    if (!k.valid()) return res;
    QMutexLocker lk(&g_mx);
    const QString fn = fileFor(k);
    if (!QFileInfo::exists(fn)) return res;
    // Het han: don ngay khi gap
    if (QFileInfo(fn).lastModified().daysTo(QDateTime::currentDateTime()) > kMaxAgeDays) { QFile::remove(fn); return res; }
    QHash<int, QByteArray> raw; bool stale = false;
    if (!readRaw(fn, k, raw, &stale)) { if (stale) QFile::remove(fn); return res; }
    for (auto it = raw.constBegin(); it != raw.constEnd(); ++it) {
        QImage img; img.loadFromData(it.value(), "PNG");
        if (img.isNull()) { QFile::remove(fn); res.clear(); return res; }   // PNG hong => bo ca tep
        res.insert(it.key(), img.convertToFormat(QImage::Format_RGB32));
    }
    QFile touch(fn);
    if (touch.open(QIODevice::ReadWrite)) { touch.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime); touch.close(); }
    return res;
}

bool PreviewCache::store(const Key& k, int page, const QImage& img) {
    if (!k.valid() || page < 0 || page >= kMaxPages || img.isNull()) return false;
    const QImage small = (img.width() > kWidthPx ? img.scaledToWidth(kWidthPx, Qt::SmoothTransformation) : img)
                             .convertToFormat(QImage::Format_RGB32);
    QByteArray png; { QBuffer b(&png); b.open(QIODevice::WriteOnly); if (!small.save(&b, "PNG")) return false; }
    QMutexLocker lk(&g_mx);
    if (!QDir().mkpath(dir())) return false;
    const QString fn = fileFor(k);
    QHash<int, QByteArray> pages; bool stale = false;
    if (!readRaw(fn, k, pages, &stale)) pages.clear();   // khac khoa / hong => viet lai tu dau
    pages.insert(page, png);
    const bool ok = writeRaw(fn, k, pages);
    if (ok) prune();   // luu xong moi dem dung luong (re: tep dang ghi)
    return ok;
}

void PreviewCache::prune(qint64 maxBytes, int maxAgeDays) {
    QDir d(dir());
    if (!d.exists()) return;
    QFileInfoList fl = d.entryInfoList({QStringLiteral("*.trpv")}, QDir::Files, QDir::Time);   // moi nhat truoc
    const QDateTime now = QDateTime::currentDateTime();
    qint64 total = 0;
    QFileInfoList keep;
    for (const QFileInfo& fi : fl) {
        if (fi.lastModified().daysTo(now) > maxAgeDays) { QFile::remove(fi.absoluteFilePath()); continue; }
        total += fi.size(); keep << fi;
    }
    for (int i = keep.size() - 1; i > 0 && total > maxBytes; --i) {   // cu nhat truoc; giu lai tep moi nhat
        total -= keep[i].size();
        QFile::remove(keep[i].absoluteFilePath());
    }
}

void PreviewCache::clearAll() {
    QMutexLocker lk(&g_mx);
    QDir d(dir());
    for (const QFileInfo& fi : d.entryInfoList({QStringLiteral("*.trpv")}, QDir::Files)) QFile::remove(fi.absoluteFilePath());
}

// ── Tu kiem tra ─────────────────────────────────────────────────────────────
int PreviewCache::selfTest(const QString& work) {
    int fails = 0;
    auto chk = [&](bool ok, const char* what) { qInfo().noquote() << (ok ? "  ok  " : "  FAIL") << what; if (!ok) ++fails; };
    QDir(work).removeRecursively(); QDir().mkpath(work);
    qputenv("TORREADER_PREVIEW_DIR", (work + "/cache").toLocal8Bit());
    const QString pdf = work + "/a.pdf";
    auto writePdf = [&](const QByteArray& b) { QFile f(pdf); f.open(QIODevice::WriteOnly); f.write(b); };
    auto img = [](int w, int h, QRgb c) { QImage i(w, h, QImage::Format_ARGB32); i.fill(c); for (int y = 0; y < h; y += 7) for (int x = 0; x < w; ++x) i.setPixel(x, y, 0xff112233); return i; };
    writePdf(QByteArray(1000, 'a'));
    Key k = keyFor(pdf);
    chk(k.valid() && k.size == 1000, "keyFor doc size");
    chk(load(k).isEmpty(), "chua co => rong");
    chk(store(k, 0, img(1000, 1400, 0xffeeeeee)) && store(k, 1, img(1000, 1400, 0xffdddddd)) && store(k, 2, img(700, 500, 0xffcccccc)), "store 3 trang");
    chk(!store(k, 3, img(10, 10, 0xff000000)), "trang 3 bi tu choi");
    QHash<int, QImage> g = load(k);
    chk(g.size() == 3 && g[0].width() == kWidthPx && g[0].height() == 560 && g[2].width() == kWidthPx, "load 3 trang rong 400");
    chk(g.value(0).pixel(5, 5) == 0xffeeeeee || (g.value(0).pixel(5, 5) & 0xffffff) != 0, "noi dung anh con");
    // am: mtime doi (size giu)
    { QFile f(pdf); f.open(QIODevice::ReadWrite); f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime); }
    Key k2 = keyFor(pdf);
    chk(k2.size == k.size && k2.mtime != k.mtime, "mtime doi, size giu");
    chk(load(k2).isEmpty(), "AM mtime lech => bo anh cu");
    chk(load(k).isEmpty(), "tep cu da bi xoa sau khi phat hien lech");
    // am: size doi, mtime giu
    store(k2, 0, img(500, 700, 0xff777777));
    chk(load(k2).size() == 1, "luu lai theo khoa moi");
    writePdf(QByteArray(1001, 'b'));
    { QFile f(pdf); f.open(QIODevice::ReadWrite); f.setFileTime(QDateTime::fromMSecsSinceEpoch(k2.mtime), QFileDevice::FileModificationTime); }
    Key k3 = keyFor(pdf);
    chk(k3.mtime == k2.mtime && k3.size != k2.size, "size doi, mtime giu");
    chk(load(k3).isEmpty(), "AM size lech => bo anh cu");
    // am: duong dan khac (cung noi dung)
    const QString pdf2 = work + "/b.pdf";
    QFile::copy(pdf, pdf2);
    Key kb = keyFor(pdf2);
    store(k3, 0, img(500, 700, 0xff555555));
    chk(load(kb).isEmpty() && load(k3).size() == 1, "duong dan khac khong dung chung anh");
    // am: tep cache hong
    { const QString fn = fileFor(k3); QFile f(fn); f.open(QIODevice::ReadWrite); f.seek(f.size() / 2); f.write(QByteArray(64, '\xff')); }
    QHash<int, QImage> bad = load(k3);
    chk(bad.isEmpty(), "AM cache hong (ghi de giua tep) => rong, khong crash");
    store(k3, 0, img(500, 700, 0xff555555));
    { const QString fn = fileFor(k3); QFile f(fn); f.open(QIODevice::ReadWrite); f.resize(f.size() / 2); }
    chk(load(k3).isEmpty(), "AM cache cat cut => rong");
    { const QString fn = fileFor(k3); QFile f(fn); f.open(QIODevice::WriteOnly); f.write("rac"); }
    chk(load(k3).isEmpty(), "AM cache rac => rong");
    // am: thu muc khong ghi duoc (ten thu muc la mot TEP)
    { QFile f(work + "/chan"); f.open(QIODevice::WriteOnly); f.write("x"); }
    qputenv("TORREADER_PREVIEW_DIR", (work + "/chan/sub").toLocal8Bit());
    chk(!store(k3, 0, img(100, 100, 0xff000000)), "AM thu muc khong ghi duoc => store false, khong crash");
    chk(load(k3).isEmpty(), "AM thu muc khong ghi duoc => load rong");
    qputenv("TORREADER_PREVIEW_DIR", (work + "/cache").toLocal8Bit());
    // tran + het han
    clearAll();
    for (int i = 0; i < 6; ++i) {
        Key kk; kk.canon = QStringLiteral("/gia/%1.pdf").arg(i); kk.size = 10 + i; kk.mtime = 1000 + i;
        store(kk, 0, img(1000, 1400, 0xff000000 | (i * 0x101010)));
        QFile f(fileFor(kk)); f.open(QIODevice::ReadWrite);
        f.setFileTime(QDateTime::currentDateTime().addSecs(-3600 * (6 - i)), QFileDevice::FileModificationTime);   // i=5 moi nhat
    }
    qint64 sz0 = 0; for (const QFileInfo& fi : QDir(dir()).entryInfoList({"*.trpv"}, QDir::Files)) sz0 += fi.size();
    prune(sz0 / 2);
    qint64 sz1 = 0; int n1 = 0; for (const QFileInfo& fi : QDir(dir()).entryInfoList({"*.trpv"}, QDir::Files)) { sz1 += fi.size(); ++n1; }
    chk(sz1 <= sz0 / 2 && n1 >= 1 && n1 < 6, "tran dung luong: cat bot");
    Key newest; newest.canon = QStringLiteral("/gia/5.pdf"); newest.size = 15; newest.mtime = 1005;
    chk(!load(newest).isEmpty(), "tep moi nhat con lai");
    { Key old; old.canon = QStringLiteral("/gia/5.pdf"); QFile f(fileFor(old)); f.open(QIODevice::ReadWrite);
      f.setFileTime(QDateTime::currentDateTime().addDays(-31), QFileDevice::FileModificationTime); }
    chk(load(newest).isEmpty(), "het han 31 ngay => bo");
    // mat khau/ma hoa: noi goi khong goi store (xem MainWindow); o day chi bao dam key khong hop le bi tu choi
    Key none = keyFor(work + "/khong_co.pdf");
    chk(!none.valid() && !store(none, 0, img(10, 10, 0xff000000)), "tep khong ton tai => khong luu");
    qInfo().noquote() << (fails ? "PREVIEW-SELFTEST FAIL" : "PREVIEW-SELFTEST PASS") << "fails=" << fails;
    return fails ? 1 : 0;
}
