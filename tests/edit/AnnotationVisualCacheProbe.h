// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include "annotations/AnnotationManager.h"
#include "core/PageCache.h"
#include "core/PdfDocument.h"
#include "core/PdfiumLock.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

namespace annotationVisualCacheProbe {

struct Boundary {
    FPDF_DOCUMENT document = nullptr;
    QtMessageHandler previous = nullptr;
    bool armed = false;
    bool cachedBeforeEviction = false;
    bool evicted = false;
    int boundaryHits = 0;
    int pageLoads = 0;
};

inline Boundary* boundary = nullptr;

inline void message(QtMsgType type, const QMessageLogContext& context, const QString& text) {
    Boundary& state = *boundary;
    if (text.startsWith(QStringLiteral("[pagecache] LOAD page="))) ++state.pageLoads;
    if (state.armed && text.startsWith(QStringLiteral("[guilock]"))
        && text.contains(QStringLiteral("AnnotationManager.cpp"))) {
        state.armed = false;
        ++state.boundaryHits;
        state.cachedBeforeEviction = PageCache::tryAcquire(state.document, 0) != nullptr;
        // TryPdfiumLock emits this existing GUI audit after acquiring the mutex,
        // before loadPageVisuals uses the cache. Invalidate under that mutex to
        // reproduce a page evicted after the earlier, non-borrowing cache check.
        PageCache::invalidate(state.document, 0);
        state.evicted = PageCache::tryAcquire(state.document, 0) == nullptr;
    }
    if (state.previous) {
        state.previous(type, context, text);
    } else {
        const QByteArray bytes = text.toUtf8() + '\n';
        std::fwrite(bytes.constData(), 1, static_cast<size_t>(bytes.size()), stderr);
    }
}

inline bool warm(FPDF_DOCUMENT document) {
    QMutexLocker lock(&s_pdfiumMutex);
    const FPDF_PAGE page = PageCache::acquire(document, 0);
    if (!page) return false;
    PageCache::PageBorrow borrow(document, 0, page);
    return true;
}

inline QJsonObject scan(AnnotationManager& manager) {
    bool capable = false, foreign = false, aborted = false, unloadable = false;
    const auto visuals = manager.loadPageVisuals(0, &capable, &foreign, &aborted, &unloadable);
    return {{"count", static_cast<int>(visuals.size())}, {"capable", capable},
            {"foreign", foreign}, {"aborted", aborted}, {"unloadable", unloadable},
            {"expectedAnnotation", visuals.size() == 1
                && visuals.front().uid == QStringLiteral("cache-race")
                && visuals.front().subtype == FPDF_ANNOT_SQUARE}};
}

inline int run(const QString& source) {
    PdfDocument document;
    QJsonObject result;
    bool passed = false;
    if (document.open(source)) {
        const FPDF_DOCUMENT raw = document.raw();
        const FPDF_DOCUMENT previousActive = PageCache::activeDoc();
        PageCache::setActiveDoc(raw);
        {
            AnnotationManager manager;
            manager.setDocument(raw, source);
            const bool controlWarm = warm(raw);
            const QJsonObject control = scan(manager);
            result.insert("controlWarm", controlWarm);
            result.insert("control", control);

            Boundary state;
            state.document = raw;
            boundary = &state;
            state.previous = qInstallMessageHandler(message);
            state.armed = true;
            const QJsonObject raced = scan(manager);
            qInstallMessageHandler(state.previous);
            boundary = nullptr;
            result.insert("race", raced);
            result.insert("boundaryHits", state.boundaryHits);
            result.insert("cachedBeforeEviction", state.cachedBeforeEviction);
            result.insert("evicted", state.evicted);
            result.insert("racePageLoads", state.pageLoads);
            const bool raceCached = PageCache::tryAcquire(raw, 0) != nullptr;
            result.insert("cachedAfterRace", raceCached);

            const bool retryWarm = warm(raw);
            const QJsonObject retry = scan(manager);
            result.insert("retryWarm", retryWarm);
            result.insert("retry", retry);
            {
                QMutexLocker lock(&s_pdfiumMutex);
                PageCache::invalidate(raw, 0);
            }
            const bool released = PageCache::entryCount() == 0
                && PageCache::doomedCount() == 0 && PageCache::orphanCount() == 0;
            result.insert("allBorrowsReleased", released);
            passed = controlWarm && control.value("expectedAnnotation").toBool()
                && !control.value("aborted").toBool()
                && state.boundaryHits == 1 && state.cachedBeforeEviction && state.evicted
                && state.pageLoads == 0 && !raceCached
                && raced.value("aborted").toBool() && !raced.value("unloadable").toBool()
                && raced.value("count").toInt() == 0 && !raced.value("capable").toBool()
                && retryWarm && retry.value("expectedAnnotation").toBool()
                && !retry.value("aborted").toBool() && released;
        }
        PageCache::setActiveDoc(previousActive);
        document.close();
    } else {
        result.insert("failure", QStringLiteral("Generated annotation fixture did not open"));
    }
    result.insert("ok", passed);
    const QByteArray bytes = QJsonDocument(result).toJson(QJsonDocument::Compact);
    std::fprintf(stdout, "ANNOT_VISUAL_CACHE_RESULT %s\n", bytes.constData());
    std::fflush(stdout);
    return passed ? 0 : 2;
}

} // namespace annotationVisualCacheProbe
