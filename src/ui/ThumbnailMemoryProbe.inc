if (QCoreApplication::arguments().value(1) == QStringLiteral("--thumbnail-memory-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 3 || !_probeRequireFile(args[2], "thumbnail memory")) return 2;
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    PdfDocument doc;
    if (!doc.open(args[2])) return 2;
    PdfRenderer renderer;
    renderer.setDocument(&doc);
    ThumbnailRenderPool pool;
    pool.setPdfRenderer(&renderer);
    if (!pool.open(args[2], doc.raw())) return 2;
    bool ready = false;
    QObject::connect(&pool, &ThumbnailRenderPool::thumbnailReady, &pool,
                     [&](int, const QImage& img, quint64, bool draft) { ready = !img.isNull() && !draft; });
    qint64 heapBefore = 0, heapReserved = 0;
    MainWindow::probeHeapStats(heapBefore, heapReserved);
    pool.setVisibleBand(0, 0);
    pool.requestThumbnail(0, 0);
    QElapsedTimer deadline; deadline.start();
    while ((!ready || trdoc::inflight(doc.raw())) && deadline.elapsed() < 10000) spin(20);
    if (!ready) return 1;
    // Cleanup must wait for a document task that outlives the thumbnail signal.
    auto task = std::make_unique<trdoc::Task>(doc.raw(), "delayed thumbnail consumer");
    FPDF_PAGE handle = nullptr;
    {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        handle = PageCache::acquire(doc.raw(), 0);
    }
    if (!handle) return 1;
    PageCache::PageBorrow borrow(doc.raw(), 0, handle);
    spin(650);
    if (PageCache::tryAcquire(doc.raw(), 0) != handle) return 1;
    borrow.release();
    task.reset();
    spin(1000);
    const int remaining = PageCache::entryCount();
    qint64 heapAfter = 0;
    MainWindow::probeHeapStats(heapAfter, heapReserved);
    fprintf(stdout, "THUMBNAIL_MEMORY ready=%d borrowed_safe=1 remaining=%d\n", ready, remaining);
    fprintf(stdout, "THUMBNAIL_MEMORY heap_delta_bytes=%lld\n", static_cast<long long>(heapAfter - heapBefore));
    return remaining == 0 && heapAfter - heapBefore < 16 * 1024 * 1024 ? 0 : 1;
}
