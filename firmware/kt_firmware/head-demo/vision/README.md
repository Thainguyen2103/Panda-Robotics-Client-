# Moon nhận diện khuôn mặt trên ESP32-S3

`standalone-vision` dùng cùng mã hội thoại và điều khiển bánh với bản `standalone`.
ESPDet Pico 224 phát hiện khuôn mặt và FER+ ước lượng biểu cảm ngay trên ESP32-S3.
Khi thấy nhiều người, hai mắt trên màn hình dõi theo và phản chiếu biểu cảm
của mặt gần tâm ảnh nhất. Dashboard tô đậm khung đó và gắn nhãn **Moon đang
nhìn**. FER phân tích khuôn mặt đó để bo tiếp tục cập nhật số người và hướng
nhìn trong lúc nhận diện biểu cảm.
Firmware này dùng phân vùng riêng tại 8 MiB trên bo có flash 16 MiB. Bo đọc
cấu hình Wi-Fi và API key từ NVS tại `0x9000`.

Màn hình phản chiếu nhãn có độ tin cậy từ 75%. Moon ưu tiên hội thoại và chỉ
tự mở lời khi có ba kết quả liên tiếp cùng nhãn ở cùng người, với khoảng
cách ít nhất 20 giây giữa hai lần chủ động. Mỗi đợt biểu cảm được mở lời
một lần. Bình thường và Ghê tởm/Khinh thường giữ im lặng.

## Chiếu góc nhìn của Moon trên laptop

Từ thư mục gốc dự án, mở `Chay-Moon-Demo.bat` để dùng dashboard desktop trên
Windows. Laptop và Moon cần ở cùng hotspot. Nếu đổi IP của bo, nhập địa chỉ mới
ở thanh trên và bấm **Kết nối**. Bấm **F11** để chiếu toàn màn hình.

Dashboard đọc camera, khung mặt, biểu cảm, Gemini Live, FPS, CPU, RAM và trạng
thái bánh qua Wi-Fi. Bản firmware cũ vẫn hiển thị những trường có sẵn. Khi Moon
đang dùng model biểu cảm trên laptop, dashboard mở `laptop_emotion.py` nếu đã
có model, khóa ghép và tiến trình đó chưa chạy. Python cần `Pillow` để mở cửa
sổ, cùng `numpy` và `onnxruntime` nếu chạy CoordConvNeXt.

Dashboard cũng cập nhật thời tiết Đà Nẵng từ Open-Meteo qua kênh laptop đã
ghép. Moon lấy giờ Việt Nam từ đồng hồ bo đã đồng bộ. Với tin tức, kết quả
gần đây và thông tin thay đổi theo thời gian, Gemini Live gửi truy vấn cho
dashboard qua cùng kênh ghép. Khung **Nguồn tra cứu web** giữ nguồn của lượt
gần nhất. Chọn một dòng rồi bấm **Mở nguồn** để xem bài gốc.

Với câu hỏi tra web tổng quát, laptop dùng Gemini 2.5 Flash-Lite và Google
Search khi có khóa `GEMINI_API_KEY` trong môi trường hoặc `config/secrets.py`.
Dashboard hiện nguồn và mở một trang cục bộ với câu trả lời có căn cứ cùng
gợi ý của Google. Nếu Google không trả kết quả có nguồn trong thời gian
chờ, dashboard thử lấy tiêu đề và ngày đăng từ Google News RSS. Có thể chọn
Brave Search bằng biến môi trường `BRAVE_SEARCH_API_KEY`. Tỷ giá tiếp tục
lấy trực tiếp từ Vietcombank. Khi laptop tắt, Moon vẫn hội thoại qua Gemini
Live và báo khi chưa xác minh được dữ liệu mới.

1. Nối laptop và Moon vào cùng hotspot điện thoại. Laptop dùng trình duyệt để
   hiển thị hình ảnh và kết quả nhận diện từ bo đầu.
2. Mở địa chỉ `http://<IP-cua-Moon>:8766/`. Qua USB ở 115200 baud, gửi
   `live status` để lấy địa chỉ hiện tại từ dòng `[VIEW]`.
3. Bấm **Toàn màn hình** để chiếu lên máy chiếu. Hình camera có khung quanh các
   khuôn mặt. Cột bên phải hiện số người, điểm biểu cảm của người Moon đang
   nhìn và thời điểm Moon bắt chuyện.

### Bảng phân bố biểu cảm

Bản chạy trên bo sử dụng Model C nhãn mềm ở định dạng ESP-DL INT8
(w8a8). Khi bộ phân loại chạy tại chỗ có kết quả,
dashboard hiện tám giá trị softmax và thời gian suy luận FER trên bo.
Các giá trị biểu thị phân bố dự đoán của mô hình và được làm tròn đến
0,01%. Dashboard chờ kết quả mới khi mất kết nối hoặc không còn mẫu hợp lệ.

Trình duyệt đọc hình ảnh và kết quả do bo phục vụ qua Wi-Fi. Có thể mở
trang từ điện thoại cùng mạng. Để xem IP hiện tại và xác nhận chế độ chạy
tại chỗ, dùng `live emotion local` rồi `live status`. Chỉ số
`fer_remote=0` và `fer_runs` tăng xác nhận các lượt phân loại trên bo.
Khi trình diễn riêng chức năng nhận diện, khóa bánh bằng `live stop`.

Moon lấy ảnh xem ở tác vụ riêng khi trang đang mở và nén bằng ESP New JPEG,
tối đa khoảng bốn đến năm khung mỗi giây. Khung mặt dùng kết quả dò gần nhất
và được ẩn nếu kết quả cũ hơn ảnh quá 1,65 giây. Khung xanh bám theo vùng ảnh
tương ứng giữa các lần dò khi tìm được vùng khớp. Hai chỉ số FPS trên trang
đo số ảnh trình duyệt hiển thị và số khung bo đã dò trong khoảng bốn giây.
Trong lúc Moon nghe hoặc đang
trả lời, trang giữ ảnh gần nhất và tiếp tục cập nhật kết quả qua hotspot.
Gemini Live và nhận diện chạy từ bo đầu.

## Độ trễ suy luận trên bo

Tác vụ FER có mức ưu tiên bằng tác vụ dò mặt để giảm thời gian phải chờ CPU.
Khi khởi động, sau khi tự kiểm tra model, firmware đo một đầu vào cố định bằng
cả hai chế độ ESP-DL. Firmware chỉ dùng hai lõi nếu cả tám logits khớp chính
xác và thời gian đo thấp hơn. Xem dòng `[VISION] FER runtime`.

Trên bo thử nghiệm, phép đo cùng đầu vào cho 1.704 ms với một lõi và 1.889 ms
với hai lõi. Firmware chọn một lõi. Ba lượt trên ảnh camera đo 1.378, 1.898
và 1.734 ms cho riêng bộ phân loại. Các số liệu này không gồm thời gian chụp,
dò mặt hoặc hiển thị. Cả tám xác suất vẫn do board tính và gửi qua dashboard.

## Chuyển model và build

Từ thư mục gốc PBL4, dùng Python 3.11 với PyTorch CPU, ESP-PPQ 1.3.9,
OpenCV và ONNX Runtime. Dùng ảnh tập train để hiệu chuẩn và ảnh tập test để
so sánh ONNX với mô phỏng lượng tử hóa.

```powershell
$head = 'firmware/kt_firmware/head-demo'
$data = 'Ban_giao_FERPlus_ABC/03_Du_lieu/NPZ_chuan_bi'
python "$head/tools/export_espdl_emotion.py" `
  'Ban_giao_FERPlus_ABC/04_Model/C/soft-seed42.onnx' `
  "$data/train.npz" "$data/test.npz" "$head/vision/models/moon_fer.espdl" `
  --external-normalization --quant-type w8a8
# Trong shell đã kích hoạt ESP-IDF 5.5
idf.py -C "$head/vision" set-target esp32s3
idf.py -C "$head/vision" build
idf.py -C "$head/vision" -p COM3 flash
```

Qua USB ở 115200 baud, `live status` in trạng thái Gemini, số khuôn mặt, điểm
`happy`, thời gian phát hiện, thời gian FER và số khung dashboard kèm thời gian
lấy ảnh và nén JPEG. `live vision off` và `live vision on`
cho phép so sánh hội thoại trong cùng bản firmware. Khi chỉ thử camera và thoại,
giữ bánh khóa với `live stop`.

Dùng `live detect off` để tạm dừng dò mặt và FER, đồng thời thử luồng ảnh với
nhịp cao hơn. `live detect on` bật lại nhận diện. Bo mặc định bật nhận diện
sau khi khởi động lại.

`live camera only` tạm dừng cả nhận diện và Gemini Live để đo FPS ảnh trên
dashboard. Trong chế độ này, `live camera probe` đo bốn giây lấy ảnh RGB565
đã xoay và in số khung qua USB. `live camera normal` trở lại chế độ đầy đủ.
Trong chế độ chỉ xem camera, `live camera test 240` và `live camera test 320`
khởi động lại bo để đo lần lượt ở 240×240 và 320×240. Lần khởi động thử vẫn
tạm dừng nhận diện và hội thoại.
`live camera normal 240` bật các model và Gemini Live trong phiên thử 240×240
để đo khung đưa vào bộ dò. Khởi động bình thường vẫn dùng 320×240.

Để thử đúng CoordConvNeXt của nhóm, bật Moon và cho laptop vào cùng hotspot.
Môi trường Python trên laptop cần `numpy`, `onnxruntime` và `pyserial` để ghép
lần đầu. Từ thư mục gốc repo, chạy:

```powershell
python firmware/kt_firmware/head-demo/tools/laptop_emotion.py 172.31.206.139 --pair COM3
```

Thay IP bằng địa chỉ Moon hiện tại. Sau lượt ghép USB, chạy lại câu lệnh
bỏ `--pair COM3`. Moon gửi vùng mặt xám 96×96 qua hotspot và laptop gửi lại
nhãn. Lệnh `live emotion local` qua USB bật lại model FER+ nhúng.
