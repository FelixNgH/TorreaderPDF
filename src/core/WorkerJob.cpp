#include "core/WorkerJob.h"

#include <QProcess>
#include <QThread>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#include <thread>
#include <cstdlib>

namespace {

// Job duy nhat cua app. Khong bao gio CloseHandle: khi app thoat hoac bi tat, he dieu hanh dong handle
// va JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE giet moi tien trinh con con trong job.
HANDLE appWorkerJob() {
    static HANDLE job = [] {
        HANDLE j = CreateJobObjectW(nullptr, nullptr);
        if (!j) return static_cast<HANDLE>(nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof info)) {
            CloseHandle(j);
            return static_cast<HANDLE>(nullptr);
        }
        return j;
    }();
    return job;
}

} // namespace

void trJobAttachWorker(QProcess* proc) {
    if (!proc || proc->processId() == 0) return;
    const HANDLE job = appWorkerJob();
    if (!job) return;
    HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(proc->processId()));
    if (!h) return;
    AssignProcessToJobObject(job, h);
    CloseHandle(h);
}

void trStartParentWatch() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || GetFileType(in) != FILE_TYPE_PIPE) return;
    // Luong nen: PeekNamedPipe loi ERROR_BROKEN_PIPE khi dau ghi (cha) da dong. Khong doc du lieu nen
    // khong tranh voi fgets o luong chinh. Thoat bang _exit: khong chay huy doi tuong PDFium dang do.
    std::thread([in] {
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(in, nullptr, 0, nullptr, &avail, nullptr)) {
                if (GetLastError() == ERROR_BROKEN_PIPE || GetLastError() == ERROR_NO_DATA) _exit(0);
            }
            Sleep(200);
        }
    }).detach();
}

#else

void trJobAttachWorker(QProcess*) {}
void trStartParentWatch() {}

#endif
