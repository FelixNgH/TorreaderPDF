// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include <QtGlobal>
#include <cerrno>
#include <chrono>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <QThread>
#include <unistd.h>
#endif

// Opt-in exit attribution, independent of the Qt log handler, its mutex/file,
// and CRT stream buffers. A self-termination request cannot prove OS exit:
// observers must retain an owned process handle and wait for it to signal.
namespace tr::shutdownaudit {
inline bool enabled() {
    static const bool value = qEnvironmentVariableIsSet("TR_EDIT_SHUTDOWN_AUDIT");
    return value;
}

inline void mark(const char* name, const char* event, const char* route,
                 int rc, qint64 result = -1, quint64 error = 0) {
    if (!enabled()) return;
    const int savedErrno = errno;
#ifdef Q_OS_WIN
    const DWORD savedError = ::GetLastError();
    static const quint64 creation = [] {
        FILETIME born{}, exited{}, kernel{}, user{};
        if (!::GetProcessTimes(::GetCurrentProcess(), &born, &exited, &kernel, &user))
            return quint64(0);
        return (quint64(born.dwHighDateTime) << 32) | born.dwLowDateTime;
    }();
    const auto pid = static_cast<quint64>(::GetCurrentProcessId());
    const auto thread = static_cast<quint64>(::GetCurrentThreadId());
#else
    constexpr quint64 creation = 0; // Windows FILETIME is unavailable here.
    const auto pid = static_cast<quint64>(::getpid());
    const auto thread = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
#endif
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    char line[512];
    const int size = std::snprintf(line, sizeof line,
        "[shutdown-phase] name=%s event=%s route=%s steady_ns=%llu pid=%llu creation_filetime=%llu thread=%llu rc=%d result=%lld error=%llu\n",
        name, event, route, static_cast<unsigned long long>(now),
        static_cast<unsigned long long>(pid), static_cast<unsigned long long>(creation),
        static_cast<unsigned long long>(thread), rc, static_cast<long long>(result),
        static_cast<unsigned long long>(error));
    if (size > 0 && size < static_cast<int>(sizeof line)) {
#ifdef Q_OS_WIN
        DWORD written = 0;
        ::WriteFile(::GetStdHandle(STD_ERROR_HANDLE), line, static_cast<DWORD>(size), &written, nullptr);
#else
        // Diagnostic writes may fail (for example when stderr is closed).
        // Do not introduce an exit retry/wait policy for audit output.
        const auto written = ::write(STDERR_FILENO, line, static_cast<size_t>(size));
        (void)written;
#endif
    }
#ifdef Q_OS_WIN
    ::SetLastError(savedError);
#endif
    errno = savedErrno;
}
} // namespace tr::shutdownaudit
