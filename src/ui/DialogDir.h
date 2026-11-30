#pragma once
// UX gate 28/10: hop thoai Mo/Luu khong co thu muc dau => Windows mo o thu muc lam viec cua tien trinh (System32 / thu muc cai dat).
// Nho thu muc lan truoc; chua co thi dung Documents.
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QString>

inline QString dialogStartDir() {
    const QString last = QSettings().value(QStringLiteral("ui/lastOpenDir")).toString();
    if (!last.isEmpty() && QFileInfo(last).isDir()) return last;
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
}
inline void rememberDialogDir(const QString& file) {
    if (!file.isEmpty()) QSettings().setValue(QStringLiteral("ui/lastOpenDir"), QFileInfo(file).absolutePath());
}
