# Trống Đồng 0.1.0

Bộ gõ tiếng Việt cho Fcitx5. Addon viết bằng C++20 và link tĩnh BronzeCore (C89).

## Tính năng

- Telex, VNI, VIQR và bảng gõ tùy chỉnh; xuất Unicode NFC hoặc NFD.
- Bảng mã đầu ra Unicode, bảng mã Việt cũ, VIQR, NCR và C escape; đặt mặc định toàn cục
  hoặc [ghi đè theo ứng dụng](docs/auxiliary.md#bảng-mã-đầu-ra).
- Kiểm tra chính tả, khôi phục phím gốc, tùy chọn phụ âm đầu f/j/w/z.
- Đặt dấu tự do và tự phân đoạn âm tiết khi gõ liền.
- Gõ tắt, từ điển, gợi ý từ và nhập/xuất danh sách. Xem [cấu hình](docs/auxiliary.md).
- [Preedit, Surrounding và eBPF](docs/modes.md), với tùy chọn nhớ mode theo ứng dụng.
  eBPF gửi sự kiện trực tiếp qua daemon và shim nạp trước.

## Build và cài đặt

Cần compiler C/C++20, Fcitx5 ≥5.1.11, utf8proc, Meson ≥1.3, Ninja và Git.
Meson tải BronzeCore từ Git theo commit trong `subprojects/bronzecore.wrap`
khi cấu hình lần đầu. Chế độ eBPF cần thêm libbpf, libxcb (xcb, xcb-xinput,
xcb-xtest) và clang; Meson tự bật khi đủ phụ thuộc (`-Debpf=enabled` để bắt buộc).

```sh
meson setup build -Dfcitx5=enabled
meson compile -C build
meson test -C build --print-errorlogs
meson install -C build
```

Bật Trống Đồng trong Fcitx5 Configuration. Có thể đổi thư mục cài bằng
`-Dfcitx_addon_dir=...` và `-Dfcitx_data_dir=...`.

| Thành phần | Mô tả |
|---|---|
| `src/fcitx/` | Vòng đời addon, phím, menu và thực thi edit qua Fcitx5 |
| `src/config/` | Cấu hình Fcitx5 và chuyển đổi sang tùy chọn policy |
| `src/policy/` | Lập kế hoạch edit, mã hóa, từ điển và cấu hình theo app |
| `subprojects/bronzecore.wrap` | Lõi tiếng Việt C89, link tĩnh |
| `src/ebpf/` | Client IPC và header dùng chung cho chế độ eBPF |
| `src/daemon/` | [Daemon eBPF](docs/transport.md) `trongdongd` |
| `src/shim/` | [Shim nạp trước](src/shim/README.md) `libtrongdong-shim.so` |

Xem [kiểm thử](docs/validation.md)
và [bật log](docs/logging.md).

## Gói CI

Workflow [Build and test](.github/workflows/build.yml) kiểm thử và xuất
tarball addon desktop (Arch Linux x86_64), [APK Android](android/README.md)
(arm64-v8a) và [extension Flatpak](docs/flatpak.md) (x86_64).
