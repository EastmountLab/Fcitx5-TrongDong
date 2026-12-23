# Trống Đồng trên Flatpak

`org.fcitx.Fcitx5.Addon.TrongDong` là extension cho Fcitx5 Flatpak với
Preedit, Surrounding và trình sửa từ điển Qt. Chọn bản Trống Đồng theo
bản Fcitx5 đang chạy, kể cả khi ứng dụng cần gõ được cài qua Flatpak.

## Build và cài thử

Cần Flatpak Builder và remote Flathub. Dùng Fcitx5 Flatpak và KDE SDK
ở cùng phạm vi cài đặt với extension (ví dụ cài theo người dùng):

```sh
flatpak install --user flathub org.fcitx.Fcitx5//stable org.kde.Sdk//6.11
flatpak-builder --user --install --force-clean build-flatpak \
  org.fcitx.Fcitx5.Addon.TrongDong.yaml
```

Chạy lại Fcitx5 Flatpak, mở cấu hình từ menu Fcitx5 và thêm Trống Đồng
trong nhóm **Vietnamese**. Mỗi phiên desktop dùng một bản Fcitx5.

Khi đổi commit trong `subprojects/bronzecore.wrap`, cập nhật manifest
Flatpak theo cùng commit.
