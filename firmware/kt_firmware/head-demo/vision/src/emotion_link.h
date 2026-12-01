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
}
