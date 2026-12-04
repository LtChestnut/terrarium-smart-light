# Hardware bring-up log

Board: PCB 1.0 (git tag `1.0`), JLCPCB Economic PCBA, with U1 (XIAO ESP32-C6, chip rev 2) hand-soldered.

## Session 1: 2026-11-30

### Setup
- J1 on a USB-C PD wall charger (5 V 3 A), C-to-C cable.
- XIAO USB-C to the PC (COM3) for flashing and serial.
- Test firmware: the `bringup` PlatformIO env ([firmware/bringup/bringup.cpp](../firmware/bringup/bringup.cpp)). It is standalone (no Wi-Fi, no power-budget module) so that faults point at the board, not the firmware.

### Symptoms reported
- White LEDs did not respond to dimming. They blinked, then glowed dimly even with EN driven low.
- RGB pixels never lit, in any colour or with any of three data timings.
- The RGB data line was "pulled high". This turned out to be expected (see below).
- The NTC read 3.3 V.
- The pixels felt warm, with the white LEDs off.

### Findings

**1. Firmware bug: white PWM never started (fixed).** The firmware asked for 20 kHz at 11 bits. The C6 LEDC clock is 40 MHz, which gives only 2000 counts at 20 kHz, so `ledcAttach` failed. Nothing then drove EN, which explains why dimming never worked in the main firmware.
- Fix: `WHITE_PWM_BITS` changed to 10 in [config.h](../firmware/include/config.h). Plan section 6.6 and the firmware README were updated to match.
- After the fix, the user saw the white LEDs dim with PWM at 10 %, 30 % and 60 %.

**2. Suspected open GND joint on U1 (the XIAO GND castellation, pin 13): to be resoldered.** U1 pin 13 has no GND via nearby and reaches GND only through the F.Cu pour. With that joint open, the XIAO's ground is the PC's USB ground and the board's ground is the charger's. Every remaining symptom fits:

| Symptom | Explanation |
|---|---|
| White glows or blinks with EN "low"; dimming erratic | U2 sees EN relative to board GND, and the XIAO's 0 V floats. 0.6–1.2 V on EN gives analog dimming (~25–100 %), and the digital threshold is 0.35–0.5 V. |
| CC reading wandered 0.45–2.2 V and swung with white load | CC is measured against the XIAO's GND. With the white off it read 1.8–1.97 V, and with it on 0.7–2.2 V. A solid ground should give a steady ~1.69 V (3 A Rp). |
| NTC stuck at 3.3 V | The divider checks out (below), so the ADC's ground reference must be wrong. |
| RGB pixels dark | The data has no common ground with the pixels. |
| D8 read HIGH with the internal pull-down while J1 was unpowered | The two grounds were floating relative to each other. |

### Ruled out
- **PCB connectivity:** U1, U2, Q1, R8, R9, J1, the sense/OVP/inductor nets, the string ends and the pixel pads all match the schematic. `kicad-cli pcb drc --schematic-parity` gives 0 unconnected items and 0 parity issues; the only violations are text thickness and one library footprint mismatch. The PCB has not changed since the Gerbers were exported.
- **U2 pinout:** the LGS63032EP ESOP-8 pins (1 FB, 2 GND, 3/4 SW, 5 VIN, 6 NC, 7 OVP, 8 EN) match the footprint. EN draws only 5–10 µA, so there is no internal pull-up.
- **Pixels:** the pinout (1 VDD, 2 DO, 3 GND, 4 DI) and the 24-bit GRB protocol match the datasheet. The user confirmed all six pixels are oriented to the silkscreen.
- **"RGB data pulled high":** this is expected. With the XIAO not driving, R9 pulls LED20 DIN to 5 V through Q1.
- **VBUS:** it stays present (detected through Q1/R9 on D3) with the white driver off and on. That detector only shows presence, not sag.
- **XIAO pins:** D3 and D8 read back correctly when driven HIGH and LOW (no shorts). RMT starts on GPIO21.

### Measurements (user, multimeter, in circuit)
- RT1 reads 8.8 kΩ on the 200 k range: correct for a 10 k NTC on a warm board.
- R4 reads 1.0 kΩ. I first put this down to the ESP32 GPIO2 protection diode, but session 2 found a solder bridge across R4.
- The top of the divider goes to 3V3, and the bottom (RT1) beeps to GND.

### Notes
- The leftover pin test from the previous session (`test/test_pins`, no longer in the repo) had wrong expectations. It expected CC2 below 1.5 V, which a 3 A source exceeds, and its "D8 NOT connected" verdict is what a correctly fitted 100 k pull-down produces. Ignore those results.
- In `firmware/bringup`, the first pixel timing (0.5 µs T1L) was outside the datasheet's 0.20–0.35 µs. It is now 0.3/0.6 and 0.6/0.3 µs, the datasheet typicals. The main firmware's 0.3/0.7 and 0.7/0.3 µs are in spec.

### Next steps
1. Reflow the U1 GND castellation (right side, second from the USB end, between 5V and 3V3) with flux, making sure the solder wets the PCB pad. Checking the 5V and 3V3 joints next to it is worthwhile too.
2. Confirm with the board unpowered: the XIAO GND pad or USB shell beeps to RT1's bottom pad.
3. Confirm with the board powered, black lead on board GND:
   - The NTC node reads ~1.5 V on the meter, and `diag` reports about the same.
   - The XIAO USB shell reads 0 V.
   - CC reads a steady ~1.69 V.
4. Re-run `diag` and `seq`. Keep the white LEDs off (`en 0`) during the RGB tests.
5. If the pixels still stay dark, measure LED20 VDD–GND (5 V) and DIN at idle (5 V), then check the data rise time through R9 (3.3 kΩ).
6. Possible design change for the next revision: add GND vias right at U1 pin 13. Also consider a GND test pad.

## Session 2: 2026-12-01 (all bring-up tests pass)

Same setup as session 1. Between the sessions, the U1 GND castellation was reflowed.

### Results
- **GND fix confirmed.** CC reads a steady 1693–1729 mV (USB-C 3 A, expected ~1.69 V), both with the white off and at 30 %. Before the rework it swung between 0.45 and 2.2 V. This confirms that the open U1 GND joint caused the session 1 faults.
- **White channel: pass.** The full `seq` ran: off, full on, off, then PWM 10/30/60/100 % at 20 kHz and 10 % at 1 kHz. Dimming was visible, and the LEDs went fully dark with EN low (no glow).
- **RGB: pass.** All six pixels showed red, green, blue and white correctly, the chase went pixel by pixel round the ring in chain order, and the hue sweep worked. The white LEDs were held off throughout.
- **NTC: fixed.** It still read 3.3 V after the GND rework. The user then found a **small solder bridge across R4** (an assembly defect), which tied the NTC node to 3V3 and probably caused the odd 1.0 kΩ reading in session 1. After removing it, D2 reads 1724 mV: RT1 at 10.9 kΩ, or about 23 °C at room temperature.
- **D3/D8 readback, RMT init:** OK.

### Rework done on this board
1. Reflowed the U1 GND castellation (pin 13).
2. Removed a solder bridge across R4.

### Still to do
- Flash the main firmware (`env:xiao_esp32c6`, now with 10-bit PWM) and check that the power budget detects USB-C 3 A (2700 mA), the NTC temperature reads sensibly, and dimming works through the Tapo/knob path.
- At full white, check that both strings light (plan 4.2: OVP doesn't catch a single open string), and take a thermal reading after ~30 min at the intended brightness.
- Next PCB revision: add GND vias right at U1 pin 13 (it reaches GND only through the F.Cu pour) and consider a GND test pad.

## Session 3: 2026-12-01 (thermal test, no heatsink)

Question: will the lights overheat without a heatsink?

### Verdict (projected to a 35 °C day)
Steady-state rise ΔT∞ at the NTC, above room, and the projection to 35 °C ambient. Parts hotter than the NTC (pixels, white LEDs, U2/C2) get a +10 K allowance (see "Hottest parts" below).

| Load | ΔT∞ at NTC | NTC at 35 °C | Hottest part at 35 °C | White LED Ts / Tj at 35 °C | Safe at 35 °C, no heatsink? |
|---|---|---|---|---|---|
| (a) White 100 % + RGB full (worst case) | **63 K** | **98 °C** | ~108 °C | ~103–108 / ~111–116 °C | **No.** Over the 85 °C rating of the pixels, X5R caps and J1, and over the LED limits (Ts ≈ 93 °C at 65 mA, Tj 105 °C). The firmware would derate it |
| (b) White 100 %, RGB off | **50 K** | **85 °C** | ~95 °C | ~90–95 / ~98–103 °C | **No.** Parts at or over 85 °C; LEDs at their limit |
| (c) 60 % brightness (35.9 % duty), RGB off: default profile peak | **18 K** (scaled, not measured) | **53 °C** | ~63 °C | ~58–63 / ~61–66 °C | **Yes**, with ~20 K margin. Below the 60 °C derating start |

- Add ~3 K for the main firmware's Wi-Fi (the XIAO was on PC USB and idle here; its ~0.1 W is in the baseline).
- **Maximum brightness without a heatsink at 35 °C, RGB off:** ~65 % stays below the 60 °C derating start (NTC ≈ 59 °C). ~85 % keeps the hottest parts at 85 °C, with no margin. Full RGB adds ~13 K, which cuts these to about 40 % and 70 %.
- **Heatsink:**
  - Not needed for the intended 35–60 % use in free air.
  - Needed for 100 % white, or any RGB-at-full use, on a warm day: an aluminium plate of ~100 × 100 × 2 mm (≈5–6 K/W in still air), bolted through the M3 holes with a 0.5 mm, ≥3 W/m·K thermal pad on the flat back.
    - That brings the board-to-air resistance from ~20 K/W to ~6–7 K/W (heat basis). The worst case would then run at about 35 + 22 = 57 °C, without derating.
    - A metal terrarium lid in good contact does the same job.
- **Enclosure:** a closed plastic enclosure typically raises the resistance 1.3–2×. That puts (c) at ~59–71 °C at 35 °C ambient, so it would derate. Vent it, or give the back a metal plate or lid contact.
- **Recommended `config.h` thresholds** (applied, then superseded on 2026-12-02 by the user's choice: linear from full at 70 °C to off at 80 °C, off until 70 °C, ring uncapped. By the same model, without a heatsink, the worst case at 35 °C settles at NTC ≈ 74 °C, factor ≈ 0.62, parts ≈ 84 °C):
  - The current `SHUTDOWN_C` 90 °C is above the 85 °C rating of the pixels, X5R caps and J1.
  - Proposed: `DERATE_START_C 55`, `DERATE_END_C 70`, `DERATE_MIN_FACTOR 0.25` (unchanged), `SHUTDOWN_C 75`, `SHUTDOWN_RELEASE_C 60`.
  - With these, the worst case at 35 °C settles at NTC ≈ 66 °C (factor ≈ 0.45), so the parts stay at ≈ 76 °C.
  - With today's 60/80 °C, it would settle at ≈ 72 °C (parts ≈ 82 °C), too close to 85.

### Setup
- Board lying flat on the bench in free air: no heatsink, no enclosure, RGB off unless stated. Orientation and bench contact were not controlled.
- Power: J1 on the 5 V / 3 A PD charger (CC 1713 mV = 3 A). The XIAO was on PC USB (COM3).
- Firmware: the `bringup` image with a new `log` command, 5 s samples averaging 16 ADC reads. The NTC maths is the same as `power.cpp`.
- Cutoffs: a firmware over-temperature cutoff at 85 °C (EN low, pixels blanked, latched) and a host-side abort at 85 °C.
- Scripts and data: [docs/research/thermal/](research/thermal/) (`thermal_run.py` capture, `fit2.py` fits, `plot.py`, CSVs).
- **Ambient:** 24.0 °C at the NTC after 2 min off. This reading includes the XIAO's own ~0.1 W, and the board was still drifting down by 0.3 K/min. ΔT is referenced to 24.0 °C. The user's room is ~20 °C, and the projections use ΔT, so this only matters as a ~±1 K uncertainty.

![Thermal test](research/thermal/thermal_test.png)

### Runs
The heating runs were stopped before steady state:
- White-only was cut short at the user's request, to start the worst case.
- The worst case tripped the 85 °C cutoff.
- The intended-level run was skipped.

**Steady-state values are therefore extrapolated using the cool-down time constants.**

| Run | Duty | Est. electrical in / heat on board | Start → end (NTC) | Duration | ΔT∞ (fit) | K/W, heat basis | K/W, input basis |
|---|---|---|---|---|---|---|---|
| Baseline | off | XIAO only | 24.7 → 24.0 °C | 2 min | — | — | — |
| White 100 % | 100 % | 3.55 W / 2.2 W (1.9–2.6) | 24.4 → 62.6 °C | 8.1 min (still +3.4 K/min) | **50 K** (46–54), T∞ 74 °C | 23 (19–27) | 14.1 |
| White 100 % + RGB 255 | 100 % | 4.63 W / 3.1 W (2.7–3.6) | 62.7 → 85.1 °C, then cutoff | 12.2 min (still +0.4 K/min) | **63 K** (62–64), T∞ 87 °C | 20 (18–24) | 13.6 |
| Cool-down | off | — | 80.1 → 31.3 °C | 11.1 min | τ1 = 120 s (17 K), τ2 = 398 s (39 K) | — | — |

- **Cool-down fit** (Tamb fixed at 24.0 °C): a single exponential fits poorly (τ = 309 s, rms 0.94 K). Two terms fit to 0.13 K rms: a fast 120 s term (the LED ring and copper near the sources) and a slow 398 s term (the whole board). Letting Tamb float gave a non-physical 15.7 °C, so it was fixed.
  - **Time to steady state:** ~5 × 398 s ≈ 33 min.
- **Heating fits:** T(t) = T∞ + A1·e^(−t/120) + A2·e^(−t/398), with both amplitudes free. This copes with the worst case starting warm and still rising from the white-only run.
  - Worst case: rms 0.12 K.
  - White only: rms 0.46 K, and T∞ moves 70–78 °C as τ2 varies 300–500 s. The white-only figure is less certain.
- **Power estimates:**
  - White: 2 × 65 mA × 8 × 2.9 V = 3.02 W in the strings, at ~85 % driver efficiency. Heat = 45–52 % of the LED power plus 0.4–0.75 W of driver loss.
  - RGB: 6 × 3 × 12 mA × 5 V = 1.08 W, ~85 % of it heat.
  - The two runs agree within 4 % on the input basis (13.6 vs 14.1 K/W). Use **~14 K/W per watt drawn from J1** as the board's free-air figure at the NTC: ~20–23 K/W per watt of heat.
  - The RGB increment, 13 K for 1.08 W, agrees too.
- **(c) is scaled, not measured:** the firmware maps 60 % brightness to 0.05 + 0.95 · 0.6^2.2 = 35.9 % duty, so ΔT ≈ 0.359 × 50 K = 18 K. 35 % brightness (14.6 % duty) gives ~7 K.

### Hottest parts vs the NTC
- **RT1 sits in the left pocket** at (36.7, 48.5) mm, ~11 mm inside the ring. Distances to the nearest parts:
  - LED18/LED16 (whites) and LED17 (pixel): 11–13 mm.
  - U2: 18 mm.
  - C2, D2 and L1 are next to U2 in the right/bottom pocket.
- So it reads cooler than the LED solder points and the driver. The offset was not measured. +10 K is assumed: copper spreading from a ~0.1–0.2 W package on the 4-layer board gives a few K, plus the NTC's distance from the ring and from U2.
- **White LED junction:** Tj = Ts + RthJS(el) 42 K/W × 0.19 W.
  - At 100 % duty that is +8 K.
  - With PWM, the average power sets Tj: at 35.9 % duty, about +3 K.
  - **Today at 24 °C, worst case:** Ts ≈ 92–97 °C and Tj ≈ 100–105 °C, at the limit.
  - **At 60 % brightness:** Tj ≈ 50–55 °C, which is good for lumen maintenance.
- **Limits:**

| Part | Limit |
|---|---|
| XL-5050 pixels | Ta 85 °C |
| C1/C2/C3 (X5R) | 85 °C |
| J1 | 85 °C |
| ESP32-C6 | 85 °C |
| OSRAM white LEDs | Ts ≈ 93 °C at 65 mA (from the p14 derating curve), Tj 105 °C |
| U2 | Tj 125 °C (shutdown 150 °C) |

  The 85 °C parts set the limit.

### Still to do
- Measure the NTC-to-part offset once: thermocouple or IR on LED6/LED17 (pixels), a white LED, U2, C2 and J1 at white 100 %. Then refine the +10 K allowance.
- Run the intended level (60 % brightness) for 30 min with the main firmware and Wi-Fi on, to confirm (c).
- ~~Decide the `config.h` thresholds above.~~ Decided 2026-12-02.
- Decide whether plan section 6.2's "bolt to a plate above ~50 % white" should become "above ~65 %".
  - Plan 6.2's still-air estimate for full white (~60 °C) was ~14 K optimistic: this test extrapolates to 74 °C.

## Running the bring-up firmware
```
pio run -d firmware -e bringup -t upload
pio device monitor -d firmware
```
Serial commands (one per line):

| Command | Action |
|---|---|
| `diag` | Chip ID, CC and NTC voltages, RGB_DIN readback, RMT init (also runs at boot) |
| `entest` | Drive EN HIGH for ~2 ms and read it back. It shows as a brief white flash; it used to be part of `diag`, which made the board flash at boot |
| `seq` | Timed test sequence: white off, full, PWM 10/30/60/100 %, 1 kHz; then RGB red, green, blue, white, chase, hue sweep |
| `off` | White and RGB off |
| `en 0` / `en 1` | Drive EN as a plain GPIO |
| `w <pct>` | White PWM at 20 kHz |
| `wf <hz> <pct>` | White PWM at another frequency |
| `c <r> <g> <b>` | All pixels |
| `p <i> <r> <g> <b>` | One pixel (0 = LED20, first in the chain) |
| `t <t0h> <t0l> <t1h> <t1l>` | Pixel bit timing in 100 ns ticks |
| `sweep` | 10 s hue sweep |
| `mon <ms>` | Sample VBUS presence (D3 as an input through Q1/R9) and the CC range |
| `log <s> <dt>` | Thermal log: one `LOG,t_s,ntc_mv,ntc_c,duty_pct` line every `<dt>` s for `<s>` s (16 ADC reads averaged per sample); commands still work while it runs. `log 0 0` stops it |
| `tclr` | Clear an over-temperature trip (only below 60 °C) |

Over-temperature cutoff (always on in this image, which has no power-budget module): above 85 °C at the NTC it drives EN low, blanks the pixels and latches both off until `tclr` or a reboot.
