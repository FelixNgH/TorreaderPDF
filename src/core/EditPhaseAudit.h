// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include <QDebug>
#include <QElapsedTimer>
#include <QThread>
#include <chrono>
#include <cstdio>

// Diagnostic only: the host and optional Edit DLL use the same steady-clock
// epoch, rather than independent elapsed timers. No paths/text/PDF bytes are
// logged. A zero generation is unspecified (the backend has no UI generation).
namespace tr::editphase {
inline bool enabled() {
    static const bool value = qEnvironmentVariableIsSet("TR_EDIT_PHASE_AUDIT");
    return value;
}
// DE 29/12 08h55: the per-pump events (pump-events, pump-sleep) fire hundreds of thousands of times per
// run and filled the disk. They are logged only when TR_EDIT_PHASE_AUDIT_PUMP is also set.
inline bool pumpEnabled() {
    static const bool value = enabled() && qEnvironmentVariableIsSet("TR_EDIT_PHASE_AUDIT_PUMP");
    return value;
}
inline quint64 nowNs() {
    return static_cast<quint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
inline void write(const char* name, const char* event, quint64 id, quint64 now,
                  quint64 thread, quint64 document, quint64 revision, int page, quint64 generation) {
    std::fprintf(stderr,
        "[edit-phase] name=%s event=%s id=%llu steady_ns=%llu thread=%llu doc=%llu revision=%llu page=%d generation=%llu\n",
        name, event, static_cast<unsigned long long>(id), static_cast<unsigned long long>(now),
        static_cast<unsigned long long>(thread), static_cast<unsigned long long>(document),
        static_cast<unsigned long long>(revision), page, static_cast<unsigned long long>(generation));
    std::fflush(stderr);
}
class Scope {
public:
    explicit Scope(const char* name, quint64 document=0, quint64 revision=0,
                   int page=-1, quint64 generation=0, bool permit=true)
        : m_name(name), m_document(document), m_revision(revision), m_page(page),
          m_generation(generation), m_enabled(permit && enabled()) {
        if (!m_enabled) return;
        m_id=nowNs();
        m_thread=static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
        write(m_name,"begin",m_id,m_id,m_thread,m_document,m_revision,m_page,m_generation);
    }
    ~Scope() { finish(); }
    void finish() {
        if (!m_enabled) return;
        m_enabled=false;
        write(m_name,"end",m_id,nowNs(),m_thread,m_document,m_revision,m_page,m_generation);
    }
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
private:
    const char* m_name;
    quint64 m_document, m_revision;
    int m_page;
    quint64 m_generation, m_id=0, m_thread=0;
    bool m_enabled;
};
// E15 (DE 16/12 10h40): wall time of one step of the text-edit pipeline. Logs ONLY when the step
// exceeds 100 ms (one qInfo line "[edit-step-slow]"), so it is silent on a healthy run and needs no env switch.
class SlowStep {
public:
    static constexpr qint64 thresholdMs = 100;
    explicit SlowStep(const char* name) : m_name(name) { m_clock.start(); }
    ~SlowStep() {
        const qint64 ms = m_clock.elapsed();
        // DE 18/12: khi TR_EDIT_PHASE_AUDIT bat, ghi MOI buoc (khong chi buoc > 100 ms) de tach thoi gian Delete.
        if (ms > thresholdMs || enabled())
            qInfo().noquote() << "[edit-step-slow] name=" << m_name << "ms=" << ms
                              << "thread=" << static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    }
    SlowStep(const SlowStep&) = delete;
    SlowStep& operator=(const SlowStep&) = delete;
private:
    const char* m_name;
    QElapsedTimer m_clock;
};
inline void mark(const char* name, quint64 document=0, quint64 revision=0,
                 int page=-1, quint64 generation=0) {
    if (!enabled()) return;
    const auto now=nowNs();
    const auto thread=static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    write(name,"mark",now,now,thread,document,revision,page,generation);
}
} // namespace tr::editphase
