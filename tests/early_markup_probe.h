#pragma once
#include "comment_tools_probe.h"

inline int earlyMarkupProbe(const QStringList& args) {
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
    auto until = [&](const std::function<bool()>& ready) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < 10000) spin(20);
        return ready();
    };
    window.openFile(pdf);
    if (!until([&] { return window.probeVisualCount(0) == 7; })) return 1;
    window.probeSetView(fast, 65, 1);
    spin(300);
    auto* tab = window.probeCurrentTab();
    auto* continuous = window.findChild<ContinuousView*>();
    if (!tab || !continuous) return 1;
    const QPointF a(80, 650), b(200, 710);
    auto position = [&](QPointF point) {
        return fast ? continuous->probeRectCenterInViewport(0, QRectF(point, QSizeF()))
                    : tab->view->pdfToWidget(point);
    };
    const QRect crop = QRectF(position(a), position(b)).normalized().toAlignedRect().adjusted(-4, -4, 4, 4);
    auto shot = [&](const char* name) {
        const QImage frame = window.probeGrabView();
        frame.save(out + QLatin1Char('/') + QLatin1String(name) + ".png");
        const QImage image = frame.copy(crop).convertToFormat(QImage::Format_RGB32);
        int red = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const QRgb pixel = image.pixel(x, y);
                if (qRed(pixel) > 180 && qRed(pixel) > qGreen(pixel) + 40
                    && qRed(pixel) > qBlue(pixel) + 40) ++red;
            }
        return red;
    };
    const int before = shot("before");
    // Hold only the scan completion state, as if the initial background scan has not returned yet.
    tab->visualsCache.remove(0);
    tab->visualsRev.remove(0);
    tab->visualsScanning.insert(0);
    tab->view->shapeCommitRequested(0, AnnotTool::Rectangle, a, b);
    if (!until([&] { return tab->markupCommits.isEmpty(); })) return 1;
    spin(100);
    const int partial = shot("partial");
    const bool partialOk = tab->visualsCache.value(0).size() == 1
        && !tab->visualsRev.contains(0) && partial - before > 100;
    fprintf(stdout, "EARLY_MARKUP fast=%d partial=%d revision=%d red_delta=%d pass=%d\n",
            fast, int(tab->visualsCache.value(0).size()), tab->visualsRev.contains(0), partial - before, partialOk);
    fflush(stdout);
    if (!partialOk) return 1;
    tab->visualsScanning.remove(0);
    continuous->needAnnotVisuals(0);
    if (!until([&] { return tab->visualsRev.contains(0) && window.probeVisualCount(0) == 8; })) return 1;
    spin(100);
    const int complete = shot("complete");
    if (complete - before <= 100) return 1;
    QString error;
    const QString saved = window.probeSaveViaGui(&error);
    const bool pass = !saved.isEmpty() && error.isEmpty()
        && until([&] { return window.probeAnnotCountPerPage(0) == 8; });
    fprintf(stdout, "EARLY_MARKUP complete=8 saved=%d pass=%d\n", !saved.isEmpty(), pass);
    fflush(stdout);
    return pass ? 0 : 1;
}
