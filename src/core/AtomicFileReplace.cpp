// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#include "AtomicFileReplace.h"
#include "FileHolderRegistry.h"

#include <QFile>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif

bool replaceFileAtomically(const QString& source, const QString& destination,
                           QString* error)
{
    if (!QFileInfo::exists(source)) {
        if (error) *error = QStringLiteral("source does not exist: ") + source;
        return false;
    }
    if (QFileInfo(source).size() == 0) {
        if (error) *error = QStringLiteral("source is empty: ") + source;
        return false;
    }

    // DE 25/12 10h37 m2: Windows doi ten (rename) GHI DE duoc tep chi doc va mat thuoc tinh chi doc.
    // Tep dich chi doc ⇒ tu choi, bao ro, giu nguyen tep goc.
    if (QFileInfo::exists(destination) && !QFileInfo(destination).isWritable()) {
        if (error) *error = QStringLiteral("destination is read-only: ") + destination;
        return false;
    }

    const QString staged = destination + QStringLiteral(".savetmp");
    QFile::remove(staged);
    if (!QFile::copy(source, staged)) {
        if (error) *error = QStringLiteral("copy to staged failed: ") + staged;
        QFile::remove(staged);
        return false;
    }
    if (QFileInfo(staged).size() != QFileInfo(source).size()) {
        if (error) *error = QStringLiteral("staged size mismatch");
        QFile::remove(staged);
        return false;
    }

    bool haveBackup = false;
    const QString backup = destination + QStringLiteral(".savebak");
    if (QFileInfo::exists(destination)) {
        // DE 28/12 muc 3: tat render-worker dang giu tep dich (Save khi tab van mo).
        const int nHolders = tr::core::releaseFileHolders(destination);
        qInfo().noquote() << "[save] release holders n=" << nHolders << destination;
        QFile::remove(backup);
        QFile backupFile(destination);
        bool renamed = false;
        unsigned long winErr = 0;
#ifdef _WIN32
        // DE 28/12 muc 3: tile-server va render-worker nay mo tep bang SharedPdfFile (FILE_SHARE_DELETE),
        // nen rename khong con gap ERROR_SHARING_VIOLATION (32) tu chung. Van giu vong thu lai toi 5 s,
        // moi 100 ms, de phong tien trinh khac (ngoai SharedPdfFile) con giu tep; loi khac bao ngay.
        const std::wstring wDest = QDir::toNativeSeparators(destination).toStdWString();
        const std::wstring wBak = QDir::toNativeSeparators(backup).toStdWString();
        for (int waited = 0;; waited += 100) {
            renamed = MoveFileExW(wDest.c_str(), wBak.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
            winErr = renamed ? 0 : GetLastError();
            if (renamed || winErr != ERROR_SHARING_VIOLATION || waited >= 5000) break;
            Sleep(100);
        }
#else
        renamed = backupFile.rename(backup);
#endif
        if (!renamed) {
            // Chan doan (DE 28/12 muc 3): ma loi Win32 (32=sharing violation, 1224=user-mapped section, 5=access denied).
            if (error) *error = QStringLiteral("backup rename failed: ") + destination
                              + QStringLiteral(" [win32=%1]").arg(winErr)
                              + QStringLiteral(" ") + backupFile.errorString();
            QFile::remove(staged);
            return false;
        }
        haveBackup = true;
    }
    if (!QFile::rename(staged, destination)) {
        if (haveBackup) QFile::rename(backup, destination);
        QFile::remove(staged);
        if (error) *error = QStringLiteral("final rename failed: ") + staged
                          + QStringLiteral(" -> ") + destination;
        return false;
    }
    if (haveBackup) QFile::remove(backup);
    return true;
}
