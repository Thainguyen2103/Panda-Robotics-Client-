# head-demo — đầu robot nói chuyện: camera + màn hình + loa

## Chế độ Gemini Live chạy trực tiếp trên ESP32-S3

Nạp bằng USB-C với `pio run -e standalone -t upload --upload-port COM3`. Chạy
`.venv\Scripts\python.exe tools\provision_standalone.py COM3` một lần để gửi API key
từ cấu hình máy vào NVS trên bo. Key được giữ qua lần tắt nguồn và không đi vào
firmware build. Sau đó bo tự nối Wi-Fi từ `src/wifi_secrets.h` và mở phiên với
Gemini 3.8 Live. Wi-Fi cần có Internet. Laptop chỉ còn cần khi nạp, cấu hình hoặc
xem log USB ở 115200 baud.

Để đổi mạng của bo đầu mà không build lại, chạy
`.venv\Scripts\python.exe tools\provision_standalone.py COM3 --wifi "Tên Wi-Fi 2,4 GHz"`
và nhập mật khẩu trong cửa sổ dòng lệnh. Bo thân cần cùng mạng để nhận lệnh bánh.

Khi hiện **LIVE DANG NGHE**, nói trực tiếp vào mic của Moon. Bo tự chỉnh gain và
giữ phiên qua nhiều lượt. Bo tạm ngừng gửi mic trong lúc loa phát và 450 ms sau
đó để tránh tự nghe tiếng loa. Bo đo tốc độ nhận âm thanh rồi chọn thời điểm
phát để giảm thời gian chờ. Khi luồng tải chậm, bo đợi đệm thêm để tránh ngắt
tiếng. Camera tắt trong chế độ này.

Bản thử nghiệm [standalone-vision](vision/README.md) bổ sung phát hiện khuôn mặt
và nhận diện biểu cảm FER+ ngay trên bo đầu.

Bánh mặc định khóa. Khi bo thân đã có nguồn riêng, cùng Wi-Fi và robot ở sàn
trống, giữ **BOOT** trên bo đầu khoảng 1,2 giây sau khi máy đã khởi động để mở
khóa. Giữ BOOT lần nữa để dừng và khóa bánh. Nói “dừng lại” hoặc “đứng yên”
để hủy động tác đang chạy.

- “Tiến”, “lùi”, “xoay trái” và “xoay phải” chạy từng nhịp ngắn.
- “Lượn trái” và “lượn phải” chạy theo đường cong. “Tiến rồi rẽ trái” và
  “tiến rồi rẽ phải” dừng một nhịp giữa hai động tác.
- “Quay đầu” xoay theo vài nhịp ngắn. “Nhìn quanh” xoay qua hai hướng tại chỗ.
- “Đi dạo” kéo dài tối đa 6 giây. “Tự khám phá xung quanh” chạy tối đa 20 giây.
  Moon đi chậm từng đoạn khi cảm biến siêu âm phía trước báo đủ khoảng trống.
  Moon dừng để lấy số đo mới và thử xoay tìm hướng khác khi đường bị chắn hoặc
  thiếu số đo. Sau vài lần không tìm được hướng có số đo đủ xa, Moon dừng.

Mất liên lạc với bo thân sẽ hủy động tác đang chạy. Mất phiên Live sẽ khóa
bánh. Bo thân tự dừng khi lệnh điều khiển hết hạn.

## Chế độ xử lý qua laptop

Moon dùng camera, mic INMP441, màn hình TFT và loa trên bo đầu. Laptop nhận tín hiệu qua USB hoặc Wi-Fi, chạy Vision và gọi Gemini bằng một API key cho cả ba bước.

- Mic robot gửi PCM 16-bit mono 16 kHz lên laptop. Khi chốt lượt nói, laptop gửi âm thanh sang **Gemini Transcribe Live** để lấy văn bản.
- **Gemini Flash-Lite** trả lời câu hỏi, trò chuyện, kể chuyện hoặc chơi đố vui.
- **Gemini TTS** tạo giọng của Moon từ câu trả lời. Laptop đổi PCM về 16 kHz và gửi xuống loa robot.

**Demo hội thoại và di chuyển qua Gemini 3.8 Live.** Đóng phiên đang chạy và dùng `chay-demo.bat COM3`. Đổi COM3 theo máy. Mic và loa trên bo đầu đi qua USB, bo thân vẫn kết nối qua Wi‑Fi nếu chỉ dùng một dây. Mic tự bật khi demo mở và một phiên Gemini Live giữ ngữ cảnh qua nhiều lượt. Trong lúc loa phát, laptop gửi im lặng lên Gemini để Moon không tự bắt tiếng mình. Mic tự nghe lại sau khi Moon nói xong và khoảng đệm 450 ms đã qua. Dùng **Tắt mic** trên dashboard để ngừng gửi âm thanh.

Bánh xe được khóa khi khởi động. Đặt robot xuống sàn trống, bấm **Cho phép di chuyển** rồi thử “Tiến lên một chút”, “Xoay sang trái” hoặc “Dừng lại”. Gemini gọi tool di chuyển trong cùng phiên hội thoại. Laptop chỉ gửi từng nhịp ngắn và kiểm tra phản hồi từ bo thân. **Dừng và khóa** trên dashboard dừng bánh ngay cả khi API mất kết nối. Dashboard ước tính độ trễ bằng thời điểm tín hiệu mic giảm xuống dưới ngưỡng và thời điểm gói âm thanh đầu tiên được gửi xuống bo.

Để chạy không dây, cấp nguồn riêng cho hai bo, đặt Moon xuống sàn và chạy `chay-demo.bat --wifi`. Với “Đi dạo một chút” hoặc “Đi hướng nào cũng được”, Gemini chọn chế độ đi dạo tối đa 8 giây. Moon tự chọn lúc rẽ trái hoặc phải và dùng cảm biến phía trước để tránh vật cản. “Đứng yên” dừng cả chế độ đi dạo lẫn lệnh có hướng. Một lệnh rẽ, tiến hoặc lùi mới sẽ thay thế chuyến đi dạo.

Thêm `--no-body` để thử riêng mic và loa. Camera mặc định tắt trong demo này, bật lại bằng `--with-camera`. Chế độ cũ có thể chạy bằng `--legacy-live`.

## 1. Luồng chạy

```
Mic robot → Gemini Transcribe Live → văn bản → Gemini Flash-Lite
Câu trả lời → Gemini TTS (giọng Kore) → PCM 16 kHz → loa robot
```

Cùng lúc, camera vẫn gửi ảnh lên laptop, AI cảm xúc vẫn chạy. Khi robot đang nghe/nghĩ/nói thì
mặt robot theo trạng thái trò chuyện; xong thì quay lại "nhại" cảm xúc của bạn.

| Mặt robot | Khi nào | Chữ dưới mặt |
|---|---|---|
| `hearing` | đang ghi âm câu bạn nói | DANG NGHE... |
| `thinking` | AI đang nghĩ câu trả lời | DANG NGHI... |
| `speaking` | loa đang phát | MOON DANG NOI, hoặc từ vựng (vd `CAT / NE-KO`) nếu bạn hỏi từ vựng |
| mặt cảm xúc | lúc không trò chuyện | VUI, BUON, GIAN… như cam-emotion |

## 2. Vì sao làm như vậy

| Quyết định | Lý do |
|---|---|
| Âm thanh đi qua **dây USB** chung với ảnh | Dây 4Mbaud ≈ 400KB/giây. Ảnh dùng ~200KB/giây, giọng nói chỉ cần 32KB/giây, còn dư. Không cần WiFi. |
| Gửi âm thanh **đúng nhịp phát** (đi trước ~0,35 giây) | Bể chứa trên board chỉ 32KB (≈1 giây). Gửi một lần hết cả câu thì bể tràn, mất tiếng. |
| Board có **task âm thanh riêng** | `i2s_write()` đứng chờ loa phát. Nếu chạy trong `loop()` thì mặt robot đứng hình lúc robot nói. |
| Phát **stereo** (2 kênh cùng 1 mẫu) | Giống bài `hw-tests/speaker-only` đã test tốt. Chế độ mono `ONLY_LEFT` trên ESP32-S3 có lúc xếp sai khung, gây méo. |
| Nghe bằng **Gemini Transcribe** | Giống hệt dashboard của nhóm (model `gemini-3.5-transcribe-live`, 3 thứ tiếng, từ vựng riêng Moon/Kanji…), nên kết quả nhận dạng giống khi Thái demo trên web. |
| Hội thoại dùng **Gemini Flash-Lite** | Moon có thể trò chuyện, kể chuyện và đố vui. Các luồng từ vựng vẫn dùng khi được hỏi. |
| Mắt robot: **mặt + cảm xúc chạy local**, chỉ khi bé hỏi về đồ vật mới **gửi 1 ảnh lên API** | Camera chạy 13 hình/giây, còn bản API miễn phí chỉ cho khoảng 15 lần/phút, 500 lần/ngày. Gọi API liên tục thì vài phút là hết lượt. Model local nhanh, miễn phí, và ảnh không ra khỏi laptop. API (`tools/vision_api.py`) lo phần model local không làm được: nhận ra đồ vật bé đưa lên, gọi tên bằng 3 thứ tiếng. |
| **Nghe tự động**: cứ nói là robot nghe, không cần bấm phím hay gọi "Moon ơi" | Robot rảnh thì mic luôn mở. Tiếng to hơn ồn nền của phòng kéo dài ít nhất 0,3 giây thì tính là bắt đầu nói, và robot giữ lại 0,6 giây trước đó để không mất chữ đầu câu. Ngừng 1,5 giây thì chốt câu. Câu ngắn dưới 0,5 giây (ho, gõ bàn) bị bỏ, không tốn lượt Gemini. Lúc robot đang nghĩ/nói và 0,8 giây sau đó thì không nghe, để robot không tự nghe tiếng loa của mình. Phòng ồn quá thì bấm **M** để tắt và quay về bấm Space. |

## 3. Chuẩn bị (1 lần)

1. **Phần cứng:** board ESP32-S3 + camera + màn TFT (nối như `cam-emotion`) + MAX98357 + loa
   (BCLK 47, LRC 48, DIN 21, VIN 5V, GND) + **mic INMP441** (SCK 41, WS 40, SD 42, VDD 3V3,
   GND, L/R→GND để chọn kênh trái). Sơ đồ đầy đủ + lý do chọn 3 chân 40/41/42:
   `body-test/so-do-noi-day.html` mục 02b.
2. **Gemini API key.** Dùng biến môi trường `GEMINI_API_KEY`, file local `head-demo/gemini-key.txt` (một dòng) hoặc key của nhóm trong `config/secrets.py`. Không đưa key lên Git.
3. **Internet.** Cả nhận diện giọng nói, tạo câu trả lời và tạo giọng đều gọi Gemini.
4. **Kiểm thử riêng đầu robot.** Chạy `chay-demo.bat COM3 --no-body --no-remote --brain off --ptt` (đổi `COM3` theo máy). Bấm **T** để thử loa hoặc **Space** rồi nói để thử cả lượt. Dùng `--debug-mic` nếu cần lưu WAV để kiểm tra mic.

## 4. Chạy

1. Cắm bo đầu qua USB data và đóng Serial Monitor. Chỉ nạp firmware nếu bo chưa chạy `head-demo`.
2. Bấm đúp **`chay-demo.bat`**. Lần đầu tự cài thư viện (vài phút).
3. Cửa sổ hiện ra: video + cảm xúc như cam-emotion, dải chữ "GIONG NOI" ở dưới.

| Phím (bấm khi cửa sổ đang được chọn) | Việc |
|---|---|
| *(không bấm gì)* | **Cứ nói**: robot tự nghe (mặt hiện "DANG NGHE..."), ngừng khoảng 1,5 giây là robot trả lời |
| **M** | Tắt/bật nghe tự động (phòng ồn quá, robot hay nghe nhầm thì tắt). Chạy `chay-demo.bat --ptt` thì tắt ngay từ đầu |
| **Space** | Bắt đầu nói (dùng khi đã tắt nghe tự động, hoặc muốn ép robot nghe ngay) |
| **T** | Thử loa: robot nói "Xin chào, mình là Moon…" (không cần mic) |
| **+ / -** | To / nhỏ giọng robot. Mặc định **x1.00**: mỗi câu được chỉnh về mức to hết cỡ mà chưa méo. Lên tới x2.00 thì to hơn chút nữa nhưng méo nhẹ. Đổi mặc định bằng `chay-demo.bat --volume 0.8` |
| **Q** hoặc Esc | Thoát |

Thử loa bằng một câu tiếng Việt: `.venv\Scripts\python.exe tools\head_demo.py --say "Xin chào"`.

## 4a. Chạy KHÔNG DÂY (qua WiFi)

Cả đầu và thân đều nối laptop qua WiFi → robot chạy tự do, chỉ cần nguồn (sạc dự phòng).
Ảnh camera, mic, loa, mặt robot đi qua WiFi bằng **đúng giao thức** như dây USB.
Trong lượt thoại qua Wi-Fi, laptop tạm ngừng nhận ảnh để ưu tiên mic và loa. Ảnh hoạt động lại sau lượt thoại.

1. **1 lần đầu, cần dây data**: tạo `src/wifi_secrets.h` (chép từ `src/wifi_secrets.example.h`,
   điền tên + mật khẩu Mobile hotspot của laptop, phải là 2,4GHz) rồi **Upload** bằng dây như mục 4.
2. Từ đó về sau: bật Mobile hotspot → cắm sạc dự phòng cho board đầu (và board thân) → chạy
   `chay-demo.bat` **không cắm dây**. Chương trình không thấy dây → tự chuyển WiFi, tự tìm board
   (dòng `[WIFI] tim thay board dau: 192.168.137.xx`). Board bật trước hay hotspot bật trước đều
   được: board tự thử nối lại WiFi mỗi 8 giây.
   - Muốn ép dùng WiFi dù đang cắm dây: `.venv\Scripts\python.exe tools\head_demo.py --wifi`
     (thêm IP sau `--wifi` nếu không tự tìm được).
3. **Nạp code qua WiFi (OTA)**, không cần dây nữa: `pio run -e ota -t upload` trong thư mục
   `head-demo` (đóng `chay-demo.bat` trước). Lần đầu Windows hỏi tường lửa cho python → Allow.
   Lỗi không tìm thấy `panda-head.local` → sửa `upload_port` trong `platformio.ini` thành IP board.
   Đang nạp thì màn robot hiện "DANG NAP CODE".

Phím lái thân (mục 4c) và giọng nói "run/back/left/right/stop" dùng như cũ — thân đã chạy WiFi
sẵn (body-test).

## 4c. Lái thân như xe điều khiển (bàn phím + tay cầm điện thoại)

**Cần nạp lại `body-test`** (bản có số lùi + phanh). Firmware cũ không hiểu tốc độ âm: lùi sẽ
đứng yên, xoay chỉ quay 1 bánh.

| Phím (cửa sổ camera hoặc cửa sổ đen) | Việc |
|---|---|
| **Giữ W** | Tiến. **Thả là phanh** (kiểu xe điều khiển, chỉ chạy khi đang giữ phím) |
| **Giữ W + A / W + D** | **Vừa tiến vừa rẽ** (cua vòng, bánh phía trong chậm còn 40%): đang chạy thẳng mà giữ thêm A thì xe cua luôn, **không dừng lại** |
| **Giữ S** (+ A / D) | Lùi (+ rẽ). Cảm biến chỉ nhìn phía trước, lùi thì tự nhìn đường |
| **Giữ A / D** (một mình) | Xoay trái / phải tại chỗ (2 bánh quay ngược chiều, lực ít nhất 140 để không khựng) |
| **L** | Phanh: bánh đứng ngay (firmware nối tắt motor), không lăn thêm |
| **E / R** | Tăng / giảm tốc độ (±25, từ 110 tới 255). **Mặc định 170** |

**Chạy nhanh và dứt khoát hơn (25/11):**
- Tốc độ mặc định 150 lên **170**. Xe tăng tốc 100 → 170 trong khoảng 0,12 giây (trước là
  90 → 150 trong 0,5 giây nên xe "ì ạch"). Đã thử mặc định 220 nhưng bị sụt áp (xem "Nguồn" bên
  dưới). Tách nguồn motor riêng xong thì bấm **E** để chạy nhanh hơn.
- **Đổi chiều đột ngột** (đang tiến mà bấm lùi): firmware phanh 80 ms rồi mới quay chiều mới,
  để motor không hút dòng gấp đôi.
- **Ngưỡng dừng trước vật cản tăng theo tốc độ:** 12 cm khi chạy ≤ 150, khoảng 14 cm ở 170,
  khoảng 22 cm ở 255. Chạy nhanh vẫn phanh kịp, chạy chậm vẫn đi sát vật được.
- Laptop gửi lệnh 25 lần/giây (trước 20), nên WiFi rớt vài gói thì xe không bị khựng.
- **Cần nạp lại `body-test`.**

**Nguồn: bấm chạy là thân mất WiFi vài giây = SỤT ÁP.** Khối pin (sơ đồ mục 02d: 2×18650 song
song → TP4056 → công tắc → **1 mạch MT3608** lên 5,1V) đang nuôi **tất cả** qua cùng 1 đường 5V:
ESP32-S3 đầu + camera + màn + loa, ESP32 thân, HC-SR04 **và 2 motor (chân VM của TB6612)**. Một
mạch MT3608 tăng từ 3,7V lên 5V chỉ cho ra khoảng 1A ổn định. Motor đứng yên mà bắt đầu quay
thì hút dòng rất lớn trong tích tắc, MT3608 không đáp kịp nên đường 5V tụt. ESP32 thân tưởng mất
điện, tự khởi động lại (brownout) và mất WiFi khoảng 2–5 giây. Loa robot nói to cũng góp thêm.
Firmware mới báo lý do khởi động: cửa sổ đen in
`[THAN] !!! board than vua TU KHOI DONG LAI: BROWNOUT` là đúng bệnh này. Cách sửa, từ dễ đến chắc:
1. **Kiểm tra tụ 1000µF** trên cả 2 breadboard: đã hàn/cắm, đúng chiều (chân dài vào +), sát
   chân VM. Thêm 1 tụ 1000µF ngay ở **VOUT của MT3608** thì càng tốt.
2. **Đo khi chạy:** đồng hồ để thang V DC, đo hàng 5V của thân rồi bấm W. Tụt dưới khoảng 4,3V
   là đủ để ESP32 reset. Vặn biến trở MT3608 lên 5,2V cũng đỡ một chút (đừng quá 5,3V).
3. **Chắc nhất: mạch MT3608 thứ 2 chỉ cho motor.** Sơ đồ đã ghi "KHUYẾN NGHỊ — boost riêng cho
   motor": VIN của MT3608 #2 lấy từ sau công tắc (cùng chỗ với #1), VOUT+ nối **VM** của TB6612,
   VOUT− nối GND chung, và **rút dây VM đang lấy từ hàng 5V**. Motor kéo sụt bao nhiêu cũng chỉ
   ảnh hưởng mạch #2, còn 2 board giữ được 5V. Có mạch riêng thì vặn #2 lên **6V** (motor TT chịu
   3–6V) để xe mạnh hơn hẳn.
   Cách tạm nếu chưa có MT3608 thứ 2: nối VM thẳng vào **sau công tắc** (pin 3,7–4,2V). Motor yếu
   hơn khoảng 20% nhưng không còn kéo sụt đường 5V của 2 board.
4. **Sạc đầy pin.** Pin càng yếu thì MT3608 càng phải hút nhiều dòng từ pin, nên càng dễ sụt áp.

**Phần mềm đang "chống đỡ" tạm (25/11), xoá khi đã tách nguồn motor:**
- Firmware thân **tắt mạch tự reset khi sụt áp** (`WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0)` trong
  `setup()`), nên thân chạy qua được những lần tụt áp ngắn thay vì mất WiFi 5–15 giây. Đổi lại,
  nếu tụt quá sâu thì chip có thể treo, nên firmware bật thêm **watchdog**: `loop()` đứng quá 5 giây
  là tự khởi động lại, motor không chạy mãi được.
- Xe tăng tốc mềm hơn: 80 → 170 trong khoảng 0,2 giây.
- Laptop chỉ báo "MAT LIEN LAC" khi 2,5 giây không nhận trạng thái (trước là 1,5 giây, hay báo
  nhầm khi WiFi chỉ chậm một chút).
| **, / .** | Đi thẳng mà xe lệch: `,` kéo sang trái, `.` kéo sang phải (mỗi lần 2%, tự lưu vào `body-trim.txt`) |

Phím chỉ có tác dụng khi **cửa sổ camera hoặc cửa sổ đen "MOON head-demo"** đang được chọn, nên
gõ chữ ở cửa sổ khác không làm xe chạy. Tay cầm điện thoại cũng vậy: **giữ ▲ rồi chạm thêm ◀**
(2 ngón) là cua trái. Xe tự dừng khi gặp vật cản lúc đang tiến, hoặc khi chạy quá 10 giây.

**Camera qua WiFi (25/11):** đầu robot gửi tối đa 10 hình/giây (trước khoảng 13) và nén 12 (trước
10), dữ liệu ít hơn khoảng 40% nên hotspot đỡ nghẽn khi đi xa. (Đã thử đổi độ nén ngay lúc laptop
nối WiFi: đầu robot crash và khởi động lại liên tục, nên đã bỏ cách đó.) Cần **nạp lại
`head-demo`** (qua WiFi được: `pio run -e ota -t upload`). Đầu robot tự khởi động lại thì cửa sổ đen
in `[WIFI] !!! board DAU vua TU KHOI DONG LAI: <ly do>`.

**Chỉnh xe đi thẳng (làm 1 lần):** bấm W cho xe chạy ~1 m. Xe trôi sang **phải** → bấm `,` vài
lần; trôi sang **trái** → bấm `.`. Lặp lại tới khi đi thẳng. Cửa sổ hiện "lech: giam banh trai 4%"...
Hai motor TT rẻ tiền không bao giờ quay đều nhau nên gần như xe nào cũng cần chỉnh.

**Tay cầm điện thoại:** điện thoại vào **cùng hotspot** của laptop, mở địa chỉ in ở cửa sổ đen
(thường là `http://192.168.137.1:8080`, cũng hiện ở góc cửa sổ camera). Trang có camera, nút
▲ ▼ ◀ ▶ (**giữ để chạy, thả là phanh**), PHANH, tăng/giảm tốc, chỉnh lệch, "Nói với Moon".
Điện thoại mất sóng / khoá màn hình → sau 0,5 giây thân tự phanh. Lần đầu Windows hỏi tường lửa
cho python → tick **cả Private lẫn Public** rồi Allow (thiếu Public thì điện thoại không mở được
trang). Tắt tay cầm: `chay-demo.bat --no-remote`. Trang không cần internet và không đưa lên mạng:
chỉ ai vào hotspot của laptop mới lái được robot.

## 4b. Điều khiển phần thân bằng giọng nói ("run" / "left" / "right" / "stop")

Cắm thêm board thân **ESP32 DevKit C** (đã nạp firmware `MOON/body-test`) vào một cổng USB
khác, **tắt `chay-test.bat`** của body-test (2 chương trình không mở chung 1 cổng được), rồi chạy
`chay-demo.bat` như thường. Demo tự tìm board thân (chip CP2102/CH340) và in cổng ra cửa sổ đen.

| Bấm SPACE rồi nói | Robot |
|---|---|
| "run", "go", "chạy đi", "tiến lên", "đi thẳng" | 2 bánh chạy tới, nói "Moon chạy đây!", mặt vui "MOON DANG CHAY" |
| "back", "lùi", "lùi lại" | 2 bánh quay lùi, nói "Moon lùi lại đây!" |
| "left", "trái", "rẽ trái" | 2 bánh quay ngược chiều → xe xoay tại chỗ sang trái, mặt "MOON RE TRAI" |
| "right", "phải", "rẽ phải" | ngược lại "left", mặt "MOON RE PHAI" |
| "stop", "dừng lại", "thôi" | dừng, nói "Moon dừng lại rồi." |
| câu dài / câu hỏi khác | hỏi AI như bình thường |

- Lệnh chỉ nhận ở câu **ngắn** (≤ 4 từ), nên câu hỏi kiểu "con mèo chạy tiếng Anh là gì?" vẫn đi
  vào AI, không làm xe chạy.
- Rẽ trái/phải là **xoay tại chỗ** (2 bánh quay ngược chiều, chậm hơn chạy thẳng 25%).
- **Vật cản < 12cm** khi đang đi thẳng: board thân tự dừng bánh ngay, mặt robot "VAT CAN!", loa nói
  "Có vật cản phía trước, Moon dừng lại nhé!". Bỏ vật ra xe **không** tự chạy lại, phải nói "run" lần
  nữa. Lúc đang bị chặn vẫn nói "left"/"right" được để xe xoay mặt khỏi vật cản rồi "run" tiếp.
- Chạy (hoặc rẽ) quá **10 giây** tự dừng (tránh xe lao khỏi bàn).
- Phím dự phòng (lớp ồn, nói không nhận): xem bảng phím ở mục 4c (W/S/A/D, L phanh).
- Muốn chỉ chạy phần đầu: `chay-demo.bat --no-body`.

**Chỉ có 1 dây USB → thân cắm sạc dự phòng, điều khiển qua WiFi:**
1. Laptop bật **Mobile hotspot** (Settings → Network → Mobile hotspot, băng tần **2.4 GHz**), hoặc
   dùng hotspot điện thoại cho cả laptop lẫn board. ESP32 không bắt được WiFi 5GHz, WiFi trường
   thường chặn các máy thấy nhau.
2. `body-test/src/`: chép `wifi_secrets.example.h` thành `wifi_secrets.h`, điền tên + mật khẩu
   hotspot, cắm dây vào board thân → **Upload** (Serial Monitor in `# WiFi OK ... IP ...`).
3. Rút dây khỏi thân, cắm thân vào sạc dự phòng; cắm dây đó vào board đầu → `chay-demo.bat`.
   Lần đầu Windows hỏi tường lửa cho Python → tick cả **Private** và **Public** → Allow.
4. Cửa sổ đen in `[THAN] tim thay board than qua WiFi: 192.168.x.x` là xong.

## 4d. Mắt robot: camera + API (tạm thời, chờ model của Thái/Anh)

Bé giơ một đồ vật hoặc tranh lên trước camera rồi hỏi, ví dụ **"Moon ơi đây là con gì?"**,
**"Cái này tiếng Nhật là gì?"**, **"What is this?"** hoặc "Moon nhìn thấy gì?". Robot chụp
khung hình lúc đó và gửi Gemini (mất khoảng 2 giây). Gemini trả về: có mấy người, nét mặt, bé
đang cầm gì, những đồ vật xung quanh (tên tiếng Việt / Anh / Nhật) và một câu mô tả cảnh. Mô tả
này được gắn vào câu hỏi gửi LLM, nên robot trả lời đúng thứ đang thấy và dạy luôn từ vựng. Cửa
sổ đen in dòng `[MAT] Camera của Moon đang thấy: ...`. Câu hỏi bình thường thì **không** gửi ảnh.

| Chạy | Mắt robot |
|---|---|
| `chay-demo.bat` | Mặc định: mặt và cảm xúc dùng model local của Thái, API chỉ dùng khi bé hỏi về đồ vật |
| `chay-demo.bat --vision api` | Bỏ hẳn model local: API phân tích mặt, cảm xúc và cảnh, 15 giây/lần (mặt robot đổi chậm). Panel bên phải hiện thêm dòng `Thay: ...`. Một giờ chạy tốn khoảng 240 lượt, tức khoảng nửa hạn mức một ngày của một model |
| `chay-demo.bat --vision-cloud off` | **Không bao giờ** gửi ảnh lên mạng, chỉ dùng model local (bé hỏi "đây là gì" thì robot không nhìn được) |

**Riêng tư:** với bản Gemini miễn phí, Google **được dùng dữ liệu gửi lên để cải thiện sản phẩm**.
Ảnh camera có mặt trẻ em nên cần hỏi thầy trước khi demo với trẻ thật. Nếu không được phép thì
chạy `--vision-cloud off`.

**Khi Thái/Anh xong model:** viết một class có hàm `process(frame)` trả về dict gồm
`face_detected`, `emotion`, `emotion_scores`, `face_box` (thêm `objects`, `holding`, `scene` nếu
có), giống `VisionEngine` của Thái và `ApiVision` ở `tools/vision_api.py`. Sau đó đưa class đó
vào `ai_worker()` trong `head_demo.py`. Phần còn lại (mặt robot, panel, LLM) không phải sửa.

## 4e. Brain: robot tự biểu cảm, tự di chuyển, tự bắt chuyện

`tools/moon_brain.py` nối tai, mắt, miệng và bánh xe lại với nhau. Mặc định bật, tắt bằng
`chay-demo.bat --brain off`. Đang chạy thì bấm **B** để bật/tắt riêng phần tự nói.

1. **Hành động theo câu trả lời.** LLM được phép thêm "thẻ lệnh" ở cuối câu, ví dụ
   `[face:love]`, `[move:dance]`, `[word:CAT|NEKO]`. Brain cắt thẻ ra (loa không đọc) rồi làm theo:
   đổi mặt robot trong lúc nói, hiện từ lên màn hình, cho bánh xe nhảy/xoay. Cách này không tốn
   thêm lượt API. Cửa sổ đen in dòng `[BRAIN] the lenh: face=... word=... move=...`.
   - Robot **chỉ di chuyển khi bé yêu cầu** ("nhảy đi", "xoay một vòng", "lại đây"...). Đã test
     7 câu: 4 câu thường không di chuyển, 3 câu yêu cầu thì di chuyển đúng.
   - Mỗi cử động ngắn (tối đa khoảng 2 giây) rồi tự phanh. Firmware thân vẫn tự dừng trước vật cản.
     Bấm phím hoặc tay cầm giữa chừng thì brain nhường ngay.
2. **Tự chủ động.** Phần này dùng camera local, không tốn lượt API:
   - Có người đứng trước camera khoảng 1,5 giây thì robot **tự chào**. Người đó đi khỏi hơn
     1 phút rồi quay lại thì chào lại (mỗi lần chào cách nhau ít nhất 2 phút).
   - Có người mà **45 giây** không ai nói gì thì robot **đố một từ** lấy từ kho bài học của Ngọc
     Anh (46 từ, ngẫu nhiên tiếng Anh hoặc tiếng Nhật). Bé cứ nói câu trả lời: LLM biết mình vừa đố
     gì nên khen khi đúng, nói đáp án khi sai.

## 4g. Tự đi dạo: chạy liên tục 10 phút, tự né vật cản

Code ở `tools/auto_drive.py`. **Chỉ cho chạy dưới sàn**: HC-SR04 không nhìn thấy mép bàn hay bậc
cầu thang.

**Bật** bằng một trong các cách sau:
- bấm phím **X**;
- nói "Moon ơi **tự đi dạo** đi" (hoặc "tự chạy", "khám phá", "chạy quanh phòng"...);
- bấm nút **🚗 Tự đi dạo** trên tay cầm điện thoại;
- hoặc nói theo cách khác như "Moon đi tham quan căn phòng đi": LLM tự hiểu và gắn `[move:explore]`.

**Tắt** bằng một trong các cách sau:
- bấm **X** lần nữa, hoặc bấm nút trên điện thoại lần nữa;
- nói "**dừng lại**" hoặc "thôi";
- **lái tay bất kỳ** (W/A/S/D, L, nút trên điện thoại): người cầm lái thì robot thôi tự đi;
- nhờ robot làm động tác khác (nhảy, xoay...);
- hết 10 phút thì robot tự dừng và nói "Hết giờ đi dạo rồi".

Cách né vật cản: HC-SR04 gắn cố định nhìn thẳng, nên muốn "nhìn" trái/phải thì phải xoay cả xe.
1. Robot đi thẳng ở tốc độ 160 (chậm hơn lúc lái tay để kịp phanh và bớt sụt áp).
2. Thấy vật gần hơn **30cm** thì phanh, xoay **trái ~60°** đo khoảng cách, rồi xoay sang **phải
   ~60°** đo tiếp. Mặt robot hiện "TIM DUONG...".
3. Bên nào trống hơn 45cm thì đi hướng đó (ưu tiên bên xa hơn).
4. Cả 2 bên đều bị chặn thì **lùi** 0,6 giây, quay đầu rồi thử lại.
5. Bị chặn **3 lần liền** (kẹt trong góc) thì dừng hẳn và nói "Moon bị kẹt rồi, bạn giúp Moon ra với!".
6. Đang chạy mà khoảng cách phía trước **đứng yên 2 giây** nghĩa là xe sượt hông vào góc tủ / chân
   ghế (HC-SR04 chỉ nhìn được một hình nón hẹp phía trước nên không thấy) và bánh quay mà xe không
   đi. Robot sẽ lùi rồi quay hướng khác.

Firmware thân vẫn tự phanh khi vật gần hơn khoảng 12cm. Đây là lớp bảo vệ thứ 2, phòng khi laptop
phản ứng chậm. Mất WiFi thì thân tự dừng sau 0,5 giây; mất hơn 20 giây thì chế độ tự đi tự tắt.

**Chỉnh:**
- `chay-demo.bat --auto-minutes 5`: đổi thời gian (mặc định 10 phút).
- `chay-demo.bat --auto-turn 0.6`: **góc xoay khi nhìn trái/phải**. Không có cảm biến đếm vòng bánh
  nên góc xoay tính bằng thời gian (mặc định 0,45 giây, khoảng 60°). Xe xoay ít quá (sàn trơn,
  thảm, pin yếu) thì tăng lên; xoay quá đà thì giảm.

**Giới hạn:**
- Không có cảm biến phía sau, nên khi lùi là lùi "mù" (chỉ 0,6 giây).
- Vật thấp hơn HC-SR04 hoặc nằm chéo hông xe thì robot không thấy trước, chỉ gỡ được nhờ bước 6.

Đã test trên mô phỏng (phòng 2,5m × 1,8m có thùng giữa phòng, robot ảo nhận đúng lệnh bánh như
thân thật):
- chạy 40 giây, né 6–9 lần, **không đâm thẳng lần nào**; lần sượt hông vào góc thùng lâu nhất
  1,8 giây thì tự gỡ;
- tắt giữa chừng thì bánh dừng ngay;
- nhốt trong hộp kín 40cm thì báo "bị kẹt" rồi dừng.

LLM thật: "Moon đi tham quan căn phòng một mình đi" → `explore`, "Con chó tiếng Anh là gì?" →
không di chuyển.

## 4f. Chế độ ĐUA XE: chỉ lái thân, nhanh hết mức

Bấm đúp **`dua-xe.bat`** (tắt `chay-demo.bat` trước). Chương trình chỉ nối với thân: không camera,
không AI, không giọng nói.

| | Chế độ thường (`chay-demo.bat`) | Đua xe (`dua-xe.bat`) |
|---|---|---|
| Tốc độ | 170 | **255** (E/R để chỉnh) |
| Xuất phát | 80 → 170 trong ~0,2 giây | **120 → 255 trong ~0,15 giây** |
| Tự phanh trước vật cản | Bật | **Tắt** (xe bạn chạy phía trước cũng bị tính là vật cản). Bấm **O** để bật lại |
| Chạy liên tục tối đa | 10 giây | 2 phút |

Lái: giữ **W/S/A/D** ở cửa sổ đen "MOON dua xe" (W+A = cua trái), hoặc dùng tay cầm điện thoại ở
địa chỉ in ra. **L** phanh, **Q** thoát.

**Đầu robot khi đua:**
- **Cách tốt nhất: rút dây nguồn lên đầu** (dây 2 sợi từ đế lên bo đầu). Đầu và thân không có dây
  tín hiệu nào nối nhau, nên rút ra thì thân vẫn chạy bình thường, và cả mạch MT3608 chỉ còn nuôi
  thân + motor, nên ít sụt áp nhất. **Tắt công tắc trước khi rút/cắm**, và quấn băng dính đầu dây
  vừa rút để 2 chân không chạm vào nhau hay chạm kim loại.
- Không rút dây cũng được: firmware `head-demo` mới **chỉ bật camera khi laptop kết nối**. Chạy
  `dua-xe.bat` thì đầu chỉ sáng màn hình chờ ("CHO LAPTOP (CAM TAT)"), WiFi để chế độ tiết kiệm
  điện, nên nhẹ hơn nhiều so với lúc chạy demo (cần nạp `head-demo` bản mới một lần).
- **Đừng vặn MT3608 cao hơn 5,2V cho nhanh.** Mạch này còn nuôi board đầu, loa MAX98357 (tối đa
  5,5V) và HC-SR04. Muốn motor chạy 6V thì dùng MT3608 thứ 2 chỉ cho motor (mục 4c "Nguồn").

## 5. Gợi ý câu hỏi khi demo

| Hỏi | Robot làm gì |
|---|---|
| "Xin chào Moon, bạn là ai?" | Giới thiệu bản thân |
| Giơ quả táo (hoặc tranh con mèo): "Moon ơi đây là gì?" | Nhìn camera, nói tên đồ vật + dạy từ tiếng Anh / Nhật |
| "Moon ơi nhảy cho mình xem đi!" | Nói vui + lắc trái phải (cần phần thân đang nối) |
| "Mình yêu Moon lắm" | Mặt chuyển sang "love" trong lúc trả lời |
| Đứng im trước robot 45 giây | Robot tự đố một từ tiếng Anh/Nhật |
| "Con mèo tiếng Nhật là gì?" | Đọc 猫 (neko), màn hiện `CAT / NE-KO` |
| "Quả táo tiếng Anh là gì?" | Đọc "apple" |
| "Kể cho mình một câu đố vui" | Lấy từ kho câu đố của Ngọc Anh |

## 6. Lỗi thường gặp

| Hiện tượng | Cách sửa |
|---|---|
| Dải chữ báo `THIEU GEMINI KEY` | Tạo `gemini-key.txt` (mục 3). Camera + màn vẫn chạy bình thường. |
| `Loi Gemini (...)` | Key sai/hết hạn, hoặc mạng chặn Gemini. Thử key khác hoặc mạng khác (phát WiFi điện thoại). |
| Bấm Space, báo `Khong nghe ro` | Đọc dòng `[mic] ... nguong ..., to nhat ...` trong cửa sổ đen. `KHONG thay tieng noi` → nói to/gần mic hơn (cách 10–30 cm), hoặc giảm `MIN_VOICE_LEVEL` trong `tools/mic_clean.py`. Có tiếng nói mà Gemini vẫn trả `''` → chạy với `--debug-mic` rồi nghe thử 2 file `debug_mic_last.wav` (thô) / `debug_mic_last_clean.wav` (bản gửi Gemini) trong `head-demo/`. |
| Mic rè/lốp bốp hoặc log báo bước nhảy PCM | Dùng `--debug-mic` để nghe bản thu. Nếu lỗi lặp lại, kiểm tra kết nối USB, dây mic và phiên bản firmware trên bo. |
| `TTS loi - ...` | Kiểm tra mạng, API key, quota và quyền dùng model Gemini TTS. |
| Robot nói rè/vấp | Giảm âm lượng (`-`); kiểm tra dây loa (lần trước rè do dây jumper hỏng). |
| `KHONG MO DUOC CONG` | Đóng Serial Monitor rồi chạy lại. |
| Mặt robot đứng ở `CHO LAPTOP...` | Chưa chạy `.bat`, hoặc `.bat` báo lỗi (đọc cửa sổ đen). |

## 7. Giới hạn

- Robot đã có mic (INMP441 → `Voice._listen_robot_mic()`). Dùng `--debug-mic` khi cần lưu WAV để kiểm tra.
- Màn robot chỉ hiện chữ không dấu (font ASCII); Kanji/Kana cần font tiếng Nhật như
  `firmware-demo/display.cpp`.
- Vẫn phải cắm dây USB vào laptop. Bản cuối cùng chuyển sang WiFi + MQTT theo thiết kế của nhóm.
