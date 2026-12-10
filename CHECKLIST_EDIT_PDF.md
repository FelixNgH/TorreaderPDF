# 🔒 CHECKLIST NGHIỆM THU — EDIT PDF PRO (M1) — 2026-12-02

> ⛔ **CẤM sửa, nới lỏng hay xoá tiêu chí.** Không đạt ⇒ sửa SẢN PHẨM. Mỗi mục phải có **test tự động** (ctest `tr_edit_*`) hoặc phép đo ghi số; CEO tự chạy lại phép đo then chốt trước khi đóng.
> Tệp nặng H = `TR_EDIT_HEAVY_PDF` (bản vẽ A1 thật 270 MB, nội bộ). Tệp tổng hợp S100k = A1 có 100.000 path (sinh trong `tests/edit_fixtures/`).

| # | Tiêu chí | Ngưỡng đo được |
|---|---|---|
| E1 | Chỉ ghi khi Save (OWNER 10/12 15h25) | SHA-256 nguồn không đổi cho tới khi bấm Save; Save thay thế nguyên tử, lỗi giữ đúng nguồn; Undo + Save khôi phục đúng SHA bản trước; Save As giữ nguồn |
| E2 | Cổng trả phí | Cổng tắt: không nút Edit, không nạp `tr_edit`; RAM lúc mở H và thời gian mở chênh ≤ 2 % so với 2.5.0; toàn bộ test cũ của 2.5.0 xanh |
| E3 | Hit-test chọn 1 đối tượng | < 15 ms trên S100k và trên trang nặng nhất của H |
| E4 | Quét vùng chọn | ≤ 50 ms cho vùng chứa 10.000 đối tượng trên S100k |
| E5 | Kéo di chuyển vùng chọn 1.000 nét | ≥ 30 fps khi kéo (đo khung hình), trên S100k |
| E6 | Sửa thuộc tính hàng loạt | Đổi màu+độ dày+kiểu nét 2.000 nét ≤ 50 ms; mở lại tệp đã lưu đếm đúng 2.000/2.000 |
| E7 | OCG giữ nguyên | Sau xoá/di chuyển/đổi màu/chép–dán: mọi đối tượng còn đúng lớp OCG cũ; bật/tắt lớp vẫn đúng |
| E8 | Chép–dán xuyên trang/tệp | Đối tượng dán render giống nguồn (so pixel ≤ 0,5 % khác) và tài nguyên (font/ExtGState/XObject) đầy đủ, không tham chiếu treo; tệp đích mở được bằng PDFium + QPDF `--check` không lỗi |
| E9 | Sửa chữ tiếng Việt | Chuỗi kiểm `MẶT BẰNG KIẾN TRÚC TẦNG 1 — Ệ Ữ Ắ Ộ đ Đ ỹ ỷ` đọc lại `FPDFText_GetUnicode` khớp 100 %; không glyph `.notdef`; dấu không lệch (so ảnh tham chiếu) |
| E10 | Lưu trên tệp nặng | Sửa 1 dòng chữ trên H rồi lưu bản mới/incremental < 2 s (không tính thời gian mở); kết quả mở lại được, đúng nội dung |
| E11 | Undo/Redo | Chuỗi ngẫu nhiên 200 thao tác, lịch sử giữ qua Save; undo hết + Save ⇒ đúng SHA gốc và nội dung trang (so render pixel 0 khác + cùng tập chữ); redo hết ⇒ tương đương bản sửa |
| E12 | Redact thật | Trong vùng: `FPDFText_CountChars` = 0 kể cả trong Form XObject và lớp OCG ẩn; ngoài vùng vẫn vector (zoom 800 % không có ảnh raster mới, số path ngoài vùng giữ nguyên); không raster cả trang |
| E13 | Trang & ảnh | Sắp xếp/xoá/chèn/tách/gộp/xoay đi qua op-log, undo được; thêm/thay ảnh giữ tỉ lệ, lưu mở lại đúng |
| E14 | Watermark/số trang | Thêm rồi gỡ được bằng thẻ nhận diện; gỡ xong render = trước khi thêm |
| E15 | Không treo | Không thao tác nào khoá UI > 200 ms trên H (thao tác dài chạy nền có tiến độ + huỷ) |
| E16 | Giấy phép mã | Kịch bản kiểm giấy phép thư viện trong CMake/vcpkg: 0 GPL/AGPL; phông nhúng có `fsType` cho phép |
| E17 | Offline | Chạy toàn bộ test với mạng bị chặn: xanh; không có lời gọi mạng mới trong `src/edit/` |
| E18 | Thao tác thật | Trước khi báo đạt lát có UI: video quay thao tác chuột thật trên H (chọn–kéo–đổi màu–chép sang trang khác–undo–lưu–mở lại) do CEO soi bằng mắt |
