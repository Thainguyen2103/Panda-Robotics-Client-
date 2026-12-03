# Use the same standalone voice, display and motor sources as the Arduino build.
set(head_src "${CMAKE_CURRENT_LIST_DIR}/../../src")
set(fer_model "${CMAKE_CURRENT_LIST_DIR}/../models/moon_fer.espdl")

idf_component_register(
    SRCS "${head_src}/main.cpp" "${head_src}/face.cpp" "${head_src}/light.cpp"
         "${head_src}/standalone_live.cpp" "${head_src}/standalone_motion.cpp"
         "scene_policy.cpp" "camera_vision.cpp" "vision_view.cpp" "emotion_link.cpp"
    INCLUDE_DIRS "." "${head_src}"
    REQUIRES arduino-esp32 esp-dl human_face_detect driver esp_http_server
)

if(NOT EXISTS "${fer_model}")
    message(FATAL_ERROR "Generate vision/models/moon_fer.espdl with tools/export_espdl_emotion.py first.")
endif()
idf_component_get_property(espdl_dir espressif__esp-dl COMPONENT_DIR)
set(cmake_dir "${espdl_dir}/fbs_loader/cmake")
include("${cmake_dir}/utilities.cmake")
target_add_aligned_binary_data(${COMPONENT_LIB} "${fer_model}" BINARY)
target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/dashboard.html" TEXT)
include("${espdl_dir}/cmake/compile_register.cmake")
esp_dl_compile_add_yml("${CMAKE_CURRENT_SOURCE_DIR}/model.compile_req.yml")

include(FetchContent)
FetchContent_Declare(ili9341 GIT_REPOSITORY https://github.com/adafruit/Adafruit_ILI9341.git GIT_TAG 1.7.1 GIT_SHALLOW TRUE SOURCE_SUBDIR unused)
FetchContent_Declare(gfx GIT_REPOSITORY https://github.com/adafruit/Adafruit-GFX-Library.git GIT_TAG 1.13.0 GIT_SHALLOW TRUE SOURCE_SUBDIR unused)
FetchContent_Declare(busio GIT_REPOSITORY https://github.com/adafruit/Adafruit_BusIO.git GIT_TAG 1.17.4 GIT_SHALLOW TRUE SOURCE_SUBDIR unused)
FetchContent_Declare(websockets
    URL https://codeload.github.com/Links2004/arduinoWebSockets/tar.gz/1c8b8deaca30b36494a4f6ea4df23ae862b21662
    URL_HASH SHA256=a9ade5a11fd4dc5e88306d8aca2d9ab4fd93f811d7ecac34ab8e15d0897e4ae9
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR unused)
FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.3 GIT_SHALLOW TRUE SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(ili9341 gfx busio websockets arduinojson)

file(READ "${websockets_SOURCE_DIR}/src/WebSockets.cpp" websocket_code)
string(REPLACE "if(header->payloadLen > WEBSOCKETS_MAX_DATA_SIZE)" "if(header->payloadLen > (96 * 1024))" websocket_code "${websocket_code}")
string(REPLACE "payload = (uint8_t *)malloc(header->payloadLen + 1);" "payload = (uint8_t *)ps_malloc(header->payloadLen + 1);" websocket_code "${websocket_code}")
string(REPLACE "(length < 1400)) && (GET_FREE_HEAP > 6000)" "(length < 6000)) && (GET_FREE_HEAP > 12000)" websocket_code "${websocket_code}")
string(REPLACE "case WSop_close: {" [=[case WSop_close: {
                if (header->payloadLen >= 2) {
                    const unsigned code = (unsigned(payload[0]) << 8) | payload[1];
                    Serial.printf("[LIVE] peer closed WebSocket: %u %.*s\n", code,
                                  static_cast<int>(min(header->payloadLen - 2, size_t(160))),
                                  reinterpret_cast<const char *>(payload + 2));
                }]=] websocket_code "${websocket_code}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/WebSockets.cpp" CONTENT "${websocket_code}" @ONLY)

file(READ "${websockets_SOURCE_DIR}/src/WebSocketsClient.cpp" websocket_client_code)
string(REPLACE [=[            connectFailedCb();
            _lastConnectionFail = millis();]=] [=[            if (_client.ssl) {
                char reason[96]{};
                const int code = _client.ssl->lastError(reason, sizeof(reason));
                Serial.printf("[LIVE] TLS connect failed: %d (%s)\n", code, reason);
            }
            connectFailedCb();
            _lastConnectionFail = millis();]=] websocket_client_code "${websocket_client_code}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/WebSocketsClient.cpp" CONTENT "${websocket_client_code}" @ONLY)

target_sources(${COMPONENT_LIB} PRIVATE
    "${ili9341_SOURCE_DIR}/Adafruit_ILI9341.cpp"
    "${gfx_SOURCE_DIR}/Adafruit_GFX.cpp" "${gfx_SOURCE_DIR}/Adafruit_SPITFT.cpp" "${gfx_SOURCE_DIR}/glcdfont.c"
    "${busio_SOURCE_DIR}/Adafruit_SPIDevice.cpp" "${busio_SOURCE_DIR}/Adafruit_I2CDevice.cpp" "${busio_SOURCE_DIR}/Adafruit_BusIO_Register.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/WebSockets.cpp" "${CMAKE_CURRENT_BINARY_DIR}/WebSocketsClient.cpp"
    "${websockets_SOURCE_DIR}/src/libb64/cdecode.c" "${websockets_SOURCE_DIR}/src/libb64/cencode.c"
    "${websockets_SOURCE_DIR}/src/libsha1/libsha1.c"
)
target_include_directories(${COMPONENT_LIB} PRIVATE "${ili9341_SOURCE_DIR}" "${gfx_SOURCE_DIR}"
    "${busio_SOURCE_DIR}" "${websockets_SOURCE_DIR}/src" "${arduinojson_SOURCE_DIR}/src")
target_compile_definitions(${COMPONENT_LIB} PRIVATE MOON_STANDALONE MOON_VISION BOARD_HAS_PSRAM ARDUINO_ARCH_ESP32)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=unused-function)
