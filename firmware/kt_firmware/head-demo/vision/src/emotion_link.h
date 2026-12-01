#pragma once

#include <esp_http_server.h>
#include <stddef.h>
#include <stdint.h>

namespace moonEmotion
{
constexpr size_t Side = 96;
constexpr size_t Pixels = Side * Side;
bool registerHandlers(httpd_handle_t server);
bool setKey(const char *key);
bool enabled();
bool clientActive(uint32_t now);
bool publish(const uint8_t *pixels, uint32_t track, uint32_t at);
struct WeatherSample { uint32_t observedAt; int16_t temperatureTenths; uint8_t code, humidity; };
bool readWeather(WeatherSample &sample);
constexpr size_t SearchEvidenceBytes = 1200;
uint32_t beginSearch(const char *query);
uint32_t pendingSearch();
bool takeSearch(uint32_t id, char (&evidence)[SearchEvidenceBytes + 1]);
void cancelSearch(uint32_t id);
}
