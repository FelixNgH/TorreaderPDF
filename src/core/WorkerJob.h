#pragma once
// DE 26/12 01h52 muc 1: tien trinh phu (torreader.exe --render-worker-serve) khong duoc song sot
// khi app bi tat ngang. Windows: moi tien trinh phu gan vao MOT Job Object co
// JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE (ngay khi start); khi app chet, he dieu hanh dong handle
// job va giet het. Phia tien trinh phu: luong theo doi stdin, pipe dong (cha chet) ⇒ thoat.
#include <QtGlobal>

class QProcess;

// Gan tien trinh vua start() vao job cua app. Goi ngay sau proc->start(). Khong co tac dung tren non-Windows.
void trJobAttachWorker(QProcess* proc);

// Chay trong tien trinh phu che do serve: luong nen thoat tien trinh neu stdin (pipe tu cha) da dong,
// ke ca khi dang ve dở (fgets chua doc toi). Khong co tac dung neu stdin khong phai pipe.
void trStartParentWatch();
