#pragma once
// TR-T1 mục 4 — Hộp thoại cài/gỡ máy in ảo "TorReader PDF".

#include <QDialog>

class QLabel;
class QPushButton;

class PrinterDialog : public QDialog {
    Q_OBJECT
public:
    explicit PrinterDialog(QWidget* parent = nullptr);

    void refresh();

private:
    void doInstall();
    void doRemove();

    QLabel*      m_state = nullptr;
    QLabel*      m_spool = nullptr;
    QLabel*      m_note  = nullptr;
    QPushButton* m_install = nullptr;
    QPushButton* m_remove  = nullptr;
    bool         m_busy = false;
};
