#include "light.h"
#include <driver/ledc.h>
#include <driver/gpio.h>
#include <soc/soc.h>
#include <soc/usb_serial_jtag_reg.h>

// ---- Chân ----
// GPIO 3 thuộc ADC1. ESP32-S3 có 2 bộ ADC, nhưng ADC2 bị WiFi chiếm khi WiFi đang bật,
// đọc sẽ lỗi. Đầu robot luôn bật WiFi nên cảm biến bắt buộc nằm ở chân ADC1.
#define LIGHT_PIN 3
// GPIO 20 là chân D+ của cổng USB gốc trên chip (cổng ghi "USB", không phải cổng "COM"
// đang dùng để nạp). Không cần đọc analog, chỉ cần xuất xung nên chân này dùng được.
#define BACKLIGHT_PIN 20

// ---- Cảm biến: số càng lớn là phòng càng TỐI hay càng SÁNG? ----
// Module quang trở + LM393 phổ biến: quang trở nối từ AO xuống GND, trở 10k kéo AO lên 3V3.
// Phòng tối thì quang trở lên tới cả MΩ nên AO gần 3V3 (số đọc lớn). Nếu module của bạn ngược
// lại (che tay vào cảm biến mà log "raw" GIẢM), đổi dòng dưới thành false.
// Đo thật trên module của Moon (3/12/2026): phòng đèn bình thường raw ~3300, che tay raw 4095,
// rọi đèn pin raw ~540 -> đúng là tối = số lớn.
#define LIGHT_DARK_IS_HIGH true

// Các ngưỡng dưới đây tính theo lightLevel() (0 = tối hẳn, 4095 = rất sáng).
// Số đo thật cùng ngày: phòng đèn bình thường ~750-900, che tay ~0-200, đèn pin ~3400.

// ---- Đèn nền đổi LIÊN TỤC theo ánh sáng (giống điện thoại tự chỉnh độ sáng) ----
// Dưới DIM_LEVEL: đèn nền thấp nhất. Trên FULL_LEVEL: 100%. Ở giữa: tỉ lệ thuận.
// Phòng bình thường (~800) nằm trên FULL_LEVEL nên màn sáng hết cỡ; che tay là tối hẳn.
#define DIM_LEVEL 150
#define FULL_LEVEL 600

// ---- Trạng thái "phòng tối" (mặt robot lim dim) ----
// HAI ngưỡng khác nhau (gọi là "trễ" - hysteresis): xuống dưới 200 mới coi là tối, phải lên
// quá 450 mới coi là sáng lại. Chỉ dùng 1 ngưỡng thì lúc ánh sáng lơ lửng ngay ngưỡng
// (chạng vạng, bóng người đi ngang) mặt robot sẽ đổi qua đổi lại liên tục.
#define DARK_BELOW 200
#define BRIGHT_ABOVE 450
// Tối phải kéo dài 1 giây mới tính, để tay quơ ngang qua cảm biến không làm mặt đổi.
#define DARK_CONFIRM_MS 1000

// ---- Đèn nền ----
// Không dùng kênh 0 / timer 0 của LEDC: camera đang dùng cặp đó để tạo xung nhịp XCLK
// 20MHz cho cảm biến ảnh (setupCamera() trong main.cpp). Dùng chung là camera hỏng ảnh.
#define BL_CHANNEL LEDC_CHANNEL_2
#define BL_TIMER LEDC_TIMER_1
// 20kHz: trên ngưỡng tai người nghe được. Tần số thấp (vd 1kHz) có thể làm mạch đèn nền
// kêu "rít" nhỏ, mà loa robot lại nằm ngay cạnh.
#define BL_FREQ_HZ 20000
// Độ sáng 0..255 (8 bit).
#define BL_FULL 255
#define BL_MIN 30 // ~12%: tối hẳn nhưng vẫn thấy mặt robot, làm đèn ngủ không chói

static bool dark = false;
static int raw = 0;
static float level = 2048; // độ sáng phòng đã lọc, khởi đầu ở giữa thang
static int duty = BL_FULL; // độ sáng đèn nền đang xuất ra
static uint32_t darkSince = 0;
static uint32_t lastRead = 0, lastFade = 0;

static void setBacklight(int value)
{
  ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL, value);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL);
}

void lightBegin()
{
  // Mặc định GPIO 19/20 bị khối "USB Serial/JTAG" giữ để làm cổng USB gốc: mình ghi gì ra
  // chân 20 cũng không tới được ngoài. Tắt khối đó (bo nạp và in log qua chip CH343 ở cổng
  // COM nên không mất gì). Chip vẫn tự bật lại khi vào chế độ nạp bằng nút BOOT.
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);

  ledc_timer_config_t timer = {};
  timer.speed_mode = LEDC_LOW_SPEED_MODE; // ESP32-S3 chỉ có chế độ "low speed"
  timer.duty_resolution = LEDC_TIMER_8_BIT;
  timer.timer_num = BL_TIMER;
  timer.freq_hz = BL_FREQ_HZ;
  timer.clk_cfg = LEDC_AUTO_CLK;
  ledc_timer_config(&timer);

  ledc_channel_config_t channel = {};
  channel.gpio_num = BACKLIGHT_PIN;
  channel.speed_mode = LEDC_LOW_SPEED_MODE;
  channel.channel = BL_CHANNEL;
  channel.timer_sel = BL_TIMER;
  channel.duty = BL_FULL; // sáng hết cỡ ngay từ đầu
  channel.hpoint = 0;
  ledc_channel_config(&channel);

  // Cho chân 20 dòng ra mạnh nhất (~40mA). Màn có transistor ở chân LED thì chỉ cần vài mA;
  // màn nối LED thẳng (không transistor) thì chân phải tự cấp dòng cho đèn.
  gpio_set_drive_capability((gpio_num_t)BACKLIGHT_PIN, GPIO_DRIVE_CAP_3);

  // ADC 12 bit = số 0..4095. Suy giảm 11dB = đo được tới ~3,1V, đủ cả thang 0..3V3 của AO.
  analogReadResolution(12);
  analogSetPinAttenuation(LIGHT_PIN, ADC_11db);
  raw = analogRead(LIGHT_PIN);
  level = LIGHT_DARK_IS_HIGH ? 4095 - raw : raw;
}

bool lightTick()
{
  const uint32_t now = millis();
  bool changed = false;

  // Đọc 10 lần/giây là đủ: ánh sáng phòng đổi chậm, đọc nhiều chỉ tốn CPU của loop().
  if (now - lastRead >= 100)
  {
    lastRead = now;
    raw = analogRead(LIGHT_PIN);
    const int sample = LIGHT_DARK_IS_HIGH ? 4095 - raw : raw;
    // Lọc nhiễu: mỗi lần nhích 25% về phía số mới (trung bình trượt). Một lần đọc lệch vì WiFi
    // phát sóng không kéo hẳn kết quả theo, mà che tay thì ~0,5 giây là kết quả đã theo kịp.
    level += (sample - level) * 0.25f;

    if (!dark)
    {
      if (level < DARK_BELOW)
      {
        if (darkSince == 0)
          darkSince = now;
        if (now - darkSince >= DARK_CONFIRM_MS)
        {
          dark = true;
          changed = true;
        }
      }
      else
      {
        darkSince = 0;
      }
    }
    else if (level > BRIGHT_ABOVE)
    {
      dark = false;
      darkSince = 0;
      changed = true;
    }
  }

  // Độ sáng đèn nền muốn có: tỉ lệ thuận với ánh sáng phòng, kẹp trong [BL_MIN, BL_FULL].
  int target = BL_MIN + (int)((level - DIM_LEVEL) * (BL_FULL - BL_MIN) / (FULL_LEVEL - DIM_LEVEL));
  target = constrain(target, BL_MIN, BL_FULL);
  // Đổi TỪ TỪ cho mắt dễ chịu: mỗi 5ms nhích tối đa 3 bước -> 255 xuống 30 mất ~0,4 giây.
  if (duty != target && now - lastFade >= 5)
  {
    lastFade = now;
    const int step = constrain(target - duty, -3, 3);
    duty += step;
    setBacklight(duty);
  }
  return changed;
}

bool lightIsDark() { return dark; }
int lightLevel() { return (int)level; }
int lightRaw() { return raw; }
