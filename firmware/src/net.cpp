#include "net.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <string.h>

#include <atomic>

#include "config.h"
#include "secrets.h"

namespace net {
namespace {

struct Cred {
  char ssid[33] = {};
  char pass[65] = {};
  const char *source = "";
};

SemaphoreHandle_t s_mu = nullptr;
Cred s_cands[3];  // saved, previous, built-in (deduplicated, in that order)
int s_numCands = 0;
int s_active = 0;
Cred s_saved, s_previous;
Status s_st;
Cred s_test;
uint32_t s_testDoneMs = 0;
std::atomic<uint8_t> s_lastReason{0};
std::atomic<bool> s_gotIp{false};

struct Lock {
  Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mu); }
};

bool builtInSet() { return strcmp(WIFI_SSID, "your-ssid") != 0 && WIFI_SSID[0]; }

void loadNvs() {
  Preferences p;
  if (!p.begin("wifi", false)) return;
  if (!p.isKey("ssid")) {
    p.end();
    return;
  }
  p.getString("ssid", s_saved.ssid, sizeof(s_saved.ssid));
  p.getString("pass", s_saved.pass, sizeof(s_saved.pass));
  p.getString("pssid", s_previous.ssid, sizeof(s_previous.ssid));
  p.getString("ppass", s_previous.pass, sizeof(s_previous.pass));
  p.end();
}

void saveNvs() {
  Preferences p;
  if (!p.begin("wifi", false)) return;
  p.putString("ssid", s_saved.ssid);
  p.putString("pass", s_saved.pass);
  p.putString("pssid", s_previous.ssid);
  p.putString("ppass", s_previous.pass);
  p.end();
}

// Rebuilds the candidate list. Caller holds the lock.
void buildCands() {
  s_numCands = 0;
  auto add = [](const char *ssid, const char *pass, const char *source) {
    if (!ssid[0]) return;
    for (int i = 0; i < s_numCands; ++i) {
      if (!strcmp(s_cands[i].ssid, ssid) && !strcmp(s_cands[i].pass, pass)) return;
    }
    Cred &c = s_cands[s_numCands++];
    strlcpy(c.ssid, ssid, sizeof(c.ssid));
    strlcpy(c.pass, pass, sizeof(c.pass));
    c.source = source;
  };
  add(s_saved.ssid, s_saved.pass, "saved");
  add(s_previous.ssid, s_previous.pass, "previous");
  if (builtInSet()) add(WIFI_SSID, WIFI_PASSWORD, "built-in");
  strlcpy(s_st.savedSsid, s_saved.ssid, sizeof(s_st.savedSsid));
  strlcpy(s_st.previousSsid, s_previous.ssid, sizeof(s_st.previousSsid));
  s_st.builtIn = builtInSet();
}

void connectTo(const char *ssid, const char *pass) {
  s_gotIp = false;
  s_lastReason = 0;
  // Stop the driver's own reconnect attempts first: begin() during one fails (ESP_ERR_WIFI_CONN).
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  delay(300);
  WiFi.setHostname(DEVICE_HOSTNAME);
  for (int i = 0; i < 3 && WiFi.begin(ssid, pass) == WL_CONNECT_FAILED; ++i) delay(500);
  WiFi.setAutoReconnect(true);
  Serial.printf("[net] connecting to \"%s\"\n", ssid);
}

const char *reasonText(uint8_t r) {
  switch (r) {
    case 0: return "no answer";
    case WIFI_REASON_NO_AP_FOUND: return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_EXPIRE: return "wrong password?";
    case WIFI_REASON_ASSOC_FAIL: return "association failed";
    default: return WiFi.disconnectReasonName(static_cast<wifi_err_reason_t>(r));
  }
}

void task(void *) {
  uint32_t lastOkMs = millis();
  uint32_t testStartMs = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    const uint32_t now = millis();
    Test t;
    {
      Lock l;
      t = s_st.test;
    }
    if (t == Test::Pending) {
      // Give the HTTP reply time to leave before the network goes away.
      vTaskDelay(pdMS_TO_TICKS(1000));
      Cred c;
      {
        Lock l;
        c = s_test;
        s_st.test = Test::Testing;
      }
      Serial.printf("[net] testing \"%s\" for up to %d s\n", c.ssid, WIFI_TEST_S);
      connectTo(c.ssid, c.pass);
      testStartMs = millis();
      continue;
    }
    if (t == Test::Testing) {
      if (WiFi.status() == WL_CONNECTED && s_gotIp) {
        Lock l;
        s_previous = s_cands[s_active];  // the network we came from
        s_saved = s_test;
        saveNvs();
        buildCands();
        s_active = 0;
        s_st.test = Test::Ok;
        snprintf(s_st.testMessage, sizeof(s_st.testMessage), "connected to \"%s\" as %s", s_test.ssid,
                 WiFi.localIP().toString().c_str());
        s_testDoneMs = now;
        lastOkMs = now;
        Serial.printf("[net] new network saved: %s\n", s_st.testMessage);
      } else if (now - testStartMs > WIFI_TEST_S * 1000UL) {
        Cred back;
        {
          Lock l;
          s_st.test = Test::Failed;
          snprintf(s_st.testMessage, sizeof(s_st.testMessage), "could not join \"%s\" (%s); kept \"%s\"",
                   s_test.ssid, reasonText(s_lastReason), s_cands[s_active].ssid);
          s_testDoneMs = now;
          back = s_cands[s_active];
        }
        Serial.printf("[net] test failed: %s\n", s_st.testMessage);
        connectTo(back.ssid, back.pass);
        lastOkMs = now;
      }
      continue;
    }
    if (WiFi.status() == WL_CONNECTED) {
      lastOkMs = now;
    } else if (now - lastOkMs > WIFI_ROTATE_S * 1000UL) {
      Cred c;
      {
        Lock l;
        if (s_numCands < 2) {
          lastOkMs = now;  // nothing to rotate to; auto-reconnect keeps trying
          continue;
        }
        s_active = (s_active + 1) % s_numCands;
        c = s_cands[s_active];
      }
      Serial.printf("[net] offline for %d s, trying the %s credentials\n", WIFI_ROTATE_S, c.source);
      connectTo(c.ssid, c.pass);
      lastOkMs = now;
    }
  }
}

}  // namespace

bool begin() {
  s_mu = xSemaphoreCreateMutex();
  loadNvs();
  Cred first;
  {
    Lock l;
    buildCands();
    if (!s_numCands) {
      Serial.println("[net] no Wi-Fi credentials (secrets.h placeholders, nothing saved); Wi-Fi disabled");
      return false;
    }
    first = s_cands[0];
  }
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    switch (event) {
      case ARDUINO_EVENT_WIFI_STA_GOT_IP:
        s_gotIp = true;
        Serial.printf("[net] online: %s  RSSI %d dBm  MAC %s\n", WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                      WiFi.macAddress().c_str());
        break;
      case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
        s_gotIp = false;
        s_lastReason = info.wifi_sta_disconnected.reason;
        Serial.printf("[net] disconnected, reason %u\n", info.wifi_sta_disconnected.reason);
        break;
      default:
        break;
    }
  });
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(DEVICE_HOSTNAME);
  WiFi.setSleep(false);  // modem sleep adds 100+ ms to every request from the knob
  WiFi.setAutoReconnect(true);
#ifdef LIGHT_IP
  {
    IPAddress ip, gw, mask, dns;
    ip.fromString(LIGHT_IP);
    gw.fromString(LIGHT_GATEWAY);
    mask.fromString(LIGHT_SUBNET);
    dns.fromString(LIGHT_DNS);
    WiFi.config(ip, gw, mask, dns);
  }
#endif
  WiFi.begin(first.ssid, first.pass);
  Serial.printf("[net] connecting to \"%s\" (%s)\n", first.ssid, first.source);
  xTaskCreate(task, "net", 4096, nullptr, 2, nullptr);
  return true;
}

bool online() { return WiFi.status() == WL_CONNECTED; }

Status status() {
  Status st;
  {
    Lock l;
    st = s_st;
    st.source = s_cands[s_active].source;
    if (st.test == Test::Ok || st.test == Test::Failed) st.testAgoS = (millis() - s_testDoneMs) / 1000;
  }
  st.online = online();
  if (st.online) strlcpy(st.ssid, WiFi.SSID().c_str(), sizeof(st.ssid));
  return st;
}

bool startTest(const char *ssid, const char *password, char *err, size_t errLen) {
  const size_t n = ssid ? strlen(ssid) : 0, pn = password ? strlen(password) : 0;
  if (n < 1 || n > 32) {
    strlcpy(err, "SSID must be 1-32 bytes", errLen);
    return false;
  }
  if (pn != 0 && (pn < 8 || pn > 63)) {
    strlcpy(err, "password must be empty (open network) or 8-63 characters", errLen);
    return false;
  }
  Lock l;
  if (s_st.test == Test::Pending || s_st.test == Test::Testing) {
    strlcpy(err, "a network test is already running", errLen);
    return false;
  }
  strlcpy(s_test.ssid, ssid, sizeof(s_test.ssid));
  strlcpy(s_test.pass, password ? password : "", sizeof(s_test.pass));
  s_test.source = "saved";
  strlcpy(s_st.testSsid, ssid, sizeof(s_st.testSsid));
  s_st.testMessage[0] = '\0';
  s_st.test = Test::Pending;
  return true;
}

const char *testName(Test t) {
  switch (t) {
    case Test::Pending: return "pending";
    case Test::Testing: return "testing";
    case Test::Ok: return "ok";
    case Test::Failed: return "failed";
    default: return "idle";
  }
}

}  // namespace net
