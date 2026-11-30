// Included inside main(): uses the same application and production UI callbacks.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--render-lifecycle-probe")) {
    const auto args = QCoreApplication::arguments();
    if (args.size() < 6) return 2;
    const QStringList files = {args[2], args[3], args[4]};
    for (const auto& f : files) if (!_probeRequireFile(f, "lifecycle")) return 2;
    const QString out = args[5];
    QDir().mkpath(out);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, out + "/settings");
    const int rounds = args.value(6, "20").toInt();
    const int frameTimeoutMs = qBound(1000, args.value(7, "60000").toInt(), 60000);
    const bool onscreen = args.contains("onscreen");
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready, int ms) {
        QElapsedTimer timer; timer.start();
        while (!ready() && timer.elapsed() < ms) spin(20);
        return ready();
    };
    // Deterministic queue cancellation: six admitted continuous jobs, four workers.
    // Clearing the pool can delete jobs that never enter run()/emit finished().
    if (args.contains("queue")) {
        PdfDocument doc;
        if (!doc.open(files[0])) return 2;
        PdfRenderer renderer;
        renderer.setDocument(&doc);
        for (int i = 0; i < rounds; ++i) {
            for (int p = 0; p < qMin(6, doc.pageCount()); ++p)
                renderer.requestPageForContinuous(p, 0.25);
            renderer.cancelPending();
            spin(100);
        }
        until([&]{ return renderer.probeContinuousRunning() == 0; }, 60000);
        fprintf(stdout, "LIFECYCLE queue outstanding=%d\n", renderer.probeContinuousRunning());
        fflush(stdout);
        return renderer.probeContinuousRunning() == 0 ? 0 : 1;
    }
    const bool native = args.contains("native");
    if (native && !qEnvironmentVariableIsSet("TR_F6_ISOLATED_DESKTOP")) return 2;
    MainWindow w;
    if (!native && !onscreen) {
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.move(-32000, -32000);
    }
    w.resize(1400, 900);
    w.show();
    spin(100);
    int failures = 0;
    auto mode = [&](bool fast) {
        for (auto* action : w.findChildren<QAction*>()) {
            if (action->text() == (fast ? QStringLiteral("View Fast")
                                       : QStringLiteral("View Quality && Edit Comments"))) {
                action->trigger();
                return;
            }
        }
        ++failures;
    };
    auto loaded = [&] {
        auto* t = w.probeCurrentTab();
        return t && t->doc->isOpen() && t->annotLayer;
    };
    auto check = [&](int round, const QString& step, int waitMs = 60000) {
        if (waitMs == 60000) waitMs = frameTimeoutMs;
        QElapsedTimer elapsed; elapsed.start();
        auto visiblePages = [&] {
            QHash<int, QRect> rects;
            auto* cv = w.findChild<ContinuousView*>();
            auto* t = w.probeCurrentTab();
            if (!cv || !t || !t->doc->isOpen()) return rects;
            for (int p = 0; p < t->doc->pageCount(); ++p) {
                const QSizeF size = t->doc->pageSize(p);
                const QPointF a = cv->probeRectCenterInViewport(p, QRectF(0, 0, 0, 0));
                const QPointF b = cv->probeRectCenterInViewport(p, QRectF(QPointF(size.width(), size.height()), QSizeF(0, 0)));
                QRect rect = QRectF(a, b).toAlignedRect().intersected(cv->viewport()->rect());
                if (rect.width() > 20 && rect.height() > 20) rects.insert(p, rect);
            }
            return rects;
        };
        auto contentReady = [&] {
            auto* t = w.probeCurrentTab();
            if (!loaded()) return false;
            if (!w.probeIsFastMode()) return !t->view->currentPageImageSize().isEmpty();
            auto* cv = w.findChild<ContinuousView*>();
            const auto pages = visiblePages();
            if (!cv || pages.isEmpty()) return false;
            for (auto it = pages.cbegin(); it != pages.cend(); ++it)
                if (!cv->probeHasPageContent(it.key())) return false;
            return true;
        };
        auto checkFrame = [&] {
        const bool ready = contentReady();
        QImage im;
        if (w.probeIsFastMode()) {
            // Continuous draws in QAbstractScrollArea::paintEvent. Calling the
            // viewport's grabFramebuffer() invokes its empty paintGL() and
            // overwrites that drawing. Read the rendered FBO without repaintGL.
            auto* cv = w.findChild<ContinuousView*>();
            auto* gl = cv ? qobject_cast<QOpenGLWidget*>(cv->viewport()) : nullptr;
            if (gl && gl->context()) {
                gl->repaint();
                gl->makeCurrent();
                auto* f = gl->context()->functions();
                const QSize size = gl->size() * gl->devicePixelRatioF();
                im = QImage(size, QImage::Format_RGBA8888);
                GLint previous = 0;
                f->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
                f->glBindFramebuffer(GL_FRAMEBUFFER, gl->defaultFramebufferObject());
                f->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE, im.bits());
                f->glBindFramebuffer(GL_FRAMEBUFFER, previous);
                gl->doneCurrent();
                im = im.mirrored();
            }
        } else {
            im = w.probeGrabView();
        }
        im = im.convertToFormat(QImage::Format_RGB32);
        QSet<QRgb> colors;
        QHash<QRgb, int> frequency;
        int samples = 0, dominant = 0;
        // Sample the centre of the reading viewport, excluding all toolbar/sidebar pixels.
        const QRect crop(im.width()/5, im.height()/5, im.width()*3/5, im.height()*3/5);
        for (int y = crop.top(); y < crop.bottom(); y += 2)
            for (int x = crop.left(); x < crop.right(); x += 2) {
                const QRgb color = im.pixel(x,y);
                colors.insert(color);
                dominant = qMax(dominant, ++frequency[color]);
                ++samples;
            }
        bool pagePixels = true;
        if (w.probeIsFastMode()) {
            auto* cv = w.findChild<ContinuousView*>();
            const qreal dpr = cv->viewport()->devicePixelRatioF();
            const auto pages = visiblePages();
            for (auto it = pages.cbegin(); it != pages.cend(); ++it) {
                QRect r(QPoint(qRound(it->left()*dpr), qRound(it->top()*dpr)),
                        QPoint(qRound(it->right()*dpr), qRound(it->bottom()*dpr)));
                r = r.adjusted(3,3,-3,-3).intersected(im.rect());
                // A clipped sliver at the viewport edge is not a useful
                // region for the >10-color page test; exclude it after the
                // safety inset as well as when building visiblePages().
                if (r.width() <= 20 || r.height() <= 20) continue;
                QSet<QRgb> pageColors;
                // Sample every pixel for the per-page color threshold.  Sparse
                // line drawings (notably az4r2) can alias to <=10 colors when
                // sampled on a fixed 2px grid even though the rendered page is
                // visibly detailed, producing a false blank-page failure.
                for (int y = r.top(); y <= r.bottom(); ++y)
                    for (int x = r.left(); x <= r.right(); ++x) pageColors.insert(im.pixel(x,y));
                if (pageColors.size() <= 10) pagePixels = false;
                fprintf(stdout, "LIFECYCLE visible_page=%d rect=%d,%d,%d,%d image=%dx%d dpr=%.2f colors=%lld content=%d\n",
                        it.key(), r.x(), r.y(), r.width(), r.height(), im.width(), im.height(),
                        double(dpr), (long long)pageColors.size(), cv->probeHasPageContent(it.key()));
            }
        } else {
            auto* t = w.probeCurrentTab();
            auto* view = t ? t->view : nullptr;
            if (!view || !t->doc->isOpen()) {
                pagePixels = false;
            } else {
                const QSizeF size = t->doc->pageSize(t->currentPage);
                const qreal dpr = view->devicePixelRatioF();
                const QPointF a = view->pdfToWidget(QPointF(0, 0));
                const QPointF b = view->pdfToWidget(QPointF(size.width(), size.height()));
                QRect r(QPoint(qRound(a.x() * dpr), qRound(a.y() * dpr)),
                        QPoint(qRound(b.x() * dpr), qRound(b.y() * dpr)));
                r = r.adjusted(3, 3, -3, -3).intersected(im.rect());
                QSet<QRgb> pageColors;
                for (int y = r.top(); y <= r.bottom(); y += 2)
                    for (int x = r.left(); x <= r.right(); x += 2)
                        pageColors.insert(im.pixel(x, y));
                pagePixels = r.width() > 20 && r.height() > 20 && pageColors.size() > 10;
                fprintf(stdout, "LIFECYCLE visible_page=%d rect=%d,%d,%d,%d image=%dx%d dpr=%.2f colors=%lld\n",
                        t->currentPage, r.x(), r.y(), r.width(), r.height(), im.width(), im.height(),
                        double(dpr), (long long)pageColors.size());
            }
        }
        const bool ok = ready && pagePixels && !QApplication::activeModalWidget();
        if (!ok && waitMs > 0 && elapsed.elapsed() < waitMs) return false;
        const QString name = QString("%1_%2").arg(round, 2, 10, QLatin1Char('0')).arg(step);
        im.save(out + "/" + name + ".png");
        fprintf(stdout, "LIFECYCLE round=%d step=%s mode=%s ready=%d colors=%lld ink=%.2f%% ms=%lld modal=%d result=%s\n",
                 round, step.toUtf8().constData(), w.probeIsFastMode() ? "fast" : "quality", ready, (long long)colors.size(),
                samples ? 100.0 * (samples - dominant) / samples : 0.0, elapsed.elapsed(),
                 QApplication::activeModalWidget() != nullptr, ok ? "PASS" : "FAIL");
        fflush(stdout);
        if (auto* t = w.probeCurrentTab()) {
            fprintf(stdout, "LIFECYCLE document=%s tabs=%d\n",
                    t->originalPath.toUtf8().constData(), w.probeTabCount());
            fflush(stdout);
        }
        if (!ok) ++failures;
        return true;
        };
        if (waitMs > 0) until(contentReady, waitMs);
        while (!checkFrame()) spin(150);
    };
    auto samePath = [](const QString& a, const QString& b) {
        return QDir::fromNativeSeparators(a) == QDir::fromNativeSeparators(b);
    };
    if (native) {
        auto trigger = [&](const QString& text) {
            for (auto* action : w.findChildren<QAction*>()) {
                if (action->text() != text || !action->isEnabled()) continue;
                action->trigger();
                return true;
            }
            return false;
        };
        auto requestDialog = [&](int round, const char* kind, const QString& path) {
            fprintf(stdout, "NATIVE round=%d dialog=%s path=%s\n", round, kind, path.toUtf8().constData());
            fflush(stdout);
            return trigger(QLatin1String(kind) == QLatin1String("open") ? "Open" : "Save As");
        };
        auto documentIs = [&](const QString& path) {
            return loaded() && samePath(w.probeCurrentTab()->originalPath, path);
        };
        for (int r = 1; r <= rounds; ++r) {
            const QString dest = out + QString("/markup-%1.pdf").arg(r, 2, 10, QLatin1Char('0'));
            if (QFileInfo::exists(dest)) return 2;
            mode(true);
            if (!requestDialog(r, "open", files[0]) || !until([&]{ return documentIs(files[0]); }, 30000)) return 1;
            mode(true);
            if (!w.probeIsFastMode()) return 1;
            check(r, "native_open_fast");
            if (!trigger("Comment Toolbar")) return 1;
            check(r, "native_comment_toolbar", 0);
            mode(false);
            if (w.probeIsFastMode()) return 1;
            check(r, "native_quality_before_draw");
            auto* tab = w.probeCurrentTab();
            const int page = tab->currentPage;
            const int before = w.probeAnnotCountPerPage(page);
            auto* view = tab->view;
            const QSizeF pageSize = tab->doc->pageSize(page);
            const QPointF a = view->pdfToWidget(QPointF(pageSize.width() * 0.22, pageSize.height() * 0.26));
            const QPointF b = view->pdfToWidget(QPointF(pageSize.width() * 0.41, pageSize.height() * 0.40));
            if (!view->rect().contains(a.toPoint()) || !view->rect().contains(b.toPoint())) return 1;
            w.probeSelectAnnotTool(4);
            auto mouse = [&](QEvent::Type type, QPointF pos, Qt::MouseButton button, Qt::MouseButtons buttons) {
                QMouseEvent event(type, pos, view->mapToGlobal(pos), button, buttons, Qt::NoModifier);
                QApplication::sendEvent(view, &event);
            };
            fprintf(stdout, "NATIVE round=%d draw_begin\n", r); fflush(stdout);
            mouse(QEvent::MouseButtonPress, a, Qt::LeftButton, Qt::LeftButton);
            for (int i = 1; i <= 4; ++i)
                mouse(QEvent::MouseMove, a + (b - a) * (i / 4.0), Qt::NoButton, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, b, Qt::LeftButton, Qt::NoButton);
            check(r, "native_after_draw", 0);
            if (!until([&]{ return w.probeAnnotCountPerPage(page) == before + 1; }, 5000)) return 1;
            mode(true);
            check(r, "native_markup_fast");
            mode(false);
            check(r, "native_markup_quality");
            trigger("Comment Toolbar");
            if (!requestDialog(r, "save", dest) || !until([&]{
                auto* current = w.probeCurrentTab();
                return documentIs(dest) && !current->dirty && samePath(current->doc->filePath(), dest);
            }, 45000)) return 1;
            check(r, "native_after_save");
            if (w.probeAnnotCountPerPage(page) != before + 1) return 1;
            fprintf(stdout, "NATIVE round=%d annotations_before=%d annotations_reloaded=%d\n", r, before, before + 1);
            fflush(stdout);
            w.probeCloseTab(0);
            if (!until([&]{ return w.probeTabCount() == 0 && w.probeCloseJobs() == 0; }, 60000)) return 1;
        }
        fprintf(stdout, "LIFECYCLE failures=%d\n", failures); fflush(stdout);
        return failures ? 1 : 0;
    }
    auto clickRecent = [&](const QString& file) {
        const QString name = QFileInfo(file).fileName();
        for (auto* row : w.findChildren<QPushButton*>(QStringLiteral("recentRow"))) {
            if (!row->isVisible()) continue;
            for (const auto* label : row->findChildren<QLabel*>()) {
                if (label->text() != name) continue;
                row->click();
                return true;
            }
        }
        fprintf(stdout, "LIFECYCLE recent_row_missing=%s\n", name.toUtf8().constData());
        fflush(stdout);
        return false;
    };
    auto dialogIsVisible = [&](int round, const QString& actionText, const QString& title) {
        QAction* action = nullptr;
        for (QAction* candidate : w.findChildren<QAction*>())
            if (candidate->text().remove(QLatin1Char('&')) == actionText) {
                action = candidate;
                break;
            }
        if (!action) return false;
        bool seen = false;
        QTimer poll;
        poll.setInterval(20);
        QObject::connect(&poll, &QTimer::timeout, &w, [&] {
            auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
            if (!dialog || dialog->windowTitle() != title) return;
            const QString name = actionText == QLatin1String("Open")
                ? QStringLiteral("%1_dialog_open.png").arg(round, 2, 10, QLatin1Char('0'))
                : QStringLiteral("%1_dialog_saveas.png").arg(round, 2, 10, QLatin1Char('0'));
            seen = dialog->isVisible() && dialog->grab().save(out + QLatin1Char('/') + name);
            dialog->reject();
        });
        poll.start();
        action->trigger();
        poll.stop();
        fprintf(stdout, "LIFECYCLE dialog=%s visible=%d screenshot=%d\n",
                actionText.toUtf8().constData(), seen, seen);
        fflush(stdout);
        return seen;
    };
    for (int r = 1; r <= rounds; ++r) {
        mode(true);
        for (const QString& file : files) w.openFile(file);
        for (int i = 0; i < 6; ++i) {
            const int tab = i % 3;
            w.probeActivateTab(tab);
            if (!until([&] {
                    auto* t = w.probeCurrentTab();
                    return loaded() && t && samePath(t->originalPath, files[tab]);
                }, 30000)) return 1;
            spin(80);
        }
        if (w.probeTabCount() != 3) ++failures;
        for (int i = 0; i < 3; ++i) {
            w.probeActivateTab(i);
            check(r, QString("tab%1_fast").arg(i));
            mode(false);
            check(r, QString("tab%1_quality").arg(i));
            mode(true);
            check(r, QString("tab%1_return").arg(i));
        }
        if (!dialogIsVisible(r, QStringLiteral("Open"), QStringLiteral("Open PDF"))) ++failures;
        if (!dialogIsVisible(r, QStringLiteral("Save As"), QStringLiteral("Save As"))) ++failures;

        // Toggle Comment Toolbar in Quality mode and verify the document canvas
        // remains painted through the dock/layout change.
        w.probeActivateTab(0);
        mode(false);
        check(r, "comment_quality_before");
        bool foundComment = false;
        for (auto* action : w.findChildren<QAction*>())
            if (action->text() == QStringLiteral("Comment Toolbar")) {
                if (action->isChecked()) action->trigger();
                action->trigger();
                foundComment = true;
                break;
            }
        if (!foundComment) ++failures;
        check(r, "comment_quality_on");
        auto* markupTab = w.probeCurrentTab();
        if (markupTab && markupTab->view && markupTab->doc->isOpen()) {
            const int page = markupTab->currentPage;
            const int before = w.probeAnnotCountPerPage(page);
            const QSizeF pageSize = markupTab->doc->pageSize(page);
            auto* view = markupTab->view;
            const QPointF a = view->pdfToWidget(QPointF(pageSize.width() * 0.22,
                                                        pageSize.height() * 0.26));
            const QPointF b = view->pdfToWidget(QPointF(pageSize.width() * 0.41,
                                                        pageSize.height() * 0.40));
            if (!view->rect().contains(a.toPoint()) || !view->rect().contains(b.toPoint())) return 1;
            w.probeSelectAnnotTool(4);
            auto mouse = [&](QEvent::Type type, QPointF pos, Qt::MouseButton button,
                             Qt::MouseButtons buttons) {
                QMouseEvent event(type, pos, view->mapToGlobal(pos), button, buttons, Qt::NoModifier);
                QApplication::sendEvent(view, &event);
            };
            mouse(QEvent::MouseButtonPress, a, Qt::LeftButton, Qt::LeftButton);
            for (int i = 1; i <= 4; ++i)
                mouse(QEvent::MouseMove, a + (b - a) * (i / 4.0), Qt::NoButton, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, b, Qt::LeftButton, Qt::NoButton);
            if (!until([&] { return w.probeAnnotCountPerPage(page) == before + 1; }, 5000)) return 1;
            fprintf(stdout, "LIFECYCLE comment_markup before=%d after=%d\n",
                    before, w.probeAnnotCountPerPage(page));
            fflush(stdout);
            check(r, "comment_markup_after");
        } else {
            ++failures;
        }
        for (auto* action : w.findChildren<QAction*>())
            if (action->text() == QStringLiteral("Comment Toolbar") && action->isChecked()) {
                action->trigger(); break;
            }
        check(r, "comment_quality_off");
        for (int i = 2; i >= 0; --i) {
            w.probeClearDirty(i); w.probeCloseTab(i); spin(50);
            if (i > 0) check(r, QString("after_close_tab%1").arg(i));
        }
        until([&] { return w.probeCloseJobs() == 0; }, 60000);
        if (w.probeTabCount() != 0) ++failures;
        // Click the actual Recent row (queued openPathRequested connection).
        const QString homeShot = out + QStringLiteral("/%1_home_before_recent.png")
                                      .arg(r, 2, 10, QLatin1Char('0'));
        if (!w.grab().save(homeShot)) ++failures;
        if (!clickRecent(files[1])) return 1;
        spin(100);
        check(r, "recent");
        if (!w.probeCurrentTab() || !samePath(w.probeCurrentTab()->originalPath, files[1])) ++failures;
        w.probeCloseTab(0);
        until([&] { return w.probeCloseJobs() == 0; }, 60000);
        mode(true);
        w.openFile(files[2]);
        if (!until(loaded, 30000)) return 1;
        mode(true);
        if (!w.probeIsFastMode()) return 1;
        check(r, "az4r2_alone_fast");
        mode(false);
        if (w.probeIsFastMode()) return 1;
        check(r, "az4r2_alone_quality");
        mode(true);
        if (!w.probeIsFastMode()) return 1;
        check(r, "az4r2_alone_return");
        w.probeCloseTab(0);
        if (!until([&] { return w.probeCloseJobs() == 0 && w.probeTabCount() == 0; }, 60000)) return 1;
        if (failures) break;
    }
    fprintf(stdout, "LIFECYCLE failures=%d\n", failures); fflush(stdout);
    return failures ? 1 : 0;
}
