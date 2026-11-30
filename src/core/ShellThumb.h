#pragma once
// 1.6 (D): thumbnail he thong (Windows) — CHI lay khi da co san trong cache cua he thong; khong co thi tra anh rong NGAY,
// tuyet doi khong keo shell di tao thumbnail (SIIGBF_INCACHEONLY). Linux/macOS: luon rong.
// Chay tren luong nen (khoi tao COM rieng); da cat vien trong suot, nen trang.
#include <QString>
#include <QImage>

namespace ShellThumb {
QImage cachedOnly(const QString& path, int px);
// Chi cho harness do (--shellthumb-probe): tao thumbnail neu chua co (KHONG dung trong app).
QImage forceGenerate(const QString& path, int px);
// HRESULT cua lan goi shell cuoi (chan doan; 0 tren nen tang khac).
long lastHresult();
}
