#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 (2.5.0) — "Attachments": liệt kê, trích ra, thêm, xoá tệp đính kèm.
// Thêm/xoá luôn ghi ra TỆP MỚI (không sửa tệp gốc) rồi chuyển sang tệp mới đó.
// ══════════════════════════════════════════════════════════════════════════════

#include <QDialog>
#include <QString>

class QTableWidget;
class QLabel;
class QPushButton;

class AttachDialog : public QDialog {
    Q_OBJECT
public:
    explicit AttachDialog(const QString& path, QWidget* parent = nullptr);

    // Tệp đang quản lý (đổi sang bản mới sau khi thêm/xoá).
    QString currentFile() const { return m_path; }

signals:
    void fileChanged(const QString& newPath);

private:
    void reload();
    void extractOne();
    void extractAll();
    void addOne();
    void removeOne();
    void openOne();
    void updateButtons();
    QString selectedName() const;

    QString       m_path;
    QString       m_password;
    QTableWidget* m_table = nullptr;
    QLabel*       m_note  = nullptr;
    QPushButton*  m_btnExtract = nullptr;
    QPushButton*  m_btnExtractAll = nullptr;
    QPushButton*  m_btnOpen = nullptr;
    QPushButton*  m_btnRemove = nullptr;
};
