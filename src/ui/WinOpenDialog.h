#pragma once
// UX_THAT u7 (28/10): hop thoai Open native cua Windows ton 220-350 ms de TAO (shell nap namespace/extension) + dong.
// QFileDialog chay no tren luong UI => UI dung 3 lan > 200 ms trong 10 phut (Windows #2). Hop thoai cua he thong
// van la chinh no (IFileOpenDialog), nhung chay o luong rieng (STA); luong UI van xu ly thong diep. Owner o luong khac la
// dung duoc voi common dialog (he thong tu vo hieu hoa owner trong luc hien). Cai dat o WinOpenDialog.cpp (tach de macro cua
// shobjidl.h khong lan sang MainWindow.cpp).
#include <QString>
#ifdef Q_OS_WIN
// Tra duong dan (dau /) hoac rong khi huy. *ok=false khi khong tao duoc hop thoai (goi QFileDialog thay the). owner = HWND.
QString winPickPdfOpen(quintptr owner, const QString& title, const QString& startDir, bool* ok);
// UX_THAT (Save As ~400 ms tren UI luc tao hop thoai): cung cach, IFileSaveDialog o luong rieng. initialPath = duong dan tep goc (co the rong).
QString winPickPdfSave(quintptr owner, const QString& title, const QString& initialPath, bool* ok);
#endif
