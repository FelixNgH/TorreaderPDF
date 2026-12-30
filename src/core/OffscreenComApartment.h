#pragma once

#include <QtCore/QByteArray>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#endif

// The Windows platform plugin holds COM for the GUI thread. Offscreen has no
// such owner; Qt's cached WinRT locale factory can otherwise outlive its DLL.
// Construct before QApplication so the apartment also covers Qt's destruction.
class OffscreenComApartment final {
public:
    OffscreenComApartment() {
#ifdef Q_OS_WIN
        if (qgetenv("QT_QPA_PLATFORM").split(':').first() == "offscreen") {
            m_initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (m_initialized == RPC_E_CHANGED_MODE)
                m_initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        }
#endif
    }
    ~OffscreenComApartment() {
#ifdef Q_OS_WIN
        if (SUCCEEDED(m_initialized)) CoUninitialize();
#endif
    }
    OffscreenComApartment(const OffscreenComApartment&) = delete;
    OffscreenComApartment& operator=(const OffscreenComApartment&) = delete;

private:
#ifdef Q_OS_WIN
    HRESULT m_initialized = E_FAIL;
#endif
};
