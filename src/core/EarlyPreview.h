#pragma once
// 1.6 (anh tam lan dau, may sach): trang 0 co /Contents la MANG nhieu luong lon (Revit/AutoCAD xuat A1: 8 luong x 19 MB)
// thi FPDF_LoadPage parse het (Windows #2: 7 s) moi ve duoc. Day: cat tai lieu thanh BAN TRICH 1 trang chi giu vai luong
// dau (qpdf, ~vai chuc ms), cho PDFium ve ban trich do o do phan giai thap => nhin duoc net/chu THAT cua trang 1 sau ~1 s,
// trong luc trang day du van parse nhu cu. Chi la anh tam (view thay bang anh that khi co); KHONG ghi vao cache dia.
#include <QImage>
#include <QString>

namespace EarlyPreview {
// Goi tu luong nen. Anh rong neu tep khong hop (ma hoa, /Contents don, tong luong < ~6 MB: parse day du da nhanh) hoac loi.
QImage render(const QString& path, int longSidePx);
}
