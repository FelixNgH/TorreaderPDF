#pragma once
// BO VE MOT DUONG (SPEC_BO_VE_MOT_DUONG.md). Nguon diem anh nen trang duy nhat cua khung nhin.
// Moi thay doi (cuon, phong, sang trang, sua) => tinh lai TOAN BO danh sach o can tu trang thai hien tai.
// Khong hen gio, khong nhanh "bo qua". Lop nay khong biet PDFium: ve o qua RenderFn.
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSet>
#include <QSet>
#include <QSizeF>
#include <QTimer>
#include <QVector>
#include <QWaitCondition>
#include <atomic>
#include <functional>
#include <thread>

class QPainter;

namespace tr::ui {

struct TileKey {
    int page = -1;
    int scaleK = 0;      // ti le pixel may / pt, x 10000
    quint32 rev = 0;     // phien ban noi dung da rut gon (xem canonicalRev)
    int col = 0, row = 0;
    int side = 0;        // kich thuoc o (px) luc tao khoa; 0 = o anh thu nho. DE 21h45 muc 2: 256 va 512 khong lan khoa
    bool operator==(const TileKey& o) const {
        return page == o.page && scaleK == o.scaleK && rev == o.rev && col == o.col && row == o.row && side == o.side;
    }
    bool operator!=(const TileKey& o) const { return !(*this == o); }
};
inline size_t qHash(const TileKey& k, size_t seed = 0) {
    return qHashMulti(seed, k.page, k.scaleK, k.rev, k.col, k.row, k.side);
}

class TileView : public QObject {
    Q_OBJECT
public:
    static constexpr int kTile = 512;
    static constexpr int kTileSmall = 256;   // trang nang thu nho <75 %: DE 06h12 muc 1

    struct Area { int page = -1; QRect px; };   // px: pixel may, goc = goc trang
    using Cancelled = std::function<bool()>;
    // Ve vung px cua trang o ti le scale. Chay tren luong ve. Bi huy hoac loi => QImage rong.
    using RenderFn = std::function<QImage(int page, double scale, QRect px, const Cancelled&)>;

    explicit TileView(RenderFn render, QObject* parent = nullptr);
    ~TileView() override;

    void setPages(const QVector<QSizeF>& sizesPt);          // mo/dong tai lieu: xoa sach
    // DE 26/12 04h05 (VIEC C): trang nang (>=100k vat). Trang dang thay nang ⇒ prewarm ngay khi o dang thay xong.
    using HeavyFn = std::function<bool(int page)>;
    void setHeavyFn(HeavyFn f) { m_heavy = std::move(f); }
    void setBudget(qint64 bytes);
    // DE 29/12 (VIEC 2): ghi moc chuot/phim. Trang KHAC trang dang xem (m_ahead, m_keep) chi duoc xep hang
    // khi da im kOtherPageIdleMs ms; trang dang xem van nap ngay.
    static void noteUserInput();
    static qint64 msSinceUserInput();
    static constexpr int kOtherPageIdleMs = 2000;

    // visible: cac trang dang thay. ahead: vung du kien cua trang ke. dir: +1 xuong, -1 len, 0 khong ro.
    void setView(double scale, const QVector<Area>& visible, const QVector<Area>& ahead = {}, int dir = 0);
    void setViewportPx(QSize px);   // DE 01h38 muc 1: khung nhin (pixel thiet bi) cho "vua trang"/"vua be ngang"

    quint32 revision(int page) const { return m_rev.value(page, 0); }
    quint32 bumpRevision(int page, const QRectF& dirtyPt);  // sua: tra so phien ban moi
    void setRevision(int page, quint32 rev);                // Ctrl+Z / Ctrl+Y: ve lai phien ban da co

    // Ve vung nhin cua 1 trang. pageTopLeft: goc trang tren painter (don vi logic). Tra so o con thieu.
    int paint(QPainter& p, int page, QPointF pageTopLeft, double dpr) const;

    // Anh thu nho cot trai (DE 25/12 22h32): cung hang doi, khoa col = -1. pages = cac trang dang thay trong cot,
    // widthPx = chieu rong anh thu nho. Trang ke can (+-3) duoc ve sau trang thay. Khong sleep, khong dem luot nhuong.
    void setThumbs(const QVector<int>& pages, int widthPx);
    int missingThumbs() const;
    // DE 25/12 22h50: trang rev 0 do ThumbWorkerPool ve thi TileView khong xep hang thu nho cua trang do.
    void setThumbExternal(int page, bool on);
    // DE 27/12 (loi 6): anh thu nho do pool ve phai vao cache cua TileView de lam NEN cho o trong (paint dung khoa nay).
    void adoptThumb(int page, quint32 rev, const QImage& img);
    // Doi nhieu trang mot lan, mot lan rebuild() (tranh rebuild moi trang khi xin ca cot).
    void setThumbExternalMany(const QVector<int>& pages, bool on);
    // DE 25/12 22h50 (muc 2): trang rev 0 ma cac o TileView da ve PHU DU ca trang (cung scale hien tai)
    // thi ghep o lai, thu nho ve w x h. Tra false neu thieu o nao (khi do de tien trinh phu lo).
    bool pageFromTiles(int page, int w, int h, QImage& out) const;
    // DE 29/12 (VIEC 1a): vung px (toa do pixel trang o ti le zoom xin) lay tu O ANH DANG CO TRONG DEM, dung phien ban
    // noi dung hien tai cua trang. False neu thieu o nao, hoac ti le khac scaleK. Khong cho PDFium.
    bool regionFromTiles(int page, int scaleK, QRect px, QImage& out) const;
    // DE 29/12 (nghiem thu v4): ghep ca trang tu o cache o ti le hien tai, ke ca trang da sua (rev>0).
    bool pageRegionFromTiles(int page, QImage& out) const;
    // DE 30/12 (muc 1): anh ca trang ve bang DUNG paint() (cung vung nhin, pixel thiet bi). False neu trang khong nam trong vung nhin.
    bool paintPageImage(int page, QImage& out) const;
    int pageCount() const { return m_sizes.size(); }   // ghep o da co, o thieu de trang

    int missingVisible() const;
    // DE 26/12 11h50 (quy tac 3): so o dang thay chua co trong cache ma KHONG nam trong m_queue, m_poolWait, m_flight.
    // Phai luon bang 0. Chi dung cho bai kiem.
    int orphanVisible() const;
    // DE 26/12 05h08 (A) theo trang: trang nay co o dang thay va khong con o nao thieu.
    bool pageVisibleComplete(int page) const;
    int renderedCount() const { return m_rendered.load(); }

    // A2 (DE 26/12): o trang rev 0 giao cho nhom tien trinh phu (ThumbWorkerPool) qua poolTileRequest.
    // Luong UI noi tin nhan vao pool roi goi onPoolTile / onPoolTileFailed. Luong ve van rut o khi pool day.
    void setPoolOn(bool on);
    void onPoolTile(quint64 token, QImage img);      // luong UI
    void onPoolTileFailed(quint64 token);            // luong UI
    void onPoolTileDropped(quint64 token);           // luong UI: pool da bo ô con trong hang doi (khong con ket qua)

signals:
    void updated(int page, QRect px);   // vung vua doi (rong = ca trang)
    void visibleReady();
    void thumbReady(int page, quint32 rev, QImage img);   // anh thu nho moi (rev = phien ban luc ve)
    void poolTileRequest(quint64 token, int page, int scaleK, QRect px, bool vis);
    void poolTileCancel(quint64 token);   // o khong con nhin thay: pool bo neu chua ve

private:
    struct Entry { QImage img; quint64 tick = 0; };
    struct RevInfo { quint32 parent = 0; QRectF dirty; };

    QSize pagePx(int page, int scaleK) const;
    QRect tileRect(const TileKey& k) const;
    int tileSide(int page, int scaleK) const;
    int sideOf(const TileKey& k) const { return k.side > 0 ? k.side : tileSide(k.page, k.scaleK); }
    quint32 canonicalRev(int page, quint32 rev, const QRectF& rectPt) const;
    TileKey keyFor(int page, int scaleK, quint32 rev, int col, int row) const;
    QVector<TileKey> tilesOf(const Area& a, int scaleK, quint32 rev) const;
    void rebuild();
    // DE 26/12 00h28 (muc B): ve san o mot nac zoom len/xuong cho vung dang thay, khi dung yen 300 ms.
    void prewarm();
    QTimer* m_idle = nullptr;
    HeavyFn m_heavy;
    bool heavyVisible() const;
    void promoteShown();
    void evictLocked();
    void run();
    void onTile(TileKey k);
    void emitThumb(const TileKey& k);   // UI thread: phat thumbReady neu anh da co trong cache va chua gui dung revision

    RenderFn m_render;
    QVector<int> m_thumbPages;          // trang dang thay trong cot thu nho
    int m_thumbW = 0;                   // chieu rong thu nho (px)
    QHash<int, qint64> m_thumbAsk;      // page -> moc ms xin ve (cho log [tvthumb])
    QHash<int, TileKey> m_thumbSent;    // page -> khoa thu nho da gui UI (UI thread)
    QSet<int> m_thumbExt;               // trang rev 0 dang do tien trinh phu ve (UI thread)
    // luong giao dien
    QVector<QSizeF> m_sizes;
    int m_scaleK = 0, m_dir = 0;
    QVector<Area> m_visible, m_ahead;
    QHash<int, quint32> m_rev, m_shown, m_lastRev;
    bool needBaseLocked(const TileKey& k, TileKey& base) const;   // CEO 30/12: o sau khi sua thieu anh cu ⇒ xin nen rev 0
    QHash<int, QHash<quint32, RevInfo>> m_tree;
    bool m_readyTold = false;
    bool m_gated = false;   // DE 26/12 01h12 (muc 4): o xem truoc bi giu lai cho toi khi o dang thay xong
    // DE 26/12 02h10 (muc 2): prewarm bi hoan vi con o dang thay thieu; xong thi dem lai 300 ms roi ve san.
    bool m_prewarmWanted = false;
    // chia se (m_mutex)
    mutable QMutex m_mutex;
    // DE 28/12 14h32 muc 1: chot quyet dinh nang/nhe cua trang o muc thu nho (0 chua, 1 nang, 2 nhe),
    // de co o khong doi cỡ giua cac lan sua (khoa cu van khop sau Ctrl+Z).
    mutable QMutex m_latchMutex;
    mutable QHash<int, int> m_heavyLatch;
    QWaitCondition m_wake;
    mutable QHash<TileKey, Entry> m_cache;
    // DE 26/12 12h45 (50 %): o du phong thu nho bang loc muot (khong de bilinear lam rang cua); khoa = o nguon, co gioi han so luong.
    mutable QHash<TileKey, QImage> m_small;
    mutable quint64 m_tick = 0;
    qint64 m_bytes = 0, m_budget = 256LL * 1024 * 1024;
    QVector<TileKey> m_queue;
    QSet<TileKey> m_wanted;
    QSet<TileKey> m_keep;      // DE 26/12 01h38 (muc 1): o 50 % ca trang dang thay; evictLocked khong duoc duoi
    QSize m_vpPx;              // DE 01h38 muc 1: khung nhin (pixel thiet bi) de tinh "vua trang" / "vua be ngang"
    void setKeepLocked();      // tinh lai m_keep tu m_visible (goi khi khoa dang giu)
    QSet<int> m_heavyNbr;      // DE 30/12 03h40 (luat 2): trang ke ngoai vung nhin nap > 1000 ms ⇒ trang nang, khong Start truoc
    QSet<TileKey> m_visKeys;   // DE 26/12 00h58 (muc 3): o dang thay (chi o nay moi duoc chiem cho tien trinh phu du tien trinh bi gioi han)
    TileKey m_flight;
    quint64 m_epoch = 0;
    // A2: o dang o tien trinh phu (token -> khoa), o pool da loi (lam o luong ve), co pool bat hay khong.
    QHash<quint64, TileKey> m_poolWait;
    QHash<quint64, qint64> m_poolT0;   // token -> luc giao pool (ms), de tu ve o dang thay qua kPoolVisMs
    QHash<quint64, TileKey> m_poolOrphan;   // o da bo khoi tam nhin nhung co the van ve xong (cat dem neu rev dung)
    QSet<TileKey> m_poolNo;
    quint64 m_poolSeq = 0;
    bool m_poolOn = false;
    std::atomic_bool m_cancel{false};
    bool m_stop = false;
    std::atomic_int m_rendered{0};
    std::thread m_thread;
};

} // namespace tr::ui
