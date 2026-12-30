#pragma once
// B2 (DE 25/12, N1+N5): kho ô ảnh trang trong RAM, khoá theo NỘI DUNG (không theo bộ đếm).
// Khoá = (trang, băm nội dung trang, tỉ lệ vẽ). Sửa ⇒ nội dung mới có băm mới; Ctrl+Z ⇒ băm cũ
// quay lại ⇒ tìm được ảnh cũ trong RAM, không phải vẽ lại. Trần RAM mặc định 256 MB, LRU.
// Không phụ thuộc UI: chỉ QImage. Không thread-safe: chỉ dùng trên luồng UI.
#include <QImage>
#include <QHash>
#include <QList>
#include <QtGlobal>

namespace tr {

// B2: băm khoá cho trang GỐC (chưa có RenderPageContent). 0 nghĩa là "không rõ", nên không dùng 0 cho trang gốc.
inline constexpr quint64 kOriginalContentHash = 1;

class ContentRevisionStore {
public:
    struct Key {
        int page = -1;
        quint64 contentHash = 0;
        double scale = 0.0;
        // B2 bước 2 (N6): phiên bản chú thích của trang (PdfRenderer::annotRevision). Băm nội dung không
        // bao gồm chú thích, nên thiếu trường này Ctrl+Z có thể khôi phục ảnh cũ thiếu comment.
        quint64 annotRevision = 0;
        bool operator==(const Key& o) const {
            return page == o.page && contentHash == o.contentHash && scale == o.scale
                   && annotRevision == o.annotRevision;
        }
    };

    explicit ContentRevisionStore(qint64 capBytes = 256LL * 1024 * 1024) : m_cap(capBytes) {}

    // Ghi (hoặc thay) ảnh cho khoá; rồi đuổi các ô cũ nhất cho tới khi trong trần.
    // Ảnh lớn hơn cả trần thì bỏ qua (trả false).
    bool put(const Key& k, const QImage& img) {
        if (img.isNull()) return false;
        const qint64 sz = static_cast<qint64>(img.sizeInBytes());
        if (sz > m_cap) return false;
        remove(k);
        m_entries.insert(k, Entry{img, sz});
        m_order.prepend(k);
        m_bytes += sz;
        trim();
        return m_entries.contains(k);
    }

    // Lấy ảnh; có thì đưa lên đầu LRU.
    QImage get(const Key& k) {
        auto it = m_entries.find(k);
        if (it == m_entries.end()) return {};
        m_order.removeOne(k);
        m_order.prepend(k);
        return it->image;
    }

    bool contains(const Key& k) const { return m_entries.contains(k); }

    void remove(const Key& k) {
        auto it = m_entries.find(k);
        if (it == m_entries.end()) return;
        m_bytes -= it->bytes;
        m_entries.erase(it);
        m_order.removeOne(k);
    }

    // Bỏ mọi ô của một trang (ví dụ trang đóng tài liệu).
    void dropPage(int page) {
        const QList<Key> keys = m_entries.keys();
        for (const Key& k : keys)
            if (k.page == page) remove(k);
    }

    void clear() { m_entries.clear(); m_order.clear(); m_bytes = 0; }

    qint64 totalBytes() const { return m_bytes; }
    qint64 capBytes() const { return m_cap; }
    int count() const { return m_entries.size(); }

    void setCapBytes(qint64 cap) { m_cap = cap; trim(); }

private:
    struct Entry { QImage image; qint64 bytes = 0; };

    void trim() {
        while (m_bytes > m_cap && !m_order.isEmpty()) {
            const Key oldest = m_order.takeLast();
            auto it = m_entries.find(oldest);
            if (it != m_entries.end()) {
                m_bytes -= it->bytes;
                m_entries.erase(it);
            }
        }
    }

    QHash<Key, Entry> m_entries;
    QList<Key> m_order;   // đầu = mới dùng nhất
    qint64 m_bytes = 0;
    qint64 m_cap = 0;
};

inline size_t qHash(const ContentRevisionStore::Key& k, size_t seed = 0) noexcept {
    return qHashMulti(seed, k.page, k.contentHash, k.scale, k.annotRevision);
}

} // namespace tr
