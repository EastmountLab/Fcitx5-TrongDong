# Trống Đồng

[![CI](https://img.shields.io/github/actions/workflow/status/EastmountLab/Fcitx5-TrongDong/build.yml?branch=main&style=flat)](https://github.com/EastmountLab/Fcitx5-TrongDong/actions/workflows/build.yml) [![AI:W WRITE](https://img.shields.io/badge/AI-WRITE-grey?style=flat&logoSize=auto&labelColor=13171f)](https://0rwx.com) [![License](https://img.shields.io/github/license/EastmountLab/Fcitx5-TrongDong?style=flat)](https://github.com/EastmountLab/Fcitx5-TrongDong/blob/main/LICENSE)

Bộ gõ tiếng Việt cho Fcitx5. Addon viết bằng C++20 và link tĩnh BronzeCore (C89).

## ✨ Tính năng

- Simple Telex, Telex, VNI, VIQR, các kiểu gõ kết hợp và bảng gõ tùy chỉnh; xuất Unicode NFC hoặc NFD.
- Bảng mã đầu ra Unicode, bảng mã Việt cũ, VIQR, NCR và C escape; đặt mặc định toàn cục
  hoặc [ghi đè theo ứng dụng](docs/auxiliary.md#bảng-mã-đầu-ra).
- Kiểm tra chính tả, khôi phục phím gốc, tùy chọn phụ âm đầu f/j/w/z.
- Đặt dấu tự do và tự phân đoạn âm tiết khi gõ liền.
- Gõ tắt, từ điển, gợi ý từ và nhập/xuất danh sách. Xem [cấu hình](docs/auxiliary.md).
- [Preedit, Surrounding và eBPF](docs/modes.md), với tùy chọn nhớ mode theo ứng dụng.
  Preedit là mặc định; eBPF là chế độ tùy chọn trên Linux và cần bản build có daemon.
- Biểu tượng khay mặc định, hai kiểu đơn sắc hoặc tên icon tự đặt. Chọn **Giao diện → Kiểu biểu tượng → Tự đặt**;
  ô tên icon có hướng dẫn vị trí đặt tệp cho Fcitx5 native và Flatpak.

## 🚀 Bắt đầu

| Môi trường | Cách thử |
| --- | --- |
| Fcitx5 desktop | Chọn gói phù hợp bên dưới hoặc build từ mã nguồn, rồi thêm Trống Đồng trong Fcitx5 Configuration. |
| Android | Chọn APK theo ABI và xem [điều kiện cài addon](android/README.md). Surrounding cần frontend Android cung cấp dữ liệu văn bản quanh con trỏ. |
| Flatpak | Xem [hướng dẫn dùng extension](docs/flatpak.md). Đây không phải gói Flathub. |

Chọn Telex và thử gõ **tieengs**. Kết quả mong đợi: **tiếng**.

## 🏗️ Build và cài đặt

Cần compiler C/C++20, Fcitx5 ≥5.1.11, utf8proc, Meson ≥1.3, Ninja và Git.
Meson tải BronzeCore từ Git theo commit trong `subprojects/bronzecore.wrap`
khi cấu hình lần đầu. Chế độ eBPF cần thêm libbpf, libxcb (xcb, xcb-xinput,
xcb-xtest) và clang; Meson tự bật khi đủ phụ thuộc (`-Debpf=enabled` để bắt buộc).

```sh
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
meson install -C build
```

Cấp phát quyền cho daemon:

```sh
sudo setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep /path/to/trongdongd
```

Chế độ eBPF chạy độc lập, không cần `LD_PRELOAD`. Nếu trước đây đã thêm
`libtrongdong-shim.so` vào `/etc/ld.so.preload` hoặc `LD_PRELOAD`, hãy xoá dòng đó.
Daemon dùng `CAP_SYS_PTRACE` để tự tìm tiến trình hiển thị (Wayland/X11), lấy
socket của từng ứng dụng và gửi keymap mở rộng qua `wl_keyboard.keymap`. Nếu thiếu `CAP_SYS_PTRACE`, daemon vẫn
chạy nhưng không lấy được socket ứng dụng; addon dùng chế độ dự phòng đã chọn
trong cấu hình (mặc định Preedit). Xem [daemon](docs/transport.md).

**Note**: tự thay /path/to bằng đường dẫn trong output khi chạy lệnh `meson install` bên trên


Sau khi cài, khởi động lại Fcitx5 và thêm Trống Đồng trong Fcitx5 Configuration. Có thể đổi thư mục cài bằng
`-Dfcitx_addon_dir=...` và `-Dfcitx_data_dir=...`. Với mode eBPF, khởi động lại ứng dụng hoặc phiên đăng nhập để daemon nhận lại các kết nối hiển thị.

Xem [kiểm thử](docs/validation.md)
và [bật log](docs/logging.md).

## 🪾 Cấu trúc dự án

| Đường dẫn | Vai trò |
| --- | --- |
| `src/fcitx/` | Tích hợp Fcitx5, nhận phím và đưa chữ vào ứng dụng |
| `src/config/` | Cấu hình Fcitx5, hồ sơ theo ứng dụng và trình sửa từ điển |
| `src/policy/` | Xử lý chế độ gõ và lên kế hoạch sửa văn bản |
| `src/ebpf/` | Client IPC và giao diện dùng chung cho chế độ eBPF |
| `src/daemon/` | Daemon eBPF trên Linux |
| `android/` | Đóng gói addon Android |
| `subprojects/bronzecore.wrap` | Commit BronzeCore được dùng |
| `tests/` | Kiểm thử chính sách và tích hợp |

BronzeCore giữ giấy phép riêng: [MIT](https://github.com/EastmountLab/BronzeCore/blob/main/LICENSE-MIT) hoặc [Apache-2.0](https://github.com/EastmountLab/BronzeCore/blob/main/LICENSE-APACHE).

## 📦 Bản phát hành

Chưa có bản phát hành ổn định. Để dùng thử, mở một lượt chạy thành công của
[Build and test](https://github.com/EastmountLab/Fcitx5-TrongDong/actions/workflows/build.yml)
trên nhánh `main`, rồi chọn tệp trong mục **Artifacts**:

| Gói CI | Kiến trúc | Cách chọn |
| --- | --- | --- |
| Linux glibc (`.tar.gz`) | x86_64, aarch64 | Build trên Debian 13, không kèm eBPF. Chọn theo libc/kiến trúc; máy đích cần các thư viện tương thích. |
| Linux musl (`.tar.gz`) | x86_64, aarch64 | Build trên Alpine 3.23, không kèm eBPF. |
| FreeBSD (`.tar.gz`) | x86_64 | Build trên FreeBSD 15.1, không kèm eBPF. |
| Android (`.apk`) | arm64-v8a, armeabi-v7a, x86_64, x86 | APK ký debug, dùng để thử. Xem [hướng dẫn Android](android/README.md). |
| Extension Flatpak (`.flatpak`) | x86_64, aarch64 | Dùng với Fcitx5 Flatpak nhánh `stable`. Xem [hướng dẫn Flatpak](docs/flatpak.md). |

Tarball desktop chứa tệp addon, không phải trình cài đặt hay gói của distro.
Nếu đường dẫn addon của distro không khớp cấu trúc trong tarball, build từ
mã nguồn theo hướng dẫn trên.

## 🤝 Đóng góp

Mở [issue](https://github.com/EastmountLab/Fcitx5-TrongDong/issues) cho lỗi hoặc đề xuất. Với lỗi gõ, ghi nền tảng, ứng dụng, chế độ đưa chữ, kiểu gõ và chuỗi phím tái hiện. Không gửi log có nội dung gõ riêng tư.
