// The HTTP server on port 80 (ESP-IDF esp_http_server): KLAP for Tapo clients (tapo_server),
// the web portal at / and the JSON REST API under /api/ (documented in firmware/README.md).
//
// HTTP_MAX_SOCKETS sockets with LRU purge, so an idle browser preconnect can't block the knob.
// Handlers run in the single httpd task; shared state is read and written through each
// module's own locked accessors (light, schedule, geo, mqtt_ha, power).
// No authentication: it's a LAN device.
#pragma once

namespace web {

// Starts the server (after Wi-Fi is configured; it binds before an IP is assigned).
void begin();

}  // namespace web
