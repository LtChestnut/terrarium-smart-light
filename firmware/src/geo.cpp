#include "geo.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <WiFi.h>
#include <ctype.h>
#include <esp_sntp.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "config.h"
#include "solar.h"
#include "tz_table.h"


namespace geo {
namespace {

constexpr time_t kValidAfter = 1704067200;  // 2024-01-01: anything earlier is an unset clock

SemaphoreHandle_t s_mu = nullptr;
Info s_info;
Settings s_set;
std::atomic<bool> s_refresh{false};

struct Lock {
  Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mu); }
};

bool looksPosix(const char *s) {
  // e.g. "CET-1CEST,M3.5.0,M10.5.0/3" or "<+0530>-5:30": a name then an offset.
  const size_t n = strlen(s);
  if (n < 4 || n >= sizeof(Settings::tz)) return false;
  if (!(isalpha(static_cast<unsigned char>(s[0])) || s[0] == '<')) return false;
  for (size_t i = 0; i < n; ++i) {
    if (isdigit(static_cast<unsigned char>(s[i]))) return !strchr(s, '/') || strchr(s, ',');
  }
  return false;
}

// Picks the time zone from the settings and the last ip-api answer. Caller holds the lock.
void chooseTz() {
  Info &in = s_info;
  const char *p = nullptr;
  if (s_set.tz[0]) {
    p = posixFor(s_set.tz);
    strlcpy(in.tzName, s_set.tz, sizeof(in.tzName));
    strlcpy(in.posix, p ? p : s_set.tz, sizeof(in.posix));
    in.tzSource = "manual";
  } else if (in.ipTz[0] && (p = posixFor(in.ipTz)) != nullptr) {
    strlcpy(in.tzName, in.ipTz, sizeof(in.tzName));
    strlcpy(in.posix, p, sizeof(in.posix));
    in.tzSource = "auto";
  } else if (in.fetchedAt) {
    // Unknown zone name: a fixed offset. POSIX counts west as positive, hence the sign flip.
    const int32_t off = in.ipOffsetS;
    const int32_t a = off < 0 ? -off : off;
    const int h = a / 3600, m = (a % 3600) / 60;
    snprintf(in.tzName, sizeof(in.tzName), "UTC%c%02d:%02d", off < 0 ? '-' : '+', h, m);
    snprintf(in.posix, sizeof(in.posix), "<%c%02d%02d>%c%d:%02d", off < 0 ? '-' : '+', h, m,
             off < 0 ? '+' : '-', h, m);
    in.tzSource = "offset";
  } else {
    strlcpy(in.tzName, "UTC", sizeof(in.tzName));
    strlcpy(in.posix, "UTC0", sizeof(in.posix));
    in.tzSource = "default";
  }
  in.manualLocation = s_set.manualLocation;
  if (s_set.manualLocation) {
    in.lat = s_set.lat;
    in.lon = s_set.lon;
    in.haveLocation = true;
  }
}

// esp_sntp_* run their lwIP calls in the TCP/IP task themselves: don't hold the core lock here.
// SNTP servers, in order: an NTP server from DHCP option 42 (if the router sends one), the DHCP
// gateway (home routers usually answer NTP, and it needs no DNS), then NTP_SERVER_1/2.
uint32_t s_ntpGateway = 0;  // the gateway SNTP was last set up for

void configureSntp(IPAddress gw) {
  const ip_addr_t *first = esp_sntp_getserver(0);
  const bool fromDhcp = first && !ip_addr_isany(first) && esp_sntp_getservername(0) == nullptr &&
                        !(IP_IS_V4(first) && (ip4_addr_get_u32(ip_2_ip4(first)) == static_cast<uint32_t>(gw) ||
                                              ip4_addr_get_u32(ip_2_ip4(first)) == s_ntpGateway));
  if (esp_sntp_enabled()) esp_sntp_stop();
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  ip_addr_t g;
  IP_ADDR4(&g, gw[0], gw[1], gw[2], gw[3]);
  uint8_t i = fromDhcp ? 1 : 0;  // keep the DHCP server in slot 0
  esp_sntp_setserver(i++, &g);
  esp_sntp_setservername(i++, NTP_SERVER_1);
  if (i < SNTP_MAX_SERVERS) esp_sntp_setservername(i, NTP_SERVER_2);
  esp_sntp_init();
  s_ntpGateway = static_cast<uint32_t>(gw);
  Serial.printf("[geo] SNTP: %s%s, %s%s%s\n", fromDhcp ? "DHCP server, " : "", gw.toString().c_str(), NTP_SERVER_1,
                fromDhcp ? "" : ", ", fromDhcp ? "" : NTP_SERVER_2);
}

void applyTz(const char *posix) {
  setenv("TZ", posix, 1);
  tzset();
}

void loadNvs() {
  Preferences p;
  if (!p.begin("geo", false)) return;
  s_set.manualLocation = p.getBool("mloc", false);
  if (p.isKey("mlat")) s_set.lat = p.getDouble("mlat", 0);
  if (p.isKey("mlon")) s_set.lon = p.getDouble("mlon", 0);
  if (p.isKey("tz")) p.getString("tz", s_set.tz, sizeof(s_set.tz));
  if (p.isKey("lat")) {
    s_info.lat = p.getDouble("lat", 0);
    s_info.lon = p.getDouble("lon", 0);
    s_info.haveLocation = true;
    s_info.fromCache = true;
  }
  p.getString("city", s_info.city, sizeof(s_info.city));
  p.getString("country", s_info.country, sizeof(s_info.country));
  p.getString("iptz", s_info.ipTz, sizeof(s_info.ipTz));
  s_info.ipOffsetS = p.getInt("ipoff", 0);
  s_info.fetchedAt = p.getUInt("at", 0);
  p.end();
}

void saveCache(const Info &in) {
  Preferences p;
  if (!p.begin("geo", false)) return;
  p.putDouble("lat", in.lat);
  p.putDouble("lon", in.lon);
  p.putString("city", in.city);
  p.putString("country", in.country);
  p.putString("iptz", in.ipTz);
  p.putInt("ipoff", in.ipOffsetS);
  p.putUInt("at", in.fetchedAt);
  p.end();
}

void setError(const char *msg) {
  Lock l;
  strlcpy(s_info.lastError, msg, sizeof(s_info.lastError));
}

// One ip-api request. Plain HTTP/1.0 over WiFiClient (no HTTPClient: smaller, and the answer
// is a few hundred bytes).
bool fetch() {
  WiFiClient c;
  if (!c.connect(GEO_HOST, 80, 5000)) {
    setError("connect failed");
    return false;
  }
  c.setTimeout(5);
  c.print("GET " GEO_PATH " HTTP/1.0\r\nHost: " GEO_HOST "\r\nUser-Agent: terrarium-light\r\n"
          "Connection: close\r\n\r\n");
  String resp;
  const uint32_t deadline = millis() + 6000;
  while ((c.connected() || c.available()) && static_cast<int32_t>(millis() - deadline) < 0) {
    while (c.available() && resp.length() < 2048) resp += static_cast<char>(c.read());
    if (resp.length() >= 2048) break;
    delay(10);
  }
  c.stop();
  if (!resp.startsWith("HTTP/1.") || resp.indexOf(" 200") != resp.indexOf(' ')) {
    setError(resp.length() ? "HTTP error" : "no response");
    return false;
  }
  const int body = resp.indexOf("\r\n\r\n");
  JsonDocument doc;
  if (body < 0 || deserializeJson(doc, resp.c_str() + body + 4)) {
    setError("bad JSON");
    return false;
  }
  if (strcmp(doc["status"] | "", "success") != 0) {
    setError(doc["message"] | "lookup failed");
    return false;
  }

  Info snapshot;
  char posix[64];
  {
    Lock l;
    Info &in = s_info;
    if (!s_set.manualLocation) {
      in.lat = doc["lat"] | 0.0;
      in.lon = doc["lon"] | 0.0;
      in.haveLocation = true;
    }
    strlcpy(in.city, doc["city"] | "", sizeof(in.city));
    strlcpy(in.country, doc["country"] | "", sizeof(in.country));
    strlcpy(in.ipTz, doc["timezone"] | "", sizeof(in.ipTz));
    in.ipOffsetS = doc["offset"] | 0;
    time_t now = time(nullptr);
    in.fetchedAt = now > kValidAfter ? static_cast<uint32_t>(now) : 1;  // 1 = fetched, clock unset
    in.fromCache = false;
    in.lastError[0] = '\0';
    // The cache keeps the IP location even when the user has a manual one.
    snapshot = in;
    snapshot.lat = doc["lat"] | 0.0;
    snapshot.lon = doc["lon"] | 0.0;
    chooseTz();
    strlcpy(posix, in.posix, sizeof(posix));
  }
  saveCache(snapshot);
  applyTz(posix);
  Serial.printf("[geo] %s, %s (%.3f, %.3f) tz %s -> %s\n", snapshot.city, snapshot.country, snapshot.lat,
                snapshot.lon, snapshot.ipTz, posix);
  return true;
}

void task(void *) {
  uint32_t nextMs = 0;  // first attempt as soon as we're online
  uint32_t backoffS = GEO_RETRY_MIN_S;
  bool loggedTime = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (!loggedTime && timeValid()) {
      loggedTime = true;
      struct tm tm;
      time_t t;
      localNow(tm, t);
      Serial.printf("[geo] clock set: %04d-%02d-%02d %02d:%02d:%02d\n", tm.tm_year + 1900, tm.tm_mon + 1,
                    tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
      // A lookup that finished before the clock was set was stamped 1: date it now.
      bool restamp = false;
      Info snap;
      {
        Lock l;
        if (s_info.fetchedAt == 1) {
          s_info.fetchedAt = static_cast<uint32_t>(t);
          restamp = !s_set.manualLocation;
          snap = s_info;
        }
      }
      if (restamp) saveCache(snap);
    }
    if (WiFi.status() != WL_CONNECTED) continue;
    const IPAddress gw = WiFi.gatewayIP();
    if (static_cast<uint32_t>(gw) != 0 && static_cast<uint32_t>(gw) != s_ntpGateway) configureSntp(gw);
    const bool forced = s_refresh.exchange(false);
    if (!forced && static_cast<int32_t>(millis() - nextMs) < 0) continue;
    {
      Lock l;
      s_info.fetching = true;
    }
    const bool ok = fetch();
    bool fixedOffset;
    {
      Lock l;
      s_info.fetching = false;
      fixedOffset = !strcmp(s_info.tzSource, "offset");
    }
    if (ok) {
      backoffS = GEO_RETRY_MIN_S;
      // A fixed offset misses DST changes, so check more often.
      nextMs = millis() + (fixedOffset ? GEO_OFFSET_REFRESH_H : GEO_REFRESH_H) * 3600UL * 1000UL;
    } else {
      Serial.printf("[geo] ip-api failed (%s), retry in %u s\n", info().lastError, static_cast<unsigned>(backoffS));
      nextMs = millis() + backoffS * 1000UL;
      backoffS = backoffS * 2 > GEO_RETRY_MAX_S ? GEO_RETRY_MAX_S : backoffS * 2;
    }
  }
}

}  // namespace

const char *posixFor(const char *iana) {
  if (!iana || !*iana) return nullptr;
  int lo = 0, hi = sizeof(tz_table::kTzZones) / sizeof(tz_table::kTzZones[0]) - 1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    const int c = strcmp(iana, tz_table::kTzZones[mid].name);
    if (c == 0) return tz_table::kTzPosix[tz_table::kTzZones[mid].posix];
    if (c < 0) hi = mid - 1;
    else lo = mid + 1;
  }
  return nullptr;
}

void begin(bool online) {
  s_mu = xSemaphoreCreateMutex();
  char posix[64];
  {
    Lock l;
    loadNvs();
    chooseTz();
    strlcpy(posix, s_info.posix, sizeof(posix));
    if (s_info.haveLocation) {
      Serial.printf("[geo] cached location %s (%.3f, %.3f), tz %s\n", s_info.city, s_info.lat, s_info.lon,
                    s_info.tzName);
    }
  }
  if (online) {
    applyTz(posix);
    esp_sntp_servermode_dhcp(true);  // accept DHCP option 42 (set before the first lease)
    xTaskCreate(task, "geo", 6144, nullptr, 2, nullptr);
  } else {
    applyTz(posix);
  }
}

Info info() {
  Lock l;
  Info in = s_info;
  in.timeValid = timeValid();
  for (uint8_t i = 0; i < 3 && i < SNTP_MAX_SERVERS; ++i) {
    const char *name = esp_sntp_getservername(i);
    const ip_addr_t *a = esp_sntp_getserver(i);
    if (name) strlcpy(in.ntp[i], name, sizeof(in.ntp[i]));
    else if (a && !ip_addr_isany(a)) ipaddr_ntoa_r(a, in.ntp[i], sizeof(in.ntp[i]));
    in.ntpReach[i] = esp_sntp_getreachability(i);
  }
  return in;
}

Settings settings() {
  Lock l;
  return s_set;
}

bool setSettings(const Settings &s, char *err, size_t errLen) {
  if (s.manualLocation && (!(s.lat >= -90 && s.lat <= 90) || !(s.lon >= -180 && s.lon <= 180))) {
    strlcpy(err, "lat must be -90..90 and lon -180..180", errLen);
    return false;
  }
  if (s.tz[0] && !posixFor(s.tz) && !looksPosix(s.tz)) {
    strlcpy(err, "unknown time zone (use an IANA name or a POSIX TZ string)", errLen);
    return false;
  }
  char posix[64];
  {
    Lock l;
    s_set = s;
    if (!s.manualLocation) {
      // Back to the IP location (fetched or cached), if there is one.
      Preferences p;
      if (p.begin("geo", true)) {
        s_info.haveLocation = p.isKey("lat");
        s_info.lat = p.getDouble("lat", 0);
        s_info.lon = p.getDouble("lon", 0);
        p.end();
      }
    }
    chooseTz();
    strlcpy(posix, s_info.posix, sizeof(posix));
  }
  applyTz(posix);
  Preferences p;
  if (p.begin("geo", false)) {
    p.putBool("mloc", s.manualLocation);
    p.putDouble("mlat", s.lat);
    p.putDouble("mlon", s.lon);
    p.putString("tz", s.tz);
    p.end();
  }
  return true;
}

void requestRefresh() { s_refresh = true; }

bool timeValid() { return time(nullptr) > kValidAfter; }

bool localNow(struct tm &local, time_t &utc) {
  utc = time(nullptr);
  localtime_r(&utc, &local);
  return utc > kValidAfter;
}

int utcOffsetMin(time_t t) {
  struct tm lt;
  localtime_r(&t, &lt);
  const int64_t asUtc = int64_t(solar::daysFromCivil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday)) * 86400 +
                        lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
  return static_cast<int>((asUtc - int64_t(t)) / 60);
}

}  // namespace geo
