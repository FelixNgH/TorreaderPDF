#include "MergeDialog.h"
#include "DialogDir.h"
#include "BrandTheme.h"
#include <QListWidget>
#include <QListWidgetItem>
#include <QProgressBar>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFileDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QCloseEvent>
#include <QtConcurrent>
#include <QCollator>

MergeDialog::MergeDialog(PdfEditor* editor, QWidget* parent)
    : QDialog(parent), m_editor(editor) {
    setWindowTitle("Merge PDFs — TorReader PDF");
    resize(520, 380);

    auto* hint = new QLabel("Drag rows to reorder  •  Add files then click Merge", this);
    hint->setStyleSheet(QStringLiteral("color:%1; font-size:12.5px; padding:2px 2px 8px 2px;")
                        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));

    m_fileList = new QListWidget(this);
    m_fileList->setDragDropMode(QAbstractItemView::InternalMove);
    m_fileList->setDefaultDropAction(Qt::MoveAction);
    m_fileList->setSpacing(1);

    // Trang thai rong: huong dan ngay tren vung danh sach (an khi co file)
    auto* emptyBox = new QWidget(m_fileList->viewport());
    auto* emptyLay = new QVBoxLayout(emptyBox);
    emptyLay->setAlignment(Qt::AlignCenter);
    emptyLay->setSpacing(10);
    auto* emptyIcon = new QLabel(emptyBox);
    emptyIcon->setPixmap(BrandTheme::icon("combine").pixmap(34, 34));
    emptyIcon->setAlignment(Qt::AlignCenter);
    auto* emptyText = new QLabel(QStringLiteral("Drop PDF files here\nor click Add files…"), emptyBox);
    emptyText->setAlignment(Qt::AlignCenter);
    emptyText->setWordWrap(true);
    emptyText->setStyleSheet(QStringLiteral("color:%1; font-size:13px;")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    emptyLay->addWidget(emptyIcon);
    emptyLay->addWidget(emptyText);
    m_emptyHint = emptyText;   // giu con tro de an/hien
    m_emptyBox  = emptyBox;

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setVisible(false);

    auto* btnLayout = new QVBoxLayout;
    m_addBtn        = new QPushButton("Add files…", this);
    auto* addBtn    = m_addBtn;
    m_removeBtn     = new QPushButton("Remove", this);
    m_upBtn         = new QPushButton(BrandTheme::icon("arrow-up"), "Up", this);
    m_downBtn       = new QPushButton(BrandTheme::icon("arrow-down"), "Down", this);
    for (auto* b : { addBtn, m_removeBtn, m_upBtn, m_downBtn }) b->setFixedHeight(32);   // cao nut deu (DB-01)
    btnLayout->addWidget(addBtn);
    btnLayout->addWidget(m_removeBtn);
    btnLayout->addSpacing(8);
    btnLayout->addWidget(m_upBtn);
    btnLayout->addWidget(m_downBtn);
    btnLayout->addStretch();

    auto* midRow = new QHBoxLayout;
    midRow->addWidget(m_fileList, 1);
    midRow->addLayout(btnLayout);

    m_mergeBtn = new QPushButton("Merge…", this);
    m_mergeBtn->setDefault(true);
    m_mergeBtn->setFixedHeight(32);
    m_mergeBtn->setStyleSheet("font-weight: bold; padding: 6px 20px;");
    auto* bottomRow = new QHBoxLayout;
    bottomRow->addWidget(m_progressBar, 1);
    bottomRow->addWidget(m_mergeBtn);

    auto* main = new QVBoxLayout(this);
    main->addWidget(hint);
    main->addLayout(midRow, 1);
    main->addLayout(bottomRow);

    connect(addBtn,    &QPushButton::clicked, this, &MergeDialog::onAddFiles);
    connect(m_removeBtn, &QPushButton::clicked, this, &MergeDialog::onRemoveSelected);
    connect(m_upBtn,   &QPushButton::clicked, this, &MergeDialog::onMoveUp);
    connect(m_downBtn, &QPushButton::clicked, this, &MergeDialog::onMoveDown);
    connect(m_mergeBtn, &QPushButton::clicked, this, &MergeDialog::onMerge);
    connect(m_fileList, &QListWidget::itemSelectionChanged, this, &MergeDialog::updateButtons);
    connect(m_editor,  &PdfEditor::progress,  m_progressBar, &QProgressBar::setValue, Qt::QueuedConnection);
    updateButtons();
}

void MergeDialog::resizeEvent(QResizeEvent* e) {
    QDialog::resizeEvent(e);
    if (m_emptyBox && m_fileList)
        m_emptyBox->setGeometry(m_fileList->viewport()->rect());
}

void MergeDialog::showEvent(QShowEvent* e) {
    QDialog::showEvent(e);
    // viewport chi co kich thuoc that sau khi layout chay — dat lai vi tri hint o day
    if (m_emptyBox && m_fileList)
        m_emptyBox->setGeometry(m_fileList->viewport()->rect());
}

void MergeDialog::updateButtons() {
    const int n = m_fileList ? m_fileList->count() : 0;
    if (m_emptyBox) m_emptyBox->setVisible(n == 0);   // giao dien: trang thai rong
    // Vong 42 (verifier vong 8 muc 8): phan cap nut theo ngu canh — khong du 2 tep thi
    // "Add files…" la nut chinh (xanh) va Merge vo hieu; du 2 tep thi nguoc lai;
    // Remove/Up/Down vo hieu khi khong co dong duoc chon. onMerge van tu bao ve
    // (QMessageBox "at least 2") nen day CHI la trinh trang, khong doi hanh vi.
    const bool canMerge = n >= 2;
    const bool hasSel   = m_fileList && m_fileList->currentItem() != nullptr;
    if (m_mergeBtn) { m_mergeBtn->setEnabled(canMerge); m_mergeBtn->setDefault(canMerge); }
    if (m_addBtn)   m_addBtn->setDefault(!canMerge);
    if (m_removeBtn) m_removeBtn->setEnabled(hasSel);
    if (m_upBtn)     m_upBtn->setEnabled(hasSel);
    if (m_downBtn)   m_downBtn->setEnabled(hasSel);
}

void MergeDialog::probeAddFile(const QString& path) {
    auto* item = new QListWidgetItem(m_fileList);
    item->setData(Qt::UserRole, path);
    item->setToolTip(path);
    renumber();
}

void MergeDialog::closeEvent(QCloseEvent* e) {
    if (m_merging) {
        e->ignore();
        return;
    }
    QDialog::closeEvent(e);
}

void MergeDialog::renumber() {
    for (int i = 0; i < m_fileList->count(); ++i) {
        auto* item = m_fileList->item(i);
        QString name = QFileInfo(item->data(Qt::UserRole).toString()).fileName();
        item->setText(QString("%1. %2").arg(i + 1).arg(name));
    }
    updateButtons();
}

void MergeDialog::onAddFiles() {
    QStringList files = QFileDialog::getOpenFileNames(
        this, "Select PDF Files", dialogStartDir(), "PDF Files (*.pdf)");
    if (!files.isEmpty()) rememberDialogDir(files.first());
    QCollator coll;
    coll.setNumericMode(true);
    coll.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(files.begin(), files.end(), [&](const QString& a, const QString& b) {
        return coll.compare(a, b) < 0;
    });
    for (const QString& path : files) {
        auto* item = new QListWidgetItem(m_fileList);
        item->setData(Qt::UserRole, path);
        item->setToolTip(path);
    }
    renumber();
}

void MergeDialog::onRemoveSelected() {
    delete m_fileList->currentItem();
    renumber();
}

void MergeDialog::onMoveUp() {
    int row = m_fileList->currentRow();
    if (row > 0) {
        auto* item = m_fileList->takeItem(row);
        m_fileList->insertItem(row - 1, item);
        m_fileList->setCurrentItem(item);
    }
    renumber();
}

void MergeDialog::onMoveDown() {
    int row = m_fileList->currentRow();
    if (row < m_fileList->count() - 1) {
        auto* item = m_fileList->takeItem(row);
        m_fileList->insertItem(row + 1, item);
        m_fileList->setCurrentItem(item);
    }
    renumber();
}

void MergeDialog::onMerge() {
    if (m_fileList->count() < 2) {
        QMessageBox::warning(this, "TorReader PDF", "Add at least 2 PDF files to merge.");
        return;
    }
    QStringList paths;
    for (int i = 0; i < m_fileList->count(); ++i)
        paths << m_fileList->item(i)->data(Qt::UserRole).toString();

    QString out = QFileDialog::getSaveFileName(
        this, "Save Merged PDF",
        QFileInfo(paths.first()).absolutePath() + "/merged.pdf", "PDF Files (*.pdf)");
    if (out.isEmpty()) return;
    if (!out.endsWith(".pdf", Qt::CaseInsensitive)) out += ".pdf";

    m_merging = true;
    setEnabled(false);
    m_progressBar->setValue(0);
    m_progressBar->setVisible(true);

    auto* watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher, out]() {
        bool ok = watcher->result();
        watcher->deleteLater();
        m_merging = false;
        setEnabled(true);
        m_progressBar->setValue(100);
        m_progressBar->setVisible(false);
        if (!ok) {
            QMessageBox::warning(this, "TorReader PDF", "Merge failed:\n" + m_editor->lastError());
            return;
        }
        m_mergedPath = out;
        m_openRequested = QMessageBox::question(this, "TorReader PDF",
            "Merge complete. Open the merged file?",
            QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes;
        accept();
    });
    watcher->setFuture(QtConcurrent::run([this, paths, out]() -> bool {
        return m_editor->merge(paths, out);
    }));
}
