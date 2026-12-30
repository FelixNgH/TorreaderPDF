if (QCoreApplication::arguments().value(1) == QStringLiteral("--page-cache-memory-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 3) return 2;
    PdfDocument doc;
    if (!doc.open(args[2]) || doc.pageCount() < 12) return 2;
    QMutexLocker lock(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    for (int page = 0; page < 12; ++page) {
        auto* handle = PageCache::acquire(doc.raw(), page);
        if (!handle) return 2;
        PageCache::release(doc.raw(), page, handle);
        if (PageCache::entryCount() > PageCache::kCapacity) return 1;
    }
    auto* loaded = PageCache::acquire(doc.raw(), 0);
    PageCache::release(doc.raw(), 0, loaded);
    auto* borrowed = PageCache::tryAcquire(doc.raw(), 0, true);
    if (!borrowed) return 1;
    PageCache::PageBorrow borrow(doc.raw(), 0, borrowed);
    PageCache::bumpAnnotGeneration(doc.raw(), 11);
    const auto editedPage = PageCache::tryAcquire(doc.raw(), 11);
    for (int page = 1; page < 11; ++page) {
        const auto handle = PageCache::acquire(doc.raw(), page);
        if (!handle) return 2;
        PageCache::release(doc.raw(), page, handle);
        if (PageCache::tryAcquire(doc.raw(), 11) != editedPage) return 1;
    }
    const int released = PageCache::trimIdlePages(doc.raw(), {11});
    const bool safe = PageCache::tryAcquire(doc.raw(), 0) == borrowed
        && PageCache::tryAcquire(doc.raw(), 11) && PageCache::entryCount() == 2;
    fprintf(stdout, "PAGE_CACHE_MEMORY released=%d remaining=%d borrowed_and_edited_safe=%d\n",
            released, PageCache::entryCount(), safe);
    return safe && released > 0 ? 0 : 1;
}

if (QCoreApplication::arguments().value(1) == QStringLiteral("--render-memory-safety-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 3) return 2;
    PdfDocument doc;
    if (!doc.open(args[2])) return 2;
    PdfRenderer renderer;
    renderer.setDocument(&doc);
    int pages = 0, regions = 0;
    QObject::connect(&renderer, &PdfRenderer::pageReady, &renderer, [&](int, const QImage& image) {
        if (!image.isNull() && image.pixelColor(image.width()/2, image.height()/2).blue() > 150) ++pages;
    });
    QObject::connect(&renderer, &PdfRenderer::regionReady, &renderer, [&](int, double, QRect, const QImage& image) {
        if (!image.isNull() && image.pixelColor(image.width()/2, image.height()/2).blue() > 150) ++regions;
    });
    for (int i = 0; i < 3; ++i) renderer.requestPage(0, 0.8 + i * 0.1);
    renderer.requestRegion(0, 0.8, QRect(0, 0, 320, 240));
    QElapsedTimer clock; clock.start();
    while ((!pages || !regions) && clock.elapsed() < 10000) {
        QEventLoop loop;
        QTimer::singleShot(20, &loop, &QEventLoop::quit);
        loop.exec();
    }
    renderer.cancelPending();
    if (!renderer.waitIdle(5000)) return 1;
    renderer.releasePageImage(0);
    if (renderer.tabCacheBytes() != 0) return 1;
    QMutexLocker lock(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    const auto page = PageCache::tryAcquire(doc.raw(), 0);
    const int depth = PdfCloseTrace::renderDepth(doc.raw(), page);
    fprintf(stdout, "RENDER_MEMORY_SAFETY pages=%d regions=%d render_contexts=%d\n", pages, regions, depth);
    return pages > 0 && regions > 0 && depth == 0 ? 0 : 1;
}
