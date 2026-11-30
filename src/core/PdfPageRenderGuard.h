#pragma once
#include <QMutex>
#include <QMutexLocker>
#include <QWaitCondition>
#include <set>
#include <utility>

// Acquire before s_pdfiumMutex: PDFium has one progressive render context per page.
class PdfPageRenderGuard {
public:
    template <typename Cancelled>
    PdfPageRenderGuard(const void* doc, int page, Cancelled cancelled) : m_key(doc, page) {
        QMutexLocker lock(&s_mutex);
        while (s_active.count(m_key)) {
            if (cancelled()) return;
            s_ready.wait(&s_mutex, 20);
        }
        if (cancelled()) return;
        s_active.insert(m_key);
        held = true;
    }
    ~PdfPageRenderGuard() {
        if (!held) return;
        QMutexLocker lock(&s_mutex);
        s_active.erase(m_key);
        s_ready.wakeAll();
    }
    PdfPageRenderGuard(const PdfPageRenderGuard&) = delete;
    PdfPageRenderGuard& operator=(const PdfPageRenderGuard&) = delete;
    bool held = false;

private:
    std::pair<const void*, int> m_key;
    inline static QMutex s_mutex;
    inline static QWaitCondition s_ready;
    inline static std::set<std::pair<const void*, int>> s_active;
};
