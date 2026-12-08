#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-AG1 — 2 tinh nang "mo rong" (SPEC_AGENTIC_2026-11-08)
// ══════════════════════════════════════════════════════════════════════════════
// LUAT §0 cua spec:
//   • CA BA MAC DINH TAT. Khong co khoa trong QSettings ⇒ false ⇒ app chay y nhu
//     cu: khong mo cong mang, khong tai gi, khong hien nut moi.
//   • Moi thu chay TREN MAY, khong gui PDF/chu di dau, khong can tai khoan.
//   • Cau hinh luu bang QSettings dang INI canh file chay (portable, KHONG ghi
//     registry — xem settings() ben duoi).
//
// Mot cho duy nhat dinh nghia khoa — khong rai chuoi "ext/..." khap noi.
#include <QSettings>
#include <QString>
#include <QCoreApplication>
#include <QFileInfo>
#include <QDir>
#include <QCryptographicHash>

namespace extfeat {

inline QSettings& userSettings() {
#if defined(TR_EDIT_BETA) && TR_EDIT_BETA
    static QSettings s(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("TorReader-Edit-Beta"), QStringLiteral("ext"));
#else
    static QSettings s(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("TorReader"), QStringLiteral("ext"));
#endif
    return s;
}

// ══════════════════════════════════════════════════════════════════════════
// 🔴 KHÔNG GHI REGISTRY (spec §0.3: "App vẫn portable; không ghi registry").
// Trước bản này 3 công tắc dùng QSettings() mặc định = HKCU trên Windows, tức
// là VI PHẠM luật owner. Nay dùng QSettings **dạng INI** đặt cạnh file chạy
// (đúng kiểu portable: copy cả thư mục sang máy khác là giữ nguyên cài đặt).
// Không ghi được cạnh exe (Program Files / MSIX read-only) ⇒ lùi về thư mục
// cấu hình chuẩn của người dùng. Chỉ tạo tệp khi người dùng THẬT SỰ bật một
// công tắc ⇒ "tắt hết" vẫn không sinh tệp nào.
inline QSettings& settings() {
    static QSettings* s = nullptr;
    if (!s) {
        const QString dir = QCoreApplication::applicationDirPath();
        const QString ini = QDir(dir).filePath(QStringLiteral("torreader-ext.ini"));
        const QFileInfo fi(ini);
        const bool canWrite = QFileInfo(dir).isWritable()
                           && (!fi.exists() || fi.isWritable());
        // Reading a shipped INI never requires write access (ZIP extraction,
        // Program Files and read-only media must keep their feature flags).
        if (fi.exists() || canWrite) {
            s = new QSettings(ini, QSettings::IniFormat);
        } else {
            s = &userSettings();
        }
    }
    return *s;
}

// ── khoa QSettings ───────────────────────────────────────────────────────────
inline const char* kProtectOriginal = "ext/protect_original";   // #4
inline const char* kCaptureRegion   = "ext/capture_region";     // #3
inline const char* kEditDev          = "ext/edit_dev";           // Edit PDF, L0

inline QString readOnlyOverride(const char* key) {
    const auto path = QFileInfo(settings().fileName()).absoluteFilePath().toUtf8();
    return QStringLiteral("portable-overrides/")
        + QString::fromLatin1(QCryptographicHash::hash(path, QCryptographicHash::Sha256).toHex())
        + QLatin1Char('/') + QLatin1String(key);
}
inline bool flag(const char* key) {
    // Deliberate changes on read-only media are scoped to that portable path;
    // unrelated old UserScope flags cannot hide a shipped Edit entry point.
    if (!settings().isWritable() && userSettings().contains(readOnlyOverride(key)))
        return userSettings().value(readOnlyOverride(key)).toBool();
    return settings().value(QLatin1String(key), false).toBool();
}
inline void setFlag(const char* key, bool on) {
    QSettings& s = settings();
    if (s.isWritable()) {
        s.setValue(QLatin1String(key), on);
        s.sync();
    } else {
        auto& writable = userSettings();
        writable.setValue(readOnlyOverride(key), on);
        writable.sync();
    }
}

inline bool protectOriginal() { return flag(kProtectOriginal); }
inline bool captureEnabled()  {
    return false;
}

} // namespace extfeat
