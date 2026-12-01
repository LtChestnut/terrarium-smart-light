#include "mqtt_ha.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <string.h>
#include <strings.h>

#include <atomic>

#include "config.h"
#include "light.h"
#include "power.h"
#include "schedule.h"

namespace mqtt_ha {
namespace {

constexpr uint16_t kBufferSize = 1536;  // the largest discovery config is ~800 bytes

SemaphoreHandle_t s_mu = nullptr;
Settings s_set;
Status s_status;
std::atomic<bool> s_reconfigure{false};
char s_uid[24];       // terrarium_<12 hex>
char s_defBase[32];   // terrarium/<6 hex>

struct Lock {
  Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mu); }
};

void setState(const char *fmt, int arg = 0, bool connected = false) {
  Lock l;
  snprintf(s_status.state, sizeof(s_status.state), fmt, arg);
  s_status.connected = connected;
}

void load() {
  Preferences p;
  if (!p.begin("mqtt", false)) return;
  if (!p.isKey("en")) {  // never configured
    p.end();
    return;
  }
  s_set.enabled = p.getBool("en", false);
  p.getString("host", s_set.host, sizeof(s_set.host));
  s_set.port = p.getUShort("port", 0);
  p.getString("user", s_set.user, sizeof(s_set.user));
  p.getString("pass", s_set.pass, sizeof(s_set.pass));
  p.getString("prefix", s_set.prefix, sizeof(s_set.prefix));
  p.getString("base", s_set.base, sizeof(s_set.base));
  p.end();
}

void save(const Settings &s) {
  Preferences p;
  if (!p.begin("mqtt", false)) return;
  if (!p.isKey("en")) {  // never configured
    p.end();
    return;
  }
  p.putBool("en", s.enabled);
  p.putString("host", s.host);
  p.putUShort("port", s.port);
  p.putString("user", s.user);
  p.putString("pass", s.pass);
  p.putString("prefix", s.prefix);
  p.putString("base", s.base);
  p.end();
}

// ---- Everything below runs in the MQTT task only. ------------------------------------------

WiFiClient s_net;
PubSubClient s_client(s_net);
Settings s_cfg;     // the task's copy of the settings
char s_base[64];
char s_prefix[32];
char s_topic[128];  // scratch

const char *topic(const char *suffix) {
  snprintf(s_topic, sizeof(s_topic), "%s/%s", s_base, suffix);
  return s_topic;
}

bool publishJson(const char *t, const JsonDocument &doc, bool retain) {
  char buf[kBufferSize - 160];
  const size_t n = serializeJson(doc, buf, sizeof(buf));
  return n < sizeof(buf) && s_client.publish(t, reinterpret_cast<const uint8_t *>(buf), n, retain);
}

void iso(time_t t, JsonVariant out) {
  if (!t) {
    out.set(nullptr);
    return;
  }
  struct tm g;
  gmtime_r(&t, &g);
  char b[32];
  strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%S+00:00", &g);
  out.set(b);
}

const char *modeTitle(light::Mode m) {
  switch (m) {
    case light::Mode::Off: return "Off";
    case light::Mode::Auto: return "Auto";
    default: return "Manual";
  }
}

void device(JsonDocument &d) {
  JsonObject dev = d["dev"].to<JsonObject>();
  dev["ids"].to<JsonArray>().add(s_uid);
  dev["name"] = static_cast<const char *>(light::snapshot().manual.nickname);
  dev["mf"] = "DIY";
  dev["mdl"] = "Terrarium Smart Light";
  dev["sw"] = FW_VERSION;
  char url[40];
  snprintf(url, sizeof(url), "http://%s/", WiFi.localIP().toString().c_str());
  dev["cu"] = url;
}

// One discovery config. `object` is the id within the device.
bool discover(const char *component, const char *object, JsonDocument &d) {
  char uid[48];
  snprintf(uid, sizeof(uid), "%s_%s", s_uid, object);
  d["uniq_id"] = uid;
  d["obj_id"] = uid;
  d["avty_t"] = topic("status");
  device(d);
  char t[128];
  snprintf(t, sizeof(t), "%s/%s/%s/%s/config", s_prefix, component, s_uid, object);
  return publishJson(t, d, true);
}

void sensor(const char *object, const char *name, const char *tpl, const char *devClass, const char *unit,
            bool diagnostic = false, bool measurement = false) {
  JsonDocument d;
  d["name"] = name;
  d["stat_t"] = topic("state");
  d["val_tpl"] = tpl;
  if (devClass) d["dev_cla"] = devClass;
  if (unit) d["unit_of_meas"] = unit;
  if (measurement) d["stat_cla"] = "measurement";
  if (diagnostic) d["ent_cat"] = "diagnostic";
  discover("sensor", object, d);
}

void publishDiscovery() {
  {
    JsonDocument d;
    d["name"] = nullptr;  // the entity takes the device's name
    d["schema"] = "json";
    d["stat_t"] = topic("light/state");
    d["cmd_t"] = topic("light/set");
    d["brightness"] = true;
    d["brightness_scale"] = 100;
    d["supported_color_modes"].to<JsonArray>().add("color_temp");
    d["color_temp_kelvin"] = true;
    d["min_kelvin"] = CT_MIN_K;
    d["max_kelvin"] = CT_MAX_K;
    discover("light", "light", d);
  }
  {
    JsonDocument d;
    d["name"] = "Ring";
    d["schema"] = "json";
    d["stat_t"] = topic("ring/state");
    d["cmd_t"] = topic("ring/set");
    d["brightness"] = true;
    d["brightness_scale"] = 100;
    d["supported_color_modes"].to<JsonArray>().add("hs");
    d["effect"] = true;
    JsonArray fx = d["effect_list"].to<JsonArray>();
    for (uint8_t i = 0; i < uint8_t(light::Effect::Count); ++i) fx.add(light::effectName(light::Effect(i)));
    d["icon"] = "mdi:circle-outline";
    discover("light", "ring", d);
  }
  {
    JsonDocument d;
    d["name"] = "Mode";
    d["stat_t"] = topic("mode/state");
    d["cmd_t"] = topic("mode/set");
    d["icon"] = "mdi:calendar-clock";
    JsonArray o = d["options"].to<JsonArray>();
    o.add("Off");
    o.add("Manual");
    o.add("Auto");
    discover("select", "mode", d);
  }
  sensor("board_temp", "Board temperature", "{{ value_json.board_c }}", "temperature", "\xC2\xB0" "C", false, true);
  sensor("led_current", "LED current (estimate)", "{{ value_json.led_ma }}", "current", "mA", false, true);
  sensor("rssi", "Wi-Fi signal", "{{ value_json.rssi }}", "signal_strength", "dBm", true, true);
  sensor("next_change", "Next schedule change", "{{ value_json.next_change }}", "timestamp", nullptr);
  sensor("sunrise", "Sunrise", "{{ value_json.sunrise }}", "timestamp", nullptr);
  sensor("sunset", "Sunset", "{{ value_json.sunset }}", "timestamp", nullptr);
  sensor("sched_bri", "Scheduled brightness", "{{ value_json.sched_bri }}", nullptr, "%", false, true);
  sensor("power_source", "Power source", "{{ value_json.source }}", nullptr, nullptr, true);
  {
    JsonDocument d;
    d["name"] = "Output limited";
    d["stat_t"] = topic("state");
    d["val_tpl"] = "{{ 'ON' if value_json.limited else 'OFF' }}";
    d["ent_cat"] = "diagnostic";
    discover("binary_sensor", "limited", d);
  }
  {
    JsonDocument d;
    d["name"] = "Over-temperature";
    d["stat_t"] = topic("state");
    d["val_tpl"] = "{{ 'ON' if value_json.overtemp else 'OFF' }}";
    d["dev_cla"] = "heat";
    discover("binary_sensor", "overtemp", d);
  }
}

void publishState() {
  const light::Snapshot sn = light::snapshot();
  const light::State &st = sn.reported;
  {
    JsonDocument d;
    d["state"] = st.on ? "ON" : "OFF";
    d["brightness"] = st.brightness;
    d["color_mode"] = "color_temp";
    d["color_temp"] = st.colorTemp;
    publishJson(topic("light/state"), d, true);
  }
  {
    JsonDocument d;
    d["state"] = st.ring.on ? "ON" : "OFF";
    d["brightness"] = st.ring.bri;
    d["color_mode"] = "hs";
    JsonObject c = d["color"].to<JsonObject>();
    c["h"] = st.ring.hue;
    c["s"] = st.ring.sat;
    d["effect"] = light::effectName(st.ring.effect);
    publishJson(topic("ring/state"), d, true);
  }
  s_client.publish(topic("mode/state"), modeTitle(sn.mode), true);
  {
    const power::Status ps = power::status();
    const schedule::Status ss = schedule::status();
    JsonDocument d;
    d["board_c"] = static_cast<int>(ps.boardC * 10 + (ps.boardC >= 0 ? 0.5f : -0.5f)) / 10.0f;
    d["led_ma"] = ps.lastEstimateMa;
    d["rssi"] = WiFi.RSSI();
    iso(ss.nextAt, d["next_change"]);
    iso(ss.sunriseAt, d["sunrise"]);
    iso(ss.sunsetAt, d["sunset"]);
    d["sched_bri"] = ss.active ? static_cast<int>(ss.brightness + 0.5f) : 0;
    d["limited"] = ps.limited;
    d["overtemp"] = ps.overTemp;
    d["source"] = power::sourceName(ps.source);
    d["mode"] = modeTitle(sn.mode);
    publishJson(topic("state"), d, false);
  }
}

void onMessage(char *t, uint8_t *payload, unsigned int len) {
  const size_t baseLen = strlen(s_base);
  if (strncmp(t, s_base, baseLen) != 0 || t[baseLen] != '/') return;
  const char *sub = t + baseLen + 1;
  if (!strcmp(sub, "mode/set")) {
    char v[16];
    const size_t n = len < sizeof(v) - 1 ? len : sizeof(v) - 1;
    memcpy(v, payload, n);
    v[n] = '\0';
    light::Mode m;
    if (light::parseMode(v, m)) light::setMode(m);
    return;
  }
  const bool ring = !strcmp(sub, "ring/set");
  if (!ring && strcmp(sub, "light/set") != 0) return;
  JsonDocument d;
  if (deserializeJson(d, payload, len)) return;
  light::Patch p;
  if (ring) {
    light::Ring &r = p.v.ring;
    if (d["state"].is<const char *>()) {
      p.mask |= light::Patch::RingOn;
      r.on = !strcasecmp(d["state"], "ON");
    }
    if (d["brightness"].is<int>()) {
      const int b = d["brightness"];
      p.mask |= light::Patch::RingBri;
      r.bri = b < 0 ? 0 : (b > 100 ? 100 : b);
    }
    if (d["color"]["h"].is<float>()) {
      p.mask |= light::Patch::RingHue | light::Patch::RingSat;
      r.hue = static_cast<uint16_t>(d["color"]["h"].as<float>() + 0.5f) % 360;
      const int s = static_cast<int>(d["color"]["s"].as<float>() + 0.5f);
      r.sat = s < 0 ? 0 : (s > 100 ? 100 : s);
    }
    if (d["effect"].is<const char *>() && light::parseEffect(d["effect"], r.effect)) p.mask |= light::Patch::RingEffect;
    if (p.mask) light::apply(p);
    return;
  }
  if (d["state"].is<const char *>()) {
    p.mask |= light::Patch::On;
    p.v.on = !strcasecmp(d["state"], "ON");
  }
  if (d["brightness"].is<int>()) {
    const int b = d["brightness"];
    if (b <= 0) {
      p.mask |= light::Patch::On;
      p.v.on = false;
    } else {
      p.mask |= light::Patch::Brightness;
      p.v.brightness = b > 100 ? 100 : b;
    }
  }
  if (d["color_temp"].is<int>()) {
    p.mask |= light::Patch::ColorTemp;
    p.v.colorTemp = d["color_temp"].as<int>();
  }
  if (p.mask) light::apply(p);  // a manual change: mode rules apply
}

bool connect() {
  const char *host = s_cfg.host;
  const uint16_t port = s_cfg.port ? s_cfg.port : MQTT_DEFAULT_PORT;
  s_client.setServer(host, port);
  const bool ok = s_client.connect(s_uid, s_cfg.user[0] ? s_cfg.user : nullptr,
                                   s_cfg.user[0] ? s_cfg.pass : nullptr, topic("status"), 1, true, "offline");
  if (!ok) return false;
  s_client.publish(topic("status"), "online", true);
  publishDiscovery();
  char t[128];
  snprintf(t, sizeof(t), "%s/light/set", s_base);
  s_client.subscribe(t);
  snprintf(t, sizeof(t), "%s/mode/set", s_base);
  s_client.subscribe(t);
  snprintf(t, sizeof(t), "%s/ring/set", s_base);
  s_client.subscribe(t);
  publishState();
  return true;
}

void reload() {
  Lock l;
  s_cfg = s_set;
  strlcpy(s_base, s_set.base[0] ? s_set.base : s_defBase, sizeof(s_base));
  strlcpy(s_prefix, s_set.prefix[0] ? s_set.prefix : MQTT_DEFAULT_PREFIX, sizeof(s_prefix));
  s_status.enabled = s_set.enabled && s_set.host[0];
  strlcpy(s_status.base, s_base, sizeof(s_status.base));
}

void task(void *) {
  s_client.setBufferSize(kBufferSize);
  s_client.setCallback(onMessage);
  s_client.setSocketTimeout(5);
  s_client.setKeepAlive(30);
  reload();
  uint32_t nextTryMs = 0, backoffS = MQTT_RETRY_MIN_S;
  uint32_t lastPubMs = 0, lastRev = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(50));
    if (s_reconfigure.exchange(false)) {
      if (s_client.connected()) {
        s_client.publish(topic("status"), "offline", true);
        s_client.disconnect();
      }
      reload();
      nextTryMs = millis();
      backoffS = MQTT_RETRY_MIN_S;
    }
    if (!s_cfg.enabled || !s_cfg.host[0]) {
      setState(s_cfg.enabled ? "no broker set" : "disabled");
      vTaskDelay(pdMS_TO_TICKS(450));
      continue;
    }
    if (WiFi.status() != WL_CONNECTED) {
      setState("waiting for Wi-Fi");
      vTaskDelay(pdMS_TO_TICKS(450));
      continue;
    }
    if (!s_client.connected()) {
      if (static_cast<int32_t>(millis() - nextTryMs) < 0) continue;
      setState("connecting");
      if (connect()) {
        Serial.printf("[mqtt] connected to %s:%u, base %s\n", s_cfg.host, s_cfg.port ? s_cfg.port : MQTT_DEFAULT_PORT,
                      s_base);
        setState("connected", 0, true);
        backoffS = MQTT_RETRY_MIN_S;
        lastPubMs = millis();
        lastRev = light::revision();
      } else {
        const int rc = s_client.state();
        Serial.printf("[mqtt] connect to %s failed (rc %d), retry in %u s\n", s_cfg.host, rc, static_cast<unsigned>(backoffS));
        setState("connect failed (rc %d)", rc);
        nextTryMs = millis() + backoffS * 1000UL;
        backoffS = backoffS * 2 > MQTT_RETRY_MAX_S ? MQTT_RETRY_MAX_S : backoffS * 2;
      }
      continue;
    }
    s_client.loop();
    const uint32_t now = millis();
    const uint32_t rev = light::revision();
    if ((rev != lastRev && now - lastPubMs >= MQTT_MIN_INTERVAL_MS) || now - lastPubMs >= MQTT_PERIODIC_S * 1000UL) {
      lastRev = rev;
      lastPubMs = now;
      publishState();
    }
  }
}

}  // namespace

const char *defaultBase() { return s_defBase; }

void begin(bool online) {
  s_mu = xSemaphoreCreateMutex();
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(s_uid, sizeof(s_uid), "terrarium_%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],
           mac[5]);
  snprintf(s_defBase, sizeof(s_defBase), "terrarium/%02x%02x%02x", mac[3], mac[4], mac[5]);
  load();
  strlcpy(s_status.state, "disabled", sizeof(s_status.state));
  if (online) xTaskCreate(task, "mqtt", 8192, nullptr, 2, nullptr);
}

Settings settings() {
  Lock l;
  return s_set;
}

bool setSettings(const Settings &s, char *err, size_t errLen) {
  if (s.enabled && !s.host[0]) {
    strlcpy(err, "a broker host is needed to enable MQTT", errLen);
    return false;
  }
  for (const char *t : {s.prefix, s.base}) {
    if (strpbrk(t, "#+") || (t[0] && (t[0] == '/' || t[strlen(t) - 1] == '/'))) {
      strlcpy(err, "topics must not contain # or + or start/end with /", errLen);
      return false;
    }
  }
  {
    Lock l;
    s_set = s;
  }
  save(s);
  s_reconfigure = true;
  return true;
}

Status status() {
  Lock l;
  return s_status;
}

}  // namespace mqtt_ha
