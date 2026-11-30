#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T3 — hộp thoại cho các công cụ mới:
//   • T3ToolDialog      : hộp thoại tham số chung (chạy nền, HUỶ được)
//   • BookmarksDialog   : sửa bookmark (thêm/xoá/đổi tên/đổi cấp) rồi lưu bản mới
//   • ValidateSignDialog: liệt kê chữ ký số + kết quả kiểm bằng OpenSSL
// ══════════════════════════════════════════════════════════════════════════════

#include <QAtomicInt>
#include <QDialog>
#include <QHash>
#include <QString>
#include <QVariantMap>
#include <QVector>

#include "core/PdfT3.h"

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QVBoxLayout;
class QWidget;
class QFutureWatcherBase;

// ── hộp thoại chạy tool ─────────────────────────────────────────────────────
class T3ToolDialog : public QDialog {
    Q_OBJECT
public:
    T3ToolDialog(const QString& opId, const QString& srcPath, QWidget* parent = nullptr);
    ~T3ToolDialog() override;

    QString outputPath() const { return m_firstOutput; }
    bool    openRequested() const { return m_openRequested; }

signals:
    void finished(bool ok, const QString& firstOutput);

private:
    void buildForm();
    void run();
    void onDone();
    void onCancel();
    QVariantMap collect() const;

    QWidget* addInt(QVBoxLayout* box, const QString& key, const QString& label,
                    int def, int lo, int hi, const QString& suffix = QString());
    QWidget* addDouble(QVBoxLayout* box, const QString& key, const QString& label,
                       double def, double lo, double hi, const QString& suffix = QString());
    QWidget* addText(QVBoxLayout* box, const QString& key, const QString& label,
                     const QString& def = QString(), const QString& placeholder = QString());
    QWidget* addCheck(QVBoxLayout* box, const QString& key, const QString& label, bool def);
    QWidget* addCombo(QVBoxLayout* box, const QString& key, const QString& label,
                      const QVector<QPair<QString, QVariant>>& items, int defIndex);
    QWidget* addFileRow(QVBoxLayout* box, const QString& key, const QString& label);
    void     addNote(QVBoxLayout* box, const QString& text);

    QString m_opId;
    QString m_src;
    int     m_pages = 0;
    QHash<QString, QWidget*> m_w;

    QVBoxLayout* m_form = nullptr;
    QLabel*      m_status = nullptr;
    QPlainTextEdit* m_report = nullptr;
    QPushButton* m_runBtn = nullptr;
    QPushButton* m_openBtn = nullptr;
    QPushButton* m_closeBtn = nullptr;
    bool         m_running = false;
    bool         m_openRequested = true;
    QString      m_firstOutput;
    trt3::Result m_result;
    QAtomicInt   m_cancel;
    QFutureWatcherBase* m_watcher = nullptr;
};

// ── sửa bookmark ────────────────────────────────────────────────────────────
class BookmarksDialog : public QDialog {
    Q_OBJECT
public:
    BookmarksDialog(const QString& srcPath, QWidget* parent = nullptr);
    QString outputPath() const { return m_out; }

signals:
    void fileChanged(const QString& path);

private:
    void reload();
    void addRow(const QString& title, int page, int level);
    void addBlank();
    void addAllPages();
    void removeCurrent();
    void moveRow(int delta);
    void saveCopy();
    QVector<trt3::Bookmark> items() const;

    QString m_src;
    QString m_out;
    QTableWidget* m_table = nullptr;
    QLabel* m_hint = nullptr;
};

// ── kiểm chữ ký số ──────────────────────────────────────────────────────────
class ValidateSignDialog : public QDialog {
    Q_OBJECT
public:
    ValidateSignDialog(const QString& srcPath, QWidget* parent = nullptr);

private:
    void load(const QString& path);
    QString m_path;
    QTableWidget* m_table = nullptr;
    QLabel* m_summary = nullptr;
};
