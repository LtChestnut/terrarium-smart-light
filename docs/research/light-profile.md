# Daily light profile: NZ native mosses and ferns

Research note for the schedule ([firmware/src/schedule.cpp](../../firmware/src/schedule.cpp), README "Schedule"). Written 2026-12-01. The target is a **closed ~15 cm terrarium with a mix of NZ native ferns and mosses**: shade-loving filmy ferns and forest-floor mosses alongside hungrier ferns such as *Blechnum*. The light is the 16 × OSRAM DURIS E 3000 K CRI 90 board (plan section 5).

## Summary: recommended default

**"Mixed terrarium": a fixed 12 h day, peak 60 % brightness, no tint during the day.**

| # | anchor | minutes | time | brightness | ct (K) |
|---|---|---|---|---|---|
| 1 | clock | 480 | 08:00 | 0 | 2700 |
| 2 | clock | 540 | 09:00 | 60 | 3000 |
| 3 | clock | 1140 | 19:00 | 60 | 3000 |
| 4 | clock | 1200 | 20:00 | 0 | 2700 |

```json
{"points":[
  {"anchor":"clock","minutes":480,"brightness":0,"ct":2700},
  {"anchor":"clock","minutes":540,"brightness":60,"ct":3000},
  {"anchor":"clock","minutes":1140,"brightness":60,"ct":3000},
  {"anchor":"clock","minutes":1200,"brightness":0,"ct":2700}
]}
```

- **Peak:** 60 % brightness = 35.9 % duty, which gives **~65–97 µmol/m²/s averaged over the floor**. That is roughly 80–145 under the LED centre and 45–80 at the glass edge, depending on LED height (see [Placement](#placement-and-fall-off)).
- **Photoperiod:** 12.0 h (lights on 08:00–20:00, 1 h ramps).
- **DLI:** **2.5–3.8 mol/m²/day** floor average. The centre gets ~3.0–5.7 and the edge ~1.8–3.0.
- **Why this point:** it sits inside the overlap window below. The centre clears the low-light fern minimum (~3 mol/m²/day), and the edges stay within ~2–4× the PPFD filmy ferns get in the wild. 60 % is also the working thermal ceiling for the bare board.
- **Heat:** about 0.36 of full white power. The power-budget module won't limit it: 0.359 × 760 mA ≈ 270 mA, under even the 400 mA Default-USB budget.

Upload it with `curl -X PUT http://<light-ip>/api/schedule -H 'Content-Type: application/json' -d @mixed.json`, or enter the points in the portal's editor. The body shape is `{"points":[{anchor, minutes, brightness, ct}]}` (`fromJson` in schedule.cpp, `putSchedule` in web.cpp).

Alternatives (full JSON [below](#alternative-profiles)):
- **B "Shade"** (if filmy ferns or mosses bleach or brown): peak 45 %, 11.5 h. DLI 1.5–2.2.
- **C "Long day"** (if the *Blechnum* stretch or pale): same 60 % peak, 14 h. DLI 3.0–4.5. It adds light without adding heat.
- **D "Seasonal"** (optional, follows the NZ sun): the default shape anchored to sunrise and sunset. DLI ~1.7–2.6 in winter and ~3.0–4.5 in summer.

The firmware's original first-boot preset, `sun` (70 % peak, sunrise−30 to sunset+30), gave a **15.6 h day and 4.3–6.4 mol/m²/day** in an Auckland summer. That is above the thermal ceiling and brighter than the filmy ferns want, so the firmware presets were replaced (2026-12-01) with the four profiles in this document: `mixed` (the default above), `shade`, `longday` and `seasonal`.

## 1. The light, quantified

### How plan.md gets "180–270 PPFD at 100 %"
Plan section 5:
1. 16 LEDs × 23.5 lm × ~1.07 (at ~65 mA) ≈ 400 lm.
2. × 0.016 µmol/s per lm ≈ 6.4 µmol/s PPF.
3. Spread over the 15 cm floor (π × 0.075² ≈ 0.0177 m²), with **50–75 % of the light landing on the floor**.

The lm→µmol factor checks out. AGi32's spectral table gives **17.1 µmol/m²/s per klx for a 3000 K LED** ([AGi32 PPFD concepts](https://docs.agi32.com/AGi32/Content/adding_calculation_points/PPFD_Concepts.htm)), which is ~6.8 µmol/s for 400 lm.

The biggest unknowns are the landing fraction and the losses:
- glass lid (~8–10 %);
- LED droop when hot (~5–10 %);
- light escaping through the side walls.

**Treat 180 as the realistic figure and 270 as optimistic.** The number is a floor average and doesn't depend explicitly on LED height. It implies the board sits on or just above the lid. A cheap PAR meter, or a phone lux app × ~0.017, would pin it down.

### Brightness → duty → PPFD (as the firmware actually does it)
`white::write()` maps the gamma-corrected level onto the 5 % floor: **duty = 0.05 + 0.95 × (pct/100)^2.2** for any level above 0.5 %, and 0 below that (`white.cpp`, `light.cpp` `kSchedOnPct`). The floor is an offset, not a clamp, so every level sits a little above the plain gamma value. 50 % gives 25.7 % duty, not 22 %, and 60 % gives 35.9 %, not 32 %.

| Brightness % | 1 | 20 | 30 | 40 | 45 | 50 | 55 | **60** | 65 | 70 | 80 | 100 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Duty % | 5.0 | 7.8 | 11.7 | 17.7 | 21.4 | 25.7 | 30.5 | **35.9** | 41.8 | 48.3 | 63.1 | 100 |
| Floor-average PPFD | 9–14 | 14–21 | 21–32 | 32–48 | 39–58 | 46–69 | 55–82 | **65–97** | 75–113 | 87–131 | 114–170 | 180–270 |

PPFD is taken as proportional to duty. The LGS63032 turns EN-pin PWM into a proportional constant current, and LEDs are slightly more efficient at low current, so low levels may read a few percent high.

### The 5 % floor and how ramps step
- In a 0 → 60 % ramp, the light **switches on at 5 % duty (~9–14 PPFD)** as soon as the interpolated level passes 0.5 %, about 30 s into the ramp. It then rises along the gamma curve.
- Interpolation is linear in perceptual brightness, so PPFD rises slowly at first. Over a 1 h ramp to 60 %, the light reaches only ~10 % duty at the 26-minute mark.
- A 1 h ramp delivers about a third as much light as the same hour at the plateau. Ramps barely move the DLI.
- The step from dark to 9–14 PPFD is visible but harmless to plants. Forest-floor light changes faster than that when cloud passes.

### What the RGB tint adds
- At the ends of the range, the tint drives the six pixels at up to 12 mA per channel, scaled by the white level.
  - Full blue tint (6500 K) adds about 0.28 µmol/s, or **≈ 4 % of the white's PPF**.
  - Full amber (2500 K) adds about 2 %.
- Warm 3000 K white already contains a real blue peak, so the tint barely changes the spectrum. **Treat it as aesthetic.** Plants won't notice a midday blue bump or an amber dusk at this level.
- **Don't run tints during the plateau.** They add up to 1.1 W (all pixels at full) for no horticultural gain. The proposals here tint only on the ramps (2700 K at the 0 % ends). There the tint is scaled by a low level, so it adds almost no heat.

## 2. Species and their light groups

Commonly kept NZ natives (check that plants are nursery-propagated: several, including kidney fern, [should not be taken from the wild and aren't sold](https://nzpcn.org.nz/flora/species/hymenophyllum-nephrophyllum)).

| Group | Species | Wild habitat | Target PPFD at the plant | Notes |
|---|---|---|---|---|
| **Deep shade** | Filmy ferns: *Hymenophyllum* spp., kidney fern *H. nephrophyllum* (*Cardiomanes reniforme*), *Trichomanes*/*Crepidomanes* | Forest floor, banks, low trunks in [kauri, podocarp, broadleaf and beech forest](https://nzpcn.org.nz/flora/species/hymenophyllum-nephrophyllum). Ambient ~25 µmol/m²/s, 1–2 % of full sun ([Proctor 2012](https://pmc.ncbi.nlm.nih.gov/articles/PMC3310494)) | **20–60** (≤ ~80) | Leaves one cell thick, with almost no cuticle. The four most shade-adapted species saturate (PPFD95) at ≤ 51 µmol/m²/s and are sensitive to even brief drying. NZ *H. sanguinolentum* tolerates much more (567) and *H. fucoides* 212 ([Proctor 2012](https://pmc.ncbi.nlm.nih.gov/articles/PMC3310494)). Light damage comes mainly through drying, so humidity matters more than the exact PPFD. |
| **Shade mosses** | *Hypnum*, *Thuidium*, *Dicranoloma*, *Leucobryum*-type cushions, *Ptychomnion*, *Sphagnum* (also often grown) | Damp, shady forest floor and logs ([Te Ara: mosses](https://teara.govt.nz/en/mosses/page-1)) | **40–100** | Shade-woodland mosses have PPFD95 ≈ 110–300 (*Thuidium tamariscinum* 197, *Dicranum* 255–295, *Leucobryum glaucum* 298) ([Marschall & Proctor 2004](https://pmc.ncbi.nlm.nih.gov/articles/PMC4242232); European congeners, the closest data available). They photosynthesise well below saturation, and the risk at higher light is drying and bleaching. |
| **Intermediate ferns** | *Asplenium flaccidum* (hanging spleenwort, usually epiphytic), small *Asplenium*, *Lindsaea*, small *Microsorum*/*Lecanopteris*, *Adiantum* | Forest interior to margins | **50–120** | No measured data found. Horticultural sources put them in shade to part-shade. |
| **Brighter** | Kiokio *Blechnum (Parablechnum) novae-zelandiae*, *Blechnum* spp., *Austroblechnum penna-marina*; mosses *Polytrichum*/*Polytrichadelphus*, *Dawsonia superba* | Kiokio: roadsides, cliffs, stream banks, forest margins and clearings. It grows [thickest in open conditions and is least suited to heavy shade](https://nzflora.info/factsheet/Taxon/Blechnum-novae-zelandiae.html). *Dawsonia* grows in [moist, open or well-lit forest](https://hiddenforest.co.nz/bryophytes/mosses/familys/polytrichaceae/polyt04.htm) | **80–150+** | Polytrichaceae are the most sun-like mosses, PPFD95 518–2549 ([Marschall & Proctor 2004](https://pmc.ncbi.nlm.nih.gov/articles/PMC4242232)). *Penna-marina* [thrives in sun or shade](https://www.dunedin.govt.nz/bg/collections/garden-life-article/fern-holds-own,-from-the-wild-to-the-garden). Expect these to grow slower and looser under any terrarium light; they set the lower bound. |

- PPFD95 values come from chlorophyll fluorescence (electron transport). These read higher than gas-exchange saturation: two Chilean filmy ferns saturate CO₂ uptake at only [~25 and ~41 µmol/m²/s](https://pmc.ncbi.nlm.nih.gov/articles/PMC4699196).
- Treat PPFD95 as "more light stops helping above here", not as a damage threshold. No source gives a measured bleaching threshold for these species.
- **Weak sources:** the moss-group habitat notes (Te Ara, hiddenforest.co.nz) and retailer and nursery pages are general guidance.

## 3. Targets and the overlap window

### What nature provides (NZ forest)
- **Podocarp rainforest understorey, Canterbury:** 2.6–5.2 % of incident PPFD in summer and 1.0–2.5 % in autumn. Gaps get 5–17 %. Most of the light arrives as brief sunflecks ([McDonald & Norton 1992, NZ J Ecol](https://newzealandecology.org/nzje/1912)).
- **Canopy-analyser estimates:** 1.6–2.1 % under podocarp-broadleaf and 3.6–4.9 % under beech ([Lusk & Carr 2024](https://katalog.lib.cas.cz/KNAV/EdsRecord/edo,ejs67821424)).
- **In PPFD:** with ~1800–2000 µmol/m²/s in full summer sun, the forest floor gets **~20–100 µmol/m²/s** at midday and gaps or margins ~100–300. Daily, that is roughly 0.5–2 mol/m²/day under closed canopy, most of it from sunflecks.

### What horticulture recommends
- **Purdue:** 3–6 mol/m²/day for low-light crops and 6–12 for medium ([Purdue HO-238](https://www.extension.purdue.edu/extmedia/HO/HO-238-B-W.pdf)).
- **MSU:** 6–10 for foliage plants generally, adjusted down for shade-tolerant species ([MSU DLI requirements](https://www.canr.msu.edu/floriculture/uploads/files/dli%20requirements.pdf)).
- **Boston fern in commercial production:** 10–12 ([HortScience 2022](https://journals.ashs.org/view/journals/hortsci/57/12/article-p1564.xml)). That is a greenhouse growth-rate target, far above what a closed terrarium needs or tolerates.
- **Terrarium practice** is qualitative: "bright but not direct sun" ([NYBG](https://libanswers.nybg.org/faq/223199)). Strong light makes moss pale or crispy, and closed jars overheat ([GC Shop guide](https://www.gcshop-sg.com/blogs/terrarium-plants/why-is-my-moss-turning-brown-understanding-what-your-closed-terrarium-is-trying-to-tell-you), retailer, weak).

### The overlap window for a mixed planting

| Bound | Set by | PPFD | DLI (mol/m²/day) |
|---|---|---|---|
| **Upper, at the shade plants** | Filmy ferns: habitat ~25 µmol and PPFD95 37–112 for most species; shade mosses PPFD95 ~110–300 | ≲ 80 at the filmy ferns, ≲ 120 at the mosses | ≲ 3 at the filmy ferns |
| **Lower, at the hungry ferns** | Purdue's low-light floor; kiokio "least suited to heavy shade" | ≳ 70–80 at the *Blechnum* | ≳ 3 |
| **Window** | Hungry ferns at the centre, shade plants at the edge | **centre ~80–130, edge ~40–80** | **centre 3–5, edge 1.5–3** |

The default delivers about 3.0–5.7 mol/m²/day at the centre and 1.8–3.0 at the edge, which lands inside the window. It works because of the placement trick below. With a uniform floor, a single PPFD can't satisfy both groups well.

**Honest flag:** if you grow *Polytrichum* or *Dawsonia*, they want far more light than this window or the thermal ceiling allows, and they will be light-limited. Kiokio should hold its form at ~3–4.5 mol/m²/day (profile C). If it still stretches, the next steps are a heatsink plus a higher peak (section 6), or moving it to a brighter terrarium.

### Placement and fall-off
- **Hungrier ferns** (*Blechnum*, *Asplenium*) go directly under the LED rings, in the centre.
- **Filmy ferns and shade mosses** go towards the glass, on the north-facing side of rocks, or under wood or overhangs.

Model: the LED rings from plan.md (8 LEDs at r = 18 mm, 8 at r = 26 mm), each LED as a Lambertian emitter (120°), with no wall reflections. Values are relative to the floor average that the 180–270 figure describes.

| LED-to-plant height | Centre | r = 40 mm | r = 55 mm | r = 65 mm | Edge (r = 75 mm) | Centre : edge |
|---|---|---|---|---|---|---|
| 8 cm | 1.69 | 1.19 | 0.90 | 0.72 | 0.57 | 3.0 : 1 |
| 10 cm | 1.48 | 1.15 | 0.94 | 0.80 | 0.67 | 2.2 : 1 |
| 15 cm | 1.23 | 1.08 | 0.97 | 0.89 | 0.81 | 1.5 : 1 |
| 20 cm | 1.13 | 1.05 | 0.99 | 0.94 | 0.88 | 1.3 : 1 |

- In a ~15 cm jar with plants 8–15 cm below the LEDs, the geometry alone gives **~1.5–3× between centre and edge**.
- Shading under hardscape is far stronger, typically 3–10×. Use it to tune the filmy ferns' corner.
- Glass walls reflect a little at grazing angles, so real edges read slightly higher than the model. Tall plants near the light get much more than the floor figure.

## 4. Photoperiod, ramps and tint: do they matter?

- **Fixed vs. seasonal day length.**
  - NZ day length runs from ~9.6 h to 14.7 h in Auckland, and from 8.7 h to 15.7 h in Dunedin.
  - Indoors the temperature hardly drops in winter, so plants keep respiring at room temperature. A short winter day would cut their light by ~35 % when they have no reason to slow down.
  - A **fixed 12 h day keeps the DLI constant** and is the safer default.
  - Photoperiod does control reproduction in some mosses. *Physcomitrella* forms sporophytes under short days and cool temperatures (8 h, 15 °C, 20 µmol) and is suppressed at 16 h or 25 °C ([Hohe et al. 2002](https://www.thieme-connect.de/products/ejournals/pdf/10.1055/s-2002-35440.pdf)). If you want capsules on your mosses, a seasonal day plus a cool winter room might help. That is speculative for NZ species. It doesn't matter for growth.
- **Dawn and dusk ramps:** no horticultural benefit is documented for these plants. Photosynthesis follows light within minutes either way. The ramps are for people. They also soften the step in heat load and condensation on the glass. Keep them short (~1 h), since ramp time adds little DLI.
- **Amber dusk and midday blue:** these change PPF by ≤ 2–4 % and the spectrum barely at all (section 1). They are aesthetic only. Keep tints on the shoulders to avoid adding heat.

## 5. Window light (assumption to confirm)

These profiles assume the terrarium **gets little window light** (more than ~1.5 m from a window, or a south-facing one).
- **No direct sun on a closed jar, ever.** It traps heat fast ([Missouri Extension](https://extension.missouri.edu/p/G6520)). In NZ, north- and west-facing sills get strong sun, and a closed jar there can cook in under an hour.
- **Bright indirect window light** (a few metres from a north window) can add 1–3 mol/m²/day in summer. In that case use **B "Shade"**, or shorten the day.

## 6. Heat: board and terrarium

### Board (preliminary data, 2026-12-01; final K/W figure to come in [bringup.md](../bringup.md))
- **Measured, free air, 24 °C room, no heatsink:**
  - White at 100 %: 24 → 62.6 °C at the NTC after 8 min, still rising.
  - White plus all RGB at full: 84.8 °C at ~12 min (stopped at the 85 °C cutoff).
- **Limits:** 85 °C is the binding part limit (RGB pixels, X5R caps, USB-C). The design ambient is 35 °C, so the NTC rise must stay ≲ 40–45 K.
- **The plateau sets the temperature.** The board's thermal time constant is a few minutes, so it reaches steady state during a multi-hour plateau. The long midday hold sets the temperature, not the brief peak.
- **Rough scaling:** assume the 100 % white steady state is ~50 K rise for ~4 W total (≈ 12 K/W, provisional). At 60 % (35.9 % duty) the board dissipates about 0.36 × 3.6 W + ~0.5 W for the XIAO ≈ 1.8 W, so expect **~20–25 K rise in free air**. On a lid or in an enclosure, maybe ~25–30 K.
- **That leaves ≈ 15–20 K of margin** on the 40–45 K allowance at 35 °C ambient. Confirm it against the final K/W figure. The NTC derating (from 60 °C) remains the backstop.
- **Peaks above 60 %** (e.g. 70 % = 48 % duty, 80 % = 63 %): fit an aluminium plate to the flat back with a thermal pad (plan 6.2) first.
- **Prefer the photoperiod lever.** Profile C reaches +19 % DLI with no extra heat. Light is only ~0.36 × the full-power heat at 60 %, so stretching the day costs nothing thermally.

### Terrarium air and leaves
- **Target:** cool, humid conditions, ~15–24 °C. The [Missouri Extension](https://extension.missouri.edu/p/G6520) suggests ~18 °C at night and ~5–6 °C warmer by day. NZ filmy fern growers advise [cool, shaded, humid conditions and no hot sun](https://www.nelsonnatives.co.nz/hymenophyllum-rarum-filmy-fern) (nursery, weak).
- **Where the heat goes:** at 60 %, roughly 0.6 W of light is absorbed inside the jar, plus whatever the board conducts through the lid (up to ~1.8 W if it sits flat on glass). A 15 cm jar sheds ~0.3–0.5 W/K, so expect **+2–5 °C inside over room temperature** during the plateau.
- **Mitigations:**
  - Mount the board on standoffs 10–20 mm above the lid, or on a separate plate, so the board heat goes to room air rather than into the jar.
  - Keep the room ≲ 20–22 °C. In a hot NZ summer (room 26 °C+), use B, or a shorter day.
  - Check a thermometer inside the jar in the late afternoon: it should read ≤ ~24 °C.
- **Condensation:** heavy fogging after a few hours of light means the top is warm and the base cool. Some fog is normal. Fully streaming walls every day mean too much heat or water. Vent for an hour or so weekly ([Missouri Extension](https://extension.missouri.edu/p/G6520)).

## 7. Alternative profiles

**B. Shade** (filmy ferns and moss heavy, or if they bleach or brown). Peak 45 % = 21 % duty, 39–58 floor PPFD. Photoperiod 11.5 h. DLI 1.5–2.2 (centre 1.7–3.3, edge 1.0–1.7).
```json
{"points":[
  {"anchor":"clock","minutes":480,"brightness":0,"ct":2700},
  {"anchor":"clock","minutes":540,"brightness":45,"ct":3000},
  {"anchor":"clock","minutes":1110,"brightness":45,"ct":3000},
  {"anchor":"clock","minutes":1170,"brightness":0,"ct":2700}
]}
```

**C. Long day** (if the *Blechnum* stretch, or a *Blechnum*-heavy planting). Same 60 % peak, so no extra heat. Photoperiod 14 h (07:00–21:00). DLI 3.0–4.5 (centre 3.6–6.7, edge 2.1–3.6).
```json
{"points":[
  {"anchor":"clock","minutes":420,"brightness":0,"ct":2700},
  {"anchor":"clock","minutes":480,"brightness":60,"ct":3000},
  {"anchor":"clock","minutes":1200,"brightness":60,"ct":3000},
  {"anchor":"clock","minutes":1260,"brightness":0,"ct":2700}
]}
```
With a heatsink fitted, a 65–70 % peak on top of this would give DLI 3.5–5.2 at 65 % (more at 70 %). Do it only if the ferns still stretch and the filmy ferns are well shaded.

**D. Seasonal** (the default's shape, anchored to the sun: on 30 min after sunrise, off 30 min before sunset). Photoperiod is day length − 1 h. In Auckland: 13.7 h and DLI 2.9–4.4 in summer; 8.6 h and DLI 1.7–2.6 in winter.
```json
{"points":[
  {"anchor":"sunrise","minutes":30,"brightness":0,"ct":2700},
  {"anchor":"sunrise","minutes":90,"brightness":60,"ct":3000},
  {"anchor":"sunset","minutes":-90,"brightness":60,"ct":3000},
  {"anchor":"sunset","minutes":-30,"brightness":0,"ct":2700}
]}
```

| Profile | Peak % / duty | Floor PPFD at peak | Photoperiod | DLI floor avg | Centre | Edge |
|---|---|---|---|---|---|---|
| **A Mixed (default)** | 60 / 35.9 % | 65–97 | 12.0 h | **2.5–3.8** | 3.0–5.7 | 1.8–3.0 |
| B Shade | 45 / 21.4 % | 39–58 | 11.5 h | 1.5–2.2 | 1.7–3.3 | 1.0–1.7 |
| C Long day | 60 / 35.9 % | 65–97 | 14.0 h | 3.0–4.5 | 3.6–6.7 | 2.1–3.6 |
| D Seasonal (Auckland) | 60 / 35.9 % | 65–97 | 8.6–13.7 h | 1.7–4.4 | 2.1–6.5 | 1.2–3.5 |
| `sun` preset (old default, removed) | 70 / 48.3 % | 87–131 | 15.6 h (Akl summer) | 4.3–6.4 | 5.1–9.6 | 3.0–5.1 |
| `fixed12` preset | 70 / 48.3 % | 87–131 | 12.0 h | 3.4–5.1 | 4.0–7.6 | 2.4–4.0 |

Method:
- DLIs integrate the firmware's curve every 10 s: linear perceptual interpolation, then duty = 0.05 + 0.95·b^2.2, times 180–270 µmol/m²/s at full duty.
- Centre and edge DLIs apply 1.2–1.5× and 0.7–0.8× to the floor-average figures (LED height 10–15 cm, from the fall-off table).
- Day lengths come from the NOAA approximation (−0.833°).

## 8. What to watch, and how to adjust

Give any change 3–4 weeks before judging it. Mosses respond slowly, and new fern fronds show the effect best.

| Symptom | Likely cause | Adjust |
|---|---|---|
| Filmy fern fronds translucent-brown, curled or crisp; moss pale, yellow or bleached at the tips | Too much light combined with drying, or heat | Move them further out or under cover. Check the jar temperature and humidity. Then use B, or −5 % peak |
| *Blechnum* fronds long, thin and floppy, pale, leaning towards the centre | Too little light | Move them to the centre. Then use C (longer day). Then fit a heatsink and raise the peak |
| Moss gets loose and leggy, stems lengthening | Too little light (or too warm) | +1–2 h of photoperiod |
| Green film on the glass or soil (algae) | Too much light on wet surfaces, too little air exchange | Shorter day or lower peak, weekly venting, less water |
| Heavy condensation every afternoon, jar > 24 °C | Heat from the light or the room | Board on standoffs, lower the peak, avoid sun, cooler room |
| New kiokio fronds red-tinged | Normal: young kiokio fronds are often red in brighter light (widely reported in NZ fern sources; not verified against a primary source) | None, unless they then scorch |

## Assumptions to confirm
1. **Species mix:** which filmy ferns (*H. sanguinolentum* and *H. fucoides* tolerate far more than kidney fern or the *Trichomanes* types), and whether any *Polytrichum* or *Dawsonia* are included.
2. **Window light:** none or very little. No direct sun.
3. **Container and LED height:** ~15 cm floor diameter, plants ~8–15 cm below the board, board on or just above a glass lid. A PAR or lux reading at the centre and edge at 60 % would replace the 180–270 estimate.
4. **Room temperature:** ≲ 22 °C typical.
5. **Thermal:** the 60 % ceiling and its ~15–20 K margin are provisional until the final K/W figure is in [bringup.md](../bringup.md).
