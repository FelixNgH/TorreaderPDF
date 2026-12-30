// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once
#include "StartupTiming.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QSettings>

namespace trstartup {
inline void configureAuditProfile() {
    if (!enabled()) return;
    const QString path = qEnvironmentVariable("TR_STARTUP_AUDIT_PROFILE");
    if (path.isEmpty()) return;
    const QString absolute = QDir(path).absolutePath();
    // Windows known-folder paths ignore APPDATA overrides. A unique
    // organization also separates the ordinary single-instance endpoint.
    QCoreApplication::setOrganizationName(QStringLiteral("TorReader-Startup-Audit-")
        + QString::fromLatin1(QCryptographicHash::hash(absolute.toUtf8(),
              QCryptographicHash::Sha256).toHex().left(16)));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, absolute);
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, absolute + "/system");
}
} // namespace trstartup
