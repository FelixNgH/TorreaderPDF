// Exercise shared menu actions through the same context-menu signals as the UI.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--acceptance-actions-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 4 || !_probeRequireFile(args[2], "acceptance-actions")) return 2;
    const QString out = args[3];
    if (!QDir().mkpath(out)) return 2;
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
    if (!until([&] {
        auto* t = w.probeCurrentTab();
        return t && t->annotLayer && w.probeVisualCount(0) >= 7;
    })) return 1;
    if (!TrCmd::run("view.mode.quality")["ok"].toBool()) return 1;
    auto* t = w.probeCurrentTab();
    if (!until([&] { return !w.probeIsFastMode() && t->view->probeHasPageContent(); })) return 1;
    const int before = w.probeAnnotCountPerPage(0);
    auto frame = [&](const QString& name) {
        spin(150);
        return w.probeGrabView().save(out + '/' + name + ".png");
    };
    if (before < 7 || !frame("before")) return 1;
    auto context = [&](QPointF point, const QString& id, const QString& dialogTitle = QString()) {
        bool triggered = false, dialog = false;
        QTimer poll;
        poll.setInterval(20);
        QObject::connect(&poll, &QTimer::timeout, &w, [&] {
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                dialog = d->windowTitle() == dialogTitle && d->grab().save(out + '/' + id + ".png");
                d->reject();
            } else if (!triggered) {
                auto* m = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!m) return;
                for (auto* a : m->actions()) {
                    if (a->property("cmdId").toString() != id) continue;
                    triggered = true;
                    QTimer::singleShot(0, &w, [a, m] { a->trigger(); m->close(); });
                    break;
                }
            }
        });
        QTimer::singleShot(5000, &poll, [&] {
            if (auto* m = QApplication::activePopupWidget()) m->close();
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) d->reject();
        });
        poll.start();
        t->view->annotationContextRequested(0, point, w.mapToGlobal(QPoint(500, 300)));
        poll.stop();
        return triggered && (dialogTitle.isEmpty() || dialog);
    };
    const bool properties = context(QPointF(400, 110), "markup.properties", "Markup properties");
    const bool editText = context(QPointF(460, 535), "markup.edittext", "Edit text");
    const bool deleted = context(QPointF(400, 110), "markup.delete")
        && until([&] { return w.probeAnnotCountPerPage(0) == before - 1; }) && frame("deleted");
    const bool undo = TrCmd::run("edit.undo")["ok"].toBool()
        && until([&] { return w.probeAnnotCountPerPage(0) == before; }) && frame("undo");
    const bool redo = TrCmd::run("edit.redo")["ok"].toBool()
        && until([&] { return w.probeAnnotCountPerPage(0) == before - 1; }) && frame("redo");
    TrCmd::run("edit.undo");
    until([&] { return w.probeAnnotCountPerPage(0) == before; });
    t->view->annotationPickRequested(0, QPointF(400, 110));
    const bool deleteKey = until([&] { return w.probeHasSelection(); })
        && TrCmd::run("markup.delete.key")["ok"].toBool()
        && until([&] { return w.probeAnnotCountPerPage(0) == before - 1; });
    TrCmd::run("edit.undo");
    until([&] { return w.probeAnnotCountPerPage(0) == before; });
    t->view->annotationPickRequested(0, QPointF(400, 110));
    const bool escape = TrCmd::run("edit.esc")["ok"].toBool() && !w.probeHasSelection();
    const bool pass = properties && editText && deleted && undo && redo && deleteKey && escape;
    fprintf(stdout, "ACCEPTANCE_ACTIONS annot=%d properties=%d edit=%d delete=%d undo=%d redo=%d deleteKey=%d escape=%d pass=%d\n",
            before, properties, editText, deleted, undo, redo, deleteKey, escape, pass);
    fflush(stdout);
    w.probeClearDirty(0);
    w.probeCloseTab(0);
    until([&] { return w.probeCloseJobs() == 0; });
    return pass ? 0 : 1;
}
