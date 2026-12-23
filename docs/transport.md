# Daemon và shim

Bản build có eBPF gồm các target sau:

| Target | Đường dẫn cài theo Meson |
|---|---|
| `trongdongd` | `bindir` |
| `libtrongdong-shim.so` | `libdir` |
| `trongdong-observer.bpf.o` | `libdir/trongdong/` |

Addon quản lý vòng đời daemon. Hai bên dùng socket riêng để mở phiên IPC
và nhận biết mất kết nối. Điều khiển, trạng thái và yêu cầu đi qua vùng nhớ
chia sẻ. Mỗi lần kết nối mở một vùng nhớ và hàng đợi mới.

Xem thêm [shim](../src/shim/README.md).
