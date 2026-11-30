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

class PrintDialog : public QDialog {
    Q_OBJECT
public:
    explicit PrintDialog(PdfDocument* doc, QWidget* parent = nullptr);

    static void print(PdfDocument* doc, QWidget* parent = nullptr);
    // Goi tu luong nen luc khoi dong: liet ke may in lan dau tren Windows ~200 ms (UX_THAT: khong dung UI >200 ms khi bam Print).
    static void warmUp();

private slots:
    void onPrint();

private:
    struct PageRange { int first; int last; };
    QList<PageRange> parseRange() const;

    PdfDocument* m_doc;
    // QPrinter dung o luong nen (ctor ~190 ms tren Windows: mo may in mac dinh); main thread chi nhan ket qua khi can.
    QPrinter& printer();
    QFuture<std::shared_ptr<QPrinter>> m_printerFut;
    std::shared_ptr<QPrinter> m_printerPtr;
    QComboBox*   m_printerCombo = nullptr;
    QComboBox*   m_paperCombo  = nullptr;
    QComboBox*   m_colorCombo  = nullptr;
    QComboBox*   m_dpiCombo    = nullptr;
    QCheckBox*   m_fitPage     = nullptr;
    QLineEdit*   m_rangeEdit   = nullptr;
};
