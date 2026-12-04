#include "net.h"

#include <Arduino.h>
#include <DNSServer.h>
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
std::atomic<bool> s_ap{false};
char s_apSsid[33] = {};  // set once in begin()
DNSServer s_dns;         // captive portal: every name resolves to the access point (AsyncUDP)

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

// Station idle: no connection attempts, so the access point stays on its channel. (Connecting
// scans every channel, which the phones on the access point notice.)
void staIdle() {
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  s_gotIp = false;
}

void startAp() {
  staIdle();
  if (!WiFi.softAP(s_apSsid, WIFI_AP_PASSWORD)) {
    Serial.println("[net] can't start the setup access point");
    return;
  }
  const IPAddress apIp(WIFI_AP_IP);
  WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0));
  s_dns.setErrorReplyCode(DNSReplyCode::NoError);
  s_dns.start(53, "*", WiFi.softAPIP());
  WiFi.scanNetworks(true);  // so the portal's network list is ready
  s_ap = true;
  Serial.printf("[net] setup access point \"%s\" (password \"%s\") at http://%s/\n", s_apSsid, WIFI_AP_PASSWORD,
                WiFi.softAPIP().toString().c_str());
}

void stopAp() {
  s_ap = false;
  s_dns.stop();
  WiFi.softAPdisconnect(true);  // back to station only
  WiFi.setAutoReconnect(true);
  Serial.println("[net] setup access point closed");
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
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD: return "security mismatch (password missing?)";
    default: {
      const char *name = WiFi.disconnectReasonName(static_cast<wifi_err_reason_t>(r));
      if (name && *name) return name;
      static char num[16];  // only the net task formats messages
      snprintf(num, sizeof(num), "reason %u", r);
      return num;
    }
  }
}

bool due(uint32_t now, uint32_t at) { return static_cast<int32_t>(now - at) >= 0; }

void task(void *) {
  uint32_t lastOkMs = millis();  // station mode: last time we were online
  uint32_t testStartMs = 0;
  uint32_t retryAtMs = 0;        // access point: next try at the stored networks
  uint32_t attemptStartMs = 0;   // access point: a try is running (0 = none)
  uint32_t holdApUntilMs = 0;    // access point: online, but keep it up until then (0 = no hold)
  bool upSeen = false;           // access point: the station's connection has been handled
  bool noCreds;
  {
    Lock l;
    noCreds = !s_numCands;
  }
  if (noCreds) startAp();
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    const uint32_t now = millis();
    Test t;
    int numCands;
    {
      Lock l;
      t = s_st.test;
      numCands = s_numCands;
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
      attemptStartMs = 0;
      connectTo(c.ssid, c.pass);
      testStartMs = millis();
      continue;
    }
    if (t == Test::Testing) {
      if (WiFi.status() == WL_CONNECTED && s_gotIp) {
        Lock l;
        if (s_numCands) s_previous = s_cands[s_active];  // the network we came from
        s_saved = s_test;
        saveNvs();
        buildCands();
        s_active = 0;
        s_st.test = Test::Ok;
        snprintf(s_st.testMessage, sizeof(s_st.testMessage), "connected to \"%s\" as %s", s_test.ssid,
                 WiFi.localIP().toString().c_str());
        s_testDoneMs = now;
        lastOkMs = now;
        // The portal is on the access point: keep it up so the page can show the new address.
        if (s_ap) holdApUntilMs = (now + WIFI_AP_LINGER_S * 1000UL) | 1;
        upSeen = false;
        Serial.printf("[net] new network saved: %s\n", s_st.testMessage);
      } else if (now - testStartMs > WIFI_TEST_S * 1000UL) {
        Cred back;
        {
          Lock l;
          s_st.test = Test::Failed;
          if (s_ap || !numCands) {
            snprintf(s_st.testMessage, sizeof(s_st.testMessage), "could not join \"%s\" (%s)", s_test.ssid,
                     reasonText(s_lastReason));
          } else {
            snprintf(s_st.testMessage, sizeof(s_st.testMessage), "could not join \"%s\" (%s); kept \"%s\"",
                     s_test.ssid, reasonText(s_lastReason), s_cands[s_active].ssid);
            back = s_cands[s_active];
          }
          s_testDoneMs = now;
        }
        Serial.printf("[net] test failed: %s\n", s_st.testMessage);
        if (back.ssid[0]) {
          connectTo(back.ssid, back.pass);  // the access point opens if this fails too
        } else {
          staIdle();
          retryAtMs = now + WIFI_AP_RETRY_S * 1000UL;
        }
        lastOkMs = now;
      }
      continue;
    }

    const bool up = WiFi.status() == WL_CONNECTED && s_gotIp;
    if (!s_ap) {
      if (up) {
        lastOkMs = now;
      } else if (now - lastOkMs > WIFI_AP_AFTER_S * 1000UL) {
        Serial.printf("[net] offline for %d s\n", WIFI_AP_AFTER_S);
        startAp();
        retryAtMs = now + WIFI_AP_RETRY_S * 1000UL;
        attemptStartMs = 0;
        holdApUntilMs = 0;
        upSeen = false;
      }
      continue;
    }

    // Setup access point up.
    const uint8_t clients = WiFi.softAPgetStationNum();
    if (up) {
      attemptStartMs = 0;
      if (!upSeen) {
        upSeen = true;
        // Someone is on the access point: give them time to read the new address.
        if (!holdApUntilMs && clients) holdApUntilMs = (now + WIFI_AP_LINGER_S * 1000UL) | 1;
      }
      if (!holdApUntilMs || due(now, holdApUntilMs)) {
        stopAp();
        holdApUntilMs = 0;
        upSeen = false;
        lastOkMs = now;
      }
      continue;
    }
    upSeen = false;
    holdApUntilMs = 0;
    if (attemptStartMs) {
      if (clients || now - attemptStartMs > WIFI_TEST_S * 1000UL) {
        Serial.printf("[net] %s\n", clients ? "a device joined the access point: try stopped" : "no luck");
        staIdle();
        attemptStartMs = 0;
        retryAtMs = now + WIFI_AP_RETRY_S * 1000UL;
        Lock l;
        if (s_numCands) s_active = (s_active + 1) % s_numCands;  // next time, the next network
      }
      continue;
    }
    if (!clients && numCands && due(now, retryAtMs)) {
      Cred c;
      {
        Lock l;
        if (s_active >= s_numCands) s_active = 0;
        c = s_cands[s_active];
      }
      Serial.printf("[net] access point idle: trying the %s network\n", c.source);
      connectTo(c.ssid, c.pass);
      attemptStartMs = now;
    }
  }
}

}  // namespace

bool begin() {
  s_mu = xSemaphoreCreateMutex();
  loadNvs();
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  {
    uint8_t mac[6];
    WiFi.macAddress(mac);
    snprintf(s_apSsid, sizeof(s_apSsid), "%s-%02X%02X", WIFI_AP_SSID_PREFIX, mac[4], mac[5]);
  }
  Cred first;
  {
    Lock l;
    buildCands();
#ifdef NET_TEST_FAKE_CREDS
    // Test-only (never in a normal build): boot with one network that doesn't exist, so the
    // setup access point opens after WIFI_AP_AFTER_S. A network joined from the portal replaces it.
    Serial.println("[test] NET_TEST_FAKE_CREDS: stored networks ignored this boot");
    s_numCands = 1;
    s_cands[0] = Cred{};
    strlcpy(s_cands[0].ssid, "terrarium-no-such-network", sizeof(s_cands[0].ssid));
    strlcpy(s_cands[0].pass, "not-a-password", sizeof(s_cands[0].pass));
    s_cands[0].source = "test";
#endif
    strlcpy(s_st.apSsid, s_apSsid, sizeof(s_st.apSsid));
    if (s_numCands) first = s_cands[0];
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
      case ARDUINO_EVENT_WIFI_AP_STACONNECTED:
        Serial.println("[net] a device joined the access point");
        break;
      default:
        break;
    }
  });
  WiFi.setHostname(DEVICE_HOSTNAME);
  WiFi.setSleep(false);  // modem sleep adds 100+ ms to every request from the knob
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
  if (first.ssid[0]) {
    WiFi.setAutoReconnect(true);
    WiFi.begin(first.ssid, first.pass);
    Serial.printf("[net] connecting to \"%s\" (%s); setup access point after %d s offline\n", first.ssid,
                  first.source, WIFI_AP_AFTER_S);
  } else {
    Serial.println("[net] no Wi-Fi credentials (secrets.h placeholders, nothing saved)");
  }
  xTaskCreate(task, "net", 4096, nullptr, 2, nullptr);
  return first.ssid[0] != '\0';
}

bool online() { return WiFi.status() == WL_CONNECTED; }
bool apActive() { return s_ap; }

Status status() {
  Status st;
  {
    Lock l;
    st = s_st;
    st.source = s_numCands ? s_cands[s_active].source : "";
    if (st.test == Test::Ok || st.test == Test::Failed) st.testAgoS = (millis() - s_testDoneMs) / 1000;
  }
  st.online = online();
  if (st.online) strlcpy(st.ssid, WiFi.SSID().c_str(), sizeof(st.ssid));
  st.apActive = s_ap;
  if (st.apActive) st.apClients = WiFi.softAPgetStationNum();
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
