if (QCoreApplication::arguments().value(1) == QStringLiteral("--markup-pending-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 6 || !_probeRequireFile(args[2], "markup-pending")) return 2;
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
        while (!ready() && timer.elapsed() < 12000) spin(20);
        return ready();
    };
    w.openFile(args[2]);
    if (!until([&] { return w.probeVisualCount(0) >= 7; })) return 1;
    TrCmd::run(args[4] == "fast" ? "view.mode.fast" : "view.mode.quality");
    spin(500);
    auto* tab = w.probeCurrentTab();
    const int before = w.probeAnnotCountPerPage(0);
    w.probeGrabView().save(args[3] + "/before.png");
    QSemaphore locked;
    auto* blocker = QThread::create([&] {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        locked.release();
        QThread::msleep(3200);
    });
    blocker->start();
    locked.acquire();
    int beats = 0;
    QTimer heartbeat;
    heartbeat.setInterval(20);
    QObject::connect(&heartbeat, &QTimer::timeout, &w, [&] { ++beats; });
    heartbeat.start();
    QElapsedTimer submit; submit.start();
    for (int i = 0; i < 3; ++i)
        tab->view->shapeCommitRequested(0, AnnotTool::Rectangle,
            QPointF(50 + i * 70, 420), QPointF(100 + i * 70, 460));
    tab->view->freehandCommitRequested(0, {QPointF(50, 500), QPointF(110, 520), QPointF(150, 500)});
    const int pending = tab->markupCommits.size();
    const bool dirty = tab->dirty;
    bool closeGuard = true;
    QTimer dialogs;
    if (args[5] == "close") {
        dialogs.setInterval(20);
        QObject::connect(&dialogs, &QTimer::timeout, &w, [&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                closeGuard = tab->markupCommits.isEmpty() && w.probeAnnotCountPerPage(0) == before + 4;
                box->button(QMessageBox::No)->click();
            }
        });
        dialogs.start();
        w.probeCloseTab(0);
    } else {
        TrCmd::run(args[5] == "save" ? "file.save" : "edit.undo");
    }
    const qint64 submitMs = submit.elapsed();
    spin(3000);
    const int lockedBeats = beats;
    heartbeat.stop();
    const bool completed = until([&] {
        if (args[5] == "close") return !w.probeCurrentTab() && w.probeCloseJobs() == 0;
        return tab->markupCommits.isEmpty() && (args[5] == "save"
            ? !tab->dirty && tab->doc->isOpen()
            : w.probeAnnotCountPerPage(0) == before + 3);
    });
    blocker->wait(); delete blocker;
    dialogs.stop();
    int after = -1;
    bool dataOk = closeGuard;
    if (args[5] != "close") {
        if (args[5] == "undo") TrCmd::run("edit.redo");
        dataOk = until([&] { return w.probeAnnotCountPerPage(0) == before + 4; });
        after = w.probeAnnotCountPerPage(0);
        dataOk = until([&] {
            if (w.probeVisualCount(0) < before + 4) return false;
            if (!w.probeIsFastMode()) return tab->view->probeHasPageContent();
            auto* cv = w.findChild<ContinuousView*>();
            return cv && cv->hasPageImage(0);
        }) && dataOk;
        spin(100);
        w.probeGrabView().save(args[3] + "/after.png");
        w.probeClearDirty(0);
        w.probeCloseTab(0);
        until([&] { return w.probeCloseJobs() == 0; });
    }
    const bool pass = pending == 4 && dirty && submitMs < 200 && lockedBeats >= 100 && completed && dataOk;
    fprintf(stdout, "MARKUP_PENDING mode=%s action=%s submit_ms=%lld pending=%d beats=%d before=%d after=%d completed=%d data=%d pass=%d\n",
            qPrintable(args[4]), qPrintable(args[5]), (long long)submitMs, pending, lockedBeats,
            before, after, completed, dataOk, pass);
    fflush(stdout);
    return pass ? 0 : 1;
}
