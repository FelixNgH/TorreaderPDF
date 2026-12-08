#pragma once
#include <QDialog>
#include <QPrinter>
#include <QPageSize>
#include <QFuture>
#include <memory>
#include "core/PdfDocument.h"

class QComboBox;
class QCheckBox;
class QLineEdit;
class QThread;

class PrintDialog : public QDialog {
    Q_OBJECT
public:
    explicit PrintDialog(PdfDocument* doc, QWidget* parent = nullptr);
    ~PrintDialog() override;

    static void print(PdfDocument* doc, QWidget* parent = nullptr);
    // Only enumerates printer names in the background; QPrinter remains GUI-thread-owned.
    static QFuture<QStringList> warmUp();
    static void waitForWarmUp();

private slots:
    void onPrint();

private:
    friend class TestPrintDialogLifecycle;

    struct PageRange { int first; int last; };
    QList<PageRange> parseRange() const;

    PdfDocument* m_doc;
    // QPrinter's platform objects and their timers are created and destroyed on this dialog's GUI thread.
    QPrinter& printer();
    QFuture<QStringList> m_printerNamesFuture;
    std::unique_ptr<QPrinter> m_printerPtr;
    QThread* m_printerCreationThread = nullptr;
    bool m_printerSelectionChanged = false;
    QComboBox*   m_printerCombo = nullptr;
    QComboBox*   m_paperCombo  = nullptr;
    QComboBox*   m_colorCombo  = nullptr;
    QComboBox*   m_dpiCombo    = nullptr;
    QCheckBox*   m_fitPage     = nullptr;
    QLineEdit*   m_rangeEdit   = nullptr;
};
