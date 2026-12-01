#include "white.h"

#include <Arduino.h>

#include "config.h"
#include "pins.h"

// Two PWM ranges, because the LGS63032EP ignores EN pulses shorter than 400 ns:
//  - normal: WHITE_PWM_FREQ_HZ (20 kHz, inaudible), where 400 ns is 0.8 % duty;
//  - deep dim: WHITE_DIM_FREQ_HZ (2 kHz) below WHITE_DIM_ENTER, where 400 ns is only 0.08 %, so the
//    floor can drop to WHITE_MIN_DUTY. The driver's output follows EN (chopped, not
//    filtered); its datasheet allows 100 Hz-100 kHz and recommends >= 120 Hz against flicker.
// Hysteresis between the two keeps the frequency from flapping during a fade.
namespace white {
namespace {
constexpr uint32_t kMaxHi = (1u << WHITE_PWM_BITS) - 1;
constexpr uint32_t kMaxLo = (1u << WHITE_DIM_BITS) - 1;
bool s_lowFreq = false;
uint32_t s_last = UINT32_MAX;
uint32_t s_freqHz = WHITE_PWM_FREQ_HZ;  // what the LEDC timer actually runs at (for diagnostics)
}  // namespace

void begin() {
  // R8 (100k) holds the LGS63032EP EN pin low, so the strings stay off until here.
  if (!ledcAttach(PIN_WHITE_PWM, WHITE_PWM_FREQ_HZ, WHITE_PWM_BITS)) {
    Serial.println("[white] LEDC attach failed");
  }
  write(0);
}

void write(float duty) {
  float d = 0;
  if (duty > 0.0f) {
    if (duty > 1.0f) duty = 1.0f;
    d = WHITE_MIN_DUTY + (1.0f - WHITE_MIN_DUTY) * duty;
  }
  // Pick the range; off (d == 0) keeps whichever is active.
  const bool wantLow = d > 0 && (s_lowFreq ? d < WHITE_DIM_EXIT : d < WHITE_DIM_ENTER);
  if (d > 0 && wantLow != s_lowFreq) {
    s_lowFreq = wantLow;
    s_freqHz = ledcChangeFrequency(PIN_WHITE_PWM, wantLow ? WHITE_DIM_FREQ_HZ : WHITE_PWM_FREQ_HZ,
                                   wantLow ? WHITE_DIM_BITS : WHITE_PWM_BITS);
    if (!s_freqHz) Serial.printf("[white] LEDC change to %s range failed\n", wantLow ? "deep-dim" : "normal");
    s_last = UINT32_MAX;  // resolution changed: always rewrite
  }
  const uint32_t kMax = s_lowFreq ? kMaxLo : kMaxHi;
  uint32_t counts = static_cast<uint32_t>(d * kMax + 0.5f);
  if (d > 0 && counts == 0) counts = 1;
  if (counts == s_last) return;
  s_last = counts;
  ledcWrite(PIN_WHITE_PWM, counts);
}

Pwm pwm() { return {s_freqHz, uint8_t(s_lowFreq ? WHITE_DIM_BITS : WHITE_PWM_BITS), s_last == UINT32_MAX ? 0 : s_last}; }

}  // namespace white
