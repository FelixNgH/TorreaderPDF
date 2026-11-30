#pragma once
// Chan doan [stall]: khi TORREADER_STALL_WATCH bat, luong phu lay mau ngan xep cua luong GUI
// moi ~100 ms trong luc no dung >= nguong/2 va ghi "[stallstack]" (ten ham tu .pdb canh exe hoac
// TORREADER_SYMPATH). Chi Windows/MSVC; khong bat bien moi truong thi khong co luong nao chay.
#ifdef Q_OS_WIN
#include <windows.h>
#include <dbghelp.h>
#include <atomic>
#include <thread>
#include <QDebug>
#include <QCoreApplication>
#include <QString>
#pragma comment(lib, "dbghelp.lib")

inline std::atomic<ULONGLONG> g_trHeartbeat{0};   // GetTickCount64 cua lan timer GUI chay gan nhat

inline void trStallSamplerStart(int thrMs) {
    HANDLE hMain = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &hMain,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        return;
    std::thread([hMain, thrMs]() {
        const HANDLE proc = GetCurrentProcess();
        QString path = QCoreApplication::applicationDirPath() + QStringLiteral(";") +
                       qEnvironmentVariable("TORREADER_SYMPATH");
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitializeW(proc, reinterpret_cast<PCWSTR>(path.utf16()), TRUE);
        ULONGLONG lastSample = 0, prevWake = GetTickCount64();
        for (;;) {
            Sleep(25);
            const ULONGLONG now = GetTickCount64(), hb = g_trHeartbeat.load();
            // UX33-01: stall 207-221 ms khong co [stallstack] => luong lay mau cung bi tre? (ca tien trinh/he thong dung)
            if (now - prevWake > 100) qDebug().noquote() << "[stallstack] luong lay mau tre" << (now - prevWake)
                                                          << "ms (Sleep 25): ca tien trinh/he thong bi dung, khong rieng luong GUI";
            prevWake = now;
            if (hb == 0 || now - hb < static_cast<ULONGLONG>(thrMs / 2) || now - lastSample < 100) continue;
            lastSample = now;
            CONTEXT c{}; c.ContextFlags = CONTEXT_FULL;
            if (SuspendThread(hMain) == static_cast<DWORD>(-1)) { qDebug().noquote() << "[stallstack] bi dung" << (now - hb) << "ms: SuspendThread loi" << GetLastError(); continue; }
            const BOOL ok = GetThreadContext(hMain, &c);
            const DWORD gle = ok ? 0 : GetLastError();
            ResumeThread(hMain);
            if (!ok) { qDebug().noquote() << "[stallstack] bi dung" << (now - hb) << "ms: GetThreadContext loi" << gle; continue; }
            const CONTEXT c0 = c;
            // SymInitializeW => ten tra ve la wchar_t (SymFromAddr ANSI chi ra 1 ky tu dau)
            auto nameOf = [&](DWORD64 pc) {
                alignas(SYMBOL_INFOW) char buf[sizeof(SYMBOL_INFOW) + 256 * sizeof(wchar_t)] = {};
                auto* s = reinterpret_cast<SYMBOL_INFOW*>(buf);
                s->SizeOfStruct = sizeof(SYMBOL_INFOW); s->MaxNameLen = 255;
                DWORD64 disp = 0;
                if (SymFromAddrW(proc, pc, &disp, s)) return QString::fromWCharArray(s->Name) + QStringLiteral(" < ");
                HMODULE hm = nullptr; wchar_t mn[MAX_PATH] = {};   // dia chi khong co ten ham: ghi module!offset de biet DLL nao (driver GL?)
                if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCWSTR>(pc), &hm) && GetModuleFileNameW(hm, mn, MAX_PATH)) {
                    const QString full = QString::fromWCharArray(mn);
                    return full.mid(full.lastIndexOf(QLatin1Char('\\')) + 1) + QStringLiteral("+0x") +
                           QString::number(pc - reinterpret_cast<DWORD64>(hm), 16) + QStringLiteral(" < ");
                }
                return QStringLiteral("0x") + QString::number(pc, 16) + QStringLiteral(" < ");
            };
            STACKFRAME64 f{};
            f.AddrPC.Offset = c.Rip; f.AddrFrame.Offset = c.Rbp; f.AddrStack.Offset = c.Rsp;
            f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
            QString out; int nFrames = 0;
            for (int i = 0; i < 28; ++i) {
                if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, hMain, &f, &c, nullptr,
                                 SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || !f.AddrPC.Offset) break;
                out += nameOf(f.AddrPC.Offset); ++nFrames;
            }
            if (nFrames < 2) {   // Sol32: 3 stall chi ra "NtDelayExecution <" (StackWalk64 dung o stub syscall) => tu thao bang .pdata
                out.clear(); CONTEXT x = c0;
                for (int i = 0; i < 28 && x.Rip; ++i) {
                    out += nameOf(x.Rip);
                    DWORD64 base = 0;
                    if (PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(x.Rip, &base, nullptr)) {
                        PVOID hd = nullptr; DWORD64 ef = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, x.Rip, rf, &x, &hd, &ef, nullptr);
                    } else {   // ham la (khong .pdata): dia chi tro ve nam o dinh stack
                        DWORD64 ret = 0;
                        if (!x.Rsp || !ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(x.Rsp), &ret, sizeof ret, nullptr)) break;
                        x.Rip = ret; x.Rsp += 8;
                    }
                }
            }
            qDebug().noquote() << "[stallstack] bi dung" << (now - hb) << "ms:" << out;
        }
    }).detach();
}
#endif
