// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once
// DE 28/12 muc 3: registry header-only. Moi doi tuong giu tep PDF (PdfRenderer heavy worker,
// ThumbWorkerPool) dang ky mot callback theo duong dan. Truoc khi Save doi ten tep dich,
// replaceFileAtomically goi releaseFileHolders(dich) de tat tien trinh con dang giu tep.
// Chi chay tren luong UI; luong khac bo qua (tranh dong cham tu luong nen).

#include <QCoreApplication>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <QThread>
#include <functional>
#include <QHash>
#include <QList>

namespace tr::core {

struct FileHolderEntry {
    std::function<void(const QString& path)> release;
};

inline QMutex& fileHolderMutex() { static QMutex m; return m; }
inline QHash<const void*, FileHolderEntry>& fileHolderTable() {
    static QHash<const void*, FileHolderEntry> t;
    return t;
}

inline void registerFileHolder(const void* owner, std::function<void(const QString&)> release) {
    QMutexLocker lock(&fileHolderMutex());
    fileHolderTable().insert(owner, FileHolderEntry{std::move(release)});
}

inline void unregisterFileHolder(const void* owner) {
    QMutexLocker lock(&fileHolderMutex());
    fileHolderTable().remove(owner);
}

// Goi tren luong UI truoc khi doi ten tep dich. Tra ve so callback da chay.
inline int releaseFileHolders(const QString& path) {
    if (!QCoreApplication::instance()
        || QThread::currentThread() != QCoreApplication::instance()->thread())
        return 0;
    QList<std::function<void(const QString&)>> calls;
    {
        QMutexLocker lock(&fileHolderMutex());
        for (const FileHolderEntry& e : fileHolderTable()) calls.append(e.release);
    }
    for (const auto& f : calls) f(path);
    return calls.size();
}

} // namespace tr::core
