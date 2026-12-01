// Firmware updates over the network, both protected by OTA_PASSWORD (secrets.h; OTA is off while
// it is the "change-me" placeholder):
//  - Portal: POST /api/ota with the raw .bin as the body (Content-Length required) and the
//    password in the X-OTA-Password header (`?check=1` only checks the password). The image is
//    checked (ESP32-C6 app header, the Terrarium firmware tag), streamed into the inactive app
//    slot, verified by esp_ota_end, and the light saves its state and reboots. While it runs, the
//    single HTTP task serves nothing else (the knob is offline for ~10-30 s).
//    GET /api/ota reports both slots; POST /api/ota/rollback boots the other slot.
//    Wrong passwords: 1 s delay each, and OTA_MAX_FAILS in a row lock it for OTA_LOCKOUT_S.
//  - ArduinoOTA (espota.py) on UDP OTA_ESPOTA_PORT with its MD5 challenge, plus mDNS
//    (terrarium-light.local), so `pio run -e xiao_esp32c6_ota -t upload` works.
// Rollback (enabled in the bootloader): a new image boots "pending verify" and is marked valid
// once Wi-Fi has an IP and the HTTP server is up, both for OTA_HEALTHY_S. A reset before that,
// or no health by OTA_VALIDATE_TIMEOUT_S, rolls back to the previous image. espota only starts
// once the running image is valid.
#pragma once

#include <esp_http_server.h>

namespace ota {

// Starts the validation/espota task. Call after net::begin(), with or without Wi-Fi.
void begin();
// Registers GET/POST /api/ota and POST /api/ota/rollback on the shared HTTP server.
void registerHandlers(httpd_handle_t server);
// OTA_PASSWORD is set (not the placeholder).
bool enabled();
// An update (portal or espota) is being written.
bool busy();

}  // namespace ota
