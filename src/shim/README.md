# Shim

`libtrongdong-shim.so` là thư viện nạp trước phía ứng dụng của chế độ eBPF.
Nó đăng ký kết nối hiển thị với daemon và lấy keymap từ daemon hoặc cache.
Nếu không lấy được bản khớp, ứng dụng giữ keymap gốc.

Xem [đường dẫn cài đặt](../../docs/transport.md).
