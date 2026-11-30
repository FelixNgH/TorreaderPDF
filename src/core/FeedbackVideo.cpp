#include "FeedbackVideo.h"
#include "FeedbackService.h"

#include <QBuffer>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QtConcurrent>
#include <QtEndian>

#include <cstring>

namespace Feedback {
namespace {

void appendU16(QByteArray& b, quint16 v)
{
    const quint16 le = qToLittleEndian<quint16>(v);
    b.append(reinterpret_cast<const char*>(&le), 2);
}
void appendU32(QByteArray& b, quint32 v)
{
    const quint32 le = qToLittleEndian<quint32>(v);
    b.append(reinterpret_cast<const char*>(&le), 4);
}
void patchU32(QByteArray& b, int pos, quint32 v)
{
    const quint32 le = qToLittleEndian<quint32>(v);
    std::memcpy(b.data() + pos, &le, 4);
}
void appendCC(QByteArray& b, const char cc[5]) { b.append(cc, 4); }

} // namespace

QImage letterbox(const QImage& src, int w, int h)
{
    QImage out(w, h, QImage::Format_RGB32);
    out.fill(QColor(16, 22, 34));
    if (src.isNull()) return out;
    QImage scaled = src.scaled(w, h, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPainter p(&out);
    p.drawImage((w - scaled.width()) / 2, (h - scaled.height()) / 2, scaled);
    p.end();
    return out;
}

// ---------------------------------------------------------------------------
// Minimal, deterministic RIFF/AVI (MJPEG) muxer. No third-party encoder.
ClipInfo buildAvi(const QStringList& jpegPaths, int fps, int w, int h,
                  const QString& outPath)
{
    ClipInfo info;
    info.width = w;
    info.height = h;
    info.fps = qMax(1, fps);
    info.framesDir = jpegPaths.isEmpty() ? QString()
                     : QFileInfo(jpegPaths.first()).absolutePath();

    QList<QByteArray> blobs;
    qint64 maxFrame = 0;
    for (const QString& p : jpegPaths) {
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray d = f.readAll();
        if (d.size() < 16) continue;
        blobs.append(d);
        maxFrame = qMax(maxFrame, qint64(d.size()));
    }
    if (blobs.isEmpty()) return info;

    const quint32 n = quint32(blobs.size());
    const quint32 usPerFrame = quint32(1000000 / info.fps);
    const quint32 suggested = quint32(qMin<qint64>(maxFrame, 0x00FFFFFF));

    QByteArray out;
    // RIFF header
    out += "RIFF";
    const int riffSizePos = out.size();
    appendU32(out, 0);
    appendCC(out, "AVI ");

    // hdrl
    out += "LIST";
    const int hdrlSizePos = out.size();
    appendU32(out, 0);
    appendCC(out, "hdrl");

    appendCC(out, "avih");
    appendU32(out, 56);
    appendU32(out, usPerFrame);                    // dwMicroSecPerFrame
    appendU32(out, quint32(qMin<qint64>(maxFrame * info.fps, 0x7FFFFFFF)));
    appendU32(out, 0);                            // dwPaddingGranularity
    appendU32(out, 0x10);                         // AVIF_HASINDEX
    const int avihFramesPos = out.size();
    appendU32(out, n);                            // dwTotalFrames (patched below)
    appendU32(out, 0);                            // dwInitialFrames
    appendU32(out, 1);                            // dwStreams
    appendU32(out, suggested);                    // dwSuggestedBufferSize
    appendU32(out, quint32(w));
    appendU32(out, quint32(h));
    for (int i = 0; i < 4; ++i) appendU32(out, 0);   // dwReserved[4]

    // strl
    out += "LIST";
    const int strlSizePos = out.size();
    appendU32(out, 0);
    appendCC(out, "strl");

    appendCC(out, "strh");
    appendU32(out, 56);
    appendCC(out, "vids");
    appendCC(out, "MJPG");
    appendU32(out, 0);                            // dwFlags
    appendU16(out, 0); appendU16(out, 0);         // wPriority, wLanguage
    appendU32(out, 0);                            // dwInitialFrames
    appendU32(out, 1);                            // dwScale
    appendU32(out, quint32(info.fps));            // dwRate
    appendU32(out, 0);                            // dwStart
    const int strhLengthPos = out.size();
    appendU32(out, n);                            // dwLength
    appendU32(out, suggested);
    appendU32(out, 0xFFFFFFFFu);                  // dwQuality
    appendU32(out, 0);                            // dwSampleSize
    appendU16(out, 0); appendU16(out, 0);
    appendU16(out, quint16(w)); appendU16(out, quint16(h));   // rcFrame

    appendCC(out, "strf");
    appendU32(out, 40);
    appendU32(out, 40);                           // biSize
    appendU32(out, quint32(w));                   // biWidth
    appendU32(out, quint32(h));                   // biHeight
    appendU16(out, 1);                            // biPlanes
    appendU16(out, 24);                           // biBitCount
    appendCC(out, "MJPG");                        // biCompression
    appendU32(out, quint32(w) * quint32(h) * 3u);// biSizeImage
    appendU32(out, 0); appendU32(out, 0);
    appendU32(out, 0); appendU32(out, 0);

    patchU32(out, strlSizePos, quint32(out.size() - (strlSizePos + 4)));
    patchU32(out, hdrlSizePos, quint32(out.size() - (hdrlSizePos + 4)));

    // movi
    out += "LIST";
    const int moviSizePos = out.size();
    appendU32(out, 0);
    const int moviFourccPos = out.size();
    appendCC(out, "movi");

    QByteArray idx;
    for (const QByteArray& d : blobs) {
        const quint32 off = quint32(out.size() - moviFourccPos);
        appendCC(out, "00dc");
        appendU32(out, quint32(d.size()));
        out += d;
        if (d.size() & 1) out.append('\0');
        appendCC(idx, "00dc");
        appendU32(idx, 0x10u);                    // AVIIF_KEYFRAME
        appendU32(idx, off);
        appendU32(idx, quint32(d.size()));
    }
    patchU32(out, moviSizePos, quint32(out.size() - (moviSizePos + 4)));

    out += "idx1";
    appendU32(out, quint32(idx.size()));
    out += idx;

    patchU32(out, riffSizePos, quint32(out.size() - 8));
    patchU32(out, avihFramesPos, n);
    patchU32(out, strhLengthPos, n);

    QFile of(outPath);
    if (!of.open(QIODevice::WriteOnly | QIODevice::Truncate)) return info;
    if (of.write(out) != out.size()) { of.close(); return info; }
    of.close();

    info.path = outPath;
    info.bytes = out.size();
    info.frameCount = int(n);
    info.seconds = double(n) / double(info.fps);
    return info;
}

// ---------------------------------------------------------------------------
Recorder::Recorder(QObject* parent) : QObject(parent)
{
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(1000 / m_fps);
    connect(m_timer, &QTimer::timeout, this, &Recorder::onTick);
}

Recorder::~Recorder()
{
    m_timer->stop();
    // Frame workers only touch a file + two atomics on `this`; let them finish
    // before the object goes away. This never blocks the UI for long.
    for (int i = 0; i < 400 && m_busy.load() > 0; ++i) QThread::msleep(5);
}

double Recorder::seconds() const
{
    return m_clock.isValid() ? m_clock.elapsed() / 1000.0 : 0.0;
}

bool Recorder::start(QWidget* target, const QString& workDir)
{
    if (m_recording || !target) return false;
    m_dir = workDir.isEmpty()
            ? QStandardPaths::writableLocation(QStandardPaths::TempLocation)
              + QStringLiteral("/TorReader_A1_")
              + QUuid::createUuid().toString(QUuid::WithoutBraces).left(12)
            : workDir;
    if (!QDir().mkpath(m_dir)) return false;

    m_target = target;
    m_frames.clear();
    m_bytes.store(0);
    m_busy.store(0);
    m_enqueued = 0;
    m_recording = true;
    m_stopping = false;
    m_clock.restart();
    m_timer->start();
    return true;
}

void Recorder::onTick()
{
    if (!m_recording || m_stopping) return;
    const double secs = seconds();
    emit progress(secs, m_bytes.load());
    if (secs >= m_maxSeconds || m_bytes.load() >= kMaxVideoBytes - 1024 * 1024) {
        stop();
        return;
    }
    if (m_busy.load() >= 2) return;   // never let the worker queue grow

    QWidget* w = m_target;
    if (!w) { stop(); return; }
    const QImage img = w->grab().toImage();     // GUI thread: grab only
    if (img.isNull()) return;

    const int idx = m_enqueued++;
    const QString path = QStringLiteral("%1/f%2.jpg")
                             .arg(m_dir).arg(idx, 6, 10, QLatin1Char('0'));
    m_frames.append(path);

    const qint64 avg = m_bytes.load() / qMax(1, idx);
    int quality = 76;
    if (avg > 45 * 1024) quality = 55;
    if (avg > 70 * 1024) quality = 38;
    const int fw = m_w, fh = m_h;

    m_busy.fetch_add(1);
    QtConcurrent::run([this, img, path, fw, fh, quality]() {
        const QImage frame = letterbox(img, fw, fh);
        QByteArray jpg;
        QBuffer buf(&jpg);
        buf.open(QIODevice::WriteOnly);
        frame.save(&buf, "JPG", quality);
        buf.close();
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(jpg);
            f.close();
        }
        m_bytes.fetch_add(jpg.size());
        m_busy.fetch_sub(1);
    });
}

void Recorder::stop()
{
    if (!m_recording) return;
    m_timer->stop();
    m_stopping = true;
    // Wait for in-flight frame workers on a timer, not with a blocking wait.
    m_waitTimer = new QTimer(this);
    m_waitTimer->setInterval(25);
    connect(m_waitTimer, &QTimer::timeout, this, &Recorder::onWorkersDone);
    m_waitTimer->start();
    onWorkersDone();
}

void Recorder::onWorkersDone()
{
    if (m_busy.load() > 0) return;
    if (m_waitTimer) { m_waitTimer->stop(); m_waitTimer->deleteLater(); m_waitTimer = nullptr; }
    if (!m_stopping) return;
    m_stopping = false;
    m_recording = false;
    assemble();
}

void Recorder::assemble()
{
    const QStringList frames = m_frames;
    const QString outPath = m_dir + QStringLiteral("/clip.avi");
    const int fps = m_fps, w = m_w, h = m_h;
    const double secs = seconds();

    if (m_asmWatcher) { m_asmWatcher->deleteLater(); m_asmWatcher = nullptr; }
    m_asmWatcher = new QFutureWatcher<ClipInfo>(this);
    connect(m_asmWatcher, &QFutureWatcher<ClipInfo>::finished,
            this, &Recorder::onAssemblyDone);
    m_asmWatcher->setFuture(QtConcurrent::run([frames, outPath, fps, w, h, secs]() {
        ClipInfo ci = buildAvi(frames, fps, w, h, outPath);
        if (!ci.path.isEmpty() && ci.seconds <= 0.0) ci.seconds = secs;
        return ci;
    }));
}

void Recorder::onAssemblyDone()
{
    if (!m_asmWatcher) return;
    const ClipInfo ci = m_asmWatcher->result();
    m_asmWatcher->deleteLater();
    m_asmWatcher = nullptr;
    if (ci.path.isEmpty() || ci.bytes <= 0) {
        emit failed(QStringLiteral("Could not record the video. Please try again."));
        return;
    }
    if (ci.bytes > kMaxVideoBytes) {
        emit failed(QStringLiteral("Clip is over 25 MB. Please record a shorter clip."));
        return;
    }
    emit finished(ci.path, ci.bytes, ci.seconds, ci.frameCount, ci.framesDir);
}

} // namespace Feedback
