#include "ThumbWorkerPool.h"
#include "core/WorkerJob.h"
#include "core/FileHolderRegistry.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QDebug>
#include <QtGlobal>
#include <QSharedMemory>
#include <QTimer>
#include <QDateTime>

#include <atomic>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace tr::core {

ThumbWorkerPool::ThumbWorkerPool(const QString& pdfPath, QObject* parent)
    : QObject(parent), m_pdfPath(pdfPath) {
    registerFileHolder(this, [this](const QString& p) {
        if (QFileInfo(m_pdfPath) == QFileInfo(p)) shutdown();
    });
    m_procs = procsFromEnv();
    m_slots.resize(m_procs);
    m_idle = new QTimer(this);
    m_idle->setSingleShot(true);
    m_idle->setInterval(kIdleMs);
    connect(m_idle, &QTimer::timeout, this, [this] {
        if (m_queue.isEmpty() && m_tileQueue.isEmpty() && runningCount() == 0) shutdown();
    });
}

ThumbWorkerPool::~ThumbWorkerPool() {
    unregisterFileHolder(this);
    shutdown();
}

int ThumbWorkerPool::runningCount() const {
    int n = 0;
    for (const Slot& s : m_slots) if (s.cur) ++n;
    return n;
}

QString ThumbWorkerPool::diskPath(int page, int w) const {
    const QFileInfo fi(m_pdfPath);
    const QString key = QStringLiteral("%1|%2|%3|%4|%5")
                            .arg(fi.absoluteFilePath())
                            .arg(fi.size())
                            .arg(fi.lastModified().toMSecsSinceEpoch())
                            .arg(page)
                            .arg(w);
    const QByteArray hash = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex();
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/thumbdisk");
    return dir + QLatin1Char('/') + QString::fromLatin1(hash) + QStringLiteral(".png");
}

bool ThumbWorkerPool::diskLoad(int page, int w, QImage& out) const {
    const QString p = diskPath(page, w);
    if (!QFileInfo::exists(p)) return false;
    out = QImage(p);
    return !out.isNull();
}

void ThumbWorkerPool::diskSave(int page, int w, const QImage& img) const {
    const QString p = diskPath(page, w);
    QDir().mkpath(QFileInfo(p).absolutePath());
    // Ghi qua tep tam roi doi ten: nua chung khong de lai tep hong.
    const QString tmp = p + QStringLiteral(".tmp");
    if (img.save(tmp, "PNG")) { QFile::remove(p); QFile::rename(tmp, p); }
    else QFile::remove(tmp);
}

void ThumbWorkerPool::request(int page, int w, int h, quint32 rev) {
    if (m_closing || page < 0 || w <= 0 || h <= 0) return;
    m_idle->stop();
    // DE 27/12 (loi 6): viec nap truoc (pre) va o (tile) cung trang KHONG phat thumbDone ⇒ khong duoc chan yeu cau thu nho.
    for (const Slot& s : m_slots) if (s.cur && s.cur->page == page && !s.cur->pre && !s.cur->tile) return;   // dang ve thu nho

    for (const Req& r : m_queue) if (r.page == page) return;                  // dang cho
    if (rev == 0 && !m_askMs.contains(page)) m_askMs.insert(page, QDateTime::currentMSecsSinceEpoch());
    // Dem dia dung: tra ngay (khong xep hang, khong mo tien trinh phu).
    if (rev == 0) {
        QImage hit;
        if (diskLoad(page, w, hit)) {
            if (qEnvironmentVariableIsSet("TR_TILE_DIAG"))
                qDebug().noquote() << "[thumbq] disk-hit page" << page << "ms" << QDateTime::currentMSecsSinceEpoch();
            QTimer::singleShot(0, this, [this, page, rev, hit] { reportMs(page); emit thumbDone(page, rev, hit); });
            return;
        }
    }
    m_queue.append(Req{page, w, h, rev});
    if (qEnvironmentVariableIsSet("TR_TILE_DIAG"))
        qDebug().noquote() << "[thumbq] enqueue page" << page << "rev" << rev << "ms" << QDateTime::currentMSecsSinceEpoch()
                           << "qThumb" << m_queue.size() << "qTile" << m_tileQueue.size() << "busy" << runningCount();
    dispatch();
}

void ThumbWorkerPool::requestTile(int page, int scaleK, QRect px, quint64 token, bool vis) {
    if (m_closing || page < 0 || scaleK <= 0 || px.isEmpty()) return;
    m_idle->stop();
    for (const Req& r : m_tileQueue) if (r.token == token) return;
    for (const Slot& s : m_slots) if (s.cur && s.cur->tile && s.cur->token == token) return;
    m_tileQueue.append(Req{page, px.width(), px.height(), 0, true, scaleK, px.x(), px.y(), token, false, vis});
    dispatch();
}

bool ThumbWorkerPool::cancelTile(quint64 token) {
    for (auto it = m_tileQueue.begin(); it != m_tileQueue.end(); ++it) {
        if (it->token != token) continue;
        m_tileQueue.erase(it);
        return true;
    }
    return false;
}

QVector<quint64> ThumbWorkerPool::dropPrewarm() {
    QVector<quint64> out;
    for (auto it = m_tileQueue.begin(); it != m_tileQueue.end();) {
        if (!it->vis) { out.append(it->token); it = m_tileQueue.erase(it); }
        else ++it;
    }
    return out;
}

void ThumbWorkerPool::clearPending() {
    m_queue.clear();
    m_tileQueue.clear();
    armIdle();
}

// DE 26/12 (gioi han RAM): cong WorkingSet cac tien trinh phu. Vuot kRamLimit ⇒ giam ghim con kPinProcs-1.
void ThumbWorkerPool::refreshPins() {
    qint64 total = 0;
#ifdef _WIN32
    for (const Slot& s : m_slots) {
        if (!s.proc || s.proc->state() == QProcess::NotRunning) continue;
        HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, static_cast<DWORD>(s.proc->processId()));
        if (!h) continue;
        PROCESS_MEMORY_COUNTERS pmc{};
        pmc.cb = sizeof pmc;
        if (K32GetProcessMemoryInfo(h, &pmc, sizeof pmc)) total += static_cast<qint64>(pmc.WorkingSetSize);
        CloseHandle(h);
    }
#endif
    const int next = qMin(m_procs, total > kRamLimit ? kPinProcs - 1 : kPinProcs);
    if (next != m_pins) qInfo() << "[pool] ram" << (total / (1024 * 1024)) << "MB -> ghim" << next;
    m_pins = next;
}

void ThumbWorkerPool::setFocusPage(int page) {
    if (page == m_focus) return;
    m_focus = page;
    refreshPins();
    // Viec nap truoc cua trang cu khong con dung: bo.
    for (int i = m_tileQueue.size() - 1; i >= 0; --i) if (m_tileQueue[i].pre && m_tileQueue[i].page != page) m_tileQueue.removeAt(i);
    for (int i = m_queue.size() - 1; i >= 0; --i) if (m_queue[i].pre && m_queue[i].page != page) m_queue.removeAt(i);
    prefetchPage(page);
    dispatch();
}

void ThumbWorkerPool::prefetchPage(int page) {
    if (m_closing || page < 0) return;
    m_idle->stop();
    for (const Req& r : m_tileQueue) if (r.pre && r.page == page) return;   // da xep
    // Chua biet trang nang hay khong: 1 viec (onLine them viec neu nang). Trang nhe: khong nap. Trang nang: kPinProcs viec.
    const int h = m_heavy.value(page, -1);
    if (h >= 0 && h <= kHeavyObj) return;
    const int n = h > kHeavyObj ? m_pins : 1;
    for (int k = 0; k < n; ++k) m_tileQueue.append(Req{page, 0, 0, 0, false, 0, 0, 0, 0, true});
    dispatch();
}

bool ThumbWorkerPool::heavyFocus() const {
    return m_focus >= 0 && m_heavy.value(m_focus, 0) > kHeavyObj;
}

bool ThumbWorkerPool::slotAccepts(int page, int slot, bool vis) const {
    if (m_focus < 0) return true;
    const bool pinned = slot < m_pins;
    // Trang nang (>kHeavyObj): ghim chi trang tieu diem; tien trinh khac khong nhan trang tieu diem.
    if (heavyFocus()) return pinned ? page == m_focus : page != m_focus;
    // Trang nhe: tien trinh ghim khong nap trang khac, tru o dang thay.
    return !pinned || page == m_focus || vis;
}

void ThumbWorkerPool::shutdown() {
    m_closing = true;
    m_queue.clear();
    m_tileQueue.clear();
    m_idle->stop();
    for (Slot& s : m_slots) killSlot(s);
    m_closing = false;
}

void ThumbWorkerPool::dispatch() {
    // DE 26/12 06h12 (muc 3): do lai RAM toi da 1 lan/giay (truoc day chi do khi doi trang tieu diem ⇒ khi zoom khong doi trang, chot 2,5 GB khong bao gio chay).
    if (!m_ramClock.isValid() || m_ramClock.elapsed() >= 1000) { m_ramClock.restart(); refreshPins(); }
    // DE 26/12 (muc 1): ghim trang nang. Trang tieu diem nang (>kHeavyObj vat): kPinProcs tien trinh dau
    // chi nhan viec cua trang do; cac tien trinh con lai khong nhan viec cua trang do. Trang nhe: khong ghim.
    // Trong moi nhom, viec cung trang tien trinh dang giu uu tien (tranh nap lai), ô truoc anh thu nho.
    // DE 26/12 (muc 4, RAM): quy tac nhan viec cua tien trinh ghim nam trong slotAccepts.
    auto pick = [&](int k, bool affinity, QVector<Req>*& from) -> int {
        const Slot& c = m_slots[k];
        // DE 26/12 00h58 (muc 3): o xem truoc chi duoc giu toi da kProcs-kVisReserve tien trinh; con lai cho o dang thay.
        int nonVisBusy = 0;
        for (const Slot& x : m_slots) if (x.cur && x.cur->tile && !x.cur->vis) ++nonVisBusy;
        const bool capNonVis = nonVisBusy >= m_procs - kVisReserve;
        for (QVector<Req>* q : {&m_tileQueue, &m_queue}) {
            for (int j = 0; j < q->size(); ++j) {
                const Req& r = (*q)[j];
                if (affinity && r.page != c.page) continue;
                if (capNonVis && r.tile && !r.vis) continue;
                // DE 01h38 muc 1: slot cuoi (tien trinh "thu 5/6") danh rieng cho o ve san khong dang thay.
                if (r.tile && !r.vis && k != prewarmSlot()) continue;
                // DE 26/12 02h18 (muc 2): ve san khong bao gio chiem tien trinh GHIM.
                if (r.tile && !r.vis && k < m_pins) continue;
                // DE 26/12 02h18 (muc 2): viec khong dang thay (nap truoc, anh thu nho, ve san) toi da kPinProcs-kPinFree
                // tien trinh ghim dong thoi; con lai luon ranh cho o dang thay.
                const bool visibleJob = r.tile && r.vis;
                if (!visibleJob && k < m_pins) {
                    int pinnedNonVis = 0;
                    for (int q = 0; q < m_pins; ++q) {
                        const Slot& x = m_slots[q];
                        if (x.cur && !(x.cur->tile && x.cur->vis)) ++pinnedNonVis;
                    }
                    if (pinnedNonVis >= m_pins - kPinFree) continue;
                }
                if (!slotAccepts(r.page, k, visibleJob)) continue;
                from = q;
                return j;
            }
        }
        return -1;
    };
    for (int i = 0; i < m_slots.size(); ++i) {
        Slot& s = m_slots[i];
        if (s.cur) continue;
        QVector<Req>* from = nullptr;
        int j = pick(i, true, from);
        if (j < 0) j = pick(i, false, from);
        if (j < 0) continue;
        if (!s.proc) startSlot(s);
        if (!s.proc || s.proc->state() == QProcess::NotRunning) continue;
        const Req r = from->takeAt(j);
        if (qEnvironmentVariableIsSet("TR_TILE_DIAG") && !r.tile)
            qDebug().noquote() << "[thumbq] dispatch page" << r.page << "slot" << i << "ms" << QDateTime::currentMSecsSinceEpoch()
                               << "qThumb" << m_queue.size() << "qTile" << m_tileQueue.size();
        s.page = r.page;
        static std::atomic<unsigned> seqKey{0};
        s.key = QStringLiteral("TR-TH-%1-%2")
                    .arg(QCoreApplication::applicationPid()).arg(++seqKey);
        s.seq = ++m_seq;
        s.cur = r;
        s.t0 = QDateTime::currentMSecsSinceEpoch();
        if (r.pre)
            s.proc->write(QStringLiteral("P %1\n").arg(r.page).toLatin1());
        else if (r.tile)
            s.proc->write(QStringLiteral("T %1 %2 %3 %4 %5 %6 %7\n")
                              .arg(r.page).arg(r.scaleK).arg(r.x).arg(r.y).arg(r.w).arg(r.h).arg(s.key).toLatin1());
        else
            s.proc->write(QStringLiteral("%1 %2 %3 0 %4\n")
                              .arg(r.page).arg(r.w).arg(r.h).arg(s.key).toLatin1());
        // Tran thoi gian cho mot viec: treo ⇒ giet tien trinh; nhanh finished bao loi cho viec do.
        const int idx = i;
        const int seq = s.seq;
        QTimer::singleShot(kJobMs, this, [this, idx, seq] {
            if (idx < m_slots.size() && m_slots[idx].cur && m_slots[idx].seq == seq && m_slots[idx].proc)
                m_slots[idx].proc->kill();
        });
    }
}

void ThumbWorkerPool::startSlot(Slot& s) {
    // Vi tri slot co dinh trong QVector; lambda bat chi muc (index) de khong giu con tro dang doi.
    const int idx = int(&s - m_slots.constData());
    auto* proc = new QProcess(this);
    proc->setProgram(QCoreApplication::applicationFilePath());
    proc->setArguments({QStringLiteral("--render-worker-serve"), m_pdfPath});
    connect(proc, &QProcess::readyReadStandardOutput, this, [this, idx, proc] {
        if (idx >= m_slots.size() || m_slots[idx].proc != proc) return;
        Slot& sl = m_slots[idx];
        sl.buf.append(proc->readAllStandardOutput());
        int nl = -1;
        while ((nl = sl.buf.indexOf('\n')) >= 0) {
            const QByteArray line = sl.buf.left(nl);
            sl.buf.remove(0, nl + 1);
            onLine(m_slots[idx], line);
            if (idx >= m_slots.size() || m_slots[idx].proc != proc) return;
        }
    });
    connect(proc, &QProcess::finished, this, [this, idx, proc](int, QProcess::ExitStatus) {
        proc->deleteLater();
        if (idx >= m_slots.size() || m_slots[idx].proc != proc) return;
        Slot& sl = m_slots[idx];
        sl.proc = nullptr;
        sl.page = -1;
        sl.buf.clear();
        // Tien trinh chet giua viec: viec do bao loi (ben goi ve tien trinh chinh).
        if (sl.cur) finishCur(sl, false, {});
        if (!m_closing) dispatch();
    });
    proc->start();
    trJobAttachWorker(proc);   // DE 26/12 01h52 muc 1: app chet ⇒ tien trinh phu chet theo
    s.proc = proc;
    s.buf.clear();
}

void ThumbWorkerPool::onLine(Slot& s, const QByteArray& line) {
    if (!s.cur) return;
    // DE 26/12 (muc 2): viec nap truoc: "PD <trang> heavy=N" — khong ve, khong anh. Nang ⇒ them viec de du kPinProcs ban.
    if (s.cur->pre) {
        const Req r = *s.cur;
        s.cur.reset();
        if (line.startsWith("PD ")) {
            m_worked = true;
            const int h = line.indexOf("heavy=");
            const int n = h >= 0 ? line.mid(h + 6).trimmed().toInt() : 0;
            m_heavy.insert(r.page, n);
            if (n > kHeavyObj && r.page == m_focus)
                for (int k = 1; k < m_pins; ++k) m_tileQueue.append(Req{r.page, 0, 0, 0, false, 0, 0, 0, 0, true});
        }
        dispatch();
        armIdle();
        return;
    }
    const bool ok = line.startsWith("OK ");
    // DE 26/12 (muc 1): "heavy=N" trong dong OK ⇒ so vat cua trang (tra ca viec o va thu nho).
    if (ok) {
        const int h = line.indexOf("heavy=");
        if (h >= 0) m_heavy.insert(s.cur->page, line.mid(h + 6).trimmed().toInt());
    }
    QImage img;
    if (ok) {
        QSharedMemory shm(s.key);
        const Req r = *s.cur;
        if (shm.attach(QSharedMemory::ReadOnly) && shm.size() >= r.w * r.h * 4)
            img = QImage(static_cast<const uchar*>(shm.constData()), r.w, r.h, r.w * 4,
                         r.tile ? QImage::Format_RGB32 : QImage::Format_ARGB32).copy();
        shm.detach();
    }
    finishCur(s, ok && !img.isNull(), img);
}

void ThumbWorkerPool::finishCur(Slot& s, bool ok, QImage img) {
    if (!s.cur) return;
    const Req r = *s.cur;
    const qint64 spent = QDateTime::currentMSecsSinceEpoch() - s.t0;
    s.cur.reset();
    if (r.tile) qDebug().noquote() << "[pooltile] page" << r.page << "scaleK" << r.scaleK << "px" << r.w << "x" << r.h
                                   << "ms" << spent << "ok" << ok;
    if (r.tile) {
        if (ok) { m_worked = true; emit tileDone(r.token, std::move(img), r.page, m_heavy.value(r.page, -1)); }
        else emit tileFailed(r.token);
        dispatch();
        armIdle();
        return;
    }
    // DE 27/12 (loi 6, chan doan, khong doi hanh vi): thoi gian tu luc dispatch den khi thu nho xong.
    if (!r.tile && qEnvironmentVariableIsSet("TR_TILE_DIAG"))
        qDebug().noquote() << "[thumbdone] page" << r.page << "rev" << r.rev << "spentMs" << spent << "ok" << ok
                           << "ms" << QDateTime::currentMSecsSinceEpoch();
    if (ok) {
        m_worked = true;
        if (r.rev == 0) { diskSave(r.page, r.w, img); reportMs(r.page); }
        emit thumbDone(r.page, r.rev, std::move(img));
    }
    else emit thumbFailed(r.page, r.rev);
    dispatch();
    armIdle();
}

void ThumbWorkerPool::reportMs(int page) {
    const auto it = m_askMs.constFind(page);
    if (it == m_askMs.cend()) return;
    const qint64 ask = it.value();
    m_askMs.erase(it);
    qDebug().noquote() << "[tvthumb] page" << page << "ms" << (QDateTime::currentMSecsSinceEpoch() - ask) << "tuLucXin" << ask;
}

void ThumbWorkerPool::armIdle() {
    if (m_queue.isEmpty() && m_tileQueue.isEmpty() && runningCount() == 0) m_idle->start(heavyFocus() ? kIdleHeavyMs : kIdleMs);
}

void ThumbWorkerPool::killSlot(Slot& s) {
    QProcess* proc = s.proc;
    s.proc = nullptr;
    s.page = -1;
    s.cur.reset();
    s.buf.clear();
    if (!proc) return;
    disconnect(proc, nullptr, this, nullptr);
    if (proc->state() != QProcess::NotRunning) {
        proc->kill();
        proc->waitForFinished(300);   // ngan tien trinh xac: khong de sot (dong tep thi thoat ngay)
    }
    proc->deleteLater();
}

} // namespace tr::core

