#include "WinOpenDialog.h"
#ifdef Q_OS_WIN
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>

// Tra duong dan (dau /) hoac rong khi huy. *ok=false khi khong tao duoc hop thoai (goi QFileDialog thay the).
QString winPickPdfOpen(quintptr ownerH, const QString& title, const QString& startDir, bool* ok) {
    *ok = false;
    const HWND owner = reinterpret_cast<HWND>(ownerH);
    const HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    QString out;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        DWORD opt = 0;
        dlg->GetOptions(&opt);
        dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
        dlg->SetTitle(reinterpret_cast<LPCWSTR>(title.utf16()));
        COMDLG_FILTERSPEC fs[] = { { L"PDF Files (*.pdf)", L"*.pdf" } };
        dlg->SetFileTypes(1, fs);
        if (!startDir.isEmpty()) {
            IShellItem* si = nullptr;
            const QString nat = QDir::toNativeSeparators(startDir);
            if (SUCCEEDED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(nat.utf16()), nullptr, IID_PPV_ARGS(&si)))) {
                dlg->SetFolder(si);
                si->Release();
            }
        }
        const HRESULT hr = dlg->Show(owner);
        *ok = SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (SUCCEEDED(hr)) {
            IShellItem* r = nullptr;
            if (SUCCEEDED(dlg->GetResult(&r))) {
                PWSTR p = nullptr;
                if (SUCCEEDED(r->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                    out = QDir::fromNativeSeparators(QString::fromWCharArray(p));
                    CoTaskMemFree(p);
                }
                r->Release();
            }
        }
        dlg->Release();
    }
    if (SUCCEEDED(ci)) CoUninitialize();
    return out;
}
QString winPickPdfSave(quintptr ownerH, const QString& title, const QString& initialPath, bool* ok) {
    *ok = false;
    const HWND owner = reinterpret_cast<HWND>(ownerH);
    const HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    QString out;
    IFileSaveDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        DWORD opt = 0;
        dlg->GetOptions(&opt);
        dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT | FOS_NOCHANGEDIR);
        dlg->SetTitle(reinterpret_cast<LPCWSTR>(title.utf16()));
        COMDLG_FILTERSPEC fs[] = { { L"PDF Files (*.pdf)", L"*.pdf" } };
        dlg->SetFileTypes(1, fs);
        dlg->SetDefaultExtension(L"pdf");
        if (!initialPath.isEmpty()) {
            const QFileInfo fi(initialPath);
            const QString name = fi.fileName();
            if (!name.isEmpty()) dlg->SetFileName(reinterpret_cast<LPCWSTR>(name.utf16()));
            IShellItem* si = nullptr;
            const QString nat = QDir::toNativeSeparators(fi.absolutePath());
            if (SUCCEEDED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(nat.utf16()), nullptr, IID_PPV_ARGS(&si)))) {
                dlg->SetFolder(si);
                si->Release();
            }
        }
        const HRESULT hr = dlg->Show(owner);
        *ok = SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (SUCCEEDED(hr)) {
            IShellItem* r = nullptr;
            if (SUCCEEDED(dlg->GetResult(&r))) {
                PWSTR p = nullptr;
                if (SUCCEEDED(r->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                    out = QDir::fromNativeSeparators(QString::fromWCharArray(p));
                    CoTaskMemFree(p);
                }
                r->Release();
            }
        }
        dlg->Release();
    }
    if (SUCCEEDED(ci)) CoUninitialize();
    return out;
}
#endif
