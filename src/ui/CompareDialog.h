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
class QTimer;
class DiffView;

class CompareDialog : public QDialog {
    Q_OBJECT
public:
    explicit CompareDialog(const QString& currentPath, QWidget* parent = nullptr);
    ~CompareDialog() override;

    // Test / inspection accessors
    bool isOverlayMode() const;
    bool isSideBySideMode() const;
    int opacityValue() const;
    QString pathA() const { return m_pathA; }
    QString pathB() const { return m_pathB; }
    void setFilesForTest(const QString& a, const QString& b);
    void runCompareNow();
    QPushButton* swapButton() const { return m_swap; }
    QTreeWidget* resultsTree() const { return m_tree; }
    QWidget* diffViewWidget() const;
    double currentZoom() const;
    QPointF currentPan() const;
    bool pageImagesReady() const;
    bool pageDetailReady() const;
    QRectF currentFocusRect() const;
    void setSideBySideMode();
    void setOverlayMode();
    void setZoomForTest(double z);
    void focusViewOn(const QRectF& normRect, int kind = 3);

private:
    void buildUi();
    void browse(QLineEdit* target);
    void startCompare();
    void onCompared();
    void fillResults();
    void activateDifference(QTreeWidgetItem* item);
    void invalidateComparison();
    void selectPage(int resultIndex);
    void loadPageImages(int resultIndex);
    void loadPageDetail();
    void exportReport();
    void track(QFutureWatcherBase* w);

    QString m_pathA, m_pathB;
    QString m_autoOrderNote;
    bool m_userSwapped = false;
    pdfcmp::Result m_result;
    int  m_current = -1;       // chỉ số trong m_result.pages
    int  m_request = 0;        // chống kết quả render cũ ghi đè
    QRectF m_focusTarget;
    int m_focusKind = pdfcmp::Change::Changed;
    int m_detailRequest = 0;
    QTimer* m_detailTimer = nullptr;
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
    QPushButton*  m_swap = nullptr;
    QSlider*      m_opacity = nullptr;
};
