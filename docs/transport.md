# Daemon

Bản build có eBPF gồm các target sau:

| Target | Đường dẫn cài theo Meson |
|---|---|
| `trongdongd` | `bindir` |
| `trongdong-observer.bpf.o` | `libdir/trongdong/` |

Addon quản lý vòng đời daemon. Hai bên dùng socket riêng để mở phiên IPC
và nhận biết mất kết nối. Điều khiển, trạng thái và yêu cầu đi qua vùng nhớ
chia sẻ. Mỗi lần kết nối mở một vùng nhớ và hàng đợi mới.

## Chế độ độc lập (không shim)

`trongdongd` được cài với file capability:

```sh
sudo setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep /path/to/trongdongd
```

- Tiến trình chính giữ `CAP_BPF`, `CAP_PERFMON`, `CAP_NET_ADMIN` và bỏ
  `CAP_SYS_PTRACE` ngay sau khi fork.
- Bản sao đặc quyền chỉ giữ `CAP_SYS_PTRACE`, tự dò tiến trình hiển thị
  (`connect` + `SO_PEERCRED`), dùng `pidfd_getfd` để lấy socket của từng ứng
  dụng và gửi về tiến trình chính qua `SCM_RIGHTS`. Bản sao chạy seccomp
  allowlist và chết theo tiến trình chính (`PR_SET_PDEATHSIG`).
- Tiến trình chính đăng ký socket ứng dụng vào SOCKHASH, chờ object id
  `wl_keyboard` thật từ bộ quan sát wire rồi gửi `wl_keyboard.keymap` (memfd
  qua `SCM_RIGHTS`) trên socket đã chấp nhận của compositor. Keymap mở rộng
  được dựng sẵn theo chính sách hiện tại.
- Khi thiếu `CAP_SYS_PTRACE` (hoặc `CapInh`/`CapAmb` khác 0), daemon không
  fork bản sao đặc quyền: eBPF vẫn khởi động nhưng không có socket ứng dụng,
  và addon dùng chế độ dự phòng đã cấu hình.
