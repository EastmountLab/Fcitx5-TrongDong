# Bật log Trống Đồng

Bật mức Debug cho nhóm `trongdong` trong Fcitx5 đang chạy:

```sh
busctl --user call org.fcitx.Fcitx5 /controller org.fcitx.Fcitx.Controller1 SetLogRule s 'trongdong=5'
```

Sau khi tái hiện lỗi, khôi phục mức log mặc định:

```sh
busctl --user call org.fcitx.Fcitx5 /controller org.fcitx.Fcitx.Controller1 SetLogRule s ''
```

`SetLogRule` thay toàn bộ quy tắc log của Fcitx5. Nếu đang dùng quy tắc
riêng, giữ chúng khi thêm `trongdong=5` và khôi phục lại sau khi kiểm tra.

Khi báo lỗi, gửi các dòng `[trongdong]` kèm tên ứng dụng, kiểu gõ và chế độ
đầu ra. Addon không ghi phím đã bấm, chữ đang soạn, chữ đã chốt hay văn bản
quanh con trỏ.
