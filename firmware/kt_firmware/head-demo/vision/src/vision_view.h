#pragma once

#include "scene_policy.h"
#include "face_tracking.h"
#include <esp_camera.h>
#include <stddef.h>

namespace moonView
{
constexpr size_t MaxBoxes = 12;
struct Reading { unsigned faces; int emotion; unsigned confidence; float probabilities[8]{}; bool localScores = false; uint32_t inferenceMs = 0; };

bool start();
void printAddress();
void logStatus();
void requestCaptureProbe();
void setCameraActive(bool active);
void observe(Reading reading, const moonVision::Box *boxes, int focus, const camera_fb_t &frame);
void announce(moonVision::Prompt prompt, uint8_t faces);
}
