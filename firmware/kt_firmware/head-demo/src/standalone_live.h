#pragma once

#ifdef MOON_STANDALONE
#include <Arduino.h>
#include <freertos/stream_buffer.h>

namespace moonLive
{
void begin(StreamBufferHandle_t speaker, const char *ssid, const char *password);
void display();
void mic(const int16_t *samples, size_t count, bool playing);
bool allowPlayback();
void speakerPlayed();
#ifdef MOON_VISION
struct ViewTelemetry
{
  int cpu0 = -1, cpu1 = -1, rssi = 0;
  unsigned heapFree = 0, heapLargest = 0, psramFree = 0;
  unsigned audioSent = 0, audioReceived = 0, micDrops = 0, speakerStarves = 0, speakerDrops = 0;
  bool body = false, armed = false, blocked = false;
  float distanceCm = -1;
  int left = 0, right = 0;
  const char *motorResult = "idle";
  const char *lastMoveResult = "none";
};

ViewTelemetry viewTelemetry();
bool visionIdle();
bool previewIdle();
bool cameraOnlyMode();
bool squareCameraTest();
bool usePicoFaceDetector();
const char *viewState();
#endif
}
#endif
