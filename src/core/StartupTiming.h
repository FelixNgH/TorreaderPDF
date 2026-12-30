// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include <QElapsedTimer>
#include <QMutex>
#include <QThread>
#include <chrono>
#include <cstdio>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

// Opt-in measurements on the ordinary application path. Write directly to
// stderr so QApplication/plugin/font work before installTextLog is retained.
namespace trstartup {
inline bool enabled() {
    static const bool value = qEnvironmentVariableIsSet("TR_STARTUP_AUDIT");
    return value;
}
struct Clock {
    QElapsedTimer elapsed;
    QMutex mutex;
    qint64 previous = 0;
    Clock() { elapsed.start(); }
};
inline Clock& clock() { static Clock value; return value; }
// Same epoch/units as EditPhaseAudit and ShutdownAudit, including across modules.
inline qint64 steadyNanos() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
#ifdef Q_OS_WIN
inline quint64 filetimeValue(const FILETIME& value) {
    return (quint64(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}
struct WindowsClockIdentity {
    LARGE_INTEGER frequency{};
    DWORD pid = GetCurrentProcessId();
    quint64 creation = 0;
    bool ok = false;
    WindowsClockIdentity() {
        FILETIME born{}, exited{}, kernel{}, user{};
        ok = QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0
            && GetProcessTimes(GetCurrentProcess(), &born, &exited, &kernel, &user);
        creation = filetimeValue(born);
    }
};
#endif
inline void event(const char* name, const char* kind, const char* details = "") {
    if (!enabled()) return;
    auto& value = clock();
    QMutexLocker lock(&value.mutex);
#ifdef Q_OS_WIN
    static const WindowsClockIdentity identity;
    LARGE_INTEGER qpcBefore{}, qpcAfter{};
    FILETIME utcBefore{}, utcAfter{};
#endif
    // Bracket the relative-clock sample; retain the uncertainty, not an assumed
    // common origin between QElapsedTimer and std::chrono::steady_clock.
    const qint64 steadyBefore = steadyNanos();
#ifdef Q_OS_WIN
    GetSystemTimePreciseAsFileTime(&utcBefore);
    const bool beforeOk = QueryPerformanceCounter(&qpcBefore);
#endif
    const qint64 now = value.elapsed.nsecsElapsed();
#ifdef Q_OS_WIN
    const bool afterOk = QueryPerformanceCounter(&qpcAfter);
    GetSystemTimePreciseAsFileTime(&utcAfter);
#endif
    const qint64 steadyAfter = steadyNanos();
    // UTC may step; QPC supplies elapsed time. Emit one record in one CRT call.
    std::fprintf(stderr,
        "[startup-phase] name=%s event=%s ms=%.3f delta_ms=%.3f thread=%llu elapsed_ns=%lld steady_before_ns=%lld steady_ns=%lld"
#ifdef Q_OS_WIN
        " qpc_before=%lld qpc_after=%lld qpc_frequency=%lld utc_before_filetime=%llu utc_after_filetime=%llu pid=%lu creation_filetime=%llu tid=%lu clock_ok=%d"
#endif
        "%s\n",
        name, kind, double(now) / 1e6, double(now - value.previous) / 1e6,
        static_cast<unsigned long long>(reinterpret_cast<quintptr>(QThread::currentThreadId())),
        static_cast<long long>(now), static_cast<long long>(steadyBefore),
        static_cast<long long>(steadyAfter)
#ifdef Q_OS_WIN
        , qpcBefore.QuadPart, qpcAfter.QuadPart, identity.frequency.QuadPart,
        static_cast<unsigned long long>(filetimeValue(utcBefore)),
        static_cast<unsigned long long>(filetimeValue(utcAfter)), identity.pid,
        static_cast<unsigned long long>(identity.creation), GetCurrentThreadId(),
        int(identity.ok && beforeOk && afterOk)
#endif
        , details
        );
    value.previous = now;
    std::fflush(stderr);
}
inline void mark(const char* name) { event(name, "mark"); }
class Scope {
public:
    explicit Scope(const char* name) : m_name(name) { event(m_name, "begin"); }
    ~Scope() { event(m_name, "end"); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    const char* m_name;
};
} // namespace trstartup
