#pragma once
#include <QDialog>
#include "core/PdfEditor.h"

class QListWidget;
class QProgressBar;
class QPushButton;
class QLabel;

class MergeDialog : public QDialog {
    Q_OBJECT
public:
    explicit MergeDialog(PdfEditor* editor, QWidget* parent = nullptr);
    QString mergedPath() const { return m_mergedPath; }
    // Probe-only (Z2 hoiquy): them 1 tep vao danh sach khong mo QFileDialog —
    // dung de kiem trang thai nut khi n>=2. Khong path nao khac goi ham nay.
    void probeAddFile(const QString& path);
    bool openRequested() const { return m_openRequested; }

protected:
    void closeEvent(QCloseEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void showEvent(QShowEvent* e) override;

private slots:
    void onAddFiles();
    void onRemoveSelected();
    void onMoveUp();
    void onMoveDown();
    void onMerge();

private:
    void renumber();
    void updateButtons();

    QListWidget*  m_fileList    = nullptr;
    QProgressBar* m_progressBar = nullptr;
    QPushButton*  m_addBtn      = nullptr;
    QPushButton*  m_removeBtn   = nullptr;
    QPushButton*  m_upBtn       = nullptr;
    QPushButton*  m_downBtn     = nullptr;
    QPushButton*  m_mergeBtn    = nullptr;
    QLabel*       m_emptyHint   = nullptr;
    QWidget*      m_emptyBox    = nullptr;
    PdfEditor*    m_editor;
    bool          m_merging     = false;
    QString       m_mergedPath;
    bool          m_openRequested = false;
};
