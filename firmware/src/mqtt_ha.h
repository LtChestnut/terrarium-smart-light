// MQTT client with Home Assistant discovery (PubSubClient), in its own task.
//
// Disabled until a broker is set in the portal. When connected it publishes retained discovery
// configs under <prefix>/<component>/<uid>/<object>/config for one device:
//   light (the white; JSON schema: on/off, brightness 0..100, colour temperature in K),
//   light "Ring" (JSON schema: on/off, brightness, hs colour, effect_list),
//   select "Mode" (Off/Manual/Auto), sensors (board temperature, LED current, RSSI, next
//   schedule change, sunrise, sunset, scheduled brightness, power source) and binary sensors
//   (output limited, over-temperature).
// Topics under the base topic (default terrarium/<last 6 MAC hex digits>):
//   status          online/offline (retained; LWT)
//   light/state     light/set      HA JSON light schema (white)
//   ring/state      ring/set       HA JSON light schema (ring, with effect)
//   mode/state      mode/set       Off | Manual | Auto
//   state           JSON for the sensors
// State is published on change (at most every MQTT_MIN_INTERVAL_MS) and every MQTT_PERIODIC_S.
// A light command from HA is a manual change (light.h mode rules).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace mqtt_ha {

struct Settings {
  bool enabled = false;
  char host[64] = {};
  uint16_t port = 0;        // 0 = MQTT_DEFAULT_PORT
  char user[48] = {};
  char pass[64] = {};       // write-only through the API
  char prefix[32] = {};     // "" = MQTT_DEFAULT_PREFIX
  char base[64] = {};       // "" = default base topic
};

struct Status {
  bool enabled = false;
  bool connected = false;
  char state[48] = {};      // human-readable, e.g. "connected", "connect failed (rc -2)"
  char base[64] = {};       // effective base topic
};

void begin();  // the task waits for Wi-Fi
Settings settings();
// Validates, saves and reconnects. False with a message on error.
bool setSettings(const Settings &s, char *err, size_t errLen);
Status status();
// The default base topic and the HA unique-id prefix (derived from the MAC).
const char *defaultBase();

}  // namespace mqtt_ha
