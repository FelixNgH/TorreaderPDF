#pragma once

#include <QAbstractScrollArea>
#include <QCoreApplication>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPaintEvent>

namespace UiAutomation {
inline QImage readViewportFramebuffer(QAbstractScrollArea& area)
{
    auto* gl = qobject_cast<QOpenGLWidget*>(area.viewport());
    if (!gl || !gl->isValid()) return {};
    // QWidget::repaint() may only flush dirty children and leave the viewport
    // untouched. A preceding window grab invokes the bare GL widget's empty
    // paintGL(), so its FBO can then contain black. Dispatch to the scroll
    // area's actual viewport paint handler and read before window composition.
    QPaintEvent paint(gl->rect());
    QCoreApplication::sendEvent(gl, &paint);
    gl->makeCurrent();
    auto* context = gl->context();
    if (!context) { gl->doneCurrent(); return {}; }
    const auto dpr = gl->devicePixelRatioF();
    QImage pixels(qRound(gl->width() * dpr), qRound(gl->height() * dpr), QImage::Format_RGBA8888);
    auto* functions = context->functions();
    functions->glBindFramebuffer(GL_FRAMEBUFFER, gl->defaultFramebufferObject());
    functions->glPixelStorei(GL_PACK_ALIGNMENT, 1);
    functions->glReadPixels(0, 0, pixels.width(), pixels.height(), GL_RGBA, GL_UNSIGNED_BYTE, pixels.bits());
    gl->doneCurrent();
    auto out = pixels.mirrored(false, true).convertToFormat(QImage::Format_RGB32);
    out.setDevicePixelRatio(1.0);
    return out;
}
}
