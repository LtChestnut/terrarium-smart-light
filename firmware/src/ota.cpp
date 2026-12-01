#include "ota.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <esp_app_format.h>
#include <esp_idf_version.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <string.h>

#include <atomic>
#include <memory>
#include <new>
#include <string>

#include "build_info.h"
#include "config.h"
#include "light.h"
#include "net.h"
#include "secrets.h"

#ifndef OTA_PASSWORD
#define OTA_PASSWORD "change-me"
#endif

// Our firmware tag: uploads must contain it, so a knob or bring-up image (which would happily
// mark itself valid) can't be installed by mistake. "TSL-FW|<version>|<build>|<git>|".
extern "C" __attribute__((used)) const char kFwTag[] = "TSL-FW|" FW_VERSION "|" FW_BUILD "|" FW_GIT "|";

// Arduino marks a new image valid at boot unless this returns true; ota::task does it once the
// image has proved itself.
extern "C" bool verifyRollbackLater() { return true; }

namespace ota {
namespace {

constexpr size_t kTagPrefix = 7;  // "TSL-FW|"
constexpr size_t kHeadBytes = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);

std::atomic<uint8_t> s_busy{0};  // 0 idle, 1 portal upload, 2 espota
std::atomic<bool> s_httpUp{false};
std::atomic<uint32_t> s_healthySince{0};
std::atomic<bool> s_pending{false};
uint8_t s_fails = 0;
uint32_t s_lockUntilMs = 0;
char s_rolledFrom[17] = {};  // label of a slot that failed to come up (since the last boot)
char s_rolledFw[64] = {};

const char *stateName(esp_ota_img_states_t st) {
  switch (st) {
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending verify";
    case ESP_OTA_IMG_INVALID:
    case ESP_OTA_IMG_ABORTED: return "invalid";
    case ESP_OTA_IMG_NEW: return "new";
    default: return "unknown";
  }
}

bool pendingVerify() {
  esp_ota_img_states_t st;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
         st == ESP_OTA_IMG_PENDING_VERIFY;
}

void nvsPut(const char *key, const char *val) {
  Preferences p;
  if (!p.begin("ota", false)) return;
  char cur[64] = {};
  if (p.isKey(key)) p.getString(key, cur, sizeof(cur));
  if (strcmp(cur, val) != 0) p.putString(key, val);
  p.end();
}

std::string nvsGet(const char *key) {
  Preferences p;
  char v[64] = {};
  if (p.begin("ota", false)) {
    if (p.isKey(key)) p.getString(key, v, sizeof(v));
    p.end();
  }
  return v;
}

// "0.3.0|2026-12-01 23:10|abc123|" -> "0.3.0 (2026-12-01 23:10, abc123)"
std::string pretty(const std::string &tag) {
  std::string parts[3];
  size_t i = 0, start = 0;
  for (int k = 0; k < 3; ++k) {
    i = tag.find('|', start);
    if (i == std::string::npos) return tag;
    parts[k] = tag.substr(start, i - start);
    start = i + 1;
  }
  return parts[0] + " (" + parts[1] + ", " + parts[2] + ")";
}

bool passwordOk(const char *given) {
  const char *want = OTA_PASSWORD;
  const size_t n = strlen(want), g = strlen(given);
  uint8_t diff = n != g;
  for (size_t i = 0; i < n; ++i) diff |= want[i] ^ (i < g ? given[i] : 0);  // constant time
  return diff == 0;
}

// Reads X-OTA-Password and wipes the buffer.
bool checkPw(httpd_req_t *req) {
  char pw[96] = {};
  const bool ok = httpd_req_get_hdr_value_str(req, "X-OTA-Password", pw, sizeof(pw)) == ESP_OK && passwordOk(pw);
  volatile char *p = pw;
  for (size_t i = 0; i < sizeof(pw); ++i) p[i] = 0;
  return ok;
}

bool lockedOut() { return s_lockUntilMs && static_cast<int32_t>(millis() - s_lockUntilMs) < 0; }

void noteFail() {
  if (++s_fails >= OTA_MAX_FAILS) {
    s_lockUntilMs = (millis() + OTA_LOCKOUT_S * 1000UL) | 1;
    s_fails = 0;
    Serial.println("[ota] too many wrong passwords: locked for 5 min");
  }
}

esp_err_t sendJson(httpd_req_t *req, const JsonDocument &d, const char *status, bool close = false) {
  std::string out;
  serializeJson(d, out);
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  if (close) httpd_resp_set_hdr(req, "Connection", "close");
  return httpd_resp_send(req, out.data(), out.size());
}

// Error reply + close the socket (ESP_FAIL), since the rest of the body is still unread.
esp_err_t failClose(httpd_req_t *req, const char *status, const char *msg) {
  JsonDocument d;
  d["error"] = msg;
  Serial.printf("[ota] upload rejected: %s\n", msg);
  sendJson(req, d, status, true);
  return ESP_FAIL;
}

void rebootSoon() {
  light::saveNow();
  xTaskCreate(
      [](void *) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
      },
      "reboot", 2048, nullptr, 1, nullptr);
}

void slotJson(const esp_partition_t *p, JsonObject o) {
  if (!p) return;
  o["label"] = p->label;
  o["size"] = p->size;
  esp_ota_img_states_t st;
  o["state"] = esp_ota_get_state_partition(p, &st) == ESP_OK ? stateName(st) : "empty";
  const std::string fw = nvsGet(p->label);
  if (!fw.empty()) o["fw"] = pretty(fw);
}

esp_err_t getOta(httpd_req_t *req) {
  JsonDocument d;
  d["enabled"] = enabled();
  d["busy"] = busy();
  d["fw"] = FW_VERSION;
  d["built"] = FW_BUILD;
  d["git"] = FW_GIT;
  d["tag"] = kFwTag + kTagPrefix;  // also keeps kFwTag in the image
  d["idf"] = esp_get_idf_version();
  slotJson(esp_ota_get_running_partition(), d["running"].to<JsonObject>());
  slotJson(esp_ota_get_next_update_partition(nullptr), d["next"].to<JsonObject>());
  if (s_pending) {
    const uint32_t since = s_healthySince;
    const uint32_t done = since ? (millis() - since) / 1000 : 0;
    d["verify_s"] = done >= OTA_HEALTHY_S ? 0 : OTA_HEALTHY_S - done;
  } else {
    d["verify_s"] = nullptr;
  }
  if (s_rolledFrom[0]) {
    JsonObject r = d["rolled_back"].to<JsonObject>();
    r["from"] = static_cast<const char *>(s_rolledFrom);
    r["fw"] = static_cast<const char *>(s_rolledFw);
  } else {
    d["rolled_back"] = nullptr;
  }
  d["rollback_possible"] = esp_ota_check_rollback_is_possible();
  return sendJson(req, d, HTTPD_200);
}

esp_err_t postOta(httpd_req_t *req) {
  if (!enabled()) return failClose(req, "403 Forbidden", "OTA is disabled: set OTA_PASSWORD in secrets.h");
  if (lockedOut()) return failClose(req, "429 Too Many Requests", "too many wrong passwords, wait 5 min");
  if (!checkPw(req)) {
    noteFail();
    vTaskDelay(pdMS_TO_TICKS(1000));
    return failClose(req, "403 Forbidden", "wrong or missing password");
  }
  s_fails = 0;
  if (strstr(req->uri, "check=1")) {  // password probe before a real upload
    JsonDocument d;
    d["ok"] = true;
    return sendJson(req, d, HTTPD_200);
  }
  uint8_t idle = 0;
  if (!s_busy.compare_exchange_strong(idle, 1)) return failClose(req, "409 Conflict", "an update is already running");
  struct Release {
    bool keep = false;
    ~Release() {
      if (!keep) {
        s_busy = 0;
        light::setUpdating(false);
      }
    }
  } rel;
  if (pendingVerify()) return failClose(req, "409 Conflict", "this firmware is still being verified; try again shortly");
  const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
  const size_t total = req->content_len;
  if (!target || total < OTA_MIN_IMAGE || total > target->size) {
    return failClose(req, "413 Payload Too Large", "image size doesn't fit the app slot");
  }
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[4096]);
  std::unique_ptr<uint8_t[]> win(new (std::nothrow) uint8_t[4096 + 80]);
  if (!buf || !win) return failClose(req, HTTPD_500, "out of memory");
  Serial.printf("[ota] portal upload: %u bytes -> %s\n", static_cast<unsigned>(total), target->label);
  light::saveNow();
  light::setUpdating(true);

  auto recvSome = [&](uint8_t *dst, size_t want) -> int {
    int timeouts = 0;
    for (;;) {
      const int n = httpd_req_recv(req, reinterpret_cast<char *>(dst), want);
      if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < OTA_RECV_TIMEOUTS) continue;
      return n;
    }
  };

  // 1) The image and app headers, before touching flash.
  size_t got = 0;
  while (got < kHeadBytes) {
    const int n = recvSome(buf.get() + got, kHeadBytes - got);
    if (n <= 0) return failClose(req, HTTPD_400, "upload interrupted");
    got += n;
  }
  const auto *hdr = reinterpret_cast<const esp_image_header_t *>(buf.get());
  const auto *desc = reinterpret_cast<const esp_app_desc_t *>(buf.get() + sizeof(esp_image_header_t) +
                                                              sizeof(esp_image_segment_header_t));
  if (hdr->magic != ESP_IMAGE_HEADER_MAGIC || hdr->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID ||
      desc->magic_word != ESP_APP_DESC_MAGIC_WORD) {
    return failClose(req, HTTPD_400, "not an app image for this chip (ESP32-C6)");
  }

  // 2) Write.
  esp_ota_handle_t h = 0;
  const esp_err_t be = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &h);
  if (be == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
    return failClose(req, "409 Conflict", "this firmware is still being verified; try again shortly");
  }
  if (be != ESP_OK) return failClose(req, HTTPD_500, "esp_ota_begin failed");
  char tag[64] = {};
  size_t tail = 0;  // bytes of the previous chunk kept at the start of `win` for the tag search
  size_t len = got;
  for (;;) {
    if (esp_ota_write(h, buf.get(), len) != ESP_OK) {
      esp_ota_abort(h);
      return failClose(req, HTTPD_500, "flash write failed");
    }
    const bool last = got >= total;
    if (!tag[0]) {  // look for the firmware tag in (tail of previous chunk + this chunk)
      memcpy(win.get() + tail, buf.get(), len);
      const size_t wlen = tail + len;
      for (size_t i = 0; i + kTagPrefix <= wlen; ++i) {
        if (win[i] == 'T' && memcmp(win.get() + i, kFwTag, kTagPrefix) == 0) {
          if (i + kTagPrefix + 63 > wlen && !last) break;  // too close to the end: next window
          size_t k = 0;
          for (size_t j = i + kTagPrefix; j < wlen && k < sizeof(tag) - 1 && win[j]; ++j) tag[k++] = win[j];
          tag[k] = '\0';
          break;
        }
      }
      tail = wlen < 80 ? wlen : 80;
      memmove(win.get(), win.get() + wlen - tail, tail);
    }
    if (last) break;
    const size_t want = total - got < 4096 ? total - got : 4096;
    const int n = recvSome(buf.get(), want);
    if (n <= 0) {
      esp_ota_abort(h);
      return failClose(req, HTTPD_400, "upload interrupted");
    }
    got += n;
    len = n;
  }

  // 3) Verify and select.
  const esp_err_t ee = esp_ota_end(h);  // checksum, SHA-256, segments
  if (ee != ESP_OK) {
    return failClose(req, HTTPD_400, ee == ESP_ERR_OTA_VALIDATE_FAILED ? "image failed validation" : "esp_ota_end failed");
  }
  if (!tag[0]) return failClose(req, HTTPD_400, "not Terrarium Light firmware (no firmware tag)");
  if (esp_ota_set_boot_partition(target) != ESP_OK) return failClose(req, HTTPD_500, "can't select the new image");
  nvsPut("try", tag);
  Serial.printf("[ota] portal upload OK: %s into %s, rebooting\n", pretty(tag).c_str(), target->label);
  JsonDocument d;
  d["ok"] = true;
  d["slot"] = target->label;
  d["fw"] = pretty(tag);
  sendJson(req, d, HTTPD_200, true);
  rel.keep = true;
  rebootSoon();
  return ESP_OK;
}

esp_err_t postRollback(httpd_req_t *req) {
  if (!enabled()) return failClose(req, "403 Forbidden", "OTA is disabled");
  if (lockedOut()) return failClose(req, "429 Too Many Requests", "too many wrong passwords, wait 5 min");
  if (!checkPw(req)) {
    noteFail();
    vTaskDelay(pdMS_TO_TICKS(1000));
    return failClose(req, "403 Forbidden", "wrong or missing password");
  }
  s_fails = 0;
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  esp_ota_img_states_t st;
  if (busy() || !esp_ota_check_rollback_is_possible() || !other ||
      esp_ota_get_state_partition(other, &st) != ESP_OK || st != ESP_OTA_IMG_VALID) {
    return failClose(req, "409 Conflict", "the other slot has no valid firmware");
  }
  if (esp_ota_set_boot_partition(other) != ESP_OK) return failClose(req, HTTPD_500, "can't select the other slot");
  Serial.printf("[ota] switching back to %s, rebooting\n", other->label);
  JsonDocument d;
  d["ok"] = true;
  d["slot"] = other->label;
  sendJson(req, d, HTTPD_200, true);
  rebootSoon();
  return ESP_OK;
}

void rollbackNow(void *) {
  Serial.println("[ota] new image never became healthy: rolling back");
  light::saveNow();
  esp_ota_mark_app_invalid_rollback_and_reboot();
}

void task(void *) {
  bool pending = pendingVerify();
  s_pending = pending;
  esp_timer_handle_t backstop = nullptr;
  if (pending) {
    Serial.printf("[ota] new image: marked valid after %d s of Wi-Fi + HTTP, else rolled back at %d s\n",
                  OTA_HEALTHY_S, OTA_VALIDATE_TIMEOUT_S);
    const esp_timer_create_args_t a = {rollbackNow, nullptr, ESP_TIMER_TASK, "ota_rb", false};
    if (esp_timer_create(&a, &backstop) == ESP_OK) {
      esp_timer_start_once(backstop, uint64_t(OTA_VALIDATE_TIMEOUT_S) * 1000000ULL);
    }
  }
  bool started = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(20));
    const bool up = net::online() && s_httpUp;
    if (pending) {
      if (!up) {
        s_healthySince = 0;
      } else if (!s_healthySince) {
        s_healthySince = millis() | 1;
      } else if (millis() - s_healthySince >= OTA_HEALTHY_S * 1000UL) {
        esp_ota_mark_app_valid_cancel_rollback();
        pending = false;
        s_pending = false;
        if (backstop) esp_timer_stop(backstop);
        nvsPut("try", "");
        Serial.println("[ota] image marked valid");
      }
      if (pending && millis() > OTA_VALIDATE_TIMEOUT_S * 1000UL) rollbackNow(nullptr);
      continue;  // no espota until this image is confirmed
    }
    if (!enabled()) continue;
    if (!started && net::online()) {
      ArduinoOTA.setHostname(DEVICE_HOSTNAME);
      ArduinoOTA.setPort(OTA_ESPOTA_PORT);
      ArduinoOTA.setPassword(OTA_PASSWORD);
      ArduinoOTA.setRebootOnSuccess(true);
      ArduinoOTA.onStart([]() {
        s_busy = 2;
        Serial.println("[ota] espota upload started");
        light::saveNow();
        light::setUpdating(true);
      });
      ArduinoOTA.onEnd([]() {
        Serial.printf("[ota] espota upload done, rebooting (ota stack high-water %u bytes)\n",
                      static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        light::saveNow();
      });
      ArduinoOTA.onError([](ota_error_t e) {
        Serial.printf("[ota] espota error %u\n", static_cast<unsigned>(e));
        s_busy = 0;
        light::setUpdating(false);
      });
      ArduinoOTA.begin();
      started = true;
      Serial.printf("[ota] espota on UDP %u, mDNS %s.local\n", OTA_ESPOTA_PORT, DEVICE_HOSTNAME);
    }
    if (started && s_busy != 1) ArduinoOTA.handle();  // blocks for a whole espota transfer
  }
}

}  // namespace

bool enabled() { return strcmp(OTA_PASSWORD, "change-me") != 0 && OTA_PASSWORD[0]; }
bool busy() { return s_busy != 0; }

void begin() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  nvsPut(running->label, kFwTag + kTagPrefix);  // the only record of what each slot holds
  const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
  if (bad) {
    strlcpy(s_rolledFrom, bad->label, sizeof(s_rolledFrom));
    const std::string tried = nvsGet("try");
    strlcpy(s_rolledFw, (tried.empty() ? nvsGet(bad->label) : pretty(tried)).c_str(), sizeof(s_rolledFw));
    Serial.printf("[ota] the image in %s didn't come up (%s); running %s\n", s_rolledFrom, s_rolledFw, running->label);
  }
  if (!enabled()) Serial.println("[ota] OTA_PASSWORD not set in secrets.h: network updates disabled");
  xTaskCreate(task, "ota", 6144, nullptr, 1, nullptr);
}

void registerHandlers(httpd_handle_t server) {
  static const httpd_uri_t kUris[] = {
      {"/api/ota", HTTP_GET, getOta, nullptr},
      {"/api/ota", HTTP_POST, postOta, nullptr},
      {"/api/ota/rollback", HTTP_POST, postRollback, nullptr},
  };
  bool ok = true;
  for (const httpd_uri_t &u : kUris) {
    if (httpd_register_uri_handler(server, &u) != ESP_OK) {
      Serial.printf("[ota] can't register %s\n", u.uri);
      ok = false;
    }
  }
  s_httpUp = ok;
}

}  // namespace ota
