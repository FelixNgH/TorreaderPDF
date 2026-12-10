# SPEC — EDIT PDF PRO cho TorReader PDF (desktop trước) — 2026-12-02

> Owner chốt 02/12: bản offline 2.5.0 đã ổn định ⇒ bắt đầu Edit PDF Pro. "Không cần lo thời gian" — làm ĐÚNG, theo lớp.
> Nghiên cứu nền: `D:\_nghien_cuu\edit_pdf\BAO_CAO.md` (Antigravity Gemini 4 Neon, 02/12) — mục 1, 4, 5, 6, 8, 9.
> Nhánh: `lat/TR-EDIT` (Forgejo work/torreader-pdf), nền `1a50cffa0` = bản phát hành 2.5.0 (tag v2.5.0 + sửa logo MSIX).
> Thước đo: 🔒 `CHECKLIST_EDIT_PDF.md` (CẤM nới). Phân lát: `BAN_DO_LAT_EDIT.md`.

## §0 Luật bất biến (không lát nào được vi phạm)
1. **Không autosave; làm trên bản sao làm việc + op-log** (OWNER 10/12 15h25, đè luật cũ). Tệp gốc không đổi cho tới khi người dùng bấm **Save (Ctrl+S)**: ghi tệp tạm cạnh gốc rồi thay thế nguyên tử; lỗi không hỏng gốc. **Save As (Ctrl+Shift+S)** chỉ tạo tệp mới do người dùng chọn khi được bấm. Save không xoá hoặc giới hạn lịch sử Undo/Redo trong phiên; Undo + Save lại phải đưa SHA về đúng bản trước. Đóng tệp còn thay đổi chưa lưu ⇒ Save / Don't save / Cancel; lịch sử mất khi đóng. Web có File System Access handle thì Save ghi đè đúng tệp đó; không hỗ trợ/không có handle thì tải xuống cùng tên.
2. **Giấy phép chỉ BSD / MIT / Apache-2.0 / BSL-1.0 / Zlib.** CẤM GPL/LGPL-tĩnh/AGPL: MuPDF, PyMuPDF, Ghostscript, Poppler, iText AGPL, pdftk. Phông nhúng phải cho phép nhúng (`fsType` không cấm) — dùng phông đóng gói sẵn (Be Vietnam Pro OFL, DejaVu) khi phông gốc thiếu glyph.
3. **Chạy offline hoàn toàn.** Không gửi PDF/chữ đi đâu, không cần tài khoản để sửa (chỉ cần giấy phép đã kích hoạt).
4. **Tính năng TRẢ PHÍ.** Cổng `EditGate`: mặc định TẮT ở bản free — không hiện nút sửa, không nạp module. Bật khi có giấy phép hợp lệ (L6). Trong lúc phát triển: công tắc `ext/edit_dev=1` trong `torreader-ext.ini` (cơ chế `ExtFeatures.h`, không registry).
5. **Không phá 2.5.0.** Khi cổng tắt, app chạy y như 2.5.0 (RAM, tốc độ mở, mọi test cũ giữ nguyên). Toàn bộ mã sửa ở `src/edit/` + điểm nối UI tối thiểu.
6. **Không raster hoá** để "giả sửa" (kể cả redact). Vector vào ⇒ vector ra.
7. **Chữ ký số:** tệp có chữ ký ⇒ cảnh báo rõ trước khi vào chế độ sửa rằng thay đổi làm chữ ký mất hiệu lực; lưu theo §0.1 (OWNER 10/12 15h25).

## §1 Phạm vi Mốc 1 (M1) — người dùng làm được gì
### A. Sửa ĐỐI TƯỢNG (owner ưu tiên cao)
- **Chọn:** bấm 1 đối tượng · quét vùng (trái→phải = nằm trọn, phải→trái = chạm) · Shift thêm/bớt · lọc theo **loại** (chữ / nét vector / ảnh / khối Form XObject) · chọn tương tự theo **lớp OCG / màu nét / độ dày / kiểu nét**.
- **Thao tác:** sửa thuộc tính nét (màu, độ dày, kiểu nét liền/đứt, màu tô) · xoá · di chuyển (kéo, phím mũi tên, nhập số) · xoay · co giãn · **chép–dán** trong trang, sang trang khác, sang TỆP khác (giữ đúng tài nguyên: font, ExtGState, XObject, OCG) · đổi màu / xoá **hàng loạt** theo màu hoặc lớp.
- Áp cho: nét vector (line, polyline, cung, hatch), nhóm path, ảnh, Form XObject (block), chữ (như một đối tượng).
### B. Sửa CHỮ
- Bấm đúp 1 dòng chữ ⇒ sửa nội dung tại chỗ, đổi cỡ / màu; giữ góc xoay, điểm neo, phông gốc nếu đủ glyph, thiếu ⇒ phông thay thế tiếng Việt đầy đủ dấu. Thêm dòng chữ mới.
- Copy/tìm kiếm lại chữ đã sửa ra đúng Unicode (ToUnicode đúng).
- (Đoạn văn tự dàn lại / reflow = M2.)
### C. Trang & ảnh
- Sắp xếp kéo-thả, xoá, chèn (trang trắng / từ tệp khác), tách, gộp, xoay trang — dùng lại `PdfToolKit`/`PdfEditor` đã có, đưa vào cùng op-log + undo.
- Thêm / thay / xoay / cắt ảnh trên trang.
### D. Redact thật
- Vùng redact: chữ trong vùng bị xoá thật (0 ký tự trích được), nét vector bị **cắt hình học** (Clipper2), ảnh bị xoá điểm ảnh cục bộ — phần ngoài vùng giữ nguyên vector. Quét đệ quy Form XObject, mọi lớp OCG (kể cả đang ẩn), metadata/XMP/annotation trong vùng. Sửa 3 lỗ hổng của `PdfRedact.cpp` hiện tại (raster cả trang 200 DPI khi chạm ảnh; chỉ xoá nguyên object; bỏ sót XObject).
### E. Hoàn thiện
- Watermark, header/footer, số trang, Bates — có thẻ nhận diện để sửa/gỡ lại được.
- **Undo/Redo** không giới hạn trong phiên cho mọi thao tác A–E.
- Lưu theo §0.1: Save ghi đè nguyên tử khi được bấm, Save As tạo tệp mới; giữ Undo/Redo qua Save; đóng còn thay đổi ⇒ Save / Don't save / Cancel.

### Ngoài M1 (KHÔNG làm trong các lát dưới)
M2: reflow đoạn, OCR → chữ sửa được, chữ SHX (chữ vẽ bằng nét) nhận diện thành chữ. M3: form nâng cao, so sánh, công cụ AEC riêng. Online (trình duyệt/Cloud Run) làm SAU khi desktop đạt checklist.

## §2 Kiến trúc
- **Module `src/edit/`** (thư viện tĩnh `tr_edit`, chỉ phụ thuộc Qt Core/Gui + PDFium + QPDF + HarfBuzz + Clipper2), **không** phụ thuộc `main.cpp` — test được độc lập bằng ctest, không cần mở app.
- **Engine:** PDFium 151.0.7906.0 (đã có) cho mô hình đối tượng / render / `FPDFPage_GenerateContent` / lưu `FPDF_INCREMENTAL | FPDF_SUBSET_NEW_FONTS`; **QPDF** (đã có, Apache-2.0) TokenFilter cho trang nặng (≥ 20k object) để sửa không tuần tự hoá lại cả trang + chép–dán xuyên tệp; **HarfBuzz + hb-subset** (MIT, vcpkg) shaping/subset tiếng Việt + ToUnicode; **Clipper2** (BSL-1.0, vcpkg) cắt hình học cho redact.
- **Mô hình:** `EditDocument` (bản sao làm việc + op-log; chỉ Save mới thay thế nguyên tử tệp đích) → `EditPage` → `EditObject` (id bền trong phiên, loại, bbox, thuộc tính, OCG, đường dẫn tới object PDFium hoặc token range QPDF). Các mốc đã lưu giữ nguyên byte trong thư mục tạm của phiên để Undo + Save khôi phục đúng SHA; xoá cùng phiên khi đóng tài liệu.
- **Op-log:** mọi thay đổi = `EditOp` (có `apply` / `revert`), là nguồn duy nhất cho undo/redo và cho lưu. Không thao tác nào được sửa PDF ngoài op-log.
- **Chỉ mục không gian:** lưới/R-tree trên trang đang mở + chỉ mục thuộc tính (OCG, màu, độ dày, kiểu nét) dựng lười khi vào chế độ sửa trang.
- **UI:** chế độ "Edit" riêng (thanh công cụ + bảng thuộc tính), lớp tương tác vẽ chọn/tay nắm trên overlay hiện có; render lại chỉ vùng bẩn.

## §3 Build & test trên PC (KHÔNG rs01)
- Cây làm việc: `D:\mk_win\TR-EDIT\kho` (git worktree của `D:\TorReader_250`, nhánh `lat/TR-EDIT`). `third_party/pdfium` đã chép sẵn (bị git bỏ qua).
- Cấu hình: như `build_store_250.bat` nhưng thư mục `build-edit`, toolchain `C:\vcpkg\scripts\buildsystems\vcpkg.cmake`, `Qt6_DIR=C:\Qt\6.8.3\msvc2022_64\lib\cmake\Qt6`, `-DTORREADER_PRIVATE_DIR=PUBLIC`.
- Mỗi lượt chỉ build **target test của lớp đang làm** (`--target TestEdit<Lớp> --parallel 4`), chạy `ctest -R tr_edit_` — KHÔNG build cả app mỗi lượt (PC còn chạy Revit). Build cả app `TorReader` chỉ khi đóng lát có UI (L1 trở đi) và ở cuối lát.
- Tệp test: (a) tệp tổng hợp sinh bằng mã trong `tests/edit_fixtures/` (commit được); (b) **bản vẽ A1 nặng thật** `D:\NGHIEM_THU_TAY\TorReader_RC5\ban_ve\Kiến trúc tháp A - Ể ề ộ.pdf` (270 MB) đọc qua biến môi trường `TR_EDIT_HEAVY_PDF` — CHỈ dùng nội bộ để đo, CẤM chép vào repo, video, ảnh quảng bá hay sản phẩm.

## §4 Giao diện bật/tắt sửa (owner chốt 04/12)
1. **Một nút duy nhất "Edit PDF Pro"** (icon bút + chữ) trên thanh công cụ chính, **ngay bên phải nút tia sét (Continuous / View Fast)**. Không có nút thứ hai cùng việc (bỏ nút mũi tên `mouse-pointer-2` cũ, không đặt nút ở đầu hàng Edit). Bấm ⇒ bật chế độ sửa (nút sáng), bấm lại ⇒ tắt. Phím tắt **Ctrl+E**.
2. **Đầu hàng Edit** chỉ là nhãn chữ không bấm được: `Edit mode: ON` / `Edit mode: OFF`, cập nhật theo nút.
3. **Tooltip** (lời của mình, không nhắc tên hãng khác): "Edit PDF Pro — Edit text and images directly in your PDF: fix typos, change font, size and colour, move, resize or delete text blocks, images and drawing objects, add new text. Ctrl+E".
4. **Gợi ý lần đầu bật** (1 dòng, tắt được): "Click any text or object to edit it · drag to move · double-click text to change it · Ctrl+S saves · Ctrl+Z undoes, even after saving" + dòng miễn trừ ở §5.3.
5. **Delete / Backspace** khi đang chọn đối tượng (chữ, ảnh, nét, nhiều đối tượng) và không gõ trong ô chữ ⇒ xoá đối tượng qua op-log (1 bước Undo, Ctrl+Z khôi phục). Đang gõ chữ ⇒ xoá ký tự như thường. Chỉ có hiệu lực khi Edit mode ON.
6. **Bản thử beta** (`2.6.0-edit-beta`, portable offline): Edit luôn bật sẵn (`TR_EDIT_BETA=1`), không cần ini/cmd. Bản free chính thức giữ §0.4 (cổng tắt). Bản thử chỉ phát qua `/upload/THU_TORREADER_EDIT_1204/`, mỗi lúc **1 bản mới nhất** + `HUONG_DAN_EDIT.txt` + `.sha256`; không Store/GitHub/web, không rs01/production.

## §5 An toàn pháp lý (kiểm 04/12, CEO — đánh giá kỹ thuật, không thay luật sư)
1. **Tôn trọng quyền của PDF mã hoá:** tệp có cờ cấm sửa (permission bit 4 modify / bit 6 annotations) ⇒ nút "Edit PDF Pro" xám, tooltip "This PDF's owner does not allow editing"; chỉ bật khi nhập đúng **mật khẩu chủ**. CẤM mọi chức năng gỡ mật khẩu / gỡ hạn chế (tránh vi phạm điều cấm vô hiệu hoá biện pháp bảo vệ kỹ thuật — Luật SHTT VN, DMCA §1201). Trạng thái 04/12: CHƯA làm (chưa có `FPDF_GetDocPermissions`) — giao lát TR-EDIT.
2. **Tên thương hiệu:** không chữ "Adobe"/"Acrobat" ở bất kỳ chữ nào người dùng thấy (giao diện, tooltip, README, hướng dẫn, trang web). Ngoại lệ: tên kỹ thuật bắt buộc trong cấu trúc PDF (`/Registry (Adobe)`, `/Adobe.PPKlite`). Kiểm 04/12: giao diện + gói đạt.
3. **Miễn trừ người dùng:** gợi ý lần đầu + README/HUONG_DAN ghi: "Edit only documents you own or are allowed to change. Edited copies are not the original document."
4. **Chữ ký số:** giữ §0.7 — cảnh báo "Editing this PDF will invalidate its digital signatures…" (đã có).
5. **Phông:** chỉ nhúng khi `fsType` cho phép (đã có `permitsSubsetEmbedding`); phông dự phòng DejaVu / Be Vietnam Pro có giấy phép trong gói.
6. **Ghi công thư viện:** mọi DLL đóng gói phải có mục trong `THIRD-PARTY-LICENSES.txt` + tệp trong `licenses/`. 04/12 đã thêm HarfBuzz (Old MIT, `licenses/harfbuzz.txt`). Chuẩn PDF là ISO 32000 mở; cam kết bằng sáng chế miễn phí của Adobe cho chuẩn này cần luật sư xác nhận trước khi bán bản trả phí.
7. **Khi thu phí (04/12):** (a) mọi DLL trong gói có mục ghi công + văn bản giấy phép (test tự kiểm); FreeType có câu ghi công bắt buộc; (b) Qt LGPL-3: Qt6*.dll rời, thay được, khoá giấy phép L6 KHÔNG được kiểm/mã hoá Qt; kèm link mã nguồn Qt 6.8.3; (c) EULA không được cấm quyền người dùng theo giấy phép bên thứ ba; (d) phông OFL/DejaVu không được bán riêng, chỉ đóng kèm app — được; (e) không dùng tên "Qt", "PDFium"… làm thương hiệu sản phẩm.

## §6 L6 — Giấy phép Pro và quyền thay thư viện Qt
1. App liên kết động với Qt 6.8.3; `Qt6*.dll` và plugin Qt được đóng gói thành tệp rời. Người dùng được thay bằng bản tương thích ABI do họ sửa hoặc tự dựng. Không liên kết tĩnh, nén, mã hoá hay đặt thư viện Qt trong một kho chứa riêng không thay được.
2. Cổng giấy phép Pro chỉ xác minh dữ liệu giấy phép của ứng dụng. CẤM đưa mã băm, chữ ký hay phiên bản Qt DLL vào điều kiện kích hoạt, điều kiện mở Edit, kiểm tra chống sửa hoặc chặn khởi động. EULA không hạn chế sửa Qt và reverse engineering để gỡ lỗi những sửa đổi đó theo LGPL-3.0.
3. SHA256 và manifest trong bộ phát hành chỉ giúp đối chiếu bản tải xuống và nghiệm thu bản dựng. Đây không phải cơ chế khoá giấy phép; app không dùng chúng để từ chối Qt do người dùng thay.
4. Gói kèm `licenses/lgpl-3.0.txt`, `licenses/gpl-3.0.txt`, ghi công Qt và đường dẫn mã nguồn đúng phiên bản: https://download.qt.io/archive/qt/6.8/6.8.3/single/ . Giữ thông tin cấu hình dựng và mọi bản vá Qt nếu có; bản beta hiện dùng Qt động từ bộ Qt 6.8.3, không có bản vá Qt của ứng dụng.
5. Khi thực hiện L6 sau điểm đóng lát tương ứng, nghiệm thu bằng cách thay bộ Qt bằng một bộ tương thích ABI và xác nhận app vẫn mở và giấy phép Pro vẫn hoạt động. Mục này mô tả ràng buộc bắt buộc; chưa có bằng chứng thì không ghi là đã đạt kiểm thử L6.
