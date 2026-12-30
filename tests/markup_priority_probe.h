#pragma once
#include "comment_tools_probe.h"
#include "core/PdfRenderer.h"
#include "core/PdfiumLock.h"
#include <QSemaphore>
#include <thread>

inline int markupPriorityProbe(const QStringList& args) {
    const QString pdf = args.value(2), out = args.value(3);
    if (!QFile::exists(pdf) || !QDir().mkpath(out)) return 2;
    const bool fast = args.value(4) == QLatin1String("fast");
    MainWindow window;
    window.resize(1280, 900);
    window.show();
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    window.openFile(pdf);
    QElapsedTimer ready; ready.start();
    while (window.probeVisualCount(0) != 7 && ready.elapsed() < 10000) spin(20);
    if (window.probeVisualCount(0) != 7) return 1;
    window.probeSetView(fast, 65, 1);
    spin(800);
    auto* tab = window.probeCurrentTab();
    if (!tab || !tab->view) return 1;
    window.probeGrabView().save(out + "/before.png");

    QSemaphore locked;
    std::atomic<bool> stop{false};
    std::thread render([&] {
        TimedPdfiumLock lock(__FILE__, __LINE__);
        ProgressivePauseCtx context;
        context.sliceMs = 2000;
        context.timer.start();
        IFSDK_PAUSE pause{};
        pause.version = 1;
        pause.NeedToPauseNow = ProgressiveNeedToPauseNow;
        pause.user = &context;
        locked.release();
        // Model a cooperative background render using the production pause callback.
        while (!stop.load() && !pause.NeedToPauseNow(&pause)) QThread::msleep(1);
    });
    locked.acquire();
    QElapsedTimer commit; commit.start();
    tab->view->shapeCommitRequested(0, AnnotTool::Rectangle, {80, 650}, {200, 710});
    while (!tab->markupCommits.isEmpty() && commit.elapsed() < 300) spin(5);
    const qint64 elapsed = commit.elapsed();
    const bool committed = tab->markupCommits.isEmpty();
    const bool urgentReleased = !pdfiumUrgentPending();
    window.probeGrabView().save(out + "/deadline.png");
    stop.store(true);
    render.join();
    while (!tab->markupCommits.isEmpty() && commit.elapsed() < 3000) spin(5);
    spin(100);
    const bool pass = committed && elapsed < 300 && urgentReleased
        && window.probeAnnotCountPerPage(0) == 8 && window.probeVisualCount(0) == 8;
    fprintf(stdout, "MARKUP_PRIORITY fast=%d committed=%d elapsed_ms=%lld urgent_released=%d pass=%d\n",
            fast, committed, (long long)elapsed, urgentReleased, pass);
    fflush(stdout);
    return pass ? 0 : 1;
}
