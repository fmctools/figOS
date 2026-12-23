# CMF Watch Pro 2: how the stock firmware gets heart rate, stress, SpO2, sleep and activity

What stands behind the numbers figOS reads on this watch (`fig_health.h`, `boards/wp2/board.c`). The same notes are in
the cmf-watch-sdk repository, `docs/recon-health.md`; change both.

Firmware JX402 `1.0.0.73`, `app.bin` (base `0x10000000`), read with capstone on 2026-12-22.
Confidence: **high** = code plus a second source, **medium** = code only, **low** = inferred from strings.
Nothing here was checked on a watch. Health values are personal data: never log, commit or report a real one.

"User block" is the struct at `0x380077F8`. The live heart-rate path (property 2, callback, owner) is in
cmf-watch-sdk's `docs/recon.md`, "Heart rate".

## Background measurements

| Metric | Period | Enable | Task | Setting |
|---|---|---|---|---|
| Heart rate | 5 min (300,000 ms) | `0x100E6078` `heart_period_enable` | tick `0x100E61BC` | user block `+0x38` |
| SpO2 | 30 min (`0x1B7740` ms) | `0x100E6E48` `spo2_period_enable` | `0x100E71DC` | user block `+0x39` |
| Stress | 30 min (`0x1B7740` ms) | string `stress_health_flag` | `0x100E834C` `_stressTask_proess`, test through property `0x82` | not located |

All medium. The heart-rate task takes a wake lock and ticks once a second. Off the wrist for about 10 ticks: it gives up.
It waits up to 60 ticks for a reading, up to 120 when another algorithm holds the sensor, and every tenth measurement
runs longer (about a minute).

## Day records

| Record | ux2sys | Contents |
|---|---|---|
| Heart rate `0x3800BA30` | `0x0D` | 288 five-minute cells; `+0x120` per hour, 4 B (two max/min pairs); `+0x180` day max, `+0x181` day min, **`+0x183` last bpm** |
| Stress `0x3800BC14` | `0x80` | `+0x31 + 2h` hour max, `+0x32 + 2h` hour min; **`+0x68` last value** (u32, read by the stock view at `0x101B30EA`), `+0x6C`/`+0x6D` day max/min; half-hour averages from `+1`; sum, count, readings per level |
| SpO2 `0x3800B9C0` | `0x17` | 48 half-hour cells from `+0`; `+0x30 + 2h` hour max, `+0x31 + 2h` hour min; `+0x60`/`+0x61` day max/min, `+0x64` time, `+0x68` last value, `+0x6C` u16 half-hour cells so far |
| Sleep | `0x16` | `+0x5E` valid, `+0x64` start, `+0x68` end, stages of 8 B from `+0x6C`, count u16 `+0x1FC` |
| Activity | `0x15` | steps `+0`, exercise minutes `+0x198`, kcal `+0x1A4`, metres `+0x1A8`, u8 stand hours `+0x1B0`; 16 B an hour from `+0x18`: steps, kcal, metres (u32 each), u8 exercise minutes, u8 stand |
| Goals | `0x33` | steps `+0` (0 reads as 10,000), metres `+4`, kcal `+8`, exercise minutes `+0xC` (0 reads as 30), u8 stand hours `+0x18` |

The stock's activity screen (`0x79`, paint `0x10081AA4`) draws three rings from these two records, from the outside in:
calories, exercise, stand, each today over its goal and full at 100 %. The stand screen (`0x100827E4`) writes
`+0x1B0` over the goal and charts each hour's u8. All medium. How the motion library decides that an hour counts as
stood was not traced.

SpO2: the background callback `0x100E70F8` writes only the half-hour cell and the count; the hours, the day and
`+0x68` come from the on-demand one (`0x100E35BA`). So the newest value is the newest cell, not `+0x68`.

`+0x183` is written by both the live callback (`0x100E2EE8`) and the background one (`0x100E62F4`). The live reading
`0x3804B310` is not known to be written by a background measurement, so "last heart rate" must come from `+0x183`.
Medium; `board_health` in `boards/wp2/board.c` reads the records this way.

## Stress

**The score is not a pure heart-rate-variability measure.** It starts at 45 and adds six terms; three to five of them
describe yesterday's habits, not the body now. The formula is **high**: cmf-watch-sdk's
`scripts/recon/stress_check.py` runs the stock routine `0x100ECE54` in Unicorn against a model of the table below (2,000 synthetic cases, 0 differ).

### Path

1. The VC9202 optical driver (near `0x101048C0`, algorithm `0x101A759C`) gives intervals between beats (RRI). It also
   computes an SDNN and a stress value of its own, but those only go to the log (`[HRV_RRI RRI-SDNN-STRESS=…]`).
2. `hr_hrv_handler` `0x101973B0` passes each RRI on while a test runs (`0x100ED61C`), into a ring of the last **16** at
   `0x3801D2F8` (`+0x20` write index, `+0x21` count).
3. The step `0x100ECE54` runs at most once a second. It takes the deviation of the acceleration's magnitude over the
   last 32 samples (at least 25); under 0.08 g the wrist is still. After 3 still steps each step gives one sample;
   movement multiplies that counter by 0.6.
4. **12 samples**: the lowest and highest are dropped, the other 10 averaged and kept within **20…85**. So a test takes
   about 14 s of a still wrist once beats arrive; 60 steps without a result end it.
5. Callback `0x100EDC8C`: type 1 = a value (stored by `0x100ED970`), 2 = timed out, 3 = not on the wrist.

### Formula

`45 + HRV + sleep + steps + pulse + sport + strength`, each term truncated to a whole number:

| Term | Input | Value |
|---|---|---|
| HRV | SDNN (ms) of the ring's RRI within 240…1500 ms | ≤ 60: `10 − SDNN/6`; ≤ 120: `6 − SDNN/10`; above: `2 − SDNN/15`; kept within −15…15; 0 with 3 beats or fewer |
| Sleep | whole hours | `(norm − h) × 4` within −6…10, by age below; under the least hours +10, more than 3 h over them −6 |
| Steps | day's steps | `8 − steps / (cap / 16)`, over the cap −8; cap 8000 to age 55, 6000 to 65, 4000 to 75, 2000 to 85 |
| Pulse | bpm, **source not found** (below) | ≤ 60: −10; 61…100: `bpm / 10 − 6`; above 100: +10; 0 when the wrist isn't still |
| Sport | minutes of sport time | `−(min / 20)`, over 120 min −6 |
| Strength | `strength_time` (unit not checked) | ≤ 30: +2, ≤ 45: +1, ≤ 60: 0, ≤ 75: −1, above: −2 |

| Age | 11–15 | 16–25 | 26–45 | 46–55 | 56–65 | 66–75 | 76–85 | 86+ |
|---|---|---|---|---|---|---|---|---|
| Sleep norm (h) | 8.5 | 8 | 7.5 | 8 | 8.5 | 9.5 | 10.5 | 11.5 |
| Least hours | 7 | 6 | 6 | 6 | 7 | 8 | 9 | 10 |

Age 10 or less: only `45 + HRV`. Age 86 or more: no sport or strength term.

Example, age 30, the same heart (SDNN 50 ms, pulse 65), no sport: 7 h of sleep and 8,000 steps give **42**; 5 h and
2,000 steps give **62**.

Levels (`0x100EDB1C`, medium): up to 29, 30–59, 60–79, 80 and more.

### Where the inputs come from

`0x100ED768` hands them over when the algorithm starts and at every test. The midnight rollover `0x100C84A0`
(`sensor_data_overday_deal`) fills them from the day that just ended, before clearing it. Medium.

| Input | Field in the user block | Filled from |
|---|---|---|
| Sleep | u8 `+0x47AC`, and `+0x47AD` (the day before) when it is 0 | `+0x36F8` / 3600 |
| Steps | u16 `+0x47AE` | `+0x34E4` |
| Pulse | u8 `+0x47B0` | **no writer found** |
| Sport | u8 `+0x47B1` | `+0x3684` (`motion_data.sport_time`) / 60 |
| Strength | u8 `+0x47B2` | `+0x367C` (`algo_set_activity_strengthtime`) |
| Age | u8 `+0x104` | the user's profile |

If the pulse field really is never written it stays 0 and the term is a constant −10 on a still wrist: the example
above becomes 32 and 52. A copy of the whole struct could still fill it; to settle it, read `+0x47B0` on a watch.

### Stock bugs

- A raw score of 0 counts as "no result"; a negative one wraps (u16, then u8) and comes out as a high score. It needs
  every term near its minimum, so it is rare.
- Age 86 and over: 1 to 1,000 steps always give +8 (a negative number divided as unsigned).

## SpO2

The value comes ready from the VC9202 driver (`VC9202-spo2_val`) through `spo2_callback`; the watch only keeps each
hour's max and min. Medium. The calculation in the driver was not traced.

## Measuring on demand

What the stock's own Stress and SpO2 screens do. Medium: read in the code, not tried on a watch yet.

| | Start | Stop | Answer |
|---|---|---|---|
| SpO2 | ux2sys `0x04` ("set bo measure", setter `0x100E2558`) = 1: clears the record's `+0x64` and `+0x68`, starts algorithm 100 | `0x04` = 0 | `+0x68` becomes non-zero |
| Stress | ux2sys `0x81` = 1 (one-time state, `0x3804C07C`), then `0x7F` = 1 ("change_press_mode", `algo_stress_enable` `0x100ED84C`) | `0x7F` = 0 (`0x100ED628`), `0x81` = 0 | result flag u32 `0x3801D32C`, running u8 `0x2FFB481C`, value at the record's `+0x68` |

Every outcome of a stress test (a value, timed out, not on the wrist) turns the test off by itself. `0x82` is the
periodic test's state (`0x3804C07D`). The stock's one-time stress view: `0x100ADBE4`.

## Steps, distance, calories, sleep

A CyweeMotion library (`CONFIG_SENSOR_ALGO_MOTION_CYWEE`, v1.1.9.14, 2024-11-04) does these. Its maths was **not
traced**; everything here is low, from its strings and configuration calls.

- **Steps**: a pedometer on the accelerometer (`AR_PEDO…`).
- **Distance**: from steps and cadence, with a correction (`algo_sport_distance_revise step:… step_fre:… dist:…
  r_dist:…`, `0x100C7868`).
- **Calories**: METs and/or heart rate (`LowActCalMets`, `hrCalMethod`, `HRpri`) with a profile that looks like age,
  gender, height and weight (`[Meta] set a:%d, g:%d, h':%d, w':%d`). Setup: `algo_activity_config_init` `0x100C78F0`,
  `algo_activity_config_kcalsport` `0x100C7940`.
- **Sleep**: movement plus heart rate (`HR STD`, `hr_invalid`, `reset hr feature`), with REM, deep and awake stages.
  Setup `0x100C7CC4`, enable `0x100CA858`.
- The same library has PAI, VO2max, resting heart rate, training load and recovery.

## How others score stress

Public information as of 2026-12-22. No vendor publishes its formula.

| Product | What is public |
|---|---|
| WHOOP Stress Monitor | 0–3 from heart rate and HRV against a personal baseline (HRV of the last 14 days, usual resting heart rate); motion is used to leave exercise out. Weights not published ([support page](https://support.whoop.com/APP_FEATURES__COACHING/Understanding_Your_WHOOP_Features/Get_to_Know_the_Stress_Monitor)) |
| Google / Fitbit, daily | Once a day after waking, from the last night, day and week: [responsiveness, exertion balance, sleep patterns](https://support.google.com/fitbit/answer/14237928), more than 10 factors. Now called Resilience (Optimal, Balanced, Low) in Google Health; Fitbit Air is on its device list |
| Google / Fitbit, Body Response | Sudden changes in skin conductance (cEDA), heart rate, HRV and skin temperature, found by a [trained model](https://blog.google/products/fitbit/how-we-trained-fitbits-body-response-feature-to-detect-stress/) against a baseline learnt over the first month; off during exercise. Pixel Watch 2 and later, Sense; not Fitbit Air |

Open reimplementations on a WHOOP strap's data (their own arithmetic, not WHOOP's):

- [openvitals-public](https://github.com/tohmsc/openvitals-public), `whoop-tools/stress.py`: 5-minute windows, still and
  awake only. `0.5 + (zHR + zHRV) / 4` within 0–3, where zHR is the heart rate above and zHRV the ln(RMSSD) below the
  wearer's own calm of the last 14 days.
- [openwhoop](https://github.com/kcelebi/openwhoop): the Baevsky index, `AMo / (2 · Mo · range)` on 50 ms bins, from at
  least 120 intervals.
- [viva-android](https://github.com/0badaE/viva-android): `3 / (1 + e^−raw)` by the hour. Its notes say daytime wrist
  RMSSD is mostly artefacts, so it scores on heart rate alone.

The first two repositories state no licence and the third a non-standard one: take the idea, not the code.

What they share and the stock lacks: a personal baseline, and no sleep or step counts in a momentary score. For a figOS
score of our own, openvitals' shape fits. It needs RRI: the stock keeps only 16, and only while its own test runs.
Whether figOS can read `0x3801D2F8` on a running watch is not checked.

## Not known

- Who writes the pulse input (`+0x47B0`), and the unit of strength time.
- The VC9202's SpO2 and RRI maths; all of CyweeMotion's.
- How often a background stress test succeeds on a real wrist.
