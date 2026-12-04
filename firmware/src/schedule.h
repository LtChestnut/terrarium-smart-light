// Daily lighting schedule and the 1 Hz scheduler task that drives the light in Auto mode.
//
// A program is up to SCHEDULE_MAX_POINTS points. Each is anchored to the clock (minutes = time
// of day) or to sunrise/sunset (minutes = signed offset), with a brightness 0..100 (0 = off)
// and a colour temperature in K (WHITE_NATIVE_K = plain white; others add the RGB tint).
// A point can also drive the RGB ring (ringBri >= 0): ring brightness is interpolated between
// ring points like the white; hue, saturation and effect hold from the earlier ring point.
// Points with ringBri = -1 leave the ring alone; a program with no ring points never touches it.
// A point applies every day, or only on Sunday-Thursday or Friday and Saturday (local calendar
// day), so weeknights and weekend nights can differ.
// Evaluation finds the points before and after now, over the days each applies to, and
// interpolates linearly (in perceptual brightness) between them, across midnight.
// The scheduler feeds light::setScheduled() every second; that never counts as a manual change.
#pragma once

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "config.h"
#include "solar.h"

namespace schedule {

enum class Anchor : uint8_t { Clock = 0, Sunrise = 1, Sunset = 2 };

enum class Days : uint8_t { All = 0, SunThu = 1, FriSat = 2 };

struct Point {
  Anchor anchor = Anchor::Clock;
  int16_t minutes = 0;     // Clock: 0..1439; Sunrise/Sunset: -720..720
  uint8_t brightness = 0;  // 0..100
  uint16_t ct = WHITE_NATIVE_K;
  Days days = Days::All;
  int8_t ringBri = -1;     // -1 = no ring control at this point, else 0..100
  uint16_t ringHue = 0;    // 0..360
  uint8_t ringSat = 0;     // 0..100
  uint8_t ringEffect = 0;  // light::Effect
};

struct Program {
  uint8_t n = 0;
  Point pts[SCHEDULE_MAX_POINTS];
};

constexpr int kCurvePoints = 48;  // every 30 min from 00:00 local

struct Status {
  bool timeValid = false;    // NTP clock
  bool freeRunning = false;  // no clock: running on uptime (SCHEDULE_FALLBACK_*)
  bool active = false;       // a value is available (timeValid || freeRunning)
  int now = -1;              // effective local minute of day
  bool haveLocation = false;
  solar::Polar polar = solar::Polar::None;
  int sunrise = -1, sunset = -1;  // local minute of day, -1 if none (polar, no location or clock)
  int noon = 720;            // solar noon (12:00 without a location); sun anchors use it when
                             // there is no sunrise/sunset
  time_t sunriseAt = 0, sunsetAt = 0;  // today's, as epochs (0 if unknown)
  float brightness = 0;      // scheduled now, 0..100
  uint16_t ct = WHITE_NATIVE_K;
  int8_t segFrom = -1, segTo = -1;  // program indices of the points around now
  int nextMin = -1;          // the next point after now (local minute of day), -1 if none
  uint8_t nextBri = 0;
  uint16_t nextCt = WHITE_NATIVE_K;
  time_t nextAt = 0;         // its epoch (0 if the clock isn't valid)
  uint8_t curve[kCurvePoints] = {};
  bool ringActive = false;   // the program has ring points (and a value is available)
  float ringBri = 0;         // scheduled ring brightness now, 0..100
  uint16_t ringHue = 0;
  uint8_t ringSat = 0;
  uint8_t ringEffect = 0;
};

void begin();
Program program();
// Validates (see Point) and saves. False with a message on error.
bool setProgram(const Program &p, char *err, size_t errLen);

struct Preset {
  const char *id;
  const char *title;
};
// Preset list, terminated by {nullptr, nullptr}.
const Preset *presets();
bool applyPreset(const char *id);
// The id of the preset the program equals, or nullptr ("custom").
const char *matchingPreset();

Status status();

const char *anchorName(Anchor a);  // "clock" | "sunrise" | "sunset"
bool parseAnchor(const char *s, Anchor &out);
// {"anchor":..,"minutes":..,"brightness":..,"ct":..,
//  "days":"all|sun-thu|fri-sat" (optional)[, "ring":{"bri","hue","sat","effect"}]} per point.
void toJson(const Program &p, JsonArray out);
bool fromJson(JsonArrayConst in, Program &out, char *err, size_t errLen);

}  // namespace schedule
