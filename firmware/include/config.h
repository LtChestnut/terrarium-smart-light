// Tunable constants. Any of them can be overridden at build time with -D<NAME>=<value>.
// Hardware values cite docs/plan.md; the ones marked "bring-up" need checking on a real board.
#pragma once

#define FW_VERSION "0.3.6"

// ---- Identity (what the Tapo knob / python-kasa see) ---------------------------------------
#ifndef DEVICE_HOSTNAME
#define DEVICE_HOSTNAME "terrarium-light"
#endif
#ifndef DEVICE_NICKNAME            // default name until a client renames it
#define DEVICE_NICKNAME "Terrarium"
#endif
#define TAPO_MODEL "L530"          // emulated model (colour + tunable white bulb)
#define TAPO_DEVICE_TYPE "SMART.TAPOBULB"
#define TAPO_SESSION_TIMEOUT_S 86400

// ---- White channel (LGS63032EP EN PWM, plan 4.2) ---------------------------------------------
#ifndef WHITE_PWM_FREQ_HZ
#define WHITE_PWM_FREQ_HZ 20000    // LGS63032 accepts 100 Hz-100 kHz, converted to constant current
#endif
#define WHITE_PWM_BITS 10          // C6 LEDC clock is 40 MHz: 40 MHz / 20 kHz = 2000 counts, so 11 bits
                                   // fails in ledcAttach (found at bring-up, 2026-11-30); 10 bits fits
#ifndef WHITE_MIN_DUTY
#define WHITE_MIN_DUTY 0.005f      // lowest non-zero duty: 0.5 % = 2.5 us at 2 kHz (deep-dim range, white.cpp).
#endif                             // Below ~0.7 % the light barely changes (the driver's output cap sets a
                                   // floor, bring-up 2026-12-01: 0.055 % looked like 0.68 %), so 1 % starts
                                   // near that floor. Was 5 %, then 1 %, 0.1 %, 0.05 %
                                   // (2026-12-01): 1 % brightness looked like ~10 %
#define WHITE_DIM_FREQ_HZ 2000     // deep-dim PWM: 40 MHz / 2 kHz = 20000 counts -> 14 bits. 1 kHz whined
#define WHITE_DIM_BITS 14          // audibly (2026-12-01); the datasheet wants >= 120 Hz against flicker
#define WHITE_DIM_ENTER 0.015f     // switch to the deep-dim frequency below this duty (20 kHz can't go under ~0.8 %) ...
#define WHITE_DIM_EXIT 0.025f      // ... and back to 20 kHz above this (hysteresis)
#define WHITE_NATIVE_K 3000        // OSRAM DURIS E 2835 GW JTLMS3.CM CCT (plan section 5)

// ---- RGB pixels (XL-5050RGBW-WS2812B-HM, plan 4.3) -----------------------------------------
#define NUM_PIXELS 6
// The ring's 100 % is full drive. All channels at full add ~13 K to the board (thermal test,
// docs/bringup.md); the NTC derating below dims the ring together with the white.

// ---- Colour temperature emulation -----------------------------------------------------------
// The white string has a fixed CCT. Requests away from WHITE_NATIVE_K keep the white at full
// requested brightness and add an RGB tint on top (warm amber below, cool blue above). At the
// end of the range the tint reaches CCT_TINT_MAX of the pixels' full drive, scaled by brightness.
// The tint uses the ring, so it shows only while the ring itself is off.
#define CT_MIN_K 2500              // matches the knob's default ring range
#define CT_MAX_K 6500
#ifndef CCT_TINT_MAX
#define CCT_TINT_MAX 1.0f          // 0 = ignore colour temperature entirely (report it, no effect)
#endif

// ---- Fades ------------------------------------------------------------------------------------
#define FADE_MS 400                // full-scale transition time (perceptual space)
#define OUTPUT_HZ 200              // output task rate
#define GAMMA 2.2f

// ---- Power budget (plan section 3) -----------------------------------------------------------
#define WHITE_FULL_MA 760          // 5 V input current at 100 % duty: 2 strings x 8 LEDs,
                                   // (8 x 2.9 V + 0.2) x 130 mA / 0.8 / 5 V (R3 || R5 = 1.54R)
#define PIXEL_CHANNEL_MA 12        // XL-5050 constant current per colour (datasheet)
#define PIXEL_IDLE_MA 1            // datasheet 0.6 mA static, rounded up
// LED budget per advertised source current (leaves ~0.3 A for the XIAO's Wi-Fi peaks).
#define BUDGET_NONE_MA 0           // nothing on J1: LEDs have no supply
#define BUDGET_DEFAULT_MA 400      // "Default USB" (500/900 mA)
#define BUDGET_1A5_MA 1200
#define BUDGET_3A_MA 2700
// Treat the source as this many mA regardless of CC (e.g. a 2 A USB-A charger that only
// advertises Default USB). 0 = use the CC detection.
#ifndef POWER_OVERRIDE_MA
#define POWER_OVERRIDE_MA 0
#endif

// ---- Thermal derating (NTC RT1 near the white LEDs, plan 4.2 / 6.2) -------------------------
#define NTC_R_FIXED 10000.0f       // R4, 3V3 -> NTC node (high side)
#define NTC_R25 10000.0f           // RT1 FH CMFB103J3950HANT, NTC node -> GND
#define NTC_BETA 3950.0f
// White and ring alike: full output up to DERATE_START_C, then linear down to zero at SHUTDOWN_C.
// The pixels, X5R caps, J1 and ESP32-C6 are rated 85 °C and the hottest parts are assumed to run
// ~10 K above the NTC (docs/bringup.md session 3), so they can pass 85 °C before the LEDs are off.
#define DERATE_START_C 70.0f       // full output up to this board temperature (NTC)
#define SHUTDOWN_C 80.0f           // LEDs off and latched ...
#define SHUTDOWN_RELEASE_C 70.0f   // ... until the board cools to here
#define NTC_FAULT_FACTOR 0.5f      // thermistor open/short: run at half power
#define THERMAL_PARTS_MAX_C 85     // rating of the hottest-limited parts (shown in the portal only)

// Board temperature history for the portal's graph: one hour, kept in RAM.
#define TEMP_LOG_S 15
#define TEMP_LOG_N 241             // 240 intervals of 15 s

// ---- First-boot state (before anything is saved in NVS) --------------------------------------
#define DEFAULT_BRIGHTNESS 75      // plan section 5: the DURIS string runs at ~60-100 %
#define DEFAULT_MODE Auto          // light::Mode on first boot: Off, Manual or Auto

// ---- Clock and location (src/geo.*) ---------------------------------------------------------
#define NTP_SERVER_1 "pool.ntp.org"
#define NTP_SERVER_2 "time.google.com"
#define GEO_HOST "ip-api.com"      // free IP geolocation, HTTP only, no key (45 requests/min limit)
#define GEO_PATH "/json/?fields=status,message,lat,lon,timezone,offset,city,country"
#define GEO_REFRESH_H 24           // re-check the IP location daily
#define GEO_OFFSET_REFRESH_H 6     // ... or every 6 h when the zone is a fixed offset (misses DST)
#define GEO_RETRY_MIN_S 30         // backoff after a failed lookup, doubling up to ...
#define GEO_RETRY_MAX_S 1800

// ---- Schedule (src/schedule.*) ---------------------------------------------------------------
#define SCHEDULE_MAX_POINTS 12
// No valid clock this long after boot (no NTP, e.g. Wi-Fi down after a power cut): Auto runs
// the schedule on a free-running clock that assumes boot was at SCHEDULE_FALLBACK_START_MIN.
#define SCHEDULE_FALLBACK_AFTER_S 120
#define SCHEDULE_FALLBACK_START_MIN (8 * 60)
// Sun-anchored points without a sunrise/sunset (polar day/night, or no location yet) use solar
// noon (12:00 without a location) +- this many minutes.
#define SCHEDULE_NO_SUN_HALF_DAY_MIN 360

// ---- Wi-Fi (src/net.*) -------------------------------------------------------------------------
#define WIFI_TEST_S 25             // how long a new network from the portal gets before falling back
#define WIFI_AP_AFTER_S 30         // offline this long (at boot or later): open the setup access point
#define WIFI_AP_RETRY_S 60         // while it's up with nobody on it: try the next stored network this often
#define WIFI_AP_LINGER_S 120       // online again with someone on it: keep it up this long (new address)
#ifndef WIFI_AP_SSID_PREFIX
#define WIFI_AP_SSID_PREFIX "Terrarium-Light"  // + "-XXXX", the last two MAC bytes
#endif
// Setup network address: not the ESP32 default 192.168.4.1, which clashes with home networks that
// use 192.168.4.x (the light's own does) while the station is also up.
#define WIFI_AP_IP 192, 168, 71, 1
#ifndef WIFI_AP_PASSWORD
#define WIFI_AP_PASSWORD "terrarium"           // 8-63 characters (WPA2)
#endif

// ---- OTA (src/ota.*) -------------------------------------------------------------------------
#define OTA_ESPOTA_PORT 3232       // ArduinoOTA (espota.py) UDP port on the light
#define OTA_HOST_PORT 3233         // espota's TCP port on the PC (scripts/ota_upload.py; documentation)
#define OTA_HEALTHY_S 30           // a new image is marked valid after Wi-Fi + HTTP are up this long ...
#define OTA_VALIDATE_TIMEOUT_S 300 // ... and rolls back if that hasn't happened by this uptime
#define OTA_RECV_TIMEOUTS 3        // consecutive 5 s receive timeouts before a portal upload is dropped
#define OTA_MIN_IMAGE 65536        // smaller uploads aren't an app image
#define OTA_MAX_FAILS 5            // wrong portal passwords before a lockout ...
#define OTA_LOCKOUT_S 300          // ... of this long
#define OTA_HOLD_MAX_S 180         // the ring's effect clock is frozen during an update, at most this long

// ---- HTTP server (src/web.*, port 80: KLAP + portal + REST) ---------------------------------
#define HTTP_MAX_SOCKETS 7         // + 3 internal = 10 of LWIP's 16; the oldest idle socket is
                                   // purged when full (LRU), so a browser can't starve the knob

// ---- MQTT / Home Assistant (src/mqtt_ha.*) ---------------------------------------------------
#define MQTT_DEFAULT_PORT 1883
#define MQTT_DEFAULT_PREFIX "homeassistant"
#define MQTT_PERIODIC_S 30         // full state publish interval
#define MQTT_MIN_INTERVAL_MS 1000  // on-change publishes are rate-limited to this
#define MQTT_RETRY_MIN_S 5         // reconnect backoff, doubling up to ...
#define MQTT_RETRY_MAX_S 300
