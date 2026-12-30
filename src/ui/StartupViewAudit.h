// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include "MainWindow.h"
#include "ContinuousView.h"
#include "core/Bisect.h"
#include "core/StartupTiming.h"
#include "edit/EditGate.h"
#include <QAction>
#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

// Supplemental raster/cache evidence only. No framebuffer presentation claim,
// event dispatch, scroll restoration, repaint or renderer request is made here.
class StartupViewAudit final : public QObject {
public:
    explicit StartupViewAudit(MainWindow& window)
        : QObject(&window), m_window(window),
          m_raster(qEnvironmentVariable("TR_STARTUP_AUDIT_RASTER")),
          m_state(qEnvironmentVariable("TR_STARTUP_AUDIT_STATE"))
    {
        if (!m_state.isEmpty() && QFileInfo::exists(m_state)) {
            std::fprintf(stderr, "[startup-audit] refusing existing guard report\n");
            std::fflush(stderr);
            m_state.clear();
        }
        if (m_state.isEmpty()) return;
        recordGuards("initial-open-returned");
        auto* checkpoints = new QTimer(this);
        checkpoints->setInterval(500);
        QObject::connect(checkpoints, &QTimer::timeout, this, [this, checkpoints] {
            if (m_samples.size() < 10) recordGuards("checkpoint");
            if (m_samples.size() >= 10) checkpoints->stop();
        });
        checkpoints->start();
        QObject::connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            if (m_samples.isEmpty() || m_samples.last().toObject().value("reason").toString() != QLatin1String("before-timed-close"))
                recordGuards("before-event-loop-exit");
        });
    }

    void recordGuards(const char* reason)
    {
        if (m_state.isEmpty() || m_finalized || m_samples.size() >= 12) return;
        // closeEvent can dispatch queued events while draining background work.
        // Freeze the last pre-close observation before that nested event loop.
        m_finalized = qstrcmp(reason, "before-timed-close") == 0
            || qstrcmp(reason, "before-event-loop-exit") == 0;
        auto* found = m_window.findChild<ContinuousView*>();
        auto* current = m_window.continuousViewForProbe();
        auto* tab = m_window.probeCurrentTab();
        const bool visible = m_window.probeContinuousVisible();
        const bool hasImage = found && found->hasPageImage(0);
        const bool scaleMatches = found && found->pageImageScale(0) + .01 >=
            found->zoom() * found->devicePixelRatioF();
        const QJsonObject guards{{"continuousVisible", visible}, {"viewFound", found != nullptr},
            {"hasPage0Image", hasImage}, {"targetScaleMatched", scaleMatches}};
        m_samples.append(QJsonObject{
            {"reason", QString::fromLatin1(reason)}, {"atStartupMs", nowMs()},
            {"viewCount", m_window.findChildren<ContinuousView*>().size()},
            {"foundViewId", pointerId(found)}, {"currentViewId", pointerId(current)},
            {"foundViewIsCurrent", found == current},
            {"tabSerial", tab ? QString::number(tab->serial) : QString()},
            {"foundViewDocumentIsCurrent", tab && found && found->document() == tab->doc.get()},
            {"currentViewDocumentIsCurrent", tab && current && current->document() == tab->doc.get()},
            {"foundView", found ? found->probeStartupState() : QJsonObject()},
            {"currentView", current ? current->probeStartupState() : QJsonObject()},
            {"readinessGuards", guards}, {"ready", visible && found && hasImage && scaleMatches}});
        auto* edit = m_window.findChild<QAction*>(QStringLiteral("contentEditEntry"));
        QJsonObject flags;
        int flagCount = 0;
        const auto* names = trBisectFlags(&flagCount);
        for (int i = 0; i < flagCount; ++i)
            flags.insert(QString::fromLatin1(names[i].env), trBisect(names[i].env));
        const QJsonObject report{
            {"method", "Read-only ordinary-startup guard checkpoints"},
            {"nativeVisibilityVerified", false}, {"renderKickRequested", false},
            {"platform", QGuiApplication::platformName()},
            {"profileRoot", qEnvironmentVariable("TR_STARTUP_AUDIT_PROFILE")},
            {"settingsFile", QSettings().fileName()},
            {"organizationName", QCoreApplication::organizationName()},
            {"cacheLocation", QStandardPaths::writableLocation(QStandardPaths::CacheLocation)},
            {"genericCacheLocation", QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)},
            {"appDataLocation", QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)},
            {"extensionSettingsFile", extfeat::settings().fileName()},
            {"effectiveBisectFlags", flags},
            {"fastMode", m_window.probeIsFastMode()}, {"editGateEnabled", tr::edit::EditGate::enabled()},
            {"editActionFound", edit != nullptr}, {"editActionChecked", edit && edit->isChecked()},
            {"editActionEnabled", edit && edit->isEnabled()},
            {"mainWindowRect", QJsonObject{{"x", m_window.x()}, {"y", m_window.y()},
                {"width", m_window.width()}, {"height", m_window.height()}}},
            {"mainWindowFrameWidth", m_window.frameGeometry().width()},
            {"mainWindowFrameHeight", m_window.frameGeometry().height()},
            {"samples", m_samples}};
        QSaveFile file(m_state);
        const auto data = QJsonDocument(report).toJson();
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            std::fprintf(stderr, "[startup-audit] guard report write failed\n");
            std::fflush(stderr);
        }
    }

    void captureRaster(ContinuousView* view)
    {
        recordGuards("target-raster-ready");
        if (m_raster.isEmpty() || !view || m_rasterAttempted) return;
        m_rasterAttempted = true;
        if (QFileInfo::exists(m_raster) || QFileInfo::exists(m_raster + ".json")) {
            std::fprintf(stderr, "[startup-audit] refusing existing raster evidence\n");
            std::fflush(stderr);
            return;
        }
        const double captured = nowMs();
        const QJsonObject before = view->probeStartupState();
        int pagesDrawn = 0, pagesWithPixmap = 0;
        const QImage image = view->probeSnapshotViewport(&pagesDrawn, &pagesWithPixmap);
        const auto page = before.value("page0Rect").toObject();
        const QRect visible = QRect(page.value("x").toInt(), page.value("y").toInt(),
            page.value("width").toInt(), page.value("height").toInt()).intersected(image.rect());
        int ink = 0;
        for (int y = visible.top(); y <= visible.bottom(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = visible.left(); x <= visible.right(); ++x)
                if (qRed(line[x]) < 245 || qGreen(line[x]) < 245 || qBlue(line[x]) < 245) ++ink;
        }
        const bool saved = !image.isNull() && image.save(m_raster, "PNG");
        const QJsonObject after = view->probeStartupState();
        const QJsonObject report{
            {"method", "ContinuousView::probeSnapshotViewport"}, {"rasterOnly", true},
            {"vectorOverlayIncluded", false}, {"nativeVisibilityVerified", false},
            {"renderKickRequested", false}, {"repaintRequested", false},
            {"capturedAtStartupMs", captured}, {"completedAtStartupMs", nowMs()},
            {"viewId", pointerId(view)}, {"page", 0}, {"saved", saved},
            {"width", image.width()}, {"height", image.height()},
            {"pagesDrawn", pagesDrawn}, {"pagesWithPixmap", pagesWithPixmap}, {"inkPixels", ink},
            {"zoom", before.value("zoom")}, {"devicePixelRatio", before.value("devicePixelRatio")},
            {"page0Rect", page}, {"stateBefore", before}, {"stateAfter", after}};
        QFile metadata(m_raster + ".json");
        const auto data = QJsonDocument(report).toJson();
        if (!metadata.open(QIODevice::WriteOnly | QIODevice::NewOnly) || metadata.write(data) != data.size()) {
            std::fprintf(stderr, "[startup-audit] raster metadata write failed\n");
            std::fflush(stderr);
        }
    }

private:
    static double nowMs() { return double(trstartup::clock().elapsed.nsecsElapsed()) / 1e6; }
    static QString pointerId(const void* pointer) {
        return pointer ? QString::number(reinterpret_cast<quintptr>(pointer), 16) : QString();
    }
    MainWindow& m_window;
    QString m_raster;
    QString m_state;
    QJsonArray m_samples;
    bool m_rasterAttempted = false;
    bool m_finalized = false;
};
