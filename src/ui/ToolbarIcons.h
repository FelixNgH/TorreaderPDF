#pragma once
#include <QIcon>
#include <QColor>
#include <QString>

namespace TrIcons {
// Tra ve QIcon don sac ve bang QPainter (net ~1.5 px tren luoi 20x20, bo tron dau net).
// name: open save print undo redo prev next zoomout zoomin select hand find moon
// Tra QIcon rong neu name la.
// Icon co san 2 mode: Normal (mau `color`) va Disabled (cung mau, alpha 90/255).
// Render o 3 kich thuoc: 20, 30, 40 px (de sac nhu DPI 100/150/200) bang addPixmap voi devicePixelRatio tuong ung
// (pixmap 20 logic px: ve o 20, 30, 40 px that, setDevicePixelRatio = size/20.0).
QIcon make(const QString& name, const QColor& color);
}
