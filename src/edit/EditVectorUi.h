#pragma once
#include "EditVectorOps.h"
#include "EditSelection.h"
#include "EditPageEffects.h"
#include <optional>

namespace tr::edit {
struct VectorEditRequest {
    enum class Kind {Properties,Transform,Delete,Copy,Paste,Undo,Redo,Save,PrepareDrag,Discard,ReadText,ReplaceText,AddText,Cut,Watermark,RemoveWatermark};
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
    double pixelsPerPoint=1;
    QRectF dragDisplayBounds;
    bool acknowledgeSignature=false;
    WatermarkSpec watermark;
    QString watermarkImagePath;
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
};
} // namespace tr::edit
