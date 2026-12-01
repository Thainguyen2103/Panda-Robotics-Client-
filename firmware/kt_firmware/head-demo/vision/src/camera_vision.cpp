#include "camera_vision.h"
#include "emotion_link.h"
#include "frame_orientation.h"
#include "preview_tracking.h"
#include "standalone_live.h"
#include "vision_view.h"

#include <Arduino.h>
#include <esp_camera.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/idf_additions.h>
#include <dl_model_base.hpp>
#include <human_face_detect.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

extern const uint8_t ferData[] asm("_binary_moon_fer_espdl_start");

namespace moonVision
{
namespace
{
std::atomic<QueueHandle_t> scenes{nullptr};
std::atomic<bool> active{true}, classifierReady{false};
std::atomic<bool> detectionEnabled{true};
std::atomic<unsigned> faceCount{0}, frames{0}, missedFrames{0}, detectMs{0}, emotionMs{0}, happyPercent{0};
std::atomic<uint32_t> faceCountAt{0};
std::atomic<unsigned> captureWaitMs{0}, sourceAgeMs{0}, expressionRuns{0};
std::atomic<unsigned> remoteCrops{0}, remoteAgeMs{0};
std::atomic<unsigned> trackedFrames{0}, trackingMisses{0};
std::atomic<uint32_t> gazePosition{0}, gazeAt{0};
std::atomic<Emotion> mirroredEmotion{Emotion::Unknown};
std::atomic<uint32_t> mirroredAt{0};
SemaphoreHandle_t captureLock = nullptr;
SemaphoreHandle_t snapshotLock = nullptr;
std::atomic<bool> samplerReady{false};
std::atomic<unsigned> sampledFrames{0};
camera_fb_t latestFrame{};
uint8_t *snapshotPixels = nullptr;
uint16_t *uprightPixels = nullptr;

struct Expression { int label = -1; unsigned confidence = 0; float happy = 0; float probabilities[8]{}; uint32_t inferenceMs = 0; };
struct ExpressionSample { uint32_t at, track; uint8_t pixels[64 * 64]; };
struct ExpressionResult { uint32_t at = 0, track = 0, finished = 0; Expression expression; };
ExpressionSample *expressionSample = nullptr;
QueueHandle_t expressionResults = nullptr;
TaskHandle_t expressionWorker = nullptr;
std::atomic<bool> expressionBusy{false};

constexpr uint32_t RemoteCropIntervalMs = 240;
constexpr uint32_t RemoteResultMaxAgeMs = 1100;
constexpr uint32_t TrackIntervalMs = 120;
struct FaceFocus
{
  Box box{};
  moonView::Patch patch;
  uint32_t track = 0, at = 0, frameAt = 0;
  int width = 0, height = 0;
  uint8_t faces = 0;
};
SemaphoreHandle_t focusLock = nullptr;
FaceFocus faceFocus;
ExpressionResult remoteResult;

FaceFocus currentFocus()
{
  if (!focusLock)
    return {};
  xSemaphoreTake(focusLock, portMAX_DELAY);
  const auto focus = faceFocus;
  xSemaphoreGive(focusLock);
  return focus;
}

void mirrorExpression(const Expression &expression, uint32_t now)
{
  mirroredAt = now;
  mirroredEmotion = expression.confidence >= ExpressionConfidence ? emotionFromLabel(expression.label) : Emotion::Unknown;
  happyPercent = static_cast<unsigned>(100 * expression.happy);
}

Expression updateFocus(FaceFocus focus, QueueHandle_t queue, bool remote)
{
  if (!focusLock)
    return {};
  xSemaphoreTake(focusLock, portMAX_DELAY);
  if (!detecting())
  {
    xSemaphoreGive(focusLock);
    return {};
  }
  if (faceFocus.track != focus.track)
  {
    remoteResult = {};
    if (remote)
    {
      mirrorExpression({}, focus.at);
      const Observation scene{focus.at, focus.track, focus.faces, Emotion::Unknown, 0, false};
      xQueueOverwrite(queue, &scene);
    }
  }
  else if (focus.track && faceFocus.width == focus.width && faceFocus.height == focus.height &&
           int32_t(faceFocus.frameAt - focus.frameAt) > 0 && overlapsFace(faceFocus.box, focus.box))
  {
    focus.box = faceFocus.box;
    focus.frameAt = faceFocus.frameAt;
  }
  faceFocus = focus;
  if (focus.track)
  {
    gazePosition = packGaze(gazeFor(focus.box, focus.width, focus.height));
    gazeAt = focus.at;
  }
  const Expression expression = remoteResult.track && millis() - remoteResult.finished <= ExpressionLifetimeMs ?
      remoteResult.expression : Expression{};
  xSemaphoreGive(focusLock);
  return expression;
}

void clearFocus()
{
  if (focusLock)
  {
    xSemaphoreTake(focusLock, portMAX_DELAY);
    faceFocus = {};
    remoteResult = {};
    xSemaphoreGive(focusLock);
  }
  mirrorExpression({}, millis());
}

int grayAt(const camera_fb_t &frame, int x, int y)
{
  const uint8_t *p = frame.buf + 2 * (y * frame.width + x);
  const uint16_t rgb = (p[0] << 8) | p[1];
  return (77 * ((rgb >> 11) * 255 / 31) + 150 * (((rgb >> 5) & 63) * 255 / 63) +
          29 * ((rgb & 31) * 255 / 31) + 128) >> 8;
}

bool cropFace(const camera_fb_t &frame, Box box, uint8_t *pixels, int side = 64)
{
  const int width = box.right - box.left + 1, height = box.bottom - box.top + 1;
  if (width < 24 || height < 24)
    return false;
  const int extent = std::max(width, height) * 124 / 100;
  const int left = box.left + (width - extent) / 2, top = box.top + (height - extent) / 2;
  const int maxX = static_cast<int>(frame.width) - 1, maxY = static_cast<int>(frame.height) - 1;
  for (int y = 0; y < side; ++y)
  {
    const float row = std::clamp(top + (y + .5f) * extent / side - .5f, 0.f, float(maxY));
    const int y0 = static_cast<int>(row), y1 = std::min(y0 + 1, maxY);
    const float ry = row - y0;
    for (int x = 0; x < side; ++x)
    {
      const float column = std::clamp(left + (x + .5f) * extent / side - .5f, 0.f, float(maxX));
      const int x0 = static_cast<int>(column), x1 = std::min(x0 + 1, maxX);
      const float rx = column - x0;
      const float above = grayAt(frame, x0, y0) * (1 - rx) + grayAt(frame, x1, y0) * rx;
      const float below = grayAt(frame, x0, y1) * (1 - rx) + grayAt(frame, x1, y1) * rx;
      pixels[y * side + x] = static_cast<uint8_t>(std::floor(above * (1 - ry) + below * ry + .5f));
    }
  }
  return true;
}

template <typename T>
void prepareInput(dl::TensorBase &input, const uint8_t *gray, bool normalized)
{
  auto *pixels = input.get_element_ptr<T>();
  const float scale = std::ldexp(1.f, -static_cast<int>(input.exponent));
  for (int i = 0; i < 64 * 64; ++i)
  {
    const float value = normalized ? gray[i] / 127.5f - 1 : gray[i];
    const int quantized = static_cast<int>(std::floor(value * scale + .5f));
    pixels[i] = static_cast<T>(std::clamp(quantized, int(std::numeric_limits<T>::min()),
                                                  int(std::numeric_limits<T>::max())));
  }
}

template <typename T> Expression expressionScore(dl::TensorBase &output)
{
  const auto *logits = output.get_element_ptr<T>();
  const auto *top = std::max_element(logits, logits + 8);
  const float scale = std::ldexp(1.f, static_cast<int>(output.exponent));
  Expression result;
  result.label = int(top - logits);
  float sum = 0;
  for (int i = 0; i < 8; ++i)
  {
    result.probabilities[i] = std::exp((logits[i] - *top) * scale);
    sum += result.probabilities[i];
  }
  for (float &probability : result.probabilities)
    probability /= sum;
  result.confidence = unsigned(100 * result.probabilities[result.label]);
  result.happy = result.probabilities[1];
  return result;
}

// Verify both execution modes on the same input before enabling dual-core FER.
dl::runtime_mode_t selectFerRuntime(dl::Model &model, dl::TensorBase &input,
                                  dl::TensorBase &output, bool normalized)
{
  uint8_t gray[64 * 64];
  for (size_t i = 0; i < sizeof(gray); ++i)
    gray[i] = static_cast<uint8_t>((i * 17 + (i / 64) * 13) & 255);
  const auto run = [&](dl::runtime_mode_t mode) {
    if (input.dtype == dl::DATA_TYPE_INT8)
      prepareInput<int8_t>(input, gray, normalized);
    else
      prepareInput<int16_t>(input, gray, normalized);
    const uint32_t start = millis();
    model.run(mode);
    return millis() - start;
  };
  const size_t bytes = output.dtype == dl::DATA_TYPE_INT8 ? 8 : 16;
  const void *outputData = output.dtype == dl::DATA_TYPE_INT8 ?
      static_cast<const void *>(output.get_element_ptr<int8_t>()) :
      static_cast<const void *>(output.get_element_ptr<int16_t>());
  uint8_t reference[16];
  Serial.println("[VISION] FER probing single core");
  const auto singleMs = run(dl::RUNTIME_MODE_SINGLE_CORE);
  std::memcpy(reference, outputData, bytes);
  vTaskDelay(pdMS_TO_TICKS(20));
  Serial.printf("[VISION] FER probing dual core after single=%u ms\n", unsigned(singleMs));
  const auto dualMs = run(dl::RUNTIME_MODE_MULTI_CORE);
  const bool equal = std::memcmp(reference, outputData, bytes) == 0;
  const bool useDual = equal && dualMs < singleMs;
  Serial.printf("[VISION] FER runtime single_ms=%u dual_ms=%u logits_equal=%d chosen=%s\n",
                unsigned(singleMs), unsigned(dualMs), equal, useDual ? "dual" : "single");
  return useDual ? dl::RUNTIME_MODE_MULTI_CORE : dl::RUNTIME_MODE_SINGLE_CORE;
}

void runExpression(void *)
{
  while (moonEmotion::enabled())
    vTaskDelay(pdMS_TO_TICKS(500));
  dl::Model model(reinterpret_cast<const char *>(ferData), fbs::MODEL_LOCATION_IN_FLASH_RODATA, 0);
  auto *input = model.get_input();
  auto *output = model.get_output();
  const auto isInteger = [](const dl::TensorBase *tensor) {
    return tensor && (tensor->dtype == dl::DATA_TYPE_INT8 || tensor->dtype == dl::DATA_TYPE_INT16);
  };
  auto runtime = dl::RUNTIME_MODE_SINGLE_CORE;
  const bool normalized = model.get_inputs().count("signed_pixels") != 0;
  if (model.is_built() && isInteger(input) && isInteger(output) && input->size == 4096 && output->size == 8)
  {
    const auto test = model.test();
    Serial.printf("[VISION] embedded FER test=%s\n", esp_err_to_name(test));
    if (test == ESP_OK)
      runtime = selectFerRuntime(model, *input, *output, normalized);
    classifierReady = test == ESP_OK;
  }
  else
    Serial.println("[VISION] FER inputs/outputs unavailable");
  for (;;)
  {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (classifierReady && detecting() && !moonEmotion::enabled() && moonLive::visionIdle())
    {
      const auto &sample = *expressionSample;
      if (input->dtype == dl::DATA_TYPE_INT8)
        prepareInput<int8_t>(*input, sample.pixels, normalized);
      else
        prepareInput<int16_t>(*input, sample.pixels, normalized);

      const uint32_t started = millis();
      model.run(runtime);
      emotionMs = millis() - started;
      ++expressionRuns;
      auto value = output->dtype == dl::DATA_TYPE_INT8 ? expressionScore<int8_t>(*output) : expressionScore<int16_t>(*output);
      value.inferenceMs = emotionMs.load();
      const ExpressionResult result{sample.at, sample.track, millis(), value};
      xQueueOverwrite(expressionResults, &result);
    }
    expressionBusy = false;
  }
}

bool validFrame(const camera_fb_t *frame)
{
  return frame && frame->format == PIXFORMAT_RGB565 && frame->width && frame->height &&
      frame->width * frame->height <= QvgaPixels && frame->len >= frame->width * frame->height * 2;
}

void sampleCamera(void *)
{
  TickType_t previous = xTaskGetTickCount();
  for (;;)
  {
    if (active && !moonLive::cameraOnlyMode() && xSemaphoreTake(captureLock, pdMS_TO_TICKS(5)) == pdTRUE)
    {
      auto *frame = esp_camera_fb_get();
      if (validFrame(frame) && xSemaphoreTake(snapshotLock, pdMS_TO_TICKS(10)) == pdTRUE)
      {
        latestFrame = *frame;
        latestFrame.buf = snapshotPixels;
        latestFrame.len = frame->width * frame->height * 2;
        memcpy(snapshotPixels, frame->buf, latestFrame.len);
        ++sampledFrames;
        xSemaphoreGive(snapshotLock);
      }
      if (frame)
        esp_camera_fb_return(frame);
      xSemaphoreGive(captureLock);
    }
    vTaskDelayUntil(&previous, pdMS_TO_TICKS(80));
  }
}

void trackFocus(void *)
{
  auto *framePixels = static_cast<uint16_t *>(ps_malloc(QvgaPixels * sizeof(uint16_t)));
  auto *crop = static_cast<uint8_t *>(ps_malloc(moonEmotion::Pixels));
  if (!framePixels || !crop)
  {
    Serial.println("[VISION] Tracker buffers unavailable");
    free(framePixels);
    free(crop);
    vTaskDeleteWithCaps(nullptr);
    return;
  }

  uint32_t lastFrameAt = 0, lastCropAt = 0;
  TickType_t previous = xTaskGetTickCount();
  for (;;)
  {
    if (samplerReady && detecting())
    {
      const auto focus = currentFocus();
      camera_fb_t upright{};
      if (focus.track && millis() - focus.at <= GazeHoldMs && captureUpright(upright, framePixels, false) &&
          static_cast<int>(upright.width) == focus.width && static_cast<int>(upright.height) == focus.height)
      {
        const uint32_t at = frameTime(upright);
        if (at != lastFrameAt)
        {
          lastFrameAt = at;
          auto box = focus.box;
          const bool matched = moonView::followPatch(upright.buf, focus.width, focus.height, focus.patch, box, 16);
          const uint32_t now = millis();
          const bool freshDetection = now - focus.at <= RemoteCropIntervalMs;
          const bool cropReady = (matched || freshDetection) && now - lastCropAt >= RemoteCropIntervalMs &&
              moonEmotion::clientActive(now) && cropFace(upright, box, crop, moonEmotion::Side);
          xSemaphoreTake(focusLock, portMAX_DELAY);
          if (detecting() && faceFocus.track == focus.track && faceFocus.at == focus.at)
          {
            if (matched)
            {
              faceFocus.box = box;
              faceFocus.frameAt = at;
              gazePosition = packGaze(gazeFor(box, focus.width, focus.height));
              gazeAt = now;
              ++trackedFrames;
            }
            else
              ++trackingMisses;
            if (cropReady && moonEmotion::publish(crop, focus.track, at))
            {
              lastCropAt = now;
              ++remoteCrops;
            }
          }
          xSemaphoreGive(focusLock);
        }
      }
    }
    vTaskDelayUntil(&previous, pdMS_TO_TICKS(TrackIntervalMs));
  }
}

void run(void *queue)
{
  // Let Wi-Fi/TLS allocate first and preserve headroom for speaker playback.
  while (!detecting() || (millis() < 12000 && !moonLive::visionIdle()))
    vTaskDelay(pdMS_TO_TICKS(200));
  // Load the detector before starting the second ESP-DL task so the shared
  // operator registry is initialized on one core.
  const bool pico = moonLive::usePicoFaceDetector();
  HumanFaceDetect detector(pico ? HumanFaceDetect::ESPDET_PICO_224_224_FACE : HumanFaceDetect::MSRMNP_S8_V1, false);
  if (pico)
    detector.set_score_thr(.40f);
  if (!expressionSample || !expressionResults ||
      xTaskCreatePinnedToCoreWithCaps(runExpression, "moon-fer", 8192, nullptr, tskIDLE_PRIORITY + 1,
                                    &expressionWorker, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
    Serial.println("[VISION] FER task unavailable");
  Serial.printf("[VISION] detector=%s ready\n", pico ? "ESPDet Pico 224" : "MSRMNP S8");
  Box trackedFace{};
  uint32_t lastFocusAt = 0, lastDetectedFrameAt = 0, track = 0;
  uint32_t minimumRestMs = 105;
#if defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER) && !CONFIG_FREERTOS_SMP
  uint32_t loadWindowAt = millis();
  uint32_t idleAt = ulTaskGetIdleRunTimeCounterForCore(1);
#endif
  ExpressionResult cached;
  bool remoteWasEnabled = moonEmotion::enabled();
  for (;;)
  {
    const uint32_t cycleStarted = millis();
    uint32_t restMs = 75;
    if (detecting())
    {
      camera_fb_t upright{};
      const uint32_t captureStarted = millis();
      if (captureUpright(upright, uprightPixels, true))
      {
        const auto capturedAt = frameTime(upright);
        if (capturedAt == lastDetectedFrameAt)
        {
          vTaskDelay(pdMS_TO_TICKS(20));
          continue;
        }
        lastDetectedFrameAt = capturedAt;
        dl::image::img_t image{};
        image.data = upright.buf;
        image.width = upright.width;
        image.height = upright.height;
        image.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565BE;
        const uint32_t started = millis();
        captureWaitMs = started - captureStarted;
        sourceAgeMs = started - capturedAt;
        const auto &faces = detector.run(image);
        detectMs = millis() - started;
        Box boxes[moonView::MaxBoxes];
        size_t count = 0;
        const auto width = static_cast<int>(upright.width), height = static_cast<int>(upright.height);
        for (const auto &face : faces)
        {
          if (count == moonView::MaxBoxes)
            break;
          if (face.box.size() != 4)
            continue;
          const Box box{std::clamp(face.box[0], 0, width-1), std::clamp(face.box[1], 0, height-1),
                        std::clamp(face.box[2], 0, width-1), std::clamp(face.box[3], 0, height-1)};
          if (box.right > box.left && box.bottom > box.top)
            boxes[count++] = box;
        }
        const uint32_t now = millis();
        const int focus = closestFace(boxes, count, width, height);
        const bool remote = moonEmotion::enabled();
        const auto sceneQueue = static_cast<QueueHandle_t>(queue);
        if (remote != remoteWasEnabled)
        {
          clearFocus();
          lastFocusAt = 0;
          remoteWasEnabled = remote;
        }
        if (focus >= 0 && detecting())
        {
          const auto previous = currentFocus();
          const bool sameFace = previous.track == track &&
              (matchingFace(previous.box, boxes, count) == focus || matchingFace(trackedFace, boxes, count) == focus);
          if (!lastFocusAt || now - lastFocusAt > GazeHoldMs || !sameFace)
          {
            if (++track == 0)
              ++track;
          }
          trackedFace = boxes[focus];
          lastFocusAt = now;
          if (!remote && classifierReady && moonLive::visionIdle() && !expressionBusy.exchange(true))
          {
            if (cropFace(upright, trackedFace, expressionSample->pixels))
            {
              expressionSample->at = now;
              expressionSample->track = track;
              xTaskNotifyGive(expressionWorker);
            }
            else
              expressionBusy = false;
          }
        }
        faceCount = count;
        faceCountAt = now;
        ++frames;
        if (detecting())
        {
          const uint8_t people = static_cast<uint8_t>(count);
          FaceFocus next;
          next.at = now;
          next.frameAt = capturedAt;
          next.width = width;
          next.height = height;
          next.faces = people;
          if (focus >= 0)
          {
            next.box = trackedFace;
            next.track = track;
            next.patch = moonView::samplePatch(upright.buf, width, trackedFace);
          }
          auto expression = updateFocus(next, sceneQueue, remote);
          if (!remote)
          {
            ExpressionResult result;
            const bool newExpression = expressionResults && xQueueReceive(expressionResults, &result, 0) == pdTRUE &&
                focus >= 0 && result.track == track && millis() - result.at <= 6500;
            if (newExpression)
              cached = result;
            if (focus >= 0 && cached.track == track && millis() - cached.finished <= ExpressionLifetimeMs)
              expression = cached.expression;
            mirrorExpression(expression, now);
            const Observation scene{now, focus >= 0 ? track : 0, people, emotionFromLabel(expression.label),
                                    static_cast<uint8_t>(expression.confidence), newExpression};
            xQueueOverwrite(sceneQueue, &scene);
          }
          moonView::Reading reading{people, expression.label, expression.confidence};
          reading.localScores = expression.label >= 0 && !remote;
          reading.inferenceMs = expression.inferenceMs;
          std::copy_n(expression.probabilities, 8, reading.probabilities);
          moonView::observe(reading, boxes, focus, upright);
        }
        const uint32_t cycleFinished = millis();
#if defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER) && !CONFIG_FREERTOS_SMP
        const uint32_t windowMs = cycleFinished - loadWindowAt;
        if (windowMs >= 2300)
        {
          const uint32_t idle = ulTaskGetIdleRunTimeCounterForCore(1);
          const uint32_t idleUs = idle - idleAt;
          // Leave roughly 11–19% of this core available to display and audio
          // bursts and let the tracker keep updating between full detections.
          if (idleUs < windowMs * 110)
            minimumRestMs = std::min(uint32_t{390}, minimumRestMs + 25);
          else if (idleUs > windowMs * 190)
            minimumRestMs = std::max(uint32_t{75}, minimumRestMs - 10);
          loadWindowAt = cycleFinished;
          idleAt = idle;
        }
#endif
        restMs = std::max(minimumRestMs, (cycleFinished - cycleStarted) / 3);
      }
      else
        ++missedFrames;
    }
    else
      lastFocusAt = 0;
    vTaskDelay(pdMS_TO_TICKS(restMs));
  }
}
}

bool start()
{
  const auto queue = xQueueCreate(1, sizeof(Observation));
  uprightPixels = static_cast<uint16_t *>(ps_malloc(QvgaPixels * sizeof(uint16_t)));
  captureLock = xSemaphoreCreateMutex();
  if (!queue || !uprightPixels || !captureLock)
  {
    if (queue)
      vQueueDelete(queue);
    if (captureLock)
      vSemaphoreDelete(captureLock);
    free(uprightPixels);
    return false;
  }
  expressionSample = static_cast<ExpressionSample *>(ps_malloc(sizeof(ExpressionSample)));
  expressionResults = xQueueCreate(1, sizeof(ExpressionResult));
  focusLock = xSemaphoreCreateMutex();
  if (focusLock && xTaskCreatePinnedToCoreWithCaps(run, "moon-vision", 8192, queue, 1, nullptr, 1,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
  {
    scenes = queue;
    snapshotPixels = static_cast<uint8_t *>(ps_malloc(QvgaPixels * sizeof(uint16_t)));
    snapshotLock = xSemaphoreCreateMutex();
    samplerReady = snapshotPixels && snapshotLock &&
        xTaskCreatePinnedToCoreWithCaps(sampleCamera, "moon-camera", 4096, nullptr, 1, nullptr, 0,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!samplerReady)
    {
      free(snapshotPixels);
      if (snapshotLock)
        vSemaphoreDelete(snapshotLock);
    }
    if (!samplerReady ||
        xTaskCreatePinnedToCoreWithCaps(trackFocus, "moon-face-follow", 4096, nullptr, 1, nullptr, 0,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
      Serial.println("[VISION] Face tracking task unavailable");
    return true;
  }
  vQueueDelete(queue);
  vSemaphoreDelete(captureLock);
  if (expressionResults)
    vQueueDelete(expressionResults);
  free(expressionSample);
  if (focusLock)
    vSemaphoreDelete(focusLock);
  free(uprightPixels);
  return false;
}

bool captureUpright(camera_fb_t &upright, uint16_t *pixels, bool wait)
{
  const bool sampled = samplerReady && !moonLive::cameraOnlyMode();
  const auto lock = sampled ? snapshotLock : captureLock;
  if (xSemaphoreTake(lock, wait ? portMAX_DELAY : 0) != pdTRUE)
    return false;

  auto *frame = sampled ? &latestFrame : esp_camera_fb_get();
  const bool valid = validFrame(frame) && (!sampled || millis() - frameTime(*frame) <= 350);
  if (valid)
  {
    rotateClockwise(reinterpret_cast<const uint16_t *>(frame->buf), pixels, frame->width, frame->height);
    upright = *frame;
    upright.buf = reinterpret_cast<uint8_t *>(pixels);
    upright.width = frame->height;
    upright.height = frame->width;
    upright.len = upright.width * upright.height * 2;
  }
  if (!sampled && frame)
    esp_camera_fb_return(frame);
  xSemaphoreGive(lock);
  return valid;
}

uint32_t frameTime(const camera_fb_t &frame)
{
  return uint32_t(frame.timestamp.tv_sec * 1000ULL + frame.timestamp.tv_usec / 1000);
}

unsigned processedFrames()
{
  return frames.load();
}

uint8_t visibleFaces(uint32_t now)
{
  return detecting() && now - faceCountAt.load() <= GazeHoldMs ? static_cast<uint8_t>(faceCount.load()) : 0;
}

ViewTelemetry viewTelemetry()
{
  return {sampledFrames.load(), trackedFrames.load(), detectMs.load(), remoteAgeMs.load()};
}

void submitRemoteExpression(uint32_t at, uint32_t track, int label, unsigned confidence, unsigned happy)
{
  const auto queue = scenes.load();
  if (!focusLock || !queue)
    return;
  xSemaphoreTake(focusLock, portMAX_DELAY);
  const uint32_t now = millis();
  if (detecting() && moonEmotion::enabled() && faceFocus.track == track &&
      now - faceFocus.at <= GazeHoldMs && now - at <= RemoteResultMaxAgeMs)
  {
    remoteResult = {at, track, now, {label, confidence, happy / 100.f}};
    mirrorExpression(remoteResult.expression, now);
    const Observation scene{now, track, faceFocus.faces, emotionFromLabel(label), static_cast<uint8_t>(confidence), true};
    xQueueOverwrite(queue, &scene);
    remoteAgeMs = now - at;
    ++expressionRuns;
  }
  xSemaphoreGive(focusLock);
}

bool detecting()
{
  return active && detectionEnabled;
}

void setDetectionEnabled(bool enabled)
{
  detectionEnabled = enabled;
  if (!enabled)
  {
    gazePosition = 0;
    faceCount = 0;
    clearFocus();
  }
  if (const auto queue = scenes.load())
    xQueueReset(queue);
}

bool takeObservation(Observation &scene)
{
  const auto queue = scenes.load();
  return detecting() && queue && xQueueReceive(queue, &scene, 0) == pdTRUE;
}

Gaze gaze(uint32_t now)
{
  const uint32_t position = gazePosition;
  return detecting() ? readGaze(position, now - gazeAt.load()) : Gaze{};
}

Emotion displayEmotion(uint32_t now)
{
  const Emotion emotion = mirroredEmotion;
  return detecting() && now - mirroredAt.load() <= 1500 ? emotion : Emotion::Unknown;
}

void setEnabled(bool enabled)
{
  active = enabled;
  if (!enabled)
  {
    gazePosition = 0;
    clearFocus();
  }
  moonView::setCameraActive(enabled && scenes.load());
  if (const auto queue = scenes.load())
    xQueueReset(queue);
}

void logStatus()
{
  Serial.printf("[VISION STATUS] active=%d detecting=%d fer=%d frames=%u missed=%u faces=%u happy=%u "
                "detect_ms=%u fer_ms=%u capture_wait_ms=%u source_age_ms=%u fer_runs=%u camera_frames=%u fer_remote=%d "
                "remote_crops=%u remote_age_ms=%u tracked_frames=%u track_misses=%u\n",
                active.load(), detecting(), classifierReady.load(), frames.load(), missedFrames.load(),
                detecting() ? faceCount.load() : 0, detecting() ? happyPercent.load() : 0, detectMs.load(), emotionMs.load(),
                captureWaitMs.load(), sourceAgeMs.load(), expressionRuns.load(), sampledFrames.load(), moonEmotion::enabled(),
                remoteCrops.load(), remoteAgeMs.load(), trackedFrames.load(), trackingMisses.load());
  const auto target = gaze(millis());
  Serial.printf("[GAZE] tracking=%d camera_x=%d camera_y=%d expression=%d\n",
                target.tracked, target.x, target.y, static_cast<int>(displayEmotion(millis())));
}
}
