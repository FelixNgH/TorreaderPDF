#include "TileView.h"
#include "../core/TileBusy.h"
#include "../core/PdfiumLock.h"
#include "../core/ThinDownscale.h"
#include "../core/ThumbWorkerPool.h"
#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <algorithm>
#include <cmath>
#include <limits>

namespace tr::ui {

namespace {
// CEO 26/12 14h38: mot nguon, mot phep thu nho. Ô ảnh (ô 100 % đã có) thu về 30–70 % bằng pixel TỐI
// (tr::core::thinStrokeDownscale), không Smooth (làm loãng nét mảnh thành xám). Ngoài khoảng hoặc không đặc ⇒ Smooth.
QImage thinAwareTo(const QImage& in, const QSize& to) {
    return tr::core::thinAwareScale(in, to);   // DE 26/12 15h09: nguon chung (core/ThinDownscale.h)
}

// So tien trinh phu lay tu cung nguon voi ThumbWorkerPool (TR_POOL_PROCS, mac dinh 10).
const int kPoolSlots = tr::core::ThumbWorkerPool::procsFromEnv();
// DE 26/12 20h35 (muc 2): o KHONG dang thay chi duoc dung toi da kPoolNonVisMax slot; o dang thay luon con >= 4 slot.
// Mac dinh 6 tien trinh ⇒ toi da 2 o ngoai tam nhin trong pool. It tien trinh (<=4) ⇒ toi da 1 (van de lai it nhat 1).
const int kPoolVisFree = 4;
const int kPoolNonVisMax = qMax(1, kPoolSlots - kPoolVisFree);
// DE 26/12 02h18 (muc 1) / 02h30 (muc 2): o DANG THAY giao pool ma qua 400 ms chua ve ⇒ luong ve tu ve luon.
// DE 26/12 02h30 (muc 1): pool ve song song 6 o xong 240–350 ms; moc 400 ms moi, khong phai 120 ms.
constexpr qint64 kPoolVisMs = 400;
// DE 26/12 20h35 (hoi quy u1 200 ms): o khong nang (100 %) tu ve sau 120 ms nhu 37e2071c4.
constexpr qint64 kPoolVisFastMs = 120;
// DE 26/12 11h50 (quy tac 1): ket qua tu ve that bai/BAN giu token, cho lai kPoolRetryMs.
constexpr qint64 kPoolRetryMs = 1000;
// DE 26/12 00h58 (muc 2): moc thoi gian zoom. TR_TILE_DIAG=1 ⇒ [tvzoom] <ms> setView (thieu N o), [tvzoom] DU <ms> (visibleReady).
QElapsedTimer s_zoomClock;
bool tvzoomOn() { static const bool on = qEnvironmentVariableIsSet("TR_TILE_DIAG"); return on; }
// Moc tuyet doi (epoch ms mod 1e6) de doi chieu voi anh do; khong phu thuoc setView.
qint64 tvAbs() { return QDateTime::currentMSecsSinceEpoch() % 1000000; }

// DE 29/12 (VIEC 2): moc chuot/phim cuoi cung (ms epoch). Luong UI ghi, bat ky luong nao doc.
std::atomic<qint64> s_lastUserInputMs{0};
}

void TileView::noteUserInput() { s_lastUserInputMs.store(QDateTime::currentMSecsSinceEpoch(), std::memory_order_relaxed); }
qint64 TileView::msSinceUserInput() {
    const qint64 last = s_lastUserInputMs.load(std::memory_order_relaxed);
    if (last <= 0) return (std::numeric_limits<qint64>::max)() / 2;   // chua tung thao tac: coi nhu da im
    return QDateTime::currentMSecsSinceEpoch() - last;
}

TileView::TileView(RenderFn render, QObject* parent) : QObject(parent), m_render(std::move(render)) {
    // DE 26/12 01h52 (muc 3): tran dem theo RAM may (~RAM/32, kep 250 MB..1 GB): 8 GB ⇒ 250 MB, 31 GB ⇒ 1 GB.
    {
#ifdef _WIN32
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        const qint64 ramBytes = GlobalMemoryStatusEx(&ms) ? qint64(ms.ullTotalPhys) : 0;
#else
        const qint64 ramBytes = qint64(sysconf(_SC_PHYS_PAGES)) * qint64(sysconf(_SC_PAGE_SIZE));
#endif
        if (ramBytes > 0) m_budget = qBound<qint64>(250LL * 1024 * 1024, ramBytes / 32, 1024LL * 1024 * 1024);
    }

    // DE 26/12 00h28 (muc B): het 300 ms khong thao tac ⇒ prewarm(). Moi thao tac (setView/setRevision) khoi dong lai.
    m_idle = new QTimer(this);
    m_idle->setSingleShot(true);
    m_idle->setInterval(300);
    connect(m_idle, &QTimer::timeout, this, &TileView::prewarm);
    m_thread = std::thread([this] { run(); });
}

// DE 26/12 03h58: thu tu hang ve san, tu tren xuong (CEO do: 400 % roi nhay 100 % cho 4 s vi muc 100 % nam cuoi hang).
//  1. muc ke (x1,25 va /1,25): chi o trong khung nhin + vanh 1/2 man hinh;
//  2. trang dang thay, ca trang: vua trang, 50 %, 100 %;
//  3. trang dang thay, ca trang: 200 % (net hon, bo qua neu qua 256 o);
//  4. trang truoc/sau o muc hien tai;
//  5. phan con lai: muc ke ca trang; m_keep con lai (vua be ngang...).
void TileView::prewarm() {
    if (m_visible.isEmpty() || m_scaleK <= 0) return;
    if (missingVisible() > 0) { m_prewarmWanted = true; return; }   // DE 02h10: onTile se goi lai khi o dang thay xong
    m_prewarmWanted = false;
    QVector<TileKey> add;
    QSet<TileKey> seen;
    const auto push = [&](const QVector<TileKey>& ts) {
        for (const TileKey& k : ts) if (!seen.contains(k)) { seen.insert(k); add.append(k); }
    };
    // Ca trang (khong can cat) cua trang p o ti le sK; bo qua neu qua limit o.
    const auto whole = [&](int p, int sK, int limit) {
        QVector<TileKey> out;
        if (p < 0 || p >= m_sizes.size() || sK < 2500 || sK > 40000) return out;
        const QSize full = pagePx(p, sK);
        if (full.isEmpty()) return out;
        out = tilesOf(Area{p, QRect(QPoint(0, 0), full)}, sK, revision(p));
        if (out.size() > limit) out.clear();
        return out;
    };
    QVector<int> visPages;
    for (const Area& a : m_visible) if (!visPages.contains(a.page)) visPages.append(a.page);
    // Muc "vua trang" cua trang p theo khung nhin hien co (0 neu chua biet khung).
    const auto fitK = [&](int p) {
        if (m_vpPx.isEmpty() || p < 0 || p >= m_sizes.size() || m_sizes[p].isEmpty()) return 0;
        return qRound(qMin(m_vpPx.width() / m_sizes[p].width(), m_vpPx.height() / m_sizes[p].height()) * 10000.0);
    };

    // 1. Muc ke (nac nut +/- cua app x1,25 / /1,25): o trong khung nhin + vanh nua man hinh (doc, theo ti le moi).
    // Vanh 1/2 man hinh (ngoai khung nhin) xep SAU buoc 3: DE bai kiem "100 % dung truoc o ngoai khung cua 320 %".
    QVector<TileKey> ring;
    for (const int s : {qRound(m_scaleK * 1.25), qRound(m_scaleK / 1.25)}) {
        if (s < 2500 || s > 40000) continue;
        const double f = double(s) / m_scaleK;
        for (const Area& a : m_visible) {
            const int half = (m_vpPx.isEmpty() ? a.px.height() : m_vpPx.height()) / 2;
            const QRect in = QRectF(a.px.x() * f, a.px.y() * f, a.px.width() * f, a.px.height() * f).toAlignedRect();
            push(tilesOf(Area{a.page, in}, s, revision(a.page)));
            QRect r = in;
            r.adjust(0, -half, 0, half);
            for (const TileKey& k : tilesOf(Area{a.page, r}, s, revision(a.page))) ring.append(k);
        }
    }
    // 2. (DE 04h05 VIEC B) Trang dang thay, ca trang: 100 % truoc, roi 200 %.
    for (const int p : visPages) push(whole(p, 10000, 256));
    // 3. Trang dang thay, ca trang: 200 %.
    for (const int p : visPages) push(whole(p, 20000, 256));
    // 3b. (DE VIEC B) Vua trang, roi 50 % (ca trang) - truoc vanh ngoai khung va trang ke.
    for (const int p : visPages) {
        const int fk = fitK(p);
        if (fk) push(whole(p, fk, 256));
        push(whole(p, 5000, 256));
    }
    // 4. Vanh muc ke (ngoai khung nhin), trang truoc/sau o muc hien tai.
    push(ring);
    // DE 29/12 (VIEC 2): trang khac trang dang xem chi xep hang khi da im kOtherPageIdleMs ms (chuot/phim).
    const qint64 idleMs = msSinceUserInput();
    const bool otherOk = idleMs >= kOtherPageIdleMs;
    if (otherOk) {
        for (const Area& a : m_ahead) push(tilesOf(a, m_scaleK, revision(a.page)));
    }
    // 5. Con lai: muc ke ca trang (nac nut +/-), roi m_keep (vua be ngang...).
    for (const int s : {qRound(m_scaleK * 1.25), qRound(m_scaleK / 1.25)})
        for (const int p : visPages) push(whole(p, s, 256));
    if (otherOk) {
        QMutexLocker l(&m_mutex);
        for (const TileKey& k : m_keep) if (!seen.contains(k)) { seen.insert(k); add.append(k); }
    } else {
        // Con cho: dem lai dung so ms con thieu (prewarm se chay lai va xep hang trang khac).
        m_idle->start(int(kOtherPageIdleMs - idleMs));
    }
    QMutexLocker l(&m_mutex);
    for (const TileKey& k : add)
        if (!m_cache.contains(k) && !m_queue.contains(k) && !(k == m_flight) && m_poolWait.key(k, 0) == 0) m_queue.append(k);
    if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) {
        int rev1Add = 0;
        for (const TileKey& k : add) if (k.rev > 0) ++rev1Add;
        qDebug().noquote() << "[tvrebuild-diag] visPages" << visPages << "visible" << m_visible.size()
                           << "scaleK" << m_scaleK << "add" << add.size() << "revAdd" << rev1Add
                           << "queue" << m_queue.size() << "otherOk" << otherOk << "idleMs" << idleMs;
    }
    m_wake.wakeAll();
}

TileView::~TileView() {
    {
        QMutexLocker l(&m_mutex);
        m_stop = true;
        m_cancel = true;
        m_wake.wakeAll();
    }
    m_thread.join();
}

void TileView::setPages(const QVector<QSizeF>& sizesPt) {
    if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[tvsetpages-diag] this" << (void*)this << "pages" << sizesPt.size() << "ms" << QDateTime::currentMSecsSinceEpoch();
    m_visible.clear(); m_ahead.clear();
    { QMutexLocker l(&m_mutex); m_heavyNbr.clear(); }
    m_rev.clear(); m_shown.clear(); m_lastRev.clear(); m_tree.clear();
    m_thumbSent.clear(); m_thumbAsk.clear(); m_thumbPages.clear();
    {
        QMutexLocker l(&m_mutex);
        m_sizes = sizesPt;               // ghi trong khoa: luong ve doc m_sizes duoi khoa
        m_cache.clear(); m_bytes = 0; m_keep.clear();
        ++m_epoch;                       // o dang bay cua tai lieu cu khong duoc vao dem
        m_flight = {};
        m_cancel = true;
        m_poolWait.clear(); m_poolOrphan.clear(); m_poolNo.clear(); m_poolT0.clear();   // ket qua pool cua tai lieu cu se bi bo (token khong con)
    }
    rebuild();
}

void TileView::setPoolOn(bool on) {
    QMutexLocker l(&m_mutex);
    m_poolOn = on;
}

// Luong UI: pool tra ve anh o. Dung rev thi cat vao dem nhu luong ve; khac rev (da sua) thi bo.
void TileView::onPoolTile(quint64 token, QImage img) {
    TileKey k;
    bool base = false;
    {
        QMutexLocker l(&m_mutex);
        const auto it = m_poolWait.constFind(token);
        if (it != m_poolWait.cend()) {
            k = it.value();
            if (tvzoomOn()) qDebug().noquote() << "[tvpool] got" << token << "page" << k.page << "col" << k.col << "row" << k.row << "scaleK" << k.scaleK << "vis" << m_visKeys.contains(k) << "abs" << tvAbs();
            m_poolWait.erase(it);
            m_poolT0.remove(token);
        } else {
            // A3: o da bo khoi tam nhin nhung da ve xong: van cat dem neu rev con dung.
            const auto o = m_poolOrphan.constFind(token);
            if (o == m_poolOrphan.cend()) return;   // tai lieu cu hoac da bo han
            k = o.value();
            m_poolOrphan.erase(o);
        }
        if (img.isNull()) return;
        // CEO 30/12 04h55: sua ngay sau khi mo ⇒ anh ban goc (rev 0) ve muon. Khong vut: cat dung nhan rev 0 lam NEN,
        // o ban moi chi va vung vua sua. Truoc day vut di ⇒ o trang trang 10-28 s cho luong ve co khoa.
        base = m_rev.value(k.page, 0) != k.rev;
        if (base && k.rev != 0) return;
        // Pool ve o nguyen t x t ke ca o mep trang: phan thua la giay trang, phai cat theo trang
        // (tileRect da cat), neu khong se thanh vung trang ben phai / ben duoi trang.
        const QSize inPage = img.size().boundedTo(tileRect(k).size());
        if (inPage.isEmpty()) return;
        if (img.size() != inPage) img = img.copy(QRect(QPoint(0, 0), inPage));
        if (img.format() != QImage::Format_RGB32) img = img.convertToFormat(QImage::Format_RGB32);
        const auto old = m_cache.constFind(k);
        if (old != m_cache.cend()) m_bytes -= old->img.sizeInBytes();
        m_cache.insert(k, Entry{img, ++m_tick});
        m_bytes += img.sizeInBytes();
        ++m_rendered;
        // DE 26/12 02h30 (muc 1): pool ve xong truoc luong ve (o dang ve la ô nay) ⇒ bo luot ve do.
        if (k == m_flight) { m_cancel = true; qDebug().noquote() << "[zoomms] TileView cancel (pool xong) ms=" << QDateTime::currentMSecsSinceEpoch() << "page" << k.page; }
        evictLocked();
    }
    if (base) {
        qDebug().noquote() << "[tvbase] nen rev 0 page" << k.page << "col" << k.col << "row" << k.row << "rev" << revision(k.page);
        if (m_shown.value(k.page, quint32(-1)) == 0) emit updated(k.page, tileRect(k));   // hien ngay ban goc trong luc cho va
        rebuild();
        return;
    }
    onTile(k);
}

// Khoa m_mutex dang giu. O rev > 0 khong co anh cu nao trong cache va moi lan sua deu biet vung doi
// ⇒ tra ve true, base = khoa ban goc (rev 0) de xin tien trinh phu.
bool TileView::needBaseLocked(const TileKey& k, TileKey& base) const {
    if (k.rev == 0 || k.col < 0 || m_cache.contains(k)) return false;
    const auto tr = m_tree.constFind(k.page);
    if (tr == m_tree.cend()) return false;
    base = k;
    for (int guard = 0; guard < 256 && base.rev != 0; ++guard) {
        const auto node = tr->constFind(base.rev);
        if (node == tr->cend() || node->dirty.isEmpty()) return false;
        base.rev = node->parent;
        if (m_cache.contains(base)) return false;   // da co nen: run() tu va
    }
    return base.rev == 0 && !m_poolNo.contains(base);
}

// Luong UI: pool loi (tien trinh chet, khong mo duoc) => o do quay ve luong ve TileView.
void TileView::onPoolTileFailed(quint64 token) {
    {
        QMutexLocker l(&m_mutex);
        const auto it = m_poolWait.constFind(token);
        if (it == m_poolWait.cend()) { m_poolOrphan.remove(token); return; }   // o da bo: khong can dua lai
        m_poolNo.insert(it.value());
        m_poolWait.erase(it);
        m_poolT0.remove(token);
    }
    rebuild();   // dua lai vao hang, luong ve se ve no
}

// A3 (luong UI): pool da bo o con trong hang doi, khong con ket qua den nua.
void TileView::onPoolTileDropped(quint64 token) {
    QMutexLocker l(&m_mutex);
    m_poolOrphan.remove(token);
    // DE 26/12 11h50 (quy tac 3): token dang cho bi pool bo ⇒ tra o ve hang doi (khong de mo coi).
    const auto it = m_poolWait.constFind(token);
    if (it == m_poolWait.cend()) return;
    const TileKey k = it.value();
    m_poolWait.remove(token);
    m_poolT0.remove(token);
    // DE 26/12 20h05 (muc A): pool da bo o nay ⇒ khong giao lai pool (se bo tiep); luong ve tu ve (nhu onPoolTileFailed).
    m_poolNo.insert(k);
    if (!m_cache.contains(k)) {
        if (m_visKeys.contains(k)) m_queue.prepend(k); else m_queue.append(k);
        m_wake.wakeOne();
    }
}

// DE 25/12 22h32: anh thu nho cot trai di cung hang doi. Khoa thu nho: page, scaleK = -widthPx, col = row = -1.
void TileView::setThumbs(const QVector<int>& pages, int widthPx) {
    m_thumbPages = pages;
    m_thumbW = qMax(0, widthPx);
    rebuild();
}

bool TileView::pageFromTiles(int page, int w, int h, QImage& out) const {
    if (page < 0 || page >= m_sizes.size() || w <= 0 || h <= 0) return false;
    if (revision(page) != 0) return false;
    const QSize full = pagePx(page, m_scaleK);
    if (full.isEmpty()) return false;
    const QVector<TileKey> tiles = tilesOf(Area{page, QRect(QPoint(0, 0), full)}, m_scaleK, 0);
    QImage canvas(full, QImage::Format_RGB32);
    canvas.fill(Qt::white);
    {
        QMutexLocker l(&m_mutex);
        for (const TileKey& k : tiles) {
            const auto it = m_cache.constFind(k);
            if (it == m_cache.cend() || it->img.isNull()) return false;   // thieu o: de tien trinh phu lo
        }
        QPainter q(&canvas);
        for (const TileKey& k : tiles) {
            const auto it = m_cache.constFind(k);
            q.drawImage(tileRect(k).topLeft(), it->img);
        }
    }
    out = thinAwareTo(canvas, QSize(w, h));
    return true;
}

bool TileView::regionFromTiles(int page, int scaleK, QRect px, QImage& out) const {
    if (page < 0 || page >= m_sizes.size() || px.isEmpty() || scaleK != m_scaleK) return false;
    const QSize full = pagePx(page, scaleK);
    const QRect r = px & QRect(QPoint(0, 0), full);
    if (r.isEmpty() || r != px) return false;
    const QVector<TileKey> tiles = tilesOf(Area{page, r}, scaleK, revision(page));
    if (tiles.isEmpty()) return false;
    QImage canvas(r.size(), QImage::Format_RGB32);
    canvas.fill(Qt::white);
    {
        QMutexLocker l(&m_mutex);
        for (const TileKey& k : tiles) {
            const auto it = m_cache.constFind(k);
            if (it == m_cache.cend() || it->img.isNull()) return false;   // thieu o: khong dung duoc
        }
        QPainter q(&canvas);
        for (const TileKey& k : tiles) {
            const auto it = m_cache.constFind(k);
            q.drawImage(tileRect(k).topLeft() - r.topLeft(), it->img);
        }
    }
    out = canvas;
    return true;
}

bool TileView::pageRegionFromTiles(int page, QImage& out) const {
    if (page < 0 || page >= m_sizes.size()) return false;
    const QSize full = pagePx(page, m_scaleK);
    if (full.isEmpty()) return false;
    const QVector<TileKey> tiles = tilesOf(Area{page, QRect(QPoint(0, 0), full)}, m_scaleK, revision(page));
    QImage canvas(full, QImage::Format_RGB32);
    canvas.fill(Qt::white);
    int drawn = 0;
    {
        QMutexLocker l(&m_mutex);
        QPainter q(&canvas);
        for (const TileKey& k : tiles) {
            const auto it = m_cache.constFind(k);
            if (it == m_cache.cend() || it->img.isNull()) continue;
            q.drawImage(tileRect(k).topLeft(), it->img);
            ++drawn;
        }
    }
    // DE 29/12 chan doan: so o trong trang / da cache / rev hien tai / scaleK.
    if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) {
        // DE 29/12 chan doan (tw0 o tile (3,2) 100 %): liet ke o THIEU trong cache khi ghep trang.
        QStringList miss;
        {
            QMutexLocker l(&m_mutex);
            for (const TileKey& k : tiles)
                if (m_cache.constFind(k) == m_cache.cend()) miss << QStringLiteral("(%1,%2)").arg(k.col).arg(k.row);
        }
        qDebug().noquote() << "[pagetiles-diag] page" << page << "tiles" << tiles.size()
                           << "drawn" << drawn << "rev" << revision(page) << "scaleK" << m_scaleK
                           << "thieu" << miss.join(' ') << "abs" << tvAbs();
    }
    if (drawn == 0) return false;
    out = canvas;
    return true;
}

bool TileView::paintPageImage(int page, QImage& out) const {
    if (page < 0 || page >= m_sizes.size()) return false;
    const QSize full = pagePx(page, m_scaleK);
    if (full.isEmpty()) return false;
    {
        QMutexLocker l(&m_mutex);
        bool visible = false;
        for (const Area& a : m_visible) if (a.page == page) { visible = true; break; }
        if (!visible) return false;
    }
    // Cung duong ve voi man hinh: paint() voi dpr 1 (toa do = pixel thiet bi), ve vung nhin cua trang.
    QImage canvas(full, QImage::Format_RGB32);
    canvas.fill(Qt::white);
    {
        QPainter q(&canvas);
        paint(q, page, QPointF(0, 0), 1.0);
    }
    out = canvas;
    return true;
}

void TileView::setThumbExternalMany(const QVector<int>& pages, bool on) {
    bool changed = false;
    for (int page : pages) {
        if (on) { if (!m_thumbExt.contains(page)) { m_thumbExt.insert(page); changed = true; } }
        else changed = m_thumbExt.remove(page) || changed;
    }
    if (changed) rebuild();
}

void TileView::adoptThumb(int page, quint32 rev, const QImage& img) {
    if (m_thumbW <= 0 || img.isNull() || page < 0 || page >= m_sizes.size()) return;
    if (revision(page) != rev) return;   // da sua giua chung: bo, khong luu nhan cu
    const TileKey k{page, -m_thumbW, int(rev), -1, -1};
    QImage im = img;
    if (im.format() != QImage::Format_RGB32) im = im.convertToFormat(QImage::Format_RGB32);
    QMutexLocker l(&m_mutex);
    const auto old = m_cache.constFind(k);
    if (old != m_cache.cend()) m_bytes -= old->img.sizeInBytes();
    m_cache.insert(k, Entry{im, ++m_tick});
    m_bytes += im.sizeInBytes();
}

void TileView::setThumbExternal(int page, bool on) {
    bool changed = false;
    if (on) { if (!m_thumbExt.contains(page)) { m_thumbExt.insert(page); changed = true; } }
    else changed = m_thumbExt.remove(page);
    if (changed) rebuild();
}

int TileView::missingThumbs() const {
    int n = 0;
    QMutexLocker l(&m_mutex);
    for (int p : m_thumbPages) {
        if (m_thumbW <= 0 || p < 0 || p >= m_sizes.size()) continue;
        n += !m_cache.contains(TileKey{p, -m_thumbW, revision(p), -1, -1});
    }
    return n;
}


void TileView::setBudget(qint64 bytes) {
    QMutexLocker l(&m_mutex);
    m_budget = bytes;
    evictLocked();
}

void TileView::setView(double scale, const QVector<Area>& visible, const QVector<Area>& ahead, int dir) {
    // DE 26/12 01h12 (muc 5): [tvzoom] <ms> setView scaleK=… thieu N o — <ms> la thoi gian that cua setView (rebuild).
    if (tvzoomOn()) s_zoomClock.restart();
    const int oldK = m_scaleK;
    m_scaleK = qRound(scale * 10000);
    m_visible = visible;
    m_ahead = ahead;
    m_dir = dir;
    // DE 26/12 20h35 (muc 1): doi muc zoom ⇒ HUY NGAY moi token pool cua muc cu (khong thuoc o dang thay cua muc moi),
    // chuyen sang orphan truoc khi giao o moi. Ket qua ve muon van vao cache (onPoolTile), pool duoc bao huy.
    QVector<quint64> cancelled;
    {
        QMutexLocker l(&m_mutex);
        if (oldK != m_scaleK) {
            for (auto it = m_poolWait.begin(); it != m_poolWait.end();) {
                if (it.value().scaleK == m_scaleK) { ++it; continue; }
                cancelled.append(it.key());
                m_poolOrphan.insert(it.key(), it.value());
                m_poolT0.remove(it.key());
                it = m_poolWait.erase(it);
            }
        }
        setKeepLocked();
    }
    if (!cancelled.isEmpty()) qDebug().noquote() << "[tvzoom] huy" << cancelled.size() << "token pool muc cu, scaleK" << oldK << "->" << m_scaleK;
    for (quint64 t : cancelled) emit poolTileCancel(t);
    m_readyTold = false;
    m_idle->start();   // muc B: thao tac ⇒ dem lai 300 ms
    rebuild();
    if (tvzoomOn()) {
        qDebug().noquote() << "[tvzoom]" << s_zoomClock.elapsed() << "abs" << tvAbs() << "setView scaleK=" << m_scaleK << "thieu" << missingVisible() << "o";
        // DE 26/12 17h40 (muc 1): vung nhin tung trang + cac o thieu theo cot, de thay o ben phai co duoc xin hay khong.
        for (const Area& a : m_visible) {
            const QVector<TileKey> ts = tilesOf(a, m_scaleK, revision(a.page));
            QString cols;
            for (const TileKey& k : ts) if (!m_cache.contains(k)) cols += QStringLiteral("(%1,%2)").arg(k.col).arg(k.row);
            qDebug().noquote() << "[tvarea] page" << a.page << "px" << a.px.x() << a.px.y() << a.px.width() << a.px.height()
                               << "o" << ts.size() << "thieu" << cols;
        }
    }
}

quint32 TileView::bumpRevision(int page, const QRectF& dirtyPt) {
    const quint32 now = revision(page), next = m_lastRev.value(page, 0) + 1;
    m_lastRev[page] = next;
    m_tree[page].insert(next, RevInfo{now, dirtyPt});
    setRevision(page, next);
    return next;
}

void TileView::setRevision(int page, quint32 rev) {
    if (qEnvironmentVariableIsSet("TR_TILE_DIAG")) qDebug().noquote() << "[tvsetrev-diag] this" << (void*)this << "page" << page << "rev" << rev;
    {
        QMutexLocker l(&m_mutex);   // run() doc m_rev duoi khoa: ghi cung khoa
        if (!m_shown.contains(page)) m_shown[page] = revision(page);
        m_rev[page] = rev;
        // DE 29/12 05h52 (muc 3): m_shown/m_tree vua doi ⇒ tinh lai danh sach giu ngay (truoc day chi tinh khi doi khung).
        setKeepLocked();
        // DE 22h12 (2): lenh sua moi bat cancel cho o dang ve cua trang nay; ket qua do se bi bo o nhanh tren.
        if (m_flight.page == page) { m_cancel = true; qDebug().noquote() << "[zoomms] TileView cancel (sua moi) ms=" << QDateTime::currentMSecsSinceEpoch() << "page" << page; }
        // DE 28/12 14h32 muc 1 (chi do, khong doi hanh vi): khoa m_cache cua trang sau khi doi phien ban,
        // de biet luc hoan tac co o cu (rev truoc) nao con trong bo nho dem.
        if (tvzoomOn()) {
            QStringList keys;
            for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it)
                if (it.key().page == page) keys << QStringLiteral("s%1r%2c%3r%4side%5w%6").arg(it.key().scaleK).arg(it.key().rev)
                                                  .arg(it.key().col).arg(it.key().row).arg(it.key().side).arg(it.value().img.width());
            qDebug().noquote() << "[tvcache] setRevision page" << page << "rev" << rev << "cacheKeys" << keys.size() << keys.join(' ');
        }
    }
    m_readyTold = false;
    m_idle->start();
    rebuild();                  // rebuild tu khoa m_mutex, nen goi ngoai khoi
}

QSize TileView::pagePx(int page, int scaleK) const {
    if (page < 0 || page >= m_sizes.size()) return {};
    return {qRound(m_sizes[page].width() * scaleK / 10000.0), qRound(m_sizes[page].height() * scaleK / 10000.0)};
}

// DE 26/12 06h12 (muc 1): trang nang (m_heavy) o muc thu nho <75 % cat o 512 thanh 4 o 256.
// Co o chi phu thuoc (trang, scaleK) ⇒ scaleK la mot phan cua khoa, khong dung chung co voi o 512.
int TileView::tileSide(int page, int scaleK) const {
    if (scaleK >= 7500 || !m_heavy) return kTile;
    // DE 28/12 14h32 (muc 1): quyet dinh nang/nhe duoc chot theo lan dau trang duoc xet o muc thu nho.
    // Sua lam so doi tuong vuot nguong ⇒ khong doi co o (512 cu van khop khoa khi Ctrl+Z).
    QMutexLocker l(&m_latchMutex);
    int& latch = m_heavyLatch[page];
    if (latch == 0) latch = m_heavy(page) ? 1 : 2;
    return latch == 1 ? kTileSmall : kTile;
}

QRect TileView::tileRect(const TileKey& k) const {
    const int t = sideOf(k);
    return QRect(k.col * t, k.row * t, t, t) & QRect(QPoint(0, 0), pagePx(k.page, k.scaleK));
}

// O khong cham vung ban cua mot lan sua thi giong het phien ban truoc: dung chung khoa, khoi ve lai.
quint32 TileView::canonicalRev(int page, quint32 rev, const QRectF& rectPt) const {
    const auto tree = m_tree.constFind(page);
    if (tree == m_tree.cend()) return rev;
    for (;;) {
        const auto it = tree->constFind(rev);
        if (it == tree->cend() || it->dirty.intersects(rectPt)) return rev;
        rev = it->parent;
    }
}

TileKey TileView::keyFor(int page, int scaleK, quint32 rev, int col, int row) const {
    TileKey k{page, scaleK, 0, col, row, tileSide(page, scaleK)};
    const double s = scaleK / 10000.0;
    const QRectF r = QRectF(tileRect(k)).adjusted(-2, -2, 2, 2);   // 2 px cho khu rang cua
    k.rev = canonicalRev(page, rev, QRectF(r.x() / s, r.y() / s, r.width() / s, r.height() / s));
    return k;
}

QVector<TileKey> TileView::tilesOf(const Area& a, int scaleK, quint32 rev) const {
    QVector<TileKey> out;
    const QRect r = a.px & QRect(QPoint(0, 0), pagePx(a.page, scaleK));
    if (r.isEmpty()) return out;
    const int t = tileSide(a.page, scaleK);
    for (int row = r.top() / t; row <= r.bottom() / t; ++row)
        for (int col = r.left() / t; col <= r.right() / t; ++col)
            out.append(keyFor(a.page, scaleK, rev, col, row));
    return out;
}

void TileView::rebuild() {
    QVector<TileKey> want;
    QSet<TileKey> seen;
    const auto add = [&](const Area& a, QPoint from) {
        QVector<TileKey> t = tilesOf(a, m_scaleK, revision(a.page));
        const auto d = [&](const TileKey& k) {
            const QPoint v = tileRect(k).center() - from;
            return qint64(v.x()) * v.x() + qint64(v.y()) * v.y();
        };
        std::stable_sort(t.begin(), t.end(), [&](const TileKey& x, const TileKey& y) { return d(x) < d(y); });
        for (const TileKey& k : t)
            if (!seen.contains(k)) { seen.insert(k); want.append(k); }
    };
    // Anh thu nho cua trang dang thay xin TRUOC cac o (la mot lan ve nho, dung de khong trang o khi zoom; log [tvthumb] tre ~350 ms neu xin sau o).
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const auto addThumb = [&](int page) {
        if (m_thumbW <= 0 || page < 0 || page >= m_sizes.size()) return;
        const TileKey k{page, -m_thumbW, revision(page), -1, -1};
        if (k.rev == 0 && m_thumbExt.contains(page) && m_cache.contains(k)) return;   // rev 0: tien trinh phu da giao anh (DE 27/12 loi 6: chua co thi TileView xin ngay, khong cho pool ~1 s)
        if (seen.contains(k)) return;
        seen.insert(k); want.append(k);
        if (m_thumbSent.value(page) != k && !m_thumbAsk.contains(page)) {
            m_thumbAsk.insert(page, nowMs);
            // DE loi 6 (chan doan, khong doi hanh vi): xin thu nho luc nao, da co trong cache chua, dang o pool/flight khong.
            if (tvzoomOn()) qDebug().noquote() << "[tvthumbask] page" << page << "rev" << k.rev << "inCache" << m_cache.contains(k)
                                               << "flight" << (m_flight == k) << "cancel" << m_cancel.load() << "abs" << tvAbs();
        }
    };
    for (int p : m_thumbPages) addThumb(p);
    for (const Area& a : m_visible) add(a, a.px.center());
    const int nVisible = want.size();
    for (const Area& a : m_visible) {            // vanh 1 man hinh, phia dang cuon truoc
        const int h = a.px.height();
        const Area down{a.page, a.px.translated(0, h)}, up{a.page, a.px.translated(0, -h)};
        add(m_dir < 0 ? up : down, a.px.center());
        add(m_dir < 0 ? down : up, a.px.center());
    }
    for (const Area& a : m_ahead) add(a, a.px.center());
    // Thu nho ke can (+-3 trang quanh trang dang thay trong cot): sau o xem truoc.
    // DE 30/12 03h40 (luat 1): chi xep trang ke trong khoang trang dang nhin ±1; trang xa (vd page 0 -> 4,5,6) khong xep.
    int nearLo = 1 << 30, nearHi = -1;
    for (const Area& a : m_visible) { nearLo = qMin(nearLo, a.page - 1); nearHi = qMax(nearHi, a.page + 1); }
    for (int p : m_thumbPages) for (int d = 1; d <= 3; ++d) {
        if (p - d >= nearLo && p - d <= nearHi) addThumb(p - d);
        if (p + d >= nearLo && p + d <= nearHi) addThumb(p + d);
    }
    QVector<quint64> dropped;   // A3: token pool can bo (phat sau khi nha khoa)
    struct PoolReq { quint64 token; int page; int scaleK; QRect px; bool vis; };
    QVector<PoolReq> newPool;   // DE 19h45: o giao pool ngay (phat sau khi nha khoa)
    {
        QMutexLocker l(&m_mutex);
        ++m_tick;
        for (int i = 0; i < want.size(); ++i) {
            const auto it = m_cache.find(want[i]);
            if (it != m_cache.end()) it->tick = m_tick;
        }
        m_wanted = seen;
        m_visKeys.clear();   // DE 26/12 00h58 (muc 3): o dang thay = nVisible o dau cua want
        for (int i = 0; i < nVisible; ++i) m_visKeys.insert(want[i]);
        {   // DE 29/12 20h17 (muc 1): khoang trang dang nhin cho chot nap nen (tr::core::backgroundLoadBlocked)
            QSet<int> fgPages;
            for (const TileKey& vk : m_visKeys) fgPages.insert(vk.page);
            setForegroundPages(fgPages);
        }
        // CEO 30/12 04h55: nen ban goc dang can cho o dang thay cua trang da sua.
        QHash<TileKey, TileKey> baseOf;
        if (m_poolOn) for (int i = 0; i < nVisible; ++i) {
            TileKey b;
            if (needBaseLocked(want[i], b)) baseOf.insert(want[i], b);
        }
        QSet<TileKey> bases;
        for (const TileKey& b : std::as_const(baseOf)) bases.insert(b);
        // A3: o dang o tien trinh phu ma khong con trong tam nhin (seen) ⇒ chuyen sang mo coi; pool bo neu chua ve.
        for (auto it = m_poolWait.begin(); it != m_poolWait.end();) {
            if (seen.contains(it.value()) || bases.contains(it.value())) { ++it; continue; }
            dropped.append(it.key());
            m_poolOrphan.insert(it.key(), it.value());
            m_poolT0.remove(it.key());
            it = m_poolWait.erase(it);
        }
        // Dang ve o khong can nua, hoac dang ve o xem truoc trong khi vung nhin con thieu => bo.
        // DE 27/12 20h20 (loi 6): flight ANH THU NHO (col<0) khong bi huy vi o nhin con thieu (no nam sau o trong want).
        if (m_flight.page >= 0 && !m_cancel && m_flight.col >= 0) {
            const int at = want.indexOf(m_flight);
            bool visMissing = false;
            for (int i = 0; i < nVisible && !visMissing; ++i) visMissing = !m_cache.contains(want[i]);
            if (at < 0 || (at >= nVisible && visMissing)) { m_cancel = true; qDebug().noquote() << "[zoomms] TileView cancel (ngoai vung nhin) ms=" << QDateTime::currentMSecsSinceEpoch() << "page" << m_flight.page; }
        }
        m_queue.clear();
        // DE 27/12 20h20 (loi 6): anh thu nho chua co (trang dang thay) xep LEN DAU hang doi, truoc moi o: ~ms, khong cho o nang 1,6 s.
        QVector<TileKey> thumbFirst;
        // DE 26/12 01h12 (muc 4): con o dang thay chua xong ⇒ o xem truoc (ngoai man hinh) khong duoc giao.
        bool visMissingNow = false;
        for (int i = 0; i < nVisible && !visMissingNow; ++i) visMissingNow = !m_cache.contains(want[i]);
        m_gated = visMissingNow;
        // DE 26/12 (chan doan ctz_nav3): token pool cua o KHONG con trong vung nhin, trong khi o dang thay con thieu,
        // giu slot (kPoolSlots) lam o trang moi cho hang chuc ms. Chuyen sang orphan (ket qua ve muon van vao cache) va bao huy.
        if (visMissingNow) {
            for (auto it = m_poolWait.begin(); it != m_poolWait.end();) {
                if (m_visKeys.contains(it.value()) || bases.contains(it.value())) { ++it; continue; }
                dropped.append(it.key());
                m_poolOrphan.insert(it.key(), it.value());
                m_poolT0.remove(it.key());
                it = m_poolWait.erase(it);
            }
        }
        // DE 26/12 19h45 (muc 1): giao pool NGAY tu luong UI, khong doi luong ve. O dang thay rev 0 chua co
        // thi vao pool ngay (cung dieu kien kPoolSlots nhu run()); run() chi nhan o pool tu choi / m_poolNo.
        for (int i = 0; i < nVisible; ++i) {
            const TileKey k = baseOf.value(want[i], want[i]);
            // DE 26/12 20h05 (muc B): o dang thay chua co trong cache ma KHONG giao duoc pool ⇒ ghi ly do (chi khi TR_TILE_DIAG).
            const auto noGive = [&](const char* why) {
                if (tvzoomOn() && !m_cache.contains(k)) qDebug().noquote() << "[tvpool] nogive" << why << "page" << k.page << "col" << k.col << "row" << k.row
                    << "rev" << k.rev << "rev_now" << m_rev.value(k.page, 0) << "scaleK" << k.scaleK << "poolWait" << m_poolWait.size() << "slots" << kPoolSlots << "poolOn" << m_poolOn;
            };
            if (!m_poolOn) { noGive("poolOff"); continue; }
            if (k.col < 0 || k.scaleK <= 0) continue;   // anh thu nho / khong thuoc luoi o
            if (k.rev != 0) { noGive("revNonZero"); continue; }
            if (m_poolNo.contains(k)) { noGive("poolNo"); continue; }
            if (m_cache.contains(k) || (k == m_flight && !m_cancel) || m_poolWait.key(k, 0) != 0) continue;
            if (m_poolWait.size() >= kPoolSlots) { noGive("slotsFull"); break; }
            const quint64 token = ++m_poolSeq;
            m_poolWait.insert(token, k);
            m_poolT0.insert(token, nowMs);
            const int t = sideOf(k);
            newPool.append({token, k.page, k.scaleK, QRect(k.col * t, k.row * t, t, t), true});
        }
        for (int i = 0; i < want.size(); ++i) {
            const TileKey& k = want[i];
            if (m_gated && i >= nVisible && k.col >= 0) continue;
            if (m_cache.contains(k) || (k == m_flight && !m_cancel)) continue;
            if (m_poolWait.key(k, 0) != 0) continue;   // dang o tien trinh phu: cho ket qua
            const auto bo = baseOf.constFind(k);
            if (bo != baseOf.cend() && m_poolWait.key(*bo, 0) != 0) continue;   // cho nen ban goc roi va
            if (k.col < 0) thumbFirst.append(k);
            else m_queue.append(k);
        }
        if (!thumbFirst.isEmpty()) m_queue = thumbFirst + m_queue;
        m_wake.wakeAll();
    }
    for (quint64 t : dropped) emit poolTileCancel(t);
    for (const PoolReq& r : newPool) emit poolTileRequest(r.token, r.page, r.scaleK, r.px, r.vis);
    promoteShown();
    // Anh thu nho da co trong cache (vd Ctrl+Z ve revision cu) ma UI chua nhan dung khoa: gui ngay.
    for (const TileKey& k : want) if (k.col < 0) emitThumb(k);
}

void TileView::emitThumb(const TileKey& k) {
    if (m_thumbSent.value(k.page) == k) return;
    QImage img;
    {
        QMutexLocker l(&m_mutex);
        const auto it = m_cache.constFind(k);
        if (it != m_cache.cend()) img = it->img;
    }
    if (img.isNull()) return;
    m_thumbSent.insert(k.page, k);
    const auto ask = m_thumbAsk.constFind(k.page);
    if (ask != m_thumbAsk.cend()) {
        qDebug().noquote() << "[tvthumb] page" << k.page << "ms" << (QDateTime::currentMSecsSinceEpoch() - *ask) << "tuLucXin" << *ask;
        m_thumbAsk.remove(k.page);
    }
    emit thumbReady(k.page, k.rev, img);
}

// Noi dung moi chi hien khi MOI o dang thay cua trang da xong (khong hien nua cu nua moi).
void TileView::promoteShown() {
    int missing = 0;
    for (const Area& a : m_visible) {
        int m = 0;
        {
            QMutexLocker l(&m_mutex);
            for (const TileKey& k : tilesOf(a, m_scaleK, revision(a.page))) m += !m_cache.contains(k);
        }
        missing += m;
        if (m == 0 && m_shown.contains(a.page)) {
            m_shown.remove(a.page);
            if (tvzoomOn()) qDebug().noquote() << "[tvzoom] UPD page=" << a.page << "ms" << s_zoomClock.elapsed() << "abs" << tvAbs() << "scaleK=" << m_scaleK;
            emit updated(a.page, {});
        }
    }
    for (auto it = m_shown.begin(); it != m_shown.end();) {   // trang khong con thay: khoi giu ban cu
        const bool vis = std::any_of(m_visible.cbegin(), m_visible.cend(), [&](const Area& a) { return a.page == it.key(); });
        it = vis ? std::next(it) : m_shown.erase(it);
    }
    if (missing == 0 && !m_readyTold && !m_visible.isEmpty()) {
        m_readyTold = true;
        if (tvzoomOn()) qDebug().noquote() << "[tvzoom] DU" << s_zoomClock.elapsed() << "ms abs" << tvAbs() << "scaleK=" << m_scaleK;
        emit visibleReady();
    }
}

bool TileView::pageVisibleComplete(int page) const {
    bool any = false;
    QMutexLocker l(&m_mutex);
    for (const Area& a : m_visible) {
        if (a.page != page) continue;
        any = true;
        for (const TileKey& k : tilesOf(a, m_scaleK, revision(a.page))) if (!m_cache.contains(k)) return false;
    }
    return any;
}

int TileView::missingVisible() const {
    int n = 0;
    QMutexLocker l(&m_mutex);
    for (const Area& a : m_visible)
        for (const TileKey& k : tilesOf(a, m_scaleK, revision(a.page))) n += !m_cache.contains(k);
    return n;
}

int TileView::orphanVisible() const {
    int n = 0;
    QMutexLocker l(&m_mutex);
    QSet<TileKey> held;   // o dang cho: hang doi, pool, hoac dang ve
    for (const TileKey& k : m_queue) held.insert(k);
    for (auto it = m_poolWait.cbegin(); it != m_poolWait.cend(); ++it) held.insert(it.value());
    if (m_flight.page >= 0) held.insert(m_flight);   // m_flight mac dinh page = -1 (khong dang ve)
    for (const Area& a : m_visible)
        for (const TileKey& k : tilesOf(a, m_scaleK, revision(a.page)))
            if (!m_cache.contains(k) && !held.contains(k)) ++n;
    return n;
}

// DE 26/12 01h38 (muc 1): o cua ca trang dang thay o 50 %, "vua be ngang", "vua trang" (toi da 64 o moi trang)
// khong bi duoi khi trang con mo. Goi khi khoa dang giu.
void TileView::setViewportPx(QSize px) {
    {
        QMutexLocker l(&m_mutex);
        if (px == m_vpPx) return;
        m_vpPx = px;
        // DE 26/12 03h32 muc 2: khung doi ⇒ muc "vua trang/be ngang" doi; tinh lai ngay, khong doi setView.
        if (!m_visible.isEmpty()) setKeepLocked();
    }
    m_idle->start();   // thao tac ⇒ dem lai 300 ms truoc khi ve san
}

void TileView::setKeepLocked() {
    m_keep.clear();
    QSet<int> pages;
    for (const Area& a : m_visible) pages.insert(a.page);
    for (const int p : pages) {
        if (p < 0 || p >= m_sizes.size() || m_sizes[p].width() <= 0 || m_sizes[p].height() <= 0) continue;
        // DE 26/12 03h58 (muc 2, 3): 50 %, 100 %, 200 % cua ca trang dang thay giu khoa khi trang con thay.
        QVector<int> levels{5000, 10000, 20000};
        if (!m_vpPx.isEmpty()) {
            const QSizeF pt = m_sizes[p];
            levels.append(qRound(m_vpPx.width() / pt.width() * 10000.0));                                  // vua be ngang
            levels.append(qRound(qMin(m_vpPx.width() / pt.width(), m_vpPx.height() / pt.height()) * 10000.0));   // vua trang
        }
        // Anh thu nho ca trang (nen cho o thieu) cung giu: khong bi evict khi vuot budget luc zoom.
        if (m_thumbW > 0) {
            m_keep.insert(TileKey{p, -m_thumbW, revision(p), -1, -1});
            if (m_shown.contains(p)) m_keep.insert(TileKey{p, -m_thumbW, m_shown.value(p), -1, -1});
        }
        for (const int sK : levels) {
            if (sK < 2500 || sK > 40000) continue;
            const QSize full = pagePx(p, sK);
            if (full.isEmpty()) continue;
            const QVector<TileKey> whole = tilesOf(Area{p, QRect(QPoint(0, 0), full)}, sK, revision(p));
            if (whole.size() > 64) continue;
            for (const TileKey& k : whole) m_keep.insert(k);
        }
        // DE 29/12 05h52 (muc 3): o cua phien ban DANG HIEN (m_shown) giu den khi o phien ban moi xong, khong bi
        // duoi khi budget day ⇒ khong lo vung trang giua luc doi revision.
        if (const auto sh = m_shown.constFind(p); sh != m_shown.cend())
            for (const Area& a : m_visible)
                if (a.page == p) for (const TileKey& k : tilesOf(a, m_scaleK, *sh)) m_keep.insert(k);
        // DE 28/12 13h58: o cua phien ban cha (Ctrl+Z quay ve) khong bi duoi khi trang dang nhin phien ban moi.
        const auto tr = m_tree.constFind(p);
        if (tr != m_tree.cend()) {
            const auto node = tr->constFind(revision(p));
            if (node != tr->cend() && node->parent != 0)
                for (const Area& a : m_visible)
                    if (a.page == p) for (const TileKey& k : tilesOf(a, m_scaleK, node->parent)) m_keep.insert(k);
        }
    }
}


void TileView::evictLocked() {
    if (m_bytes <= m_budget) return;
    QVector<QPair<quint64, TileKey>> old;
    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it)
        if (!m_wanted.contains(it.key()) && !m_keep.contains(it.key())) old.append({it->tick, it.key()});
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& o : old) {
        if (m_bytes <= m_budget) break;
        m_bytes -= m_cache.take(o.second).img.sizeInBytes();
    }
}

void TileView::run() {
    QMutexLocker l(&m_mutex);
    for (;;) {
        // DE 26/12 02h18 (muc 1): truoc khi lay o ngoai vung thay, o DANG THAY dang o pool qua kPoolVisMs ⇒ tu ve.
        TileKey k;
        bool overdue = false;
        quint64 odTok = 0;   // token pool cua o quá hạn dang tu ve (van nam trong m_poolWait)
        for (;;) {
            if (m_stop) return;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            quint64 od = 0;
            qint64 odDue = 0;
            qint64 nextDue = -1;
            for (auto it = m_poolWait.cbegin(); it != m_poolWait.cend(); ++it) {
                if (!m_visKeys.contains(it.value())) continue;
                const qint64 t0 = m_poolT0.value(it.key());
                // DE 26/12 20h35 (muc 3): muc A (pool con song thi khong tu ve) CHI ap cho o NANG (m_heavy) o <75 %.
                // O 100 % va cac o khac: moc 120 ms nhu 37e2071c4 (hoi quy u1 200 ms: 400 ms lam o 100 % tre).
                const bool heavyLow = it.value().scaleK < 7500 && m_heavy && m_heavy(it.value().page);
                const qint64 due = t0 + (heavyLow ? kPoolVisMs : kPoolVisFastMs);
                // DE 26/12 21h20: hoan phan 50% cua f0c569b6c (o nang <75% tu ve sau 400 ms lam u3 1,4-3 s). Giu 5000 ms.
                const bool selfOk = !heavyLow || now >= t0 + 5000;
                if (due <= now && selfOk) {
                    if (!od || due < odDue) { od = it.key(); odDue = due; }   // o giao pool som nhat
                } else if (due <= now) {
                    if (nextDue < 0 || now + 30 < nextDue) nextDue = now + 30;   // het han nhung chua duoc tu ve: thu lai sau 30 ms
                } else if (nextDue < 0 || due < nextDue) nextDue = due;
            }
            if (od) {
                // DE 26/12 02h30 (muc 1): KHONG take, KHONG huy token. O van o m_poolWait: ai xong truoc vao cache truoc.
                const TileKey odKey = m_poolWait.value(od);
                if (m_cache.contains(odKey)) {   // da co trong dem (khong con can pool): go token, bao pool bo
                    m_poolWait.remove(od);
                    m_poolT0.remove(od);
                    emit poolTileCancel(od);
                    continue;
                }
                k = odKey;
                odTok = od;
                overdue = true;
                break;
            }
            if (!m_queue.isEmpty()) break;
            if (nextDue >= 0) m_wake.wait(&m_mutex, static_cast<unsigned long>(qMax<qint64>(1, nextDue - now)));
            else m_wake.wait(&m_mutex);
        }
        if (!overdue) k = m_queue.takeFirst();
        if (m_cache.contains(k)) continue;
        // DE 28/12 04h30 (go nut): co lenh sua cho thi HUY o chua bat dau ngoai vung nhin (khong giu trong hang
        // de moi lan bi BAN lai xep hang 30 ms). O dang thay van giu; o bi huy se duoc yeu cau lai khi cuon toi.
        if (!overdue && pdfiumEditPending() && !m_visKeys.contains(k)) {
            qDebug().noquote() << "[tvcancel] page" << k.page << "scaleK" << k.scaleK << "col" << k.col << "row" << k.row;
            continue;
        }
        // A2: o trang chua sua (rev 0) khi pool bat ⇒ LUON vao pool (ke ca o xem truoc, DE 26/12 11h20 viec 2).
        // Pool day ⇒ xep lai hang (o dang nhin len dau), cho 30 ms; app KHONG tu ve o nay tru khi m_poolNo chua no.
        // DE (muc moi a): khong ve san o ngoai vung thay khi con o dang thay chua co trong cache.
        bool visMissing = false;
        for (const TileKey& vk : m_visKeys) if (!m_cache.contains(vk)) { visMissing = true; break; }
        if (!overdue && m_poolOn && k.col >= 0 && k.rev == 0 && k.scaleK > 0 && !m_poolNo.contains(k)) {
            // Chua het cho cho ⇒ giao pool. O ve san (khong thay) chi giao khi KHONG con o dang thay thieu,
            // va so o ngoai tam nhin trong pool chua vuot kPoolNonVisMax (o dang thay luon con >= 4 slot).
            int nonVisWait = 0;
            for (auto pit = m_poolWait.cbegin(); pit != m_poolWait.cend(); ++pit) if (!m_visKeys.contains(pit.value())) ++nonVisWait;
            const bool visOk = m_visKeys.contains(k);
            // DE 29/12 muc 2: o NGOAI vung nhin khong giao pool trong 2 s sau sua/chuot/phim (cung luat voi duong ben duoi).
            const bool nonVisQuiet = !editModeOnNow() && !inputRecentNow();   // DE 30/12 muc 1: che do sua bat ⇒ khong nap o ngoai vung nhin
            if (m_poolWait.size() < kPoolSlots && (visOk || (nonVisWait < kPoolNonVisMax && !visMissing && nonVisQuiet))) {   // o ve san van vao pool, nhung chua het cho cho dang thay
                const quint64 token = ++m_poolSeq;
                m_poolWait.insert(token, k);
                m_poolT0.insert(token, QDateTime::currentMSecsSinceEpoch());
                if (tvzoomOn()) qDebug().noquote() << "[tvpool] req" << token << "page" << k.page << "col" << k.col << "row" << k.row << "scaleK" << k.scaleK << "vis" << m_visKeys.contains(k) << "abs" << tvAbs();
                { const int t = sideOf(k); emit poolTileRequest(token, k.page, k.scaleK, QRect(k.col * t, k.row * t, t, t), m_visKeys.contains(k)); }   // ket noi hang doi: luong UI
                continue;
            }
            if (m_visKeys.contains(k)) m_queue.prepend(k); else m_queue.append(k);
            m_wake.wait(&m_mutex, 30);
            continue;
        }
        // DE 29/12 muc 2: o NGOAI vung nhin chi bat dau khi khong sua va khong chuot/phim trong 2 s,
        // va cac o dang thay da co day du. Khong vi the thi xep lai hang cho, khong giu khoa.
        if (!overdue && !m_visKeys.contains(k) && (editModeOnNow() || inputRecentNow() || visMissing)) {
            if (tvzoomOn()) qDebug().noquote() << "[tvdefer] page" << k.page << "col" << k.col << "row" << k.row
                                               << "edit" << editModeOnNow() << "input" << inputRecentNow() << "visMissing" << visMissing;
            m_queue.append(k);
            m_wake.wait(&m_mutex, 30);
            continue;
        }
        const quint64 epoch = m_epoch;
        // Anh thu nho (col < 0): ca trang o do rong m_thumbW; scaleK am chi de khoa khong trung o pixel.
        double scale = k.scaleK / 10000.0;
        const int tside = sideOf(k);
        QRect px(k.col * tside, k.row * tside, tside, tside);
        if (k.col < 0) {
            if (k.page < 0 || k.page >= m_sizes.size() || m_sizes[k.page].width() <= 0) continue;
            const QSizeF pt = m_sizes[k.page];
            scale = double(-k.scaleK) / pt.width();
            px = QRect(QPoint(0, 0), QSize(qMax(1, qRound(pt.width() * scale)), qMax(1, qRound(pt.height() * scale))));
        } else {
            // Ô biên (cột/hàng cuối) chỉ render phần nằm trong trang, cùng quy tắc với tileRect (đọc m_sizes còn dưới khóa).
            // Trước đây luôn 512 px: ở 50 % đường viaDouble nhân đôi cả vùng thừa, ô biên phải lệch tỉ lệ.
            px = px & QRect(QPoint(0, 0), pagePx(k.page, k.scaleK));
            if (px.isEmpty()) continue;
        }
        // DE 28/12 13h58: o rev > 0 ma co o cu (cung trang/tile/side) con trong cache ⇒ chi ve lai vung bi doi
        // (hop cac dirty tu k.rev len toi ban cu), dan len anh cu. Vung > 60 % o hoac khong co o cu ⇒ ve tron.
        QImage patchBase;
        QRect patchRect;
        // CEO 28/12 14h30: ca anh thu nho (col < 0, scale da tinh o tren). Truoc day no ve tron trang 2,28 trieu net (5 s) moi lan sua.
        if (k.rev != 0) {
            const double s = scale;
            QRectF gom;
            quint32 r = k.rev;
            for (int guard = 0; guard < 256; ++guard) {
                const auto tr = m_tree.constFind(k.page);
                if (tr == m_tree.cend()) break;
                const auto node = tr->constFind(r);
                if (node == tr->cend()) break;
                gom = gom.united(node->dirty);
                r = node->parent;
                TileKey bk = k;
                bk.rev = r;
                const auto bit = m_cache.constFind(bk);
                if (bit != m_cache.cend()) {
                    if (bit->img.size() == px.size() && !gom.isEmpty()) {
                        patchBase = bit->img;
                        const QRect dirtyPx = QRectF(gom.x() * s, gom.y() * s, gom.width() * s, gom.height() * s)
                                                  .toAlignedRect().adjusted(-2, -2, 2, 2) & px;
                        if (!dirtyPx.isEmpty() && dirtyPx.width() * dirtyPx.height() * 10 <= px.width() * px.height() * 6)
                            patchRect = dirtyPx;
                        else
                            patchBase = QImage();
                    }
                    break;
                }
            }
        }
        // CEO 28/12 15h20: o ve SAN (khong nhin thay, vd. muc phong ke ben 1,25x/0,8x) cua trang nang da sua, chua co anh cu de dan
        // ⇒ bo. Ve tron mat 4-5 s va giu khoa PDFium, lam thao tac ke tiep phai cho. O duoc xin lai khi that su nhin thay.
        if (patchBase.isNull() && !overdue && k.col >= 0 && k.rev != 0 && !m_visKeys.contains(k) && m_heavy && m_heavy(k.page))
            continue;
        m_flight = k;
        m_cancel = false;
        // DE 30/12 03h40 (luat 2): trang ke da danh dau nang ma o nay ngoai vung nhin ⇒ KHONG Start (chi vao khi vao vung nhin).
        const bool visAtStart = m_visKeys.contains(k);
        // Trang da vao vung nhin thi bo dau nang (no bi chan Start khi nguoi dung dang xem; sai thi lai danh dau lai).
        if (visAtStart && m_heavyNbr.contains(k.page)) m_heavyNbr.remove(k.page);
        if (!overdue && !visAtStart && k.col >= 0 && m_heavyNbr.contains(k.page)) {
            m_flight = {};
            if (tvzoomOn()) qDebug().noquote() << "[tvheavy] skip page" << k.page << "col" << k.col << "row" << k.row;
            continue;
        }
        l.unlock();
        // Luon ve du 512x512 (o mep trang thua phan ngoai trang, paint cat bo) => khoi dung m_sizes o luong nay.
        const qint64 t0 = QDateTime::currentMSecsSinceEpoch();   // DE 22h12: mốc ms de gan o voi luc chup
        // DE 26/12 17h40 (muc 1): ghi o nao, toa do nao (col,row, khung px) duoc ve va luc nao, de doi chieu voi vung nhin.
        qDebug().noquote() << "[tvtile] start" << t0 << "page" << k.page << "rev" << k.rev << "scaleK" << k.scaleK
                           << "col" << k.col << "row" << k.row << "px" << px.x() << px.y() << px.width() << px.height();
        // DE 26/12 15h09 (muc 2): o 50-75 % do PDFium ve THANG cho ra mang xam dac (gach day khu rang cua).
        // DE 28/12 08h00 (muc 1): viaDouble lam DAM ca trang (khac tien trinh phu RenderWorker, ve 1x thang) ⇒ mac dinh TAT.
        // Bat lai de thu nghiem: TR_TILE_HALF100=1.
        static const bool kHalf100 = qEnvironmentVariableIsSet("TR_TILE_HALF100")
                                     && qgetenv("TR_TILE_HALF100") == "1";
        const bool viaDouble = kHalf100 && k.col >= 0 && scale >= 0.3 && scale < 0.75;
        QImage img;
        if (viaDouble) {
            // DE 15h09 muc 2: ti le render truoc khi thu nho (TR_TILE_HALF_F, mac dinh 2; 3 cho hop xam 198, 2 cho 207).
            static const int kF = qEnvironmentVariableIsSet("TR_TILE_HALF_F") ? qMax(1, qgetenv("TR_TILE_HALF_F").toInt()) : 2;
            const QRect px2(px.x() * kF, px.y() * kF, px.width() * kF, px.height() * kF);
            QImage big = m_render(k.page, scale * kF, px2, [this] { return m_cancel.load(); });
            if (!big.isNull()) {
                if (big.format() != QImage::Format_RGB32) big = big.convertToFormat(QImage::Format_RGB32);
                img = tr::core::thinStrokeDownscale(big, px.width(), px.height());
            }
        } else if (!patchBase.isNull() && !patchRect.isEmpty()) {
            // Anh cu sao chep nguyen, chi ve lai patchRect bang cung ham render, dan de (Source) de khong tron mau.
            img = patchBase.copy();
            const QImage part = m_render(k.page, scale, patchRect, [this] { return m_cancel.load(); });
            if (!part.isNull() && part.size() == patchRect.size()) {
                QPainter painter(&img);
                painter.setCompositionMode(QPainter::CompositionMode_Source);
                painter.drawImage(patchRect.topLeft() - px.topLeft(), part);
            } else {
                img = QImage();
            }
            if (tvzoomOn()) qDebug().noquote() << "[tvpatch] page" << k.page << "rev" << k.rev << "col" << k.col << "row" << k.row
                                               << "patch" << patchRect.width() << "x" << patchRect.height() << "ok" << !img.isNull();
        } else {
            img = m_render(k.page, scale, px, [this] { return m_cancel.load(); });
        }
        qDebug().noquote() << "[tvtile] done" << QDateTime::currentMSecsSinceEpoch() << "page" << k.page << "durMs"
                           << QDateTime::currentMSecsSinceEpoch() - t0 << "ok" << !img.isNull()
                           << "cancel" << m_cancel.load() << "scaleK" << k.scaleK;   // DE 01h38 muc 3: ly do ket thuc o
        // DE 26/12 15h09 (muc 2, chan doan, khong doi hanh vi): TR_TILE_DIAG=1 ghi do sang trung binh va ti le
        // pixel toi cua o VUA VE (nguon PDFium truc tiep, truoc khi thu nho). Tim o xam dac o 50 %.
        static const bool kTileDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
        if (kTileDiag && !img.isNull()) {
            qint64 s = 0; int n = 0, dark = 0;
            for (int y = 0; y < img.height(); y += 4) for (int x = 0; x < img.width(); x += 4) {
                const int g = qGray(img.pixel(x, y)); s += g; ++n; if (g < 128) ++dark;
            }
            qDebug().noquote() << "[tvdiag] page" << k.page << "scaleK" << k.scaleK << "col" << k.col << "row" << k.row
                               << "size" << img.width() << "x" << img.height()
                               << "meanG" << (n ? s / n : -1) << "darkPct" << (n ? dark * 100 / n : -1);
        }
        const bool markHeavy = !overdue && !visAtStart && k.col >= 0 && QDateTime::currentMSecsSinceEpoch() - t0 > 1000;
        const bool busy = tr::core::tileBusy();   // DE 26/12 11h20 (1): khong xin duoc khoa PDFium trong 20 ms
        l.relock();
        if (markHeavy && !visAtStart && !m_visKeys.contains(k)) {
            // Trang ke nap/ve > 1000 ms ma khong nam trong vung nhin: danh dau nang (theo doc = TileView + page).
            m_heavyNbr.insert(k.page);
            qDebug().noquote() << "[tvheavy] mark page" << k.page << "ms" << QDateTime::currentMSecsSinceEpoch() - t0;
        }
        // DE 25/12 22h12 (3): ve xong ma revision trang da doi giua chung thi BO, khong cat (tranh luu nhan net cu).
        const bool stale = m_rev.value(k.page, 0) != k.rev;
        const bool current = epoch == m_epoch;
        if (current) m_flight = {};
        const bool ok = !img.isNull() && current && !stale;
        if (ok) {
            const auto old = m_cache.constFind(k);
            if (old != m_cache.cend()) m_bytes -= old->img.sizeInBytes();
            m_cache.insert(k, Entry{img, ++m_tick});
            m_bytes += img.sizeInBytes();
            ++m_rendered;
            evictLocked();
            QMetaObject::invokeMethod(this, [this, k] { onTile(k); }, Qt::QueuedConnection);
            // DE 26/12 11h50 (quy tac 1): chi go token khi o da vao cache. Pool ve truoc thi onPoolTile da go (remove tra 0).
            if (odTok != 0 && m_poolWait.remove(odTok)) {
                m_poolT0.remove(odTok);
                emit poolTileCancel(odTok);
            }
        } else {
            // DE 26/12 11h50 (quy tac 1): khong ok (BAN hoac rong) ⇒ GIU token trong m_poolWait, thu lai sau kPoolRetryMs.
            if (busy) qDebug().noquote() << "[tvbusy] page" << k.page << "rev" << k.rev << "scaleK" << k.scaleK << "visible" << m_visKeys.contains(k);
            else if (!img.isNull() && stale) qDebug().noquote() << "[tvdrop] page rev" << k.page << k.rev << "now" << m_rev.value(k.page, 0);
            if (odTok != 0 && m_poolWait.contains(odTok)) {
                m_poolT0[odTok] = QDateTime::currentMSecsSinceEpoch() + kPoolRetryMs;
            } else if (current && !stale && !m_cache.contains(k)) {
                // Rule 3: o khong vao cache phai con trong hang doi (dau hang neu dang nhin).
                if (m_visKeys.contains(k)) m_queue.prepend(k); else m_queue.append(k);
            }
            const bool poolRoom = m_poolOn && k.col >= 0 && k.rev == 0 && k.scaleK > 0 && m_poolWait.size() < kPoolSlots;
            if (!poolRoom || !busy) m_wake.wait(&m_mutex, 30);   // khong ok: nghi 30 ms de khong quay vong nong
        }
    }
}

bool TileView::heavyVisible() const {
    if (!m_heavy) return false;
    for (const Area& a : m_visible) if (m_heavy(a.page)) return true;
    return false;
}

void TileView::onTile(TileKey k) {
    if (k.col < 0) { emitThumb(k); return; }
    if (k.scaleK == m_scaleK && !m_shown.contains(k.page)) emit updated(k.page, tileRect(k));
    // DE 26/12 01h12 (muc 4): vua xong o dang thay cuoi cung ⇒ moi giao o xem truoc.
    if (m_gated && missingVisible() == 0) rebuild();
    // DE 26/12 02h10 (muc 2): prewarm da bi hoan vi con o dang thay thieu ⇒ xong roi thi dem lai 300 ms.
    // DE 04h05 VIEC C: trang dang thay nang (>=100k vat) ⇒ ve san ngay sau o dang thay xong, khong doi 300 ms.
    if (missingVisible() == 0 && heavyVisible()) m_idle->start(0);
    else if (m_prewarmWanted && missingVisible() == 0) m_idle->start();
    promoteShown();
}

int TileView::paint(QPainter& p, int page, QPointF pageTopLeft, double dpr) const {
    int missing = 0;
    const quint32 rev = m_shown.value(page, revision(page));
    const auto toLogic = [&](const QRect& px, double f) {
        return QRectF(pageTopLeft.x() + px.x() * f / dpr, pageTopLeft.y() + px.y() * f / dpr,
                      px.width() * f / dpr, px.height() * f / dpr);
    };
    QMutexLocker l(&m_mutex);
    for (const Area& a : m_visible) {
        if (a.page != page) continue;
        QVector<TileKey> have;
        QRegion hole;
        for (const TileKey& k : tilesOf(a, m_scaleK, rev)) {
            if (m_cache.contains(k)) have.append(k);
            else { ++missing; hole += tileRect(k); }
        }
        if (missing) {
            // Lap cho thieu bang o cu (ti le khac / phien ban khac): xa truoc, gan sau.
            QVector<QPair<double, TileKey>> alt;
            for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it) {
                const TileKey& c = it.key();
                if (c.page != page || c.scaleK <= 0) continue;   // khoa thu nho (scaleK am) khong phai o ban do
                const double f = double(m_scaleK) / c.scaleK;
                const QRect t = tileRect(c);
                const QRect here = QRectF(t.x() * f, t.y() * f, t.width() * f, t.height() * f).toAlignedRect();
                if (!hole.intersects(here)) continue;
                const double s = c.scaleK / 10000.0;
                const quint32 right = canonicalRev(page, rev, QRectF((t.x() - 2) / s, (t.y() - 2) / s, (t.width() + 4) / s, (t.height() + 4) / s));
                // DE 26/12 03h32 (muc 3): uu tien muc NET HON (f < 1, thu nho) gan nhat; muc tho phong to (f > 1) chi dung khi khong co muc net hon.
                alt.append({(f > 1 ? 1000 : 0) + std::abs(std::log2(f)) + (c.rev == right ? 0 : 100), c});
            }
            std::sort(alt.begin(), alt.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
            p.save();
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            QPainterPath clip;
            for (const QRect& r : hole) clip.addRect(toLogic(r, 1));
            p.setClipPath(clip, Qt::IntersectClip);
            // DE 26/12 17h40 (muc 2): ô chưa có thì nền là ảnh thu nhỏ CẢ TRANG (nếu đã có) để không trắng; ô cùng trang vẽ đè lên.
            bool thumbBg = false;
            {
                // Cung phien ban voi o dang hien (rev), khong dung revision(page) moi nhat: lech rev (Ctrl+Z/sua) lam mat nen.
                auto th = m_cache.constFind(TileKey{page, -m_thumbW, rev, -1, -1});
                // Chua co thu nho dung phien ban: dung thu nho cung trang cua phien ban khac (anh ca trang, khong phu thuoc muc zoom) de khong trang o.
                if (m_thumbW > 0 && th == m_cache.cend()) {
                    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it) {
                        if (it.key().page == page && it.key().scaleK == -m_thumbW && it.key().col < 0 && !it->img.isNull()) { th = it; break; }
                    }
                }
                if (m_thumbW > 0 && th != m_cache.cend() && !th->img.isNull()) {
                    const QSize full = pagePx(page, m_scaleK);
                    p.drawImage(toLogic(QRect(QPoint(0, 0), full), 1), th->img);
                    thumbBg = true;
                }
            }
            // DE 26/12 12h45 (50 %): thu nho o nguon bang QImage::scaled (loc muot) va cache, khong de drawImage bilinear
            // lay mau thua (rang cua, mo). Phong to (f >= 1) giu duong cu.
            if (m_small.size() > 128) m_small.clear();
            // DE 26/12 14h38 (muc 2): MỘT nguồn cho cả vùng thiếu. Chọn mức (scaleK) phủ nhiều diện tích thiếu nhất,
            // vẽ hết ô của mức đó; chỉ phần còn trống mới lấy mức khác. Tránh ranh dọc giữa hai nguồn khác nhau.
            const auto hereOf = [&](const TileKey& k) {
                const double f = double(m_scaleK) / k.scaleK;
                const QRect t = tileRect(k);
                return QRectF(t.x() * f, t.y() * f, t.width() * f, t.height() * f).toAlignedRect();
            };
            QHash<int, qint64> cover;
            for (const auto& c : alt) {
                const QRegion r = hole.intersected(QRegion(hereOf(c.second)));
                qint64 a = 0;
                for (const QRect& rr : r) a += qint64(rr.width()) * rr.height();
                cover[c.second.scaleK] += a;
            }
            int bestK = 0;
            qint64 bestA = -1;
            // DE 26/12 03h32 (muc 3): uu tien muc NET HON (f <= 1, score < 1000) neu no phu duoc vung thieu;
            // chi khi khong co muc net hon nao phu duoc moi chon muc tho (f > 1) theo dien tich phu.
            for (const auto& c : alt) {
                if (c.first >= 1000) continue;
                const qint64 a = cover.value(c.second.scaleK, 0);
                if (a > 0 && a > bestA) { bestA = a; bestK = c.second.scaleK; }
            }
            if (bestK == 0) {
                for (const auto& c : alt) {
                    const qint64 a = cover.value(c.second.scaleK, 0);
                    if (a > bestA) { bestA = a; bestK = c.second.scaleK; }
                }
            }
            // DE 26/12 (ảnh nền tạm): dùng KÍCH THƯỚC ẢNH THẬT của ô cũ (ô biên phải/dưới có thể nhỏ hơn tileRect);
            // lấy theo tileRect làm ảnh bị kéo giãn. Vị trí vẫn theo gốc ô cũ, quy đổi theo tỉ lệ trang.
            const auto drawAlt = [&](const TileKey& k) {
                const double f = double(m_scaleK) / k.scaleK;
                const QImage& im = m_cache[k].img;
                const QRect src(tileRect(k).topLeft(), im.size());
                const QRectF dst = toLogic(src, f);
                // DE 18h45 (thu tu ve o): log toa do o nguon, muc, ti le va ms khi ve o thay the.
                if (tvzoomOn()) qDebug().noquote() << "[tvdraw] page" << page << "src" << src.x() << src.y() << src.width() << src.height()
                                                   << "scaleK" << k.scaleK << "f" << f << "ms" << s_zoomClock.elapsed() << "abs" << tvAbs();
                if (f < 1.0) {
                    const QSize want(qMax(1, qRound(src.width() * f)), qMax(1, qRound(src.height() * f)));
                    QImage& s = m_small[k];
                    if (s.size() != want) s = thinAwareTo(im, want);
                    p.drawImage(dst, s);
                } else {
                    p.drawImage(dst, im, QRectF(QPointF(0, 0), im.size()));
                }
            };
            // Vung thieu chi co o tho (phong to, mo) va da co anh thu nho ca trang ⇒ giu anh thu nho, khong ve o tho.
            const bool coarseOnly = bestK != 0 && double(m_scaleK) / bestK > 1.0;
            if (!(coarseOnly && thumbBg)) {
                QRegion left = hole;
                for (const auto& c : alt) if (c.second.scaleK == bestK) { drawAlt(c.second); left -= hereOf(c.second); }
                if (!left.isEmpty()) {
                    p.save();
                    QPainterPath clip2;
                    for (const QRect& r : left) clip2.addRect(toLogic(r, 1));
                    p.setClipPath(clip2, Qt::IntersectClip);
                    for (const auto& c : alt) if (c.second.scaleK != bestK) drawAlt(c.second);
                    p.restore();
                }
            }
            // DE 27/12 (loi 6): ô thiếu không có thu nhỏ lẫn ô thay thế ⇒ tô nền xám nhạt (không để trắng) trong lúc chờ thu nhỏ về.
            if (!thumbBg && bestK == 0) p.fillRect(clip.boundingRect(), QColor(236, 236, 236));
            // DE 26/12 18h45 (chẩn đoán cột phải): lúc VẼ, ô thiếu còn trống khi không có ảnh nền thu nhỏ lẫn ô thay thế.
            if (tvzoomOn() && !thumbBg && bestK == 0) {
                QStringList rects;
                for (const QRect& r : hole) rects << QStringLiteral("(%1,%2 %3x%4)").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
                qDebug().noquote() << "[tvhole] page" << page << "ms" << s_zoomClock.elapsed() << "abs" << tvAbs()
                                   << "scaleK" << m_scaleK << "rev" << rev << "revNow" << revision(page)
                                   << "thumbAsk" << m_thumbAsk.contains(page) << "thumbSent" << (m_thumbSent.value(page) == TileKey{page, -m_thumbW, revision(page), -1, -1})
                                   << "trong" << rects.join(' ');
            }
            p.restore();
        }
        for (const TileKey& k : have) {
            Entry& e = m_cache[k];
            e.tick = m_tick;
            p.drawImage(toLogic(QRect(tileRect(k).topLeft(), e.img.size()), 1), e.img, QRectF(QPointF(0, 0), e.img.size()));
        }
        if (tvzoomOn()) qDebug().noquote() << "[tvzoom] PAINT page=" << page << "ms" << s_zoomClock.elapsed() << "abs" << tvAbs()
                                           << "scaleK=" << m_scaleK << "co" << have.size() << "thieu" << missing;
    }
    return missing;
}

} // namespace tr::ui
