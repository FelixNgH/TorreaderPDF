// TR-A1 — record the app window for the Feedback form.
// Frames are grabbed on the GUI thread but scaled/JPEG-compressed and muxed on
// worker threads, so the UI never waits on video work (CHECKLIST §6).
//
// Container: RIFF AVI + MJPEG. W1's media.detect_video() recognises
// RIFF....AVI  -> ".avi" / "video/x-msvideo" (D:/zc_lanes/TR-W1/src/media.py).
// No external encoder / extra DLL is shipped: Qt writes the JPEG frames and
// this file muxes them. Output is 1280x720, <= 60 s, <= 25 MB.
#pragma once

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <atomic>

class QTimer;

namespace Feedback {

struct ClipInfo {
    QString     path;
    QString     framesDir;
    qint64      bytes      = 0;
    double      seconds    = 0.0;
    int         frameCount = 0;
    int         width      = 1280;
    int         height     = 720;
    int         fps        = 8;
};

// Build an AVI from already-compressed JPEG frames. Pure function, worker-safe.
ClipInfo buildAvi(const QStringList& jpegPaths, int fps, int w, int h,
                  const QString& outPath);

// Letterbox an image into a w x h frame, ready for JPEG compression.
QImage letterbox(const QImage& src, int w, int h);

class Recorder : public QObject {
    Q_OBJECT
public:
    explicit Recorder(QObject* parent = nullptr);
    ~Recorder() override;

    bool   start(QWidget* target, const QString& workDir = QString());
    void   stop();
    bool   isRecording() const { return m_recording; }
    double seconds() const;
    qint64 approxBytes() const { return m_bytes.load(); }

signals:
    void progress(double seconds, qint64 bytes);
    // framesDir keeps the JPEG frames for the in-app preview; the dialog owns it.
    void finished(const QString& path, qint64 bytes, double seconds,
                  int frameCount, const QString& framesDir);
    void failed(const QString& message);

private slots:
    void onTick();
    void onWorkersDone();
    void onAssemblyDone();

private:
    void assemble();

    QPointer<QWidget> m_target;
    QTimer*        m_timer      = nullptr;
    QElapsedTimer  m_clock;
    QTimer*        m_waitTimer  = nullptr;
    QFutureWatcher<ClipInfo>* m_asmWatcher = nullptr;
    QString        m_dir;
    QStringList    m_frames;
    std::atomic<int>    m_busy{0};
    std::atomic<qint64> m_bytes{0};
    int            m_enqueued   = 0;
    bool           m_recording  = false;
    bool           m_stopping   = false;
    int  m_fps = 8, m_w = 1280, m_h = 720, m_maxSeconds = 60;
};

} // namespace Feedback

Q_DECLARE_METATYPE(Feedback::ClipInfo)
