#pragma once
#include <QRect>
#include <QSize>
#include <cmath>

namespace tr::ui {
// E6 (DE 16/12 muc 2): a dirty patch may be pasted into the cached page image only when the image sits on the
// exact same pixel grid as the patch: same view zoom, same raster scale, same page pixel size, the patch lies
// inside the page and its pixels match the region size, and no foreign annotation layer covers this page.
inline bool pageImagePatchFits(const QSize& pagePx, const QSize& pageImagePx, const QRect& region, const QSize& patchPx,
    double cacheScale, double cacheViewZoom, double viewZoom, double patchScale, bool foreignAnnot) {
    if(foreignAnnot)return false;
    if(!std::isfinite(viewZoom) || viewZoom<=0)return false;
    // Cung nguong voi duong sharp (ContinuousView::applyDirtyPatch, tol = 1e-3 * zoom): zoom cua yeu cau sua
    // (sqrt|det displayToWidget|) lech zoom view vai phan nghin, lech ~0,5 px o mep trang.
    const double tol=1e-3*viewZoom;
    if(std::fabs(cacheViewZoom-viewZoom)>tol)return false;
    if(std::fabs(cacheScale-patchScale)>tol || std::fabs(patchScale-viewZoom)>tol)return false;
    if(pagePx.isEmpty() || pageImagePx!=pagePx)return false;
    if(region.isEmpty() || patchPx!=region.size())return false;
    return QRect(QPoint(0,0),pagePx).contains(region);
}
}
