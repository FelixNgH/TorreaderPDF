#pragma once
// CEO 06h55 (bước 1) + DE 08h30 (bước 1: một tiến trình con sống suốt phiên).
// Hai chế độ của `torreader.exe`:
//  - `--render-worker <pdf> <page> <w> <h> <shmKey> [hideOwn]`: một việc, như cũ.
//    Protocol stdout: "OK <w> <h> heavy=<n>\n" hoặc "ERR <lý do>\n". Sau OK, tiến trình con
//    giữ shared memory tới khi đọc được một dòng trên stdin (hoặc EOF).
//  - `--render-worker-serve <pdf>`: nhiều việc. Mỗi dòng stdin "<page> <w> <h> <hideOwn> <shmKey>"
//    là một việc; mỗi việc trả đúng một dòng OK/ERR. "bye" hoặc EOF = thoát. Trang đang nạp
//    được giữ lại khi việc sau cùng trang.
// Bitmap BGRA được ghi vào QSharedMemory có khoá <shmKey> (PDFium riêng, không chung khoá
// s_pdfiumMutex của tiến trình chính).
#include <QString>

// Trả mã thoát (0 = thành công). argv[1] là "--render-worker" hoặc "--render-worker-serve".
int trRenderWorkerMain(int argc, char* argv[]);
