#pragma once
// 1.6 (A): bat dau mo tai lieu + nap trang 0 NGAY khi biet duong dan tep (truoc khi dung cua so, chong len ~1,35 s
// khoi dong). MainWindow::openFile() nhan lai CHINH tai lieu do (cung handle) — handle chi dong mot lan, boi DocTab.
#include <QString>
#include <QFuture>
#include <QImage>
#include <memory>

class PdfDocument;

namespace EarlyOpen {

// Goi tu luong chinh, sau khi QApplication da dung. Bo qua em neu tep khong ton tai / khong phai .pdf.
void start(const QString& path);

struct Taken {
    std::unique_ptr<PdfDocument> doc;   // da (hoac dang) mo
    QFuture<bool> openFuture;           // ket qua open() — chua tinh viec nap trang 0
    QFuture<QImage> previewFuture;      // anh tam trang 0 (rong neu khong hop) — MainWindow lang nghe
    qint64 startedMs = 0;               // ms (steady) luc start()
};

// Luong chinh. true neu `path` trung tep dang mo som (chi dung DUNG MOT LAN).
bool take(const QString& path, Taken& out);

// ms ke tu luc tien trinh duoc tao (Windows: GetProcessTimes = moc harness do; Linux: tu luc nap thu vien) — ghi vao log.
qint64 sinceProcessStartMs();

}
