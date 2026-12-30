// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once
#include "StartupTiming.h"
#include <atomic>

// Numeric identities only: never retain/dereference a task or document for audit.
// All records use the bounded startup clock sample, including Windows QPC/UTC.
namespace trstartup::dispatch {
struct Context {
    quint64 id = 0;
    quintptr receiver = 0, document = 0, task = 0, generationToken = 0;
    int page = -1, generation = -1;
};
inline quint64 nextId() {
    static std::atomic<quint64> sequence{0};
    return sequence.fetch_add(1, std::memory_order_relaxed) + 1;
}
inline Context capture(const void* receiver, const void* document, const void* task,
                       int page, int generation, const void* generationToken) {
    if (!trstartup::enabled()) return {};
    return {nextId(), reinterpret_cast<quintptr>(receiver), reinterpret_cast<quintptr>(document),
            reinterpret_cast<quintptr>(task), reinterpret_cast<quintptr>(generationToken), page, generation};
}
inline thread_local quint64 activeInvocation = 0;
inline void mark(const char* name, const char* event, const Context& context,
                 quint64 invocation = 0, quint64 parent = activeInvocation) {
    if (!trstartup::enabled()) return;
    char details[640];
    std::snprintf(details, sizeof(details),
        " dispatch_id=%llu invocation_id=%llu parent_invocation_id=%llu receiver=%llu document=%llu task=%llu page=%d generation=%d generation_token=%llu",
        static_cast<unsigned long long>(context.id), static_cast<unsigned long long>(invocation),
        static_cast<unsigned long long>(parent), static_cast<unsigned long long>(context.receiver),
        static_cast<unsigned long long>(context.document), static_cast<unsigned long long>(context.task),
        context.page, context.generation, static_cast<unsigned long long>(context.generationToken));
    trstartup::event(name, event, details);
}
class Scope {
public:
    Scope(const char* name, const Context& context) : m_name(name), m_context(context) {
        if (!trstartup::enabled()) return;
        m_id = nextId();
        m_parent = activeInvocation;
        activeInvocation = m_id;
        mark(m_name, "begin", m_context, m_id, m_parent);
    }
    ~Scope() {
        if (!m_id) return;
        mark(m_name, "end", m_context, m_id, m_parent);
        activeInvocation = m_parent;
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    const char* m_name;
    Context m_context;
    quint64 m_id = 0, m_parent = 0;
};
} // namespace trstartup::dispatch
