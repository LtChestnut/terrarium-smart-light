// Hardware bring-up test (env:bringup). Standalone: bypasses the power-budget module, Wi-Fi and
// NVS on purpose, so a fault can be pinned on the board rather than the firmware. Do not ship it.
//
// On boot it prints pin diagnostics, then accepts one-line serial commands:
//   seq            run the timed test sequence (white on/off/levels, then RGB colours and sweep)
//   diag           pin diagnostics again
//   off            white and RGB off
//   en <0|1>       drive the LGS63032EP EN pin as a plain GPIO (no PWM)
//   w <0-100>      white PWM duty in % at 20 kHz (0 = off)
//   wf <hz> <pct>  white PWM at another frequency
//   c <r> <g> <b>  all pixels to this colour (0-255)
//   p <i> <r> <g> <b>  one pixel
//   sweep          10 s hue sweep across the ring
//   log <s> <dt>   thermal log for <s> seconds, one line every <dt> s (log 0 0 stops); see logTick()
//   tclr           clear an over-temperature trip (only once the NTC is below kTripClearC)
//
// Over-temperature cutoff (always active, here because this image has no power-budget module):
// NTC above kTripC drives EN low, blanks the pixels and latches both off until "tclr" or a reboot.
#include <Arduino.h>
#include <driver/gpio.h>

#include "pins.h"

namespace {

constexpr int kPixels = 6;
constexpr uint32_t kRmtHz = 10000000;            // 100 ns ticks
rmt_data_t kBit0 = {3, 1, 6, 0};        // 0.3 us high, 0.6 us low (datasheet typ)
rmt_data_t kBit1 = {6, 1, 3, 0};        // 0.6 us high, 0.3 us low
rmt_data_t s_sym[kPixels * 24];
uint8_t s_px[kPixels][3];                        // r, g, b
bool s_rmtOk = false;
enum class WhiteMode { Gpio, Pwm } s_whiteMode = WhiteMode::Gpio;
float s_whitePct = 0;                            // current white duty, for the thermal log
bool s_tripped = false;                          // over-temperature latch
constexpr float kTripC = 85.0f;
constexpr float kTripClearC = 60.0f;

// NTC: R4 10k from 3V3 to the node, RT1 10k B3950 to GND. Same maths as power.cpp ntcCelsius().
uint32_t ntcMv(int n = 16) {
  uint32_t sum = 0;
  for (int i = 0; i < n; ++i) sum += analogReadMilliVolts(PIN_NTC);
  return sum / n;
}

float ntcCelsius(uint32_t mv) {
  constexpr float kSupplyMv = 3300.0f;
  if (mv < 30 || mv > kSupplyMv - 30) return NAN;
  const float r = 10000.0f * mv / (kSupplyMv - mv);
  return 1.0f / (1.0f / 298.15f + logf(r / 10000.0f) / 3950.0f) - 273.15f;
}

void showPixels() {
  if (!s_rmtOk) { Serial.println("  [rgb] RMT not initialised"); return; }
  if (s_tripped) memset(s_px, 0, sizeof(s_px));  // over-temperature latch keeps the pixels dark too
  rmt_data_t *s = s_sym;
  for (int i = 0; i < kPixels; ++i) {
    const uint32_t grb = (uint32_t(s_px[i][1]) << 16) | (uint32_t(s_px[i][0]) << 8) | s_px[i][2];
    for (int b = 23; b >= 0; --b) *s++ = (grb >> b) & 1 ? kBit1 : kBit0;
  }
  if (!rmtWrite(PIN_RGB_DIN, s_sym, kPixels * 24, RMT_WAIT_FOR_EVER)) Serial.println("  [rgb] rmtWrite failed");
  delayMicroseconds(300);                        // reset/latch
}

void setAll(uint8_t r, uint8_t g, uint8_t b) {
  for (auto &p : s_px) { p[0] = r; p[1] = g; p[2] = b; }
  showPixels();
}

void hsv(float h, uint8_t v, uint8_t out[3]) {
  const float x = fmodf(h / 60.0f, 6.0f), f = x - floorf(x);
  const uint8_t up = v * f, dn = v * (1 - f);
  switch (int(x)) {
    case 0: out[0] = v; out[1] = up; out[2] = 0; break;
    case 1: out[0] = dn; out[1] = v; out[2] = 0; break;
    case 2: out[0] = 0; out[1] = v; out[2] = up; break;
    case 3: out[0] = 0; out[1] = dn; out[2] = v; break;
    case 4: out[0] = up; out[1] = 0; out[2] = v; break;
    default: out[0] = v; out[1] = 0; out[2] = dn; break;
  }
}

void whiteGpio(int level) {
  if (level && s_tripped) { Serial.println("  [white] refused: over-temperature trip latched (tclr)"); level = 0; }
  if (s_whiteMode == WhiteMode::Pwm) { ledcDetach(PIN_WHITE_PWM); s_whiteMode = WhiteMode::Gpio; }
  pinMode(PIN_WHITE_PWM, OUTPUT);
  digitalWrite(PIN_WHITE_PWM, level);
  gpio_set_direction((gpio_num_t)PIN_WHITE_PWM, GPIO_MODE_INPUT_OUTPUT);
  s_whitePct = level ? 100 : 0;
  delay(2);
  Serial.printf("  [white] EN driven %s, reads back %d\n", level ? "HIGH" : "LOW", gpio_get_level((gpio_num_t)PIN_WHITE_PWM));
}

void whitePwm(uint32_t hz, float pct) {
  if (pct <= 0 || s_tripped) { whiteGpio(0); return; }
  if (s_whiteMode == WhiteMode::Gpio) {
    if (!ledcAttach(PIN_WHITE_PWM, hz, 10)) { Serial.println("  [white] ledcAttach failed"); return; }
    s_whiteMode = WhiteMode::Pwm;
  } else {
    ledcChangeFrequency(PIN_WHITE_PWM, hz, 10);
  }
  const uint32_t counts = uint32_t(pct / 100.0f * 1023 + 0.5f);
  ledcWrite(PIN_WHITE_PWM, counts);
  s_whitePct = pct;
  Serial.printf("  [white] PWM %lu Hz, %.0f %% (%lu/1023)\n", (unsigned long)hz, pct, (unsigned long)counts);
}

void diag() {
  Serial.printf("[diag] chip %s rev %d, %lu MHz\n", ESP.getChipModel(), ESP.getChipRevision(), (unsigned long)ESP.getCpuFreqMHz());
  const uint32_t cc1 = analogReadMilliVolts(PIN_CC1), cc2 = analogReadMilliVolts(PIN_CC2), ntc = analogReadMilliVolts(PIN_NTC);
  const uint32_t cc = max(cc1, cc2);
  Serial.printf("[diag] CC on D0/D1: %lu / %lu mV -> %s\n", (unsigned long)cc1, (unsigned long)cc2,
                cc < 200 ? "NO SOURCE on J1 (VBUS absent: white driver and pixels unpowered)"
                : cc < 660 ? "Default USB" : cc < 1230 ? "USB-C 1.5 A" : "USB-C 3 A");
  Serial.printf("[diag] NTC on D2: %lu mV = %.1f C (expect ~1650 at 25 C; ~3300 = RT1 open)\n", (unsigned long)ntc, ntcCelsius(ntc));
  // RGB_DIN: drive low and high, read back (a short would read back wrong).
  const bool rmtWas = s_rmtOk;
  if (rmtWas) { rmtDeinit(PIN_RGB_DIN); s_rmtOk = false; }
  pinMode(PIN_RGB_DIN, OUTPUT);
  gpio_set_direction((gpio_num_t)PIN_RGB_DIN, GPIO_MODE_INPUT_OUTPUT);
  digitalWrite(PIN_RGB_DIN, LOW); delay(2); const int l = gpio_get_level((gpio_num_t)PIN_RGB_DIN);
  digitalWrite(PIN_RGB_DIN, HIGH); delay(2); const int h = gpio_get_level((gpio_num_t)PIN_RGB_DIN);
  Serial.printf("[diag] RGB_DIN drive LOW->%d HIGH->%d %s\n", l, h, (l == 0 && h == 1) ? "OK" : "FAULT (pin fighting the board)");
  s_rmtOk = rmtInit(PIN_RGB_DIN, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, kRmtHz);
  Serial.printf("[diag] RMT init on GPIO%d: %s\n", PIN_RGB_DIN, s_rmtOk ? "ok" : "FAILED");
  whiteGpio(0);  // EN HIGH readback is a separate command ("entest"): it flashes the white LEDs
}

// Drive EN high for ~2 ms and read it back (shorts check). Visible as a brief white flash.
void enTest() {
  whiteGpio(1);
  whiteGpio(0);
}

void step(int n, const char *what, uint32_t ms) {
  Serial.printf("STEP %d: %s (%lu s)\n", n, what, (unsigned long)(ms / 1000));
  delay(ms);
}

void sweep(uint32_t ms) {
  const uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    const float base = (millis() - t0) * 360.0f / 3000.0f;
    for (int i = 0; i < kPixels; ++i) hsv(base + i * 60.0f, 80, s_px[i]);
    showPixels();
    delay(20);
  }
}

void sequence() {
  Serial.println("=== SEQUENCE START ===");
  setAll(0, 0, 0); whiteGpio(0);                step(1, "ALL OFF", 3000);
  whiteGpio(1);                                 step(2, "WHITE FULL ON (EN steady high)", 4000);
  whiteGpio(0);                                 step(3, "WHITE OFF (EN low)", 3000);
  whitePwm(20000, 10);                          step(4, "WHITE PWM 10 %", 3000);
  whitePwm(20000, 30);                          step(5, "WHITE PWM 30 %", 3000);
  whitePwm(20000, 60);                          step(6, "WHITE PWM 60 %", 3000);
  whitePwm(20000, 100);                         step(7, "WHITE PWM 100 %", 3000);
  whitePwm(1000, 10);                           step(8, "WHITE PWM 10 % at 1 kHz", 3000);
  whiteGpio(0);
  setAll(80, 0, 0);                             step(9, "RGB ALL RED", 3000);
  setAll(0, 80, 0);                             step(10, "RGB ALL GREEN", 3000);
  setAll(0, 0, 80);                             step(11, "RGB ALL BLUE", 3000);
  setAll(60, 60, 60);                           step(12, "RGB ALL WHITE", 3000);
  Serial.println("STEP 13: RGB CHASE, one pixel at a time in chain order (LED20 first)");
  for (int i = 0; i < kPixels; ++i) {
    memset(s_px, 0, sizeof(s_px)); s_px[i][0] = 80; s_px[i][1] = 40; showPixels();
    Serial.printf("  pixel %d\n", i); delay(800);
  }
  Serial.println("STEP 14: RGB HUE SWEEP (10 s)");
  sweep(10000);
  setAll(0, 0, 0);
  Serial.println("=== SEQUENCE END (all off) ===");
}

// VBUS monitor: with the XIAO pin as input + pull-down, Q1 (gate 3V3) passes R9's pull-up to the
// pin only when VBUS is present, so RGB_DIN reads 1 = VBUS up, 0 = VBUS absent. Prints a timeline.
void monitor(uint32_t ms) {
  if (s_rmtOk) { rmtDeinit(PIN_RGB_DIN); s_rmtOk = false; }
  pinMode(PIN_RGB_DIN, INPUT_PULLDOWN);
  uint32_t up = 0, n = 0, drops = 0, ccMin = 9999, ccMax = 0;
  int last = -1;
  String tl;
  const uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    const int v = digitalRead(PIN_RGB_DIN);
    const uint32_t cc = max(analogReadMilliVolts(PIN_CC1), analogReadMilliVolts(PIN_CC2));
    ccMin = min(ccMin, cc); ccMax = max(ccMax, cc);
    up += v; ++n;
    if (v != last) { if (last == 1) ++drops; tl += String(millis() - t0) + "ms:" + (v ? "UP " : "DOWN "); last = v; }
    delay(2);
  }
  Serial.printf("  [mon] %lu ms: VBUS present %lu%% of %lu samples, %lu drops, CC %lu..%lu mV\n", (unsigned long)ms,
                (unsigned long)(up * 100 / n), (unsigned long)n, (unsigned long)drops, (unsigned long)ccMin, (unsigned long)ccMax);
  if (tl.length() > 600) tl = tl.substring(0, 600) + "...";
  Serial.printf("  [mon] %s\n", tl.c_str());
  s_rmtOk = rmtInit(PIN_RGB_DIN, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, kRmtHz);
}

// Thermal log and over-temperature cutoff, run from loop() so commands still work while logging.
// Line format (CSV after the tag): LOG,<elapsed s>,<NTC mV>,<NTC C>,<white duty %>
uint32_t s_logT0 = 0, s_logEndMs = 0, s_logDtMs = 0, s_logNext = 0, s_checkNext = 0;
bool s_logging = false;

void logStart(int secs, int dt) {
  if (secs <= 0 || dt <= 0) { s_logging = false; Serial.println("  [log] stopped"); return; }
  s_logT0 = millis(); s_logEndMs = uint32_t(secs) * 1000; s_logDtMs = uint32_t(dt) * 1000; s_logNext = 0;
  s_logging = true;
  Serial.printf("  [log] %d s every %d s: LOG,t_s,ntc_mv,ntc_c,duty_pct\n", secs, dt);
}

void logTick() {
  const uint32_t now = millis();
  if (now >= s_checkNext || (s_logging && now - s_logT0 >= s_logNext)) {
    s_checkNext = now + 500;
    const uint32_t mv = ntcMv();
    const float c = ntcCelsius(mv);
    if (!s_tripped && c > kTripC) {
      s_tripped = true;
      whiteGpio(0);
      showPixels();
      Serial.printf("!! OVER-TEMPERATURE: NTC %.1f C > %.0f C, white and RGB OFF and latched (tclr below %.0f C)\n", c, kTripC, kTripClearC);
    }
    if (s_logging && now - s_logT0 >= s_logNext) {
      Serial.printf("LOG,%.1f,%lu,%.2f,%.1f\n", (now - s_logT0) / 1000.0f, (unsigned long)mv, c, s_whitePct);
      s_logNext += s_logDtMs;
      if (s_logNext > s_logEndMs) { s_logging = false; Serial.println("  [log] done"); }
    }
  }
}

String s_line;

void handle(const String &cmd) {
  int a = 0, b = 0, c = 0, d = 0;
  if (cmd == "seq") sequence();
  else if (cmd == "diag") diag();
  else if (cmd == "entest") enTest();
  else if (cmd == "off") { whiteGpio(0); setAll(0, 0, 0); Serial.println("  off"); }
  else if (cmd == "sweep") sweep(10000);
  else if (sscanf(cmd.c_str(), "mon %d", &a) == 1) monitor(a);
  else if (sscanf(cmd.c_str(), "log %d %d", &a, &b) == 2) logStart(a, b);
  else if (cmd == "tclr") {
    const float t = ntcCelsius(ntcMv());
    if (t < kTripClearC) { s_tripped = false; Serial.printf("  trip cleared (NTC %.1f C)\n", t); }
    else Serial.printf("  still hot (NTC %.1f C), trip kept\n", t);
  }
  else if (sscanf(cmd.c_str(), "t %d %d %d %d", &a, &b, &c, &d) == 4) {
    kBit0 = {(uint16_t)a, 1, (uint16_t)b, 0}; kBit1 = {(uint16_t)c, 1, (uint16_t)d, 0};
    Serial.printf("  timing T0H %d T0L %d T1H %d T1L %d (x100 ns)\n", a, b, c, d);
  }
  else if (sscanf(cmd.c_str(), "en %d", &a) == 1) whiteGpio(a ? 1 : 0);
  else if (sscanf(cmd.c_str(), "wf %d %d", &a, &b) == 2) whitePwm(a, b);
  else if (sscanf(cmd.c_str(), "w %d", &a) == 1) whitePwm(20000, a);
  else if (sscanf(cmd.c_str(), "c %d %d %d", &a, &b, &c) == 3) { setAll(a, b, c); Serial.println("  colour set"); }
  else if (sscanf(cmd.c_str(), "p %d %d %d %d", &a, &b, &c, &d) == 4 && a >= 0 && a < kPixels) {
    s_px[a][0] = b; s_px[a][1] = c; s_px[a][2] = d; showPixels(); Serial.println("  pixel set");
  } else Serial.printf("  ? %s\n", cmd.c_str());
}

}  // namespace

void setup() {
  // EN low before anything else (R8 also holds it low).
  pinMode(PIN_WHITE_PWM, OUTPUT);
  digitalWrite(PIN_WHITE_PWM, LOW);
  Serial.begin(115200);
  delay(1500);
  analogReadResolution(12);
  for (uint8_t p : {PIN_CC1, PIN_CC2, PIN_NTC}) analogSetPinAttenuation(p, ADC_11db);
  Serial.println("\n[bringup] Terrarium Smart Light hardware test");
  diag();
  setAll(0, 0, 0);
  Serial.println("[bringup] ready: seq | diag | off | en 0/1 | w <pct> | wf <hz> <pct> | c r g b | p i r g b | sweep | log <s> <dt> | tclr");
}

void loop() {
  while (Serial.available()) {
    const char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      s_line.trim();
      if (s_line.length()) { Serial.printf("> %s\n", s_line.c_str()); handle(s_line); }
      s_line = "";
    } else {
      s_line += ch;
    }
  }
  logTick();
  delay(5);
}
