// Light model: two independent channels, the high-CRI white string and the RGB ring, plus the
// Off / Manual / Auto mode.
//
// White: on/off, brightness (perceptual, gamma GAMMA) and a colour temperature. The string is
// fixed at WHITE_NATIVE_K, so a CCT away from it is emulated as an RGB *tint* on the ring (warm
// amber below, cool blue above), shown only while the ring itself is off.
// Ring: brightness (0 = off; perceptual, 100 % = RING_MAX_BRI, a thermal cap), hue, saturation
// and a gentle effect (solid, breathe, cycle, candle, firefly) at speed 1..5. Effects are
// rendered in the 200 Hz output task, so every frame still passes through power::limit()
// (white first, the ring gets what's left).
//
// Modes (persisted in NVS):
//  - Off: everything dark, the schedule is ignored. Mode changes never touch the stored ring;
//    it lights again in Manual/Auto if it was on.
//  - Manual: the last manual command wins, whichever client sent it (Tapo, portal, MQTT).
//  - Auto: the schedule drives the white (and the ring, if the schedule has ring points).
// Rules for apply() (every apply() is a manual change):
//  - White off (Patch::On false) turns only the white off: Manual with the ring still lit, or
//    Off if the ring is off too. Darkening everything is setMode(Off) (Tapo device_on:false).
//  - White on, brightness or CCT -> Manual, white on. From Auto, Manual starts at the scheduled
//    levels so only the touched field changes.
//  - Ring change: in Auto with ring points in the schedule -> Manual (like the white). In Auto
//    without ring points the ring is manual-only and the mode stays Auto. In Off -> Manual with
//    the white still off (ring only). Ring off while the white is off -> Off.
//  - Only setMode(Auto) enters Auto; the scheduler's setScheduled() never changes the mode.
#pragma once

#include <stdint.h>

#include "config.h"

namespace light {

enum class Mode : uint8_t { Off = 0, Manual = 1, Auto = 2 };
enum class Effect : uint8_t { Solid = 0, Breathe, Cycle, Candle, Firefly, Count };

struct Ring {
  bool on = false;
  uint8_t bri = 0;         // 0..100 (100 = RING_MAX_BRI perceptual); 0 = off. `on` mirrors bri > 0
  uint16_t hue = 75;       // 0..360
  uint8_t sat = 80;        // 0..100
  Effect effect = Effect::Solid;
  uint8_t speed = 2;       // 1..5
};

struct State {
  bool on = false;                      // the white
  uint8_t brightness = DEFAULT_BRIGHTNESS;  // 1..100
  uint16_t colorTemp = WHITE_NATIVE_K;  // CT_MIN_K..CT_MAX_K
  Ring ring;
  char nickname[48] = {};               // UTF-8, plain (not base64)
};

// A partial update: only fields with their flag set change.
struct Patch {
  enum : uint16_t {
    On = 1, Brightness = 2, ColorTemp = 4, Nickname = 8,
    RingOn = 16, RingBri = 32, RingHue = 64, RingSat = 128, RingEffect = 256, RingSpeed = 512,
  };
  static constexpr uint16_t kWhite = On | Brightness | ColorTemp;
  static constexpr uint16_t kRing = RingOn | RingBri | RingHue | RingSat | RingEffect | RingSpeed;
  uint16_t mask = 0;
  State v;
};

// The scheduler's output. Not a manual change.
struct Scheduled {
  bool valid = false;        // a white value is available (clock or free-running clock)
  float brightness = 0;      // 0..100, perceptual
  uint16_t ct = WHITE_NATIVE_K;
  bool ringValid = false;    // the schedule has ring points (and valid)
  float ringBri = 0;         // 0..100
  uint16_t ringHue = 0;
  uint8_t ringSat = 0;
  Effect ringEffect = Effect::Solid;
};

struct Snapshot {
  Mode mode = Mode::Manual;
  State manual;     // the stored manual state
  State reported;   // what clients see: the mode and schedule applied
  Scheduled sched;
};

void begin();
// What clients see.
State get();
Snapshot snapshot();
// A manual change: applies, clamps, applies the mode rules and persists (debounced).
// Ring: brightness is the on/off state (0 = off); colour/effect/speed never switch it.
// RingOn maps to 0 / the last non-zero level; RingBri wins if both are set. Returns the reported state.
State apply(const Patch &p);
void setMode(Mode m);
Mode mode();
void setScheduled(const Scheduled &s);
// Writes pending state to NVS now (before a reboot, e.g. an OTA update).
void saveNow();
// During a firmware update: hold the ring's current frame (no effect animation) so flash writes
// can't disturb an effect mid-frame. Clears itself after OTA_HOLD_MAX_S.
void setUpdating(bool on);
// Revision counter, bumped on every change clients can see.
uint32_t revision();

const char *modeName(Mode m);  // "off" | "manual" | "auto"
bool parseMode(const char *s, Mode &out);
const char *effectName(Effect e);  // "solid" | "breathe" | "cycle" | "candle" | "firefly"
bool parseEffect(const char *s, Effect &out);

}  // namespace light
