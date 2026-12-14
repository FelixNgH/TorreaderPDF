#pragma once
#include "EditVectorOps.h"
#include "EditSelection.h"
#include "EditPageEffects.h"
#include "core/PdfRedact.h"
#include <optional>

namespace tr::edit {
struct VectorEditRequest {
    enum class Kind {Properties,Transform,Delete,Copy,Paste,Undo,Redo,Save,PrepareDrag,Discard,ReadText,ReplaceText,AddText,Cut,Watermark,RemoveWatermark,Snapshot,Redact,BuildPageBytes};
    Kind kind=Kind::PrepareDrag;
    QVector<ObjectId> ids;
    // Delete only: the current page index, immutable, shared with the UI thread.
    std::shared_ptr<SelectionIndex> baseIndex;
    StrokeProperties properties;
    QTransform transform;
    QByteArray clipboard;
    QString text;
    QByteArray fallbackFont;
    std::optional<float> textSize;
    std::optional<QRgb> textColor;
    QPointF textPosition;
    QString output;
    SaveMode saveMode=SaveMode::NewFile;
    bool saveAs=false;
    bool saveCurrent=false;
    double pixelsPerPoint=1;
    // BETA-128 step 1 (UI): view zoom (device-independent). Delete renders its dirty patch at this scale.
    double viewZoom=0;
    QRectF dragDisplayBounds;
    bool acknowledgeSignature=false;
    WatermarkSpec watermark;
    QString watermarkImagePath;
    QVector<pdfredact::Box> redactBoxes;
    bool redactDrawBlack=true;
};
struct VectorEditResult {
    QString error;
    std::shared_ptr<SelectionIndex> index;
    QVector<ObjectId> selection;
    SelectionSet selected;
    QVector<QRectF> selectionBoxes;
    QRectF selectionBounds;
    QByteArray clipboard;
    QString text;
    float textSize=0;
    QRgb textColor=Qt::black;
    QRectF textBounds;
    bool hasTextObject=false;
    QImage dragBackground,dragForeground;
    QRectF dragDisplayBounds;
    QHash<int,QByteArray> renderPages;
    // BETA-128 step 1 (UI): Delete's dirty rectangle rendered from the live page at viewZoom (px, page dirtyPage).
    QImage dirtyImage;
    QRect dirtyPx;
    double dirtyZoom=0;
    int dirtyPage=-1;
    // BETA-85: bbox (pt, PDF) cua doi tuong vua bi xoa; de ve lai dung vung ban thay vi ca trang.
    QVector<QRectF> removedBoundsPt;
    QSizeF pageSize;
    size_t undoCount=0,redoCount=0;
    bool dirty=false,changed=false;
    bool requiresSignatureWarning=false;
    pdfredact::Report redactReport;
};
} // namespace tr::edit
