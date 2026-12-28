# Trống Đồng: tính năng phụ trợ

## Chính tả và vị trí dấu

Cấu hình mặc định dùng **Relaxed** để kiểm tra chính tả, **Immediate**
để khôi phục phím gốc khi phát hiện từ không hợp lệ, và đặt dấu theo kiểu
**hòa, khỏe, thủy**.

## Backspace

Backspace mặc định xóa phần chữ cuối trong từ đang soạn. Tắt
`Typing/GraphemeBackspace` để hoàn tác theo phím gõ.
Trong eBPF với đầu ra NFD, cột **Erase** chọn đơn vị xóa mà ứng dụng dùng.

## Nhóm cấu hình

Fcitx configtool hiển thị các nhóm **Typing**, **Output**, **Shortcuts**,
**Dictionary and macros** và **Appearance**. Bản đầy đủ có thêm
nhóm **eBPF**, kể cả trong từng hồ sơ ứng dụng.
Trong `trongdong.conf`, các khóa nằm dưới nhóm tương ứng, như `Typing/InputMethod`,
`Output/Mode`, `Lexicon/DictionaryPath` và `Ebpf/EbpfKeymap`.
Mỗi ứng dụng nhận một sơ đồ phím theo hồ sơ của nó. Auto là mặc định. Mở lại ứng dụng sau khi đổi sơ đồ phím.

**Auto** dùng keymap của compositor lúc daemon khởi động (cần libwayland-client và libxkbcommon). Bộ xếp dùng ký tự có sẵn, slot phụ trống và mã chưa gán trước khi mượn phím hiếm. Không thay binding gốc của media. Nếu không nhận được keymap một seat/một group hoặc không đủ chỗ, dùng fallback đang cấu hình. Bản này dùng cùng bản chụp cho mọi app chọn Auto, chưa đối chiếu map từng app. Khi đổi layout hệ thống, khởi động lại daemon và mở lại app.

**Extended** nối bộ ký tự Unicode chung sau mã XKB lớn nhất. Không mượn
phím, nhưng chỉ hiệu quả trên ứng dụng nhận những mã mở rộng này.

## Ngôn ngữ giao diện

**Appearance → Interface language** chọn **System**, **English** hoặc
**Tiếng Việt**. **System** dùng ngôn ngữ của môi trường Fcitx, mặc định
tiếng Anh nếu ngôn ngữ đó chưa có bản dịch. Mục này áp dụng cho cấu hình,
menu và thông báo của Trống Đồng.

Menu đổi ngôn ngữ sau khi áp dụng. Mở lại cửa sổ cấu hình để nạp nhãn mới.

## Cấu hình theo ứng dụng

Trong **Đầu ra → Sửa hồ sơ ứng dụng…**, mỗi **Mã ứng dụng** có **Chế độ gõ**,
**Bảng mã** và nhóm **Kiểu gõ**:

- **Gợi ý từ** bật hoặc tắt gợi ý riêng cho ứng dụng.
- **Tự bung gõ tắt** chỉ đổi cách bung tự động; phím bung thủ công vẫn dùng được.
- **Khôi phục phím gốc** đặt thời điểm tự khôi phục chữ gõ sai chính tả, không đổi
  phím tắt khôi phục.

Chọn **Mặc định** để kế thừa cấu hình chung. Khi có mã ứng dụng, menu đặt ba
mục này vào nhóm **Ứng dụng**; chọn **Dùng mặc định cho ứng dụng này** để bỏ ghi đè.

Danh sách được lưu trong `${XDG_CONFIG_HOME:-~/.config}/fcitx5/conf/trongdong-apps.csv`.
Chỉ bắt buộc `app_id`. Các cột `mode`, `encoding`, `suggestions`, `macros_auto`
và `restore` được đọc theo tên, thứ tự tùy ý; cột thiếu hoặc trống kế thừa
mặc định. Bản có eBPF thêm `fallback`, `keymap` và `erase`. Cột lạ bị bỏ qua
khi đọc và không được giữ khi lưu lại.

- **Keymap**: mặc định toàn cục ở `Ebpf/EbpfKeymap` (**Extended**). Có thể chọn
  **Auto** hoặc **Extended**.
  **Sửa phím dành riêng…** mở danh sách phím dựng sẵn; chọn **Nhập tên XKB**
  nếu phím cần dùng không có trong danh sách.
- **Erase**: **Scalar** tính theo Unicode scalar, **Grapheme** tính theo cụm chữ
  hiển thị. Mặc định **Grapheme**. Chọn theo cách ứng dụng xóa chữ NFD.

## Kiểu gõ

Chuyển giữa Trống Đồng và bàn phím khác bằng phím tắt của Fcitx5.

Menu **Kiểu gõ** trong trạng thái Fcitx5 chọn Telex, VNI, VIQR, Telex + VNI, Telex + VNI + VIQR
hoặc Custom. Lựa chọn được lưu trong `Typing/InputMethod` và áp dụng toàn cục.
Từ đang soạn được chốt bằng kiểu gõ cũ. Trong cấu hình Trống Đồng, chọn
**Tự đặt** ở mục **Kiểu gõ**, rồi bấm nút bánh răng bên cạnh để sửa bảng gõ.
Mỗi dòng nhận một phím và một tác dụng, chẳng hạn `s` → **Dấu sắc**, hoặc
`d` → **Gõ chữ đ**. Chỉ dùng **Chữ gốc** và **Chữ thay thế** khi chọn
**Đổi chữ**. Cùng một phím có thể có nhiều tác dụng trên các chữ gốc khác
nhau. Lưu bảng gõ rồi áp dụng cấu hình.

## Từ điển và gõ tắt

**Sửa từ điển…** mở trình sửa Qt nếu được build với `-Ddictionary_gui=enabled`
(hoặc `auto` và có đủ Qt 6/Fcitx5-Qt). Tìm có dấu hoặc không dấu, thêm,
sửa hoặc chọn nhiều từ để xóa. **Nhập…** gộp hoặc thay danh sách từ bằng
tệp UTF-8, mỗi dòng một từ; **Xuất…** lưu toàn bộ danh sách đang chỉnh,
kể cả các thay đổi chưa áp dụng. Thay đổi chỉ có hiệu lực khi lưu.
**Dùng lại từ điển gốc** bỏ bản chỉnh. Bản build dùng editor tích hợp
của configtool chia danh sách theo trang: chọn trang rồi bấm bánh răng,
hoặc bấm **Thêm từ…** để thêm trực tiếp. Bản chỉnh được lưu trong cấu hình.
Bật **Dùng từ điển tiếng Việt** để dùng danh sách khi gõ.

**Sửa gõ tắt và quy tắc từ…** có các trường **Loại**, **Từ hoặc chữ gõ tắt**
và **Nội dung thay thế**. Gõ tắt có thể bung tự động khi kết thúc từ hoặc
chỉ bung khi bấm phím tắt. Hai loại quy tắc **Chấp nhận từ** và **Giữ
nguyên phím gốc** không dùng nội dung thay thế. Các quy tắc này vẫn dùng
định dạng TSV khi nhập/xuất.

## Nhập / xuất

Nhập đường dẫn tuyệt đối vào *ImportPath*, rồi Apply. File `.txt` là
UTF-8 một từ mỗi dòng, các từ được nhập dạng `accept`; định dạng còn
lại là TSV: `macro` hoặc `explicit` có ba cột (loại, chữ gõ tắt,
nội dung thay thế); `accept` hoặc `keep_raw` có hai cột (loại, từ). Dòng trống và dòng bắt đầu bằng
`#` bị bỏ qua. Trong giá trị TSV, dùng `` \\ ``, `\t`, `\n`, `\r`
để biểu diễn ký tự đặc biệt. Dòng lỗi bị từ chối và cấu hình chạy trước
đó được giữ. Các mục đã có trong Fcitx thắng mục trùng khi import.
Sau Apply thành công danh sách được lưu trong Fcitx, có thể bỏ file gốc.
Bật **Use Vietnamese word dictionary** (**CommonDictionary**) để dùng từ
điển khi chốt và xếp hạng phân đoạn. **DictionaryPath** nhận đường dẫn
tuyệt đối đến file UTF-8 NFC, mỗi dòng một từ. Bỏ trống để dùng file
đã cài `trongdong/vi-common.txt`
qua đường dẫn dữ liệu XDG. Addon nạp file tối đa 4 MiB khi áp dụng hoặc
nạp lại cấu hình. Nếu đọc lỗi, addon giữ từ điển đang dùng.

Để xuất TSV, nhập đường dẫn tuyệt đối chưa tồn tại vào *ExportPath*
rồi Apply.

## Phụ âm đầu f/j/w/z

Bật *Allow f/j/w/z as initial consonants* (`ForeignOnset`) để chấp nhận
bốn phụ âm đầu đơn này trong kiểm tra chính tả. Mặc định tắt.

## Xử lý âm tiết

**Typing → Syllable handling** (`Typing/SyllableHandling`) có ba lựa chọn:

- **Off** (mặc định): dùng quy tắc đặt dấu thông thường.
- **Free Marking**: nới quy tắc đặt dấu tạo nguyên âm.
- **Auto Segment**: tự phân đoạn các âm tiết gõ liền, bao gồm Free Marking.
  Ví dụ Telex `goxtieengsvieetj` → `gõtiếngviệt`.
- Có trong Preedit và Surrounding.
  Chuỗi có tối đa 128 phím; khi đầy thì chốt và thử phím mới.
- Macro và `keep_raw` khớp cả chuỗi gõ liền khi chốt. Auto Segment
  tạm tắt gợi ý từ đơn.
- Từ điển tùy chỉnh có thể làm bằng chứng khi chọn ranh giới.

## Bảng mã đầu ra

- **Default output encoding** đặt mặc định toàn cục. **Unicode** dùng UTF-8
  dạng dựng sẵn (NFC); **Unicode NFD** xuất UTF-8 dạng tổ hợp. Cả hai
  đều chọn được riêng cho từng ứng dụng.
- Menu **Encoding** lưu lựa chọn riêng cho ứng dụng đang dùng.
  **Use global encoding for this app** xóa ghi đè bảng mã của ứng dụng đó.
- TCVN3, VNI Windows, VISCII, Windows-1258, VPS, BKHCM 1/2 và Vietware
  Full/X xuất văn bản UTF-8 biểu diễn byte của bảng mã để dùng với font tương ứng.
- VIQR, NCR Decimal/Hex, C Unicode Escape và C UTF-8 Octal xuất văn bản
  ASCII. Lựa chọn mới áp dụng khi bắt đầu từ kế tiếp, trong cả Preedit và Surrounding.
- Nếu một đoạn không chuyển được, có byte điều khiển không thể chuyển qua
  Fcitx5 hoặc vượt dung lượng, đoạn đó giữ Unicode.
