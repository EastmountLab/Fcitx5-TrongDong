# Gói desktop

| Distro | Recipe | Gói | eBPF |
| --- | --- | --- | --- |
| Debian 13 | [debian/](debian/) | `.deb`, amd64 và arm64 | Có |
| Fedora 43 | [fedora/fcitx5-trongdong.spec](fedora/fcitx5-trongdong.spec) | `.rpm`, x86_64 và aarch64 | Có |
| Alpine 3.23 | [alpine/APKBUILD](alpine/APKBUILD) | `.apk`, x86_64 và aarch64 | Có |
| Arch Linux | [archlinux/PKGBUILD](archlinux/PKGBUILD) | `.pkg.tar.zst`; CI x86_64 | Có |
| FreeBSD 15.1 | [Makefile và manifest](../freebsd/) | `.pkg`, amd64 | Không |

Build bằng công cụ của từng hệ: copy recipe Debian thành `debian/` ở gốc
cây nguồn rồi chạy `dpkg-buildpackage -b -us -uc`; Fedora chạy
`rpmbuild -bb` với source tarball `fcitx5-trongdong.tar.gz` có thư mục gốc
`fcitx5-trongdong/`. Alpine đặt source tarball `trongdong-src.tar.gz`
(có thư mục gốc `trongdong-src/`) cạnh `APKBUILD`, sau đó chạy
`abuild checksum && abuild -r` với user build đã tạo khóa abuild.
Arch chạy `makepkg` trong `packaging/linux/archlinux`. FreeBSD chạy
`make -f packaging/freebsd/Makefile package` từ gốc repo.

CI build và test trực tiếp bằng các recipe trên. Release dùng phiên bản
của tag; dispatch lại tag cũ vẫn dùng recipe từ commit chạy workflow.
Debian, Alpine và FreeBSD vẫn có tarball bên cạnh package native.
Không dùng tarball làm bản nhị phân chung cho mọi distro.

Gói Linux giữ eBPF và cấp file capability cho riêng `trongdongd` khi
cài/nâng cấp; không restart Fcitx5. Tarball không chạy hook cài đặt.
Flatpak vẫn là extension riêng, không kèm eBPF.

Trống Đồng phát hành theo GPL-3.0-or-later và dùng BronzeCore theo
Apache-2.0. Meson cài văn bản giấy phép cho mọi bản phát hành qua
`share/trongdong/licenses/`; không cần copy riêng trong recipe từng distro.

Gói Linux kèm layout Wayland **Trống Đồng (trongdong_us)** dạng extension
XKB trong thư mục `xkeyboard-config.d/trongdong`. Cài gói không đổi layout
đang dùng. Máy có libxkbcommon 1.13+ và xkeyboard-config 2.45+ có thể chọn
layout này qua trình cấu hình đọc XKB registry. Với bản XKB cũ hơn, có thể
đăng ký một layout riêng cho user:
`td-keymap install us --name trongdong_us_local`.

Dữ liệu US đi kèm gói sinh từ xkeyboard-config 2.49; giấy phép nguồn nằm cùng extension.
Để tạo lại dữ liệu trên máy build có XKB:
`sh packaging/linux/regenerate-us-keymap.sh build/src/auto-keymap/td-keymap`.

Mode uinput là lựa chọn riêng trên Wayland. Nó cần quyền ghi vào
`/dev/uinput` và layout thực tế có đủ route Unicode; khi thiếu một trong
hai, dùng `Output/DefaultFallback` hoặc override theo app. Package không
mở quyền thiết bị đại trà và không tự cấp capability cho `td-uinputd`.
Daemon chỉ dùng nhánh mở thiết bị bằng capability nếu quyền thường bị
từ chối và quản trị viên đã cấp capability. Sau khi mở, nó hạ quyền
trước khi xử lý request; không có binary launcher riêng.
Mục **Assign a Fcitx layout to Trống Đồng…** chỉ gán layout cho entry
Trống Đồng trong group hiện tại; không thay layout mặc định của group.
Nếu chọn uinput khi keymap Wayland chưa tương thích, Trống Đồng kiểm tra
layout riêng trong Fcitx và tự gán `trongdong_us` nếu cần. uinput ưu tiên
route từ compositor; nếu không có, thử route từ layout riêng của Fcitx.
