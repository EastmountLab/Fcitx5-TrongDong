# Daemon

Bản build có eBPF gồm các target sau:

| Target | Đường dẫn cài theo Meson |
|---|---|
| `trongdongd` | `bindir` |
| `trongdong-observer.bpf.o` | `libdir/trongdong/` |
| `keymaps.conf` | `datadir/trongdong/` |

Addon quản lý vòng đời daemon. Hai bên dùng socket riêng để mở phiên IPC
và nhận biết mất kết nối. Điều khiển, trạng thái và yêu cầu đi qua vùng nhớ
chia sẻ. Mỗi lần kết nối mở một vùng nhớ và hàng đợi mới.

## Chế độ độc lập (không shim)

`trongdongd` được cài với file capability:

```sh
sudo setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep /path/to/trongdongd
```

- Tiến trình launch tách FD worker trước khi tạo tài nguyên BPF. Nó bỏ
  `CAP_SYS_PTRACE`, dùng ba cap eBPF trong lúc init rồi xóa hết cap trước khi
  mở các thread runtime và báo READY. Các FD BPF ở lại trong chính daemon.
- Trước khi báo READY, daemon áp seccomp cho toàn bộ thread runtime
  (`TSYNC`); nếu lỗi thì không bật backend. Sau init chỉ còn các lệnh BPF
  lookup/update/delete/next-key trên map đã mở. Không tạo map, load/attach BPF,
  fork/exec hay cấp lại cap. Runtime vẫn đọc procfs/XKB ở chế độ chỉ đọc,
  giao tiếp IPC/display cục bộ, và thu hồi FD worker khi thoát.
- Bản sao đặc quyền chỉ giữ `CAP_SYS_PTRACE`, tự dò tiến trình hiển thị
  (`connect` + `SO_PEERCRED`), dùng `pidfd_getfd` để lấy socket của từng ứng
  dụng và gửi về tiến trình chính qua `SCM_RIGHTS`. Bản sao chạy seccomp
  allowlist và chết theo tiến trình chính (`PR_SET_PDEATHSIG`).
- Tiến trình chính đăng ký socket ứng dụng vào SOCKHASH, chờ object id
  `wl_keyboard` thật từ bộ quan sát wire rồi gửi `wl_keyboard.keymap` (memfd
  qua `SCM_RIGHTS`) trên socket đã chấp nhận của compositor. Keymap mở rộng
  được dựng sẵn theo chính sách hiện tại.
- Khi thiếu `CAP_SYS_PTRACE`, daemon không tách FD worker: addon dùng fallback
  khi không có đích đã xác nhận. Nếu init hoặc bỏ cap thất bại, daemon kết
  thúc mà không báo READY. Tạo lại tài nguyên BPF cần một lần launch mới.
