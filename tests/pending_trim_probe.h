#pragma once
#include "core/PdfDocument.h"
#include "core/PdfRenderer.h"
#include "core/PageCache.h"
#include "core/PdfiumLock.h"
#include <QEventLoop>
#include <QSemaphore>
#include <QTimer>
#include <thread>

inline int pendingTrimProbe(const QStringList& args) {
    PdfDocument document;
    if (!document.open(args.value(2))) return 2;
    PdfRenderer renderer;
    renderer.setDocument(&document);
    {
        TimedPdfiumLock lock(__FILE__, __LINE__);
        auto page = PageCache::acquire(document.raw(), 0);
        if (!page) return 2;
        PageCache::PageBorrow borrow(document.raw(), 0, page);
    }
    QSemaphore locked, release;
    std::thread blocker([&] {
        TimedPdfiumLock lock(__FILE__, __LINE__);
        locked.release();
        release.acquire();
    });
    locked.acquire();
    renderer.pageReady(0, QImage());
    QEventLoop loop;
    QTimer::singleShot(400, &loop, &QEventLoop::quit);
    loop.exec();
    const bool queued = trdoc::inflight(document.raw()) > 0;
    // The user accepts a stroke after the trimmer queued, before it obtains PDFium's lock.
    renderer.markAnnotDirty(0);
    release.release();
    blocker.join();
    const bool idle = renderer.waitIdle(3000);
    const bool retained = PageCache::tryAcquire(document.raw(), 0) != nullptr;
    const bool pass = queued && idle && retained;
    fprintf(stdout, "PENDING_TRIM queued=%d idle=%d retained=%d pass=%d\n", queued, idle, retained, pass);
    fflush(stdout);
    return pass ? 0 : 1;
}
