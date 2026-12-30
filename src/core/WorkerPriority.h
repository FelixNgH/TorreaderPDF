#pragma once
// CEO 30/12: tren CPU hai loai nhan (P/E), Windows 10 don luong uu tien duoi Normal vao nhan E du nhan P dang ranh.
// Do trang CAD 2,28 trieu vat (i5-13400F): FPDF_LoadPage 1,38 s o Normal, 5,94 s o Low.
// DE 30/12 12h35 muc 4: CAM dat luong ve ve LowPriority. Moi may (ke ca <= 4 nhan) chay Normal.
#include <QThread>
namespace tr::core {
inline QThread::Priority workerPriority() {
    return QThread::NormalPriority;
}
}
