// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
if (QCoreApplication::arguments().value(1) == QStringLiteral("--document-lifetime-probe")) {
    // Hold a genuine page borrow beyond the existing three-second close budget.
    // The worker is released only AFTER the last PdfDocument owner is destroyed.
    g_trRealAppPath = true;
    const auto args = QCoreApplication::arguments();
    if (args.size() != 3) return 2;
    const int baseline = PdfCloseTrace::liveDocs();
    auto document = std::make_unique<PdfDocument>();
    if (!document->open(args[2])) return 2;
    const auto raw = document->raw();
    FPDF_PAGE page = nullptr;
    {
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        page = PageCache::acquire(raw, 0);
    }
    if (!page) return 2;
    auto release = std::make_shared<QSemaphore>();
    trdoc::Task task(raw, "document-lifetime-regression");
    auto worker = QtConcurrent::run([raw, page, release, task = std::move(task)] {
        const bool released = release->tryAcquire(1, 15000);
        QMutexLocker lock(&s_pdfiumMutex);
        TR_HOLDER_TAG();
        const bool valid = released && FPDF_GetPageCount(raw) > 0 && FPDF_GetPageWidthF(page) > 0;
        PageCache::release(raw, 0, page);
        fprintf(stderr, "DOCUMENT_LIFETIME worker_resource_ok=%d\n", valid);
        fflush(stderr);
        return valid;
    });
    document.reset();
    fprintf(stderr, "DOCUMENT_LIFETIME owner_released tasks=%d live_docs=%d\n",
            trdoc::inflight(raw), PdfCloseTrace::liveDocs() - baseline);
    fflush(stderr);
    release->release();
    QElapsedTimer clock;
    clock.start();
    while ((!worker.isFinished() || PdfCloseTrace::liveDocs() != baseline) && clock.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    const bool ok = worker.isFinished() && worker.result()
        && trdoc::inflight(raw) == 0 && PdfCloseTrace::liveDocs() == baseline;
    fprintf(stdout, "DOCUMENT_LIFETIME %s live_docs=%d\n", ok ? "PASS" : "FAIL",
            PdfCloseTrace::liveDocs() - baseline);
    fflush(stdout);
    return ok ? 0 : 1;
}
