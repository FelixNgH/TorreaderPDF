#pragma once
#include "comment_tools_probe.h"
#include "core/PageCache.h"
#include "core/PdfiumLock.h"

inline int heavyVisualRetryProbe(const QStringList& args) {
    const QString pdf = args.value(2), out = args.value(3);
    if (!QFile::exists(pdf) || !QDir().mkpath(out)) return 2;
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
    window.probeSetFastMode(false);
    spin(1000);
    auto* tab = window.probeCurrentTab();
    auto* continuous = window.findChild<ContinuousView*>();
    if (!tab || !continuous || !tab->visualsScanning.isEmpty()) return 1;
    window.probeGrabView().save(out + "/before.png");
    // Exercise the heavy-page delay deterministically without a large external fixture.
    tab->renderer->setPageObjectCount(0, 100001);
    {
        TimedPdfiumLock lock(__FILE__, __LINE__);
        PageCache::invalidate(tab->doc->raw(), 0);
    }
    if (PageCache::tryAcquire(tab->doc->raw(), 0)) return 1;
    tab->visualsCache.remove(0);
    tab->visualsRev.remove(0);
    tab->visualsHeavyDue.remove(0);
    QElapsedTimer retry; retry.start();
    continuous->needAnnotVisuals(0);
    while (window.probeVisualCount(0) != 7 && retry.elapsed() < 6000) spin(20);
    const int count = window.probeVisualCount(0);
    window.probeGrabView().save(out + "/after.png");
    const bool pass = count == 7 && retry.elapsed() < 6000;
    fprintf(stdout, "HEAVY_VISUAL_RETRY visuals=%d elapsed_ms=%lld pass=%d\n",
            count, (long long)retry.elapsed(), pass);
    fflush(stdout);
    return pass ? 0 : 1;
}
