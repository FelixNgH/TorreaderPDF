#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 mục 4 — MÁY IN ẢO "TorReader PDF"  (SPEC_TOOLS_MENU_250 §4)
// ══════════════════════════════════════════════════════════════════════════════
// Cách làm (không viết driver riêng, không ký driver):
//   • Dùng driver CÓ SẴN của Windows: "Microsoft Print To PDF".
//   • Cổng riêng = một LOCAL PORT mà TÊN CHÍNH LÀ ĐƯỜNG DẪN TỆP trong thư mục
//     spool của TorReader. Spooler ghi thẳng ra tệp đó, KHÔNG hỏi tên tệp
//     (khác cổng PORTPROMPT: của máy in mặc định).
//   • TorReader nghe thư mục spool; thấy PDF mới đóng xong thì đổi tên theo
//     /Title của tệp (tên tài liệu nguồn do ứng dụng in đặt) rồi mở lên.
//   • Cài/gỡ cần quyền admin MỘT LẦN ⇒ app thử trước, không được thì xin UAC.
//   • Bản MS Store (đóng gói MSIX) KHÔNG cài được máy in ⇒ ẩn toàn bộ mục này.
// ══════════════════════════════════════════════════════════════════════════════

#include <QString>

namespace vprint {

// Tên máy in hiện trong hộp thoại In của mọi ứng dụng.
QString printerName();

// Thư mục spool (tạo nếu chưa có): %LOCALAPPDATA%\TorReader\Spool
QString spoolDir();

// Tệp mà cổng máy in trỏ tới (chính là tên cổng).
QString inboxPath();

// Bản đóng gói MSIX/MS Store? (runtime: GetCurrentPackageFullName; biên dịch:
// TORREADER_STORE_BUILD) ⇒ ẩn mục máy in vì không tạo được printer/port.
bool isStoreBuild();

// Máy in đã có trong hệ thống chưa (EnumPrinters, không cần quyền admin).
bool printerInstalled();

// Cài / gỡ. Trả false + err nếu không xong. `elevate` = đã/không xin UAC:
//   install() tự thử không quyền trước, thất bại mới bật UAC.
bool install(QString* err, bool* askedAdmin = nullptr);
bool uninstall(QString* err, bool* askedAdmin = nullptr);

}  // namespace vprint
