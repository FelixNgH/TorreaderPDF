#pragma once
#include "ui/MainWindow.h"
#include "ui/ContinuousView.h"
#include "ui/PdfGpuView.h"
#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileDialog>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextStream>
#include <QTimer>

// Checklist 13.6: select the real tools, draw through each visible view, then save.
inline int commentToolsProbe(const QStringList& args) {
    const QString pdf = args.value(2), directory = args.value(3);
    if (!QFile::exists(pdf) || !QDir().mkpath(directory)) return 2;
    const bool fast = args.value(4) == QLatin1String("fast");
    MainWindow window;
    window.resize(1280, 900);
    window.show();
    auto spin = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    auto waitFor = [&](const std::function<bool()>& ready) {
        QElapsedTimer clock; clock.start();
        while (!ready() && clock.elapsed() < 15000) spin(25);
        return ready();
    };
    window.openFile(pdf);
    if (!waitFor([&] { return window.probePageCount() > 0 && window.probePageHasImage(0); })) return 1;
    window.probeSetFastMode(fast);
    window.probeSetView(fast, 100, 1);
    spin(800);
    auto* continuous = window.findChild<ContinuousView*>();
    auto* single = qobject_cast<PdfGpuView*>(window.probeCurrentView());
    if (!continuous || !single) return 1;
    const QSizeF pageSize = continuous->pageSizePt(0);
    const int initial = window.probeAnnotCount();
    QTextStream out(stdout);
    struct Tool { int id; const char* name; };
    const Tool tools[] = {{2,"Line"}, {3,"Arrow"}, {4,"Rectangle"}, {5,"Ellipse"},
                          {6,"Cloud"}, {7,"Text"}, {8,"Freehand"}, {9,"Highlight"}};
    int step = 0;
    for (const auto& tool : tools) {
        window.probeSelectAnnotTool(tool.id);
        spin(50);
        if (window.probeContinuousVisible() != fast) {
            out << "COMMENT_TOOLS FAIL tool=" << tool.name << " requested_fast=" << fast
                << " actual_fast=" << window.probeContinuousVisible() << "\n";
            window.grab().save(directory + "/mode-changed.png");
            return 1;
        }
        QWidget* target = fast ? continuous->viewport() : single;
        auto position = [&](QPointF point) {
            return fast ? continuous->probeRectCenterInViewport(0, QRectF(point, QSizeF(0, 0)))
                        : single->pdfToWidget(point);
        };
        const QPointF a = position({pageSize.width() * (0.1 + (step % 2) * 0.4),
                                   pageSize.height() * (0.12 + (step / 2) * 0.15)});
        const QPointF b = a + QPointF(110, 45);
        auto mouse = [&](QEvent::Type type, QPointF point, Qt::MouseButton button, Qt::MouseButtons held) {
            QMouseEvent event(type, point, target->mapToGlobal(point.toPoint()), button, held, Qt::NoModifier);
            QApplication::sendEvent(target, &event);
        };
        QTimer dialog;
        dialog.setInterval(30);
        QObject::connect(&dialog, &QTimer::timeout, [&] {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (!widget->isVisible()) continue;
                auto* edit = widget->findChild<QPlainTextEdit*>();
                auto* buttons = widget->findChild<QDialogButtonBox*>();
                if (edit && buttons && buttons->button(QDialogButtonBox::Ok)) {
                    edit->setPlainText("Comment\nsecond line");
                    buttons->button(QDialogButtonBox::Ok)->click();
                }
            }
        });
        dialog.start();
        mouse(QEvent::MouseButtonPress, a, Qt::LeftButton, Qt::LeftButton);
        for (int i = 1; i <= 5; ++i)
            mouse(QEvent::MouseMove, a + (b-a) * (i/5.0), Qt::NoButton, Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease, b, Qt::LeftButton, Qt::NoButton);
        dialog.stop();
        ++step;
        const bool added = waitFor([&] { return window.probeAnnotCount() == initial + step
                                             && window.probeVisualCount(0) >= initial + step; });
        spin(150);
        const bool shown = window.probeGrabView().save(directory + "/" + tool.name + ".png");
        out << "COMMENT_TOOLS tool=" << tool.name << " fast=" << window.probeContinuousVisible()
            << " added=" << added << " shot=" << shown << "\n"; out.flush();
        if (!added || !shown || window.probeContinuousVisible() != fast) return 1;
    }
    QImage image(32, 32, QImage::Format_RGB32);
    for (int y=0; y<32; ++y) for (int x=0; x<32; ++x)
        image.setPixelColor(x, y, QColor(x*8, y*8, 200));
    const QString imagePath = QDir(directory).absoluteFilePath("stamp.png");
    image.save(imagePath);
    QTimer dialog;
    dialog.setInterval(30);
    QObject::connect(&dialog, &QTimer::timeout, [&] {
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (auto* file = qobject_cast<QFileDialog*>(widget); file && file->isVisible()) {
                file->selectFile(imagePath);
                QMetaObject::invokeMethod(file, "accept");
            }
        }
    });
    QAction* insert = nullptr;
    for (auto* action : window.findChildren<QAction*>())
        if (action->property("cmdId").toString() == QLatin1String("markup.image")) insert = action;
    if (!insert) return 1;
    dialog.start(); insert->trigger(); dialog.stop();
    if (!waitFor([&] { return window.probeAnnotCount() == initial + 9; })) return 1;
    QString error;
    const bool saved = window.probeSaveViaGuiAsync(&error);
    spin(500);
    const bool shot = window.probeGrabView().save(directory + "/Image.png");
    out << "COMMENT_TOOLS mode=" << (fast ? "fast" : "quality") << " tools=9 initial=" << initial
        << " final=" << window.probeAnnotCount() << " saved=" << saved << " error=" << error << "\n";
    if (!saved || !error.isEmpty() || !shot || window.probeContinuousVisible() != fast) return 1;
    out << "COMMENT_TOOLS PASS\n";
    return 0;
}
