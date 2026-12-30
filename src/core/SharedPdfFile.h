#pragma once
// DE 28/12 muc 3: tien trinh phu (tile-server, render worker) giu tep PDF bang handle co
// FILE_SHARE_DELETE va doc qua FPDF_LoadCustomDocument, de Save (rename) khong bi win32=32.
// Quy tac: goi FPDF_CloseDocument truoc khi huy SharedPdfFile (huy chi dong handle tep).
#include <fpdfview.h>
#include <QByteArray>
#include <QFile>
#include <QString>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <climits>
#endif

namespace tr::core {

class SharedPdfFile {
public:
    SharedPdfFile() = default;
    SharedPdfFile(const SharedPdfFile&) = delete;
    SharedPdfFile& operator=(const SharedPdfFile&) = delete;
    ~SharedPdfFile() { releaseHandle(); }

    // Dong handle tep (goi SAU FPDF_CloseDocument). An toan khi chua mo.
    void close() { releaseHandle(); }

    // Mo tai lieu (nullptr neu loi). Doc theo vi tri bang OVERLAPPED: an toan neu PDFium goi lai tu nhieu luong.
    FPDF_DOCUMENT load(const QString& path, const char* password) {
        releaseHandle();
#ifdef _WIN32
        handle_ = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER size{};
        if (handle_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(handle_, &size)
            || size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(ULONG_MAX)) {
            releaseHandle();
            return nullptr;
        }
        access_.m_FileLen = static_cast<unsigned long>(size.QuadPart);
        access_.m_GetBlock = &SharedPdfFile::readBlock;
        access_.m_Param = this;
        FPDF_DOCUMENT doc = FPDF_LoadCustomDocument(&access_, password);
        if (!doc) releaseHandle();
        return doc;
#else
        return FPDF_LoadDocument(QFile::encodeName(path).constData(), password);
#endif
    }

private:
    void releaseHandle() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) { CloseHandle(handle_); handle_ = INVALID_HANDLE_VALUE; }
#endif
    }
#ifdef _WIN32
    static FPDF_BOOL readBlock(void* param, unsigned long position, unsigned char* buf, unsigned long size) {
        auto* self = static_cast<SharedPdfFile*>(param);
        unsigned long got = 0;
        while (got < size) {
            OVERLAPPED ov{};
            const unsigned long long off = static_cast<unsigned long long>(position) + got;
            ov.Offset = static_cast<DWORD>(off & 0xFFFFFFFFull);
            ov.OffsetHigh = static_cast<DWORD>(off >> 32);
            DWORD chunk = 0;
            if (!ReadFile(self->handle_, buf + got, size - got, &chunk, &ov) || chunk == 0) return 0;
            got += chunk;
        }
        return 1;
    }
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    FPDF_FILEACCESS access_{};
#endif
};

} // namespace tr::core
