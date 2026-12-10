#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 (2.5.0) — hộp thoại cho nhóm Convert / Redact / Forms / Edit metadata
// và bảng lệnh Ctrl+K.
// ══════════════════════════════════════════════════════════════════════════════
// Tất cả hộp thoại: tiếng Anh, chạy trên BẢN SAO (không ghi đè tệp gốc), có
// đường dẫn ra rõ ràng trước khi chạy.

#include <QDialog>
#include <QPixmap>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QRectF>
#include <functional>

#include "core/PdfForm.h"
#include "core/PdfRedact.h"
#include "RedactGeometry.h"

class QLabel;
class QLineEdit;
class QComboBox;
class QSpinBox;
class QDoubleSpinBox;
class QCheckBox;
class QListWidget;
class QPlainTextEdit;
class QStackedWidget;
class QTableWidget;
class QPushButton;
class QRadioButton;

// ── 1. Ảnh / Text / Markdown → PDF ──────────────────────────────────────────
class ConvertToPdfDialog : public QDialog {
    Q_OBJECT
public:
    explicit ConvertToPdfDialog(const QString& startDir = QString(), QWidget* parent = nullptr);

private:
    void addFiles();
    void removeFile();
    void moveFile(int delta);
    void loadTextFile();
    void browseOut();
    void run();
    bool collectOptions(QString* out, QString* payload, bool* isImages);

    QString           m_dir;
    QRadioButton*     m_rbImages = nullptr;
    QRadioButton*     m_rbText   = nullptr;
    QStackedWidget*   m_stack    = nullptr;
    QListWidget*      m_files    = nullptr;
    QComboBox*        m_textKind = nullptr;
    QPlainTextEdit*   m_text     = nullptr;
    QComboBox*        m_sheet    = nullptr;
    QComboBox*        m_orient   = nullptr;
    QDoubleSpinBox*   m_margin   = nullptr;
    QCheckBox*        m_fit      = nullptr;
    QLineEdit*        m_out      = nullptr;
    QLabel*           m_status   = nullptr;
    QPushButton*      m_run      = nullptr;
};

// ── 2. PDF → ảnh / text / SVG / bảng ────────────────────────────────────────
class ConvertFromPdfDialog : public QDialog {
    Q_OBJECT
public:
    explicit ConvertFromPdfDialog(const QString& srcPath, QWidget* parent = nullptr);

private:
    void syncUi();
    void browseOut();
    void run();

    QString         m_src;
    QComboBox*      m_kind    = nullptr;
    QLineEdit*      m_pages   = nullptr;
    QSpinBox*       m_dpi     = nullptr;
    QSpinBox*       m_quality = nullptr;
    QCheckBox*      m_gray    = nullptr;
    QCheckBox*      m_markers = nullptr;
    QLineEdit*      m_out     = nullptr;
    QLabel*         m_status  = nullptr;
};

// ── 3. Redact ───────────────────────────────────────────────────────────────
class RedactDialog : public QDialog {
    Q_OBJECT
public:
    using ApplyAndSave=std::function<bool(const QVector<pdfredact::Box>&,bool,const QString&,
        pdfredact::Report*,QString*)>;
    explicit RedactDialog(const QString& srcPath, QWidget* parent = nullptr,
        const QString& savePath = {}, ApplyAndSave applyAndSave = {});

    void addBox(int page, const QRectF& rectPt);
    QString outputPath() const { return m_outputPath; }

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void showPage(int page);
    void findText();
    void undoLast();
    void clearAll();
    void refreshList();
    void apply();

    QString       m_src;
    QString       m_outputPath;
    QString       m_savePath;
    ApplyAndSave  m_applyAndSave;
    int           m_pages = 0;
    QVector<pdfredact::Box> m_boxes;
    QSpinBox*     m_pageSpin = nullptr;
    QLabel*       m_canvas   = nullptr;
    QListWidget*  m_list     = nullptr;
    QLineEdit*    m_query    = nullptr;
    QCheckBox*    m_drawBlack = nullptr;
    QLabel*       m_status   = nullptr;
    redactui::PageGeometry m_geometry;
    QPixmap       m_base;                 // ảnh trang + các vùng đã đánh dấu
    QPoint        m_dragFrom;
    QRect         m_dragNow;
    bool          m_dragging = false;
};

// ── 4. Forms ────────────────────────────────────────────────────────────────
class FormDialog : public QDialog {
    Q_OBJECT
public:
    explicit FormDialog(const QString& srcPath, QWidget* parent = nullptr);

private:
    void loadFields();
    void saveAs();

    QString        m_src;
    QVector<pdfform::Field> m_fields;
    QTableWidget*  m_table   = nullptr;
    QLabel*        m_preview = nullptr;
    QLabel*        m_status  = nullptr;
};

// ── 5. Edit metadata ────────────────────────────────────────────────────────
class MetaEditDialog : public QDialog {
    Q_OBJECT
public:
    explicit MetaEditDialog(const QString& srcPath, QWidget* parent = nullptr);

private:
    void browseOut();
    void save();

    QString      m_src;
    QLineEdit *m_title = nullptr, *m_author = nullptr, *m_subject = nullptr;
    QLineEdit *m_keywords = nullptr, *m_creator = nullptr, *m_producer = nullptr;
    QLineEdit *m_created = nullptr, *m_modified = nullptr;
    QLineEdit*   m_out    = nullptr;
    QLabel*      m_status = nullptr;
};

// ── 6. Bảng lệnh Ctrl+K ─────────────────────────────────────────────────────
class CommandPalette : public QDialog {
    Q_OBJECT
public:
    explicit CommandPalette(QWidget* parent = nullptr);

signals:
    void runRequested(const QString& id);

private:
    void filter(const QString& text);
    void activateCurrent();

    struct Item {
        QString id;
        QString title;
        QString group;
        QString shortcut;
    };
    QVector<Item> m_all;
    QLineEdit*    m_edit = nullptr;
    QListWidget*  m_list = nullptr;
};
