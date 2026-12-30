// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include "core/PdfRenderer.h"
#include <QThread>
#include <array>
#include <cstdio>

// Occupy both production pools past the normal close budget. The weak reference
// observes renderer-state destruction without dereferencing a destroyed renderer.
// No PDFium call is made on a handle after its close has been observed.
inline int runRendererTeardownProbe(PdfDocument& document) {
    struct Result {
        bool started = false;
        bool stateAlive = false;
        bool handleAcquired = false;
        bool handleAlive = false;
    };
    std::array<Result, 2> results;
    std::atomic<int> completed{0};
    QSemaphore started;
    auto renderer = std::make_unique<PdfRenderer>();
    renderer->setDocument(&document);
    const std::weak_ptr<QAtomicInt> state = renderer->m_continuousGen;
    const bool poolEnabled = !qEnvironmentVariableIsEmpty("TORREADER_POOL_ON");
    const int baselineDocs = PdfCloseTrace::liveDocs();
    std::array<QThreadPool*, 2> pools{&renderer->m_mainPool, &renderer->m_thumbPool};
    for (int index = 0; index < 2; ++index) {
        // This is an ownership test, not a scheduling/performance measurement.
        pools[index]->setThreadPriority(QThread::NormalPriority);
        pools[index]->start(QRunnable::create([&, index, owner = renderer.get(), state] {
            auto& result = results[index];
            const auto handle = owner->borrowPoolHandle();
            result.handleAcquired = handle != nullptr;
            QElapsedTimer hold;
            hold.start();
            result.started = true;
            started.release();
            // The timeout bounds the test, not the production shutdown. In the
            // broken implementation destruction of state releases this barrier
            // early, so the worker can report the failure without a UAF.
            while (!state.expired() && hold.elapsed() < 6000)
                QThread::msleep(2);
            result.stateAlive = !state.expired();
            result.handleAlive = !handle || PdfCloseTrace::pages(handle) >= 0;
            if (result.stateAlive && result.handleAlive && handle)
                owner->returnPoolHandle(handle);
            fprintf(stderr,
                "RENDERER_TEARDOWN pool=%s state_alive=%d handle_acquired=%d handle_alive=%d hold_ms=%lld\n",
                index == 0 ? "main" : "thumbnail", result.stateAlive,
                result.handleAcquired, result.handleAlive, hold.elapsed());
            fflush(stderr);
            completed.fetch_add(1, std::memory_order_release);
        }));
    }
    const bool bothStarted = started.tryAcquire(2, 10000);
    renderer->prepareForClose();
    renderer->shutdownHeavy();
    const int completedAtShutdown = completed.load(std::memory_order_acquire);
    fprintf(stderr, "RENDERER_TEARDOWN shutdown_returned completed=%d expected=2 both_started=%d pool_enabled=%d\n",
            completedAtShutdown, bothStarted, poolEnabled);
    fflush(stderr);
    renderer.reset();
    bool ok = bothStarted && completedAtShutdown == 2;
    for (const auto& result : results)
        ok = ok && result.started && result.stateAlive && result.handleAlive
            && (result.handleAcquired == poolEnabled);
    const int remainingDocs = PdfCloseTrace::liveDocs() - baselineDocs;
    ok = ok && completed.load(std::memory_order_acquire) == 2 && state.expired() && remainingDocs == 0;
    fprintf(stdout, "RENDERER_TEARDOWN %s completed=%d remaining_docs=%d\n",
            ok ? "PASS" : "FAIL", completed.load(std::memory_order_acquire), remainingDocs);
    fflush(stdout);
    return ok ? 0 : 1;
}
