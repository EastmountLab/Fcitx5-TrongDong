# Chế độ nhập

## Preedit

Chế độ mặc định của bản không có eBPF. Trống Đồng gửi chữ đang soạn qua preedit và chốt chữ qua
Fcitx5. Ứng dụng quyết định cách hiển thị preedit.

Mặc định, Esc đưa từ đang soạn về chuỗi phím gốc và giữ nó trong preedit.
Bấm Esc lần nữa để hủy từ. Nếu dùng một tổ hợp khác, chẳng hạn Ctrl+Esc,
tổ hợp đó khôi phục phím gốc còn Esc hủy từ như thường.

## Surrounding

Trống Đồng sửa văn bản qua API Surrounding Text của Fcitx5 khi ứng dụng báo
nội dung và vị trí con trỏ khớp. Sau khi gõ ở ô nhập mới, bộ gõ có thể nhận
lại từ đang gõ khi snapshot đầu tiên khớp. Với Unicode, bộ gõ so khớp cả
NFC, NFD và dạng trộn, rồi tính vùng xóa theo văn bản ứng dụng thực sự báo về.

Để sửa dấu của từ đã chốt, đặt con trỏ ở cuối từ. Escape khôi phục từ ban
đầu khi đang sửa lại. Sửa phần chữ sau con trỏ cần ứng dụng hỗ trợ chốt
chữ kèm vị trí con trỏ. Đổi focus hoặc snapshot xung đột hủy thao tác.

Nếu ứng dụng bôi đen phần gợi ý tự điền, bộ gõ có thể nhận ra hậu tố đó khi
phần văn bản còn lại khớp. Vùng chọn thông thường vẫn do ứng dụng xử lý.

## eBPF

Chế độ mặc định của bản Linux có [daemon](transport.md).

Khi chế độ này không sẵn sàng, **Default fallback when eBPF is unavailable**
chọn **Passthrough**, **Preedit** (mặc định) hoặc **Surrounding**. **Passthrough**
đưa phím gốc vào ứng dụng. Nếu chế độ dự phòng không dùng được, phím cũng
đi nguyên trạng. Cột **Fallback** trong hồ sơ ứng dụng có thể ghi đè mặc định.

## Chọn chế độ

Menu lưu chế độ theo ứng dụng. **Use global mode for this app** khôi phục
chế độ chung cho ứng dụng đó. Phím **Cycle output mode** (mặc định Ctrl + phím dấu huyền) hiện thông báo
Fcitx5 với chế độ vừa chọn.


## Ô riêng tư và mật khẩu

Mặc định Trống Đồng chuyển nguyên phím vào các ô mà frontend đánh dấu riêng tư
hoặc mật khẩu: phím tới thẳng ứng dụng và không qua bộ gõ. Bật **Cho gõ trong
ô riêng tư và mật khẩu** trong mục **Output** để gõ tiếng Việt ở các ô đó.
Hồ sơ theo ứng dụng có thể ghi đè với **On**, **Off** hoặc dùng mặc định chung.

Khi được bật, mọi chế độ (Preedit, Surrounding, eBPF) hoạt động bình thường.
Trống Đồng không ghi log phiên gõ từ các ô đó.
