#pragma once
#include "EditVectorOps.h"
#include "EditSelection.h"
#include "EditPageEffects.h"
#include "core/PdfRedact.h"
#include <optional>

namespace tr::edit {
struct VectorEditRequest {
    enum class Kind {Properties,Transform,Delete,Copy,Paste,Undo,Redo,Save,PrepareDrag,Discard,ReadText,ReplaceText,AddText,Cut,Watermark,RemoveWatermark,Snapshot,Redact};
    Kind kind=Kind::PrepareDrag;
    QVector<ObjectId> ids;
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
    QSizeF pageSize;
    size_t undoCount=0,redoCount=0;
    bool dirty=false,changed=false;
    bool requiresSignatureWarning=false;
    pdfredact::Report redactReport;
};
} // namespace tr::edit
