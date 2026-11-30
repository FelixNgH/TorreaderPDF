#include "InfoDialog.h"
#include "BrandTheme.h"
#include "core/PdfInspect.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {

QString dimStyle() {
    return QStringLiteral("font-size:11px; color:%1;")
        .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim));
}

QTableWidget* makeTable(QWidget* parent, const QStringList& headers) {
    auto* t = new QTableWidget(0, headers.size(), parent);
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setAlternatingRowColors(true);
    t->setShowGrid(false);
    t->horizontalHeader()->setStretchLastSection(true);
    t->setWordWrap(false);
    return t;
}

}  // namespace

InfoDialog::InfoDialog(const QString& path, QWidget* parent)
    : QDialog(parent), m_path(path) {
    setWindowTitle(QStringLiteral("Document properties"));
    setModal(true);
    resize(700, 700);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(10);

    auto* title = new QLabel(QStringLiteral("Metadata & fonts"), this);
    title->setStyleSheet(QStringLiteral("font-size:16px; font-weight:600;"));
    root->addWidget(title);

    auto* file = new QLabel(QDir::toNativeSeparators(path), this);
    file->setWordWrap(true);
    file->setTextInteractionFlags(Qt::TextSelectableByMouse);
    file->setStyleSheet(dimStyle());
    root->addWidget(file);

    m_table = makeTable(this, {QStringLiteral("Property"), QStringLiteral("Value")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    root->addWidget(m_table, 3);

    auto* fontsTitle = new QLabel(QStringLiteral("Fonts"), this);
    fontsTitle->setStyleSheet(QStringLiteral("font-size:13px; font-weight:600;"));
    root->addWidget(fontsTitle);

    m_fonts = makeTable(this, {QStringLiteral("Font"), QStringLiteral("Type"),
                               QStringLiteral("Encoding"), QStringLiteral("Embedded"),
                               QStringLiteral("Pages")});
    m_fonts->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    root->addWidget(m_fonts, 2);

    m_note = new QLabel(this);
    m_note->setWordWrap(true);
    m_note->setStyleSheet(dimStyle());
    root->addWidget(m_note);

    auto* row = new QHBoxLayout;
    auto* copy = new QPushButton(QStringLiteral("Copy all"), this);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    row->addWidget(copy);
    row->addStretch(1);
    row->addWidget(close);
    root->addLayout(row);

    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(asText());
        m_note->setText(QStringLiteral("Copied to the clipboard."));
    });

    load();
}

void InfoDialog::load() {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    pdfin::Meta m;
    QString err;
    const bool ok = pdfin::readMeta(m_path, QByteArray(), &m, &err);
    QApplication::restoreOverrideCursor();

    if (!ok) {
        m_note->setText(QStringLiteral("Could not read this file: %1").arg(err));
        return;
    }

    struct Row { QString k, v; };
    QList<Row> rows;
    auto add = [&rows](const QString& k, const QString& v) {
        rows << Row{k, v.trimmed().isEmpty() ? QStringLiteral("—") : v.trimmed()};
    };

    add(QStringLiteral("File"), QFileInfo(m.path).fileName());
    add(QStringLiteral("Size"), QStringLiteral("%1 KB").arg(QString::number(m.bytes / 1024.0, 'f', 1)));
    add(QStringLiteral("Pages"), QString::number(m.pages));
    add(QStringLiteral("PDF version"), m.pdfVersion);
    add(QStringLiteral("Page size"), m.pageSizes.join(QStringLiteral("  ·  ")));
    add(QStringLiteral("Title"), m.title);
    add(QStringLiteral("Author"), m.author);
    add(QStringLiteral("Subject"), m.subject);
    add(QStringLiteral("Keywords"), m.keywords);
    add(QStringLiteral("Created with"), m.creator);
    add(QStringLiteral("Produced by"), m.producer);
    add(QStringLiteral("Created"), m.createdPretty.isEmpty() ? m.createdRaw : m.createdPretty);
    add(QStringLiteral("Modified"), m.modifiedPretty.isEmpty() ? m.modifiedRaw : m.modifiedPretty);
    add(QStringLiteral("Encrypted"), m.encrypted ? QStringLiteral("Yes") : QStringLiteral("No"));
    add(QStringLiteral("Linearized"), m.linearized ? QStringLiteral("Yes (fast web view)")
                                                    : QStringLiteral("No"));

    int embedded = 0;
    for (const pdfin::FontInfo& f : m.fonts) if (f.embedded) ++embedded;
    add(QStringLiteral("Fonts"), QStringLiteral("%1 used · %2 embedded")
                                     .arg(m.fonts.size()).arg(embedded));

    m_table->setRowCount(rows.size());
    for (int i = 0; i < rows.size(); ++i) {
        m_table->setItem(i, 0, new QTableWidgetItem(rows[i].k));
        m_table->setItem(i, 1, new QTableWidgetItem(rows[i].v));
        QFont f = m_table->item(i, 0)->font();
        f.setBold(true);
        m_table->item(i, 0)->setFont(f);
    }

    m_fonts->setRowCount(m.fonts.size());
    for (int i = 0; i < m.fonts.size(); ++i) {
        const pdfin::FontInfo& f = m.fonts.at(i);
        QString name = f.name;
        if (f.subset) name += QStringLiteral("  (subset)");
        m_fonts->setItem(i, 0, new QTableWidgetItem(name));
        m_fonts->setItem(i, 1, new QTableWidgetItem(f.type.isEmpty() ? QStringLiteral("—") : f.type));
        m_fonts->setItem(i, 2, new QTableWidgetItem(f.encoding.isEmpty() ? QStringLiteral("—") : f.encoding));
        m_fonts->setItem(i, 3, new QTableWidgetItem(f.embedded ? QStringLiteral("Yes")
                                                               : QStringLiteral("No")));
        m_fonts->setItem(i, 4, new QTableWidgetItem(QString::number(f.pages)));
    }

    QStringList notes = m.warnings;
    if (m.fonts.isEmpty())
        notes << QStringLiteral("This file uses no fonts (scanned images or pure vector artwork).");
    else {
        int notEmb = m.fonts.size() - embedded;
        if (notEmb > 0)
            notes << QStringLiteral("%1 font(s) are not embedded — the reader substitutes them, "
                                    "so the page may look different on another machine.").arg(notEmb);
    }
    m_note->setText(notes.join(QStringLiteral("  ")));
}

QString InfoDialog::asText() const {
    QString s;
    for (int i = 0; i < m_table->rowCount(); ++i)
        s += QStringLiteral("%1: %2\n")
                 .arg(m_table->item(i, 0)->text(), m_table->item(i, 1)->text());
    if (m_fonts->rowCount() > 0) {
        s += QStringLiteral("\nFonts\n");
        for (int i = 0; i < m_fonts->rowCount(); ++i)
            s += QStringLiteral("  %1 · %2 · %3 · embedded=%4 · %5 page(s)\n")
                     .arg(m_fonts->item(i, 0)->text(), m_fonts->item(i, 1)->text(),
                          m_fonts->item(i, 2)->text(), m_fonts->item(i, 3)->text(),
                          m_fonts->item(i, 4)->text());
    }
    return s;
}
