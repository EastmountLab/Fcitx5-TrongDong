# Kiểm thử

```sh
meson test -C build --print-errorlogs
```

| Nhóm | Phạm vi |
|---|---|
| BronzeCore | Nhập liệu, kiểm tra chính tả, từ điển và encoder |
| `native-addon-policy`, `native-surrounding-cold-start` | Hồ sơ ứng dụng, macro, phân đoạn, NFC/NFD và Surrounding |
| `fcitx5-addon-smoke`, `fcitx5-addon-logging`, `fcitx5-addon-discovery` | Nạp addon, luồng nhập Fcitx5, cấu hình và log |
| `native-auto-keymap` | Tạo keymap Auto cho US, Neo và Arabic Extended |
| Native config và IPC (bản có eBPF) | Cấu hình, phiên IPC, timeout và kiểm tra dữ liệu đầu vào |
| `native-fd-acquire-guard` (bản có eBPF) | Bộ lấy fd đặc quyền từ chối chạy khi thiếu `CAP_SYS_PTRACE` |

Xem thêm [cách bật log](logging.md).
