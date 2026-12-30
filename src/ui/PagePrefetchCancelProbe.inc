// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--page-prefetch-cancel-probe")) {
    g_trRealAppPath = true;
    const auto args = QCoreApplication::arguments();
    if (args.size() != 3) return 2;
    PdfDocument document;
    if (!document.open(args[2]) || document.pageCount() < 3) return 2;
    const auto raw = document.raw();
    auto* pool = QThreadPool::globalInstance();
    if (!pool->waitForDone(2000)) return 2;
    const int originalThreads = pool->maxThreadCount();
    pool->setMaxThreadCount(1);

    // Positive control: the real prefetch path must load an uncancelled page.
    PageCache::prefetch(raw, 0);
    const bool controlDrained = trdoc::waitIdle(raw, 2000);
    bool controlLoaded = false;
    {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        controlLoaded = PageCache::tryAcquire(raw, 0) != nullptr;
    }

    // Occupy the sole worker, so cancellation happens before prefetch can run.
    auto entered = std::make_shared<QSemaphore>();
    auto release = std::make_shared<QSemaphore>();
    auto blocker = QtConcurrent::run([entered, release] {
        entered->release();
        return release->tryAcquire(1, 5000);
    });
    const bool blocked = entered->tryAcquire(1, 2000);
    PageCache::prefetch(raw, 1);
    const int queuedTasks = trdoc::inflight(raw);
    trdoc::cancelAll(raw);
    release->release();
    blocker.waitForFinished();
    const bool queuedDrained = trdoc::waitIdle(raw, 2000);
    bool cancelledLoaded = false;
    {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        cancelledLoaded = PageCache::tryAcquire(raw, 1) != nullptr;
    }

    // Requests made after cancellation must not enqueue more page parsing.
    int afterCancelTasks = 0;
    {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        PageCache::prefetch(raw, 2);
        afterCancelTasks = trdoc::inflight(raw);
    }
    const bool afterCancelDrained = trdoc::waitIdle(raw, 2000);
    bool afterCancelLoaded = false;
    {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        afterCancelLoaded = PageCache::tryAcquire(raw, 2) != nullptr;
    }
    const int remaining = trdoc::inflight(raw);
    const bool poolDrained = pool->waitForDone(2000);
    pool->setMaxThreadCount(originalThreads);
    fprintf(stdout, "PREFETCH_CANCEL control_loaded=%d queued_tasks=%d cancelled_loaded=%d "
                    "after_cancel_tasks=%d after_cancel_loaded=%d tasks=%d\n",
            controlLoaded, queuedTasks, cancelledLoaded, afterCancelTasks, afterCancelLoaded, remaining);
    fflush(stdout);
    const bool ok = controlDrained && controlLoaded && blocked && blocker.result()
        && queuedTasks == 1 && queuedDrained && !cancelledLoaded && afterCancelTasks == 0
        && afterCancelDrained && !afterCancelLoaded && remaining == 0 && poolDrained;
    document.close();
    return ok ? 0 : 1;
}
