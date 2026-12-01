#include <cmath>
#include "vision_view.h"
#include "camera_vision.h"
#include "emotion_link.h"
#include "preview_tracking.h"
#include "standalone_live.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_http_server.h>
#include <esp_heap_caps.h>
#include <esp_jpeg_enc.h>
#include <img_converters.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstring>

extern const char dashboard[] asm("_binary_dashboard_html_start");

namespace moonView
{
namespace
{
constexpr uint16_t Port = 8766;
constexpr size_t JpegCapacity = 48 * 1024;
constexpr size_t JsonCapacity = 1600;
constexpr size_t PayloadPrefix = 2 + JsonCapacity;
constexpr uint32_t InterestMs = 2800;
constexpr uint32_t PreviewIntervalMs = 220;
constexpr uint32_t CameraOnlyIntervalMs = 90;
// One detector inference plus the interval until the next result can exceed 1.25 s.
constexpr uint32_t MaxBoxAgeMs = 1650;
constexpr const char *Labels[] = {"Bình thường", "Vui", "Ngạc nhiên", "Buồn", "Tức giận", "Không thích", "Sợ", "Khinh thường"};
httpd_handle_t server = nullptr;
SemaphoreHandle_t sceneLock = nullptr;
uint8_t *working = nullptr, *latest = nullptr, *sending = nullptr;
std::atomic<bool> available{false}, cameraActive{false};
std::atomic<bool> captureProbe{false};
std::atomic<uint32_t> requestAt{0}, announcement{0};
std::atomic<uint32_t> announcementAt{0};
std::atomic<unsigned> publishedFrames{0}, captureMs{0}, encodeMs{0};
Reading scene{0, -1, 0};
struct Detection
{
  uint32_t at = 0;
  unsigned count = 0;
  int focus = -1;
  moonVision::Box boxes[MaxBoxes]{};
  Patch patch;
} detection;
struct Snapshot
{
  uint32_t sequence = 0, at = 0, faceAt = 0;
  unsigned width = 0, height = 0;
  size_t bytes = 0, count = 0;
  int focus = -1;
  bool trackedBox = false;
  moonVision::Box boxes[MaxBoxes]{};
} current;

esp_err_t servePage(httpd_req_t *req)
{
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  return httpd_resp_send(req, dashboard, HTTPD_RESP_USE_STRLEN);
}

void appendTelemetry(JsonObject stats, uint32_t now)
{
  const auto live = moonLive::viewTelemetry();
  const auto vision = moonVision::viewTelemetry();
  stats["cpu0"] = live.cpu0;
  stats["cpu1"] = live.cpu1;
  stats["rssi"] = live.rssi;
  stats["heapFree"] = live.heapFree;
  stats["heapLargest"] = live.heapLargest;
  stats["psramFree"] = live.psramFree;
  stats["audioSent"] = live.audioSent;
  stats["audioReceived"] = live.audioReceived;
  stats["micDrops"] = live.micDrops;
  stats["speakerStarves"] = live.speakerStarves;
  stats["speakerDrops"] = live.speakerDrops;
  stats["body"] = live.body;
  stats["armed"] = live.armed;
  stats["blocked"] = live.blocked;
  stats["distanceCm"] = live.distanceCm;
  stats["left"] = live.left;
  stats["right"] = live.right;
  stats["motorResult"] = live.motorResult;
  stats["lastMoveResult"] = live.lastMoveResult;
  stats["cameraFrames"] = vision.cameraFrames;
  stats["trackedFrames"] = vision.trackedFrames;
  stats["detectMs"] = vision.detectMs;
  stats["expressionAgeMs"] = vision.expressionAgeMs;
  stats["jpegMs"] = encodeMs.load();
  stats["detector"] = moonLive::usePicoFaceDetector() ? "ESPDet Pico 224" : "MSRMNP S8 V1";
  stats["emotionClient"] = moonEmotion::clientActive(now);
  stats["weatherLink"] = true;
  if (const uint32_t id = moonEmotion::pendingSearch())
    stats["searchPending"] = id;
}

esp_err_t serveScene(httpd_req_t *req)
{
  const uint32_t now = millis();
  char query[40], previous[16];
  uint32_t after = 0;
  bool telemetry = false;
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK)
  {
    if (httpd_query_key_value(query, "after", previous, sizeof(previous)) == ESP_OK)
      after = strtoul(previous, nullptr, 10);
    if (httpd_query_key_value(query, "stats", previous, sizeof(previous)) == ESP_OK)
      telemetry = strcmp(previous, "1") == 0;
  }

  requestAt = now;
  if (xSemaphoreTake(sceneLock, 0) != pdTRUE)
  {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "Scene busy");
  }
  const Reading reading = scene;
  const Snapshot frame = current;
  const size_t bytes = after != frame.sequence ? frame.bytes : 0;
  if (bytes)
    memcpy(sending + PayloadPrefix, latest, bytes);
  xSemaphoreGive(sceneLock);

  JsonDocument doc;
  const bool camera = cameraActive.load();
  const bool detect = camera && moonVision::detecting();
  doc["camera"] = camera;
  doc["voice"] = moonLive::viewState();
  doc["detecting"] = detect;
  doc["faces"] = detect ? reading.faces : 0;
  doc["uptimeMs"] = now;
  doc["detections"] = moonVision::processedFrames();
  doc["remoteEmotion"] = moonEmotion::enabled();
  if (detect && reading.emotion >= 0 && reading.emotion < int(sizeof(Labels) / sizeof(Labels[0])))
  {
    doc["emotion"] = Labels[reading.emotion];
    doc["confidence"] = reading.confidence;
    if (reading.localScores && !moonEmotion::enabled())
    {
      doc["ferMs"] = reading.inferenceMs;
      auto scores = doc["probabilities"].to<JsonArray>();
      for (float probability : reading.probabilities)
        scores.add(static_cast<unsigned>(std::round(probability * 10000)));
    }
  }
  doc["frameAgeMs"] = frame.sequence ? millis() - frame.at : 0;
  doc["frame"] = frame.sequence;
  doc["width"] = frame.width;
  doc["height"] = frame.height;
  if (bytes)
  {
    doc["focus"] = detect ? frame.focus : -1;
    if (detect && frame.trackedBox)
      doc["trackedBox"] = true;
    if (detect && frame.faceAt)
      doc["faceAgeMs"] = frame.at - frame.faceAt;
    auto boxes = doc["boxes"].to<JsonArray>();
    for (size_t i = 0; detect && i < frame.count; ++i)
    {
      auto box = boxes.add<JsonArray>();
      box.add(frame.boxes[i].left);
      box.add(frame.boxes[i].top);
      box.add(frame.boxes[i].right);
      box.add(frame.boxes[i].bottom);
    }
  }
  const uint32_t event = announcement.load();
  if (event)
  {
    doc["event"]["id"] = event >> 16;
    doc["event"]["people"] = (event >> 8) & 255;
    doc["event"]["kind"] = event & 255;
    doc["event"]["ageMs"] = millis() - announcementAt.load();
  }
  if (telemetry)
    appendTelemetry(doc["telemetry"].to<JsonObject>(), now);
  const size_t length = serializeJson(doc, reinterpret_cast<char *>(sending + 2), JsonCapacity);
  if (doc.overflowed() || length >= JsonCapacity)
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Scene unavailable");

  sending[0] = uint8_t(length & 255);
  sending[1] = uint8_t(length >> 8);
  if (bytes)
    memmove(sending + 2 + length, sending + PayloadPrefix, bytes);
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(sending), 2 + length + bytes);
}

struct JpegOutput { size_t used = 0; bool overflow = false; };

size_t writeJpeg(void *context, size_t, const void *data, size_t size)
{
  auto &output = *static_cast<JpegOutput *>(context);
  if (output.overflow || size > JpegCapacity - output.used)
  {
    output.overflow = true;
    return 0;
  }
  memcpy(working + output.used, data, size);
  output.used += size;
  return size;
}

bool wantsPreview(uint32_t now)
{
  const auto last = requestAt.load();
  return available && cameraActive && last && now - last < InterestMs && moonLive::previewIdle();
}

size_t encodePreview(camera_fb_t &frame, jpeg_enc_handle_t &encoder, bool &fastEncoder)
{
  if (fastEncoder && !encoder)
  {
    jpeg_enc_config_t config = DEFAULT_JPEG_ENC_CONFIG();
    config.width = frame.width;
    config.height = frame.height;
    config.src_type = JPEG_PIXEL_FORMAT_RGB565_BE;
    config.quality = 68;
    fastEncoder = jpeg_enc_open(&config, &encoder) == JPEG_ERR_OK;
    if (!fastEncoder)
      Serial.println("[PREVIEW] optimized JPEG unavailable");
  }
  if (fastEncoder)
  {
    int bytes = 0;
    if (jpeg_enc_process(encoder, frame.buf, frame.len, working, JpegCapacity, &bytes) == JPEG_ERR_OK &&
        bytes > 0 && size_t(bytes) <= JpegCapacity)
      return size_t(bytes);
  }

  JpegOutput output;
  return fmt2jpg_cb(frame.buf, frame.len, frame.width, frame.height, frame.format, 68, writeJpeg, &output) &&
      !output.overflow ? output.used : 0;
}

void previewTask(void *buffer)
{
  auto *pixels = static_cast<uint16_t *>(buffer);
  jpeg_enc_handle_t encoder = nullptr;
  bool fastEncoder = true;
  uint32_t lastCapture = 0;
  uint32_t trackAt = 0;
  moonVision::Box tracked{};
  for (;;)
  {
    if (captureProbe.exchange(false) && cameraActive && moonLive::cameraOnlyMode())
    {
      const uint32_t started = millis();
      unsigned captured = 0, missed = 0;
      uint32_t firstFrameAt = 0, lastFrameAt = 0;
      while (moonLive::cameraOnlyMode() && cameraActive && millis() - started < 4000)
      {
        camera_fb_t frame{};
        if (moonVision::captureUpright(frame, pixels, false))
        {
          lastFrameAt = moonVision::frameTime(frame);
          if (!captured)
            firstFrameAt = lastFrameAt;
          ++captured;
        }
        else
        {
          ++missed;
          vTaskDelay(pdMS_TO_TICKS(10));
        }
      }
      lastCapture = millis();
      Serial.printf("[CAM PROBE] frames=%u missed=%u elapsed_ms=%lu frame_span_ms=%lu\n",
                    captured, missed, static_cast<unsigned long>(lastCapture - started),
                    static_cast<unsigned long>(lastFrameAt - firstFrameAt));
      continue;
    }
    const uint32_t now = millis();
    const uint32_t interval = moonVision::detecting() ? PreviewIntervalMs : CameraOnlyIntervalMs;
    if (now - lastCapture < interval || !wantsPreview(now))
    {
      vTaskDelay(pdMS_TO_TICKS(25));
      continue;
    }

    camera_fb_t frame{};
    if (!moonVision::captureUpright(frame, pixels, false))
    {
      vTaskDelay(pdMS_TO_TICKS(25));
      continue;
    }
    lastCapture = now;
    const uint32_t captured = millis();
    captureMs = captured - now;
    if (!wantsPreview(captured))
      continue;

    Detection overlay;
    if (moonVision::detecting() && xSemaphoreTake(sceneLock, 0) == pdTRUE)
    {
      overlay = detection;
      xSemaphoreGive(sceneLock);
    }
    const uint32_t frameAt = moonVision::frameTime(frame);
    const bool fresh = overlay.at && frameAt - overlay.at <= MaxBoxAgeMs;
    bool trackedBox = false;
    if (fresh && overlay.focus >= 0)
    {
      if (trackAt != overlay.at)
      {
        trackAt = overlay.at;
        tracked = overlay.boxes[overlay.focus];
      }
      trackedBox = followPatch(frame.buf, frame.width, frame.height, overlay.patch, tracked, 48);
      if (trackedBox)
        overlay.boxes[overlay.focus] = tracked;
    }
    const uint32_t jpegStarted = millis();
    if (!wantsPreview(jpegStarted))
      continue;
    const size_t bytes = encodePreview(frame, encoder, fastEncoder);
    encodeMs = millis() - jpegStarted;
    if (!bytes || !wantsPreview(millis()) ||
        xSemaphoreTake(sceneLock, 0) != pdTRUE)
      continue;

    auto *older = latest;
    latest = working;
    working = older;
    if (++current.sequence == 0)
      ++current.sequence;
    current.at = frameAt;
    current.width = frame.width;
    current.height = frame.height;
    current.bytes = bytes;
    current.faceAt = fresh ? overlay.at : 0;
    current.count = fresh ? overlay.count : 0;
    current.focus = fresh ? overlay.focus : -1;
    current.trackedBox = trackedBox;
    if (current.count)
      memcpy(current.boxes, overlay.boxes, current.count * sizeof(moonVision::Box));
    publishedFrames = current.sequence;
    xSemaphoreGive(sceneLock);
  }
}
}

bool start()
{
  auto *buffers = static_cast<uint8_t *>(ps_malloc(3 * JpegCapacity + PayloadPrefix));
  auto *pixels = static_cast<uint16_t *>(heap_caps_aligned_alloc(16, moonVision::QvgaPixels * sizeof(uint16_t),
                                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  sceneLock = xSemaphoreCreateMutex();
  if (buffers && pixels && sceneLock)
  {
    working = buffers;
    latest = buffers + JpegCapacity;
    sending = buffers + 2 * JpegCapacity;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = Port;
    config.core_id = 1;
    config.task_priority = 1;
    config.stack_size = 6144;
    config.max_open_sockets = 4;
    config.max_uri_handlers = 7;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = config.send_wait_timeout = 2;
    const httpd_uri_t page = { .uri = "/", .method = HTTP_GET, .handler = servePage, .user_ctx = nullptr };
    const httpd_uri_t data = { .uri = "/api/view", .method = HTTP_GET, .handler = serveScene, .user_ctx = nullptr };
    if (httpd_start(&server, &config) == ESP_OK && httpd_register_uri_handler(server, &page) == ESP_OK &&
        httpd_register_uri_handler(server, &data) == ESP_OK && moonEmotion::registerHandlers(server) &&
        xTaskCreatePinnedToCoreWithCaps(previewTask, "moon-preview", 6144, pixels, tskIDLE_PRIORITY + 1, nullptr, 0,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
    {
      available = true;
      return true;
    }
    if (server)
      httpd_stop(server);
  }
  if (sceneLock)
    vSemaphoreDelete(sceneLock);
  free(pixels);
  free(buffers);
  return false;
}

void printAddress()
{
  if (available && WiFi.status() == WL_CONNECTED)
    Serial.printf("[VIEW] http://%s:%u/\n", WiFi.localIP().toString().c_str(), static_cast<unsigned>(Port));
}

void logStatus()
{
  Serial.printf("[PREVIEW] frames=%u capture_ms=%u jpeg_ms=%u\n", publishedFrames.load(), captureMs.load(), encodeMs.load());
}

void requestCaptureProbe()
{
  captureProbe = true;
}

void setCameraActive(bool active)
{
  cameraActive = active;
}

void observe(Reading reading, const moonVision::Box *boxes, int focus, const camera_fb_t &frame)
{
  if (!available)
    return;
  Patch patch;
  const auto last = requestAt.load();
  if (focus >= 0 && last && millis() - last < InterestMs)
    patch = samplePatch(frame.buf, frame.width, boxes[focus]);
  if (xSemaphoreTake(sceneLock, 0) == pdTRUE)
  {
    scene = reading;
    detection.at = moonVision::frameTime(frame);
    detection.count = reading.faces;
    detection.focus = focus;
    detection.patch = patch;
    memcpy(detection.boxes, boxes, detection.count * sizeof(moonVision::Box));
    xSemaphoreGive(sceneLock);
  }
}

void announce(moonVision::Prompt prompt, uint8_t faces)
{
  auto sequence = (announcement.load() >> 16) + 1;
  if (sequence > 0xffff)
    sequence = 1;
  announcementAt = millis();
  announcement = (sequence << 16) | (uint32_t(faces) << 8) | static_cast<uint8_t>(prompt);
}
}
