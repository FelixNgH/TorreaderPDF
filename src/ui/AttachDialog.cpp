#include "AttachDialog.h"
#include "BrandTheme.h"
#include "core/PdfInspect.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QString dimStyle() {
    return QStringLiteral("font-size:11px; color:%1;")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim));
}

QString humanSize(qint64 b) {
    if (b < 1024) return QStringLiteral("%1 B").arg(b);
    if (b < 1024 * 1024) return QStringLiteral("%1 KB").arg(QString::number(b / 1024.0, 'f', 1));
    return QStringLiteral("%1 MB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 2));
}

// "<stem> (<hậu tố>).pdf", tăng số nếu đã tồn tại — không bao giờ ghi đè.
QString uniqueOut(const QString& dir, const QString& stem, const QString& suffix) {
    QDir d(dir);
    QString p = d.filePath(QStringLiteral("%1 (%2).pdf").arg(stem, suffix));
    int n = 2;
    while (QFile::exists(p))
        p = d.filePath(QStringLiteral("%1 (%2 %3).pdf").arg(stem, suffix).arg(n++));
    return p;
}

}  // namespace

AttachDialog::AttachDialog(const QString& path, QWidget* parent)
    : QDialog(parent), m_path(path) {
    setWindowTitle(QStringLiteral("Attachments"));
    setModal(true);
    resize(660, 460);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);

    auto* title = new QLabel(QStringLiteral("Attachments"), this);
    title->setStyleSheet(QStringLiteral("font-size:16px; font-weight:600;"));
    root->addWidget(title);

    auto* file = new QLabel(QDir::toNativeSeparators(path), this);
    file->setWordWrap(true);
    file->setTextInteractionFlags(Qt::TextSelectableByMouse);
    file->setStyleSheet(dimStyle());
    root->addWidget(file);

    m_table = new QTableWidget(0, 4, this);
    m_table->setHorizontalHeaderLabels({QStringLiteral("Name"), QStringLiteral("Size"),
                                        QStringLiteral("Type"), QStringLiteral("Description")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setAlternatingRowColors(true);
    m_table->setShowGrid(false);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setStretchLastSection(true);
    root->addWidget(m_table, 1);

    m_note = new QLabel(this);
    m_note->setWordWrap(true);
    m_note->setStyleSheet(dimStyle());
    root->addWidget(m_note);

    auto* row = new QHBoxLayout;
    auto* add = new QPushButton(QStringLiteral("Add…"), this);
    m_btnRemove = new QPushButton(QStringLiteral("Remove"), this);
    m_btnExtract = new QPushButton(QStringLiteral("Extract…"), this);
    m_btnExtractAll = new QPushButton(QStringLiteral("Extract all…"), this);
    m_btnOpen = new QPushButton(QStringLiteral("Open"), this);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    row->addWidget(add);
    row->addWidget(m_btnRemove);
    row->addStretch(1);
    row->addWidget(m_btnOpen);
    row->addWidget(m_btnExtract);
    row->addWidget(m_btnExtractAll);
    row->addWidget(close);
    root->addLayout(row);

    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(add, &QPushButton::clicked, this, &AttachDialog::addOne);
    connect(m_btnRemove, &QPushButton::clicked, this, &AttachDialog::removeOne);
    connect(m_btnExtract, &QPushButton::clicked, this, &AttachDialog::extractOne);
    connect(m_btnExtractAll, &QPushButton::clicked, this, &AttachDialog::extractAll);
    connect(m_btnOpen, &QPushButton::clicked, this, &AttachDialog::openOne);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &AttachDialog::updateButtons);
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int, int) { extractOne(); });

    reload();
}

void AttachDialog::reload() {
    QString err;
    const QList<pdfin::Attachment> list = pdfin::listAttachments(m_path, m_password.toLatin1(), &err);
    m_table->setRowCount(list.size());
    for (int i = 0; i < list.size(); ++i) {
        const pdfin::Attachment& a = list.at(i);
        auto* it0 = new QTableWidgetItem(a.name);
        it0->setData(Qt::UserRole, a.name);
        m_table->setItem(i, 0, it0);
        m_table->setItem(i, 1, new QTableWidgetItem(humanSize(a.bytes)));
        m_table->setItem(i, 2, new QTableWidgetItem(a.mime.isEmpty() ? QStringLiteral("—") : a.mime));
        m_table->setItem(i, 3, new QTableWidgetItem(a.description));
    }
    if (!err.isEmpty())
        m_note->setText(QStringLiteral("Could not read attachments: %1").arg(err));
    else if (list.isEmpty())
        m_note->setText(QStringLiteral("This file has no attachments. “Add…” embeds a file inside "
                                       "the PDF so it travels with it."));
    else
        m_note->setText(QStringLiteral("%1 attachment(s). Double-click a row to extract it.").arg(list.size()));
    // Chọn sẵn dòng đầu để các nút Remove / Open / Extract dùng được ngay.
    if (m_table->rowCount() > 0) m_table->selectRow(0);
    updateButtons();
}

void AttachDialog::updateButtons() {
    const bool has = !selectedName().isEmpty();
    if (m_btnExtract) m_btnExtract->setEnabled(has);
    if (m_btnOpen) m_btnOpen->setEnabled(has);
    if (m_btnRemove) m_btnRemove->setEnabled(has);
    if (m_btnExtractAll) m_btnExtractAll->setEnabled(m_table->rowCount() > 0);
}

QString AttachDialog::selectedName() const {
    const int r = m_table->currentRow();
    if (r < 0 || !m_table->item(r, 0)) return QString();
    const QString n = m_table->item(r, 0)->data(Qt::UserRole).toString();
    return n.isEmpty() ? m_table->item(r, 0)->text() : n;
}

void AttachDialog::extractOne() {
    const QString name = selectedName();
    if (name.isEmpty()) return;
    const QString suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation))
                                  .filePath(pdfin::safeFileName(name));
    const QString out = QFileDialog::getSaveFileName(this, QStringLiteral("Extract attachment"),
                                                     suggested);
    if (out.isEmpty()) return;
    QString err;
    if (pdfin::extractAttachment(m_path, name, out, nullptr, m_password.toLatin1(), &err))
        m_note->setText(QStringLiteral("Saved to %1").arg(QDir::toNativeSeparators(out)));
    else
        m_note->setText(QStringLiteral("Could not extract: %1").arg(err));
}

void AttachDialog::extractAll() {
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Extract all to folder"));
    if (dir.isEmpty()) return;
    QStringList written;
    QString err;
    pdfin::extractAll(m_path, dir, &written, m_password.toLatin1(), &err);
    if (!err.isEmpty())
        m_note->setText(QStringLiteral("Could not extract: %1").arg(err));
    else
        m_note->setText(QStringLiteral("Extracted %1 file(s) to %2")
                            .arg(written.size())
                            .arg(QDir::toNativeSeparators(dir)));
}

void AttachDialog::addOne() {
    const QString file = QFileDialog::getOpenFileName(this, QStringLiteral("Attach a file"));
    if (file.isEmpty()) return;
    const QString suggested = QFileInfo(file).fileName();
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Attachment name"),
                                               QStringLiteral("Name shown in the PDF:"),
                                               QLineEdit::Normal, suggested, &ok);
    if (!ok) return;
    const QString desc = QInputDialog::getText(this, QStringLiteral("Description (optional)"),
                                               QStringLiteral("Description:"), QLineEdit::Normal,
                                               QString(), &ok);
    if (!ok) return;

    const QFileInfo fi(m_path);
    const QString out = uniqueOut(fi.absolutePath(), fi.completeBaseName(),
                                  QStringLiteral("attachment added"));
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool done = pdfin::addAttachment(m_path, file, name, desc, out, m_password.toLatin1(), &err);
    QApplication::restoreOverrideCursor();
    if (!done) {
        QMessageBox::warning(this, QStringLiteral("Attachments"),
                             QStringLiteral("Could not add the file:\n%1").arg(err));
        return;
    }
    m_path = out;
    emit fileChanged(m_path);
    reload();
    m_note->setText(QStringLiteral("Added — saved as a new file: %1")
                        .arg(QDir::toNativeSeparators(out)));
}

void AttachDialog::removeOne() {
    const QString name = selectedName();
    if (name.isEmpty()) return;
    if (QMessageBox::question(this, QStringLiteral("Remove attachment"),
                              QStringLiteral("Remove “%1” from this copy?\n\n"
                                             "The original file is not touched — a new copy is saved.")
                                  .arg(name)) != QMessageBox::Yes)
        return;

    const QFileInfo fi(m_path);
    const QString out = uniqueOut(fi.absolutePath(), fi.completeBaseName(),
                                  QStringLiteral("attachment removed"));
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool done = pdfin::removeAttachment(m_path, name, out, m_password.toLatin1(), &err);
    QApplication::restoreOverrideCursor();
    if (!done) {
        QMessageBox::warning(this, QStringLiteral("Attachments"),
                             QStringLiteral("Could not remove it:\n%1").arg(err));
        return;
    }
    m_path = out;
    emit fileChanged(m_path);
    reload();
    m_note->setText(QStringLiteral("Removed — saved as a new file: %1")
                        .arg(QDir::toNativeSeparators(out)));
}

void AttachDialog::openOne() {
    const QString name = selectedName();
    if (name.isEmpty()) return;
    // Trích ra thư mục tạm rồi mở bằng ứng dụng mặc định.
    QString dir = QDir::temp().filePath(QStringLiteral("torreader-attach"));
    QDir().mkpath(dir);
    const QString out = QDir(dir).filePath(pdfin::safeFileName(name));
    QString err;
    if (!pdfin::extractAttachment(m_path, name, out, nullptr, m_password.toLatin1(), &err)) {
        m_note->setText(QStringLiteral("Could not open: %1").arg(err));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(out));
}
