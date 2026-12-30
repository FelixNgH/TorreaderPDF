// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--continuous-conversion-probe")) {
    g_trRealAppPath = true;
    const auto args = QCoreApplication::arguments();
    if (args.size() != 4) return 2;
    PdfDocument document;
    if (!document.open(args[2]) || document.pageCount() != 1) return 2;
    PdfRenderer renderer;
    renderer.setDocument(&document);
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready, int ms) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < ms) spin(10);
        return ready();
    };
    // Fill the production renderer cache before attaching the real view. The
    // existing conversion-delay hook holds the completed raster at that boundary.
    renderer.requestPageForContinuous(0, 1.0);
    if (!until([&] { return !renderer.bestCachedForPage(0).isNull(); }, 6000)) return 2;
    ContinuousView view;
    view.resize(800, 600);
    view.show();
    spin(20);
    view.setDocument(&document, &renderer);
    const int initial = view.probeDownscaleInFlight();
    const bool hit1 = renderer.requestFromCacheOnlyForContinuous(0, 1.0);
    const bool hit2 = renderer.requestFromCacheOnlyForContinuous(0, 1.0);
    const int repeated = view.probeDownscaleInFlight();
    const QJsonObject pendingState = view.probeStartupState(0);
    // A retry must reuse the conversion already installing these exact pixels.
    // The first conversion should survive the normal 300 ms retry timer too.
    const bool installed = until([&] { return view.hasPageImage(0); }, 1400);
    const QJsonObject installedState = view.probeStartupState(0);
    const double scale = view.pageImageScale(0);
    const qint64 stale = view.probeStaleDrops();
    view.viewport()->repaint();
    const QImage image = view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);
    int red = 0, blue = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const QColor color = image.pixelColor(x, y);
            red += color.red() > 150 && color.green() < 80 && color.blue() < 100;
            blue += color.blue() > 150 && color.red() < 80 && color.green() < 140;
        }
    const bool saved = image.save(args[3]);
    const QByteArray progress = QJsonDocument(QJsonObject{
        {"pending", pendingState}, {"installed", installedState}}).toJson(QJsonDocument::Compact);
    fprintf(stdout, "CONT_CONVERSION_STATE %s\n", progress.constData());
    fprintf(stdout, "CONT_CONVERSION initial=%d repeated=%d hits=%d installed=%d scale=%.5f "
                    "stale=%lld red=%d blue=%d saved=%d\n",
            initial, repeated, hit1 && hit2, installed, scale, (long long)stale, red, blue, saved);
    fflush(stdout);
    const bool ok = initial == 1 && repeated == 1 && hit1 && hit2 && installed
        && scale >= view.zoom() && stale == 0 && red > 4000 && blue > 4000 && saved;
    view.clearDocument();
    renderer.cancelPending();
    renderer.waitIdle(6000);
    until([&] { return view.probeDownscaleInFlight() == 0; }, 2000);
    return ok ? 0 : 1;
}
