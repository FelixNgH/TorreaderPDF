#pragma once
// Rotate View (lead 02/11): xoay HIEN THI 90 do, KHONG ghi vao tep nguoi dung.
// Cach lam: mo tai lieu tu mot BAN SAO TAM co /Rotate moi trang cong them quarter*90 -> moi lop (ve, toa do, markup,
// luot, thumbnail) deu thay trang da xoay that. Khi LUU, /Rotate duoc tra ve gia tri goc (restoreRotation) truoc khi tep roi tay nguoi dung.
#include <QByteArray>
#include <QString>
#include <QVector>

namespace PdfViewRotate {
// dst = ban sao cua src voi /Rotate += quarter*90 cho MOI trang. origRot = /Rotate hieu luc goc (0..3) tung trang.
bool makeRotatedCopy(const QString& src, const QString& dst, const QByteArray& pwd, int quarter,
                     QVector<int>* origRot, QString* err);
// Ghi /Rotate = origRot[i] vao tung trang cua `path` (thay tep tai cho). So trang khong khop => false.
bool restoreRotation(const QString& path, const QByteArray& pwd, const QVector<int>& origRot, QString* err);

// So dang ky theo FPDF_DOCUMENT (AnnotationManager chi biet con tro doc) — luc LUU can biet doc nao dang xoay.
struct Restore { QVector<int> origRot; QByteArray pwd; };
void setRestore(void* doc, const Restore& r);
void clearRestore(void* doc);
bool restoreFor(void* doc, Restore* out);
}  // namespace PdfViewRotate
