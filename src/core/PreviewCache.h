#pragma once
// 1.6 (C): bo dem anh xem truoc TREN DIA. Mo lai tep da xem => co anh trang 1..3 (mo) ngay, truoc khi
// PDFium parse xong. Khoa = (duong dan chuan hoa, kich thuoc, mtime): lech mot trong ba => bo anh cu.
//   • thu muc: <QStandardPaths::CacheLocation>/preview (hoac $TORREADER_PREVIEW_DIR — dung cho test)
//   • moi tep PDF = mot tep .trpv (header + toi da kMaxPages anh PNG ~kWidthPx rong)
//   • tran kMaxBytes tong dung luong; muc cu hon kMaxAgeDays ngay bi don
//   • hong / khong ghi duoc thu muc => bo qua em, KHONG anh huong viec mo tep
// Tep co mat khau / ma hoa KHONG duoc luu (noi goi quyet dinh qua allowed()).
#include <QString>
#include <QImage>
#include <QHash>

class PreviewCache {
public:
    static constexpr int    kMaxPages   = 3;                    // trang 0..2
    static constexpr int    kWidthPx    = 400;
    static constexpr qint64 kMaxBytes   = 100ll * 1024 * 1024;
    static constexpr int    kMaxAgeDays = 30;

    struct Key {
        QString canon;       // QFileInfo::canonicalFilePath()
        qint64  size  = -1;
        qint64  mtime = -1;  // ms epoch
        bool valid() const { return !canon.isEmpty() && size >= 0; }
    };

    // Doc stat cua tep ngay luc goi. valid()==false neu tep khong ton tai.
    static Key keyFor(const QString& path);
    static QString dir();

    // Cac anh da luu cho DUNG khoa nay (trang -> anh RGB32). Lech khoa / hong / het han => rong (va xoa tep).
    static QHash<int, QImage> load(const Key& k);
    // Them / thay anh cua mot trang (an toan da luong; goi tu luong nen). Tu thu nho ve kWidthPx.
    static bool store(const Key& k, int page, const QImage& img);
    // Don: tep cu hon kMaxAgeDays + cat theo tran dung luong (xoa tep cu nhat truoc).
    static void prune(qint64 maxBytes = kMaxBytes, int maxAgeDays = kMaxAgeDays);
    static void clearAll();     // chi de test / thao tac "xoa cache" thu cong

    // Tu kiem tra (--preview-selftest): 0 = PASS.
    static int selfTest(const QString& workDir);
};
