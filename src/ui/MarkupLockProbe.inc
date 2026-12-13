if (QCoreApplication::arguments().value(1) == QStringLiteral("--markup-lock-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 4 || !_probeRequireFile(args[2], "markup-lock")) return 2;
    QDir().mkpath(args[3]);
    MainWindow w;
    w.resize(1280, 800);
    w.show();
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready) {
        QElapsedTimer timer; timer.start();
        while (!ready() && timer.elapsed() < 10000) spin(20);
        return ready();
    };
    w.openFile(args[2]);
    if (!until([&] { return w.probeCurrentTab() && w.probeVisualCount(0) >= 7; })) return 1;
    TrCmd::run("view.mode.quality");
    auto* tab = w.probeCurrentTab();
    if (!until([&] { return tab->view->probeHasPageContent(); })) return 1;
    spin(300);
    const int before = w.probeAnnotCountPerPage(0);
    const auto frameBefore = w.probeGrabView();
    frameBefore.save(args[3] + "/before.png");
    QSemaphore locked;
    auto* blocker = QThread::create([&] {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        locked.release();
        QThread::msleep(700);
    });
    blocker->start();
    locked.acquire();
    QElapsedTimer submit; submit.start();
    for (int i = 0; i < 3; ++i)
        tab->view->shapeCommitRequested(0, AnnotTool::Rectangle,
            QPointF(50 + i * 70, 420), QPointF(100 + i * 70, 460));
    tab->view->freehandCommitRequested(0, {QPointF(50, 500), QPointF(110, 520), QPointF(150, 500)});
    const qint64 submitMs = submit.elapsed();
    const bool completed = until([&] { return w.probeAnnotCountPerPage(0) == before + 4; });
    blocker->wait();
    delete blocker;
    spin(200);
    w.probeGrabView().save(args[3] + "/after.png");
    const bool pass = submitMs < 200 && completed;
    fprintf(stdout, "MARKUP_LOCK submit_ms=%lld before=%d after=%d completed=%d pass=%d\n",
            (long long)submitMs, before, w.probeAnnotCountPerPage(0), completed, pass);
    fflush(stdout);
    w.probeClearDirty(0);
    w.probeCloseTab(0);
    until([&] { return w.probeCloseJobs() == 0; });
    return pass ? 0 : 1;
}
