// Deterministic scheduling probes: hold PDFium while the UI cancels/rebinds.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--p1-recovery-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() != 5) return 2;
    PdfDocument doc;
    if (!doc.open(args[2]) || doc.pageCount() < 4) return 2;
    for (int p = 0; p < doc.pageCount(); ++p) doc.pageSize(p);
    PdfRenderer renderer;
    renderer.setDocument(&doc);
    QDir().mkpath(args[3]);
    const QString scenario = args[4];
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready, int ms) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < ms) spin(20);
        return ready();
    };
    if (scenario == QLatin1String("reentry")) {
        ContinuousView view;
        view.resize(800, 600);
        view.show();
        view.setZoom(0.8);
        spin(50);
        {
            QMutexLocker lock(&s_pdfiumMutex);
            TR_HOLDER_TAG();
            view.setDocument(&doc, &renderer);
            spin(250);
            if (!renderer.isContinuousPageActive(0)) return 2;
            renderer.cancelPending();
            view.setDocument(&doc, &renderer);
        }
        const bool recovered = until([&] { return view.hasPageImage(0); }, 6000);
        // Capture the real X11 window; QWidget::grab misses the GL viewport.
        view.viewport()->repaint();
        const bool saved = view.screen()->grabWindow(view.winId()).save(args[3] + "/reentry.png");
        fprintf(stdout, "P1_RECOVERY reentry image=%d screenshot=%d\n", recovered, saved);
        view.clearDocument();
        renderer.cancelPending();
        renderer.waitIdle(6000);
        return recovered && saved ? 0 : 1;
    }
    if (scenario == QLatin1String("region")) {
        const QRect region(0, 0, 320, 240);
        {
            QMutexLocker lock(&s_pdfiumMutex);
            TR_HOLDER_TAG();
            for (int p = 0; p < 4; ++p) {
                renderer.requestPageForContinuous(p, 0.5);
                QThread::msleep(20);
            }
            // All workers are blocked; this task is deleted without run().
            renderer.requestRegion(0, 0.8, region);
            renderer.cancelPending();
        }
        renderer.waitIdle(6000);
        spin(50);
        int delivered = 0;
        QObject::connect(&renderer, &PdfRenderer::regionReady, &renderer,
                         [&](int p, double, QRect r, QImage image) {
            if (p == 0 && r == region && !image.isNull()) {
                ++delivered;
                image.save(args[3] + "/region.png");
            }
        });
        renderer.requestRegion(0, 0.8, region);
        const bool recovered = until([&] { return delivered == 1; }, 6000);
        fprintf(stdout, "P1_RECOVERY region delivered=%d\n", delivered);
        renderer.cancelPending();
        renderer.waitIdle(6000);
        return recovered ? 0 : 1;
    }
    if (scenario == QLatin1String("raster-state")) {
        class RasterStateView : public PdfGpuView {
        public:
            bool clipped = false;
        protected:
            void paintGL() override {
                if (clipped) {
                    // A prior QPainter pass may leave its stencil clip enabled.
                    auto* gl = context()->functions();
                    gl->glEnable(GL_STENCIL_TEST);
                    gl->glStencilFunc(GL_NEVER, 0, 0xff);
                }
                PdfGpuView::paintGL();
            }
        } view;
        view.resize(800, 600);
        view.setLinksDocument(&doc);
        view.setZoom(0.8);
        AnnotVisual annot;
        annot.subtype = FPDF_ANNOT_SQUARE;
        annot.rect = QRectF(350, 220, 120, 80);
        annot.border = 4.0f;
        QHash<int, QList<AnnotVisual>> visuals;
        visuals[0].append(annot);
        view.setVisualsStore(&visuals);
        QImage page(600, 400, QImage::Format_ARGB32);
        page.fill(Qt::white);
        {
            QPainter p(&page);
            p.fillRect(0, 0, 300, 200, QColor(30, 80, 200));
            p.fillRect(300, 0, 300, 200, QColor(30, 180, 80));
        }
        view.setPage(0, page, QSizeF(600, 400));
        view.show();
        spin(100);
        const auto before = view.grabFramebuffer();
        before.save(args[3] + "/raster_before.png");
        view.clipped = true;
        view.resize(820, 620);
        spin(100);
        const auto after = view.grabFramebuffer();
        after.save(args[3] + "/raster_after.png");
        const QPoint sample = view.pdfToWidget(QPointF(150, 100)).toPoint();
        const QColor color = after.pixelColor(sample * view.devicePixelRatioF());
        int redPixels = 0;
        for (int y = 0; y < after.height(); ++y)
            for (int x = 0; x < after.width(); ++x) {
                const QColor c = after.pixelColor(x, y);
                if (c.red() > 200 && c.green() < 60 && c.blue() < 60) ++redPixels;
            }
        const bool ok = color.blue() > 150 && color.red() < 60 && redPixels > 100;
        fprintf(stdout, "P1_RECOVERY raster-state rgb=%d,%d,%d markup=%d image=%d\n",
                color.red(), color.green(), color.blue(), redPixels, ok);
        return ok ? 0 : 1;
    }
    return 2;
}
