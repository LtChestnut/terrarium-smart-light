// Terrarium Smart Light: high-CRI white strings (LGS63032EP) + RGB ring. Controlled over the LAN
// by the tapo_light_display knob or python-kasa (as an emulated Tapo L530), the built-in web
// portal, and Home Assistant over MQTT; in Auto mode by its own sun-aware daily schedule.
#include <Arduino.h>
#include <WiFi.h>

#include "config.h"
#include "geo.h"
#include "light.h"
#include "mqtt_ha.h"
#include "net.h"
#include "ota.h"
#include "power.h"
#include "schedule.h"
#include "web.h"

namespace {

constexpr uint32_t kStatusIntervalMs = 30 * 1000;
uint32_t s_lastStatusMs = 0;

void printStatus() {
  const light::Snapshot sn = light::snapshot();
  const light::State &st = sn.reported;
  const power::Status ps = power::status();
  const schedule::Status ss = schedule::status();
  char clock[16] = "no clock";
  if (ss.now >= 0) snprintf(clock, sizeof(clock), "%02d:%02d%s", ss.now / 60, ss.now % 60, ss.timeValid ? "" : "?");
  Serial.printf("[status] %s | white %s %u%% %uK | ring %s %u%% %s | sched %.1f%% | %s (CC %u mV) budget %u mA, "
                "LEDs ~%u mA%s | board %.1f C%s%s x%.2f | %s | %s\n",
                light::modeName(sn.mode), st.on ? "ON" : "off", st.brightness, st.colorTemp, st.ring.on ? "ON" : "off",
                st.ring.bri, light::effectName(st.ring.effect), ss.brightness, power::sourceName(ps.source), ps.ccMv,
                ps.budgetMa, ps.lastEstimateMa, ps.limited ? " LIMITED" : "", ps.boardC, ps.ntcFault ? " NTC-FAULT" : "",
                ps.overTemp ? " OVERTEMP" : "", ps.thermalFactor, clock,
                net::online() ? WiFi.localIP().toString().c_str() : net::apActive() ? "setup access point" : "offline");
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(1500);  // let USB CDC enumerate so the boot log isn't lost
  Serial.printf("\n[boot] Terrarium Smart Light v%s (%s)\n", FW_VERSION, ESP.getChipModel());

  light::begin();  // outputs first: restores the last mode and state
  net::begin();       // station; setup access point if there's no network within WIFI_AP_AFTER_S
  ota::begin();       // validates a freshly updated image (or rolls it back); espota once online
  geo::begin();       // time zone from the NVS cache; NTP + IP geolocation once online
  schedule::begin();  // the 1 Hz scheduler (drives the light in Auto)
  mqtt_ha::begin();
  web::begin();       // port 80: KLAP + portal + REST API (on the access point too)
}

void loop() {
#ifdef OTA_TEST_CRASH_AFTER_S
  // Test-only (never in a normal build): a deliberately broken image for checking that an OTA
  // update which crashes before it is marked valid gets rolled back by the bootloader.
  if (millis() > OTA_TEST_CRASH_AFTER_S * 1000UL) {
    Serial.println("[test] OTA_TEST_CRASH_AFTER_S: crashing on purpose");
    abort();
  }
#endif
  if (millis() - s_lastStatusMs >= kStatusIntervalMs) {
    s_lastStatusMs = millis();
    printStatus();
  }
  delay(100);
}
