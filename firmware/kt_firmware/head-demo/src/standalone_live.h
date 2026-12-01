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
bool visionIdle();
bool previewIdle();
bool cameraOnlyMode();
bool squareCameraTest();
bool usePicoFaceDetector();
const char *viewState();
#endif
}
#endif
