#include "web.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_http_server.h>
#include <esp_timer.h>
#include <math.h>
#include <string.h>

#include <string>

#include "config.h"
#include "geo.h"
#include "light.h"
#include "white.h"
#include "mqtt_ha.h"
#include "net.h"
#include "ota.h"
#include "portal_gz.h"  // generated from web/index.html by scripts/embed_portal.py
#include "power.h"
#include "schedule.h"
#include "tapo_server.h"

namespace web {
namespace {

constexpr size_t kMaxJsonBody = 4096;

httpd_handle_t s_server = nullptr;

// ---- Helpers -------------------------------------------------------------------------------

// Note: ArduinoJson 7 stores a `const char (&)[N]` as a string literal (by pointer, length N-1),
// so char-array members of const structs are passed as static_cast<const char *> to be copied.

esp_err_t sendJson(httpd_req_t *req, const JsonDocument &doc, const char *status = HTTPD_200) {
  std::string out;
  serializeJson(doc, out);
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, out.data(), out.size());
}

esp_err_t sendError(httpd_req_t *req, const char *status, const char *msg) {
  JsonDocument d;
  d["error"] = msg;
  return sendJson(req, d, status);
}

// Reads and parses a JSON body. On failure it has already sent the error response.
bool readJson(httpd_req_t *req, JsonDocument &doc) {
  if (req->content_len == 0 || req->content_len > kMaxJsonBody) {
    sendError(req, HTTPD_400, "expected a JSON body (max 4 KB)");
    return false;
  }
  std::string body(req->content_len, '\0');
  size_t got = 0;
  int timeouts = 0;
  while (got < body.size()) {
    const int n = httpd_req_recv(req, &body[got], body.size() - got);
    if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 2) continue;
    if (n <= 0) {
      sendError(req, HTTPD_400, "body read failed");
      return false;
    }
    got += n;
  }
  if (deserializeJson(doc, body) || !doc.is<JsonObject>()) {
    sendError(req, HTTPD_400, "invalid JSON object");
    return false;
  }
  return true;
}

void ringJson(const light::Ring &r, JsonObject o) {
  o["on"] = r.on;
  o["bri"] = r.bri;
  o["hue"] = r.hue;
  o["sat"] = r.sat;
  o["effect"] = light::effectName(r.effect);
  o["speed"] = r.speed;
}

void lightJson(const light::State &st, JsonObject o) {
  o["on"] = st.on;
  o["brightness"] = st.brightness;
  o["ct"] = st.colorTemp;
  o["tint"] = st.colorTemp != WHITE_NATIVE_K;  // the CCT tint owns the ring (ring settings kept)
  o["native_ct"] = WHITE_NATIVE_K;
  ringJson(st.ring, o["ring"].to<JsonObject>());
}

float round1(float v) { return roundf(v * 10.0f) / 10.0f; }

void apJson(const net::Status &ns, JsonObject o) {
  o["active"] = ns.apActive;
  o["ssid"] = static_cast<const char *>(ns.apSsid);
  o["ip"] = WiFi.softAPIP().toString();
  o["clients"] = ns.apClients;
}

const char *polarName(solar::Polar p) {
  return p == solar::Polar::Day ? "day" : p == solar::Polar::Night ? "night" : "none";
}

// ---- Portal ----------------------------------------------------------------------------------

esp_err_t portal(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  return httpd_resp_send(req, reinterpret_cast<const char *>(kPortalGz), sizeof(kPortalGz));
}

// ---- GET /api/status -------------------------------------------------------------------------

esp_err_t getStatus(httpd_req_t *req) {
  const light::Snapshot sn = light::snapshot();
  const power::Status ps = power::status();
  const schedule::Status ss = schedule::status();
  const geo::Info gi = geo::info();
  const mqtt_ha::Status ms = mqtt_ha::status();

  JsonDocument d;
  d["name"] = static_cast<const char *>(sn.manual.nickname);
  d["fw"] = FW_VERSION;
  d["chip"] = ESP.getChipModel();
  d["uptime_s"] = static_cast<uint32_t>(esp_timer_get_time() / 1000000);
  d["heap_free"] = ESP.getFreeHeap();
  d["heap_min"] = ESP.getMinFreeHeap();
  d["ota_busy"] = ota::busy();
  d["mode"] = light::modeName(sn.mode);
  lightJson(sn.reported, d["light"].to<JsonObject>());
  lightJson(sn.manual, d["manual"].to<JsonObject>());
  JsonObject sc = d["scheduled"].to<JsonObject>();
  sc["valid"] = sn.sched.valid;
  sc["brightness"] = round1(sn.sched.brightness);
  sc["ct"] = sn.sched.ct;
  JsonObject sr = sc["ring"].to<JsonObject>();
  sr["active"] = sn.sched.ringValid;
  sr["bri"] = round1(sn.sched.ringBri);
  sr["hue"] = sn.sched.ringHue;
  sr["sat"] = sn.sched.ringSat;
  sr["effect"] = light::effectName(sn.sched.ringEffect);

  JsonObject pw = d["power"].to<JsonObject>();
  pw["source"] = power::sourceName(ps.source);
  pw["cc_mv"] = ps.ccMv;
  pw["budget_ma"] = ps.budgetMa;
  pw["led_ma"] = ps.lastEstimateMa;
  pw["limited"] = ps.limited;
  JsonObject th = d["thermal"].to<JsonObject>();
  th["board_c"] = round1(ps.boardC);
  th["factor"] = roundf(ps.thermalFactor * 100) / 100;
  // The same limit on the (perceptual) brightness sliders' scale: what a 100 % setting reaches.
  th["max_pct"] = static_cast<int>(100.0f * powf(ps.thermalFactor, 1.0f / GAMMA) + 0.5f);
  th["ntc_fault"] = ps.ntcFault;
  th["overtemp"] = ps.overTemp;
  th["derate_start_c"] = DERATE_START_C;  // the firmware's own limits (config.h), for the portal
  th["shutdown_c"] = SHUTDOWN_C;
  th["release_c"] = SHUTDOWN_RELEASE_C;
  th["parts_max_c"] = THERMAL_PARTS_MAX_C;
  const white::Pwm wp = white::pwm();  // the white's live PWM (diagnostics)
  JsonObject pwmJ = d["white_pwm"].to<JsonObject>();
  pwmJ["freq_hz"] = wp.freqHz;
  pwmJ["bits"] = wp.bits;
  pwmJ["counts"] = wp.counts;
  pwmJ["duty_pct"] = wp.counts * 100.0f / ((1u << wp.bits) - 1);

  JsonObject ck = d["clock"].to<JsonObject>();
  struct tm tm;
  time_t utc;
  ck["time_valid"] = geo::localNow(tm, utc);
  ck["free_running"] = ss.freeRunning;
  if (gi.timeValid) {
    char b[32];
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm);
    ck["local"] = b;
    ck["epoch"] = static_cast<uint32_t>(utc);
    ck["utc_offset_min"] = geo::utcOffsetMin(utc);
  }
  ck["minute"] = ss.now;
  ck["tz"] = static_cast<const char *>(gi.tzName);
  ck["posix"] = static_cast<const char *>(gi.posix);
  ck["tz_source"] = gi.tzSource;
  ck["sunrise"] = ss.sunrise;
  ck["sunset"] = ss.sunset;
  ck["noon"] = ss.noon;
  ck["polar"] = polarName(ss.polar);
  JsonArray ntp = ck["ntp"].to<JsonArray>();
  for (int i = 0; i < 3; ++i) {
    if (!gi.ntp[i][0]) continue;
    JsonObject o = ntp.add<JsonObject>();
    o["server"] = static_cast<const char *>(gi.ntp[i]);
    o["reach"] = gi.ntpReach[i];
  }

  JsonObject lo = d["location"].to<JsonObject>();
  lo["have"] = gi.haveLocation;
  lo["source"] = gi.manualLocation ? "manual" : !gi.haveLocation ? "none" : gi.fromCache ? "cache" : "auto";
  lo["lat"] = gi.lat;
  lo["lon"] = gi.lon;
  lo["city"] = static_cast<const char *>(gi.city);
  lo["country"] = static_cast<const char *>(gi.country);
  lo["ip_tz"] = static_cast<const char *>(gi.ipTz);
  lo["fetched_at"] = gi.fetchedAt;
  lo["fetching"] = gi.fetching;
  lo["error"] = static_cast<const char *>(gi.lastError);

  JsonObject sch = d["schedule"].to<JsonObject>();
  sch["active"] = ss.active;
  sch["brightness"] = round1(ss.brightness);
  sch["ct"] = ss.ct;
  sch["seg_from"] = ss.segFrom;
  sch["seg_to"] = ss.segTo;
  sch["next_min"] = ss.nextMin;
  sch["next_bri"] = ss.nextBri;
  sch["next_ct"] = ss.nextCt;
  sch["next_at"] = static_cast<uint32_t>(ss.nextAt);
  const char *preset = schedule::matchingPreset();
  sch["preset"] = preset ? preset : "custom";
  JsonArray curve = sch["curve"].to<JsonArray>();
  for (uint8_t v : ss.curve) curve.add(v);

  JsonObject nw = d["network"].to<JsonObject>();
  nw["online"] = WiFi.status() == WL_CONNECTED;
  nw["ssid"] = WiFi.SSID();
  nw["rssi"] = WiFi.RSSI();
  nw["ip"] = WiFi.localIP().toString();
  nw["mac"] = WiFi.macAddress();
  nw["hostname"] = WiFi.getHostname();
  const net::Status ns = net::status();
  nw["source"] = ns.source;
  nw["test"] = net::testName(ns.test);
  apJson(ns, nw["ap"].to<JsonObject>());

  JsonObject mq = d["mqtt"].to<JsonObject>();
  mq["enabled"] = ms.enabled;
  mq["connected"] = ms.connected;
  mq["state"] = static_cast<const char *>(ms.state);
  mq["base_topic"] = static_cast<const char *>(ms.base);

  JsonObject lim = d["limits"].to<JsonObject>();
  lim["ct_min"] = CT_MIN_K;
  lim["ct_max"] = CT_MAX_K;
  lim["native_k"] = WHITE_NATIVE_K;
  lim["min_duty"] = WHITE_MIN_DUTY;
  lim["max_points"] = SCHEDULE_MAX_POINTS;
  JsonArray fx = lim["effects"].to<JsonArray>();
  for (uint8_t i = 0; i < uint8_t(light::Effect::Count); ++i) fx.add(light::effectName(light::Effect(i)));
  return sendJson(req, d);
}

// ---- GET /api/temps: the last hour of board temperature ---------------------------------------

esp_err_t getTemps(httpd_req_t *req) {
  static int16_t log[TEMP_LOG_N];  // static: the server has one task, and this spares its stack
  uint32_t ageMs = 0;
  const int n = power::tempHistory(log, ageMs);
  JsonDocument d;
  d["interval_s"] = TEMP_LOG_S;
  d["age_s"] = ageMs / 1000;
  JsonArray c = d["c"].to<JsonArray>();
  for (int i = 0; i < n; ++i) {
    if (log[i] == power::kTempNone) c.add(nullptr);
    else c.add(round1(log[i] / 10.0f));
  }
  return sendJson(req, d);
}

// ---- POST /api/mode, POST /api/light --------------------------------------------------------

esp_err_t postMode(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  light::Mode m;
  if (!light::parseMode(in["mode"] | "", m)) return sendError(req, HTTPD_400, "mode must be off, manual or auto");
  light::setMode(m);
  JsonDocument d;
  d["mode"] = light::modeName(light::mode());
  lightJson(light::get(), d["light"].to<JsonObject>());
  return sendJson(req, d);
}

// Ring fields from {on, bri, hue, sat, effect, speed} (any subset) into a patch. False + message
// on a bad value.
bool ringPatch(JsonObjectConst in, light::Patch &p, const char *&err) {
  light::Ring &r = p.v.ring;
  if (in["on"].is<bool>()) {
    p.mask |= light::Patch::RingOn;
    r.on = in["on"];
  }
  if (!in["bri"].isNull()) {
    const int v = in["bri"] | -1;
    if (v < 0 || v > 100) return err = "ring bri 0..100", false;
    p.mask |= light::Patch::RingBri;
    r.bri = v;
  }
  if (!in["hue"].isNull()) {
    const int v = in["hue"] | -1;
    if (v < 0 || v > 360) return err = "ring hue 0..360", false;
    p.mask |= light::Patch::RingHue;
    r.hue = v;
  }
  if (!in["sat"].isNull()) {
    const int v = in["sat"] | -1;
    if (v < 0 || v > 100) return err = "ring sat 0..100", false;
    p.mask |= light::Patch::RingSat;
    r.sat = v;
  }
  if (!in["effect"].isNull()) {
    if (!light::parseEffect(in["effect"] | "", r.effect)) return err = "unknown effect", false;
    p.mask |= light::Patch::RingEffect;
  }
  if (!in["speed"].isNull()) {
    const int v = in["speed"] | -1;
    if (v < 1 || v > 5) return err = "ring speed 1..5", false;
    p.mask |= light::Patch::RingSpeed;
    r.speed = v;
  }
  return true;
}

esp_err_t lightReply(httpd_req_t *req, const light::State &st) {
  JsonDocument d;
  d["mode"] = light::modeName(light::mode());
  lightJson(st, d["light"].to<JsonObject>());
  return sendJson(req, d);
}

// The white: {on, brightness, ct}. For compatibility hue/saturation set the ring's colour.
esp_err_t postLight(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  light::Patch p;
  if (in["on"].is<bool>()) {
    p.mask |= light::Patch::On;
    p.v.on = in["on"];
  }
  if (in["brightness"].is<int>()) {
    const int v = in["brightness"];
    if (v < 0 || v > 100) return sendError(req, HTTPD_400, "brightness 0..100");
    if (v == 0) {
      p.mask |= light::Patch::On;
      p.v.on = false;
    } else {
      p.mask |= light::Patch::Brightness;
      p.v.brightness = v;
    }
  }
  if (in["ct"].is<int>()) {
    const int v = in["ct"];
    if (v < CT_MIN_K || v > CT_MAX_K) return sendError(req, HTTPD_400, "ct 2500..6500");
    p.mask |= light::Patch::ColorTemp;
    p.v.colorTemp = v;
  }
  if (in["hue"].is<int>() || in["saturation"].is<int>()) {
    JsonDocument r;
    if (in["hue"].is<int>()) r["hue"] = in["hue"];
    if (in["saturation"].is<int>()) r["sat"] = in["saturation"];
    const char *err = nullptr;
    if (!ringPatch(r.as<JsonObjectConst>(), p, err)) return sendError(req, HTTPD_400, err);
  }
  if (!p.mask) return sendError(req, HTTPD_400, "nothing to change (on, brightness, ct)");
  return lightReply(req, light::apply(p));  // a manual change: mode rules apply
}

// The ring: {on, bri, hue, sat, effect, speed}, any subset.
esp_err_t postRing(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  light::Patch p;
  const char *err = nullptr;
  if (!ringPatch(in.as<JsonObjectConst>(), p, err)) return sendError(req, HTTPD_400, err);
  if (!p.mask) return sendError(req, HTTPD_400, "nothing to change (on, bri, hue, sat, effect, speed)");
  return lightReply(req, light::apply(p));
}

// ---- /api/wifi -----------------------------------------------------------------------------------

esp_err_t getWifi(httpd_req_t *req) {
  const net::Status ns = net::status();
  JsonDocument d;
  d["online"] = ns.online;
  d["ssid"] = static_cast<const char *>(ns.ssid);
  d["rssi"] = WiFi.RSSI();
  d["ip"] = WiFi.localIP().toString();
  d["hostname"] = DEVICE_HOSTNAME;
  d["source"] = ns.source;
  d["saved_ssid"] = static_cast<const char *>(ns.savedSsid);
  d["previous_ssid"] = static_cast<const char *>(ns.previousSsid);
  d["built_in"] = ns.builtIn;
  JsonObject t = d["test"].to<JsonObject>();
  t["state"] = net::testName(ns.test);
  t["ssid"] = static_cast<const char *>(ns.testSsid);
  t["message"] = static_cast<const char *>(ns.testMessage);
  t["ago_s"] = ns.testAgoS;
  t["timeout_s"] = WIFI_TEST_S;
  apJson(ns, d["ap"].to<JsonObject>());
  return sendJson(req, d);
}

esp_err_t postWifi(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  char err[80];
  if (!net::startTest(in["ssid"] | "", in["password"] | "", err, sizeof(err))) return sendError(req, HTTPD_400, err);
  JsonDocument d;
  d["ok"] = true;
  d["timeout_s"] = WIFI_TEST_S;
  return sendJson(req, d, "202 Accepted");
}

// Nearby networks. ?refresh=1 starts a new scan; while one runs, {"scanning":true}.
esp_err_t getScan(httpd_req_t *req) {
  char q[32] = {}, v[4] = {};
  const bool refresh = httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
                       httpd_query_key_value(q, "refresh", v, sizeof(v)) == ESP_OK && v[0] == '1';
  int n = WiFi.scanComplete();
  if (refresh && n != WIFI_SCAN_RUNNING) {
    WiFi.scanDelete();
    n = WIFI_SCAN_FAILED;
  }
  JsonDocument d;
  if (n == WIFI_SCAN_FAILED) {
    const net::Status ns = net::status();
    if (ns.test == net::Test::Pending || ns.test == net::Test::Testing) return sendError(req, "409 Conflict", "testing a network");
    WiFi.scanNetworks(true);
    n = WIFI_SCAN_RUNNING;
  }
  d["scanning"] = n == WIFI_SCAN_RUNNING;
  JsonArray list = d["networks"].to<JsonArray>();
  for (int i = 0; i < n; ++i) {
    const String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    bool dup = false;  // one entry per SSID (the strongest comes first)
    for (JsonObject o : list) dup |= ssid == (o["ssid"] | "");
    if (dup) continue;
    JsonObject o = list.add<JsonObject>();
    o["ssid"] = ssid;
    o["rssi"] = WiFi.RSSI(i);
    o["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    o["channel"] = WiFi.channel(i);
  }
  return sendJson(req, d);
}

// ---- /api/schedule ---------------------------------------------------------------------------

esp_err_t scheduleReply(httpd_req_t *req) {
  JsonDocument d;
  schedule::toJson(schedule::program(), d["points"].to<JsonArray>());
  const char *preset = schedule::matchingPreset();
  d["preset"] = preset ? preset : "custom";
  JsonArray ps = d["presets"].to<JsonArray>();
  for (const schedule::Preset *p = schedule::presets(); p->id; ++p) {
    JsonObject o = ps.add<JsonObject>();
    o["id"] = p->id;
    o["title"] = p->title;
  }
  d["max_points"] = SCHEDULE_MAX_POINTS;
  return sendJson(req, d);
}

esp_err_t getSchedule(httpd_req_t *req) { return scheduleReply(req); }

esp_err_t putSchedule(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  schedule::Program p;
  char err[96];
  if (!schedule::fromJson(in["points"].as<JsonArrayConst>(), p, err, sizeof(err)) ||
      !schedule::setProgram(p, err, sizeof(err))) {
    return sendError(req, HTTPD_400, err);
  }
  return scheduleReply(req);
}

esp_err_t postPreset(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  if (!schedule::applyPreset(in["name"] | "")) return sendError(req, HTTPD_400, "unknown preset");
  return scheduleReply(req);
}

// ---- /api/settings ---------------------------------------------------------------------------

esp_err_t settingsReply(httpd_req_t *req) {
  const geo::Settings gs = geo::settings();
  const geo::Info gi = geo::info();
  const mqtt_ha::Settings ms = mqtt_ha::settings();
  JsonDocument d;
  d["name"] = static_cast<const char *>(light::snapshot().manual.nickname);
  d["hostname"] = DEVICE_HOSTNAME;
  JsonObject lo = d["location"].to<JsonObject>();
  lo["mode"] = gs.manualLocation ? "manual" : "auto";
  lo["lat"] = gs.lat;
  lo["lon"] = gs.lon;
  lo["tz"] = static_cast<const char *>(gs.tz);
  JsonObject det = lo["detected"].to<JsonObject>();
  det["city"] = static_cast<const char *>(gi.city);
  det["country"] = static_cast<const char *>(gi.country);
  det["timezone"] = static_cast<const char *>(gi.ipTz);
  det["fetched_at"] = gi.fetchedAt;
  JsonObject mq = d["mqtt"].to<JsonObject>();
  mq["enabled"] = ms.enabled;
  mq["host"] = static_cast<const char *>(ms.host);
  mq["port"] = ms.port ? ms.port : MQTT_DEFAULT_PORT;
  mq["user"] = static_cast<const char *>(ms.user);
  mq["password_set"] = ms.pass[0] != '\0';
  mq["prefix"] = ms.prefix[0] ? ms.prefix : MQTT_DEFAULT_PREFIX;
  mq["base_topic"] = ms.base[0] ? ms.base : mqtt_ha::defaultBase();
  mq["default_base_topic"] = mqtt_ha::defaultBase();
  return sendJson(req, d);
}

esp_err_t getSettings(httpd_req_t *req) { return settingsReply(req); }

// Copies a JSON string into a fixed buffer. False if it's too long.
bool copyStr(JsonVariantConst v, char *out, size_t len) {
  const char *s = v | "";
  if (strlen(s) >= len) return false;
  strlcpy(out, s, len);
  return true;
}

esp_err_t putSettings(httpd_req_t *req) {
  JsonDocument in;
  if (!readJson(req, in)) return ESP_OK;
  char err[96];

  if (in["name"].is<const char *>()) {
    light::Patch p;
    const char *name = in["name"];
    if (!*name || strlen(name) >= sizeof(p.v.nickname)) return sendError(req, HTTPD_400, "name: 1..47 bytes");
    p.mask = light::Patch::Nickname;
    strlcpy(p.v.nickname, name, sizeof(p.v.nickname));
    light::apply(p);  // not a manual light change: the mode stays
  }

  JsonObjectConst lo = in["location"];
  if (!lo.isNull()) {
    geo::Settings gs = geo::settings();
    if (lo["mode"].is<const char *>()) gs.manualLocation = !strcmp(lo["mode"], "manual");
    if (lo["lat"].is<float>()) gs.lat = lo["lat"];
    if (lo["lon"].is<float>()) gs.lon = lo["lon"];
    if (lo["tz"].is<const char *>() && !copyStr(lo["tz"], gs.tz, sizeof(gs.tz))) {
      return sendError(req, HTTPD_400, "tz too long");
    }
    if (!geo::setSettings(gs, err, sizeof(err))) return sendError(req, HTTPD_400, err);
  }

  JsonObjectConst mq = in["mqtt"];
  if (!mq.isNull()) {
    mqtt_ha::Settings ms = mqtt_ha::settings();
    if (mq["enabled"].is<bool>()) ms.enabled = mq["enabled"];
    if (mq["port"].is<int>()) {
      const int port = mq["port"];
      if (port < 1 || port > 65535) return sendError(req, HTTPD_400, "mqtt.port 1..65535");
      ms.port = port;
    }
    struct {
      const char *key;
      char *dst;
      size_t len;
    } fields[] = {{"host", ms.host, sizeof(ms.host)},       {"user", ms.user, sizeof(ms.user)},
                  {"password", ms.pass, sizeof(ms.pass)},   {"prefix", ms.prefix, sizeof(ms.prefix)},
                  {"base_topic", ms.base, sizeof(ms.base)}};
    for (auto &f : fields) {
      if (!mq[f.key].is<const char *>()) continue;  // absent: unchanged (the password is write-only)
      if (!copyStr(mq[f.key], f.dst, f.len)) {
        snprintf(err, sizeof(err), "mqtt.%s too long", f.key);
        return sendError(req, HTTPD_400, err);
      }
    }
    if (!mqtt_ha::setSettings(ms, err, sizeof(err))) return sendError(req, HTTPD_400, err);
  }
  return settingsReply(req);
}

esp_err_t postGeolocate(httpd_req_t *req) {
  geo::requestRefresh();
  JsonDocument d;
  d["ok"] = true;
  return sendJson(req, d, "202 Accepted");
}

// While the setup access point is up, every name resolves to it (net's DNS server), so phones'
// connectivity checks (generate_204, hotspot-detect.html, ...) land here: send them to the portal,
// which makes the phone offer it as a "sign in to network" page.
bool captive(httpd_req_t *req) {
  if (!net::apActive()) return false;
  char host[64] = {};
  if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
  if (char *colon = strchr(host, ':')) *colon = '\0';
  const String apIp = WiFi.softAPIP().toString(), staIp = WiFi.localIP().toString();
  return strcasecmp(host, apIp.c_str()) && strcasecmp(host, staIp.c_str()) && strcasecmp(host, DEVICE_HOSTNAME) &&
         strcasecmp(host, DEVICE_HOSTNAME ".local");
}

esp_err_t notFound(httpd_req_t *req, httpd_err_code_t) {
  if (captive(req)) {
    const std::string to = "http://" + std::string(WiFi.softAPIP().toString().c_str()) + "/";
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", to.c_str());
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, nullptr, 0);
  }
  return sendError(req, HTTPD_404, "not found");
}

}  // namespace

void begin() {
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = 80;
  cfg.max_open_sockets = HTTP_MAX_SOCKETS;
  cfg.lru_purge_enable = true;
  cfg.max_uri_handlers = 24;
  cfg.stack_size = 10240;  // KLAP crypto + JSON replies
  cfg.recv_wait_timeout = 5;
  cfg.send_wait_timeout = 5;
  if (httpd_start(&s_server, &cfg) != ESP_OK) {
    Serial.println("[web] httpd_start failed");
    return;
  }
  tapo_server::begin(s_server);
  static const httpd_uri_t kUris[] = {
      {"/", HTTP_GET, portal, nullptr},
      {"/api/status", HTTP_GET, getStatus, nullptr},
      {"/api/temps", HTTP_GET, getTemps, nullptr},
      {"/api/mode", HTTP_POST, postMode, nullptr},
      {"/api/light", HTTP_POST, postLight, nullptr},
      {"/api/ring", HTTP_POST, postRing, nullptr},
      {"/api/wifi", HTTP_GET, getWifi, nullptr},
      {"/api/wifi", HTTP_POST, postWifi, nullptr},
      {"/api/wifi/scan", HTTP_GET, getScan, nullptr},
      {"/api/schedule", HTTP_GET, getSchedule, nullptr},
      {"/api/schedule", HTTP_PUT, putSchedule, nullptr},
      {"/api/schedule/preset", HTTP_POST, postPreset, nullptr},
      {"/api/settings", HTTP_GET, getSettings, nullptr},
      {"/api/settings", HTTP_PUT, putSettings, nullptr},
      {"/api/geolocate", HTTP_POST, postGeolocate, nullptr},
  };
  for (const httpd_uri_t &u : kUris) {
    if (httpd_register_uri_handler(s_server, &u) != ESP_OK) Serial.printf("[web] can't register %s\n", u.uri);
  }
  ota::registerHandlers(s_server);
  httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, notFound);
  Serial.printf("[web] HTTP server on port 80 (portal %u bytes gzip)\n", static_cast<unsigned>(sizeof(kPortalGz)));
}

}  // namespace web
