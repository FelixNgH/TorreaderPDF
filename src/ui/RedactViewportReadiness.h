#pragma once

namespace redactui {

// The reopened viewport assertion is page-local. A neighboring page may
// still be rendering after this page has published its accepted image.
inline bool viewportReadyForPage(bool pageRenderActive, bool hasAcceptedImage,
                                 bool viewRenderPending) {
    return !pageRenderActive && hasAcceptedImage && !viewRenderPending;
}

} // namespace redactui
