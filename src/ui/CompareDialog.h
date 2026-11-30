#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 (2.5.0) — "Compare documents": so chữ + so hình, xem cạnh nhau hoặc
// chồng lớp có thanh trượt, danh sách chỗ khác bấm để nhảy tới, xuất báo cáo PDF.
// ══════════════════════════════════════════════════════════════════════════════

#include <QDialog>
#include <QFutureWatcherBase>
#include <QImage>
#include <QVector>

#include "core/PdfCompare.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;
class DiffView;

class CompareDialog : public QDialog {
    Q_OBJECT
public:
    explicit CompareDialog(const QString& currentPath, QWidget* parent = nullptr);
    ~CompareDialog() override;

private:
    void buildUi();
    void browse(QLineEdit* target);
    void startCompare();
    void onCompared();
    void fillResults();
    void selectPage(int resultIndex);
    void loadPageImages(int resultIndex);
    void exportReport();
    void track(QFutureWatcherBase* w);

    QString m_pathA, m_pathB;
    pdfcmp::Result m_result;
    int  m_current = -1;       // chỉ số trong m_result.pages
    int  m_request = 0;        // chống kết quả render cũ ghi đè
    // Việc nền đang chạy (render trang, ghi báo cáo). Phải chờ xong trước khi huỷ
    // hộp thoại: task render mở PdfDocument trên cùng tệp, sống sót qua lúc thoát
    // thì bộ đệm mmap có thể bị unmap dưới chân nó ⇒ crash khi đóng app.
    QVector<QFutureWatcherBase*> m_pending;

    QLineEdit*    m_editA = nullptr;
    QLineEdit*    m_editB = nullptr;
    QSpinBox*     m_dpi = nullptr;
    QCheckBox*    m_bySheet = nullptr;
    QCheckBox*    m_doText = nullptr;
    QCheckBox*    m_doImage = nullptr;
    QPushButton*  m_run = nullptr;
    QPushButton*  m_export = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel*       m_summary = nullptr;
    QTreeWidget*  m_tree = nullptr;
    DiffView*     m_view = nullptr;
    QPushButton*  m_sideBySide = nullptr;
    QPushButton*  m_overlay = nullptr;
    QSlider*      m_opacity = nullptr;
};
