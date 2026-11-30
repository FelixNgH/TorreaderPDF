#include "ToolbarIcons.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPen>
#include <QPolygonF>

static void drawGlyph(QPainter& p, const QString& name)
{
    if (name.isEmpty())
        return;

    if (name == "open") {
        QPainterPath path;
        path.moveTo(2.5, 6);
        path.lineTo(2.5, 15.5);
        path.lineTo(17.5, 15.5);
        path.lineTo(17.5, 7.5);
        path.lineTo(9, 7.5);
        path.lineTo(7.5, 5.5);
        path.lineTo(2.5, 5.5);
        path.closeSubpath();
        p.drawPath(path);
    } else if (name == "save") {
        p.drawRoundedRect(QRectF(3, 3, 14, 14), 1.5, 1.5);
        p.drawRect(QRectF(6, 3, 8, 5));
        p.drawRect(QRectF(6, 11, 8, 6));
    } else if (name == "print") {
        p.drawRoundedRect(QRectF(3, 7, 14, 7), 1.5, 1.5);
        p.drawRect(QRectF(6, 3, 8, 4));
        p.drawRect(QRectF(6, 11, 8, 6));
    } else if (name == "undo") {
        QPainterPath path;
        path.moveTo(7, 5);
        path.lineTo(4, 8);
        path.lineTo(7, 11);
        path.moveTo(4, 8);
        path.lineTo(11, 8);
        path.cubicTo(15, 8, 16.5, 10, 16.5, 12.5);
        path.cubicTo(16.5, 15, 14.5, 16, 12, 16);
        path.lineTo(8, 16);
        p.drawPath(path);
    } else if (name == "redo") {
        QPainterPath path;
        path.moveTo(13, 5);
        path.lineTo(16, 8);
        path.lineTo(13, 11);
        path.moveTo(16, 8);
        path.lineTo(9, 8);
        path.cubicTo(5, 8, 3.5, 10, 3.5, 12.5);
        path.cubicTo(3.5, 15, 5.5, 16, 8, 16);
        path.lineTo(12, 16);
        p.drawPath(path);
    } else if (name == "prev") {
        QPolygonF poly;
        poly << QPointF(12.5, 4.5) << QPointF(7, 10) << QPointF(12.5, 15.5);
        p.drawPolyline(poly);
    } else if (name == "next") {
        QPolygonF poly;
        poly << QPointF(7.5, 4.5) << QPointF(13, 10) << QPointF(7.5, 15.5);
        p.drawPolyline(poly);
    } else if (name == "zoomout") {
        p.drawEllipse(QPointF(8.5, 8.5), 5.5, 5.5);
        p.drawLine(QPointF(12.5, 12.5), QPointF(17, 17));
        p.drawLine(QPointF(6, 8.5), QPointF(11, 8.5));
    } else if (name == "zoomin") {
        p.drawEllipse(QPointF(8.5, 8.5), 5.5, 5.5);
        p.drawLine(QPointF(12.5, 12.5), QPointF(17, 17));
        p.drawLine(QPointF(6, 8.5), QPointF(11, 8.5));
        p.drawLine(QPointF(8.5, 6), QPointF(8.5, 11));
    } else if (name == "select") {
        p.drawLine(QPointF(10, 4), QPointF(10, 16));
        p.drawLine(QPointF(7, 4), QPointF(13, 4));
        p.drawLine(QPointF(7, 16), QPointF(13, 16));
    } else if (name == "hand") {
        p.drawLine(QPointF(6, 11), QPointF(6, 6.5));
        p.drawLine(QPointF(8.5, 10), QPointF(8.5, 4.5));
        p.drawLine(QPointF(11, 10), QPointF(11, 3.5));
        p.drawLine(QPointF(13.5, 10), QPointF(13.5, 4.5));
        p.drawLine(QPointF(16, 11), QPointF(16, 6.5));
        QPainterPath path;
        path.moveTo(6, 11);
        path.lineTo(6, 12);
        path.cubicTo(6, 15.5, 8.5, 17, 11, 17);
        path.cubicTo(13.5, 17, 16, 15.5, 16, 12);
        path.lineTo(16, 11);
        p.drawPath(path);
    } else if (name == "find") {
        p.drawEllipse(QPointF(8.5, 8.5), 5.5, 5.5);
        p.drawLine(QPointF(12.5, 12.5), QPointF(17.5, 17.5));
    } else if (name == "moon") {
        QPainterPath path;
        path.moveTo(14, 3.5);
        path.cubicTo(9, 4, 6, 8, 6.5, 12.5);
        path.cubicTo(7, 16, 10.5, 17.5, 13.5, 16.5);
        path.cubicTo(9.5, 15, 9, 9, 14, 3.5);
        path.closeSubpath();
        p.drawPath(path);
    }
}

QIcon TrIcons::make(const QString& name, const QColor& color)
{
    QIcon ic;
    for (int px : {20, 30, 40}) {
        for (int mode = 0; mode < 2; ++mode) {
            QPixmap pm(px, px);
            pm.fill(Qt::transparent);
            pm.setDevicePixelRatio(px / 20.0);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            QColor c = color;
            if (mode == 1)
                c.setAlpha(90);
            p.setPen(QPen(c, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            drawGlyph(p, name);
            p.end();
            ic.addPixmap(pm, mode == 0 ? QIcon::Normal : QIcon::Disabled);
        }
    }
    return ic;
}
