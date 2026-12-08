#include "VirtualPrinter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <shellapi.h>
#  include <winspool.h>
#endif

namespace vprint {
namespace {

QString psQuote(const QString& s) {
    QString t = s;
    t.replace(QLatin1Char('\''), QLatin1String("''"));
    return t;
}

// Chạy một đoạn PowerShell. elevate=true ⇒ ShellExecuteEx "runas" (hiện UAC).
bool runPowerShell(const QString& script, bool elevate, int timeoutMs,
                   QString* err, bool* askedAdmin) {
#ifdef _WIN32
    // KHÔNG dùng tệp .ps1 tạm: tệp vừa ghi còn bị khoá (AV/quét nền) nên
    // PowerShell đọc lại sẽ báo "file is being used by another process".
    // Truyền thẳng script qua -EncodedCommand (UTF-16LE + base64) ⇒ không tệp,
    // không quoting, không khoá.
    // QChar là UTF-16 theo endian của máy (LE trên x86) ⇒ đúng định dạng
    // -EncodedCommand mong đợi.
    const QByteArray utf16(reinterpret_cast<const char*>(script.utf16()),
                           script.size() * 2);
    const QString encoded = QString::fromLatin1(utf16.toBase64());
    const QString ps = QStringLiteral("C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    const QStringList psArgs{QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"),
                             QStringLiteral("Bypass"), QStringLiteral("-WindowStyle"),
                             QStringLiteral("Hidden"), QStringLiteral("-EncodedCommand"), encoded};

    if (!elevate) {
        QProcess p;
        p.setProgram(ps);
        p.setArguments(psArgs);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start();
        if (!p.waitForStarted(5000)) {
            if (err) *err = QStringLiteral("cannot start PowerShell");
            return false;
        }
        if (!p.waitForFinished(timeoutMs)) {
            p.kill();
            p.waitForFinished(2000);
            if (err) *err = QStringLiteral("the printer operation timed out");
            return false;
        }
        if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            if (err) {
                QString o = QString::fromLocal8Bit(p.readAll()).trimmed();
                if (o.size() > 400) o = o.right(400);
                *err = o.isEmpty() ? QStringLiteral("PowerShell exit code %1").arg(p.exitCode()) : o;
            }
            return false;
        }
        return true;
    }

    // Nhánh UAC: một cửa sổ xin quyền, chờ tối đa timeoutMs.
    if (askedAdmin) *askedAdmin = true;
    const std::wstring file = ps.toStdWString();
    QString paramStr;
    for (const QString& a : psArgs) {
        if (!paramStr.isEmpty()) paramStr += QLatin1Char(' ');
        paramStr += a.contains(QLatin1Char(' '))
                        ? QStringLiteral("\"%1\"").arg(a)
                        : a;
    }
    std::wstring params = paramStr.toStdWString();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        const DWORD e = GetLastError();
        if (err) *err = (e == ERROR_CANCELLED)
                            ? QStringLiteral("administrator permission was declined")
                            : QStringLiteral("cannot start the elevated helper (error %1)").arg(e);
        return false;
    }
    if (!sei.hProcess) {
        if (err) *err = QStringLiteral("the elevated helper did not start");
        return false;
    }
    const DWORD w = WaitForSingleObject(sei.hProcess, DWORD(timeoutMs));
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    if (w != WAIT_OBJECT_0) {
        if (err) *err = QStringLiteral("the elevated helper timed out");
        return false;
    }
    if (code != 0) {
        if (err) *err = QStringLiteral("the elevated helper failed (exit code %1)").arg(code);
        return false;
    }
    return true;
#else
    Q_UNUSED(script); Q_UNUSED(elevate); Q_UNUSED(timeoutMs); Q_UNUSED(askedAdmin);
    if (err) *err = QStringLiteral("the virtual printer is Windows-only");
    return false;
#endif
}

QString installScript() {
    const QString spool = psQuote(QDir::toNativeSeparators(spoolDir()));
    const QString port  = psQuote(QDir::toNativeSeparators(inboxPath()));
    const QString name  = psQuote(printerName());
    return QStringLiteral(
               "$ErrorActionPreference='Stop'\n"
               "$spool='%1'\n$port='%2'\n$name='%3'\n"
               "New-Item -ItemType Directory -Force -Path $spool | Out-Null\n"
               "if (-not (Get-PrinterPort -Name $port -ErrorAction SilentlyContinue)) { Add-PrinterPort -Name $port }\n"
               "$p = Get-Printer -Name $name -ErrorAction SilentlyContinue\n"
               "if (-not $p) { Add-Printer -Name $name -DriverName 'Microsoft Print To PDF' -PortName $port }\n"
               "else { Set-Printer -Name $name -DriverName 'Microsoft Print To PDF' -PortName $port }\n"
               // Mã thoát phản ánh KẾT QUẢ THẬT, để app biết khi nào cần xin quyền admin.
               "if (-not (Get-Printer -Name $name -ErrorAction SilentlyContinue)) { exit 2 }\n"
               "exit 0\n")
        .arg(spool, port, name);
}

QString uninstallScript() {
    const QString port = psQuote(QDir::toNativeSeparators(inboxPath()));
    const QString name = psQuote(printerName());
    return QStringLiteral(
               "$ErrorActionPreference='Continue'\n"
               "$port='%1'\n$name='%2'\n"
               "if (Get-Printer -Name $name -ErrorAction SilentlyContinue) { Remove-Printer -Name $name -ErrorAction SilentlyContinue }\n"
               "Start-Sleep -Milliseconds 300\n"
               "if (Get-PrinterPort -Name $port -ErrorAction SilentlyContinue) { Remove-PrinterPort -Name $port -ErrorAction SilentlyContinue }\n"
               // Còn máy in ⇒ chưa gỡ được (thiếu quyền) ⇒ thoát khác 0 để app xin admin.
               "if (Get-Printer -Name $name -ErrorAction SilentlyContinue) { exit 2 }\n"
               "exit 0\n")
        .arg(port, name);
}

}  // namespace

QString printerName() { return QStringLiteral("TorReader PDF"); }

QString spoolDir() {
    // Đường dẫn NGẮN, ổn định, không phụ thuộc tên tổ chức/ứng dụng: đường dẫn này
    // chính là TÊN CỔNG máy in nên càng đơn giản càng ít lỗi.
    //   %LOCALAPPDATA%\TorReader\Spool
    QString base = qEnvironmentVariable("LOCALAPPDATA");
    if (base.isEmpty())
        base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
             + QStringLiteral("/TorReader");
    else
        base += QStringLiteral("/TorReader");
    return QDir(base).filePath(QStringLiteral("Spool"));
}

QString inboxPath() { return QDir(spoolDir()).filePath(QStringLiteral("inbox.pdf")); }

bool isStoreBuild() {
#if defined(TORREADER_STORE_BUILD)
    return true;
#else
#  ifdef _WIN32
    // Ứng dụng chạy trong gói MSIX ⇒ không tạo được printer/port.
    //   LONG GetCurrentPackageFullName(UINT32* length, PWSTR name)
    //   Không có danh tính gói ⇒ trả 15700 (APPMODEL_ERROR_NO_PACKAGE).
    typedef LONG (WINAPI *PFN_GCPFN)(UINT32*, PWSTR);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    if (k) {
        auto fn = reinterpret_cast<PFN_GCPFN>(
            reinterpret_cast<void*>(GetProcAddress(k, "GetCurrentPackageFullName")));
        if (fn) {
            UINT32 len = 0;
            const LONG rc = fn(&len, nullptr);
            if (rc != 15700L /* APPMODEL_ERROR_NO_PACKAGE */) return true;
        }
    }
#  endif
    return false;
#endif
}

bool printerInstalled() {
#ifdef _WIN32
    DWORD needed = 0, returned = 0;
    EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, nullptr, 4,
                  nullptr, 0, &needed, &returned);
    if (needed == 0) return false;
    QByteArray buf(int(needed), '\0');
    if (!EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, nullptr, 4,
                       reinterpret_cast<LPBYTE>(buf.data()), needed, &needed, &returned))
        return false;
    auto* info = reinterpret_cast<PRINTER_INFO_4W*>(buf.data());
    const QString want = printerName();
    for (DWORD i = 0; i < returned; ++i)
        if (QString::fromWCharArray(info[i].pPrinterName) == want) return true;
    return false;
#else
    return false;
#endif
}

bool install(QString* err, bool* askedAdmin) {
    QDir().mkpath(spoolDir());
    if (printerInstalled()) return true;
    QString e1;
    if (runPowerShell(installScript(), /*elevate=*/false, 60000, &e1, askedAdmin))
        return true;
    // Không đủ quyền ⇒ xin admin (một lần).
    QString e2;
    if (runPowerShell(installScript(), /*elevate=*/true, 180000, &e2, askedAdmin))
        return true;
    if (err) *err = e2.isEmpty() ? e1 : QStringLiteral("%1 (elevated: %2)").arg(e1, e2);
    return false;
}

bool uninstall(QString* err, bool* askedAdmin) {
    QString e1;
    if (runPowerShell(uninstallScript(), /*elevate=*/false, 60000, &e1, askedAdmin))
        return true;
    QString e2;
    if (runPowerShell(uninstallScript(), /*elevate=*/true, 180000, &e2, askedAdmin))
        return true;
    if (err) *err = e2.isEmpty() ? e1 : QStringLiteral("%1 (elevated: %2)").arg(e1, e2);
    return false;
}

}  // namespace vprint
