#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 — Hộp thoại tham số cho một tool PDF (tiếng Anh, gọn).
//   • Chạy trên LUỒNG NỀN (PDFium giữ khoá theo từng trang nên giao diện không đứng).
//   • Không bao giờ ghi đè tệp gốc — kết quả là tệp mới.
// ══════════════════════════════════════════════════════════════════════════════

#include <QDialog>
#include <QHash>
#include <QString>
#include <QVariantMap>

#include "core/PdfToolKit.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QVBoxLayout;
class QWidget;
class QFutureWatcherBase;

class ToolRunDialog : public QDialog {
    Q_OBJECT
public:
    ToolRunDialog(const QString& opId, const QString& srcPath, QWidget* parent = nullptr);
    ~ToolRunDialog() override;

    QString outputPath() const { return m_firstOutput; }
    bool    openRequested() const { return m_openRequested; }

signals:
    // Phát sau khi chạy xong (ok=false nếu lỗi). MainWindow dùng để mở tab + toast.
    void finished(bool ok, const QString& firstOutput);

private:
    void buildForm(const QString& opId);
    void run();
    void onDone();
    QVariantMap collect() const;

    // ── helper dựng ô nhập ────────────────────────────────────────────────
    QWidget* addInt(QVBoxLayout* box, const QString& key, const QString& label,
                    int def, int lo, int hi, const QString& suffix = QString());
    QWidget* addDouble(QVBoxLayout* box, const QString& key, const QString& label,
                       double def, double lo, double hi, const QString& suffix = QString());
    QWidget* addText(QVBoxLayout* box, const QString& key, const QString& label,
                     const QString& def = QString(), const QString& placeholder = QString());
    QWidget* addPassword(QVBoxLayout* box, const QString& key, const QString& label,
                         const QString& def = QString());
    QWidget* addCheck(QVBoxLayout* box, const QString& key, const QString& label, bool def);
    QWidget* addCombo(QVBoxLayout* box, const QString& key, const QString& label,
                      const QStringList& items, int defIndex);
    QWidget* addFileRow(QVBoxLayout* box, const QString& key, const QString& label);
    void     addNote(QVBoxLayout* box, const QString& text);

    QString m_opId;
    QString m_src;
    int     m_pages = 0;
    QHash<QString, QWidget*> m_w;

    QVBoxLayout* m_form    = nullptr;
    QLabel*      m_status  = nullptr;
    QPushButton* m_runBtn  = nullptr;
    QPushButton* m_openBtn = nullptr;
    QPushButton* m_closeBtn = nullptr;
    bool         m_running = false;
    bool         m_openRequested = true;
    QString      m_firstOutput;
    pdftk::Result m_result;
    QFutureWatcherBase* m_watcher = nullptr;
};
