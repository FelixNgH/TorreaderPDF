#pragma once
#include <QString>
#include <QList>

// TR-TH1 — single implementation of "write this PDF out with a new page order".
//
// Deliberately depends on QtCore + PDFium ONLY (no QPDF, no PdfDocument, no
// AnnotationManager) so the offscreen QTest can link and exercise the real
// code that MainWindow uses, including a 300-page timing check.
//
// `newOrder` MUST be a full permutation of 0..pageCount-1: newOrder[j] is the
// CURRENT page index that must become page j in the output. Any other value is
// rejected (the old code silently dropped out-of-range/duplicate indices and
// produced a document with fewer pages).
//
// The document is loaded from `inputPath`, reordered IN PLACE with
// FPDF_MovePages (outlines, links, metadata, annotations and form fields stay
// attached to their page objects) and written with FPDF_SaveAsCopy. No
// FPDF_CreateNewDocument + FPDF_ImportPagesByIndex rebuild, so a 300-page file
// is a copy, not 300 page-import operations.
//
// Callers must serialize access to PDFium (PdfEditor::reorderPages holds
// PdfDocument::pdfiumGlobalMutex(); the QTest is single-threaded).
bool trApplyPageOrder(const QString& inputPath, const QList<int>& newOrder,
                      const QString& outputPath, QString* error = nullptr);
