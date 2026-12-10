#pragma once

#include "EditSelectionUi.h"
#include <QCoreApplication>
#include <QDir>
#include <QLibrary>
#include <QMainWindow>
#include <QMutex>

namespace tr::edit {

// Host-owned PDFium lifetime and lock; no document/view crosses into a worker.
struct SelectionLibraryHooks {
    void (*addRef)() = nullptr;
    void (*release)() = nullptr;
    QMutex* mutex = nullptr;
};

// This small host adapter links only Qt. The engine and UI live in the optional
// module, including the default loader and its worker-owned editing session.
inline QObject* installSelectionModule(QMainWindow& host, SelectionUiBindings bindings,
                                      bool enabled, SelectionLibraryHooks hooks = {},
                                      QString* error = nullptr, const QString& modulePath = {}) {
    if (!enabled) return nullptr;
    const auto path = modulePath.isEmpty()
        ? QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module"))
        : modulePath;
    QLibrary module(path);
    // A cancelled PDFium worker may finish after its window has been destroyed.
    module.setLoadHints(QLibrary::ResolveAllSymbolsHint | QLibrary::PreventUnloadHint);
    using Install = QObject* (*)(QMainWindow*, SelectionUiBindings*, const SelectionLibraryHooks*);
    // v5 adds live-session Redact callbacks and request/result fields. Reject a mixed package
    // instead of interpreting a shorter bindings struct from an older host.
    const auto install = reinterpret_cast<Install>(module.resolve("tr_edit_install_v5"));
    if (!install) {
        if (error) *error = module.errorString();
        return nullptr;
    }
    auto* controller = install(&host, &bindings, &hooks);
    if (controller) controller->setObjectName(QStringLiteral("contentEditController"));
    else if (error) *error = QStringLiteral("Edit module requires PDFium lifetime/lock hooks or a loader.");
    return controller;
}

} // namespace tr::edit
