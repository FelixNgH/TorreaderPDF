// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once
#include "EditLicense.h"
#include <QAction>
#include <QDialog>
#include <QFileDialog>
#include <QLabel>
#include <QMainWindow>
#include <QMenuBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <functional>

namespace tr::edit {
inline void installProLicenseAction(QMainWindow& host,std::function<void()> activated) {
    if(host.findChild<QAction*>("proLicenseActivate"))return;
    QMenu* help=nullptr;
    for(auto* action:host.menuBar()->actions())if(action->text().remove('&')=="Help")help=action->menu();
    if(!help)help=host.menuBar()->addMenu("&Help");
    auto* action=help->addAction("Activate Pro license…");
    action->setObjectName("proLicenseActivate");
    QObject::connect(action,&QAction::triggered,&host,[&host,activated=std::move(activated)]{
        QDialog dialog(&host);dialog.setObjectName("proLicenseDialog");dialog.setWindowTitle("TorReader PDF Pro");
        auto* layout=new QVBoxLayout(&dialog);
        auto* status=new QLabel;status->setObjectName("proLicenseStatus");status->setWordWrap(true);status->setTextFormat(Qt::PlainText);
        const auto refresh=[status]{
            const auto license=EditLicense::installed();
            status->setText(license.valid?QStringLiteral("Pro activated for %1").arg(license.licensedTo):license.error);
        };
        refresh();layout->addWidget(status);
        auto* instructions=new QLabel("Import the license file supplied with your Pro purchase. Activation works offline.");
        instructions->setWordWrap(true);layout->addWidget(instructions);
        auto* import=new QPushButton("Import license…");import->setObjectName("proLicenseImport");layout->addWidget(import);
        auto* close=new QPushButton("Close");layout->addWidget(close);
        QObject::connect(close,&QPushButton::clicked,&dialog,&QDialog::accept);
        QObject::connect(import,&QPushButton::clicked,&dialog,[&]{
            const auto path=QFileDialog::getOpenFileName(&dialog,"Import Pro license",{},"Pro license (*.license *.json);;All files (*)");
            if(path.isEmpty())return;
            QString error;
            if(!EditLicense::activate(path,&error)){status->setText(error);return;}
            refresh();if(activated)activated();
        });
        dialog.resize(440,220);dialog.exec();
    });
}
} // namespace tr::edit
