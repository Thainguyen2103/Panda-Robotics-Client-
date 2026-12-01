// face.cpp — vẽ mặt robot lên TFT. Phần vẽ mắt CHÉP NGUYÊN từ tft-selftest/src/main.cpp
// (vốn port từ firmware-demo/src/display.cpp) — chỉ bỏ phần Kanji và vòng tự đổi mặt, thêm
// dòng chữ chú thích bên dưới để hiện AI đang thấy cảm xúc gì.
#include "face.h"
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <math.h>

#define TFT_CS 1
#define TFT_DC 2
#define TFT_RST 14
#define TFT_MOSI 38
#define TFT_SCK 39
#define SCREEN_WIDTH 320
#define SCREEN_HEIGHT 240

Adafruit_ILI9341 tft(&SPI, TFT_DC, TFT_CS, TFT_RST);

// --------------------------------------------------------------------------
// Bảng màu RGB565 — copy nguyên từ firmware-demo/src/display.cpp để mặt trông giống hệt.
// --------------------------------------------------------------------------
#define COLOR_BG 0x0823
#define COLOR_CYAN 0x067F
#define COLOR_GREEN 0x2EB6
#define COLOR_RED 0xF9C7
#define COLOR_ORANGE 0xFD40
#define COLOR_PURPLE 0xA4DF
#define COLOR_PINK 0xF9B0
#define COLOR_CUTE_PINK 0xFBAC
#define COLOR_YELLOW 0xFE75
#define COLOR_TEAL 0x0455
#define COLOR_WHITE 0xFFFF
#define COLOR_DARK_GRAY 0x18E3

#define CANVAS_W 240
#define CANVAS_H 130
#define CANVAS_X ((SCREEN_WIDTH - CANVAS_W) / 2)
#define CANVAS_Y 56

static GFXcanvas16 faceCanvas(CANVAS_W, CANVAS_H);

static const int FACE_CX = CANVAS_W / 2;
static const int FACE_CY = CANVAS_H / 2;
static const int EYE_LX = FACE_CX - 56;
static const int EYE_RX = FACE_CX + 56;

static const unsigned long FRAME_US = 30000UL;
#ifdef MOON_VISION
static const unsigned long FACE_RENDER_US = 50000UL;
#else
static const unsigned long FACE_RENDER_US = FRAME_US;
#endif
static const float MOTION = 1.75f;

static const unsigned long BLINK_CLOSE_MS = 70;
static const unsigned long BLINK_HOLD_MS = 60;
static const unsigned long BLINK_OPEN_MS = 110;
static const unsigned long BLINK_TOTAL_MS = BLINK_CLOSE_MS + BLINK_HOLD_MS + BLINK_OPEN_MS;
static const int MIN_EYE_OPEN = 4;

static String currentExpression = "neutral";
static uint32_t animFrame = 0;
static unsigned long lastFrameUs = 0;
static unsigned long lastBlinkMs = 0;
static unsigned long blinkStartMs = 0;
static unsigned long nextBlinkGapMs = 3000;
static bool blinking = false;
static uint8_t eyeOpen = 100;
static bool gazeTracking = false;
static float gazeTargetX = 0, gazeTargetY = 0, gazeX = 0, gazeY = 0;

static const char *const IDLE_FACES[] = {"happy", "sad", "angry", "surprised", "glance"};
static constexpr uint8_t IDLE_COUNT = sizeof(IDLE_FACES) / sizeof(IDLE_FACES[0]);
static uint8_t idleOrder[IDLE_COUNT];
static uint8_t idleNext = IDLE_COUNT;
static uint8_t previousIdle = 0xff;
static String idleExpression = "neutral";
static unsigned long idleChangedMs = 0;
static unsigned long idleHoldMs = 0;


static uint16_t scaleColor(uint16_t c, uint8_t percent)
{
  uint16_t r = (((c >> 11) & 0x1F) * percent) / 100;
  uint16_t g = (((c >> 5) & 0x3F) * percent) / 100;
  uint16_t b = ((c & 0x1F) * percent) / 100;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

static float wave(uint32_t frame, float speed, float phase = 0.0f)
{
  return sinf((float)frame * speed * MOTION + phase);
}

struct EyePose
{
  int cx, cy;
  int w, h;
  float tilt;
  uint16_t color;
  int topSlope;
};

static void fillPill(GFXcanvas16 &g, int cx, int cy, int w, int h, float tiltDeg, uint16_t color)
{
  if (w < 4)
    w = 4;
  if (h < 2)
    h = 2;

  int halfW = w / 2;
  int radius = min(halfW, max(2, h / 3));
  int straightHalf = max(0, h / 2 - radius);
  int top = cy - h / 2;
  float tangent = tanf(tiltDeg * (float)PI / 180.0f);

  for (int row = 0; row < h; row++)
  {
    float centeredY = (float)row - (float)(h - 1) * 0.5f;
    float dy = fabsf(centeredY);
    int rowHalfW = halfW;

    if (dy > straightHalf)
    {
      float k = dy - (float)straightHalf;
      float dx = sqrtf(max(0.0f, (float)(radius * radius) - k * k));
      rowHalfW = max(1, halfW - radius + (int)roundf(dx));
    }

    int shiftX = (int)roundf(centeredY * tangent);
    g.drawFastHLine(cx + shiftX - rowHalfW, top + row, rowHalfW * 2 + 1, color);
  }
}

static const int GLOW_OUTER = 14;
static const int GLOW_INNER = 6;

static void drawEye(GFXcanvas16 &g, EyePose e, uint8_t blinkOpen)
{
  e.cx += (int)roundf(gazeX);
  e.cy += (int)roundf(gazeY);
  int h = max(4, e.h * (int)blinkOpen / 100);
  int w = max(8, e.w);

  fillPill(g, e.cx, e.cy, w + GLOW_OUTER, h + GLOW_OUTER, e.tilt, scaleColor(e.color, 13));
  fillPill(g, e.cx, e.cy, w + GLOW_INNER, h + GLOW_INNER, e.tilt, scaleColor(e.color, 32));
  fillPill(g, e.cx, e.cy, w, h, e.tilt, e.color);

  int slope = e.topSlope * (int)blinkOpen / 100;
  if (slope != 0)
  {
    int pad = GLOW_OUTER / 2;
    int glowTop = e.cy - (h + GLOW_OUTER) / 2;
    int left = e.cx - (w + GLOW_OUTER) / 2 - 6;
    int right = e.cx + (w + GLOW_OUTER) / 2 + 6;
    if (slope > 0)
      g.fillTriangle(left, glowTop, right, glowTop, right, glowTop + pad + slope, COLOR_BG);
    else
      g.fillTriangle(left, glowTop, right, glowTop, left, glowTop + pad - slope, COLOR_BG);
  }
}

static void drawArc(GFXcanvas16 &g, int cx, int cy, bool mirror,
                    int halfW, int rise, int thick, uint16_t color)
{
  for (int dx = -halfW; dx <= halfW; dx++)
  {
    int lean = (mirror ? -dx : dx) / 10;
    int y = cy - rise / 2 + (dx * dx * rise) / (halfW * halfW) + lean;
    g.drawFastVLine(cx + dx, y - thick / 2, thick, color);
  }
}

static void drawArcEye(GFXcanvas16 &g, int cx, int cy, bool mirror, uint16_t color)
{
  cx += (int)roundf(gazeX);
  cy += (int)roundf(gazeY);
  drawArc(g, cx, cy, mirror, 36, 24, 22, scaleColor(color, 20));
  drawArc(g, cx, cy, mirror, 32, 22, 13, color);
}

static void drawThickLine(GFXcanvas16 &g, int x0, int y0, int x1, int y1, int r, uint16_t color)
{
  int steps = max(abs(x1 - x0), abs(y1 - y0));
  if (steps == 0)
  {
    g.fillCircle(x0, y0, r, color);
    return;
  }
  for (int i = 0; i <= steps; i += 2)
  {
    g.fillCircle(x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps, r, color);
  }
  g.fillCircle(x1, y1, r, color);
}

static void drawSpinningX(GFXcanvas16 &g, int cx, int cy, int arm, float angle, uint16_t color)
{
  float c = cosf(angle), s = sinf(angle);
  int x1 = cx + (int)roundf((-arm) * c - (-arm) * s);
  int y1 = cy + (int)roundf((-arm) * s + (-arm) * c);
  int x2 = cx + (int)roundf(arm * c - arm * s);
  int y2 = cy + (int)roundf(arm * s + arm * c);
  int x3 = cx + (int)roundf((-arm) * c - arm * s);
  int y3 = cy + (int)roundf((-arm) * s + arm * c);
  int x4 = cx + (int)roundf(arm * c - (-arm) * s);
  int y4 = cy + (int)roundf(arm * s + (-arm) * c);
  drawThickLine(g, x1, y1, x2, y2, 5, color);
  drawThickLine(g, x3, y3, x4, y4, 5, color);
}

static void drawHeart(GFXcanvas16 &g, int cx, int cy, int size, uint16_t color)
{
  int radius = max(6, size / 4);
  int lobe = max(5, size / 5);
  int lobeY = cy - size / 7;
  int halfW = size / 2;
  g.fillCircle(cx - lobe, lobeY, radius, color);
  g.fillCircle(cx + lobe, lobeY, radius, color);
  g.fillTriangle(cx - halfW, lobeY, cx + halfW, lobeY, cx, cy + size / 2, color);
}

static void drawSparkle(GFXcanvas16 &g, int cx, int cy, int size, uint16_t color)
{
  if (size < 1)
    return;
  g.drawFastHLine(cx - size, cy, size * 2 + 1, color);
  g.drawFastVLine(cx, cy - size, size * 2 + 1, color);
  if (size >= 4)
  {
    g.drawFastHLine(cx - size / 2, cy - 1, size + 1, color);
    g.drawFastHLine(cx - size / 2, cy + 1, size + 1, color);
    g.drawFastVLine(cx - 1, cy - size / 2, size + 1, color);
    g.drawFastVLine(cx + 1, cy - size / 2, size + 1, color);
  }
}

static void drawTear(GFXcanvas16 &g, int cx, int cy, int size, uint16_t color)
{
  if (size < 1)
    return;
  g.fillCircle(cx, cy, size, color);
  g.fillTriangle(cx - size, cy - 1, cx + size, cy - 1, cx, cy - size * 2 - 1, color);
}

static void faceNeutral(GFXcanvas16 &g, uint32_t f, uint8_t open, int moveX, int moveY)
{
  int breatheY = (int)roundf(wave(f, 0.055f) * 2.0f);
  int breatheH = (int)roundf(wave(f, 0.055f, 1.2f) * 3.0f);
  EyePose l = {EYE_LX + moveX, FACE_CY + moveY + breatheY, 58, 84 + breatheH, 0.0f, COLOR_CYAN, 0};
  EyePose r = {EYE_RX + moveX, FACE_CY + moveY + breatheY, 58, 84 + breatheH, 0.0f, COLOR_CYAN, 0};
  drawEye(g, l, open);
  drawEye(g, r, open);
}

static void faceHappy(GFXcanvas16 &g, uint32_t f)
{
  int bounce = (int)roundf(wave(f, 0.10f) * 3.0f);
  drawArcEye(g, EYE_LX, FACE_CY + bounce, false, COLOR_CYAN);
  drawArcEye(g, EYE_RX, FACE_CY + bounce, true, COLOR_CYAN);
}

static void faceSad(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  int sink = 8 + (int)roundf(wave(f, 0.045f) * 2.0f);
  EyePose l = {EYE_LX, FACE_CY + sink, 56, 60, 0.0f, COLOR_RED, -20};
  EyePose r = {EYE_RX, FACE_CY + sink, 56, 60, 0.0f, COLOR_RED, 20};
  drawEye(g, l, open);
  drawEye(g, r, open);

  const uint32_t TEAR_FRAMES = 75;
  float t = (float)(f % TEAR_FRAMES) / (float)TEAR_FRAMES;
  int ty = FACE_CY + 2 + (int)(t * 54.0f);
  int size = max(1, (int)roundf(5.0f * (1.0f - t)));
  drawTear(g, EYE_LX - 44, ty, size, scaleColor(COLOR_CYAN, (uint8_t)(60 + 40 * (1.0f - t))));
}

static void faceAngry(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  int shake = (int)((f / 2) % 3) - 1;
  EyePose l = {EYE_LX + shake, FACE_CY + 8, 60, 56, 0.0f, COLOR_TEAL, 22};
  EyePose r = {EYE_RX + shake, FACE_CY + 8, 60, 56, 0.0f, COLOR_TEAL, -22};
  uint8_t o = (uint8_t)min((int)open, 88);
  drawEye(g, l, o);
  drawEye(g, r, o);
}

static void faceSurprised(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  int pulse = (int)roundf((wave(f, 0.09f) + 1.0f) * 3.0f);
  EyePose l = {EYE_LX, FACE_CY - 2, 68 + pulse, 90 + pulse, 0.0f, COLOR_ORANGE, 0};
  EyePose r = {EYE_RX, FACE_CY - 2, 68 + pulse, 90 + pulse, 0.0f, COLOR_ORANGE, 0};
  drawEye(g, l, open);
  drawEye(g, r, open);
}

static void faceFearful(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  const int shake = (int)((f / 3) % 3) - 1;
  drawEye(g, {EYE_LX + shake, FACE_CY - 5, 43, 83, 0.0f, COLOR_PURPLE, 8}, open);
  drawEye(g, {EYE_RX + shake, FACE_CY - 5, 43, 83, 0.0f, COLOR_PURPLE, -8}, open);
}

static void faceDisgusted(GFXcanvas16 &g, uint8_t open)
{
  drawEye(g, {EYE_LX, FACE_CY + 9, 57, 35, 0.0f, COLOR_TEAL, -10}, open);
  drawEye(g, {EYE_RX, FACE_CY + 3, 53, 49, 0.0f, COLOR_TEAL, -10}, open);
}

static void faceWink(GFXcanvas16 &g, uint32_t f)
{
  int bounce = (int)roundf(wave(f, 0.09f) * 2.0f);
  drawArcEye(g, EYE_LX, FACE_CY - 4 + bounce, false, COLOR_CYAN);
  EyePose r = {EYE_RX, FACE_CY + 14 + bounce, 56, 11, 8.0f, COLOR_CYAN, 0};
  drawEye(g, r, 100);
}

static void faceSleepy(GFXcanvas16 &g, uint32_t f)
{
  int drift = 14 + (int)roundf(wave(f, 0.045f) * 4.0f);
  EyePose l = {EYE_LX, FACE_CY + drift, 58, 12, -3.0f, COLOR_PURPLE, 0};
  EyePose r = {EYE_RX, FACE_CY + drift, 58, 12, 3.0f, COLOR_PURPLE, 0};
  drawEye(g, l, 100);
  drawEye(g, r, 100);

  g.setTextWrap(false);
  for (int i = 0; i < 3; i++)
  {
    const uint32_t PERIOD = 96;
    float t = (float)((f + (uint32_t)i * 32) % PERIOD) / (float)PERIOD;
    int size = 1 + (int)(t * 2.0f);
    g.setTextSize(size);
    g.setTextColor(scaleColor(COLOR_PURPLE, (uint8_t)(100 - t * 72)));
    g.setCursor(FACE_CX + 56 + i * 7, FACE_CY - 20 - (int)(t * 42.0f));
    g.print("z");
  }
}

static void faceLove(GFXcanvas16 &g, uint32_t f)
{
  float w = wave(f, 0.16f);
  float beat = (w + 1.0f) * 0.5f;
  int grow = (int)roundf(beat * 10.0f);
  int lift = (int)roundf(fabsf(w) * -5.0f);
  int inward = (int)roundf(beat * 4.0f);
  int size = 58 + grow;

  drawHeart(g, EYE_LX + inward, FACE_CY + lift, size + 10, scaleColor(COLOR_PINK, 22));
  drawHeart(g, EYE_RX - inward, FACE_CY + lift, size + 10, scaleColor(COLOR_PINK, 22));
  drawHeart(g, EYE_LX + inward, FACE_CY + lift, size, COLOR_PINK);
  drawHeart(g, EYE_RX - inward, FACE_CY + lift, size, COLOR_PINK);
}

static void faceCool(GFXcanvas16 &g, uint32_t f)
{
  int bob = (int)roundf(wave(f, 0.09f) * 3.0f);
  int swagger = (int)roundf(wave(f, 0.045f, (float)PI / 2.0f) * 6.0f);
  const int lensW = 78, lensH = 54, radius = 11;
  int leftX = EYE_LX + swagger - lensW / 2;
  int rightX = EYE_RX + swagger - lensW / 2;
  int top = FACE_CY - lensH / 2 + bob;

  g.fillRoundRect(leftX, top, lensW, lensH, radius, COLOR_CYAN);
  g.fillRoundRect(rightX, top, lensW, lensH, radius, COLOR_CYAN);
  g.fillRoundRect(leftX + 5, top + 5, lensW - 10, lensH - 10, radius - 3, COLOR_DARK_GRAY);
  g.fillRoundRect(rightX + 5, top + 5, lensW - 10, lensH - 10, radius - 3, COLOR_DARK_GRAY);
  g.fillRect(leftX + lensW - 1, top + 16, rightX - leftX - lensW + 2, 8, COLOR_CYAN);
  g.fillRect(leftX - 9, top + 10, 10, 7, COLOR_CYAN);
  g.fillRect(rightX + lensW - 1, top + 10, 10, 7, COLOR_CYAN);

  const uint32_t SHINE_PERIOD = 110;
  uint32_t phase = f % SHINE_PERIOD;
  if (phase < SHINE_PERIOD * 35 / 100)
  {
    float t = (float)phase / (float)(SHINE_PERIOD * 35 / 100);
    int inset = 8;
    int span = lensW - inset * 2 - 10;
    int off = inset + (int)(t * span);
    for (int lens = 0; lens < 2; lens++)
    {
      int baseX = (lens == 0 ? leftX : rightX) + off;
      drawThickLine(g, baseX, top + inset, baseX - 10, top + lensH - inset, 3,
                    scaleColor(COLOR_WHITE, 55));
    }
  }
}

static void faceCute(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  float pulse = wave(f, 0.085f);
  int delta = (int)roundf(pulse * 11.0f);
  int bounce = (int)roundf(fabsf(wave(f, 0.15f)) * -7.0f);
  int sway = (int)roundf(wave(f, 0.07f) * 5.0f);

  EyePose l = {EYE_LX + 5 + sway, FACE_CY - 4 + bounce, 62 + delta / 2, 84 + delta,
               -8.0f, COLOR_CUTE_PINK, 0};
  EyePose r = {EYE_RX - 5 + sway, FACE_CY + 3 + bounce, 56 - delta / 2, 70 - delta,
               8.0f, COLOR_CUTE_PINK, 0};
  drawEye(g, l, open);
  drawEye(g, r, open);

  static const int SPARKLE_X[4] = {18, 222, 40, 204};
  static const int SPARKLE_Y[4] = {24, 30, 104, 98};
  for (int i = 0; i < 4; i++)
  {
    float s = wave(f, 0.13f, (float)i * 1.6f);
    int size = (int)roundf((s + 1.0f) * 3.5f);
    drawSparkle(g, SPARKLE_X[i], SPARKLE_Y[i], size, scaleColor(COLOR_WHITE, 75));
  }
}

static void faceDizzy(GFXcanvas16 &g, uint32_t f)
{
  float angle = (float)f * 0.075f * MOTION;
  int wobble = (int)roundf(wave(f, 0.12f) * 4.0f);
  drawSpinningX(g, EYE_LX, FACE_CY + wobble, 22, angle, COLOR_YELLOW);
  drawSpinningX(g, EYE_RX, FACE_CY - wobble, 22, -angle, COLOR_YELLOW);
}

static void faceQuestioning(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  float curiosity = wave(f, 0.085f);
  int lh = 56 + (int)roundf(curiosity * 30.0f);
  int rh = 56 - (int)roundf(curiosity * 30.0f);
  int moveX = (int)roundf(wave(f, 0.055f) * 8.0f);
  int moveY = -2 + (int)roundf(wave(f, 0.10f) * 4.0f);

  EyePose l = {EYE_LX + moveX, FACE_CY + moveY, 58, lh, -9.0f, COLOR_CYAN, 0};
  EyePose r = {EYE_RX + moveX, FACE_CY + moveY, 58, rh, 9.0f, COLOR_CYAN, 0};
  drawEye(g, l, open);
  drawEye(g, r, open);
}

static void faceWakeListening(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  const int step = (int)min(f, (uint32_t)5);
  EyePose left = {EYE_LX, FACE_CY, 58 + 3 * step, 84 + 3 * step, 0.0f, COLOR_CYAN, 0};
  EyePose right = {EYE_RX, FACE_CY, 58 - 3 * step, 84 - 6 * step, 0.0f, COLOR_CYAN, 0};
  drawEye(g, left, open);
  drawEye(g, right, open);
  if (f > 5)
  {
    g.setTextWrap(false);
    g.setTextSize(4);
    g.setTextColor(COLOR_GREEN);
    g.setCursor(EYE_RX + 35, FACE_CY - 47);
    g.print("?");
  }
}

static void faceWakeCue(GFXcanvas16 &g)
{
  g.setTextWrap(false);
  g.setTextSize(9);
  g.setTextColor(COLOR_GREEN);
  g.setCursor(FACE_CX - 22, FACE_CY - 31);
  g.print("?");
}

static void faceHearing(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  float focus = (wave(f, 0.14f) + 1.0f) * 0.5f;
  int grow = (int)roundf(focus * 8.0f);
  int bob = (int)roundf(wave(f, 0.17f, (float)PI / 2.0f) * 4.0f);

  EyePose l = {EYE_LX + 2, FACE_CY + 6 + bob, 64 + grow, 84 + grow, 0.0f, COLOR_GREEN, 0};
  EyePose r = {EYE_RX - 2, FACE_CY + 6 + bob, 64 + grow, 84 + grow, 0.0f, COLOR_GREEN, 0};
  drawEye(g, l, open);
  drawEye(g, r, open);

  g.setTextWrap(false);
  g.setTextSize(3);
  g.setTextColor(COLOR_GREEN);
  g.setCursor(FACE_CX - 8, 5 + (int)roundf(wave(f, 0.17f) * 3.0f));
  g.print("?");
}

static void faceThinking(GFXcanvas16 &g, uint32_t f)
{
  constexpr uint32_t period = 36;
  constexpr uint32_t stagger = 6;
  constexpr uint32_t jumpFrames = 16;
  for (uint32_t i = 0; i < 3; ++i)
  {
    const uint32_t phase = (f + period - i * stagger) % period;
    const float lift = phase < jumpFrames ? sinf((float)PI * phase / jumpFrames) : 0.0f;
    const int x = FACE_CX + ((int)i - 1) * 32;
    const int y = FACE_CY + 6 - (int)roundf(lift * 18.0f);
    const int radius = 7 + (int)roundf(lift * 2.0f);
    g.fillCircle(x, y, radius + 3, scaleColor(COLOR_CYAN, 18));
    g.fillCircle(x, y, radius, scaleColor(COLOR_CYAN, 62 + (int)roundf(lift * 38.0f)));
  }
}

static void faceSpeaking(GFXcanvas16 &g, uint32_t f, uint8_t open)
{
  float voice = 0.65f * fabsf(wave(f, 0.28f)) + 0.35f * fabsf(wave(f, 0.48f, 0.7f));
  int h = 26 + (int)roundf(voice * 56.0f);
  int w = 62 - (int)roundf(voice * 6.0f);
  int y = FACE_CY + 10 - (int)roundf(voice * 14.0f);
  float tilt = 4.0f + voice * 5.0f;

  EyePose l = {EYE_LX, y, w, h, -tilt, COLOR_CYAN, 0};
  EyePose r = {EYE_RX, y, w, h, tilt, COLOR_CYAN, 0};
  drawEye(g, l, open);
  drawEye(g, r, open);
}

static bool supportsBlink(const String &m)
{
  return m != "happy" && m != "wink" && m != "sleepy" && m != "love" &&
         m != "cool" && m != "dizzy";
}

static void updateBlink(unsigned long now)
{
  if (!supportsBlink(currentExpression))
  {
    blinking = false;
    eyeOpen = 100;
    return;
  }

  if (!blinking && now - lastBlinkMs >= nextBlinkGapMs)
  {
    blinking = true;
    blinkStartMs = now;
    lastBlinkMs = now;
    nextBlinkGapMs = random(2600, 5600);
  }

  if (!blinking)
    return;

  unsigned long elapsed = now - blinkStartMs;
  if (elapsed >= BLINK_TOTAL_MS)
  {
    blinking = false;
    eyeOpen = 100;
    return;
  }

  const int travel = 100 - MIN_EYE_OPEN;
  if (elapsed < BLINK_CLOSE_MS)
    eyeOpen = (uint8_t)(100 - (elapsed * travel / BLINK_CLOSE_MS));
  else if (elapsed < BLINK_CLOSE_MS + BLINK_HOLD_MS)
    eyeOpen = (uint8_t)MIN_EYE_OPEN;
  else
    eyeOpen = (uint8_t)(MIN_EYE_OPEN +
                        (elapsed - BLINK_CLOSE_MS - BLINK_HOLD_MS) * travel / BLINK_OPEN_MS);
}

static void idleNeutral(unsigned long now)
{
  idleExpression = "neutral";
  idleChangedMs = lastBlinkMs = now;
  idleHoldMs = random(14000, 24001);
  nextBlinkGapMs = random(2600, 5600);
  animFrame = 0;
  eyeOpen = 100;
  blinking = false;
}

static void updateIdle(unsigned long now)
{
  if (now - idleChangedMs < idleHoldMs || blinking)
    return;
  if (idleExpression != "neutral")
  {
    idleNeutral(now);
    return;
  }
  if (idleNext == IDLE_COUNT)
  {
    for (uint8_t i = 0; i < IDLE_COUNT; ++i)
      idleOrder[i] = i;
    for (int i = IDLE_COUNT - 1; i > 0; --i)
    {
      const int j = random(i + 1);
      const uint8_t value = idleOrder[i];
      idleOrder[i] = idleOrder[j];
      idleOrder[j] = value;
    }
    if (idleOrder[0] == previousIdle)
    {
      idleOrder[0] = idleOrder[1];
      idleOrder[1] = previousIdle;
    }
    idleNext = 0;
  }
  previousIdle = idleOrder[idleNext++];
  idleExpression = IDLE_FACES[previousIdle];
  idleChangedMs = now;
  animFrame = 0;
  eyeOpen = 100;
  idleHoldMs = random(850, 1451);
}

static bool replyDirty = true;
#ifdef MOON_VISION
static char replyClock[6]{};
static int replyWeather = -1;

void faceSetReplyVisual(const char *clock, int weatherCode)
{
  if (strcmp(replyClock, clock) || replyWeather != weatherCode)
  {
    snprintf(replyClock, sizeof(replyClock), "%s", clock);
    replyWeather = weatherCode;
    replyDirty = true;
  }
}
#endif

#ifdef MOON_VISION
static bool drawTopicIcon(GFXcanvas16 &g, const String &mode, uint16_t ink)
{
  static constexpr int size = 24;
  static constexpr int scale = 4;
  static constexpr struct
  {
    const char *expression;
    uint32_t rows[size];
  } icons[] = {
#define MOON_ICON(name, ...) {"reply_" #name, {__VA_ARGS__}},
#include "reply_topic_icons.inc"
#undef MOON_ICON
  };
  for (const auto &icon : icons)
  {
    if (mode != icon.expression)
      continue;
    for (int row = 0; row < size; ++row)
      for (int column = 0; column < size; ++column)
        if (icon.rows[row] & (1u << (size - 1 - column)))
          g.fillRect(FACE_CX + (column - size / 2) * scale,
                     FACE_CY + (row - size / 2) * scale, scale, scale, ink);
    return true;
  }
  return false;
}
#endif

static void drawReplyIcon(GFXcanvas16 &g, const String &mode)
{
  const int x = FACE_CX;
  const int y = FACE_CY;
  const uint16_t ink = COLOR_CYAN;
#ifdef MOON_VISION
  if (mode == "reply_name")
  {
    g.setFont(nullptr);
    g.setTextSize(8);
    g.setTextColor(ink);
    g.setCursor(x - 95, y - 28);
    g.print("MOON");
    return;
  }
#endif
  if (mode == "reply_clock")
  {
#ifdef MOON_VISION
    if (*replyClock)
    {
      for (int i = 0; i < 3; ++i)
        g.drawRoundRect(x - 91 + i, y - 37 + i, 182 - i * 2, 74 - i * 2, 11, ink);
      g.setFont(nullptr);
      g.setTextSize(5);
      g.setTextColor(ink);
      g.setCursor(x - 75, y - 17);
      g.print(replyClock);
      return;
    }
#endif
    for (int r = 38; r <= 42; ++r)
      g.drawCircle(x, y, r, ink);
    g.fillRect(x - 2, y - 26, 5, 28, ink);
    drawThickLine(g, x, y, x + 20, y + 13, 3, ink);
    g.fillCircle(x, y, 5, ink);
  }
  else if (mode == "reply_weather")
  {
#ifdef MOON_VISION
    if (replyWeather == 0)
    {
      g.fillCircle(x, y, 25, COLOR_YELLOW);
      for (int i = 0; i < 8; ++i)
      {
        const float angle = i * (float)PI / 4.f;
        drawThickLine(g, x + int(cosf(angle) * 32), y + int(sinf(angle) * 32),
                      x + int(cosf(angle) * 42), y + int(sinf(angle) * 42), 2, COLOR_YELLOW);
      }
      return;
    }
    const bool wet = replyWeather >= 51;
    if (replyWeather < 3)
#endif
      g.fillCircle(x + 22, y - 23, 21, COLOR_YELLOW);
    g.fillCircle(x - 23, y + 10, 17, ink);
    g.fillCircle(x - 1, y, 24, ink);
    g.fillCircle(x + 25, y + 15, 16, ink);
    g.fillRoundRect(x - 38, y + 8, 79, 24, 11, ink);
#ifdef MOON_VISION
    if (wet)
      for (int i = -1; i <= 1; ++i)
        drawThickLine(g, x + i * 20 + 4, y + 39, x + i * 20 - 1, y + 52, 2, ink);
    if (replyWeather >= 95)
      g.fillTriangle(x + 10, y + 16, x - 4, y + 43, x - 15, y + 23, COLOR_YELLOW);
#endif
  }
  else if (mode == "reply_calendar")
  {
    g.fillRoundRect(x - 41, y - 32, 82, 69, 9, ink);
    g.fillRoundRect(x - 35, y - 9, 70, 39, 5, COLOR_BG);
    g.fillRoundRect(x - 24, y - 41, 8, 17, 4, ink);
    g.fillRoundRect(x + 16, y - 41, 8, 17, 4, ink);
    for (int i = -1; i <= 1; ++i)
      g.fillRoundRect(x + i * 18 - 4, y + 6, 9, 9, 2, ink);
  }
  else if (mode == "reply_story" || mode == "reply_culture")
  {
    g.fillRoundRect(x - 43, y - 30, 41, 60, 5, ink);
    g.fillRoundRect(x + 2, y - 30, 41, 60, 5, ink);
    for (int row = -12; row <= 12; row += 12)
    {
      g.fillRect(x - 35, y + row, 24, 3, COLOR_BG);
      g.fillRect(x + 11, y + row, 24, 3, COLOR_BG);
    }
  }
  else if (mode == "reply_music")
  {
    g.fillCircle(x - 20, y + 24, 14, ink);
    g.fillRoundRect(x - 12, y - 38, 8, 63, 3, ink);
    drawThickLine(g, x - 8, y - 34, x + 28, y - 17, 5, ink);
  }
  else if (mode == "reply_sport")
  {
    g.fillCircle(x, y, 38, ink);
    g.fillCircle(x, y, 33, COLOR_BG);
    g.fillCircle(x, y, 13, ink);
    for (int i = 0; i < 5; ++i)
    {
      const float angle = (float)PI * (0.4f * i - 0.5f);
      drawThickLine(g, x, y, x + (int)(cosf(angle) * 33), y + (int)(sinf(angle) * 33), 2, ink);
    }
  }
  else if (mode == "reply_idea")
  {
    g.fillCircle(x, y - 12, 28, COLOR_YELLOW);
    g.fillRoundRect(x - 14, y + 7, 28, 22, 5, COLOR_YELLOW);
    g.fillRoundRect(x - 12, y + 35, 24, 6, 3, COLOR_YELLOW);
  }
#ifdef MOON_VISION
  else if (mode == "reply_info")
  {
    for (int r = 36; r <= 39; ++r) g.drawCircle(x, y, r, ink);
    g.fillCircle(x, y - 15, 5, ink);
    g.fillRoundRect(x - 4, y - 4, 9, 26, 3, ink);
  }
  else if (mode == "reply_person")
  {
    g.fillCircle(x, y - 21, 18, ink);
    g.fillRoundRect(x - 37, y + 4, 74, 40, 19, ink);
  }
  else if (mode == "reply_object")
  {
    drawThickLine(g, x - 39, y - 20, x, y - 41, 3, ink);
    drawThickLine(g, x, y - 41, x + 39, y - 20, 3, ink);
    drawThickLine(g, x - 39, y - 20, x, y + 2, 3, ink);
    drawThickLine(g, x + 39, y - 20, x, y + 2, 3, ink);
    drawThickLine(g, x - 39, y - 20, x - 39, y + 21, 3, ink);
    drawThickLine(g, x + 39, y - 20, x + 39, y + 21, 3, ink);
    drawThickLine(g, x, y + 2, x, y + 42, 3, ink);
    drawThickLine(g, x - 39, y + 21, x, y + 42, 3, ink);
    drawThickLine(g, x + 39, y + 21, x, y + 42, 3, ink);
  }
  else if (mode == "reply_science")
  {
    g.fillRoundRect(x - 9, y - 38, 18, 46, 4, ink);
    g.fillTriangle(x, y - 9, x - 34, y + 33, x + 34, y + 33, ink);
    g.fillRoundRect(x - 36, y + 26, 72, 14, 6, ink);
    g.fillCircle(x - 9, y + 20, 4, COLOR_BG);
    g.fillCircle(x + 9, y + 29, 3, COLOR_BG);
  }
  else if (mode == "reply_art")
  {
    g.fillRoundRect(x - 41, y - 34, 82, 69, 27, ink);
    g.fillCircle(x + 21, y + 17, 12, COLOR_BG);
    g.fillCircle(x - 22, y - 9, 8, COLOR_YELLOW);
    g.fillCircle(x, y - 17, 8, 0xf800);
    g.fillCircle(x + 22, y - 10, 8, 0x07e0);
    g.fillCircle(x - 16, y + 15, 8, 0x001f);
  }
#endif
  else
  {
#ifdef MOON_VISION
    if (drawTopicIcon(g, mode, ink))
      return;
#endif
    g.fillRoundRect(x - 44, y - 31, 88, 58, 13, ink);
    g.fillTriangle(x - 25, y + 23, x - 25, y + 42, x - 4, y + 23, ink);
    for (int i = -1; i <= 1; ++i)
      g.fillCircle(x + i * 19, y - 2, 4, COLOR_BG);
  }
}

static void renderFace()
{
  GFXcanvas16 &g = faceCanvas;
  const String &m = currentExpression == "idle" ? idleExpression : currentExpression;
  uint32_t f = animFrame;

  g.fillScreen(COLOR_BG);

  if (gazeTracking && currentExpression == "idle")
    faceNeutral(g, f, eyeOpen, 0, 0);
  else if (m.startsWith("reply_"))
    drawReplyIcon(g, m);
  else if (m == "happy")
    faceHappy(g, f);
  else if (m == "sad")
    faceSad(g, f, eyeOpen);
  else if (m == "angry")
    faceAngry(g, f, eyeOpen);
  else if (m == "surprised")
    faceSurprised(g, f, eyeOpen);
  else if (m == "fearful")
    faceFearful(g, f, eyeOpen);
  else if (m == "disgusted")
    faceDisgusted(g, eyeOpen);
  else if (m == "wink")
    faceWink(g, f);
  else if (m == "sleepy")
    faceSleepy(g, f);
  else if (m == "love")
    faceLove(g, f);
  else if (m == "cool")
    faceCool(g, f);
  else if (m == "cute")
    faceCute(g, f, eyeOpen);
  else if (m == "dizzy")
    faceDizzy(g, f);
  else if (m == "questioning")
    faceQuestioning(g, f, eyeOpen);
  else if (m == "wake_cue")
    faceWakeCue(g);
  else if (m == "wake_listening")
    faceWakeListening(g, f, eyeOpen);
  else if (m == "hearing")
    faceHearing(g, f, eyeOpen);
  else if (m == "thinking")
    faceThinking(g, f);
  else if (m == "speaking")
    faceSpeaking(g, f, eyeOpen);
  else if (m == "glance")
    faceNeutral(g, f, eyeOpen, (int)roundf(wave(f, 0.11f) * 16.0f),
                (int)roundf(wave(f, 0.045f) * 9.0f));
  else
    faceNeutral(g, f, eyeOpen, 0, 0);

  tft.drawRGBBitmap(CANVAS_X, CANVAS_Y, g.getBuffer(), CANVAS_W, CANVAS_H);
}

// ---------------------------------------------------------------------------
// Phần mới cho cam-emotion: API cho main.cpp gọi + dải chữ chú thích dưới mặt.
// Không in Serial ở file này: dây Serial đang chở ảnh camera, log lung tung vào giữa sẽ
// cắt đôi 1 khung ảnh — main.cpp tự lo log có khoá.
// ---------------------------------------------------------------------------
#define CAPTION_Y 196

bool faceBegin()
{
  SPI.begin(TFT_SCK, -1, TFT_MOSI, TFT_CS);
  tft.begin(20000000);
  tft.setRotation(1);
  tft.fillScreen(COLOR_BG);
  tft.setTextWrap(false);
  tft.cp437(true);

  lastBlinkMs = millis();
  return faceCanvas.getBuffer() != nullptr;
}

void faceSetExpression(const char *expression)
{
  if (currentExpression == expression)
  {
    return; // AI gửi lại cùng cảm xúc liên tục — đừng reset hoạt ảnh, mặt sẽ giật
  }
  currentExpression = expression;
  replyDirty = true;
  animFrame = 0;
  blinking = false;
  eyeOpen = 100;
  lastBlinkMs = millis();
  if (currentExpression == "idle")
    idleNeutral(lastBlinkMs);
}

void faceSetCaption(const char *text)
{
  static String last;
  if (last == text)
  {
    return; // chữ tĩnh: chỉ vẽ lại khi đổi, giống cách firmware-demo vẽ điểm số
  }
  last = text;
  tft.fillRect(0, CAPTION_Y, SCREEN_WIDTH, SCREEN_HEIGHT - CAPTION_Y, COLOR_BG);
  const int length = (int)strlen(text);
  const int size = currentExpression.startsWith("reply_") && length > 17 ? 2 : 3;
  tft.setTextSize(size);
  tft.setTextColor(COLOR_WHITE);
  int w = length * 6 * size;
  tft.setCursor(max(4, (SCREEN_WIDTH - w) / 2), CAPTION_Y + 10);
  tft.print(text);
}

void faceSetGaze(int x, int y, bool tracking)
{
  gazeTracking = tracking;
  gazeTargetX = tracking ? constrain(x * .042f, -27.f, 27.f) : 0.f;
  gazeTargetY = tracking ? constrain(y * .023f, -13.f, 13.f) : 0.f;
}

void faceTick()
{
  if (faceCanvas.getBuffer() == nullptr)
  {
    return;
  }
  if (currentExpression.startsWith("reply_") && !replyDirty)
    return;
  unsigned long nowUs = micros();
  const unsigned long elapsedUs = nowUs - lastFrameUs;
  if (elapsedUs < FACE_RENDER_US)
  {
    return;
  }
  lastFrameUs = nowUs;
  const unsigned long now = millis();
  gazeX += .24f * (gazeTargetX - gazeX);
  gazeY += .24f * (gazeTargetY - gazeY);
  if (currentExpression == "idle" && !gazeTracking)
    updateIdle(now);
  if (gazeTracking || currentExpression != "idle" || idleExpression == "neutral")
    updateBlink(now);
#ifdef MOON_VISION
  // The blocking SPI transfer occupies the display core. Pace it at 20 fps
  // while advancing the existing 30 ms animation timeline by elapsed time.
  static unsigned long frameRemainderUs = 0;
  const unsigned long animationUs = frameRemainderUs + min(elapsedUs, 120000UL);
  animFrame += animationUs / FRAME_US;
  frameRemainderUs = animationUs % FRAME_US;
#else
  animFrame++;
#endif
  renderFace();
  replyDirty = false;
}
