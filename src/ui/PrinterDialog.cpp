#include "PrinterDialog.h"
#include "BrandTheme.h"
#include "core/VirtualPrinter.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

PrinterDialog::PrinterDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("TorReader PDF printer"));
    setModal(true);
    setMinimumWidth(520);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("TorReader PDF"), this);
    title->setStyleSheet(QStringLiteral("font-size:16px; font-weight:600;"));
    root->addWidget(title);

    auto* what = new QLabel(
        QStringLiteral("A virtual printer built on the Windows “Microsoft Print To PDF” driver. "
                       "Print from any application to “TorReader PDF” and the PDF opens here, "
                       "saved in the folder below."), this);
    what->setWordWrap(true);
    what->setStyleSheet(QStringLiteral("font-size:12px; color:%1;")
                            .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    root->addWidget(what);

    m_state = new QLabel(this);
    m_state->setWordWrap(true);
    m_state->setStyleSheet(QStringLiteral("font-size:13px; font-weight:600;"));
    root->addWidget(m_state);

    m_spool = new QLabel(this);
    m_spool->setWordWrap(true);
    m_spool->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_spool->setStyleSheet(QStringLiteral("font-size:11px; color:%1;")
                               .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    root->addWidget(m_spool);

    m_note = new QLabel(this);
    m_note->setWordWrap(true);
    m_note->setStyleSheet(QStringLiteral("font-size:11px; color:%1;")
                              .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    root->addWidget(m_note);

    auto* row = new QHBoxLayout;
    auto* openFolder = new QPushButton(QStringLiteral("Open folder"), this);
    m_install = new QPushButton(QStringLiteral("Install printer"), this);
    m_remove  = new QPushButton(QStringLiteral("Remove printer"), this);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    row->addWidget(openFolder);
    row->addStretch(1);
    row->addWidget(m_remove);
    row->addWidget(m_install);
    row->addWidget(close);
    root->addLayout(row);

    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(openFolder, &QPushButton::clicked, this, [] {
        QDir().mkpath(vprint::spoolDir());
        QDesktopServices::openUrl(QUrl::fromLocalFile(vprint::spoolDir()));
    });
    connect(m_install, &QPushButton::clicked, this, &PrinterDialog::doInstall);
    connect(m_remove, &QPushButton::clicked, this, &PrinterDialog::doRemove);

    if (vprint::isStoreBuild()) {
        m_note->setText(QStringLiteral("This build comes from the Microsoft Store, so a printer "
                                       "cannot be installed. Use File ▸ Print ▸ Microsoft Print to PDF instead."));
        m_install->setEnabled(false);
        m_remove->setEnabled(false);
    } else {
        m_note->setText(QStringLiteral("Installing needs administrator permission once (Windows asks). "
                                       "Removing deletes both the printer and its port."));
    }
    refresh();
}

void PrinterDialog::refresh() {
    const bool on = vprint::printerInstalled();
    m_state->setText(on ? QStringLiteral("● Installed — “%1” is in your printer list.")
                              .arg(vprint::printerName())
                        : QStringLiteral("○ Not installed yet."));
    m_state->setStyleSheet(QStringLiteral("font-size:13px; font-weight:600; color:%1;")
                               .arg(on ? BrandTheme::qssColor(BrandTheme::tokens().accent)
                                       : QStringLiteral("#b07d1a")));
    m_spool->setText(QStringLiteral("Printed PDFs land in: %1").arg(QDir::toNativeSeparators(vprint::spoolDir())));
    m_install->setEnabled(!on && !m_busy);
    m_remove->setEnabled(on && !m_busy);
}

void PrinterDialog::doInstall() {
    if (m_busy) return;
    m_busy = true;
    m_state->setText(QStringLiteral("Installing… (Windows may ask for administrator permission)"));
    m_install->setEnabled(false);
    m_remove->setEnabled(false);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto* w = new QFutureWatcher<QString>(this);
    connect(w, &QFutureWatcher<QString>::finished, this, [this, w] {
        const QString err = w->result();
        w->deleteLater();
        QApplication::restoreOverrideCursor();
        m_busy = false;
        refresh();
        if (!err.isEmpty())
            m_note->setText(QStringLiteral("Could not install: %1").arg(err));
        else
            m_note->setText(QStringLiteral("Done. Print from any application and choose “TorReader PDF”."));
    });
    w->setFuture(QtConcurrent::run([] {
        QString err;
        if (vprint::install(&err)) return QString();
        return err;
    }));
}

void PrinterDialog::doRemove() {
    if (m_busy) return;
    m_busy = true;
    m_state->setText(QStringLiteral("Removing…"));
    m_install->setEnabled(false);
    m_remove->setEnabled(false);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto* w = new QFutureWatcher<QString>(this);
    connect(w, &QFutureWatcher<QString>::finished, this, [this, w] {
        const QString err = w->result();
        w->deleteLater();
        QApplication::restoreOverrideCursor();
        m_busy = false;
        refresh();
        m_note->setText(err.isEmpty() ? QStringLiteral("Removed the printer and its port.")
                                      : QStringLiteral("Could not remove: %1").arg(err));
    });
    w->setFuture(QtConcurrent::run([] {
        QString err;
        if (vprint::uninstall(&err)) return QString();
        return err;
    }));
}
