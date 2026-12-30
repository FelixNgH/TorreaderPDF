#pragma once
#include "comment_tools_probe.h"
#include "core/PdfiumLock.h"
#include "ui/CommandRegistry.h"
#include <QMessageBox>
#include <QSemaphore>
#include <QThread>

inline int textMarkupQueueProbe(const QStringList& args) {
    if (args.size() != 7 || !QFile::exists(args[2]) || !QDir().mkpath(args[3])) return 2;
    MainWindow window;
    window.resize(1280, 900);
    window.show();
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto until = [&](const std::function<bool()>& ready) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < 12000) spin(10);
        return ready();
    };
    window.openFile(args[2]);
    if (!until([&] { return window.probeVisualCount(0) == 7; })) return 1;
    window.probeSetFastMode(args[4] == "fast");
    spin(400);
    auto* tab = window.probeCurrentTab();
    window.probeGrabView().save(args[3] + "/before.png");
    QSemaphore locked;
    auto* blocker = QThread::create([&] {
        QMutexLocker lock(&s_pdfiumMutex);
        locked.release();
        QThread::msleep(700);
    });
    int beats = 0;
    QTimer heartbeat;
    heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, &window, [&] { ++beats; });
    QElapsedTimer submit;
    QTimer dialog;
    dialog.setInterval(20);
    QObject::connect(&dialog, &QTimer::timeout, &window, [&] {
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (!widget->isVisible()) continue;
            auto* edit = widget->findChild<QPlainTextEdit*>();
            auto* buttons = widget->findChild<QDialogButtonBox*>();
            if (!edit || !buttons) continue;
            dialog.stop();
            edit->setPlainText("Queued\nsecond line");
            blocker->start();
            locked.acquire();
            heartbeat.start();
            submit.start();
            buttons->button(QDialogButtonBox::Ok)->click();
            return;
        }
    });
    dialog.start();
    if (args[5] == "text") tab->view->textBoxRequested(0, QRectF(60, 600, 200, 50));
    else tab->view->noteRequested(0, QPointF(60, 600));
    const qint64 submitMs = submit.isValid() ? submit.elapsed() : 99999;
    const int pending = tab->markupCommits.size();
    bool closeGuard = true;
    QTimer closeDialog;
    if (args[6] == "close") {
        closeDialog.setInterval(10);
        QObject::connect(&closeDialog, &QTimer::timeout, &window, [&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                closeGuard = tab->markupCommits.isEmpty() && window.probeAnnotCountPerPage(0) == 8;
                box->button(QMessageBox::No)->click();
            }
        });
        closeDialog.start();
        window.probeCloseTab(0);
    } else TrCmd::run(args[6] == "save" ? "file.save" : "edit.undo");
    spin(500);
    const int lockedBeats = beats;
    const bool completed = until([&] {
        if (args[6] == "close") return !window.probeCurrentTab() && window.probeCloseJobs() == 0;
        return tab->markupCommits.isEmpty() && (args[6] == "save"
            ? !tab->dirty : window.probeAnnotCountPerPage(0) == 7);
    });
    blocker->wait(); delete blocker;
    heartbeat.stop(); closeDialog.stop();
    bool data = closeGuard;
    if (args[6] != "close") {
        if (args[6] == "undo") TrCmd::run("edit.redo");
        data = until([&] { return window.probeAnnotCountPerPage(0) == 8; });
        spin(200);
        window.probeGrabView().save(args[3] + "/after.png");
        window.probeClearDirty(0);
        window.probeCloseTab(0);
        until([&] { return window.probeCloseJobs() == 0; });
    }
    const bool pass = submitMs < 200 && pending == 1 && lockedBeats >= 35 && completed && data;
    fprintf(stdout, "TEXT_QUEUE mode=%s kind=%s action=%s submit_ms=%lld pending=%d beats=%d completed=%d data=%d pass=%d\n",
            qPrintable(args[4]), qPrintable(args[5]), qPrintable(args[6]), (long long)submitMs,
            pending, lockedBeats, completed, data, pass);
    fflush(stdout);
    return pass ? 0 : 1;
}
