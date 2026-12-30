// DE 25/12 22h50 (m1): ảnh thu nhỏ trang CHƯA sửa (rev 0) vẽ ở 3 tiến trình phụ
// (torreader.exe --render-worker-serve <pdf>), hàng việc chung, ai rảnh lấy trước.
// Tiến trình phụ chạy ưu tiên THƯỜNG (đo 25/12: BelowNormal chậm gấp 4); hết việc 10 s thì thoát; shutdown() giết ngay (đóng tệp).
// Đo thu1.pdf, TR_TILEVIEW=1, xoá thumbdisk trước mỗi lượt, lần đầu [tvthumb] ms (trang: 0-5 ≤0,8 s):
//   lượt1 p1 3057 p9 5308 p10 2127 | lượt2 p1 3036 p9 5758 p10 2217 | lượt3 p1 2992 p9 5228 p10 2103
//   chuan4 dn25a: DAT (xoá 223 điểm, hoàn tác 0). CHƯA ĐẠT ≤2 s cho p1, p9, p10.
#pragma once

#include <QObject>
#include <QImage>
#include <QElapsedTimer>
#include <QProcess>
#include <QString>
#include <QVector>
#include <QHash>
#include <QRect>
#include <QtCore/qglobal.h>
#include <QProcessEnvironment>
#include <optional>

class QTimer;

namespace tr::core {

class ThumbWorkerPool : public QObject {
    Q_OBJECT
public:
    // So tien trinh phu: mac dinh 10 (DE 26/12 21h45 muc 1); TR_POOL_PROCS=2..10 chinh khi chay (de do 3 va 6 tien trinh, DE 26/12 00h28 muc 4).
    static constexpr int kProcsMax = 10;
    // Nguon duy nhat so tien trinh (TR_POOL_PROCS, qBound 2..kProcsMax; mac dinh kProcsMax). TileView dung cung ham.
    static int procsFromEnv() {
        bool okN = false;
        const int envN = QProcessEnvironment::systemEnvironment().value(QStringLiteral("TR_POOL_PROCS")).toInt(&okN);
        return okN ? qBound(2, envN, kProcsMax) : kProcsMax;
    }
    static constexpr int kIdleMs = 10000;     // het viec 10 s thi thoat
    static constexpr int kIdleHeavyMs = 120000;  // dang xem trang nang: giu tien trinh 2 phut (nap lai mat 1,3 s)
    static constexpr int kJobMs = 20000;      // tran thoi gian cho MOT viec

    explicit ThumbWorkerPool(const QString& pdfPath, QObject* parent = nullptr);
    ~ThumbWorkerPool() override;

    // Xin ảnh thu nhỏ trang `page` cỡ w×h (pixel). Trùng trang đang chờ/đang vẽ ⇒ bỏ qua.
    void request(int page, int w, int h, quint32 rev);
    // Vùng nhìn đổi: bỏ việc CHỜ (việc đang vẽ giữ nguyên).
    void clearPending();
    // DE A2: xin MOT o TileView (px may, scaleK = ti le x 10000) qua tien trinh phu. Uu tien truoc thu nho.
    // token do ben goi cap; ket qua qua tileDone/tileFailed. clearPending() bo ca hang o chua ve.
    void requestTile(int page, int scaleK, QRect px, quint64 token, bool vis = true);
    // A3: bo o chua ve theo token. true = da bo khoi hang doi (se khong co ket qua); false = dang ve hoac khong co.
    bool cancelTile(quint64 token);
    // DE 26/12 11h50 (b): doi zoom ⇒ bo moi viec ve SAN (khong dang thay) trong hang doi; tra ve cac token da bo.
    QVector<quint64> dropPrewarm();
    // Giết mọi tiến trình phụ và xoá hàng việc (đóng tệp / thoát).
    void shutdown();

    int pendingCount() const { return m_queue.size(); }
    // Da tung tra ve mot anh thanh cong: loi sau do chi la loi cua mot viec, khong phai tai lieu.
    bool hasWorked() const { return m_worked; }
    int runningCount() const;

    // DE 26/12 (muc 1): trang dang xem. Trang co > kHeavyObj vat ⇒ kPinProcs tien trinh dau chi lam viec cua
    // trang do; tien trinh con lai khong nhan viec cua trang do. Trang nhe: khong ghim.
    void setFocusPage(int page);
    // DE 26/12 04h30 muc 1(c): doc de kiem o ve san cua trang ke khong doi trang uu tien.
    int focusPage() const { return m_focus; }
    // DE 26/12 (muc 4, RAM): tien trinh GHIM khong nhan viec trang khac, tru o dang thay (vis).
    // Trang nang: ghim chi lam trang tieu diem; trang nhe: ghim chi lam trang tieu diem hoac o dang thay.
    bool slotAccepts(int page, int slot, bool vis) const;
    // DE 26/12 (muc 2): nap truoc trang (lenh P). Trang nang: xep kPinProcs viec, moi tien trinh ghim mot ban.
    void prefetchPage(int page);
    static constexpr int kPinProcs = 4;
    // DE 26/12 02h18 (muc 2): toi thieu kPinFree tien trinh ghim luon ranh cho o dang thay.
    static constexpr int kPinFree = 3;
    // DE 26/12 00h58 (muc 3): o xem truoc (khong dang thay) chi duoc chiem toi da kProcs-kVisReserve tien trinh; kVisReserve = 2 cho o dang thay.
    static constexpr int kVisReserve = 2;
    // DE 01h38 muc 1: slot kProcs-1 danh rieng cho o ve san (vis=false); o dang thay va anh thu nho khong dung slot nay cho o ve san.
    int prewarmSlot() const { return m_procs - 1; }
    // DE 26/12 (gioi han RAM): tong WorkingSet cac tien trinh phu > 2,5 GB ⇒ ghim giam con kPinProcs-1.
    static constexpr qint64 kRamLimit = 2500LL * 1024 * 1024;
    int pins() const { return m_pins; }
    static constexpr int kHeavyObj = 100000;

signals:
    void thumbDone(int page, quint32 rev, QImage img);
    void thumbFailed(int page, quint32 rev);
    // heavy = so object cua trang (tu dong OK "heavy=N"; -1 = chua biet). Bên chính dùng để gọi setPageObjectCount.
    void tileDone(quint64 token, QImage img, int page, int heavy);
    void tileFailed(quint64 token);

private:
    // tile=true: viec o TileView (scaleK, x, y, token); nguoc lai la anh thu nho (page, w, h, rev).
    // pre=true: chi nap trang (lenh "P"), khong ve; tra "PD ... heavy=N" de biet trang nang.
    struct Req { int page; int w; int h; quint32 rev; bool tile = false; int scaleK = 0; int x = 0; int y = 0; quint64 token = 0; bool pre = false; bool vis = true; };
    struct Slot {
        QProcess* proc = nullptr;
        QByteArray buf;
        std::optional<Req> cur;
        QString key;
        int seq = 0;   // so viec: watchdog chi giet khi con dung viec do
        int page = -1; // trang tien trinh phu dang giu mo (A4: uu tien ô cung trang)
        qint64 t0 = 0; // thoi diem giao viec (log [pooltile])
    };

    void dispatch();
    bool heavyFocus() const;
    // DE 25/12 22h50 (m2): dem dia. Khoa = duong tep + co + gio sua + trang + bo rong (rev 0 = tep tren dia).
    QString diskPath(int page, int w) const;
    bool diskLoad(int page, int w, QImage& out) const;
    void diskSave(int page, int w, const QImage& img) const;
    void startSlot(Slot& s);
    void onLine(Slot& s, const QByteArray& line);
    void finishCur(Slot& s, bool ok, QImage img);
    void armIdle();
    void killSlot(Slot& s);

    QString m_pdfPath;
    int m_procs = kProcsMax;
    QVector<Slot> m_slots;
    void reportMs(int page);
    QVector<Req> m_queue;
    QVector<Req> m_tileQueue;
    QHash<int, qint64> m_askMs;   // page -> thoi diem xin (ms epoch), do [tvthumb]
    QHash<int, int> m_heavy;      // page -> so vat (tu dong OK "heavy=N")
    int m_focus = -1;             // trang dang xem (setFocusPage)
    QElapsedTimer m_ramClock;     // DE 06h12: giau do RAM trong dispatch (1 lan/giay)
    int m_pins = 4;               // so tien trinh ghim hien tai (kPinProcs, hoac kPinProcs-1 khi RAM > kRamLimit)
    void refreshPins();           // do RAM tong tien trinh phu, cap nhat m_pins
    QTimer* m_idle = nullptr;
    int m_seq = 0;
    bool m_closing = false;
    bool m_worked = false;
};

} // namespace tr::core
