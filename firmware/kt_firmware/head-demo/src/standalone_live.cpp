#ifdef MOON_STANDALONE
#include "standalone_live.h"
#include "standalone_motion.h"
#ifdef MOON_VISION
#include "camera_vision.h"
#include "emotion_link.h"
#include "vision_view.h"
#endif
#include "face.h"
#include "google_live_roots.h"
#include <ArduinoJson.h>
#include <Preferences.h>
#include <WebSocketsClient.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_heap_caps.h>
#if defined(MOON_VISION) && defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER) && !CONFIG_FREERTOS_SMP
#include <esp_timer.h>
#include <freertos/idf_additions.h>
#endif
#include <mbedtls/base64.h>
#include <atomic>
#include <cmath>
#include <ctime>
#include <sys/time.h>

namespace
{
constexpr char HOST[] = "generativelanguage.googleapis.com";
constexpr char PATH[] = "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
constexpr char MODEL[] = "models/gemini-3.8-live";
constexpr char PROMPT[] =
    "You are Moon the panda robot. Respond in Vietnamese unless the person clearly speaks English or Japanese. "
    "In ordinary conversation, give the direct answer in at most eight words. "
    "For 'Bạn tên gì?' answer 'Mình tên là Moon.' without adding an introduction. "
    "Use one short sentence for jokes or stories unless the user asks for more. Ask for a brief repeat if unclear. "
    "Only call move_moon once for a new clear command addressed to you. "
    "Map tiến to run, lùi to back, xoay or rẽ trái/phải to left/right, lượn trái/phải to arc_left/arc_right, "
    "quay đầu to turn_around, tiến rồi rẽ trái/phải to forward_left/forward_right, nhìn quanh to look_around, "
    "đi dạo to roam, tự khám phá xung quanh to explore, and dừng or đứng yên to stop. "
    "Questions, examples, quotes, and negated commands never move the robot. "
    "An accepted command is starting or scheduled. Do not claim completion, angles, or distance traveled. "
    "Report locked as 'Bánh đang khóa, giữ nút BOOT để mở.' Report body_unavailable as "
    "'Moon chưa nhận được tín hiệu từ bo thân.' Keep movement confirmations very short."
#ifdef MOON_VISION
    " A CAMERA_EVENT is a local camera observation. Speak just the supplied Vietnamese line verbatim. "
    "A camera event never calls a tool and a facial expression is only a visible cue."
#endif
    ;
constexpr size_t MIC_BYTES = 3200;  // 200 ms of 8 kHz PCM16
constexpr size_t MIC_QUEUE_BYTES = 64 * 1024;
constexpr size_t PRE_ROLL = 18;     // about 288 ms of local audio
constexpr size_t PLAYBACK_HIGH_WATER = 192000; // six seconds, leaves room for in-flight audio
constexpr uint32_t REPLY_TIMEOUT = 10000;
constexpr uint32_t SETUP_TIMEOUT = 10000;
constexpr size_t INPUT_JSON_BYTES = 5300;
constexpr int PLAYBACK_GAIN = 55;
constexpr uint32_t PCM_BYTES_PER_SEC = 32000;
constexpr uint32_t SPEECH_END_MS = 450;
constexpr size_t DECODE_BYTES = 65536;
constexpr uint16_t BODY_STATUS_PORT = 4210;
constexpr uint16_t BODY_CMD_PORT = 4211;
constexpr uint32_t SPEAKER_TAIL = 450;
constexpr int ARM_BUTTON = 0;

constexpr int32_t pcmMean(int32_t sum, size_t count)
{
  return sum / static_cast<int32_t>(count);
}
static_assert(pcmMean(-2048, 256) == -8, "negative microphone offsets must stay signed");

WebSocketsClient ws;
WiFiUDP body;
Preferences preferences;
StreamBufferHandle_t micBuffer = nullptr;
StreamBufferHandle_t speakerBuffer = nullptr;
uint8_t *decoded = nullptr;
int16_t *resampled = nullptr;
String keyHeader;
String resumeHandle;
String lastQuestion, lastAnswer;
String wifiSsid, wifiPassword;
struct WifiSettings
{
  char ssid[33];
  char password[65];
};
std::atomic<bool> ready{false};
std::atomic<bool> armed{false};
std::atomic<bool> capturing{false}, outputComplete{false};
std::atomic<bool> replyInProgress{false};
std::atomic<bool> playbackRunning{false};
std::atomic<bool> armRequested{false};
std::atomic<bool> exploring{false};
std::atomic<uint32_t> firstAudioAt{0}, replyBytes{0}, replyStarves{0};
std::atomic<uint32_t> lastOutputPacketAt{0};
std::atomic<uint32_t> speakerWrites{0}, speakerStarves{0};
std::atomic<uint32_t> lastSpeaker{0}, micReads{0}, micDropped{0}, speechAt{0};
#ifdef MOON_VISION
moonVision::ScenePolicy scenePolicy;
std::atomic<bool> cameraOnly{false};
enum class CameraTest : uint8_t { None, Qvga, Square };
CameraTest cameraTest = CameraTest::None;
constexpr char CameraTestKey[] = "cam-test";
constexpr char FaceDetectorKey[] = "face-detector";
bool picoFaceDetector = false;
std::atomic<uint32_t> sceneRequestedAt{0};
uint16_t cameraRequest = 0;
std::atomic<uint16_t> cameraSpeech{0};
#endif
std::atomic<int> micPeak{0};
uint32_t uploaded = 0, received = 0, droppedOutput = 0;
uint32_t nextSend = 0, buttonDown = 0;
uint32_t userAudioSentAt = 0;
uint32_t wifiRetryAt = 0;
uint32_t clockRetryAt = 0;
uint8_t *inputSamples = nullptr;
char *inputJson = nullptr;
char serialLine[224];
size_t serialLength = 0;
bool started = false, reconnect = false, buttonUsed = false;
uint32_t setupStartedAt = 0;
bool setupUsingResume = false;
bool inputOpen = false, outputSeen = false;
bool sawInput = false, toolUsed = false;
uint8_t resampleCount = 0;
int16_t resampleGroup[3];
std::atomic<const char *> status{"CHO WIFI"};
void networkTask(void *);

class AudioJsonAllocator : public ArduinoJson::Allocator
{
public:
  void *allocate(size_t size) override { return ps_malloc(size); }
  void deallocate(void *ptr) override { free(ptr); }
  void *reallocate(void *ptr, size_t size) override { return ps_realloc(ptr, size); }
};
AudioJsonAllocator jsonInPsram;

IPAddress bodyIP;
uint32_t bodyStatusAt = 0, bodyRevision = 0, motionServiceAt = 0, lastMotor = 0;
uint32_t lastBodyProbe = 0;
const char *lastMoveResult = "none";
moonDrive::BodyReading bodyReading{-1.0f, false, 0};
moonDrive::Program motion;
moonDrive::Wheels previousTarget{0, 0};
int ramp = 0;

bool due(uint32_t now, uint32_t deadline)
{
  return static_cast<int32_t>(now - deadline) >= 0;
}

bool speakerActive(uint32_t now)
{
  const uint32_t speakerAt = lastSpeaker;
  return replyInProgress || (speakerBuffer && xStreamBufferBytesAvailable(speakerBuffer)) ||
         (speakerAt && now - speakerAt < SPEAKER_TAIL);
}

bool bodyFresh(uint32_t now)
{
  return bodyIP && now - bodyStatusAt <= 2300;
}

bool decodeWifiField(const char *hex, char *output, size_t capacity)
{
  if (!strcmp(hex, "-"))
  {
    *output = 0;
    return true;
  }
  const size_t length = strlen(hex);
  if (!length || (length & 1) || length / 2 >= capacity ||
      strspn(hex, "0123456789abcdefABCDEF") != length)
    return false;
  for (size_t i = 0; i < length / 2; ++i)
  {
    const char pair[] = {hex[2 * i], hex[2 * i + 1], 0};
    output[i] = static_cast<char>(strtoul(pair, nullptr, 16));
    if (!output[i])
      return false;
  }
  output[length / 2] = 0;
  return true;
}

void motorPacket(int left, int right)
{
  if (!bodyIP || WiFi.status() != WL_CONNECTED)
    return;
  char command[24];
  const int length = snprintf(command, sizeof(command), "m %d %d\n", left, right);
  if (body.beginPacket(bodyIP, BODY_CMD_PORT))
  {
    body.write(reinterpret_cast<const uint8_t *>(command), length);
    body.endPacket();
  }
}

void stopMotion(moonDrive::Result reason = moonDrive::Result::Stopped)
{
  if (motion.active() || previousTarget.moving())
    motorPacket(0, 0);
  if (motion.active())
    motion.stop(reason);
  exploring = false;
  previousTarget = {0, 0};
  ramp = 0;
}

void updateBody(uint32_t now)
{
  // If a network call held up the loop, discard the program before queued
  // UDP packets can make pre-outage telemetry appear current again.
  if (motion.active() && now - motionServiceAt > 500)
  {
    Serial.println("[MOTOR] link_lost (service gap)");
    stopMotion(moonDrive::Result::LinkLost);
  }
  motionServiceAt = now;
  for (int packet = 0; packet < 8 && body.parsePacket(); ++packet)
  {
    char text[100];
    const int n = body.read(text, sizeof(text) - 1);
    if (n <= 0)
      continue;
    text[n] = 0;
    float cm;
    int left, right, obstacle;
    if (sscanf(text, "S %f %d %d %d", &cm, &left, &right, &obstacle) != 4)
      continue;
    if (bodyIP && body.remoteIP() != bodyIP && now - bodyStatusAt <= 2000)
      continue;
    bodyIP = body.remoteIP();
    bodyStatusAt = now;
    bodyReading = {cm, obstacle != 0, ++bodyRevision};
  }
  if (!motion.active())
  {
    // A zero-speed command switches the body from sparse discovery broadcasts
    // to frequent status replies, without moving either wheel.
    if (bodyIP && now - lastBodyProbe >= 420)
    {
      motorPacket(0, 0);
      lastBodyProbe = now;
    }
    return;
  }
  const auto target = motion.update(now, bodyReading,
      ready && armed && WiFi.status() == WL_CONNECTED && bodyIP && now - bodyStatusAt <= 650);
  if (!motion.active())
  {
    Serial.printf("[MOTOR] program %s\n", moonDrive::resultName(motion.result()));
    stopMotion();
    return;
  }
  if (!(target == previousTarget))
  {
    ramp = 0;
    lastMotor = now - 40;
    previousTarget = target;
  }
  if (now - lastMotor < 40)
    return;
  lastMotor = now;
  ramp = ramp ? min(140, ramp + 20) : 80;
  const int left = (target.left < 0 ? -1 : 1) * min(abs(target.left), ramp);
  const int right = (target.right < 0 ? -1 : 1) * min(abs(target.right), ramp);
  motorPacket(left, right);
}

const char *move(const char *action)
{
  const uint32_t now = millis();
  const auto command = moonDrive::parseAction(action);
  if (command == moonDrive::Action::Stop)
  {
    stopMotion();
    motorPacket(0, 0);
    return "stopped";
  }
  if (command == moonDrive::Action::Invalid)
    return "invalid_action";
  if (!armed)
    return "locked";
  // Live may emit a tool call before the input transcript. Require a fresh
  // locally detected, transmitted utterance and permit at most one move.
  if (toolUsed || !userAudioSentAt || now - userAudioSentAt > 10000 || !speechAt)
    return "unclear_command";
  if (!bodyIP || now - bodyStatusAt > 650)
    return "body_unavailable";
  stopMotion();
  if (!motion.start(command, bodyReading, now, esp_random() & 1))
    return "obstacle";
  motionServiceAt = now;
  exploring = motion.exploring();
  toolUsed = true;
  if (command == moonDrive::Action::Explore)
    return "explore_started_up_to_20_seconds";
  if (command == moonDrive::Action::Roam)
    return "roam_accepted_up_to_6_seconds";
  return "short_move_accepted";
}

void playAudio(const char *data)
{
  size_t bytes = 0;
  if (!data || mbedtls_base64_decode(decoded, DECODE_BYTES, &bytes,
                                   reinterpret_cast<const uint8_t *>(data), strlen(data)) != 0 ||
      bytes < 4 || bytes % 2)
    return;
  size_t samples = 0;
  for (size_t i = 0; i < bytes; i += 2)
  {
    resampleGroup[resampleCount++] = static_cast<int16_t>(decoded[i] | decoded[i + 1] << 8);
    if (resampleCount == 3)
    {
      resampled[samples++] = int32_t(resampleGroup[0]) * PLAYBACK_GAIN / 100;
      resampled[samples++] = (int32_t(resampleGroup[1]) + resampleGroup[2]) * PLAYBACK_GAIN / 200;
      resampleCount = 0;
    }
  }
  if (!samples)
    return;
  if (!outputSeen)
  {
#ifdef MOON_VISION
    const uint32_t asked = sceneRequestedAt;
    if (asked && millis() - asked < REPLY_TIMEOUT && !userAudioSentAt)
      cameraSpeech = cameraRequest;
    cameraRequest = 0;
#endif
    outputSeen = true;
    outputComplete = false;
    replyInProgress = true;
    firstAudioAt = millis();
    replyBytes = 0;
    replyStarves = speakerStarves.load();
    capturing = false;
    xStreamBufferReset(micBuffer);
    const uint32_t spokenAt = speechAt;
    if (spokenAt)
      Serial.printf("[LIVE] last speech to first audio: %lu ms\n", (unsigned long)(millis() - spokenAt));
  }
  lastSpeaker = millis();
  lastOutputPacketAt = lastSpeaker.load();
  received += samples * 2;
  replyBytes += samples * 2;
  const size_t space = xStreamBufferSpacesAvailable(speakerBuffer) & ~size_t(1);
  const auto writeBytes = min(space, samples * 2);
  if (writeBytes)
    xStreamBufferSend(speakerBuffer, resampled, writeBytes, 0);
  droppedOutput += samples * 2 - writeBytes;
}

void appendText(String &target, const char *text)
{
  if (text && target.length() < 240)
    target += String(text).substring(0, 240 - target.length());
}

void handleMessage(uint8_t *payload, size_t length)
{
  JsonDocument message(&jsonInPsram);
  if (deserializeJson(message, reinterpret_cast<char *>(payload), length))
    return;
  if (message["setupComplete"].is<JsonObject>())
  {
    setupStartedAt = 0;
    setupUsingResume = false;
    ready = true;
    status = "LIVE DANG NGHE";
    Serial.printf("[LIVE] ready, heap=%lu, largest=%zu, psram=%lu\n",
                  static_cast<unsigned long>(ESP.getFreeHeap()), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  static_cast<unsigned long>(ESP.getFreePsram()));
  }
  const auto resumption = message["sessionResumptionUpdate"].as<JsonObjectConst>();
  if (resumption["resumable"] | false)
    if (const char *handle = resumption["newHandle"]; handle && *handle)
      resumeHandle = handle;
  if (message["goAway"].is<JsonObject>())
  {
    Serial.println("[LIVE] Gemini requested session rotation");
    reconnect = true;
  }
  if (message["error"].is<JsonObject>())
    Serial.printf("[LIVE] API code %d\n", message["error"]["code"] | 0);

  const JsonObjectConst content = message["serverContent"];
  if (const char *text = content["inputTranscription"]["text"])
  {
    if (!sawInput)
    {
      lastQuestion = "";
      lastAnswer = "";
      sawInput = true;
    }
    appendText(lastQuestion, text);
  }
  appendText(lastAnswer, content["outputTranscription"]["text"]);
  for (JsonObjectConst part : content["modelTurn"]["parts"].as<JsonArrayConst>())
  {
    const char *mime = part["inlineData"]["mimeType"] | "";
    if (!strncmp(mime, "audio/pcm", 9))
      playAudio(part["inlineData"]["data"]);
  }
  const auto calls = message["toolCall"]["functionCalls"].as<JsonArrayConst>();
  if (calls.size())
  {
    JsonDocument response;
    const JsonArray results = response["toolResponse"]["functionResponses"].to<JsonArray>();
    bool stopRequested = false;
    for (JsonObjectConst call : calls)
      stopRequested |= !strcmp(call["args"]["action"] | "", "stop");
    for (JsonObjectConst call : calls)
    {
      const char *action = call["args"]["action"] | "";
      const bool isMove = !strcmp(call["name"] | "", "move_moon");
      JsonObject result = results.add<JsonObject>();
      result["id"] = call["id"];
      result["name"] = call["name"];
      lastMoveResult = !isMove ? "unknown_tool" :
          stopRequested && strcmp(action, "stop") ? "cancelled" : move(action);
      result["response"]["status"] = lastMoveResult;
      Serial.printf("[MOTOR] %s %s\n", action, lastMoveResult);
    }
    String wire;
    serializeJson(response, wire);
    ws.sendTXT(wire);
  }
  if ((content["generationComplete"] | false) || (content["turnComplete"] | false))
  {
    outputComplete = true;
    replyInProgress = false;
#ifdef MOON_VISION
    sceneRequestedAt = 0;
#endif
  }
  if (content["turnComplete"] | false)
  {
    sawInput = toolUsed = false;
    userAudioSentAt = 0;
    outputSeen = false;
    resampleCount = 0;
    Serial.printf("[LIVE] turn complete: mic=%lu bytes, speaker=%lu bytes\n",
                  (unsigned long)uploaded, (unsigned long)received);
  }
}

void sendSetup()
{
  JsonDocument message(&jsonInPsram);
  auto setup = message["setup"].to<JsonObject>();
  setup["model"] = MODEL;
  setup["generationConfig"]["responseModalities"].add("AUDIO");
  setup["generationConfig"]["speechConfig"]["voiceConfig"]["prebuiltVoiceConfig"]["voiceName"] = "Kore";
  setup["systemInstruction"]["parts"].add<JsonObject>()["text"] = PROMPT;
  setup["inputAudioTranscription"].to<JsonObject>();
  setup["outputAudioTranscription"].to<JsonObject>();
  auto resumption = setup["sessionResumption"].to<JsonObject>();
  setupUsingResume = resumeHandle.length() != 0;
  if (setupUsingResume)
    resumption["handle"] = resumeHandle;
  setup["contextWindowCompression"]["slidingWindow"].to<JsonObject>();
  setup["realtimeInputConfig"]["automaticActivityDetection"]["silenceDurationMs"] = 400;
  setup["realtimeInputConfig"]["automaticActivityDetection"]["prefixPaddingMs"] = 160;
  auto tool = setup["tools"].add<JsonObject>()["functionDeclarations"].add<JsonObject>();
  tool["name"] = "move_moon";
  tool["description"] = "Move only when directly instructed. Use look_around to scan in place, roam for a short walk, explore for sensor-guided exploration, and stop to cancel any movement.";
  tool["behavior"] = "BLOCKING";
  tool["parameters"]["type"] = "OBJECT";
  tool["parameters"]["required"].add("action");
  auto action = tool["parameters"]["properties"]["action"].to<JsonObject>();
  action["type"] = "STRING";
  for (const auto &option : moonDrive::actions)
    action["enum"].add(option.name);
  String wire;
  serializeJson(message, wire);
  setupStartedAt = millis();
  Serial.printf("[LIVE] sending setup, resume=%d\n", setupUsingResume);
  if (message.overflowed() || !ws.sendTXT(wire))
  {
    Serial.println("[LIVE] setup send failed");
    reconnect = true;
  }
}

void socketEvent(WStype_t event, uint8_t *payload, size_t length)
{
  switch (event)
  {
  case WStype_CONNECTED:
    sendSetup();
    break;
  case WStype_DISCONNECTED:
    if (setupUsingResume && !ready)
    {
      resumeHandle = "";
      Serial.println("[LIVE] resume failed before setup completed; next attempt starts a fresh session");
    }
    setupStartedAt = 0;
    setupUsingResume = false;
    ready = false;
    replyInProgress = false;
    outputComplete = true;
    capturing = false;
    inputOpen = outputSeen = false;
#ifdef MOON_VISION
    sceneRequestedAt = 0;
    scenePolicy.restartObservation();
    cameraRequest = 0;
    cameraSpeech = 0;
#endif
    if (micBuffer)
      xStreamBufferReset(micBuffer);
    armed = false;
    sawInput = toolUsed = false;
    userAudioSentAt = 0;
    speechAt = 0;
    resampleCount = 0;
    stopMotion();
    status = "DANG NOI LAI LIVE";
    if (payload && length)
      Serial.printf("[LIVE] WebSocket disconnected: %.*s\n", static_cast<int>(min(length, size_t(90))),
                    reinterpret_cast<const char *>(payload));
    else
      Serial.println("[LIVE] WebSocket disconnected");
    break;
  case WStype_TEXT:
  case WStype_BIN:
    handleMessage(payload, length);
    break;
  default:
    break;
  }
}

void toggleArm()
{
  armed = !armed && ready && bodyFresh(millis());
  if (!armed)
    stopMotion();
  Serial.printf("[MOTOR] %s, body=%d\n", armed ? "armed" : "locked", bodyFresh(millis()));
}

void checkSerial()
{
  for (int i = 0; i < 96 && Serial.available(); ++i)
  {
    const char c = Serial.read();
    if (c == '\r')
      continue;
    if (c != '\n')
    {
      if (serialLength < sizeof(serialLine) - 1)
        serialLine[serialLength++] = c;
      continue;
    }
    serialLine[serialLength] = 0;
    if (!strncmp(serialLine, "live key ", 9) && serialLength > 29)
    {
      const char *key = serialLine + 9;
      if (strspn(key, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == strlen(key) &&
          preferences.putString("api", key))
      {
        Serial.println("[LIVE] key saved");
        ESP.restart();
      }
    }
    else if (!strncmp(serialLine, "live wifi ", 10) && !armed && !motion.active())
    {
      WifiSettings settings{};
      char *separator = strchr(serialLine + 10, ' ');
      if (separator)
      {
        *separator = 0;
        if (decodeWifiField(serialLine + 10, settings.ssid, sizeof(settings.ssid)) && *settings.ssid &&
            decodeWifiField(separator + 1, settings.password, sizeof(settings.password)) &&
            preferences.putBytes("wifi", &settings, sizeof(settings)) == sizeof(settings))
        {
          Serial.println("[WIFI] settings saved");
          ESP.restart();
        }
      }
    }
    else if (!strcmp(serialLine, "live status"))
    {
      Serial.printf("[STATUS] wifi=%d wifiStatus=%d rssi=%d ready=%d capture=%lu up=%lu down=%lu dropped=%lu writes=%lu starves=%lu micDrop=%lu peak=%d heap=%lu psram=%lu armed=%d body=%d\n",
                    WiFi.status() == WL_CONNECTED, WiFi.status(), WiFi.RSSI(), ready.load(), (unsigned long)micReads.load(),
                    (unsigned long)uploaded, (unsigned long)received, (unsigned long)droppedOutput,
                    (unsigned long)speakerWrites.load(), (unsigned long)speakerStarves.load(),
                    (unsigned long)micDropped.load(), micPeak.exchange(0),
                    static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(ESP.getFreePsram()), armed.load(),
                    bodyFresh(millis()));
      Serial.printf("[MOTOR STATUS] last=%s program=%s\n", lastMoveResult, moonDrive::resultName(motion.result()));
#ifdef MOON_VISION
#if defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER) && !CONFIG_FREERTOS_SMP
      Serial.printf("[PERF] uptime_us=%llu cpu0_idle_us=%lu cpu1_idle_us=%lu heap_total=%lu heap_min=%lu heap_largest=%lu psram_total=%lu\n",
                    static_cast<unsigned long long>(esp_timer_get_time()),
                    static_cast<unsigned long>(ulTaskGetIdleRunTimeCounterForCore(0)),
                    static_cast<unsigned long>(ulTaskGetIdleRunTimeCounterForCore(1)),
                    static_cast<unsigned long>(ESP.getHeapSize()), static_cast<unsigned long>(ESP.getMinFreeHeap()),
                    static_cast<unsigned long>(ESP.getMaxAllocHeap()), static_cast<unsigned long>(ESP.getPsramSize()));
#endif
      moonVision::logStatus();
      moonView::logStatus();
      moonView::printAddress();
#endif
      if (lastQuestion.length()) Serial.printf("[INPUT] %s\n", lastQuestion.c_str());
      if (lastAnswer.length()) Serial.printf("[OUTPUT] %s\n", lastAnswer.c_str());
    }
#ifdef MOON_VISION
    else if ((!strcmp(serialLine, "live detector fast") || !strcmp(serialLine, "live detector pico")) &&
             !armed && !motion.active())
    {
      const bool pico = !strcmp(serialLine, "live detector pico");
      if (pico == picoFaceDetector)
        Serial.println("[VISION] requested detector already active");
      else if (preferences.putBool(FaceDetectorKey, pico))
        ESP.restart();
    }
    else if (!strncmp(serialLine, "live emotion key ", 17))
    {
      const char *key = serialLine + 17;
      if (moonEmotion::setKey(key) && preferences.putString("emotion-key", key) == 32)
        Serial.println("[VISION] laptop emotion paired");
    }
    else if (!strcmp(serialLine, "live emotion local"))
    {
      moonEmotion::setKey("");
      preferences.remove("emotion-key");
      Serial.println("[VISION] local emotion selected");
    }
    else if (cameraOnly &&
             (!strcmp(serialLine, "live camera test 240") || !strcmp(serialLine, "live camera test 320")))
    {
      const auto test = !strcmp(serialLine, "live camera test 240") ? CameraTest::Square : CameraTest::Qvga;
      if (preferences.putUChar(CameraTestKey, static_cast<uint8_t>(test)) == 1)
      {
        Serial.println("[CAM CONFIG] restarting in camera test mode");
        ESP.restart();
      }
      else
        Serial.println("[CAM CONFIG] could not save camera test mode");
    }
    else if (!strcmp(serialLine, "live camera only") || !strcmp(serialLine, "live camera normal") ||
             !strcmp(serialLine, "live camera normal 240"))
    {
      const bool isolated = !strcmp(serialLine, "live camera only");
      const bool testSquareWithModels = !strcmp(serialLine, "live camera normal 240");
      if (!isolated && cameraTest == CameraTest::Square && !testSquareWithModels)
      {
        Serial.println("[CAM CONFIG] restarting at the normal camera resolution");
        ESP.restart();
      }
      if (cameraOnly.exchange(isolated) != isolated)
      {
        moonVision::setDetectionEnabled(!isolated);
        scenePolicy.restartObservation();
        if (isolated)
        {
          moonVision::setEnabled(true);
          armed = false;
          stopMotion();
          if (started)
          {
            ws.disconnect();
            body.stop();
            bodyIP = IPAddress();
          }
          started = ready = false;
          reconnect = false;
        }
      }
      Serial.printf("[VISION] camera-only=%d\n", isolated);
    }
    else if (!strcmp(serialLine, "live camera probe") && cameraOnly)
      moonView::requestCaptureProbe();
    else if (!strcmp(serialLine, "live vision on") || !strcmp(serialLine, "live vision off"))
    {
      const bool enabled = !strcmp(serialLine, "live vision on");
      moonVision::setEnabled(enabled);
      scenePolicy.restartObservation();
      Serial.printf("[VISION] %s\n", enabled ? "enabled" : "disabled");
    }
    else if (!cameraOnly && (!strcmp(serialLine, "live detect on") || !strcmp(serialLine, "live detect off")))
    {
      const bool enabled = !strcmp(serialLine, "live detect on");
      moonVision::setDetectionEnabled(enabled);
      scenePolicy.restartObservation();
      Serial.printf("[VISION] detection %s\n", enabled ? "enabled" : "paused");
    }
#endif
    else if (!strcmp(serialLine, "live test") && ready)
      ws.sendTXT("{\"realtimeInput\":{\"text\":\"Nói một câu chào ngắn để kiểm tra loa.\"}}");
    else if (!strcmp(serialLine, "live reconnect") && ready && !armed && !motion.active())
      reconnect = true;
    else if (!strcmp(serialLine, "live tone") && !speakerActive(millis()))
    {
      constexpr size_t samples = 9600;
      for (size_t i = 0; i < samples; ++i)
      {
        const float envelope = min(1.0f, min(i, samples - 1 - i) / 256.0f);
        resampled[i] = int16_t(4500 * envelope * sinf(i * 440.0f * 6.2831853f / 16000));
      }
      lastSpeaker = millis();
      outputComplete = true;
      xStreamBufferSend(speakerBuffer, resampled, samples * 2, 0);
    }
    else if (!strncmp(serialLine, "live time ", 10))
    {
      char *end = nullptr;
      const auto seconds = strtoll(serialLine + 10, &end, 10);
      if (!*end && seconds >= 1700000000 && seconds <= 4102444800LL)
      {
        const timeval timeValue{static_cast<time_t>(seconds), 0};
        settimeofday(&timeValue, nullptr);
      }
    }
    else if (!strcmp(serialLine, "live arm"))
      toggleArm();
    else if (!strcmp(serialLine, "live stop"))
    {
      armed = false;
      stopMotion();
    }
    memset(serialLine, 0, serialLength);
    serialLength = 0;
  }
}
}

namespace moonLive
{
#ifdef MOON_VISION
bool visionIdle()
{
  const uint32_t now = millis();
  const uint32_t speech = speechAt;
  const uint32_t scene = sceneRequestedAt;
  return (ready || now >= 12000) && !capturing && !exploring && !speakerActive(now) &&
         (!speech || now - speech >= 2000) && (!scene || now - scene >= REPLY_TIMEOUT);
}

bool previewIdle()
{
  return !capturing && !speakerActive(millis());
}

bool cameraOnlyMode()
{
  return cameraOnly.load();
}

bool squareCameraTest()
{
  return cameraTest == CameraTest::Square;
}

bool usePicoFaceDetector()
{
  return picoFaceDetector;
}

const char *viewState()
{
  if (cameraOnly) return "camera";
  if (!ready) return "connecting";
  if (playbackRunning) return "speaking";
  if (replyInProgress) return "preparing";
  if (capturing) return "hearing";
  return "listening";
}
#endif

void begin(StreamBufferHandle_t speaker, const char *ssid, const char *password)
{
#ifdef MOON_VISION
  // Preserve internal blocks for mbedTLS and drivers. Allocations with an
  // explicit capability (including I2S/DMA) retain that capability.
  if (psramFound())
    heap_caps_malloc_extmem_enable(1024);
#endif
  wifiSsid = ssid;
  wifiPassword = password;
  speakerBuffer = speaker;
  static StaticStreamBuffer_t micControl;
  auto *micStorage = static_cast<uint8_t *>(ps_malloc(MIC_QUEUE_BYTES + 1));
  if (micStorage)
    micBuffer = xStreamBufferCreateStatic(MIC_QUEUE_BYTES + 1, 1, micStorage, &micControl);
  decoded = static_cast<uint8_t *>(ps_malloc(DECODE_BYTES));
  resampled = static_cast<int16_t *>(ps_malloc(DECODE_BYTES));
  inputSamples = static_cast<uint8_t *>(ps_malloc(MIC_BYTES));
  inputJson = static_cast<char *>(ps_malloc(INPUT_JSON_BYTES));
  if (!micBuffer || !speakerBuffer || !decoded || !resampled || !inputSamples || !inputJson)
  {
    status = "LOI BO DEM AUDIO";
    return;
  }
  preferences.begin("moon-live", false);
#ifdef MOON_VISION
  picoFaceDetector = preferences.getBool(FaceDetectorKey, false);
#endif
#ifdef MOON_VISION
  moonEmotion::setKey(preferences.getString("emotion-key", "").c_str());
  const auto test = static_cast<CameraTest>(preferences.getUChar(CameraTestKey, 0));
  if (test == CameraTest::Qvga || test == CameraTest::Square)
  {
    preferences.remove(CameraTestKey);
    cameraTest = test;
    cameraOnly = true;
    moonVision::setDetectionEnabled(false);
    Serial.println("[VISION] camera-only=1");
  }
#endif
  wifiSsid = ssid;
  wifiPassword = password;
  WifiSettings saved{};
  if (preferences.getBytesLength("wifi") == sizeof(saved) &&
      preferences.getBytes("wifi", &saved, sizeof(saved)) == sizeof(saved) &&
      saved.ssid[0] && !saved.ssid[sizeof(saved.ssid) - 1] &&
      !saved.password[sizeof(saved.password) - 1])
  {
    wifiSsid = saved.ssid;
    wifiPassword = saved.password;
  }
  const String key = preferences.getString("api");
  if (key.length())
    keyHeader = "x-goog-api-key: " + key;
  pinMode(ARM_BUTTON, INPUT_PULLUP);
  ws.onEvent(socketEvent);
  ws.setReconnectInterval(2500);
  ws.enableHeartbeat(20000, 6000, 3);
#ifdef MOON_VISION
  constexpr BaseType_t networkCore = 0;
#else
  constexpr BaseType_t networkCore = 1;
#endif
  if (xTaskCreatePinnedToCore(networkTask, "gemini-live", 16384, nullptr, 2, nullptr, networkCore) != pdPASS)
    status = "LOI TAC VU LIVE";
}

void speakerPlayed()
{
  lastSpeaker = millis();
  ++speakerWrites;
#ifdef MOON_VISION
  if (const auto event = cameraSpeech.exchange(0))
    moonView::announce(static_cast<moonVision::Prompt>(event & 255), event >> 8);
#endif
}

bool allowPlayback()
{
  if (!speakerBuffer)
    return false;
  const size_t queued = xStreamBufferBytesAvailable(speakerBuffer);
  if (!queued)
  {
    if (playbackRunning.exchange(false) && !outputComplete)
      ++speakerStarves;
  }
  else if (!playbackRunning)
  {
    const auto now = millis();
    const uint32_t first = firstAudioAt;
    const uint32_t elapsed = first ? now - first : 0;
    bool safeToStream = false;
    if (elapsed >= 480 && now - lastSpeaker < 380 && speakerStarves == replyStarves)
    {
      // Keep enough buffered audio to cover the measured receive speed over a
      // typical short reply. A slow or bursty reply still uses full buffering.
      const float speed = min(1.0f, 1000.0f * replyBytes / (elapsed * PCM_BYTES_PER_SEC));
      const size_t reserve = PCM_BYTES_PER_SEC * (1.2f + 2.5f * (1.0f - speed));
      safeToStream = speed >= 0.9f && queued >= reserve;
    }
    if (queued >= PLAYBACK_HIGH_WATER || outputComplete || safeToStream)
    {
      playbackRunning = true;
      if (first)
        Serial.printf("[LIVE] first audio to playback: %lu ms (buffer=%u)\n",
                      (unsigned long)elapsed, (unsigned)queued);
    }
  }
  return playbackRunning;
}

void mic(const int16_t *samples, size_t count, bool playing)
{
  struct Frame
  {
    int16_t samples[128];
    size_t bytes;
  };
  static Frame pre[PRE_ROLL];
  static size_t preCount = 0, preNext = 0;
  static unsigned recentVoice = 0;
  static float noise = 6, gain = 3;

  ++micReads;
  const uint32_t now = millis();
  const uint32_t speakerAt = lastSpeaker;
  if (!ready || !micBuffer || playing || replyInProgress ||
      (speakerAt && now - speakerAt < SPEAKER_TAIL))
  {
    preCount = recentVoice = 0;
    return;
  }
  Frame frame{};
  int32_t total = 0;
  for (size_t i = 0; i < count; ++i)
    total += samples[i];
  const int average = pcmMean(total, count);
  int peak = 1, change = 0;
  for (size_t i = 0; i < count; ++i)
  {
    peak = max(peak, abs(samples[i] - average));
    if (i) change += abs(samples[i] - samples[i - 1]);
  }
  micPeak = max(micPeak.load(), peak);
  const float level = float(change) / count;
  const bool active = capturing;
#ifdef MOON_VISION
  // Learn the low-amplitude background even if it held the VAD open at boot.
  // Speech with larger excursions follows the original pre-roll and gain path.
  if (peak < 700)
    noise += (level - noise) * 0.035f;
#endif
  const bool voiced = level > (active ? max(9.0f, noise * 1.35f + 2.0f)
                                     : max(12.0f, noise * 1.9f + 3.0f));
  recentVoice = ((recentVoice << 1) | unsigned(voiced)) & 15;
  if (!active && !voiced)
    noise += (level - noise) * 0.04f;
  if (voiced)
  {
    speechAt = now;
    const float target = constrain(3800.0f / peak, 1.4f, 9.0f);
    gain += (target - gain) * 0.20f;
  }
  const auto effectiveGain = voiced || (speechAt && now - speechAt < 280) ? gain : 1.2f;
  for (size_t i = 0; i < count / 2; ++i)
  {
    const int sample = (int(samples[2 * i]) + samples[2 * i + 1]) / 2 - average;
    frame.samples[i] = constrain(static_cast<int>(sample * effectiveGain), -32768, 32767);
  }
  frame.bytes = (count / 2) * 2;
  auto queueFrame = [](const Frame &audio)
  {
    if (xStreamBufferSpacesAvailable(micBuffer) >= audio.bytes)
      xStreamBufferSend(micBuffer, audio.samples, audio.bytes, 0);
    else
      ++micDropped;
  };
  if (active)
  {
    queueFrame(frame);
    if (now - speechAt >= SPEECH_END_MS)
    {
      capturing = false;
      preCount = recentVoice = 0;
    }
  }
  else if (__builtin_popcount(recentVoice) >= 2)
  {
    capturing = true;
    for (size_t i = 0; i < preCount; ++i)
      queueFrame(pre[(preNext + PRE_ROLL - preCount + i) % PRE_ROLL]);
    preCount = 0;
    queueFrame(frame);
  }
  else
  {
    pre[preNext] = frame;
    preNext = (preNext + 1) % PRE_ROLL;
    preCount = min(PRE_ROLL, preCount + 1);
  }
}

void display()
{
  const uint32_t now = millis();
#ifdef MOON_VISION
  const auto target = moonVision::gaze(now);
  faceSetGaze(target.x, target.y, target.tracked);
#endif
  if (digitalRead(ARM_BUTTON) == LOW)
  {
    if (!buttonDown) buttonDown = now;
    if (!buttonUsed && now - buttonDown > 1200)
    {
      buttonUsed = true;
      armRequested = true;
    }
  }
  else
  {
    buttonDown = 0;
    buttonUsed = false;
  }
  const bool playing = playbackRunning;
  const char *expression = playing ? "speaking" : "idle";
#ifdef MOON_VISION
  using Emotion = moonVision::Emotion;
  switch (moonVision::displayEmotion(now))
  {
  case Emotion::Neutral: expression = "neutral"; break;
  case Emotion::Happy: expression = "happy"; break;
  case Emotion::Surprised: expression = "surprised"; break;
  case Emotion::Sad: expression = "sad"; break;
  case Emotion::Angry: expression = "angry"; break;
  case Emotion::Disgusted:
  case Emotion::Contempt: expression = "disgusted"; break;
  case Emotion::Fearful: expression = "fearful"; break;
  case Emotion::Unknown: break;
  }
#endif
  faceSetExpression(expression);
  const char *caption = playing ? "MOON DANG NOI" :
      speakerActive(now) ? "DANG CHUAN BI NOI" : exploring ? "DANG KHAM PHA" :
      ready && armed ? "LIVE - BANH DA MO" : status.load();
  static const char *previous = nullptr;
  if (caption != previous)
  {
    faceSetCaption(caption);
    previous = caption;
  }
}
}

namespace
{
#ifdef MOON_VISION
void serviceVision(uint32_t now)
{
  moonVision::Observation observed{};
  if (!moonVision::takeObservation(observed))
    return;
  scenePolicy.observe(observed);
  if (!ready || inputOpen || motion.active() || !moonLive::visionIdle())
    return;
  now = millis();
  const auto prompt = scenePolicy.pending(now);
  using Prompt = moonVision::Prompt;
  const char *line = nullptr;
  switch (prompt)
  {
  case Prompt::Happy: line = "Có chuyện gì vui thế? Kể Moon nghe với!"; break;
  case Prompt::Surprised: line = "Ồ, có gì bất ngờ vậy?"; break;
  case Prompt::Sad: line = "Bạn muốn kể Moon nghe một chút không?"; break;
  case Prompt::Angry: line = "Bạn muốn Moon giúp gì lúc này không?"; break;
  case Prompt::Fearful: line = "Bạn ổn chứ? Moon ở đây nếu bạn cần."; break;
  case Prompt::None: return;
  }

  JsonDocument message;
  message["realtimeInput"]["text"] = String("CAMERA_EVENT: ") + line;
  String wire;
  serializeJson(message, wire);
  // A camera observation cannot authorize a motor action from an earlier turn.
  userAudioSentAt = 0;
  if (ws.sendTXT(wire))
  {
    sceneRequestedAt = now;
    cameraRequest = (uint16_t(scenePolicy.faces()) << 8) | static_cast<uint8_t>(prompt);
    scenePolicy.spoken(prompt, now);
    Serial.printf("[VISION EVENT] faces=%u prompt=%u\n", static_cast<unsigned>(scenePolicy.faces()),
                  static_cast<unsigned>(prompt));
  }
}
#endif

void networkTick()
{
  checkSerial();
  const uint32_t now = millis();
  if (armRequested.exchange(false))
    toggleArm();
  if (WiFi.status() != WL_CONNECTED)
  {
    stopMotion();
    armed = false;
    if (started)
    {
      ws.disconnect();
      body.stop();
      bodyIP = IPAddress();
      started = ready = false;
    }
    status = "CHO WIFI";
    clockRetryAt = 0;
    if (wifiSsid.length() && due(now, wifiRetryAt))
    {
      wifiRetryAt = now + 8000;
      WiFi.disconnect();
      WiFi.begin(wifiSsid.c_str(), wifiPassword.c_str());
      Serial.println("[WIFI] connecting");
    }
  }
#ifdef MOON_VISION
  else if (cameraOnly)
    status = "CHI XEM CAMERA";
#endif
  else if (!keyHeader.length())
    status = "CHO CAU HINH LIVE";
  else if (time(nullptr) < 1700000000)
  {
    status = "CHO DONG HO MANG";
    if (due(now, clockRetryAt))
    {
      clockRetryAt = now + 12000;
      configTime(0, 0, "time.google.com", "pool.ntp.org");
      Serial.println("[WIFI] synchronizing clock");
    }
  }
  else if (decoded && resampled && micBuffer && speakerBuffer)
  {
    if (!started)
    {
      started = true;
      body.begin(BODY_STATUS_PORT);
      ws.setExtraHeaders(keyHeader.c_str());
      ws.beginSslWithCA(HOST, 443, PATH, GOOGLE_ROOTS, "");
      status = "DANG NOI GEMINI";
#ifdef MOON_VISION
      moonView::printAddress();
#endif
      Serial.println("[LIVE] connecting directly to Gemini");
    }
    if (started)
    {
      ws.loop();
      if (setupStartedAt && !ready && millis() - setupStartedAt >= SETUP_TIMEOUT)
      {
        Serial.println("[LIVE] setup deadline exceeded");
        reconnect = true;
      }
      if (replyInProgress && millis() - lastOutputPacketAt > REPLY_TIMEOUT)
      {
        Serial.println("[LIVE] reply timeout; releasing buffered audio");
        replyInProgress = false;
        outputComplete = true;
      }
      if (reconnect)
      {
        reconnect = false;
        ws.disconnect();
      }
      updateBody(millis());
      const bool playing = speakerActive(millis());
      const size_t queued = xStreamBufferBytesAvailable(micBuffer);
      if (ready && inputOpen && (playing || (!capturing && !queued)))
      {
        inputOpen = false;
        ws.sendTXT("{\"realtimeInput\":{\"audioStreamEnd\":true}}");
      }
      if (ready && !playing && (queued >= MIC_BYTES || (queued && !capturing)) && due(now, nextSend))
      {
        nextSend = now + 100;
        const size_t n = xStreamBufferReceive(micBuffer, inputSamples, MIC_BYTES, 0);
        const char prefix[] = "{\"realtimeInput\":{\"audio\":{\"mimeType\":\"audio/pcm;rate=8000\",\"data\":\"";
        memcpy(inputJson, prefix, sizeof(prefix) - 1);
        size_t encoded = 0;
        if (!mbedtls_base64_encode(reinterpret_cast<uint8_t *>(inputJson) + sizeof(prefix) - 1,
                                  INPUT_JSON_BYTES - sizeof(prefix) - 6, &encoded, inputSamples, n))
        {
          memcpy(inputJson + sizeof(prefix) - 1 + encoded, "\"}}}", 4);
          if (ws.sendTXT(reinterpret_cast<uint8_t *>(inputJson), sizeof(prefix) - 1 + encoded + 4))
          {
            inputOpen = true;
            userAudioSentAt = millis();
            uploaded += n;
          }
        }
      }
#ifdef MOON_VISION
      serviceVision(millis());
#endif
    }
  }
}

void networkTask(void *)
{
  for (;;)
  {
    networkTick();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}
}
#endif
