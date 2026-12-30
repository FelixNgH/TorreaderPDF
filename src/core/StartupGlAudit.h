// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

#include "StartupTiming.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QtGui/qopengl.h>

// Observations of the ordinary current context and actual API return values.
// Never create a context, compile/link/bind again, or select a fallback for audit.
namespace trstartup::glaudit {
inline QString identity(const void* pointer) {
    return QString::number(reinterpret_cast<quintptr>(pointer), 16);
}
inline void write(QJsonObject record) {
    auto& value = trstartup::clock();
    QMutexLocker lock(&value.mutex);
    record.insert("steady_ns", QString::number(trstartup::steadyNanos()));
    record.insert("thread", QString::number(
        reinterpret_cast<quintptr>(QThread::currentThreadId())));
    const auto line = QByteArray("[startup-gl] ")
        + QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    std::fwrite(line.constData(), 1, size_t(line.size()), stderr);
    std::fflush(stderr);
}
template<class Context>
inline void context(const void* view, Context* current) {
    if (!trstartup::enabled()) return;
    const bool valid = current && current->isValid();
    QJsonObject row{{"kind", "context"}, {"view", identity(view)},
        {"context", identity(current)}, {"valid", valid},
        {"vendor", QJsonValue::Null}, {"renderer", QJsonValue::Null},
        {"version", QJsonValue::Null}, {"glsl", QJsonValue::Null}};
    if (valid) {
        const auto format = current->format();
        row.insert("major", format.majorVersion());
        row.insert("minor", format.minorVersion());
        row.insert("profile", int(format.profile()));
        row.insert("renderableType", int(format.renderableType()));
        row.insert("openGLES", current->isOpenGLES());
        row.insert("depthBits", format.depthBufferSize());
        row.insert("stencilBits", format.stencilBufferSize());
        row.insert("samples", format.samples());
        row.insert("swapInterval", format.swapInterval());
        if (auto* functions = current->functions()) {
            const auto add = [&](const char* key, GLenum parameter) {
                if (const auto* text = functions->glGetString(parameter))
                    row.insert(QLatin1String(key), QString::fromUtf8(
                        reinterpret_cast<const char*>(text)));
            };
            add("vendor", GL_VENDOR);
            add("renderer", GL_RENDERER);
            add("version", GL_VERSION);
            // GL 1.x has no GLSL string; do not introduce an invalid-enum query.
            if (format.majorVersion() >= 2) add("glsl", GL_SHADING_LANGUAGE_VERSION);
        }
    }
    write(row);
}
template<class Program>
inline void programStage(const void* view, const char* name, const char* stage,
                         bool success, const Program* program) {
    if (!trstartup::enabled()) return;
    const auto log = program->log();
    write(QJsonObject{{"kind", "program"}, {"view", identity(view)},
        {"program", QString::fromLatin1(name)}, {"stage", QString::fromLatin1(stage)},
        {"programId", int(program->programId())}, {"ok", success},
        {"log", log.left(4096)}, {"logChars", log.size()},
        {"logTruncated", log.size() > 4096}});
}
} // namespace trstartup::glaudit
