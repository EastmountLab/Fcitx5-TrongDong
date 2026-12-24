# Addon Trống Đồng cho Fcitx5 Android

Cài APK addon, mở lại Fcitx5 Android và kiểm tra mục **Plugins**. Sau đó
thêm **Trống Đồng** vào danh sách phương thức nhập.

Plugin dùng API 0.1. **Preedit** hoạt động với Fcitx5 Android nguyên bản.
**Surrounding** cần frontend cung cấp văn bản và vùng chọn qua InputContext;
frontend Android hiện chưa cung cấp dữ liệu này.

## Cấu hình

Trong menu của bàn phím, chọn **Xử lý âm tiết** để đổi giữa **Tắt**,
**Đặt dấu tự do** và **Tự phân đoạn âm tiết**. Các lựa chọn cũng nằm
trong mục **Kiểu gõ** của trang cài đặt.

**Kiểu gõ** có Telex, VNI, VIQR, Telex + VNI, Telex + VNI + VIQR và Tự đặt.
Mục **Bảng gõ tự đặt** cho phép cấu hình phím, thao tác và chữ thay thế.

Trang cài đặt chính có các danh sách **Cấu hình theo ứng dụng**,
**Gõ tắt và quy tắc từ** và **Danh sách từ**. Danh sách dùng
trình sửa của Fcitx5 Android. Hồ sơ có các trường Mã ứng dụng, Chế độ
và Bảng mã. Quy tắc có các trường Loại, Từ và Văn bản thay thế.

Giao diện theo ngôn ngữ của Fcitx5 Android. Để xuất chữ ở dạng tổ hợp,
chọn **Bảng mã → Unicode NFD**.

## Build

Cần JDK 17, Gradle 9.9.3, Meson ≥ 1.3, Ninja, một compiler C chạy trên máy
build, Android SDK 36, Build Tools 36.1.0 và NDK 28.0.13004108. Chuẩn bị
thư mục Prefab SDK của Fcitx5 Android tương ứng với host cài trên máy.
Bản này đã kiểm tra với SDK Fcitx 5.1.25 từ fcitx5-android commit
`c190bae9ffa250d74c7689dd685793f60d1a627d` (thư mục `prefab` có
`modules/Fcitx5Core`, `Fcitx5Config` và `Fcitx5Utils`). SDK có thể lấy từ
thư mục `prefab` trong AAR của host hoặc từ task
`:lib:fcitx5:prefabDebugPackage` trong repo Fcitx5 Android.

Từ gốc Trống Đồng:

```sh
export ANDROID_HOME=/path/to/android-sdk
gradle -p android :plugin:assembleDebug -PfcitxSdk=/path/to/prefab
```

Mặc định build `arm64-v8a`; đổi bằng `-Pabi=<abi>` nếu SDK có ABI đó.
APK ký debug nằm ở `android/plugin/build/outputs/apk/debug/plugin-debug.apk`.

Meson build `libtrongdong.so` từ mã nguồn dùng chung với desktop và link
với SDK Fcitx5. Gradle đóng gói thư viện, metadata, từ điển và icon.
Cấu hình riêng cho Android nằm ở `src/android/`.
