#include "emotion_link.h"
#include "camera_vision.h"

#include <Arduino.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstring>

namespace moonEmotion
{
namespace
{
constexpr uint32_t SampleLifetimeMs = 3000;
constexpr size_t KeyLength = 32;
SemaphoreHandle_t lock = nullptr;
char token[KeyLength + 1]{};
std::atomic<bool> paired{false};
std::atomic<uint32_t> requestAt{0};
uint8_t *crop = nullptr, *answer = nullptr;
struct Sample { uint32_t id, track, at; } latest{}, history[4]{};
uint32_t nextId = 0, acceptedId = 0;
WeatherSample weather{};
uint32_t weatherReceivedAt = 0;
std::atomic<uint32_t> searchPending{0};
uint32_t searchResultId = 0;
char searchQuery[321]{};
char searchEvidence[SearchEvidenceBytes + 1]{};

void putId(uint8_t *out, uint32_t id)
{
  for (unsigned i = 0; i < 4; ++i)
    out[i] = static_cast<uint8_t>(id >> (8 * i));
}

uint32_t readId(const uint8_t *data)
{
  uint32_t id = 0;
  for (unsigned i = 0; i < 4; ++i)
    id |= uint32_t(data[i]) << (8 * i);
  return id;
}

bool authorized(httpd_req_t *req)
{
  char supplied[KeyLength + 1]{};
  if (!lock || !paired || httpd_req_get_hdr_value_str(req, "X-Moon-Emotion-Key", supplied, sizeof(supplied)) != ESP_OK ||
      strlen(supplied) != KeyLength || xSemaphoreTake(lock, pdMS_TO_TICKS(10)) != pdTRUE)
    return false;
  unsigned difference = 0;
  for (size_t i = 0; i < KeyLength; ++i)
    difference |= uint8_t(supplied[i]) ^ uint8_t(token[i]);
  xSemaphoreGive(lock);
  return difference == 0;
}

esp_err_t unauthorized(httpd_req_t *req)
{
  httpd_resp_set_status(req, "401 Unauthorized");
  return httpd_resp_send(req, nullptr, 0);
}

esp_err_t noSample(httpd_req_t *req)
{
  httpd_resp_set_status(req, "204 No Content");
  return httpd_resp_send(req, nullptr, 0);
}

esp_err_t getCrop(httpd_req_t *req)
{
  if (!authorized(req))
    return unauthorized(req);
  char query[32], value[16];
  uint32_t after = 0;
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
      httpd_query_key_value(query, "after", value, sizeof(value)) == ESP_OK)
    after = strtoul(value, nullptr, 10);
  const uint32_t now = millis();
  requestAt = now;
  if (xSemaphoreTake(lock, pdMS_TO_TICKS(10)) != pdTRUE)
    return noSample(req);
  const bool fresh = latest.id && latest.id != after && now - latest.at <= SampleLifetimeMs;
  if (fresh)
  {
    putId(answer, latest.id);
    memcpy(answer + 4, crop, Pixels);
  }
  xSemaphoreGive(lock);
  if (!fresh)
    return noSample(req);
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(answer), Pixels + 4);
}

esp_err_t postResult(httpd_req_t *req)
{
  if (!authorized(req))
    return unauthorized(req);
  uint8_t body[7]{};
  if (req->content_len != sizeof(body))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid expression result");
  size_t received = 0;
  while (received < sizeof(body))
  {
    const int bytes = httpd_req_recv(req, reinterpret_cast<char *>(body) + received, sizeof(body) - received);
    if (bytes <= 0)
      return ESP_FAIL;
    received += bytes;
  }
  if (body[4] >= 7 || body[5] > 100 || body[6] > 100)
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid expression values");
  const uint32_t id = readId(body), now = millis();
  Sample sample{};
  if (xSemaphoreTake(lock, pdMS_TO_TICKS(10)) == pdTRUE)
  {
    const auto candidate = history[id % 4];
    if (paired && id && int32_t(id - acceptedId) > 0 && candidate.id == id && now - candidate.at <= SampleLifetimeMs)
    {
      acceptedId = id;
      sample = candidate;
    }
    xSemaphoreGive(lock);
  }
  if (sample.id)
    moonVision::submitRemoteExpression(sample.at, sample.track, body[4], body[5], body[6]);
  return noSample(req);
}

esp_err_t postWeather(httpd_req_t *req)
{
  if (!authorized(req))
    return unauthorized(req);
  uint8_t body[8]{};
  if (req->content_len != sizeof(body))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid weather payload");
  for (size_t received = 0; received < sizeof(body);)
  {
    const int bytes = httpd_req_recv(req, reinterpret_cast<char *>(body) + received, sizeof(body) - received);
    if (bytes <= 0)
      return ESP_FAIL;
    received += bytes;
  }
  const WeatherSample reading{readId(body), int16_t(uint16_t(body[4]) | (uint16_t(body[5]) << 8)), body[6], body[7]};
  if (!reading.observedAt || reading.temperatureTenths < -600 || reading.temperatureTenths > 650 ||
      reading.code > 99 || reading.humidity > 100)
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid weather values");
  if (xSemaphoreTake(lock, pdMS_TO_TICKS(10)) != pdTRUE)
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Weather busy");
  if (paired && reading.observedAt >= weather.observedAt)
  {
    weather = reading;
    weatherReceivedAt = millis();
  }
  xSemaphoreGive(lock);
  return noSample(req);
}

esp_err_t getSearch(httpd_req_t *req)
{
  if (!authorized(req))
    return unauthorized(req);
  uint8_t body[4 + sizeof(searchQuery)];
  size_t size = 0;
  if (xSemaphoreTake(lock, pdMS_TO_TICKS(10)) == pdTRUE)
  {
    if (const uint32_t id = searchPending.load())
    {
      putId(body, id);
      const size_t length = strlen(searchQuery);
      memcpy(body + 4, searchQuery, length);
      size = 4 + length;
    }
    xSemaphoreGive(lock);
  }
  if (!size)
    return noSample(req);
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(body), size);
}

esp_err_t postSearch(httpd_req_t *req)
{
  if (!authorized(req))
    return unauthorized(req);
  uint8_t body[4 + SearchEvidenceBytes];
  const size_t size = req->content_len;
  if (size < 4 || size > sizeof(body))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid search payload");
  for (size_t received = 0; received < size;)
  {
    const int count = httpd_req_recv(req, reinterpret_cast<char *>(body) + received, size - received);
    if (count <= 0)
      return ESP_FAIL;
    received += count;
  }
  const uint32_t id = readId(body);
  bool accepted = false;
  if (xSemaphoreTake(lock, pdMS_TO_TICKS(10)) == pdTRUE)
  {
    if (paired && id && searchPending == id)
    {
      memcpy(searchEvidence, body + 4, size - 4);
      searchEvidence[size - 4] = 0;
      searchResultId = id;
      searchPending = 0;
      accepted = true;
    }
    xSemaphoreGive(lock);
  }
  if (accepted)
    return noSample(req);
  httpd_resp_set_status(req, "409 Conflict");
  return httpd_resp_send(req, nullptr, 0);
}
}

bool registerHandlers(httpd_handle_t server)
{
  if (!lock)
    lock = xSemaphoreCreateMutex();
  crop = static_cast<uint8_t *>(ps_malloc(Pixels + 4 + Pixels));
  if (!lock || !crop)
    return false;
  answer = crop + Pixels;
  const httpd_uri_t get = {.uri = "/api/emotion", .method = HTTP_GET, .handler = getCrop, .user_ctx = nullptr};
  const httpd_uri_t post = {.uri = "/api/emotion", .method = HTTP_POST, .handler = postResult, .user_ctx = nullptr};
  const httpd_uri_t forecast = {.uri = "/api/weather", .method = HTTP_POST, .handler = postWeather, .user_ctx = nullptr};
  const httpd_uri_t search = {.uri = "/api/search", .method = HTTP_GET, .handler = getSearch, .user_ctx = nullptr};
  const httpd_uri_t evidence = {.uri = "/api/search", .method = HTTP_POST, .handler = postSearch, .user_ctx = nullptr};
  return httpd_register_uri_handler(server, &get) == ESP_OK && httpd_register_uri_handler(server, &post) == ESP_OK &&
         httpd_register_uri_handler(server, &forecast) == ESP_OK && httpd_register_uri_handler(server, &search) == ESP_OK &&
         httpd_register_uri_handler(server, &evidence) == ESP_OK;
}

bool setKey(const char *key)
{
  const size_t length = strlen(key);
  if (length && (length != KeyLength || strspn(key, "0123456789abcdef") != KeyLength))
    return false;
  if (lock && xSemaphoreTake(lock, pdMS_TO_TICKS(30)) != pdTRUE)
    return false;
  memcpy(token, key, length + 1);
  latest = {};
  memset(history, 0, sizeof(history));
  requestAt = 0;
  weather = {};
  weatherReceivedAt = 0;
  searchPending = 0;
  searchResultId = 0;
  paired = length != 0;
  if (lock)
    xSemaphoreGive(lock);
  return true;
}

bool readWeather(WeatherSample &sample)
{
  if (!lock || !paired || xSemaphoreTake(lock, pdMS_TO_TICKS(10)) != pdTRUE)
    return false;
  const bool fresh = weather.observedAt && millis() - weatherReceivedAt <= 420000;
  if (fresh)
    sample = weather;
  xSemaphoreGive(lock);
  return fresh;
}

uint32_t beginSearch(const char *query)
{
  const size_t length = strlen(query);
  if (!length || length >= sizeof(searchQuery) || !lock || !paired ||
      xSemaphoreTake(lock, 0) != pdTRUE)
    return 0;
  uint32_t id = 0;
  if (paired && !searchPending && !searchResultId)
  {
    id = esp_random();
    if (!id)
      id = 1;
    memcpy(searchQuery, query, length + 1);
    searchPending = id;
  }
  xSemaphoreGive(lock);
  return id;
}

uint32_t pendingSearch()
{
  return searchPending.load();
}

bool takeSearch(uint32_t id, char (&evidence)[SearchEvidenceBytes + 1])
{
  if (searchPending || xSemaphoreTake(lock, 0) != pdTRUE)
    return false;
  const bool available = searchResultId == id;
  if (available)
  {
    memcpy(evidence, searchEvidence, sizeof(searchEvidence));
    searchResultId = 0;
  }
  xSemaphoreGive(lock);
  return available;
}

void cancelSearch(uint32_t id)
{
  if (!id || xSemaphoreTake(lock, pdMS_TO_TICKS(10)) != pdTRUE)
    return;
  if (searchPending == id)
    searchPending = 0;
  if (searchResultId == id)
    searchResultId = 0;
  xSemaphoreGive(lock);
}

bool enabled()
{
  return paired.load();
}

bool clientActive(uint32_t now)
{
  const auto last = requestAt.load();
  return paired && last && now - last <= SampleLifetimeMs;
}

bool publish(const uint8_t *pixels, uint32_t track, uint32_t at)
{
  if (!crop || !clientActive(millis()) || xSemaphoreTake(lock, 0) != pdTRUE)
    return false;
  if (++nextId == 0)
    ++nextId;
  latest = {nextId, track, at};
  history[nextId % 4] = latest;
  memcpy(crop, pixels, Pixels);
  xSemaphoreGive(lock);
  return true;
}
}
