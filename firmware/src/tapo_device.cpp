#include "tapo_device.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include <string.h>

#include "config.h"
#include "geo.h"
#include "light.h"
#include "power.h"
#include "schedule.h"

namespace tapo_device {
namespace {

// SmartErrorCode values as python-kasa names them.
constexpr int kOk = 0;
constexpr int kJsonDecodeFail = -1003;
constexpr int kParamsError = -1008;
constexpr int kUnknownMethod = -1010;

String b64(const char *s) {
  size_t n = 0;
  const size_t len = strlen(s);
  std::string out(4 * ((len + 2) / 3) + 1, '\0');
  mbedtls_base64_encode(reinterpret_cast<uint8_t *>(&out[0]), out.size(), &n,
                        reinterpret_cast<const uint8_t *>(s), len);
  out.resize(n);
  return String(out.c_str());
}

bool unb64(const char *s, char *out, size_t outLen) {
  size_t n = 0;
  if (mbedtls_base64_decode(reinterpret_cast<uint8_t *>(out), outLen - 1, &n,
                            reinterpret_cast<const uint8_t *>(s), strlen(s)) != 0)
    return false;
  out[n] = '\0';
  return true;
}

// Stable 40-hex-digit device id derived from the MAC (real devices use an opaque id).
String deviceId() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  uint8_t h[32];
  mbedtls_sha256(mac, sizeof(mac), h, 0);
  char hex[41];
  for (int i = 0; i < 20; ++i) snprintf(hex + 2 * i, 3, "%02X", h[i]);
  return hex;
}

String macDashes() {
  String m = WiFi.macAddress();  // AA:BB:CC:DD:EE:FF
  m.replace(':', '-');
  return m;
}

int signalLevel(int rssi) { return rssi > -50 ? 3 : rssi > -70 ? 2 : 1; }

void deviceInfo(JsonObject r) {
  const light::State st = light::get();  // in Auto: the scheduled output
  const power::Status ps = power::status();
  const int rssi = WiFi.RSSI();

  r["device_id"] = deviceId();
  r["fw_ver"] = FW_VERSION " terrarium";
  r["hw_ver"] = "1.0";
  r["type"] = TAPO_DEVICE_TYPE;
  r["model"] = TAPO_MODEL;
  r["mac"] = macDashes();
  r["hw_id"] = "";
  r["fw_id"] = "";
  r["oem_id"] = "";
  r["ip"] = WiFi.localIP().toString();
  r["time_diff"] = 0;
  r["ssid"] = b64(WiFi.SSID().c_str());
  r["rssi"] = rssi;
  r["signal_level"] = signalLevel(rssi);
  r["specs"] = "";
  r["lang"] = "en_US";
  r["avatar"] = "bulb";
  r["region"] = "";
  r["nickname"] = b64(st.nickname);
  r["has_set_location_info"] = false;

  // brightness is the white. A colour temperature away from native owns the ring (the tint), so
  // it's reported; otherwise a lit ring is reported as colour mode (color_temp 0) with its hue/sat.
  r["device_on"] = st.on || st.ring.on;  // lit at all (the ring alone counts)
  r["brightness"] = st.brightness;
  r["hue"] = st.ring.hue;
  r["saturation"] = st.ring.sat;
  r["color_temp"] = st.colorTemp == WHITE_NATIVE_K && st.ring.on ? 0 : st.colorTemp;
  JsonArray range = r["color_temp_range"].to<JsonArray>();
  range.add(CT_MIN_K);
  range.add(CT_MAX_K);
  r["dynamic_light_effect_enable"] = false;
  r["overheated"] = ps.overTemp;
  JsonObject def = r["default_states"].to<JsonObject>();
  def["type"] = "last_states";
  def["state"].to<JsonObject>();

  // Not part of the Tapo schema; clients ignore unknown keys. Handy for diagnostics.
  JsonObject x = r["terrarium"].to<JsonObject>();
  x["board_c"] = static_cast<int>(ps.boardC * 10) / 10.0f;
  x["ntc_fault"] = ps.ntcFault;
  x["thermal_factor"] = ps.thermalFactor;
  x["source"] = power::sourceName(ps.source);
  x["cc_mv"] = ps.ccMv;
  x["budget_ma"] = ps.budgetMa;
  x["led_ma"] = ps.lastEstimateMa;
  x["limited"] = ps.limited;
  x["native_k"] = WHITE_NATIVE_K;
  // device_on is true while either channel is lit; these say what each one is doing.
  x["white_on"] = st.on;
  x["ct"] = st.colorTemp;
  x["tint"] = st.colorTemp != WHITE_NATIVE_K;  // the CCT tint owns the ring (ring settings kept)

  // Modes and schedule (interface contract with the tapo_light_display knob).
  x["mode"] = light::modeName(light::mode());
  const schedule::Status ss = schedule::status();
  JsonObject sc = x["sched"].to<JsonObject>();
  sc["time_ok"] = ss.timeValid;
  sc["now"] = ss.now;
  sc["sunrise"] = ss.sunrise;
  sc["sunset"] = ss.sunset;
  sc["auto_bri"] = ss.active ? static_cast<int>(ss.brightness + 0.5f) : 0;
  sc["auto_ct"] = ss.ct;
  sc["next_min"] = ss.nextMin;
  sc["next_bri"] = ss.nextBri;
  JsonArray curve = sc["curve"].to<JsonArray>();
  for (uint8_t v : ss.curve) curve.add(v);
  x["ip_city"] = static_cast<const char *>(geo::info().city);

  JsonObject ring = x["ring"].to<JsonObject>();
  ring["on"] = st.ring.on;
  ring["bri"] = st.ring.bri;
  ring["hue"] = st.ring.hue;
  ring["sat"] = st.ring.sat;
  ring["effect"] = light::effectName(st.ring.effect);
  ring["speed"] = st.ring.speed;
  JsonArray fx = x["effects"].to<JsonArray>();
  for (uint8_t i = 0; i < uint8_t(light::Effect::Count); ++i) fx.add(light::effectName(light::Effect(i)));
}

// {on, bri, hue, sat, effect, speed}, any subset. The ring's brightness is its on/off state
// (0 = off); `on` maps to 0 / the last level. Colour, effect and speed don't switch it.
int setTerrariumRing(JsonObjectConst p) {
  light::Patch patch;
  light::Ring &r = patch.v.ring;
  if (!p["on"].isNull()) {
    if (!p["on"].is<bool>()) return kParamsError;
    patch.mask |= light::Patch::RingOn;
    r.on = p["on"];
  }
  if (!p["bri"].isNull()) {
    const int v = p["bri"] | -1;
    if (!p["bri"].is<int>() || v < 0 || v > 100) return kParamsError;
    patch.mask |= light::Patch::RingBri;
    r.bri = v;
  }
  if (!p["hue"].isNull()) {
    const int v = p["hue"] | -1;
    if (!p["hue"].is<int>() || v < 0 || v > 360) return kParamsError;
    patch.mask |= light::Patch::RingHue;
    r.hue = v;
  }
  if (!p["sat"].isNull()) {
    const int v = p["sat"] | -1;
    if (!p["sat"].is<int>() || v < 0 || v > 100) return kParamsError;
    patch.mask |= light::Patch::RingSat;
    r.sat = v;
  }
  if (!p["effect"].isNull()) {
    if (!light::parseEffect(p["effect"] | "", r.effect)) return kParamsError;
    patch.mask |= light::Patch::RingEffect;
  }
  if (!p["speed"].isNull()) {
    const int v = p["speed"] | -1;
    if (!p["speed"].is<int>() || v < 1 || v > 5) return kParamsError;
    patch.mask |= light::Patch::RingSpeed;
    r.speed = v;
  }
  if (!patch.mask) return kParamsError;
  light::apply(patch);
  return kOk;
}

int setTerrariumMode(JsonObjectConst p) {
  light::Mode m;
  if (!light::parseMode(p["mode"] | "", m)) return kParamsError;
  light::setMode(m);
  return kOk;
}

// Standard Tapo fields: device_on:true/brightness/color_temp (> 0) are the white, device_on:false
// is Off (everything); get_device_info's device_on is true while either channel is lit. hue/saturation
// (with color_temp 0 or absent) are the ring's colour and turn the ring on. A color_temp > 0
// leaves colour mode, as on a real bulb: the ring goes off so the white's tint shows.
int setDeviceInfo(JsonObjectConst p) {
  light::Patch patch;
  // device_on:false is "off for real" (the whole light: Off mode); device_on:true is the white.
  const bool allOff = p["device_on"].is<bool>() && !p["device_on"].as<bool>();
  if (p["device_on"].is<bool>() && !allOff) {
    patch.mask |= light::Patch::On;
    patch.v.on = true;
  }
  if (p["brightness"].is<int>()) {
    const int v = p["brightness"];
    if (v < 1 || v > 100) return kParamsError;
    patch.mask |= light::Patch::Brightness;
    patch.v.brightness = v;
  }
  if (p["hue"].is<int>()) {
    const int v = p["hue"];
    if (v < 0 || v > 360) return kParamsError;
    patch.mask |= light::Patch::RingHue;
    patch.v.ring.hue = v;
  }
  if (p["saturation"].is<int>()) {
    const int v = p["saturation"];
    if (v < 0 || v > 100) return kParamsError;
    patch.mask |= light::Patch::RingSat;
    patch.v.ring.sat = v;
  }
  if (patch.mask & (light::Patch::RingHue | light::Patch::RingSat)) {
    patch.mask |= light::Patch::RingOn;  // a Tapo colour shows it: the ring comes on at its last level
    patch.v.ring.on = true;
  }
  bool known = patch.mask != 0;
  if (p["color_temp"].is<int>()) {
    const int v = p["color_temp"];
    if (v < 0 || v > 10000) return kParamsError;
    known = true;
    if (v > 0 && !(patch.mask & (light::Patch::RingHue | light::Patch::RingSat))) {
      patch.mask |= light::Patch::ColorTemp;  // away from native it takes over the ring (the tint)
      patch.v.colorTemp = v;
    }
    // color_temp 0 just selects colour mode, which hue/saturation already do.
  }
  if (p["nickname"].is<const char *>()) {
    if (!unb64(p["nickname"], patch.v.nickname, sizeof(patch.v.nickname))) return kParamsError;
    patch.mask |= light::Patch::Nickname;
  }
  if (!known && !patch.mask && !allOff) return kParamsError;
  if (patch.mask) light::apply(patch);
  if (allOff) light::setMode(light::Mode::Off);
  return kOk;
}

void componentNego(JsonObject r) {
  static const struct {
    const char *id;
    int ver;
  } kComponents[] = {
      {"device", 2}, {"brightness", 1}, {"color", 1}, {"color_temperature", 1}, {"default_states", 1},
  };
  JsonArray list = r["component_list"].to<JsonArray>();
  for (const auto &c : kComponents) {
    JsonObject o = list.add<JsonObject>();
    o["id"] = c.id;
    o["ver_code"] = c.ver;
  }
}

void deviceUsage(JsonObject r) {
  for (const char *k : {"time_usage", "power_usage", "saved_power"}) {
    JsonObject o = r[k].to<JsonObject>();
    o["today"] = 0;
    o["past7"] = 0;
    o["past30"] = 0;
  }
}

// Runs one method; fills `result` and returns the error code.
int dispatch(const char *method, JsonObjectConst params, JsonObject result) {
  if (!method) return kParamsError;
  if (!strcmp(method, "get_device_info")) {
    deviceInfo(result);
    return kOk;
  }
  if (!strcmp(method, "set_device_info")) return setDeviceInfo(params);
  if (!strcmp(method, "set_terrarium_mode")) return setTerrariumMode(params);
  if (!strcmp(method, "set_terrarium_ring")) return setTerrariumRing(params);
  if (!strcmp(method, "component_nego")) {
    componentNego(result);
    return kOk;
  }
  if (!strcmp(method, "get_device_usage")) {
    deviceUsage(result);
    return kOk;
  }
  return kUnknownMethod;
}

}  // namespace

std::string handle(const char *request, size_t len) {
  JsonDocument req;
  JsonDocument resp;
  if (deserializeJson(req, request, len)) {
    resp["error_code"] = kJsonDecodeFail;
  } else {
    const char *method = req["method"];
    if (method && !strcmp(method, "multipleRequest")) {
      // python-kasa batches queries: {"requests":[{"method":..,"params":..},..]}
      JsonArray out = resp["result"]["responses"].to<JsonArray>();
      for (JsonObjectConst r : req["params"]["requests"].as<JsonArrayConst>()) {
        JsonObject o = out.add<JsonObject>();
        o["method"] = r["method"];
        const int ec = dispatch(r["method"], r["params"], o["result"].to<JsonObject>());
        o["error_code"] = ec;
        if (ec != kOk) o.remove("result");
      }
      resp["error_code"] = kOk;
    } else {
      const int ec = dispatch(method, req["params"], resp["result"].to<JsonObject>());
      if (ec != kOk) resp.remove("result");
      resp["error_code"] = ec;
      if (method && strcmp(method, "get_device_info") != 0) {
        Serial.printf("[tapo] %s -> %d\n", method, ec);
      }
    }
  }
  std::string out;
  serializeJson(resp, out);
  return out;
}

}  // namespace tapo_device
