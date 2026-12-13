// Run the real reader with byte counters; PDFium-only stages isolate its opaque heap.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--desktop-ram-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 6 || !_probeRequireFile(args[2], "desktop RAM")) return 2;
    const QString out = args[3];
    QDir().mkpath(out);
    QFile measurements(out + "/measurements.jsonl");
    if (!measurements.open(QIODevice::WriteOnly | QIODevice::Truncate)) return 2;
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < 60000) spin(25);
        return ready();
    };
    auto memory = [&] {
        QJsonObject result;
        result["private_bytes"] = MainWindow::probePrivateBytes();
        qint64 allocated = 0, committed = 0;
        MainWindow::probeHeapStats(allocated, committed);
        result["heap_live_bytes"] = allocated;
        result["heap_reserved_bytes"] = committed;
#ifdef Q_OS_LINUX
        QFile status("/proc/self/status");
        if (status.open(QIODevice::ReadOnly)) {
            const auto lines = status.readAll().split('\n');
            for (const auto& line : lines) {
                const auto fields = line.simplified().split(' ');
                if (fields.value(0) == "VmRSS:") result["rss_bytes"] = fields.value(1).toLongLong() * 1024;
                if (fields.value(0) == "VmHWM:") result["peak_rss_bytes"] = fields.value(1).toLongLong() * 1024;
            }
        }
#endif
        return result;
    };
    auto record = [&](const QString& stage, QJsonObject result) {
        result["stage"] = stage;
        const QByteArray line = QJsonDocument(result).toJson(QJsonDocument::Compact);
        measurements.write(line + '\n'); measurements.flush();
        fprintf(stdout, "DESKTOP_RAM %s\n", line.constData()); fflush(stdout);
    };
    if (args[5] == QLatin1String("pdfium")) {
        record("baseline", memory());
        PdfDocument doc;
        if (!doc.open(args[2])) return 2;
        record("document", memory());
        const int page = qBound(0, args[4].toInt(), doc.pageCount() - 1);
        {
            QMutexLocker lock(&s_pdfiumMutex);
            TR_HOLDER_TAG();
            auto* handle = PageCache::acquire(doc.raw(), page);
            if (!handle) return 2;
            PageCache::PageBorrow borrow(doc.raw(), page, handle);
            auto result = memory();
            result["objects"] = FPDFPage_CountObjects(handle);
            record("page_objects", result);
            if (!PageCache::textPage(doc.raw(), page)) return 2;
            record("text", memory());
        }
        doc.close();
        record("closed", memory());
        return 0;
    }
    MainWindow w;
    w.resize(1400, 900); w.show();
    w.probeSetFastMode(true);
    auto snapshot = [&](const QString& stage) {
        QJsonObject result = memory();
        result["page_cache_proxy_bytes"] = PageCache::totalBytes();
        result["image_cache_bytes"] = PdfRenderer::globalCacheBytes();
        result["gpu_texture_bytes"] = qint64(g_gpuTexBytes.loadRelaxed());
        auto* tab = w.probeCurrentTab();
        auto* cv = w.findChild<ContinuousView*>();
        auto* thumbs = w.findChild<ThumbnailPanel*>();
        int count = 0;
        result["thumbnail_bytes"] = thumbs ? thumbs->bytesThumbs(&count) : 0;
        result["thumbnails"] = count;
        result["continuous_bytes"] = cv ? cv->bytesPageImages() : 0;
        result["continuous_low_bytes"] = cv ? cv->bytesPageLowRes() : 0;
        result["continuous_overlay_bytes"] = cv ? cv->bytesOverlays() : 0;
        result["continuous_pages"] = cv ? cv->countPageImages() : 0;
        result["region_cache_bytes"] = tab ? tab->renderer->regionCacheBytes() : 0;
        result["single_view_bytes"] = tab ? tab->view->bytesHeldImages() : 0;
        qint64 vectorBytes = 0;
        if (tab) for (const auto& layer : tab->vecLayers) if (layer) vectorBytes += layer->approxBytes();
        result["vector_cpu_bytes"] = vectorBytes;
        result["page_handles"] = tab ? PdfCloseTrace::pages(tab->doc->raw()) : 0;
        result["text_handles"] = tab ? PdfCloseTrace::texts(tab->doc->raw()) : 0;
        result["page"] = w.probeCurrentPage();
        result["scale"] = w.probePageImageScale(w.probeCurrentPage());
        record(stage, result);
    };
    spin(100);
    snapshot("baseline");
    w.openFile(args[2]);
    if (!until([&] { return w.probePageCount() > 0 && w.probePageHasImage(0); })) return 1;
    spin(2000);
    snapshot("opened");
    if (!w.screen()->grabWindow(w.winId()).save(out + "/opened.png")) return 2;
    const int pages = qMin(w.probePageCount(), qMax(1, args[4].toInt()));
    for (int page = 1; page < pages; ++page) {
        w.probeScrollToPage(page);
        if (!until([&] { return w.probePageHasImage(page); })) return 1;
        spin(150);
        snapshot(QStringLiteral("page_%1").arg(page));
    }
    spin(2000);
    snapshot("browsed");
    if (!w.screen()->grabWindow(w.winId()).save(out + "/browsed.png")) return 2;
    w.probeCloseTab(0);
    if (!until([&] { return w.probeCloseJobs() == 0; })) return 1;
    snapshot("closed");
    return 0;
}
