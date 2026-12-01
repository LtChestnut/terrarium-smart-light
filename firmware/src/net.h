// Wi-Fi station with credentials that can be changed from the portal, safely.
//
// Credentials, in order of preference: "saved" (NVS, set from the portal), "previous" (NVS, the
// ones in use before the last change) and "built-in" (secrets.h). The board starts with the
// first available; if it has been offline for WIFI_ROTATE_S it moves on to the next, round and
// round, so a router change or a bad save can never strand it.
//
// Changing networks (startTest): the board drops its current network, tries the new one for up
// to WIFI_TEST_S, and on success saves it (the old ones become "previous"). On failure it goes
// back to the network it was on and records why; the portal shows that once it can reach the
// board again. Passwords are never reported.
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
};

// False if there are no credentials at all (placeholder secrets.h and nothing saved).
bool begin();
bool online();
Status status();
// Starts switching to a new network (asynchronous; ~1 s later). False with a message if the
// input is invalid or a test is already running.
bool startTest(const char *ssid, const char *password, char *err, size_t errLen);
const char *testName(Test t);  // "idle" | "pending" | "testing" | "ok" | "failed"

}  // namespace net
