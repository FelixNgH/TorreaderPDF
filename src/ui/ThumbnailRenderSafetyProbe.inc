if (QCoreApplication::arguments().value(1) == QStringLiteral("--thumbnail-render-safety-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 3 || !_probeRequireFile(args[2], "thumbnail render safety")) return 2;
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < 5000) spin(10);
        return ready();
    };
    PdfDocument doc;
    if (!doc.open(args[2]) || doc.pageCount() < 2) return 2;
    PdfRenderer renderer;
    renderer.setDocument(&doc);
    ThumbnailRenderPool pool;
    if (!pool.open(args[2], doc.raw())) return 2;
    int pages = 0, thumbnails = 0;
    QObject::connect(&renderer, &PdfRenderer::pageReady, &renderer, [&](int, const QImage& image) {
        if (!image.isNull() && image.pixelColor(image.width()/2, image.height()/2).blue() > 150) ++pages;
    });
    QObject::connect(&pool, &ThumbnailRenderPool::thumbnailReady, &pool,
                     [&](int, const QImage& image, quint64, bool draft) {
        if (!draft && !image.isNull() && image.pixelColor(image.width()/2, image.height()/2).blue() > 150) ++thumbnails;
    });
    auto active = std::make_unique<PdfPageRenderGuard>(doc.raw(), 0, [] { return false; });
    renderer.requestPage(0, 0.8);
    pool.setVisibleBand(0, 0);
    pool.requestThumbnail(0, 0);
    const bool waiting = until([&] { return trdoc::inflight(doc.raw()) >= 2; });
    spin(350);
    const bool excluded = waiting && pages == 0 && thumbnails == 0;
    active.reset();
    const bool completed = until([&] { return pages == 1 && thumbnails == 1; });
    pool.close();
    if (!renderer.waitIdle(5000)) return 1;
    PdfPageRenderGuard held(doc.raw(), 1, [] { return false; });
    if (!pool.open(args[2], doc.raw())) return 2;
    pool.setVisibleBand(1, 1);
    pool.requestThumbnail(1, 0);
    const bool queued = until([&] { return trdoc::inflight(doc.raw()) > 0; });
    spin(50);
    pool.requestStop();
    const bool stopped = until([&] { return pool.workersStopped(); });
    pool.close();
    fprintf(stdout, "THUMB_RENDER_SAFETY excluded=%d completed=%d pages=%d thumbnails=%d cancel_waiter=%d\n",
            excluded, completed, pages, thumbnails, queued && stopped);
    return excluded && completed && queued && stopped ? 0 : 1;
}
