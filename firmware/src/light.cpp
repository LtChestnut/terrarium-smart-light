#include "light.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_random.h>
#include <math.h>
#include <string.h>
#include <strings.h>

#include <atomic>

#include "config.h"
#include "power.h"
#include "rgb.h"
#include "white.h"

namespace light {
namespace {

constexpr uint32_t kSaveDelayMs = 5000;  // debounce NVS writes while a knob is turning
constexpr uint32_t kStateVersion = 1;
// Scheduled levels below this are "off" (any non-zero white level lights at WHITE_MIN_DUTY).
constexpr float kSchedOnPct = 0.5f;
constexpr const char *kEffectNames[] = {"solid", "breathe", "cycle", "candle", "firefly"};
// Effect speed 1..5 -> rate multiplier. 2 (the default) is slow and calm.
constexpr float kSpeedMul[] = {0.5f, 0.75f, 1.0f, 1.4f, 2.0f};
// Fireflies run faster (user feedback, 2026-12-01): speed 1 is the old speed 5, speed 5 is lively.
constexpr float kFlyMul[] = {2.0f, 3.0f, 4.5f, 6.0f, 8.0f};

uint8_t s_ringLast = 40;  // the ring's last non-zero brightness, for "on" without a level
SemaphoreHandle_t s_mu = nullptr;
State s_state;  // the manual state
Mode s_mode = Mode::DEFAULT_MODE;
Scheduled s_sched;
std::atomic<uint32_t> s_rev{1};
std::atomic<uint32_t> s_holdSinceMs{0};  // != 0: setUpdating(true)
uint32_t s_dirtyAtMs = 0;
bool s_dirty = false;

struct Lock {
  Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mu); }
};

template <typename T>
T clampv(T v, T lo, T hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

void load() {
  Preferences p;
  if (!p.begin("light", false)) {
    strlcpy(s_state.nickname, DEVICE_NICKNAME, sizeof(s_state.nickname));
    return;
  }
  if (p.getUInt("ver", 0) == kStateVersion) {
    s_state.on = p.getBool("on", false);
    s_state.brightness = clampv<uint8_t>(p.getUChar("bri", DEFAULT_BRIGHTNESS), 1, 100);
    const uint16_t ct = p.getUShort("ct", WHITE_NATIVE_K);  // 0 was the old colour mode
    s_state.colorTemp = ct ? clampv<uint16_t>(ct, CT_MIN_K, CT_MAX_K) : WHITE_NATIVE_K;
    // Saved before modes existed: on -> Manual, off -> Off.
    const uint8_t m = p.getUChar("mode", s_state.on ? uint8_t(Mode::Manual) : uint8_t(Mode::Off));
    s_mode = m <= uint8_t(Mode::Auto) ? Mode(m) : Mode::Manual;
    Ring &r = s_state.ring;
    // The ring's brightness is its only on/off state (0 = off). Older saves kept a separate flag.
    const bool on = p.getBool("r_on", false);
    const uint8_t bri = clampv<uint8_t>(p.getUChar("r_bri", r.bri), 0, 100);
    s_ringLast = clampv<uint8_t>(p.getUChar("r_last", bri ? bri : s_ringLast), 1, 100);
    r.bri = on ? bri : 0;
    r.on = r.bri > 0;
    r.hue = p.getUShort("r_hue", r.hue) % 361;
    r.sat = clampv<uint8_t>(p.getUChar("r_sat", r.sat), 0, 100);
    const uint8_t fx = p.getUChar("r_fx", 0);
    r.effect = fx < uint8_t(Effect::Count) ? Effect(fx) : Effect::Solid;
    r.speed = clampv<uint8_t>(p.getUChar("r_spd", r.speed), 1, 5);
  }
  if (p.getString("nick", s_state.nickname, sizeof(s_state.nickname)) == 0) {
    strlcpy(s_state.nickname, DEVICE_NICKNAME, sizeof(s_state.nickname));
  }
  p.end();
}

void save(const State &st, Mode m) {
  Preferences p;
  if (!p.begin("light", false)) return;
  p.putUInt("ver", kStateVersion);
  p.putUChar("mode", uint8_t(m));
  p.putBool("on", st.on);
  p.putUChar("bri", st.brightness);
  p.putUShort("ct", st.colorTemp);
  p.putBool("r_on", st.ring.on);
  p.putUChar("r_bri", st.ring.bri);
  p.putUChar("r_last", s_ringLast);
  p.putUShort("r_hue", st.ring.hue);
  p.putUChar("r_sat", st.ring.sat);
  p.putUChar("r_fx", uint8_t(st.ring.effect));
  p.putUChar("r_spd", st.ring.speed);
  p.putString("nick", st.nickname);
  p.end();
}

uint8_t pct(float b) {
  const int v = static_cast<int>(b + 0.5f);
  return v < 1 ? 1 : (v > 100 ? 100 : v);
}

bool sameRing(const Ring &a, const Ring &b) {
  return a.on == b.on && a.bri == b.bri && a.hue == b.hue && a.sat == b.sat && a.effect == b.effect &&
         a.speed == b.speed;
}

bool schedRing() { return s_sched.valid && s_sched.ringValid; }

// The state clients see. Caller holds the lock.
State reportedLocked() {
  State r = s_state;
  if (s_mode == Mode::Off) {
    r.on = false;
    r.ring.on = false;
    r.ring.bri = 0;  // report what the ring does: dark (the stored level comes back on leaving Off)
  } else if (s_mode == Mode::Auto) {
    r.on = s_sched.valid && s_sched.brightness >= kSchedOnPct;
    if (r.on) r.brightness = pct(s_sched.brightness);
    if (s_sched.valid) r.colorTemp = s_sched.ct;
    if (schedRing()) {
      r.ring.on = s_sched.ringBri >= kSchedOnPct;
      r.ring.bri = r.ring.on ? pct(s_sched.ringBri) : 0;
      r.ring.hue = s_sched.ringHue;
      r.ring.sat = s_sched.ringSat;
      r.ring.effect = s_sched.ringEffect;
    }
  }
  return r;
}

// Leaving Auto by a manual change: start from what the light shows now. Caller holds the lock.
void adoptScheduled() {
  if (!s_sched.valid) return;
  const State r = reportedLocked();
  s_state.on = r.on;
  s_state.brightness = r.brightness;
  s_state.colorTemp = r.colorTemp;
  if (s_sched.ringValid) s_state.ring = r.ring;
}

// A client-visible change that should be saved. Caller holds the lock.
void touch() {
  s_dirty = true;
  s_dirtyAtMs = millis();
  s_rev.fetch_add(1);
}

// ---- Rendering (output task only) --------------------------------------------------------------

// Perceptual brightness 0..100 % -> linear 0..1.
float curve(float p) { return powf(p / 100.0f, GAMMA); }

void hueToRgb(float hue, float &r, float &g, float &b) {
  hue = fmodf(hue, 360.0f);
  if (hue < 0) hue += 360.0f;
  const float h = hue / 60.0f;
  const float x = 1.0f - fabsf(fmodf(h, 2.0f) - 1.0f);
  switch (static_cast<int>(h)) {
    case 0: r = 1; g = x; b = 0; break;
    case 1: r = x; g = 1; b = 0; break;
    case 2: r = 0; g = 1; b = x; break;
    case 3: r = 0; g = x; b = 1; break;
    case 4: r = x; g = 0; b = 1; break;
    default: r = 1; g = 0; b = x; break;
  }
}

float rand01() { return (esp_random() & 0xFFFFFF) / 16777216.0f; }
float smooth(float t) { return t <= 0 ? 0 : t >= 1 ? 1 : t * t * (3 - 2 * t); }

// Per-pixel effect state.
struct Fx {
  float candle[NUM_PIXELS] = {};
  float candleTarget[NUM_PIXELS] = {};
  uint8_t flyPhase[NUM_PIXELS] = {};  // 0 idle, 1 rising, 2 holding, 3 falling
  float flyT[NUM_PIXELS] = {};
  float flyRise[NUM_PIXELS] = {}, flyHold[NUM_PIXELS] = {}, flyFall[NUM_PIXELS] = {}, flyPeak[NUM_PIXELS] = {};
};

// Linear 0..1 RGB targets for the ring at perceptual level `pctLevel` (0..100 on the ring scale).
void renderRing(const Ring &r, float pctLevel, float t, float dt, Fx &fx, float out[][3]) {
  const float mul = kSpeedMul[clampv<uint8_t>(r.speed, 1, 5) - 1];
  const float level = pctLevel * (RING_MAX_BRI / 100.0f);  // perceptual 0..RING_MAX_BRI
  for (int i = 0; i < NUM_PIXELS; ++i) {
    float m = 1.0f, hue = r.hue, sat = r.sat / 100.0f;
    switch (r.effect) {
      case Effect::Breathe:  // a slow pulse, never fully dark (10 s period at 1x)
        m = 0.2f + 0.8f * (0.5f - 0.5f * cosf(2.0f * PI * t * mul / 10.0f));
        break;
      case Effect::Cycle:  // hue drifts round the wheel (90 s per turn at 1x), spread over the ring
        hue = r.hue + t * mul * 4.0f + i * (120.0f / NUM_PIXELS);
        break;
      case Effect::Candle: {  // flicker in the selected colour: each pixel wanders between ~50 and 100 %
        if (fx.candleTarget[i] == 0 || rand01() < 4.0f * mul * dt) fx.candleTarget[i] = 0.5f + 0.5f * rand01();
        fx.candle[i] += (fx.candleTarget[i] - fx.candle[i]) * fminf(1.0f, 6.0f * mul * dt);
        m = fx.candle[i];
        hue = r.hue - (1.0f - m) * 16.0f;  // a flame reddens as it dips: up to -8 deg at the dimmest
        if (hue < 0) hue += 360.0f;
        break;
      }
      case Effect::Firefly: {  // pixels glow up and fade away at random, each with its own timing
        const float f = kFlyMul[clampv<uint8_t>(r.speed, 1, 5) - 1];
        float &ft = fx.flyT[i];
        uint8_t &ph = fx.flyPhase[i];
        ft += dt;
        if (ph == 0 && rand01() < 0.12f * f * dt) {  // idle pixel: ~0.12 x f starts per second
          ph = 1;
          ft = 0;
          fx.flyRise[i] = 1.5f / f * (0.7f + 0.6f * rand01());  // each +-30 %
          fx.flyHold[i] = 1.0f / f * (0.5f + rand01());
          fx.flyFall[i] = 2.5f / f * (0.7f + 0.6f * rand01());
          fx.flyPeak[i] = 0.6f + 0.4f * rand01();
        } else if (ph == 1 && ft >= fx.flyRise[i]) {
          ph = 2;
          ft = 0;
        } else if (ph == 2 && ft >= fx.flyHold[i]) {
          ph = 3;
          ft = 0;
        } else if (ph == 3 && ft >= fx.flyFall[i]) {
          ph = 0;
        }
        const float env = ph == 1 ? smooth(ft / fx.flyRise[i]) : ph == 2 ? 1.0f
                          : ph == 3 ? 1.0f - smooth(ft / fx.flyFall[i]) : 0.0f;
        m = env * fx.flyPeak[i];
        break;
      }
      default:
        break;
    }
    float cr, cg, cb;
    hueToRgb(hue, cr, cg, cb);
    const float lin = curve(level * m);
    out[i][0] = (1.0f - sat * (1.0f - cr)) * lin;
    out[i][1] = (1.0f - sat * (1.0f - cg)) * lin;
    out[i][2] = (1.0f - sat * (1.0f - cb)) * lin;
  }
}

// The white's CCT tint on the ring. A colour temperature away from WHITE_NATIVE_K owns the ring
// (the ring's own settings are kept and come back at the native CCT).
void renderTint(uint16_t ct, float whitePct, float out[][3]) {
  float t = 0, cr = 0, cg = 0, cb = 0;
  if (ct < WHITE_NATIVE_K) {
    t = float(WHITE_NATIVE_K - ct) / (WHITE_NATIVE_K - CT_MIN_K);
    cr = 1.0f; cg = 0.35f; cb = 0.02f;   // amber
  } else if (ct > WHITE_NATIVE_K) {
    t = float(ct - WHITE_NATIVE_K) / (CT_MAX_K - WHITE_NATIVE_K);
    cr = 0.25f; cg = 0.45f; cb = 1.0f;   // sky blue
  }
  const float k = fminf(t, 1.0f) * CCT_TINT_MAX * curve(whitePct);
  for (int i = 0; i < NUM_PIXELS; ++i) {
    out[i][0] = cr * k;
    out[i][1] = cg * k;
    out[i][2] = cb * k;
  }
}

// Fade in perceptual space (linear^(1/gamma)) at a fixed full-scale rate.
float toP(float lin) { return lin > 0 ? powf(lin, 1.0f / GAMMA) : 0.0f; }
float toL(float p) { return p > 0 ? powf(p, GAMMA) : 0.0f; }
float slew(float cur, float target, float step) {
  if (cur < target) return cur + step < target ? cur + step : target;
  return cur - step > target ? cur - step : target;
}

uint8_t to8(float v) {
  const int x = static_cast<int>(v * 255.0f + 0.5f);
  return x < 0 ? 0 : (x > 255 ? 255 : x);
}

void outputTask(void *) {
  const float step = 1000.0f / (FADE_MS * OUTPUT_HZ);
  const float dt = 1.0f / OUTPUT_HZ;
  const TickType_t period = pdMS_TO_TICKS(1000 / OUTPUT_HZ);
  float pw = 0;                       // current perceptual white
  float pp[NUM_PIXELS][3] = {};       // current perceptual ring
  float target[NUM_PIXELS][3] = {};
  static Fx fx;
  uint32_t n = 0;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    if (n++ % (OUTPUT_HZ / 10) == 0) power::update();

    State st;
    Mode m;
    Scheduled sc;
    bool doSave = false;
    {
      Lock l;
      st = s_state;
      m = s_mode;
      sc = s_sched;
      if (s_dirty && millis() - s_dirtyAtMs >= kSaveDelayMs) {
        s_dirty = false;
        doSave = true;
      }
    }
    if (doSave) save(st, m);

    // What to show: white level + CCT, and the ring (state + level).
    float whitePct = 0, ringPct = 0;
    uint16_t ct = st.colorTemp;
    Ring ring = st.ring;
    if (m == Mode::Manual) {
      if (st.on) whitePct = st.brightness;
      if (ring.on) ringPct = ring.bri;
    } else if (m == Mode::Auto) {
      if (sc.valid && sc.brightness >= kSchedOnPct) whitePct = sc.brightness;
      if (sc.valid) ct = sc.ct;
      if (sc.valid && sc.ringValid) {
        ring.hue = sc.ringHue;
        ring.sat = sc.ringSat;
        ring.effect = sc.ringEffect;
        if (sc.ringBri >= kSchedOnPct) ringPct = sc.ringBri;
      } else if (ring.on) {
        ringPct = ring.bri;
      }
    }

    const float t = (n % (OUTPUT_HZ * 7200u)) * dt;  // effect clock, wrapped to keep float precision
    const uint32_t hold = s_holdSinceMs.load();
    if (hold && millis() - hold > OTA_HOLD_MAX_S * 1000UL) s_holdSinceMs = 0;
    if (!hold) {  // during an update the ring keeps its last frame
      if (ct != WHITE_NATIVE_K) renderTint(ct, whitePct, target);  // the CCT owns the ring
      else if (ringPct > 0) renderRing(ring, ringPct, t, dt, fx, target);
      else renderTint(ct, whitePct, target);  // native: dark
    }

    pw = slew(pw, toP(whitePct > 0 ? curve(whitePct) : 0), step);
    rgb::Pixel px[NUM_PIXELS];
    for (int i = 0; i < NUM_PIXELS; ++i) {
      for (int c = 0; c < 3; ++c) pp[i][c] = slew(pp[i][c], toP(target[i][c]), step);
      px[i] = {to8(toL(pp[i][0])), to8(toL(pp[i][1])), to8(toL(pp[i][2]))};
    }
    float w = toL(pw);
    power::limit(w, px, NUM_PIXELS);  // the only path to the drivers
    white::write(w);
    rgb::show(px, NUM_PIXELS);

    vTaskDelayUntil(&wake, period);
  }
}

}  // namespace

void begin() {
  s_mu = xSemaphoreCreateMutex();
  load();
  Serial.printf("[light] restored: mode %s, white %s %u %% %u K, ring %s %u %% %s\n", modeName(s_mode),
                s_state.on ? "on" : "off", s_state.brightness, s_state.colorTemp, s_state.ring.on ? "on" : "off",
                s_state.ring.bri, effectName(s_state.ring.effect));
  white::begin();
  rgb::begin();
  power::begin();
  xTaskCreate(outputTask, "output", 4096, nullptr, 5, nullptr);
}

State get() {
  Lock l;
  return reportedLocked();
}

Snapshot snapshot() {
  Lock l;
  Snapshot sn;
  sn.mode = s_mode;
  sn.manual = s_state;
  sn.reported = reportedLocked();
  sn.sched = s_sched;
  return sn;
}

uint32_t revision() { return s_rev.load(); }

void setUpdating(bool on) { s_holdSinceMs = on ? (millis() | 1) : 0; }

void saveNow() {
  State st;
  Mode m;
  {
    Lock l;
    st = s_state;
    m = s_mode;
    s_dirty = false;
  }
  save(st, m);
}

Mode mode() {
  Lock l;
  return s_mode;
}

State apply(const Patch &p) {
  Lock l;
  State &s = s_state;
  const State &v = p.v;
  const uint16_t m = p.mask;
  const bool white = m & Patch::kWhite;
  const bool ring = m & Patch::kRing;
  // The CCT tint shown right now (Auto shows the scheduled CCT). A direct ring change while it
  // shows hands the ring back: native CCT, and out of Auto so the change is visible.
  const uint16_t shownCt = s_mode == Mode::Auto && s_sched.valid ? s_sched.ct : s.colorTemp;
  const bool ringTakesOver = ring && shownCt != WHITE_NATIVE_K;
  const bool leaveAuto = s_mode == Mode::Auto && (white || (ring && (schedRing() || ringTakesOver)));
  if (leaveAuto) adoptScheduled();
  if (ringTakesOver && !(m & Patch::ColorTemp)) s.colorTemp = WHITE_NATIVE_K;

  if (m & Patch::On) s.on = v.on;
  if (m & Patch::Brightness) s.brightness = clampv<uint8_t>(v.brightness, 1, 100);
  if (m & Patch::ColorTemp) s.colorTemp = clampv<uint16_t>(v.colorTemp, CT_MIN_K, CT_MAX_K);
  if (m & Patch::Nickname) strlcpy(s.nickname, v.nickname, sizeof(s.nickname));
  Ring &r = s.ring;
  if (m & Patch::RingHue) r.hue = v.ring.hue % 361;
  if (m & Patch::RingSat) r.sat = clampv<uint8_t>(v.ring.sat, 0, 100);
  if (m & Patch::RingEffect) r.effect = v.ring.effect < Effect::Count ? v.ring.effect : Effect::Solid;
  if (m & Patch::RingSpeed) r.speed = clampv<uint8_t>(v.ring.speed, 1, 5);
  // The ring's brightness is its on/off state: 0 = off. Colour, effect and speed never switch it
  // on or off. RingOn (Tapo/HA/API "on") maps onto it: off -> 0, on -> the last non-zero level.
  // An explicit brightness wins over RingOn in the same patch.
  if (m & Patch::RingBri) {
    r.bri = clampv<uint8_t>(v.ring.bri, 0, 100);
  } else if (m & Patch::RingOn) {
    r.bri = v.ring.on ? (r.bri ? r.bri : s_ringLast) : 0;
  }
  if (r.bri) s_ringLast = r.bri;
  r.on = r.bri > 0;

  // Mode rules (see light.h).
  if ((m & Patch::On) && !v.on) {
    // White off. The ring is a separate channel: if it is lit, only the white goes off (Manual);
    // with the ring off too there's nothing left, so Off. Off stays Off.
    s.on = false;
    s_mode = s_mode != Mode::Off && r.on ? Mode::Manual : Mode::Off;
  } else if (white) {
    s_mode = Mode::Manual;
    s.on = true;
  } else if (ring) {
    if (s_mode == Mode::Off) {
      s_mode = Mode::Manual;
      s.on = false;  // ring only: the white stays off
    } else if (leaveAuto) {
      s_mode = Mode::Manual;
    }
    if (s_mode == Mode::Manual && !s.on && !r.on) s_mode = Mode::Off;
  }
  touch();
  return reportedLocked();
}

void setMode(Mode m) {
  Lock l;
  if (m == Mode::Manual && s_mode == Mode::Auto) adoptScheduled();
  s_mode = m;
  if (m == Mode::Off) s_state.on = false;
  if (m == Mode::Manual) s_state.on = true;
  touch();
}

void setScheduled(const Scheduled &sc) {
  Scheduled c = sc;
  c.brightness = clampv(c.brightness, 0.0f, 100.0f);
  c.ringBri = clampv(c.ringBri, 0.0f, 100.0f);
  if (!c.valid) c.brightness = 0;
  Lock l;
  const State before = reportedLocked();
  s_sched = c;
  const State after = reportedLocked();
  if (before.on != after.on || before.brightness != after.brightness || before.colorTemp != after.colorTemp ||
      !sameRing(before.ring, after.ring)) {
    s_rev.fetch_add(1);  // visible to clients, but not a manual change and nothing to save
  }
}

const char *modeName(Mode m) {
  switch (m) {
    case Mode::Off: return "off";
    case Mode::Auto: return "auto";
    default: return "manual";
  }
}

bool parseMode(const char *s, Mode &out) {
  if (!s) return false;
  if (!strcasecmp(s, "off")) out = Mode::Off;
  else if (!strcasecmp(s, "manual")) out = Mode::Manual;
  else if (!strcasecmp(s, "auto")) out = Mode::Auto;
  else return false;
  return true;
}

const char *effectName(Effect e) { return e < Effect::Count ? kEffectNames[uint8_t(e)] : "solid"; }

bool parseEffect(const char *s, Effect &out) {
  if (!s) return false;
  for (uint8_t i = 0; i < uint8_t(Effect::Count); ++i) {
    if (!strcasecmp(s, kEffectNames[i])) {
      out = Effect(i);
      return true;
    }
  }
  return false;
}

}  // namespace light
