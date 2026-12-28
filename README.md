# Trống Đồng

[![CI](https://img.shields.io/github/actions/workflow/status/EastmountLab/Fcitx5-TrongDong/build.yml?branch=main&style=flat)](https://github.com/EastmountLab/Fcitx5-TrongDong/actions/workflows/build.yml) [![AI:W WRITE](https://img.shields.io/badge/AI-WRITE-grey?style=flat&logoSize=auto&labelColor=13171f)](https://0rwx.com) [![License](https://img.shields.io/github/license/EastmountLab/Fcitx5-TrongDong?style=flat)](https://github.com/EastmountLab/Fcitx5-TrongDong/blob/main/LICENSE)

Bộ gõ tiếng Việt cho Fcitx5. Addon viết bằng C++20 và link tĩnh BronzeCore (C89).

## ✨ Tính năng

### Gõ tiếng Việt

- **Kiểu gõ**: Simple Telex, Telex, VNI, VIQR, các kiểu kết hợp và bảng gõ tùy chỉnh.
- **Xuất Unicode**: Unicode NFC hoặc NFD.
- **Bảng mã đầu ra**: Unicode, bảng mã Việt cũ, VIQR, NCR và C escape; đặt mặc định toàn cục
  hoặc [ghi đè theo ứng dụng](docs/auxiliary.md#bảng-mã-đầu-ra).
- **Kiểm tra chính tả**: chế độ Relaxed và khôi phục phím gốc khi phát hiện từ không hợp lệ.
- **Phụ âm đầu f/j/w/z**: tùy chọn chấp nhận bốn phụ âm đầu đơn trong kiểm tra chính tả.
- **Đặt dấu tự do** và tự phân đoạn âm tiết khi gõ liền.
- **Gõ tắt**: bung tự động khi kết thúc từ hoặc bung bằng phím tắt, kèm quy tắc chấp nhận từ
  và giữ nguyên phím gốc.
- **Từ điển và gợi ý từ**: từ điển tiếng Việt dùng khi chốt và xếp hạng phân đoạn; gợi ý từ
  bật/tắt được theo ứng dụng.
- **Nhập/xuất**: danh sách từ điển (`.txt`) và gõ tắt/quy tắc (TSV). Xem [cấu hình](docs/auxiliary.md).

### Chế độ đưa chữ

- **Preedit**: chế độ mặc định của bản không có eBPF; chữ đang soạn hiển thị qua preedit của Fcitx5.
- **Surrounding**: sửa văn bản qua API Surrounding Text khi ứng dụng báo nội dung và vị trí
  con trỏ khớp.
- **eBPF**: chế độ tùy chọn trên Linux (bản build có daemon); phím được đưa trực tiếp vào ứng dụng
  qua SOCKMAP, keymap mở rộng gửi bằng `wl_keyboard.keymap`. Daemon tự hạ quyền:
  - `trongdongd` cài bằng file capability `cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep`.
  - Tiến trình chỉ giữ `CAP_BPF`, `CAP_PERFMON`, `CAP_NET_ADMIN` trong lúc khởi tạo BPF;
    `CAP_SYS_PTRACE` bị bỏ ngay sau khi tách FD worker.
  - FD worker là bản sao fork trước khi tạo tài nguyên BPF: chỉ giữ `CAP_SYS_PTRACE`, chết theo
    tiến trình chính (`PR_SET_PDEATHSIG=SIGKILL`), chạy seccomp allowlist, dùng `pidfd_getfd`
    lấy socket ứng dụng và gửi về tiến trình chính qua `SCM_RIGHTS`.
  - Trước khi báo READY, tiến trình chính xoá hết capability (ambient/inheritable = 0,
    `PR_SET_NO_NEW_PRIVS`) và áp seccomp cho mọi thread runtime (`TSYNC`); runtime chỉ còn thao
    tác trên các map BPF đã mở.
  - Thiếu `CAP_SYS_PTRACE` thì daemon vẫn chạy nhưng không lấy được socket ứng dụng; addon dùng
    chế độ dự phòng đã chọn trong cấu hình (mặc định Preedit). Xem [daemon](docs/transport.md).
- **Nhớ chế độ theo ứng dụng**: menu lưu chế độ đưa chữ riêng cho từng ứng dụng; hồ sơ ứng dụng
  còn đặt được bảng mã, kiểu gõ, gợi ý từ và chế độ dự phòng. Xem
  [hồ sơ ứng dụng](docs/auxiliary.md#cấu-hình-theo-ứng-dụng).
- **Ô riêng tư và mật khẩu**: mặc định phím đi thẳng vào ứng dụng, không qua bộ gõ; bật
  **Cho gõ trong ô riêng tư và mật khẩu** để mọi chế độ hoạt động bình thường ở các ô đó. Xem
  [chế độ nhập](docs/modes.md#ô-riêng-tư-và-mật-khẩu).

### Giao diện

- **Biểu tượng khay**: mặc định, hai kiểu đơn sắc hoặc tên icon tự đặt. Chọn
  **Giao diện → Kiểu biểu tượng → Tự đặt**; ô tên icon có hướng dẫn vị trí đặt tệp cho Fcitx5
  native và Flatpak.
- **Ngôn ngữ giao diện**: System, English hoặc Tiếng Việt cho cấu hình, menu và thông báo.

## 🚀 Bắt đầu

| Môi trường | Cách dùng |
| --- | --- |
| Fcitx5 desktop | Build và cài từ mã nguồn theo mục bên dưới, rồi thêm Trống Đồng trong Fcitx5 Configuration. |
| Android | Xem [điều kiện cài addon](android/README.md). Surrounding cần frontend Android cung cấp dữ liệu văn bản quanh con trỏ. |
| Flatpak | Xem [hướng dẫn dùng extension](docs/flatpak.md). Đây không phải gói Flathub. |

Chọn Telex và thử gõ **tieengs**. Kết quả mong đợi: **tiếng**.

## 🏗️ Build và cài đặt

### Yêu cầu

Chung:

- Compiler C/C++20
- Fcitx5 ≥ 5.1.2
- utf8proc
- Meson ≥ 1.3, Ninja, Git

Meson tải BronzeCore từ Git theo commit trong `subprojects/bronzecore.wrap` khi cấu hình lần đầu.

Riêng chế độ eBPF:

- libbpf
- libxcb (xcb, xcb-xinput, xcb-xtest)
- clang

Meson tự bật eBPF khi đủ phụ thuộc (`-Debpf=enabled` để bắt buộc).

### Build

```sh
meson setup build
meson compile -C build
```

### Kiểm thử

```sh
meson test -C build --print-errorlogs
```

Xem [kiểm thử](docs/validation.md) và [bật log](docs/logging.md).

### Cài đặt

```sh
meson install -C build
```

Có thể đổi thư mục cài bằng `-Dfcitx_addon_dir=...` và `-Dfcitx_data_dir=...`.

### Cấp quyền cho daemon

Bản build có eBPF cài `trongdongd`; thay `/path/to/trongdongd` bằng đường dẫn `meson install`
in ra khi cài (thường là `/usr/local/bin/trongdongd` hoặc `/usr/bin/trongdongd`):

```sh
sudo setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep /path/to/trongdongd
```

Daemon dùng `CAP_SYS_PTRACE` để tự tìm tiến trình hiển thị (Wayland/X11), lấy
socket của từng ứng dụng và gửi keymap mở rộng qua `wl_keyboard.keymap`; sau đó tự hạ quyền
như mô tả ở mục eBPF. Nếu thiếu `CAP_SYS_PTRACE`, daemon vẫn chạy nhưng không lấy được socket
ứng dụng; addon dùng chế độ dự phòng đã chọn trong cấu hình (mặc định Preedit). Xem
[daemon](docs/transport.md).

### Kích hoạt

Sau khi cài, khởi động lại Fcitx5 và thêm Trống Đồng trong Fcitx5 Configuration. Với chế độ eBPF,
khởi động lại ứng dụng hoặc phiên đăng nhập để daemon nhận lại các kết nối hiển thị.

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

## 🤝 Đóng góp

Mở [issue](https://github.com/EastmountLab/Fcitx5-TrongDong/issues) cho lỗi hoặc đề xuất. Với lỗi gõ, ghi nền tảng, ứng dụng, chế độ đưa chữ, kiểu gõ và chuỗi phím tái hiện. Không gửi log có nội dung gõ riêng tư.
