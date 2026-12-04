# Firmware

PlatformIO / Arduino firmware for the Seeed XIAO ESP32-C6 (primary) or ESP32-S3. It joins Wi-Fi and:

- **emulates a TP-Link Tapo L530 colour bulb** over the local KLAP v2 protocol, so the [tapo_light_display](../../tapo_light_display) knob and python-kasa control it like any other Tapo bulb, with no cloud or hub;
- runs a **daily schedule** that can follow local sunrise and sunset (NTP clock, location from IP geolocation);
- serves a **web portal** and a JSON API on port 80;
- joins **Home Assistant** through MQTT discovery (optional).

The design is in [docs/plan.md](../docs/plan.md).

## Setup

1. Copy `include/secrets.example.h` to `include/secrets.h` (git-ignored) and fill in:
   - **Wi-Fi** (optional): 2.4 GHz only. Without it (or if the network isn't reachable) the light opens a setup access point for choosing a network from the portal; see [Setup access point](#setup-access-point-first-setup-without-reflashing).
   - **Tapo email and password:** the **same account the knob uses**. Both ends derive the KLAP auth hash from these credentials, so if they differ the knob's handshake fails. Nothing is sent to TP-Link.
   - Optionally a fixed IP (`LIGHT_IP` etc.).
2. Give the light a stable address: either set `LIGHT_IP`, or add a DHCP reservation on the router. The boot log prints the IP and MAC.
3. Add that IP to the knob's `TAPO_BULB_IPS` in `tapo_light_display/src/secrets.h` and reflash the knob. The light then shows up as another bulb page, named by its nickname (default "Terrarium").
4. Open `http://<light-ip>/` for the portal: mode, brightness, the schedule, status and settings (location, time zone, MQTT).

```
pio run -d firmware                          # build (default env: xiao_esp32c6)
pio run -d firmware -t upload                # flash
pio device monitor -d firmware               # serial log, 115200
pio test -d firmware -e xiao_esp32c6         # on-device KLAP crypto tests (python-kasa vectors)
pio run -d firmware -e xiao_esp32s3          # S3 build
```

`pio` may not be on PATH; on Windows use `%USERPROFILE%\.platformio\penv\Scripts\pio.exe`.

## How the Tapo controls map onto this board

The board has a **fixed-CCT white string** (OSRAM DURIS E 2835, 3000 K, CRI 90+) and an **RGB ring**, but no tunable white. It reports itself as an L530 with `color_temp_range` 2500–6500 K, the same range the knob uses by default, and maps the controls like this:

| Tapo control | What the light does |
|---|---|
| On/off, brightness | The white string, faded with a gamma curve |
| **Colour temperature** (white mode) | The white string stays at the requested brightness and the **RGB ring adds a tint**: amber below 3000 K, sky blue above, growing towards the ends of the range. At 3000 K the ring is off. The plants' high-CRI light never drops because of a CCT change |
| **Colour** (hue/saturation) | Saturation crossfades white to RGB. **100 % (the knob's colour wheel) = RGB ring only, white off**, which is what a real L530 does in colour mode. Lower saturation (the Tapo app's pastel colours) mixes in the white string |

This is a tint, not a real colour-temperature change. The ring is 6 pixels against ~170 lm of white, so the effect is subtle at high brightness and clearer when dimmed. `CCT_TINT_MAX` in `include/config.h` sets its strength; set it to 0 to accept and report CCT with no visible effect.

Other behaviour:
- **State and mode survive power cycles** (NVS, saved 5 s after the last change), like Tapo's "last state" default.
- **Power budget:** every frame goes through `power::limit()` before it reaches the drivers.
  - The budget comes from the USB-C CC advertisement (plan section 3).
  - White is served first; the ring gets what's left.
  - With nothing on the power USB-C (J1), the LEDs stay off. Set `POWER_OVERRIDE_MA` for chargers that under-advertise, such as USB-A adapters.
- **Thermal:** the white and the ring run at full output up to 70 °C at the NTC, dim linearly to zero at 80 °C, then stay off until the board cools to 70 °C. Half power if the thermistor reads open or short. The pixels, X5R caps, J1 and the ESP32-C6 are rated 85 °C, and the hottest parts are assumed to run ~10 K above the NTC ([docs/bringup.md](../docs/bringup.md), session 3), so they can pass their rating while the light is dimming. The portal shows the limits against the live board temperature. The L530 `overheated` flag reports the shutdown.
- `get_device_info` carries an extra `terrarium` object (see [Tapo extension for the knob](#tapo-extension-for-the-knob)). Tapo clients ignore unknown keys.
- Supported methods: `get_device_info`, `set_device_info`, `set_terrarium_mode`, `component_nego`, `get_device_usage` (zeros), and python-kasa's `multipleRequest`. Anything else returns error −1010 (unknown method).
- A status line is printed to serial every 30 s.

## Modes: Off / Manual / Auto

The light owns its mode (persisted in NVS; first boot is Auto). Every client follows the same rules:

| Mode | Output |
|---|---|
| **Off** | Dark. The schedule is ignored |
| **Manual** | The last manual command wins, whichever client sent it (knob over Tapo, portal, Home Assistant) |
| **Auto** | The schedule sets brightness and colour temperature, continuously |

- Tapo `device_on:false` (python-kasa, HA's Tapo integration), the knob's Off button, or the portal's Off → **Off**: white and ring dark, the ring's settings remembered.
- White brightness 0 (portal slider, HA's white light OFF) turns only the white off: with the ring lit that's **Manual** (white off, ring on); with the ring also off it's **Off**. The knob's brightness dial at 0 % sends **Auto** instead (the knob's choice: "off" at bedtime means "back to the schedule").
- `device_on:true`, or any brightness / colour / colour-temperature change → **Manual**. From Auto, Manual starts at the level the schedule had reached, so only the field you touched changes.
- Only an explicit "Auto" (portal, HA select, `set_terrarium_mode`) enters **Auto**. The scheduler's own updates never count as manual changes.
- In Auto, clients see the scheduled output: `device_on` = scheduled level > 0, `brightness` = the scheduled level (when > 0), `color_temp` = the scheduled CCT.
- Mode changes fade at the normal fade rate (`FADE_MS`).
- **The ring is its own channel** (brightness, where 0 = off; colour, effect, speed; `on` maps to 0 / the last level). **Colour temperature owns it** while away from 3000 K (the tint); a direct ring change from any client sets the colour temperature back to 3000 K (and leaves Auto if the schedule's CCT was showing), so the newest action wins. Switching Manual ↔ Auto and white on/off/brightness never change it; only Off darkens it. If the active schedule has ring points, Auto drives the ring too and a manual ring change switches to Manual; without ring points (all the presets) ring changes leave the mode alone. `device_on` reads true while either channel is lit.
- **Ring effects:** `solid`; `breathe` (slow pulse); `cycle` (hue drifts from the selected colour, keeping its saturation); `candle` (flickers in the selected colour, reddening slightly as it dips); `firefly` (pixels glow up and fade at random). Speeds 1–5. The ring's 100 % is full drive; it dims with the white when the board is hot.

## Clock, location and sunrise/sunset

- **NTP:** `pool.ntp.org` and `time.google.com`. The schedule waits for a valid clock. If there is still none 2 min after boot (`SCHEDULE_FALLBACK_AFTER_S`; e.g. Wi-Fi is down after a power cut), Auto runs the schedule on a free-running clock that assumes boot was at 08:00, and reports `free_running`. The ESP32 keeps its clock across a soft reset, so this only happens after a power loss.
- **Location** comes from IP geolocation: `GET http://ip-api.com/json/?fields=status,message,lat,lon,timezone,offset,city,country` (free, no key, HTTP only). It is fetched once online, retried with backoff (30 s doubling to 30 min) and refreshed daily. The last good answer is cached in NVS, so the schedule works offline after a reboot. The portal can override it with manual coordinates.
- **Time zone:** ip-api gives an IANA name. [`include/tz_table.h`](include/tz_table.h) maps 525 IANA zones to the POSIX rules newlib needs. It is generated from Python's `tzdata` (the footer of each TZif file) by [`scripts/gen_tz.py`](scripts/gen_tz.py); rerun it when tzdata changes. An unknown zone falls back to ip-api's fixed UTC offset, refreshed every 6 h. The portal can override the zone with an IANA name or a POSIX string.
- **Sunrise/sunset:** the NOAA solar algorithm on the device (−0.833° altitude), for today's local date. In polar day or night, or with no location yet, sun-anchored schedule points use solar noon ± 6 h (12:00 ± 6 h without a location), and sunrise/sunset report −1.

## Schedule

Up to 12 points. Each point has:

- an **anchor**: `clock` (minutes = time of day, 0–1439) or `sunrise` / `sunset` (minutes = signed offset, −720 to 720);
- a **brightness** 0–100 % (0 = off);
- a **colour temperature** 2500–6500 K (3000 K = the native white, no tint; other values add the RGB tint described above);
- **days** (optional): `all` (default), `sun-thu` or `fri-sat`, by local calendar day. Without a valid clock the light assumes a Sunday–Thursday day.

The points are resolved to local minutes on the days they apply to, and interpolated linearly in perceptual brightness between neighbours, wrapping around midnight. A 1 Hz task (`schedule.cpp`) applies the result in Auto. The program is stored in NVS as a versioned blob.

Presets (the first is the default). They come from [docs/research/light-profile.md](../docs/research/light-profile.md) and all peak at ≤ 60 %, the no-heatsink thermal ceiling. Evenings run at 15 % from 21:00 and switch off at 22:15 on Sunday–Thursday and 23:30 on Friday and Saturday (the user's bedtimes):

| Id | Name | Points |
|---|---|---|
| `mixed` | Mixed ferns and mosses | 08:00 0 % → 09:00 60 % → 20:30 60 % → 21:00 15 % → 22:15 15 % → 22:16 0 % (Sun–Thu); 23:30 15 % → 23:31 0 % (Fri, Sat) |
| `shade` | Shade: filmy ferns and mosses | as `mixed`, peak 45 % |
| `longday` | Long day: hungrier ferns | as `mixed`, but starting 07:00 0 % → 08:00 60 % |
| `seasonal` | Seasonal | sunrise +30 min 0 % → sunrise +90 60 % → sunset −90 60 % → sunset −30 15 % → 22:15 15 % → 22:16 0 % (Sun–Thu); 23:30 15 % → 23:31 0 % (Fri, Sat) |

The white driver's lowest non-zero drive is `WHITE_MIN_DUTY` (0.5 % duty at 2 kHz; see `src/white.*` in the code map). Below about 0.7 % duty the light barely changes (the driver's output capacitor sets a floor that the PWM frequency doesn't move), so 1 % starts near that floor. Ramps are smooth above it.

## Web portal

`http://<light-ip>/` is one self-contained page (no external fonts or scripts, so it works without internet). The source is [`web/index.html`](web/index.html). [`scripts/embed_portal.py`](scripts/embed_portal.py) gzips it into `src/portal_gz.h` (generated, git-ignored) before every build: about 47 KB, 15 KB gzipped.

- Header: name, local time, whether the light is reachable.
- Off / Manual / Auto control, with a line saying what the light is doing ("Following schedule: 64 %, rising to 70 % at 08:12").
- **White** brightness slider, then **colour temperature** (2500–6500 K) and a **Default colour temperature** button, then the **Ring** panel (brightness, 0 = off; colour, effect, speed). The same controls as the knob.
  - When the thermal limit is active, both brightness sliders show it: the thumb stays at the setting, the fill stops at the level really shown, the range above the ceiling is hatched, and the value reads e.g. "set 100 %, thermally limited to 88 %". The line under the mode buttons says so too. The ceiling is on the sliders' perceptual scale: 76 % of full output is 88 %.
  - A colour temperature away from 3000 K is shown as an amber/blue tint on the ring, so it takes the ring over: the Ring panel is greyed out with a note until Default colour temperature hands it back (the ring's own settings are kept).
  - Each slider shows what its channel is actually doing (0 = off). Touching one in Auto takes over from the current output, with no jump, switches to Manual and says so inline.
  - Status polls are ignored for a control until 2 s after the last input, polls started before a write are dropped, and writes are throttled (one in flight, latest value wins).
- A 24 h plot of the schedule: night shaded, sunrise/sunset and "now" marked, points shown. The point editor (with optional ring columns) re-plots as you edit, using the same interpolation as the light. Presets, save and revert.
- Status: board temperature, the thermal limits drawn on a 20–90 °C scale (derating band, shutdown, the parts' 85 °C rating) with the live temperature marked, a board-temperature graph of the last hour (since boot until then; kept in RAM, so it starts again after a reboot), power source and budget, LED current estimate, limited flag, Wi-Fi, IP, MAC, MQTT, firmware, uptime, memory, location and time zone.
- Settings: name, location (from IP or manual), time zone, MQTT.
- **Wi-Fi:** pick from a scan or type an SSID. The light tests the new network and goes back to the old one if it fails (below). Over the setup access point, a banner leads here.
- **Firmware:** upload a `.bin` with a progress bar (OTA, below).

It polls `/api/status` every 2 s (paused during a firmware upload).

## Wi-Fi changes and fallback

- Credentials live in NVS ("saved" and "previous"), with `secrets.h` as the built-in fallback (optional). Passwords are write-only in the API.
- `POST /api/wifi` keeps the current network as "previous" and tries the new one for up to `WIFI_TEST_S`. On success it's saved; on failure (wrong password, not found, no IP) the light reconnects to the previous network (or stays on its setup access point) and reports the failure in `GET /api/wifi` (`test.state`, `test.message`).
- If the new network is a different LAN, the light gets a new address: look for `terrarium-light` in the router's client list.

### Setup access point (first setup without reflashing)

- If the light has no credentials, or isn't online within `WIFI_AP_AFTER_S` (30 s, at boot or after losing the network), it also hosts its own network: **`Terrarium-Light-XXXX`** (the last four hex digits of its MAC, also in the boot log), password **`terrarium`** (`WIFI_AP_SSID_PREFIX`, `WIFI_AP_PASSWORD`; override with `-D` build flags).
- Join it from a phone or laptop. A wildcard DNS server sends every name to the light, so most phones open the portal by themselves as a "sign in to network" page; otherwise browse to `http://192.168.71.1/` (`WIFI_AP_IP`; not the ESP32 default 192.168.4.1, which clashes with home networks on 192.168.4.x). A banner at the top leads to the Wi-Fi section, which lists nearby networks.
- Pick your network and enter the password. The light tests it as above. On success it shows the light's new address, keeps the setup network up for `WIFI_AP_LINGER_S` (2 min) so you can read it, then closes it. Reconnect your device to your own Wi-Fi and open that address. On failure the setup network stays up; try again.
- While the setup network is up and **nobody is connected to it**, the light tries its stored networks in turn every `WIFI_AP_RETRY_S` (60 s, for up to `WIFI_TEST_S` each), so after a power cut it rejoins the router once that has booted, and the setup network closes. It doesn't try while a device is connected, because connecting scans every channel and disturbs the setup network.
- The whole portal and API work over the setup network, so the light can also be used without a router. MQTT, NTP and geolocation wait for a real network. Without NTP, Auto falls back to the free-running clock (see "Clock, location and sunrise/sunset"). A freshly OTA-updated image that only ever sees the setup network rolls back after 5 min, as it would offline.
- The setup network is open to anyone who knows the default password while it's up, and the portal has no login. Change `WIFI_AP_PASSWORD` if that matters.

## Firmware updates (OTA)

Two app slots (`min_spiffs.csv`, 1.875 MB each). An update is written to the inactive slot and only booted once it has fully verified, so a failed or interrupted upload never touches the running firmware.

- **Password:** `OTA_PASSWORD` in `secrets.h` (or the `TERRARIUM_OTA_PASSWORD` environment variable for espota). OTA is disabled while it's `change-me`. Five wrong passwords lock uploads out for 5 minutes. It is never logged.
- **From the portal:** Firmware panel, choose `firmware/.pio/build/xiao_esp32c6/firmware.bin`, enter the password, upload. The page checks the file first (ESP32-C6 app image, Terrarium firmware tag, fits the slot).
- **From PlatformIO over Wi-Fi (espota):** `pio run -d firmware -e xiao_esp32c6_ota -t upload` (uses `terrarium-light.local`), or `pio run -d firmware -e xiao_esp32c6 -t upload --upload-port <ip>`. `scripts/ota_upload.py` adds the password and a fixed host port (TCP 3233). That needs a one-time Windows firewall rule (admin PowerShell, network profile Private): `New-NetFirewallRule -DisplayName espota-3233 -Direction Inbound -Protocol TCP -LocalPort 3233 -Action Allow -Profile Private`.
- **Rejected uploads:** wrong chip or not an app image; images that fail validation (truncated or corrupt); images without the Terrarium firmware tag (the knob's or the bring-up firmware); images larger than the slot.
- **Rollback:** a new image boots "pending verify" and is marked valid once Wi-Fi and the HTTP server have been up for `OTA_HEALTHY_S` (30 s). If it crashes or resets before then, the bootloader goes back to the previous slot; if it isn't healthy within `OTA_VALIDATE_TIMEOUT_S` (5 min), it rolls itself back. A power cut during the upload or the 30 s window is therefore safe, but a power cycle in that window also rolls a good update back (just upload again). `POST /api/ota/rollback` switches to the other slot by hand when it holds valid firmware.
- **During a portal upload** (~10 s) the HTTP server is busy, so the knob and portal can't reach the light; the white stays on and the ring holds still. espota doesn't block KLAP. Settings (NVS) are kept.
- **USB still works** and always boots app0 afterwards. Moving to `min_spiffs.csv` took one USB flash; NVS and otadata are at the same offsets, so settings survived.

Tested on the board (2026-12-01): portal uploads into both slots at 95–143 KB/s; validation after 30 s; an upload during verification refused; manual rollback both ways; a deliberately crashing image (built with `-DOTA_TEST_CRASH_AFTER_S=10`) rolled back automatically; wrong or missing password → 403, then lockout → 429; random, truncated, oversized, ESP32-S3 (knob) and untagged (bring-up) images rejected; an upload cut off halfway left the running firmware untouched. Not yet tested: espota (needs the firewall rule) and pulling power mid-update.

## HTTP API

Plain JSON on port 80, served by ESP-IDF's `esp_http_server` together with KLAP (7 sockets, least-recently-used purge so an idle browser connection can't block the knob). **There is no authentication** except for firmware uploads: anyone on the LAN can control the light and change its settings.

| Method and path | Body | Reply |
|---|---|---|
| `GET /api/status` | | Everything: `mode`; `light` (what clients see) and `manual` (`on, brightness, hue, saturation, ct`); `scheduled` (`valid, brightness, ct`); `power` (`source, cc_mv, budget_ma, led_ma, limited`); `thermal` (`board_c, factor` (linear), `max_pct` (the same on the perceptual brightness scale), `ntc_fault, overtemp`, and the limits `derate_start_c, shutdown_c, release_c, parts_max_c`); `clock` (`time_valid, free_running, local, epoch, utc_offset_min, minute, tz, posix, tz_source, sunrise, sunset, noon, polar`); `location` (`have`, `source` auto/cache/manual/none, `lat, lon, city, country, ip_tz, fetched_at, fetching, error`); `schedule` (`active, brightness, ct, seg_from, seg_to, next_min, next_bri, next_ct, next_at, preset, curve[48]`); `network` (`online, ssid, rssi, ip, mac, hostname, source, test, ap: {active, ssid, ip, clients}`); `mqtt` (`enabled, connected, state, base_topic`); `name, fw, chip, uptime_s, heap_free, heap_min`; `limits` |
| `GET /api/temps` | | Board temperature history: `{interval_s, age_s, c[]}`, oldest first, up to an hour at 15 s; `age_s` is the newest sample's age, `null` = sensor fault |
| `POST /api/mode` | `{"mode": "off" / "manual" / "auto"}` | `{mode, light}` |
| `POST /api/light` | any of `on`, `brightness` 0–100, `ct` 2500–6500 (the white; 3000 = native, no tint) | `{mode, light}` (`light.tint` = the CCT owns the ring). A manual change, so the mode rules apply. `brightness` 0 or `on:false` turns the white off (Off only if the ring is off too) |
| `POST /api/ring` | any of `on`, `bri` 0–100, `hue` 0–360, `sat` 0–100, `effect` (`solid`/`breathe`/`cycle`/`candle`/`firefly`), `speed` 1–5 | `{mode, light}` (the ring is `light.ring`). `bri` > 0 or a colour/effect implies `on` |
| `GET /api/wifi` | | `{online, ssid, rssi, ip, hostname, source, saved_ssid, previous_ssid, built_in, test: {state, ssid, message, ago_s, timeout_s}, ap: {active, ssid, ip, clients}}` |
| `POST /api/wifi` | `{ssid, password}` | `{ok, timeout_s}`; the light then tests the network and falls back on failure |
| `GET /api/wifi/scan` | | `{scanning, networks: [{ssid, rssi, secure, channel}]}` (call again while `scanning`) |
| `GET /api/ota` | | `{enabled, busy, fw, built, git, idf, running: {label, size, state}, next: {label, size, state, fw}, verify_s, rolled_back}` |
| `POST /api/ota` | the raw `.bin` (Content-Length required, no chunked bodies), header `X-OTA-Password`. `?check=1` with no body only checks the password | `{ok, slot, fw}`, then a reboot. 403 wrong password, 429 locked out, 409 busy or still verifying, 400 rejected image, 413 too big |
| `POST /api/ota/rollback` | header `X-OTA-Password` | `{ok, slot}`, then a reboot; 409 if the other slot has no valid firmware |
| `GET /api/schedule` | | `{points: [{anchor, minutes, brightness, ct}], preset, presets: [{id, title}], max_points}` |
| `PUT /api/schedule` | `{points: [...]}` | as GET, or 400 `{error}` |
| `POST /api/schedule/preset` | `{"name": "mixed" / "shade" / "longday" / "seasonal"}` | as GET (the preset is saved) |
| `GET /api/settings` | | `{name, hostname, location: {mode (auto/manual), lat, lon, tz, detected: {city, country, timezone, fetched_at}}, mqtt: {enabled, host, port, user, password_set, prefix, base_topic, default_base_topic}}` |
| `PUT /api/settings` | any part of the GET shape. `mqtt.password` is write-only (absent = unchanged) | as GET, or 400 `{error}` |
| `POST /api/geolocate` | | 202: look up the IP location again now |

Times in `clock` and `schedule` are local minutes of the day; `epoch` and `next_at` are Unix seconds. Errors are `{"error": "..."}` with status 400 or 404.

## Home Assistant (MQTT)

Off until a broker is set in the portal (Home Assistant panel). It uses [PubSubClient](https://github.com/knolleary/pubsubclient) in its own task, with reconnect backoff (5 s doubling to 5 min), and never blocks the output task.

- **Discovery:** retained configs under `<prefix>/<component>/terrarium_<mac>/<object>/config` (prefix default `homeassistant`), all in one device:
  - `light`: JSON schema, on/off, brightness (scale 100), colour temperature in Kelvin (2500–6500), hs colour;
  - `select` **Mode**: Off / Manual / Auto;
  - `sensor`s: board temperature (°C), LED current estimate (mA), Wi-Fi RSSI, next schedule change, sunrise, sunset (timestamps), scheduled brightness (%), power source (text);
  - `binary_sensor`s: output limited, over-temperature.
- **Topics** under the base topic (default `terrarium/<last 6 MAC hex digits>`): `status` (`online`/`offline`, retained, LWT), `light/state` and `light/set`, `mode/state` and `mode/set`, and `state` (JSON for the sensors).
- State is published on change (at most once a second) and every 30 s. A light command from HA is a manual change (mode rules above).
- Changing the prefix or base topic leaves the old retained configs on the broker. Delete them in HA or with an MQTT client.

## Tapo extension for the knob

`get_device_info` → `result.terrarium` has the diagnostics (`board_c, ntc_fault, thermal_factor, source, cc_mv, budget_ma, led_ma, limited, native_k`), `white_on` (the white itself; `device_on` is also true for the ring alone), `ct` and `tint` (the CCT owns the ring), and:

```jsonc
"mode": "off" | "manual" | "auto",
"sched": {
  "time_ok": true,          // NTP clock valid
  "now": 492,               // local minute of day (the free-running estimate when !time_ok;
                            //   -1 in the first 2 min after a boot without a clock)
  "sunrise": 470, "sunset": 955,   // local minute of day, -1 if none (polar, or no location yet)
  "auto_bri": 64,           // scheduled brightness now, 0..100
  "auto_ct": 3000,          // scheduled CCT now, K
  "next_min": 530,          // local minute of day of the next schedule point, -1 if none
  "next_bri": 70,           // brightness at that point, 0..100
  "curve": [0, 0, ...]      // 48 values: brightness 0..100 at 00:00, 00:30, ... 23:30 local
},
"ip_city": "Bristol"        // may be empty
```

plus the ring:

```jsonc
"ring": {"on": true, "bri": 40, "hue": 30, "sat": 100, "effect": "firefly", "speed": 3},
"effects": ["solid", "breathe", "cycle", "candle", "firefly"]
```

- `set_terrarium_mode` with `{"mode": "off" | "manual" | "auto"}` returns error_code 0, or −1008 for a bad value.
- `set_terrarium_ring` takes any of `on, bri, hue, sat, effect, speed` (−1008 for a bad value).
- Standard Tapo fields: `brightness`, `device_on` and `color_temp` > 0 are the white (away from 3000 K the tint takes over the ring); `hue`/`saturation` set the **ring** colour and turn it on at its last level (which hands the ring back from a tint). `get_device_info` reports the colour temperature while a tint shows, else `color_temp` 0 with the ring's hue/saturation while the ring is lit.
- `set_device_info` follows the mode rules. The whole `get_device_info` reply is about 1.2 KB.

## Code map

| File | Role |
|---|---|
| `include/pins.h` | All GPIOs (C6 / S3 / C3), matching plan section 6.5 |
| `include/config.h` | Tunables: PWM, CCT emulation, fades, power budget, thermal limits |
| `include/secrets.h` | Git-ignored credentials (template `secrets.example.h`) |
| `include/tz_table.h` | IANA → POSIX time-zone table (generated by `scripts/gen_tz.py`) |
| `src/main.cpp` | Boot order: outputs → Wi-Fi → clock/location → scheduler → MQTT → HTTP server; periodic status |
| `src/light.*` | Tapo-visible state, Off/Manual/Auto modes, the channel mapping above, NVS persistence, the 200 Hz fade/output task |
| `src/geo.*` | NTP, time zone, IP geolocation (ip-api.com) with NVS cache and manual override |
| `src/solar.*` | NOAA sunrise/sunset |
| `src/schedule.*` | Schedule points, presets, evaluation, 48-point curve, the 1 Hz scheduler task |
| `src/web.*` | `esp_http_server` on port 80: portal and REST API; hosts the KLAP handlers |
| `src/mqtt_ha.*` | MQTT client and Home Assistant discovery |
| `web/index.html` | The portal (embedded gzipped by `scripts/embed_portal.py`) |
| `src/power.*` | CC source detection, NTC derating, `limit()`: the only path to the drivers |
| `src/white.*` | LEDC PWM on the LGS63032EP EN pin: 20 kHz / 10-bit normally, 2 kHz / 14-bit below 1.5 % duty (back above 2.5 %); the driver ignores EN pulses under 400 ns (0.8 % at 20 kHz). 1 kHz whined audibly and dimmed no further, so 2 kHz it is. `/api/status` → `white_pwm` shows the live frequency and duty |
| `src/ota.*` | OTA: portal upload, espota, firmware tag, rollback validation |
| `src/rgb.*` | RMT WS2812B driver |
| `src/net.*` | Wi-Fi station: saved/previous/built-in credentials, test-and-fall-back, scan; setup access point + captive DNS |
| `src/klap.*` | KLAP v2 crypto, device side (derivation as in the knob's client / python-kasa) |
| `src/tapo_server.*` | KLAP handlers on the shared HTTP server: handshake1/2, a 4-session table, seq replay check, 403 → client re-handshakes |
| `src/tapo_device.*` | The JSON methods |
| `scripts/short_includes.py` | Windows build fix, see below |
| `scripts/embed_portal.py`, `scripts/gen_tz.py` | Build-time portal embedding; the time-zone table generator |
| `scripts/build_info.py`, `scripts/ota_upload.py` | Build date and git hash for the firmware tag; adds the espota password and host port |
| `test/test_klap/` | Unity tests run on the device |

## Notes

- **Platform:** pioarduino **53.03.13** (Arduino-ESP32 3.1.3, IDF 5.3), with its own `packages_dir = ~/.platformio/packages-light` so it can't swap the framework under the knob's build (the knob stays on 53.03.10). 3.1.0 broke DNS on the C6: its libs were built with OpenThread's DNS64 lwIP hook, which fails every lookup without a Thread network (arduino-esp32 #10754, fixed in 3.1.1). NTP also uses the DHCP gateway (the Eero answers NTP), so the clock doesn't depend on DNS. It has no XIAO C6 board file, so the C6 env is `esp32-c6-devkitc-1` with Seeed's `XIAO_ESP32C6` variant and 4 MB flash. The variant's `initVariant()` selects the on-board antenna (GPIO3/GPIO14 low).
- **Windows build fix:** RISC-V gcc re-expands every `-I` onto the assembler's command line. With Arduino 3.1.0's ~300 C6 include dirs, that line is ~34 KB, over Windows' 32 KB limit ("cannot execute … as.exe: CreateProcess: No such file or directory"). `scripts/short_includes.py` emits those dirs as `-iprefix` / `-iwithprefixbefore`, which the compiler treats like `-I` but doesn't pass on to `as`.
- **Discovery:** the light doesn't answer Tapo UDP discovery (port 20002), so the Tapo app and `kasa discover` won't list it. Clients reach it by IP: `kasa --host <ip> --username … --password …`.

## Still to check

- espota over Wi-Fi (needs the firewall rule above) and pulling power mid-update.
- MQTT discovery in Home Assistant (no broker yet).
- The portal by eye on a phone and a desktop browser; the ring effects by eye.
- A successful Wi-Fi switch to a different network (the fallback path is tested).
- The setup access point on phones: the captive "sign in" pop-up on Android and iOS. Tested from a Windows laptop on 2026-12-04 (test build with `-DNET_TEST_FAKE_CREDS`): the access point opened ~30 s after boot, DNS and the generate_204 / hotspot-detect / connecttest probes were redirected to the portal, the scan listed the home network, a wrong password failed with the access point kept up, the right one joined and was saved, and the access point closed 2 min later. Still untested: the background retry rejoining the router after a power cut.
- The 2 kHz deep-dim range: no audible whine at the lowest levels (1 kHz whined).
- `pio test` on the new platform, and the S3 env (not built on 53.03.13).
- Pixel colour balance; temporal dithering for the low end is still not implemented.
