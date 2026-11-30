#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 mục 4 — Nghe thư mục spool của máy in ảo "TorReader PDF".
//   Cổng máy in ghi ra <spool>/inbox.pdf. Khi tệp đóng xong (kích thước +
//   thời điểm không đổi 2 nhịp liên tiếp) và mở được bằng qpdf thì:
//     • đọc /Title (tên tài liệu nguồn do ứng dụng in đặt),
//     • ĐỔI TÊN thành "<tên tài liệu> (<giờ in>).pdf" trong cùng thư mục,
//     • phát pdfReady(đường dẫn) để MainWindow mở lên.
//   Tệp gốc của người dùng không liên quan gì tới thư mục này.
// ══════════════════════════════════════════════════════════════════════════════

#include <QObject>
#include <QString>
#include <QTimer>

class QFileSystemWatcher;

class SpoolWatcher : public QObject {
    Q_OBJECT
public:
    explicit SpoolWatcher(QObject* parent = nullptr);
    ~SpoolWatcher() override;

    void start();
    void stop();
    bool isWatching() const { return m_on; }

    // Tên tệp an toàn từ /Title của PDF (rỗng nếu không đọc được).
    static QString titleOf(const QString& pdfPath);

signals:
    void pdfReady(const QString& path);

private slots:
    void poll();

private:
    void takeIfReady();

    QFileSystemWatcher* m_fsw   = nullptr;
    QTimer*             m_timer = nullptr;
    bool    m_on          = false;
    qint64  m_lastSize    = -1;
    qint64  m_lastMtime   = 0;
    int     m_stableTicks = 0;
    int     m_tries       = 0;
};
