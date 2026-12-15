# The lights: five LEDs round the edge

Status: 2026-11-10. What the CrowPanel 1.28's LEDs are, how figOS drives them, and why. It took many rounds on the board
(2026-11-08 to 11-09) to get Orbit's lights right; everything learnt is in the OS now, so an app gets it by calling
`fig_leds_point` and `fig_leds_arc` (fig_hw.h). The code: `components/figos/sys/leds.c` (the OS's side),
`components/figos/core/board_crowpanel.c` (the driver), `apps/orbit/orbit.c` and `apps/lamp/lamp.c` (the references),
`components/figos/sys/rotary.c` (the knob's light and a finger's, for the toolkit's components: section 8),
`tools/host/src/leds_view.c` (the simulator's picture of them).

## 1. The driver: the whole frame in the RMT's memory

Five WS2812s (RGB4020, side-emitting) on GPIO48 through a level shifter, GRB, driven by the RMT. With
`mem_block_symbols` 48 the RMT refilled its memory from an interrupt mid-frame; when Wi-Fi delayed that interrupt, the
LEDs got wrong bits: random colours, a blue that stayed on. Fixed with 144 symbols, so a whole frame (5 × 24 bits) fits
and nothing is refilled. Keep it at 144 or more. `board_leds` sends only when something changed.

## 2. Where they are: a ring, measured

They sit round the edge of the glass, not in a row under it (the first version assumed a row below 6 o'clock). They were
measured with a test app's mark that the knob turned round the rim, the light nearest it lit, until each mark lit
the light under it, 2026-11-09 (LED Test, removed 2026-11-10: Lamp's ring is that test now, section 9):

| Light | Angle (clockwise from 12) | Clock |
| --- | --- | --- |
| 0 | 108° | about 4 |
| 1 | 36° | about 1 |
| 2 | 324° | about 11 |
| 3 | 252° | about 8 |
| 4 | 180° | 6 |

72° apart, light 0 at 108°, each next one 72° anticlockwise. `fig_leds_angle(i)` returns these (radians). Nothing else
in figOS may assume an order or a place: an app, the OS's own lights and the simulator all ask `fig_leds_angle`. A
board with lights elsewhere changes that one function.

## 3. Gamma: compose in light, encode once

The OS sends each channel as `v^2.2 × ceiling × screen brightness` (the ceiling from Settings › Lights: Low 0.22,
Medium 0.45, High 0.8; the screen's brightness from 0.2 to 1, 0.4 of that while it dims). So a value v is perceptual:
0.5 looks half as bright as 1, and the light the LED gives off goes as v^2.2.

A point of light moving from one light to the next was first a crossfade of values: v and 1 − v. At halfway each got
0.5, which gives off 0.5^2.2 = 0.22 of the light each, 0.44 in all: a visible dip between two lights, and the middle of
the light jumped instead of moving. The fix, shipped in the OS:

- **A point** at angle a gives light i the share `max(0, 1 − d)` of its light, d the angular distance from light i in
  light spacings (72°). Two neighbours always sum to 1: the total light is the same wherever the point is, and its
  centroid moves evenly with a.
- **An object with a width** (Orbit's paddle, 0.42 rad each side) is the point averaged along its arc: 7 places over
  ±half-width (more for an arc wider than about 1.5 spacings, so it stays smooth). Its total is the point's.
- Shapes **add as light** (several paddles, a red mark where a ball went out), each scaled by `level^2.2 × colour^2.2`.
- The sum is **encoded once**, `w^(1/2.2)` per channel, and sent through the usual `v^2.2`: what leaves the LED is the
  sum in light.

On the board it worked as intended. The readbacks show it: a white point at full on the Medium ceiling at the
default brightness sends 0x73 (115) on one light, and between two (2/3 and 1/3 of the way) 0x26 + 0x4d = 115.

`fig_leds_set` keeps its meaning: its values are perceptual, sent as they are. Use it for still colours on all the
lights (a fill, a test colour); use the shapes for anything that moves round the ring.

## 4. Glide

A knob click moves Orbit's paddle 15° and Lamp's marker 13.3°; the light should glide there, not jump.
`fig_leds_glide(shown, target, dt)` moves the shown angle the short way round, `1 − e^(−14 dt)` of the way each frame
(most of the way in ~70 ms). The OS's own knob light glides the same way (18/s).

## 5. Ownership

An app that sets its lights (`fig_leds_set`, or a picture: `fig_leds_begin` and shapes) owns them while one of its
screens is on top: the OS's knob light and a lamp (`fig_leds_lamp`) are hidden; only flashes (`fig_leds_flash`, a
notification's pulse) and alarms show over them. Before this (2026-11-09) the knob's dot drew over Orbit's paddle, and
the lights followed the dial, not the paddle. `fig_leds_set(app, NULL, 0)` lets go; leaving the front does too.

## 6. The API

```c
fig_leds_begin(&APP);                                     // the picture again: all dark, the app's own
fig_leds_arc(&APP, padA, 0.42f, rgb, 1);                  // an arc 0.84 rad wide (radians clockwise from 12)
fig_leds_point(&APP, lostA, red, lostK);                  // a point; rgb 0xRRGGBB and level 0…1 perceptual
shown = fig_leds_glide(shown, target, dt);                // in .step: the shown angle glides to the target
```

Call them in `.step` each frame the picture changes. The picture shows from the end of the frame until the next
`fig_leds_begin`. Begin every frame you describe it: shapes add to the picture there is, so shapes without a begin
accumulate (the first shape after `fig_leds_set` or letting go starts a picture itself). An installed app (WebAssembly) has the same:
`leds_count`, `leds_angle`, `leds_begin`, `leds_point`, `leds_arc`, `leds_release`, and `fig_leds_glide` in
`tools/wasm/figos_app.h`.

## 7. The OS's own lights on the ring

`sys/leds.c` draws the knob, the gauge and the ambient glows with the same point and the same encode:

- **A knob step with no place to show** (a screen that takes the turn without a level): a light that moves one light
  round the ring per detent, the way the knob turned (clockwise turn, clockwise light), from 6 o'clock, gliding.
- **A place** (a list's row, the launcher's app in focus, the face's page): a point on the gauge.
- **A value** (a slider, brightness, `fig_rotary_level`): the whole ring filled clockwise from 6 o'clock, continuously
  (the fill shared between two lights as it grows), its end the brightest. Not the gauge: a ring has no gap (2026-11-11).
- **A control on the ring** (the circular controls): where it draws itself, in its colour (`fig__ring_lit`; section 8).
- **The gauge** runs clockwise from the first light at or past 7 o'clock to the last at or before 5 o'clock: on the
  CrowPanel from light 3 (8 o'clock) over the top to light 0 (4 o'clock), 216°, four lights. Why: a dial's convention
  (a speedometer, a volume knob) has its gap at the bottom and grows clockwise, the way the knob turns to raise a value;
  snapping both ends to lights makes the start and the end each one light alone, so the least and the most never look
  alike; and the light at 6 o'clock (light 4) is the gap, so the two ends never share a light. An arc from 7 to 5
  o'clock exactly would have lit light 4 at both ends.
- **At an end** (a turn that did nothing): the gauge's end light brightens for a moment.
- **Notifications waiting with the screen off**: one light at 6 o'clock, very dim and still (never breathing).
- **Quiet is off** (2026-11-10): nothing happening, screen on or off, means every light off. No timer gauge with
  the screen off, nothing for a press or a touch; the knob's light is softer (0.6), a notification with the screen on
  is one soft pulse (0.5). Lamp's on/off is not kept across a restart, so no light comes back by itself.
- Flashes, alarms and the lamp's effects light every light as before (the lamp's comet and rainbow already run round
  the lights in index order, which is round the ring).

The one-story rules (one colour at a time, brightness follows the screen, events are one soft pulse, an alarm pulses
until you act) are unchanged: leds.c's header.

## 8. Components: what the lights do for each

The rule (2026-11-10, so that each component has its own light):
the lights show **what you are changing, only while you change it**, then fade within about 1.5 s, exactly as the
knob's light does. **Touch and knob give the same light**: a finger dragging a slider or scrolling a list lights the
lights as the knob doing it would, through the same path. A value fills the ring from 6 o'clock; a place is a point on
the gauge, gliding. A control drawn on the ring lights where it is drawn (`circ_ring` from its step, `circ_ring_turn`
from its `.rotary`: `ui/circ.h`), the knob's turn and a finger alike; `apps/playground/scenarios/ring-lights.scn` turns
each one round. Taps, presses, toggles, buttons and dialogs give nothing. The
colour is the app's (its icon's, as the knob's light), at the knob's level (0.6). Nothing moves by itself: a control an
app or a sensor moves (an app setting a value, the IMU driving the cross pad) never lights them. An app that owns its
lights (Orbit, Lamp) is unaffected. Every component in Sample UI (apps/playground):

| Component (Sample UI's page) | What the lights do while it changes | At rest |
| --- | --- | --- |
| List, scaling list (every list page; rows, sections, a sheet, a blind's rows, the launcher) | a place: a point on the gauge at the list's scroll position (the first row at 8 o'clock, the end at 4), gliding with a drag, coasting with a fling | off |
| Pill slider: disc, two halves, row (M), inline (S, M, L) | a value: the gauge filled to it, following the finger; a tap that sets it fills it too | off |
| Rim slider, split card's rim | a value: the gauge filled | off |
| Dot dial | a point under the dot, in the dot's colour, wherever the dot is on the ring | off |
| Carousel | a place: a point at the item in the middle (the first at 8 o'clock, the last at 4) | off |
| Twin wheels | a point on the turning wheel's own side: the left wheel 11 to 7 o'clock, the right 1 to 5, moving down as the values rise | off |
| Mode dial | a place: a point at the mode at 12 o'clock | off |
| Thermostat | the ring filled clockwise from 6 o'clock, least to most, in the temperature's colour: blue, orange at the middle, red at the top | off |
| Completing ring | the ring's own fill: from 12 o'clock to the value, its end the brightest | off |
| Slice chart | the slice's own direction lit, as bright as its value | off |
| Cross pad | nothing: two values at once, which the ring can't show apart, and the dot is under the finger | off |
| Stepper | a value: the gauge filled (0…10), for a tap on + or − and a turn alike | off |
| Small controls: the segmented slider | a value: the gauge filled (0…8), for a tap and a turn alike | off |
| Small controls: the switch, the compact buttons | nothing (a press) | off |
| Page indicator, a pager (Indicators; the face's pages; Timer's) | a place: a point at the page, while a finger swipes and the page springs into place | off |
| Level indicator, scroll indicator | nothing of their own (the list or page they belong to lights) | off |
| EdgeButton, its stacked form, a list's footer | nothing (a press) | off |
| List rows: radio, switch, check, action | nothing (a toggle, a press) | off |
| Top bar, its blind, a tool blind | the blind's rows: a list (above); the capsule and the tool: nothing | off |
| Slide-up sheet | its list: a list (above) | off |
| AlertDialog, its own-buttons form | nothing (opening, closing, a button) | off |
| ConfirmationDialog | nothing. A soft pulse for a success was considered and left out: the check on the screen says it already, and a light for a button's result reads as flashy | off |
| Notification | the OS's one soft pulse at 0.5 in its app's colour while the screen is on (section 7), unchanged | off |
| Talk bar, Link status, text view and its editing, colour, type, motion, curved text, app icons | nothing (nothing changed by the user is a value or a place on the ring) | off |

How it's built (`sys/rotary.c`, private to the toolkit: apps call nothing new):

- `fig__touch_begin(ctl)`: a toolkit control or a list a finger took (a drag's start, a tap that sets a value), or a
  list the knob nudged. `fig__touch_lit(ctl, level, value, changing)` from the control's step each frame: while it is
  that control and it changes (held, coasting from a fling, springing to where the finger left it), the lights get
  `fig__leds_knob(0, level, value, true)`, the knob's own call; at rest it lets go and the light fades as the knob's
  does. Lists: `fig__touch_list` from `fig_list_step`.
- A pager has no control to own it: `fig_page_indicator` lights its place (`fig__touch_place`) when the pages move
  while a finger is down or within a second of it lifting.
- An app's own control (the stepper, the segmented slider) calls the public `fig_rotary_level(v)` after a tap as after a
  turn: outside a knob turn it lights the gauge the same way.
- The knob's place for a list now follows the list as it moves (the list path was a detent behind), and is the scroll
  position, not that divided by the scroll thumb's room (which put the light at the end halfway down a list). The
  carousel and the mode dial give the knob a place (a point), not a value (a fill), as a finger does.

## 9. Seeing it

- **On the board**: the console's `leds` reads back what was sent (`@OK leds RRGGBB ×5`). Sum a channel over the five
  to check the total light (it is linear in the value sent). Keep the screen on while a light test runs
  (`fig_screen_keep_on(&APP, testing)`): with the screen off the OS's lights change level.
- **Lamp's ring** (`apps/lamp`): turn the colour ring (the knob in Colour, or a finger round the ring) and an arc of the
  chosen colour follows the marker round the five, a point with a width moving in physical light; 0.8 s after the turn
  stops, all five show the lamp again. With `leds` that is the test of the ring, the positions and the glide (what LED
  Test did before it was removed, 2026-11-10).
- **Sample UI** (`apps/playground/scenarios/lights.scn`): every component mid-change and at rest (`expect leds dark`).
- **Orbit**: `orbit pad DEG` holds the paddle at a screen angle (its lights' test); `orbit auto 1` plays itself.
- **The simulator** (`--profile crowpanel-1.28`): the window, every shot's `NAME.leds.png`, the contact sheet and films
  show the five as soft glows just outside the glass at `fig_leds_angle`'s places, from the values sent (added as
  light, as the LEDs give it off). The raw shot `NAME.png` (the goldens) stays the panel alone; `--no-leds` or
  `leds off` leaves the lights out. `bin/figos dev leds` reads them back as the board's console does;
  `expect leds lit N|dark` in a scenario.
- **The host test** (`figos-host sys-test`, in `make test`): a point and an arc swept round the ring keep the total
  light at 1 and their centroid on them; a point on a light lights it alone; halfway each gets 0.730; shapes add as
  light; `fig_leds_set`'s values pass as they are; the glide goes the short way.

## Readbacks, before and after the move to the API (2026-11-10)

Simulator, Medium, default brightness. Orbit (`orbit pad DEG`, every 9°) and LED Test (Where they are and Follow, 31
clicks each; the app was removed later that day) compared value by value: Follow identical; Orbit and Where they are within 1 of 255 (the old code
rounded each app value to 8 bits before the OS raised it; the API encodes from floats), and the totals as steady or
steadier (Orbit's red sum 79…81 before, 80…81 after).
