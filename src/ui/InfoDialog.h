#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 (2.5.0) — "Metadata & fonts": tiêu đề, tác giả, phần mềm tạo, ngày,
// khổ trang, phiên bản PDF, phông nhúng.
// ══════════════════════════════════════════════════════════════════════════════

#include <QDialog>
#include <QString>

class QTableWidget;
class QLabel;

class InfoDialog : public QDialog {
    Q_OBJECT
public:
    explicit InfoDialog(const QString& path, QWidget* parent = nullptr);

private:
    void load();
    QString asText() const;

    QString       m_path;
    QTableWidget* m_table = nullptr;
    QTableWidget* m_fonts = nullptr;
    QLabel*       m_note  = nullptr;
};
