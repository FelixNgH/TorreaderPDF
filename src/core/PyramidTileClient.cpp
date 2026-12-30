#include "core/PyramidTileClient.h"
#include "core/TileCachePyramid.h"
#include "core/WorkerJob.h"   // DE 26/12 01h52 muc 1

#include <QByteArray>
#include <algorithm>
#include <QDateTime>
#include <QtGlobal>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QTimer>

#include <algorithm>

namespace tr::core {

namespace {
QList<qint64> g_waitQueue, g_waitDraw;   // DE 21/12: chi doc/ghi tu luong GUI
}

void pyramidTileWaitRecord(qint64 queueMs, qint64 drawMs) {
    g_waitQueue.append(queueMs);
    g_waitDraw.append(drawMs);
}

void pyramidTileWaitReset() {
    g_waitQueue.clear();
    g_waitDraw.clear();
}

static QString pctLine(QList<qint64> v) {
    if (v.isEmpty()) return QStringLiteral("n=0");
    std::sort(v.begin(), v.end());
    auto at = [&](double p) { return v.at(qBound(0, int(p * (v.size() - 1) + 0.5), int(v.size()) - 1)); };
    return QStringLiteral("n=%1 p50=%2 p90=%3 max=%4").arg(v.size()).arg(at(0.5)).arg(at(0.9)).arg(v.last());
}

QString pyramidTileWaitSummary() {
    return QStringLiteral("ZS tilewait queue[%1] draw[%2]").arg(pctLine(g_waitQueue), pctLine(g_waitDraw));
}


namespace {
// Trang thai theo tep, bao ve boi mot khoa: so tien trinh tile-server song / so tien trinh dem dang chay.
QMutex& regMx() { static QMutex m; return m; }
QMap<QString, int>& liveMap() { static QMap<QString, int> m; return m; }
QMap<QString, int>& countMap() { static QMap<QString, int> m; return m; }

// DE 21/12 04h45: so tien trinh --tile-server song song cho MOT tep (2–4).
constexpr int kLanes = 3;

bool tryBeginTileServer(const QString& pdf) {
    QMutexLocker lk(&regMx());
    if (countMap().value(pdf, 0) > 0) return false;   // dang dem object: cho
    ++liveMap()[pdf];
    return true;
}
void endTileServer(const QString& pdf) {
    QMutexLocker lk(&regMx());
    auto it = liveMap().find(pdf);
    if (it == liveMap().end()) return;
    if (--(*it) <= 0) liveMap().erase(it);
}

QString tileKey(int page, int dpi, int c, int r) {
    return QStringLiteral("%1|%2|%3|%4").arg(page).arg(dpi).arg(c).arg(r);
}
}

bool PyramidTileClient::anyLive() {
    QMutexLocker lk(&regMx());
    return !liveMap().isEmpty();
}

bool PyramidTileClient::tryBeginCount(const QString& pdfPath) {
    QMutexLocker lk(&regMx());
    if (liveMap().value(pdfPath, 0) > 0) return false;   // tile-server dang song cho tep nay
    ++countMap()[pdfPath];
    return true;
}

void PyramidTileClient::endCount(const QString& pdfPath) {
    QMutexLocker lk(&regMx());
    auto it = countMap().find(pdfPath);
    if (it == countMap().end()) return;
    if (--(*it) <= 0) countMap().erase(it);
}

PyramidTileClient::PyramidTileClient(const QString& exe, const QString& pdfPath, const QString& outDir,
                                     const QString& md5, QObject* parent)
    : QObject(parent), m_exe(exe), m_pdf(pdfPath), m_outDir(outDir), m_md5(md5) {}

void PyramidTileClient::releaseLive() {
    if (!m_registered) return;
    m_registered = false;
    endTileServer(m_pdf);
}

PyramidTileClient::~PyramidTileClient() {
    releaseLive();
    m_failed = true;   // tat tien trinh khong duoc phat tin hieu failed khi dang huy
    // DE 21/12 (muc 2): huy KHONG cho tien trinh thoat tren luong UI (waitForFinished 0,5–1,5 s moi lane
    // = khung UI 11,5 s, DeferredDelete). Ngat moi ket noi, gui QUIT, tien trinh tu thoat; QProcess tu xoa
    // khi ket thuc, kill sau 1,5 s neu van song.
    for (Lane* ln : m_lanes) {
        if (ln->proc) {
            QProcess* p = ln->proc;
            QObject::disconnect(p, nullptr, nullptr, nullptr);
            if (p->state() != QProcess::NotRunning) {
                p->write("QUIT\n");
                p->closeWriteChannel();
                p->setParent(nullptr);
                QObject::connect(p, &QProcess::finished, p, &QObject::deleteLater);
                QTimer::singleShot(1500, p, [p]() {
                    if (p->state() != QProcess::NotRunning) p->kill();
                });
            } else {
                delete p;
            }
        }
        delete ln;
    }
    m_lanes.clear();
}

int PyramidTileClient::pending() const {
    int busy = 0;
    for (const Lane* ln : m_lanes) if (ln->busy) ++busy;
    return m_queue.size() + busy;
}

// Tach yeu cau vung/luoi thanh tung o. Mo rong hinh chu nhat: o TRUNG TAM truoc, ra ngoai sau.
// O da co tren dia hoac dang xep/dang ve ⇒ bo qua (khong nap trang chi de biet).
void PyramidTileClient::enqueueTiles(int page, int dpi, int c0, int r0, int c1, int r1, bool urgent) {
    if (m_failed || m_md5.isEmpty() || dpi <= 0 || c0 > c1 || r0 > r1) return;
    // DE 22/12 (chan doan o dau tien): o KHAN xep luc lane chua san sang / dang nap trang ⇒ ghi trang thai luc xep.
    static const bool kReqDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
    if (kReqDiag && urgent) {
        int ready = 0, busy = 0, busyUrgent = 0;
        for (Lane* ln : m_lanes) { if (ln->ready) ++ready; if (ln->busy) { ++busy; if (ln->cur.urgent) ++busyUrgent; } }
        int qUrgent = 0;
        for (const Req& q : m_queue) if (q.urgent) ++qUrgent;
        // DE 21/12 05h50 (chan doan preemption): bao nhieu lane dang ban viec KHAN, bao nhieu o khan/nen trong hang doi.
        qInfo().noquote() << "[tilereq] urgent page=" << page << "dpi=" << dpi << "rect=" << c0 << r0 << c1 << r1
                          << "lanes=" << m_lanes.size() << "ready=" << ready << "busy=" << busy
                          << "busyUrgent=" << busyUrgent << "qlen=" << m_queue.size()
                          << "qUrgent=" << qUrgent << "qBg=" << (m_queue.size() - qUrgent)
                          << "started=" << (m_lanes.isEmpty() ? 0 : 1);
    }
    const double cc = (c0 + c1) / 2.0, rc = (r0 + r1) / 2.0;
    // O dang ve o mot lane (luoi nen) nam trong vung nhin: nang co urgent cua no len, de khi xong
    // tilesReady mang urgent=true (UI hen net ngay, khong doi het hang doi nen).
    auto inFlight = [this, page, dpi](int c, int r) {
        for (Lane* ln : m_lanes)
            if (ln->busy && ln->cur.c0 >= 0 && ln->cur.page == page && ln->cur.dpi == dpi
                && ln->cur.c0 == c && ln->cur.r0 == r) { ln->cur.urgent = true; return true; }
        return false;
    };
    if (urgent) {
        // Yeu cau uu tien cu cua CUNG trang (zoom/cuon da doi) khong con dung: bo khoi hang.
        for (int i = m_queue.size() - 1; i >= 0; --i)
            if (m_queue[i].urgent && m_queue[i].page == page && m_queue[i].c0 >= 0) {
                m_keys.remove(tileKey(page, m_queue[i].dpi, m_queue[i].c0, m_queue[i].r0));
                m_queue.removeAt(i);
            }
        // O luoi nen da xep TRONG vung nhin nay ⇒ rut khoi hang nen, xep lai o uu tien (khong de sau ca luoi).
        for (int i = m_queue.size() - 1; i >= 0; --i) {
            const Req& e = m_queue[i];
            if (e.c0 >= 0 && e.page == page && e.dpi == dpi && e.c0 >= c0 && e.c0 <= c1 && e.r0 >= r0 && e.r0 <= r1) {
                m_keys.remove(tileKey(page, dpi, e.c0, e.r0));
                m_queue.removeAt(i);
            }
        }
    }
    QList<Req> tiles;
    const QDir dir(m_outDir);
    for (int r = r0; r <= r1; ++r)
        for (int c = c0; c <= c1; ++c) {
            if (urgent ? inFlight(c, r) : m_keys.contains(tileKey(page, dpi, c, r))) continue;
            if (QFileInfo::exists(dir.filePath(pyramidTileFileName(m_md5, page, dpi, c, r)))) continue;
            tiles.append(Req{page, dpi, c, r, c, r, urgent, QDateTime::currentMSecsSinceEpoch()});
        }
    std::stable_sort(tiles.begin(), tiles.end(), [cc, rc](const Req& a, const Req& b) {
        const double da = (a.c0 - cc) * (a.c0 - cc) + (a.r0 - rc) * (a.r0 - rc);
        const double db = (b.c0 - cc) * (b.c0 - cc) + (b.r0 - rc) * (b.r0 - rc);
        return da < db;
    });
    if (urgent) {
        for (int i = 0; i < tiles.size(); ++i) {
            m_keys.insert(tileKey(page, dpi, tiles[i].c0, tiles[i].r0));
            m_queue.insert(i, tiles[i]);
        }
        // DE 22/12 (YEU_CAU_TILE_QUEUE muc 2): kich hoat huy job nen bi TAT — do: lan dau lanh (cold) buoc 1 xau hon
        // (unsettled 1/3 lan, p95 khong doi). Giao thuc "X"/"XOK" da san sang o server + client; bat lai khi co
        // dieu kien khac (vd. chi huy khi lane dang ve o nen > 1 s).
        constexpr bool kTileCancelOn = false;
        bool anyIdle = false;
        for (Lane* ln : m_lanes) if (ln->ready && !ln->busy && !ln->cancelPending) anyIdle = true;
        if (kTileCancelOn && !tiles.isEmpty() && !anyIdle) {
            for (Lane* ln : m_lanes) {
                if (!ln->busy || ln->cancelPending || ln->cancelSent || ln->cur.c0 < 0 || ln->cur.urgent) continue;
                if (!ln->group.isEmpty() || ln->cur.c0 != ln->cur.c1 || ln->cur.r0 != ln->cur.r1) continue;
                ln->proc->write("X\n");
                static const bool kCancelDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
                if (kCancelDiag) qInfo().noquote() << "[tilecancel] send X page=" << ln->cur.page << "dpi=" << ln->cur.dpi << "tile=" << ln->cur.c0 << ln->cur.r0;
                ln->cancelSent = true;
                ln->cancelPending = true;
                break;
            }
        }
    } else {
        for (const Req& t : tiles) {
            m_keys.insert(tileKey(page, dpi, t.c0, t.r0));
            m_queue.append(t);
        }
    }
    startOrPump();
}

void PyramidTileClient::request(int page, int dpi, int c0, int r0, int c1, int r1) {
    enqueueTiles(page, dpi, c0, r0, c1, r1, false);
}

void PyramidTileClient::requestUrgent(int page, int dpi, int c0, int r0, int c1, int r1) {
    enqueueTiles(page, dpi, c0, r0, c1, r1, true);
}

void PyramidTileClient::warmPage(int page) {
    if (m_failed) return;
    for (const Req& e : m_queue)
        if (e.c0 < 0 && e.page == page) return;   // da xep: bo qua
    // Mot yeu cau warm cho moi lane (moi tien trinh nap trang rieng), dat dau hang doi.
    for (int i = 0; i < kLanes; ++i)
        m_queue.insert(i, Req{page, 0, -1, 0, 0, 0, false});
    startOrPump();
}

void PyramidTileClient::startOrPump() {
    if (m_failed) return;
    if (m_lanes.isEmpty()) {
        // Dang dem object cung tep ⇒ cho (khong chay song song), thu lai sau 150 ms.
        if (!tryBeginTileServer(m_pdf)) {
            if (!m_startWait) {
                m_startWait = true;
                QTimer::singleShot(150, this, [this]() { m_startWait = false; startOrPump(); });
            }
            return;
        }
        m_registered = true;
        const QString exe = m_exe;
        for (int i = 0; i < kLanes; ++i) {
            auto* ln = new Lane;
            ln->proc = new QProcess(this);
            ln->proc->setProcessChannelMode(QProcess::ForwardedErrorChannel);
            connect(ln->proc, &QProcess::readyReadStandardOutput, this, [this, ln]() { onReadyRead(ln); });
            connect(ln->proc, &QProcess::finished, this, [this](int code) {
                if (!m_failed) fail(QStringLiteral("tile-server thoat (ma %1)").arg(code));
            });
            connect(ln->proc, &QProcess::errorOccurred, this, [this, ln](QProcess::ProcessError) {
                fail(QStringLiteral("tile-server loi: %1").arg(ln->proc->errorString()));
            });
            m_lanes.append(ln);
            ln->proc->start(exe, {QStringLiteral("--tile-server"), m_pdf, m_outDir, m_md5});
            trJobAttachWorker(ln->proc);   // DE 26/12 01h52 muc 1: app chet ⇒ lane --tile-server chet theo (khong song sot)
        }
        return;   // hang doi: gui khi lane bao READY
    }
    pump();
}

// Giao cho moi lane ranh MOT yeu cau dau hang doi.
void PyramidTileClient::pump() {
    if (m_failed) return;
    // DE 21/12 (thu nghiem, lap lich): giu MOT lane ranh cho o KHAN. Viec nen chi duoc giao khi con it
    // hon kLanes-1 lane dang ban ⇒ o vung nhin khong phai doi ca 3 lane dang ve job nen dai.
    auto busyCount = [this]() { int n = 0; for (Lane* l : m_lanes) if (l->busy) ++n; return n; };
    for (Lane* ln : m_lanes) {
        if (m_queue.isEmpty()) break;
        if (!ln->ready || ln->busy || ln->cancelPending) continue;
        if (!m_queue.first().urgent && busyCount() >= kLanes - 1) break;
        ln->cur = m_queue.takeFirst();

        ln->group.clear();
        ln->cancelSent = false;
        ln->busy = true;
        ln->dispatchMs = QDateTime::currentMSecsSinceEpoch();
        if (ln->cur.c0 < 0) {   // warm: mot dong "W <trang>"
            ln->proc->write(QStringLiteral("W %1\n").arg(ln->cur.page).toLatin1());
        } else {
            // DE 22/12 (gop o): tile-server ve MOT bitmap cho ca dai o lien tiep cung hang (<= 4 cot) ⇒ 1 lan duyet
            // doi tuong thay vi 1 lan/o. Chi gop o cung trang, cung dpi, cung uu tien, ke tiep nhau trong hang doi.
            int lastC = ln->cur.c0;
            bool grew = true;
            // DE 22/12 (YEU_CAU_TILE_PREEMPT muc 1): thu gop o NEN toi 8 o/job lam XAU (net p95 2884/2491/3939, 1 buoc chua net)
            // ⇒ giu mac dinh 3 (kBgMaxSpan). O KHAN luon toi da 4 o.
            constexpr int kBgMaxSpan = 3;   // DE 21/12 thu nghiem job nen 1 o: 5 lan cold net p95 2121/1140/959/6618/1316 (median 1316, phuong sai lon) vs 3 o: 1336/2240/4056 ⇒ khong du bang chung, giu 3
            const int maxSpan = ln->cur.urgent ? 3 : kBgMaxSpan;
            while (grew && lastC - ln->cur.c0 < maxSpan) {
                grew = false;
                for (int i = 0; i < m_queue.size(); ++i) {
                    const Req& e = m_queue[i];
                    if (e.c0 >= 0 && e.c0 == lastC + 1 && e.c1 == e.c0 && e.r0 == ln->cur.r0 && e.r1 == ln->cur.r0
                        && e.page == ln->cur.page && e.dpi == ln->cur.dpi && e.urgent == ln->cur.urgent) {
                        ln->group.append(e);
                        lastC = e.c0;
                        m_queue.removeAt(i);
                        grew = true;
                        break;
                    }
                }
            }
            ln->proc->write(QStringLiteral("%1 %2 %3 %4 %5 %6\n").arg(ln->cur.page).arg(ln->cur.dpi)
                                .arg(ln->cur.c0).arg(ln->cur.r0).arg(lastC).arg(ln->cur.r1).toLatin1());
        }
    }
}

void PyramidTileClient::onReadyRead(Lane* ln) {
    ln->buf += ln->proc->readAllStandardOutput();
    int nl;
    while ((nl = ln->buf.indexOf('\n')) >= 0) {
        const QByteArray line = ln->buf.left(nl).trimmed();
        ln->buf.remove(0, nl + 1);
        if (line.isEmpty()) continue;
        if (line == "READY") { ln->ready = true; pump(); continue; }
        if (line == "XOK") { ln->cancelPending = false; pump(); continue; }   // DE 22/12: lane da nhan lenh huy
        if (line.startsWith("CNT ")) {
            const QList<QByteArray> f = line.split(' ');
            if (f.size() == 3) emit objectCounted(f[1].toInt(), f[2].toInt());
            continue;
        }
        if (line.startsWith("OK ") && ln->busy) {
            const Req d = ln->cur;
            ln->busy = false;
            if (d.c0 < 0) {
                const QList<QByteArray> f = line.split(' ');
                if (f.size() == 4) emit pageSized(d.page, f[2].toDouble(), f[3].toDouble());
                // DE 21/12 04h10 muc 1 (chan doan): thoi gian nap trang cua lane (giao lenh -> OK), chi khi TR_TILE_DIAG.
                static const bool kWarmDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
                if (kWarmDiag)
                    qInfo().noquote() << "[tilewarm] page=" << d.page << "ms=" << (QDateTime::currentMSecsSinceEpoch() - ln->dispatchMs);
                emit warmDone(d.page);
            } else {
                m_keys.remove(tileKey(d.page, d.dpi, d.c0, d.r0));
                const int grp = 1 + ln->group.size();   // DE 22/12 (chan doan): so o trong job nay
                for (const Req& g : ln->group) m_keys.remove(tileKey(g.page, g.dpi, g.c0, g.r0));
                ln->group.clear();
                // DE 22/12: job bi huy ⇒ o chua co tren dia xep lai (nen), o da ve giu nguyen.
                if (ln->cancelSent) {
                    const QDir dirC(m_outDir);
                    for (int r = d.r0; r <= d.r1; ++r)
                        for (int c = d.c0; c <= d.c1; ++c)
                            if (!QFileInfo::exists(dirC.filePath(pyramidTileFileName(m_md5, d.page, d.dpi, c, r)))) {
                                const QString k = tileKey(d.page, d.dpi, c, r);
                                if (m_keys.contains(k)) continue;
                                m_keys.insert(k);
                                m_queue.append(Req{d.page, d.dpi, c, r, c, r, false, QDateTime::currentMSecsSinceEpoch()});
                            }
                    static const bool kCancelDiag2 = qEnvironmentVariableIsSet("TR_TILE_DIAG");
                    if (kCancelDiag2) qInfo().noquote() << "[tilecancel] requeue done page=" << d.page << "dpi=" << d.dpi << "tile=" << d.c0 << d.r0 << "queue=" << m_queue.size();
                    ln->cancelSent = false;
                }
                // DE 21/12 (YEU_CAU_TR-EDIT-COLD-TILE-COST buoc 1): o KHAN — cho trong hang va thoi gian ve, theo DPI.
                static const bool kTileDiag = qEnvironmentVariableIsSet("TR_TILE_DIAG");
                if (kTileDiag && d.urgent) {
                    const qint64 now = QDateTime::currentMSecsSinceEpoch();
                    pyramidTileWaitRecord(ln->dispatchMs - d.enqMs, now - ln->dispatchMs);
                    qInfo().noquote() << "[tilewait] dpi=" << d.dpi << "page=" << d.page
                                      << "queueMs=" << (ln->dispatchMs - d.enqMs)
                                      << "drawMs=" << (now - ln->dispatchMs)
                                      << "grp=" << grp << "qlen=" << m_queue.size();
                }
                emit tilesReady(d.page, d.dpi, d.urgent);
            }
            if (m_failed) return;   // nguoi nghe da huy client
            pump();
            continue;
        }
        fail(QStringLiteral("tile-server: %1").arg(QString::fromLatin1(line)));
        return;
    }
}

void PyramidTileClient::fail(const QString& why) {
    if (m_failed) return;
    m_failed = true;
    releaseLive();
    m_queue.clear();
    m_keys.clear();
    for (Lane* ln : m_lanes) ln->busy = false;
    qWarning().noquote() << "[tilesrv]" << why;
    emit failed(why);
}

} // namespace tr::core
