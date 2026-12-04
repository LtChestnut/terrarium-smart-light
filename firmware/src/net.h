// Wi-Fi station with credentials that can be changed from the portal, safely, plus a setup
// access point for when there is no network to join.
//
// Credentials, in order of preference: "saved" (NVS, set from the portal), "previous" (NVS, the
// ones in use before the last change) and "built-in" (secrets.h). The board starts with the
// first available.
//
// Setup access point: with no credentials at all, or after WIFI_AP_AFTER_S without a connection
// (at boot or later), the board also hosts its own network, "<WIFI_AP_SSID_PREFIX>-XXXX" (the
// last MAC bytes) with password WIFI_AP_PASSWORD, at 192.168.71.1. A wildcard DNS server makes
// phones open the portal as a captive "sign in" page. While nobody is connected to it, the board
// tries the stored networks in turn every WIFI_AP_RETRY_S, so it rejoins a router that comes back
// (after a power cut, say). Once online the access point closes: at once if nobody is on it,
// otherwise WIFI_AP_LINGER_S later so the portal can show the light's new address.
//
// Changing networks (startTest): the board drops its current network, tries the new one for up
// to WIFI_TEST_S, and on success saves it (the old ones become "previous"). On failure it goes
// back to the network it was on (or stays on its access point) and records why; the portal shows
// that once it can reach the board again. Passwords are never reported.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace net {

enum class Test : uint8_t { Idle, Pending, Testing, Ok, Failed };

struct Status {
  bool online = false;
  char ssid[33] = {};          // connected network ("" offline)
  const char *source = "";     // credentials in use: "saved" | "previous" | "built-in"
  char savedSsid[33] = {};
  char previousSsid[33] = {};
  bool builtIn = false;        // secrets.h has credentials
  Test test = Test::Idle;
  char testSsid[33] = {};
  char testMessage[96] = {};   // result of the last test
  uint32_t testAgoS = 0;       // seconds since the last test finished
  bool apActive = false;       // the setup access point is up
  char apSsid[33] = {};        // its name (set even while it's down)
  uint8_t apClients = 0;       // devices connected to it
};

// Starts Wi-Fi. False if there are no credentials at all (placeholder secrets.h and nothing
// saved); the setup access point then comes up straight away.
bool begin();
bool online();    // the station is connected to a network
bool apActive();  // the setup access point is up
Status status();
// Starts switching to a new network (asynchronous; ~1 s later). False with a message if the
// input is invalid or a test is already running.
bool startTest(const char *ssid, const char *password, char *err, size_t errLen);
const char *testName(Test t);  // "idle" | "pending" | "testing" | "ok" | "failed"

}  // namespace net
