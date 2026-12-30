#pragma once

#include <QString>

namespace tr::core {

// DE 20/12 (muc 1c): render MOT o 512 px cua trang (pageIndex, dpi) ra PNG.
// Chay trong tien trinh rieng (worker): dung PDFium rieng cua tien trinh do, KHONG qua
// s_pdfiumMutex cua UI. Toa do o: (col,row) theo luoi pyramidGrid(). Tra false + err neu loi.
bool renderPyramidTile(const QString& pdfPath, int pageIndex, int dpi, int col, int row,
                       const QString& outPngPath, QString* err = nullptr);

// Dung moi o cua trang (1 lan mo tai lieu) vao outDir voi ten pyramidTileFileName(md5,...).
// Tra so o co san/da dung (>=0) hoac -1 neu loi. O da ton tai duoc giu nguyen.
int renderPyramidPage(const QString& pdfPath, int pageIndex, int dpi, const QString& outDir,
                      const QString& md5, QString* err = nullptr);

// DE 20/12 (do chi phi, chi chan doan): thoi gian 1 o 512 px so voi ca trang (ms). Tra false + err neu loi.
bool timePyramidTileVsPage(const QString& pdfPath, int pageIndex, int dpi, int col, int row,
                           double* tileMs, double* pageMs, QString* err = nullptr);

// DE 21/12: so object trang (gom object con cua form) do trong tien trinh rieng. Tra false + err neu loi.
bool countPageObjects(const QString& pdfPath, int pageIndex, int* count, QString* err = nullptr);
// DE 22/12 (15h45): tien trinh SONG (--tile-server). Mo tai lieu MOT lan, doc dong lenh stdin
// "<page> <dpi> <c0> <r0> <c1> <r1>" (ve hinh chu nhat o trong 1 lan duyet trang), tra stdout
// "OK <so o>" / "ERR <ly do>" moi dong. "QUIT" hoac EOF => thoat. Tra 0 khi thoat binh thuong.
int runPyramidTileServer(const QString& pdfPath, const QString& outDir, const QString& md5);

} // namespace tr::core

#include <QImage>
#include <QRect>
#include <QSizeF>

namespace tr::core {

// DE 20/12 (muc 3d): ghep vung nhin regionPx (device px o muc dpi) tu cac o cache da co.
// Chi tra ảnh khi DU MOI o giao vung deu co tren dia (khong noi suy, khong ve lai). Null neu thieu.
QImage pyramidComposeRegion(const QString& cacheRoot, const QString& md5, int page, int dpi,
                            QSizeF pagePts72, QRect regionPx);

} // namespace tr::core

namespace tr::core {
// DE 21/12 (YEU_CAU_ZOOM_COLDCACHE a): 1 o bang matrix+clip so voi renderOne; meanDiff = lech TB 0-255 (grayscale).
bool timePyramidTileClipVsFull(const QString& pdfPath, int pageIndex, int dpi, int col, int row,
                               double* clipMs, double* fullMs, double* meanDiff, QString* err);
} // namespace tr::core

namespace tr::core {
// DE 21/12 (YEU_CAU_ZOOM_COLDCACHE c): render tien trinh co pause; pauses/firstMs/totalMs/status.
bool timePyramidProgressive(const QString& pdfPath, int pageIndex, int dpi, int* pauses, double* firstMs,
                            double* totalMs, int* status, QString* err);
} // namespace tr::core
