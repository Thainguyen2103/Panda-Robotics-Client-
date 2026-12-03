#pragma once

#include "scene_policy.h"
#include "face_tracking.h"
#include <esp_camera.h>

namespace moonVision
{
bool start();
constexpr size_t QvgaPixels = 320 * 240;
bool captureUpright(camera_fb_t &upright, uint16_t *pixels, bool wait);
uint32_t frameTime(const camera_fb_t &frame);
unsigned processedFrames();
uint8_t visibleFaces(uint32_t now);
struct ViewTelemetry { unsigned cameraFrames, trackedFrames, detectMs, expressionAgeMs; };
ViewTelemetry viewTelemetry();
void submitRemoteExpression(uint32_t at, uint32_t track, int label, unsigned confidence, unsigned happy);
bool detecting();
void setDetectionEnabled(bool enabled);
bool takeObservation(Observation &scene);
Gaze gaze(uint32_t now);
Emotion displayEmotion(uint32_t now);
void setEnabled(bool enabled);
void logStatus();
}
