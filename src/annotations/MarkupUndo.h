#pragma once
#include <QColor>
#include <QString>
#include <QRectF>
#include <QList>
#include "AnnotationTypes.h"

struct MarkupUndoEntry {
    // TR-TH1: PageReorder is a document-level action. It stores FULL stable
    // page orders (not a delta) so Ctrl+Z / Ctrl+Y still work after several
    // consecutive drags. `page` is unused (-1) for this kind.
    enum Kind { AddShape, DeleteShape, MoveAnnot, RetextAnnot, RestyleAnnot, AddNote, DeleteNote, ContentsEdit, ResizeStamp, DeleteForeign, PageReorder,
                // TR-AA1: ranh giới MỘT LƯỢT của Bon Agent — doUndo gặp mục này ở đỉnh
                // stack thì gỡ TRỌN turnCount thay đổi của lượt (Ctrl+Z một lần).
                TurnBoundary };
    Kind          kind = AddShape;
    int           page = -1;
    int           turnCount = 0;   // TurnBoundary: số mục undo thuộc một lượt
    QString       uid;
    AnnotSnapshot snap;

    // VIỆC 3-A3 (0921): DeleteForeign — xoá annot NGOÀI theo luật "backup rồi xoá".
    // Sidecar giữ NGUYÊN bản tệp lúc trước khi xoá; Ctrl+Z trích lại đúng object annot.
    QString       trashPath;
    int           trashIndex = -1;   // vị trí /Annots gốc để chèn lại

    // MoveAnnot
    double dxU = 0.0, dyU = 0.0;

    // RetextAnnot
    QString oldText, newText;

    // RestyleAnnot
    QColor oldColor, newColor;
    float  oldWidth = 0.0f,   newWidth = 0.0f;
    bool   oldFill  = false,  newFill  = false;
    int    oldFillAlpha = 255, newFillAlpha = 255;
    float  oldFontSize = 0.0f, newFontSize = 0.0f;
    bool   isFreeText = false;

    // AddNote / DeleteNote
    QRectF  noteRect;
    QString noteText, noteAuthor;
    QColor  noteColor;
    float   noteFontSize = 11.0f;
    bool    noteWithBackground = false;
    bool    noteIsPopup = false;

    // ResizeStamp (Insert Image 2026-08-30): rect co gian toa do hien thi.
    QRectF  rectOld, rectNew;

    // PageReorder (TR-TH1): stable page ids, in visual order.
    QList<int> orderBefore, orderAfter;

    // T12 (DE 18/12): so thu tu chung (dong thoi gian) — 0 = chua gan. Xem markupUndoStamp().
    unsigned long long seq = 0;
};

// T12: bien dem don dieu dung chung cho moi muc chu thich dua vao undoStack. Dung inline (C++17) de moi
// TU dich thay cung mot bien trong exe.
inline unsigned long long markupUndoNextSeq() {
    static unsigned long long counter = 0;
    return ++counter;
}
inline MarkupUndoEntry markupUndoStamp(MarkupUndoEntry e) {
    e.seq = markupUndoNextSeq();
    return e;
}
