// Clock and location: NTP, the time zone, and where the light is (for sunrise/sunset).
//
// - NTP: an NTP server from DHCP option 42 if the router sends one, the DHCP gateway (most home
//   routers answer NTP; needs no DNS), then NTP_SERVER_1/2. Valid once the clock is past 2024.
// - Location from IP geolocation (ip-api.com, HTTP, no key): fetched once online, retried with
//   backoff, refreshed daily, and cached in NVS so the schedule works offline after a reboot.
// - Time zone: ip-api gives an IANA name, mapped to a POSIX rule by include/tz_table.h. A zone
//   missing from the table falls back to ip-api's fixed UTC offset (refreshed every few hours).
// - The portal can override the location (lat/lon) and the time zone (IANA name or POSIX).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <time.h>

namespace geo {

struct Settings {
  bool manualLocation = false;
  double lat = 0, lon = 0;  // used when manualLocation
  char tz[64] = {};         // "" = automatic, else an IANA name or a POSIX TZ string
};

struct Info {
  bool timeValid = false;
  bool haveLocation = false;   // lat/lon usable (manual, fetched or cached)
  bool manualLocation = false;
  double lat = 0, lon = 0;     // effective
  char city[40] = {};          // from ip-api (cached), even when the location is manual
  char country[40] = {};
  char ipTz[48] = {};          // IANA name ip-api reported
  int32_t ipOffsetS = 0;
  char tzName[64] = {};        // effective zone: IANA name, POSIX string or "UTC+hh:mm"
  char posix[64] = {};         // the TZ rule in use
  const char *tzSource = "default";  // manual | auto | offset | default
  uint32_t fetchedAt = 0;      // epoch of the last good ip-api answer (0 = never this NVS)
  bool fromCache = false;      // location came from NVS, not fetched this boot
  bool fetching = false;
  char lastError[48] = {};
  char ntp[3][40] = {};        // SNTP servers in use ("" = unused)
  uint8_t ntpReach[3] = {};    // their RFC 5905 reachability registers (0 = never answered)
};

// Loads the NVS cache and applies its time zone. Starts NTP and the geolocation task if
// `online` (Wi-Fi configured).
void begin(bool online);
Info info();
Settings settings();
// Validates and saves. On error returns false with a message.
bool setSettings(const Settings &s, char *err, size_t errLen);
// Fetch the IP location now (asynchronous).
void requestRefresh();

bool timeValid();
// Local broken-down time and the UTC epoch. False if the clock isn't set.
bool localNow(struct tm &local, time_t &utc);
// Local time minus UTC at epoch t, in minutes (includes DST).
int utcOffsetMin(time_t t);
// POSIX rule for an IANA zone name, or nullptr.
const char *posixFor(const char *iana);

}  // namespace geo
