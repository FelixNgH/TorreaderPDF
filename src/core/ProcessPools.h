#pragma once
// DE 22/12 muc 1: pool song suot tien trinh.
// Pool `static QThreadPool x;` bi huy trong static destruction SAU main() trong khi worker
// (expiry -1 ⇒ luon song) va viec dang chay con tren pool ⇒ worker dung doi tuong da huy
// (crash 0xC0000005 trong Qt6Core, QThreadPool; dump 22/12 08:41:59, 2 luong worker).
// Cach sua: pool duoc cap phat MOT lan, KHONG bao gio huy (worker chet cung tien trinh), va
// duoc dang ky de main() chờ viec dang chay TRUOC khi object cua app bi huy.
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QThreadPool>

namespace tr::core {

inline QMutex& processPoolsMutex() { static QMutex m; return m; }
inline QList<QThreadPool*>& processPools() { static auto* l = new QList<QThreadPool*>; return *l; }

// Dang ky pool da cap phat bang `new` (KHONG delete). Goi mot lan khi tao.
inline void registerProcessPool(QThreadPool* p) {
    QMutexLocker lk(&processPoolsMutex());
    processPools().append(p);
}

// Cho viec dang chay trong moi pool dang ky (co han msPerPool). Goi tren luong UI khi thoat,
// TRUOC khi cac object cua app bi huy; khong xoa pool.
inline void drainProcessPools(int msPerPool) {
    QList<QThreadPool*> snapshot;
    { QMutexLocker lk(&processPoolsMutex()); snapshot = processPools(); }
    for (QThreadPool* p : snapshot) p->waitForDone(msPerPool);
}

}  // namespace tr::core
