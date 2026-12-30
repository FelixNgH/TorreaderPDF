#pragma once

#include <QObject>
#include <QProcess>
#include <QString>
#include <QList>
#include <QSet>

namespace tr::core {

// DE 21/12 (chan doan, chi khi TR_TILE_DIAG): thong ke o KHAN — thoi gian xep hang (queueMs) va ve (drawMs).
// Chi goi tu luong GUI (tin hieu QProcess). Probe doc bang pyramidTileWaitSummary().
void pyramidTileWaitRecord(qint64 queueMs, qint64 drawMs);
void pyramidTileWaitReset();
QString pyramidTileWaitSummary();

// DE 22/12 (15h45): client cua tien trinh SONG --tile-server. DE 21/12 04h45 (cache trong): nhieu lan
// (lanes, mac dinh 3) moi lane la MOT tien trinh --tile-server (PDFium rieng, KHONG dung s_pdfiumMutex
// cua UI). Hang doi DUNG CHUNG: yeu cau vung nhin/luoi duoc tach thanh TUNG O, xep theo thu tu tu TAM
// hinh chu nhat ra ngoai; lane ranh lay o tiep theo. Khong chan UI: moi o xong phat tilesReady.
class PyramidTileClient : public QObject {
    Q_OBJECT
public:
    PyramidTileClient(const QString& exe, const QString& pdfPath, const QString& outDir,
                      const QString& md5, QObject* parent = nullptr);
    ~PyramidTileClient() override;

    // Xep yeu cau: o (c0..c1, r0..r1) cua muc dpi tren trang page. Bo qua neu da failed.
    // (c0 = -1 danh dau yeu cau warm, dpi = 0.)
    void request(int page, int dpi, int c0, int r0, int c1, int r1);
    // DE 20/12 16h58: o VUNG NHIN cua trang nang — chen len dau hang doi (sau yeu cau dang gui). Chi huy
    // yeu cau uu tien cu cung trang (zoom/cuon doi), KHONG huy luoi thuong.
    void requestUrgent(int page, int dpi, int c0, int r0, int c1, int r1);
    // DE 21/12 (muc 1): nap am trang (LRU tien trinh) ngay luc mo tep, khong ve o. Tien trinh bao CNT ⇒ objectCounted;
    // xong thi phat warmDone (khong phai tilesReady). Moi lane nap trang rieng (chay song song).
    void warmPage(int page);
    bool isFailed() const { return m_failed; }
    // DE 21/12 (muc 2): co tien trinh tile-server nao dang song (moi tep). UI bo prefetch nap trang de khong giu s_pdfiumMutex.
    static bool anyLive();
    // DE 20/12 16h45: khong chay tile-server va --count-objects SONG SONG cung mot tep. Hai thao tac
    // dang ky duoi cung mot khoa: tryBeginCount that bai neu tile-server dang song; tile-server
    // (startOrPump) cho khi het dem roi moi khoi dong.
    static bool tryBeginCount(const QString& pdfPath);
    static void endCount(const QString& pdfPath);
    // So yeu cau chua xong: cho trong hang doi + dang xu ly o cac lane.
    int pending() const;

signals:
    void tilesReady(int page, int dpi, bool urgent);
    void warmDone(int page);
    // DE 21/12 (muc 1): kich thuoc trang (pt 72) do tien trinh tile-server bao khi warm.
    void pageSized(int page, double wPts, double hPts);
    // DE 20/12 16h58: tien trinh bao so doi tuong trang vua nap ("CNT page n").
    void objectCounted(int page, int count);
    void failed(const QString& why);

private:
    struct Req { int page, dpi, c0, r0, c1, r1; bool urgent = false; qint64 enqMs = 0; };   // enqMs: luc xep hang (chan doan)
    // Mot tien trinh --tile-server (lane). Chi xu ly MOT yeu cau tai mot thoi diem.
    struct Lane {
        QProcess* proc = nullptr;
        bool ready = false;   // da nhan READY
        bool busy = false;    // dang cho tra loi cho cur
        Req cur{};
        bool cancelSent = false;     // DE 22/12: gui "X" trong job nay (o khan can lane); xep lai o chua ve
        bool cancelPending = false;  // gui "X" chua co "XOK": lane chua nhan viec moi (tranh nhiem job sau)
        QList<Req> group;        // DE 22/12: cac o gop vao cur (cung hang, lien tiep) — moi o mo khoa khi OK
        qint64 dispatchMs = 0;   // DE 21/12: luc giao o cho lane (chan doan cho hang / ve)
        QByteArray buf;
    };
    void enqueueTiles(int page, int dpi, int c0, int r0, int c1, int r1, bool urgent);
    void pump();
    void startOrPump();
    void releaseLive();
    void onReadyRead(Lane* ln);
    void fail(const QString& why);

    QString m_exe, m_pdf, m_outDir, m_md5;
    QList<Req> m_queue;
    QList<Lane*> m_lanes;
    QSet<QString> m_keys;        // o da xep hang hoac dang ve (khoa page|dpi|col|row): khong xep trung
    bool m_failed = false;
    bool m_registered = false;   // da dang ky tile-server song (go khi huy/loi)
    bool m_startWait = false;    // dang cho het dem roi moi khoi dong tien trinh
};

} // namespace tr::core
