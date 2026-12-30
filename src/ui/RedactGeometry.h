#pragma once

#include <QRect>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QTransform>

namespace redactui {

struct PageGeometry {
    QSizeF displaySizePt;
    // PDFium's inverse display mapping for a unit-sized image. This includes
    // the effective page boxes and intrinsic /Rotate, without pixel rounding.
    QTransform normalizedToPage;

    bool isValid() const
    {
        return !displaySizePt.isEmpty() && normalizedToPage.isInvertible();
    }
};

PageGeometry pageGeometry(const QString& path, int page);

// Use the actual image size: rendering and scaling may round each axis
// differently. PDF page points retain their original, unrotated coordinates.
inline QRectF canvasRectToPage(const QRect& pixels, const QSizeF& canvasSize,
                               const PageGeometry& geometry)
{
    if (!geometry.isValid() || canvasSize.isEmpty()) return {};
    const QRectF normalized(pixels.x() / canvasSize.width(),
                            pixels.y() / canvasSize.height(),
                            pixels.width() / canvasSize.width(),
                            pixels.height() / canvasSize.height());
    return geometry.normalizedToPage.mapRect(normalized);
}

inline QRectF pageRectToCanvas(const QRectF& points, const QSizeF& canvasSize,
                               const PageGeometry& geometry)
{
    if (!geometry.isValid() || canvasSize.isEmpty()) return {};
    const QRectF normalized = geometry.normalizedToPage.inverted().mapRect(points);
    return QRectF(normalized.x() * canvasSize.width(),
                  normalized.y() * canvasSize.height(),
                  normalized.width() * canvasSize.width(),
                  normalized.height() * canvasSize.height());
}

} // namespace redactui
