// Exercise Quality tab activation without changing the saved page number.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--p1-quality-tabs-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 6) return 2;
    QDir().mkpath(args[5]);
    auto until = [](const std::function<bool()>& ready, int ms) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < ms) {
            QEventLoop loop;
            QTimer::singleShot(20, &loop, &QEventLoop::quit);
            loop.exec();
        }
        return ready();
    };
    MainWindow w;
    w.resize(1400, 900);
    w.show();
    w.probeSetFastMode(true);
    for (int i = 0; i < 3; ++i) {
        w.openFile(args[2 + i]);
        if (!until([&] {
                auto* tab = w.probeCurrentTab();
                return tab && tab->doc->isOpen() && tab->annotLayer
                    && w.probePdfHash(i) && tab->vecBuilding.isEmpty();
            }, 6000)) return 2;
    }
    QAction* quality = nullptr;
    for (auto* action : w.findChildren<QAction*>())
        if (action->text() == QStringLiteral("View Quality && Edit Comments")) quality = action;
    if (!quality) return 2;
    int failures = 0;
    const QColor expected[] = {QColor(38, 64, 217), QColor(64, 217, 38), QColor(217, 38, 64)};
    for (int i : {2, 0, 1}) {
        w.probeActivateTab(i);
        auto* tab = w.probeCurrentTab();
        const bool before = tab->view->hasImage();
        int delivered = 0;
        const auto connection = QObject::connect(
            tab->renderer.get(), &PdfRenderer::pageReady, &w,
            [&](int page, QImage image) {
                if (page == tab->currentPage && !image.isNull()) ++delivered;
            });
        if (i == 2) quality->trigger();
        const bool ready = until([&] { return tab->view->hasImage(); }, 4000);
        const QImage shot = w.probeGrabView();
        const bool saved = shot.save(args[5] + QString("/quality_tab%1.png").arg(i));
        const QPoint sample = (tab->view->pdfToWidget(QPointF(300, 200))
                               * tab->view->devicePixelRatioF()).toPoint();
        const QColor color = shot.rect().contains(sample) ? shot.pixelColor(sample) : QColor();
        const bool pixels = color.isValid() && qAbs(color.red() - expected[i].red()) < 4
            && qAbs(color.green() - expected[i].green()) < 4
            && qAbs(color.blue() - expected[i].blue()) < 4;
        const bool ok = ready && pixels && saved && !w.probeIsFastMode()
            && tab->currentPage == 0 && tab->view->currentPage() == 0;
        fprintf(stdout, "P1_QUALITY_TAB tab=%d tabs=%d page=%d before_image=%d image=%d delivered=%d rgb=%d,%d,%d screenshot=%d result=%s\n",
                i, w.probeTabCount(), tab->currentPage, before, ready, delivered,
                color.red(), color.green(), color.blue(), saved, ok ? "PASS" : "FAIL");
        fflush(stdout);
        QObject::disconnect(connection);
        if (!ok) ++failures;
    }
    for (int i = 2; i >= 0; --i) w.probeCloseTab(i);
    if (!until([&] { return w.probeCloseJobs() == 0; }, 6000)) return 2;
    return failures ? 1 : 0;
}
