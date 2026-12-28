# Gói Linux

| Asset | Distro | Kiến trúc | eBPF |
| --- | --- | --- | --- |
| `*.deb` | Debian 13 | `amd64`, `arm64` | Có |
| `*.rpm` | Fedora 43 | `x86_64`, `aarch64` | Có |
| `*.tar.gz` | Debian 13 (glibc), Alpine 3.23 (musl) | `x86_64`, `aarch64` | Có |

Dùng gói native nếu distro khớp. Các gói chứa addon Fcitx5 và plugin Qt;
không coi tarball hay RPM là bản nhị phân dùng được trên mọi distro.
Tên asset dùng `x86_64` và `aarch64`; bên trong gói Debian ghi kiến trúc
theo quy ước `amd64` và `arm64`.

```sh
sudo apt install ./TrongDong-desktop-glibc-x86_64-debian13.deb
# Hoặc trên Fedora:
sudo dnf install ./TrongDong-desktop-glibc-x86_64-fedora43.rpm
```

Gói native tự cấp file capability cho `trongdongd` khi cài hoặc nâng cấp;
không tự restart phiên Fcitx5. Bản có daemon mặc định eBPF và dùng Preedit
khi eBPF không sẵn sàng. Tarball không chạy post-install. Flatpak là
extension riêng, không kèm eBPF.

Build và release dùng cùng matrix. Release từ tag dùng phiên bản của tag
cho metadata gói và chỉ publish khi nhận đủ asset.
