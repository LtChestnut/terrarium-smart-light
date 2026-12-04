#include "schedule.h"

#include <Arduino.h>
#include <Preferences.h>
#include <string.h>
#include <strings.h>

#include <algorithm>

#include "geo.h"
#include "light.h"

namespace schedule {
namespace {

constexpr uint8_t kBlobVersion = 3;  // 1: no ring fields (6 bytes per point), 2: no days (11)
constexpr int kPointBytes = 12;
const char *const kDaysName[] = {"all", "sun-thu", "fri-sat"};  // indexed by Days

SemaphoreHandle_t s_mu = nullptr;
Program s_prog;
Status s_status;

struct Lock {
  Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mu); }
};

constexpr Anchor C = Anchor::Clock, R = Anchor::Sunrise, S = Anchor::Sunset;

struct PresetDef {
  Preset info;
  uint8_t n;
  Point pts[8];
};

// NZ native mosses and ferns (docs/research/light-profile.md). Every preset peaks at <= 60 %
// brightness (~36 % duty), the no-heatsink thermal ceiling from bring-up (docs/bringup.md).
// Evenings follow the user's routine: 15 % from 21:00, off at 22:15 (Sunday-Thursday) or 23:30
// (Friday and Saturday). All points are the native 3000 K: a CCT away from native takes over the ring (the tint), and the ring is the user's.
constexpr int16_t kEve = 21 * 60, kBed = 22 * 60 + 15, kBedWe = 23 * 60 + 30;
constexpr Days kWk = Days::SunThu, kWe = Days::FriSat;
const PresetDef kPresets[] = {
    // Default: one compromise for a mixed planting. Hungry ferns (Blechnum) under the centre,
    // filmy ferns and mosses at the edge.
    {{"mixed", "Mixed ferns and mosses (60 %, evening 15 %, off 22:15, Fri/Sat 23:30)"},
     8,
     {{C, 8 * 60, 0, 3000}, {C, 9 * 60, 60, 3000}, {C, kEve - 30, 60, 3000}, {C, kEve, 15, 3000},
      {C, kBed, 15, 3000, kWk}, {C, kBed + 1, 0, 3000, kWk},
      {C, kBedWe, 15, 3000, kWe}, {C, kBedWe + 1, 0, 3000, kWe}}},
    // If filmy ferns or mosses bleach or brown.
    {{"shade", "Shade: filmy ferns and mosses (45 %, evening 15 %, off 22:15, Fri/Sat 23:30)"},
     8,
     {{C, 8 * 60, 0, 3000}, {C, 9 * 60, 45, 3000}, {C, kEve - 30, 45, 3000}, {C, kEve, 15, 3000},
      {C, kBed, 15, 3000, kWk}, {C, kBed + 1, 0, 3000, kWk},
      {C, kBedWe, 15, 3000, kWe}, {C, kBedWe + 1, 0, 3000, kWe}}},
    // If the hungrier ferns stretch: an earlier start at the same peak, so no extra heat.
    {{"longday", "Long day: hungrier ferns (from 07:00, 60 %, off 22:15, Fri/Sat 23:30)"},
     8,
     {{C, 7 * 60, 0, 3000}, {C, 8 * 60, 60, 3000}, {C, kEve - 30, 60, 3000}, {C, kEve, 15, 3000},
      {C, kBed, 15, 3000, kWk}, {C, kBed + 1, 0, 3000, kWk},
      {C, kBedWe, 15, 3000, kWe}, {C, kBedWe + 1, 0, 3000, kWe}}},
    // Daytime follows local sunrise and sunset; after sunset it holds 15 % until bedtime.
    {{"seasonal", "Seasonal: follows the sun, 15 % after sunset, off 22:15, Fri/Sat 23:30"},
     8,
     {{R, 30, 0, 3000}, {R, 90, 60, 3000}, {S, -90, 60, 3000}, {S, -30, 15, 3000},
      {C, kBed, 15, 3000, kWk}, {C, kBed + 1, 0, 3000, kWk},
      {C, kBedWe, 15, 3000, kWe}, {C, kBedWe + 1, 0, 3000, kWe}}},
};
constexpr size_t kNumPresets = sizeof(kPresets) / sizeof(kPresets[0]);

Preset s_presetList[kNumPresets + 1];

Program fromPreset(const PresetDef &d) {
  Program p;
  p.n = d.n;
  for (int i = 0; i < d.n; ++i) p.pts[i] = d.pts[i];
  return p;
}

bool samePoint(const Point &a, const Point &b) {
  return a.days == b.days && a.anchor == b.anchor && a.minutes == b.minutes && a.brightness == b.brightness && a.ct == b.ct &&
         a.ringBri == b.ringBri &&
         (a.ringBri < 0 || (a.ringHue == b.ringHue && a.ringSat == b.ringSat && a.ringEffect == b.ringEffect));
}

// NVS blob: version, count, then per point: anchor, minutes LE, brightness, ct LE (version 1
// stops here), ring brightness (int8), ring hue LE, ring saturation, ring effect
// (version 2 stops here), days.
void save(const Program &p) {
  uint8_t buf[2 + SCHEDULE_MAX_POINTS * kPointBytes];
  buf[0] = kBlobVersion;
  buf[1] = p.n;
  for (int i = 0; i < p.n; ++i) {
    uint8_t *b = buf + 2 + i * kPointBytes;
    const uint16_t m = static_cast<uint16_t>(p.pts[i].minutes);
    b[0] = uint8_t(p.pts[i].anchor);
    b[1] = m & 0xff;
    b[2] = m >> 8;
    b[3] = p.pts[i].brightness;
    b[4] = p.pts[i].ct & 0xff;
    b[5] = p.pts[i].ct >> 8;
    b[6] = static_cast<uint8_t>(p.pts[i].ringBri);
    b[7] = p.pts[i].ringHue & 0xff;
    b[8] = p.pts[i].ringHue >> 8;
    b[9] = p.pts[i].ringSat;
    b[10] = p.pts[i].ringEffect;
    b[11] = uint8_t(p.pts[i].days);
  }
  Preferences pr;
  if (!pr.begin("sched", false)) return;
  pr.putBytes("prog", buf, 2 + p.n * kPointBytes);
  pr.end();
}

bool load(Program &p) {
  uint8_t buf[2 + SCHEDULE_MAX_POINTS * kPointBytes];
  Preferences pr;
  if (!pr.begin("sched", false)) return false;
  if (!pr.isKey("prog")) {
    pr.end();
    return false;
  }
  const size_t len = pr.getBytes("prog", buf, sizeof(buf));
  pr.end();
  if (len < 2 || buf[0] < 1 || buf[0] > kBlobVersion || buf[1] > SCHEDULE_MAX_POINTS) return false;
  const unsigned size = buf[0] == 1 ? 6 : buf[0] == 2 ? 11 : kPointBytes;
  if (len != 2u + buf[1] * size) return false;
  p = Program{};
  p.n = buf[1];
  for (int i = 0; i < p.n; ++i) {
    const uint8_t *b = buf + 2 + i * size;
    p.pts[i].anchor = Anchor(b[0] <= 2 ? b[0] : 0);
    p.pts[i].minutes = static_cast<int16_t>(b[1] | (b[2] << 8));
    p.pts[i].brightness = b[3];
    p.pts[i].ct = b[4] | (b[5] << 8);
    if (size >= 12) p.pts[i].days = Days(b[11] <= 2 ? b[11] : 0);
    if (size >= 11) {
      p.pts[i].ringBri = static_cast<int8_t>(b[6]);
      p.pts[i].ringHue = b[7] | (b[8] << 8);
      p.pts[i].ringSat = b[9];
      p.pts[i].ringEffect = b[10];
    }
  }
  return true;
}

bool validate(const Program &p, char *err, size_t errLen) {
  if (p.n > SCHEDULE_MAX_POINTS) {
    snprintf(err, errLen, "at most %d points", SCHEDULE_MAX_POINTS);
    return false;
  }
  for (int i = 0; i < p.n; ++i) {
    const Point &q = p.pts[i];
    const bool clock = q.anchor == Anchor::Clock;
    if (clock ? (q.minutes < 0 || q.minutes > 1439) : (q.minutes < -720 || q.minutes > 720)) {
      snprintf(err, errLen, "point %d: minutes out of range (%s)", i + 1, clock ? "0..1439" : "-720..720");
      return false;
    }
    if (q.brightness > 100 || q.ct < CT_MIN_K || q.ct > CT_MAX_K) {
      snprintf(err, errLen, "point %d: brightness 0..100, ct %d..%d", i + 1, CT_MIN_K, CT_MAX_K);
      return false;
    }
    if (q.ringBri < -1 || q.ringBri > 100 || q.ringHue > 360 || q.ringSat > 100 ||
        q.ringEffect >= uint8_t(light::Effect::Count)) {
      snprintf(err, errLen, "point %d: ring bri -1..100, hue 0..360, sat 0..100, a known effect", i + 1);
      return false;
    }
  }
  return true;
}

int wrap(int m) {
  m %= 1440;
  return m < 0 ? m + 1440 : m;
}

struct Resolved {
  int min;
  uint8_t bri;
  uint16_t ct;
  int8_t idx;
};

// Resolves the program for one day; returns the count, sorted by minute (stable).
// ring = false: all points, white values. ring = true: only the ring points, ring brightness.
int resolve(const Program &p, int sunrise, int sunset, Resolved *out, bool ring = false) {
  int n = 0;
  for (int i = 0; i < p.n; ++i) {
    const Point &q = p.pts[i];
    if (ring && q.ringBri < 0) continue;
    const int base = q.anchor == Anchor::Sunrise ? sunrise : q.anchor == Anchor::Sunset ? sunset : 0;
    out[n++] = {wrap(base + q.minutes), ring ? static_cast<uint8_t>(q.ringBri) : q.brightness, q.ct,
                static_cast<int8_t>(i)};
  }
  std::stable_sort(out, out + n, [](const Resolved &a, const Resolved &b) { return a.min < b.min; });
  return n;
}

struct Value {
  float bri = 0;
  float ct = WHITE_NATIVE_K;
  int prev = -1, next = -1;  // indices into the resolved list
  int nextAbs = 0;           // next's minute counted from today's midnight
};

bool onDay(Days d, int wday) {  // wday: 0 = Sunday
  return d == Days::All || (d == Days::FriSat) == (wday == 5 || wday == 6);
}

// Value at minute m of a day with weekday wday. Looks a week either way, so every point's
// previous and next occurrence is found whichever days it applies to.
Value evaluate(const Resolved *r, int n, float m, int wday, const Program &p) {
  Value v;
  int prevAbs = 0;
  for (int d = -7; d <= 7; ++d) {
    for (int i = 0; i < n; ++i) {
      if (!onDay(p.pts[r[i].idx].days, (wday + d + 7) % 7)) continue;
      const int at = r[i].min + d * 1440;
      if (at <= m) {
        if (v.prev < 0 || at >= prevAbs) {
          v.prev = i;
          prevAbs = at;
        }
      } else if (v.next < 0 || at < v.nextAbs) {
        v.next = i;
        v.nextAbs = at;
      }
    }
  }
  if (v.prev < 0 || v.next < 0) return v;
  const Resolved &a = r[v.prev], &b = r[v.next];
  const float f = (m - prevAbs) / (v.nextAbs - prevAbs);
  v.bri = a.bri + (b.bri - a.bri) * f;
  v.ct = a.ct + (b.ct - a.ct) * f;
  return v;
}

void compute(Status &st, const Program &prog) {
  Status s;
  struct tm tm = {};
  time_t utc = 0;
  s.timeValid = geo::localNow(tm, utc);
  const uint32_t upS = millis() / 1000;
  float nowMin;
  if (s.timeValid) {
    nowMin = tm.tm_hour * 60 + tm.tm_min + tm.tm_sec / 60.0f;
  } else if (upS >= SCHEDULE_FALLBACK_AFTER_S) {
    s.freeRunning = true;
    nowMin = fmodf(SCHEDULE_FALLBACK_START_MIN + upS / 60.0f, 1440.0f);
  } else {
    st = s;  // waiting for the clock
    return;
  }
  s.active = true;
  s.now = static_cast<int>(nowMin);

  // Sunrise/sunset for today's local date.
  const geo::Info gi = geo::info();
  s.haveLocation = gi.haveLocation;
  int noon = 720;
  if (s.timeValid && gi.haveLocation) {
    const solar::Day d = solar::compute(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, gi.lat, gi.lon,
                                        geo::utcOffsetMin(utc));
    s.polar = d.polar;
    s.sunrise = d.sunrise;
    s.sunset = d.sunset;
    noon = d.noon;
    s.noon = d.noon;
  }
  const int rise = s.sunrise >= 0 ? s.sunrise : wrap(noon - SCHEDULE_NO_SUN_HALF_DAY_MIN);
  const int set = s.sunset >= 0 ? s.sunset : wrap(noon + SCHEDULE_NO_SUN_HALF_DAY_MIN);

  Resolved r[SCHEDULE_MAX_POINTS];
  const int n = resolve(prog, rise, set, r);
  const int wday = s.timeValid ? tm.tm_wday : 2;  // no clock: assume a weeknight
  const Value v = evaluate(r, n, nowMin, wday, prog);
  s.brightness = v.bri;
  s.ct = static_cast<uint16_t>(v.ct + 0.5f);
  if (v.prev >= 0 && v.next >= 0) {
    s.segFrom = r[v.prev].idx;
    s.segTo = r[v.next].idx;
    s.nextMin = r[v.next].min;
    s.nextBri = r[v.next].bri;
    s.nextCt = r[v.next].ct;
  }
  for (int i = 0; i < kCurvePoints; ++i) {
    s.curve[i] = static_cast<uint8_t>(evaluate(r, n, i * 30.0f, wday, prog).bri + 0.5f);
  }

  Resolved rr[SCHEDULE_MAX_POINTS];
  const int nr = resolve(prog, rise, set, rr, true);
  const Value rv = evaluate(rr, nr, nowMin, wday, prog);
  if (rv.prev >= 0) {
    const Point &from = prog.pts[rr[rv.prev].idx];  // colour and effect hold from the earlier point
    s.ringActive = true;
    s.ringBri = rv.bri;
    s.ringHue = from.ringHue;
    s.ringSat = from.ringSat;
    s.ringEffect = from.ringEffect;
  }

  if (s.timeValid) {
    const time_t midnight = utc - (tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec);
    if (s.sunrise >= 0) s.sunriseAt = midnight + s.sunrise * 60;
    if (s.sunset >= 0) s.sunsetAt = midnight + s.sunset * 60;
    if (s.nextMin >= 0) s.nextAt = midnight + v.nextAbs * 60;
  }
  st = s;
}

void task(void *) {
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    Program p;
    {
      Lock l;
      p = s_prog;
    }
    Status s;
    compute(s, p);
    {
      Lock l;
      s_status = s;
    }
    light::Scheduled ls;
    ls.valid = s.active;
    ls.brightness = s.brightness;
    ls.ct = s.ct;
    ls.ringValid = s.ringActive;
    ls.ringBri = s.ringBri;
    ls.ringHue = s.ringHue;
    ls.ringSat = s.ringSat;
    ls.ringEffect = light::Effect(s.ringEffect);
    light::setScheduled(ls);
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(1000));
  }
}

}  // namespace

void begin() {
  s_mu = xSemaphoreCreateMutex();
  for (size_t i = 0; i < kNumPresets; ++i) s_presetList[i] = kPresets[i].info;
  s_presetList[kNumPresets] = {nullptr, nullptr};
  if (!load(s_prog)) s_prog = fromPreset(kPresets[0]);  // first boot: mixed ferns and mosses
  Serial.printf("[sched] %u points (%s)\n", s_prog.n, matchingPreset() ? matchingPreset() : "custom");
  xTaskCreate(task, "sched", 4096, nullptr, 2, nullptr);
}

Program program() {
  Lock l;
  return s_prog;
}

bool setProgram(const Program &p, char *err, size_t errLen) {
  if (!validate(p, err, errLen)) return false;
  {
    Lock l;
    s_prog = p;
  }
  save(p);
  return true;
}

const Preset *presets() { return s_presetList; }

bool applyPreset(const char *id) {
  for (const PresetDef &d : kPresets) {
    if (id && !strcmp(id, d.info.id)) {
      char err[8];
      return setProgram(fromPreset(d), err, sizeof(err));
    }
  }
  return false;
}

const char *matchingPreset() {
  const Program p = program();
  for (const PresetDef &d : kPresets) {
    if (d.n != p.n) continue;
    bool same = true;
    for (int i = 0; i < p.n && same; ++i) same = samePoint(d.pts[i], p.pts[i]);
    if (same) return d.info.id;
  }
  return nullptr;
}

Status status() {
  Lock l;
  return s_status;
}

const char *anchorName(Anchor a) {
  switch (a) {
    case Anchor::Sunrise: return "sunrise";
    case Anchor::Sunset: return "sunset";
    default: return "clock";
  }
}

bool parseAnchor(const char *s, Anchor &out) {
  if (!s) return false;
  if (!strcasecmp(s, "clock")) out = Anchor::Clock;
  else if (!strcasecmp(s, "sunrise")) out = Anchor::Sunrise;
  else if (!strcasecmp(s, "sunset")) out = Anchor::Sunset;
  else return false;
  return true;
}

void toJson(const Program &p, JsonArray out) {
  for (int i = 0; i < p.n; ++i) {
    JsonObject o = out.add<JsonObject>();
    o["anchor"] = anchorName(p.pts[i].anchor);
    o["minutes"] = p.pts[i].minutes;
    o["brightness"] = p.pts[i].brightness;
    o["ct"] = p.pts[i].ct;
    o["days"] = kDaysName[uint8_t(p.pts[i].days)];
    if (p.pts[i].ringBri >= 0) {
      JsonObject r = o["ring"].to<JsonObject>();
      r["bri"] = p.pts[i].ringBri;
      r["hue"] = p.pts[i].ringHue;
      r["sat"] = p.pts[i].ringSat;
      r["effect"] = light::effectName(light::Effect(p.pts[i].ringEffect));
    }
  }
}

bool fromJson(JsonArrayConst in, Program &out, char *err, size_t errLen) {
  out = Program{};
  if (in.isNull()) {
    strlcpy(err, "expected an array of points", errLen);
    return false;
  }
  if (in.size() > SCHEDULE_MAX_POINTS) {
    snprintf(err, errLen, "at most %d points", SCHEDULE_MAX_POINTS);
    return false;
  }
  for (JsonObjectConst o : in) {
    Point &q = out.pts[out.n];
    if (!parseAnchor(o["anchor"] | "", q.anchor) || !o["minutes"].is<int>() || !o["brightness"].is<int>() ||
        !o["ct"].is<int>()) {
      snprintf(err, errLen, "point %d: needs anchor (clock|sunrise|sunset), minutes, brightness, ct", out.n + 1);
      return false;
    }
    const int m = o["minutes"], b = o["brightness"], k = o["ct"];
    if (m < -1440 || m > 1440 || b < 0 || b > 100 || k < 0 || k > 10000) {
      snprintf(err, errLen, "point %d: value out of range", out.n + 1);
      return false;
    }
    q.minutes = m;
    q.brightness = b;
    q.ct = k;
    if (!o["days"].isNull()) {
      const char *ds = o["days"] | "";
      int di = 0;
      while (di < 3 && strcmp(ds, kDaysName[di])) ++di;
      if (di == 3) {
        snprintf(err, errLen, "point %d: days must be all, sun-thu or fri-sat", out.n + 1);
        return false;
      }
      q.days = Days(di);
    }
    JsonObjectConst r = o["ring"];
    if (!r.isNull()) {
      light::Effect fx = light::Effect::Solid;
      const int rb = r["bri"] | -2, rh = r["hue"] | 0, rs = r["sat"] | 0;
      if (rb < 0 || rb > 100 || rh < 0 || rh > 360 || rs < 0 || rs > 100 ||
          (r["effect"].is<const char *>() && !light::parseEffect(r["effect"], fx))) {
        snprintf(err, errLen, "point %d: ring needs bri 0..100, hue 0..360, sat 0..100, effect", out.n + 1);
        return false;
      }
      q.ringBri = rb;
      q.ringHue = rh;
      q.ringSat = rs;
      q.ringEffect = uint8_t(fx);
    }
    ++out.n;
  }
  return validate(out, err, errLen);
}

}  // namespace schedule
