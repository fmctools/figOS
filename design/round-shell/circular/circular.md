# The circular controls

figOS has eight toolkit controls drawn for the round 466 × 466 glass, declared in
`components/figos/include/fig_circular.h` and implemented in `components/figos/ui/` (one `.c` file per control, the shared
parts in `circ.c` and `circ.h`). This document is the binding spec for them. The C code is the source of every number
here: when this text and the code disagree, the code is right and this text is a bug. Each section says when to use the
control and when not to, its anatomy with the theme or field role of every part, its states and gestures, and the app
that uses it. All eight run live in the Sample UI app (`apps/playground`, the Circular disc), drawn on black.

## What every control shares

### Coordinates
- Geometry is in the 466 px reference frame, centre (233, 233). Every control draws through the screen's transform `f`.
- Angles are degrees, 0 at 12 o'clock, increasing clockwise.

### The zones the OS keeps

| Zone | Where | Whose |
| --- | --- | --- |
| Top bar capsule | radius 185 to 229, within ±56° of 12 o'clock (`top_bar.c`: band 44 px thick, outer edge 4 px in from the glass) | the top bar |
| Top band | y < 56 | the OS: a pull down opens the screen's blind |
| Left edge band | 32 px in from the round edge on the left (`cleft_band`: x < 233 and radius > 201) | the OS: back, always |
| Control area | radius ≤ 200 | the control |

A control never claims a touch in the left edge band. A control that takes horizontal drags claims only its own region,
through the screen's `.swipe_claim` (`fig_nav.h`); a horizontal swipe anywhere else on the screen is back.

### The life cycle
Each control is used like the pill slider (`fig_pill.h`):
1. Set the struct's fields and call `_init` in the screen's `.enter`.
2. Call `_step` from the screen's `.step`.
3. Call `_draw` from `.draw_moving` and return `_moving_box` from `.moving_box`, so a frame sends only the part that moves.
4. Forward the screen's `.press`, `.tap` and `.drag` to `_press`, `_tap` and `_drag`.
5. Return `_claim` from `.swipe_claim` when the control takes horizontal drags. The twin wheels take only vertical drags and
   have no `_claim`.

The app owns the value: each control reads and writes it through a pointer field (`.value`, `.x`, `.y`, a parameter's
`.value`). A change made by the app is picked up on the next `_step`.

### Touch
- The OS recogniser decides first (nav-model.md §1.3): the top band's pull, the left edge's back, then the axis lock.
- Rotary controls (dot dial, mode dial, completing ring) read the finger's angle relative to where it went down, so the
  value does not jump on touch-down.
- A touch that lands while a pushed or opened screen is still moving in ends that motion and goes to the new screen
  (`nav.c`, `catch_settling`), so a hand can open a control and drag it at once.

### Sound
- The board has no vibration motor. A detent plays `FIG_SFX_CLICK` through `circ_click`, at most one click every 40 ms.
- The completing ring can play `FIG_SFX_SUCCESS` when it closes (`.complete_sound`).

### Motion
- While a finger drags, the value follows it 1:1 (the spring is snapped to the finger on `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`
  with no lag).
- On release the value springs to its detent on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` (350 / 0.75).
- A flick projects the value by Android's fling distance (`circ_fling`, Compose's spline decay at 2 px a dp). The spring
  starts at the finger's velocity, so the hand-off from finger to spring has no step.
- A long projected move uses `FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL` (200 / 0.8). Each control's threshold is given below.
- Press and hold highlights use `FIG_SPRING_WEAR_FAST_EFFECTS` (1400 / 1).

### The knob
On a board with a knob (`FIG_HW_KNOB`, `fig_hw.h`), every control except the cross pad offers itself to the knob from its
`_step` (`fig_rotary_offer`). A press on the control focuses it (`fig_rotary_focus`). One detent of the knob is one step
of the control, with the same click. Each control also lights the board's LEDs where it draws itself
(design/os/leds.md §8).

### Colour
- On black, each control takes its colours from the theme of the screen being drawn (`fig_theme_t`, `fig_theme.h`),
  including the seed's flat tones (`toneBand`, `toneKnob`, `toneKnobHi`, `toneGhost`, `toneTick`, `vivid`).
- A screen may fill the glass with a colour field (`fig_screen_t.field`, a `FIG_FIELD_*` id). The OS fills the glass with
  the field under `.draw` and draws the top bar's capsule in the field's `bar` and `barInk`. A control on that screen
  sets its own `.field` to the same id and reads its parts from `fig_field(id)`. Where this document names a role such as
  `primary` or `onSurface` for a part, it means that role as `fig_field` resolves it: the field's own value where the
  field sets one, else the theme's.
- The five fields (`circ.c`, `FIELDS`):

| Field | What it is | Made for | Used by a shipped app |
| --- | --- | --- | --- |
| `FIG_FIELD_HEAT` | one flat yellow field (#E0CF49), a darker band (#D6C344) and a lighter field below it (#F1DE4F), near-black ink, one red indicator (#E43F24) | the thermostat | no |
| `FIG_FIELD_DOT` | a flat orange field (#F65F36) round a black disc, the dot the field's orange | the dot dial | no |
| `FIG_FIELD_RING` | a flat warm grey field (#C4C4BF), the unfilled ring and the centre black, the filled piece near-white (#F8F6F3) | the completing ring | no |
| `FIG_FIELD_PAD` | a flat cream field (#F6F1DE), a deeper cream disc (#E8E3CE), orange lines and dot (#EC5227), brown words | the cross pad | Level |
| `FIG_FIELD_LIGHT` | a light page (#FAFAFA), light grey wheels (#EDEDED), dark numerals, a grey hairline box | the twin wheels | no |

- A light field costs AMOLED power that black does not. Use a field only on a screen whose look depends on it.
- The field colours are sent to the panel as the RGB565 input whose dithered mean is closest to the value (`fig__panel_true`,
  `theme.c`), so a flat field shows no dither grain.

### Text
- `fig_circ_text` sets one line centred on (x, y), with the baseline at y + 0.35 em, scaled about its middle.
- The large numerals are `FIG_TYPE_NUMERAL_DISPLAY` (96 px, proportional figures) scaled with `fig_text_scaled`: 120 px,
  100 px and 80 px in `circ_numeral`.

### Cost
Each `_moving_box` covers only what moves. Two controls move large areas, so give them a screen of their own:
- The carousel's box is the full width from y 50 to the middle item's bottom edge plus 6 px.
- The thermostat's box is the full width from the ruler's crest minus 18 px to the knob's bottom plus 4 px.

## 1. Carousel (`fig_carousel_t`)

A row of circles with one large circle in the middle. Its neighbours are smaller, dimmed, and partly past the glass.

**Use it** to pick one item from a short set of things that are each best shown as a picture or a large number (timer
presets, scenes). **Do not use it** for a long or text-only list (use a list), or on a screen whose horizontal swipe must
stay back everywhere.

**Anatomy** (`carousel.c`)
- Middle item: a circle of radius `.r0` (default 110) on the row's centre line `.cy` (default 233).
- Neighbours: radius `.r1` (default 62), centred `.pitch` px (default 194) to each side, so about a third of each is past
  the glass.
- Items further out sit 140 px apart, shrink by up to 22 %, and fade out over 0.7 positions past the first neighbour.
- Every quantity is a function of the continuous position. An item d places from the middle sits at x = 233 + 194·d up
  to the first neighbour, so the middle item stays under the finger. Its radius and its light ease on smoothstep(d).
- The app draws each item (`.draw_item(f, a, i, x, y, r, lit)`), with `lit` 1 in the middle and 0 at a side. Timer fills
  the circle by mixing `surfaceContainerLow` into `surfaceContainer` by `lit`, and its ink from `onSurfaceVariant` into
  `onSurface`.
- Name: the middle item's name above the row in `FIG_TYPE_TITLE_MEDIUM`, `onSurface`, centred at y 72 (`.name`; NULL: none).
  The current name fades out over the first part of a move and the next one fades in over the last part, so two names
  never show at once.
- Pressed: the middle circle shrinks by 4 %.

**Gestures**
- A horizontal drag on the row (y 70 to the middle item's bottom edge plus 24 px, outside the left band) moves the row.
  Past either end the row resists (square-root rubber band).
- Release: the nearest item. A flick faster than 120 px/s coasts by the fling distance. A move longer than 1.5 items uses
  the slow spring, a shorter one the default spring.
- Tap a side: the next item that way comes to the middle.
- Tap the middle: `.picked(i, x, y, r)`, with the circle's geometry so the next screen can grow out of it
  (`fig_nav_open_from`).
- Knob: one detent, one item.
- `.changed(i)` fires on release. `fig_carousel_go(c, i)` brings item i to the middle from code.

**Coexisting with back.** The carousel claims horizontal drags on its row through `.swipe_claim = fig_carousel_claim`. A
swipe right outside the row, or from the left edge band, is still back. Its primary action is the screen's EdgeButton
and a tap on the middle circle.

**Reference app.** Timer's presets page (`apps/timer/timer.c`, `TIMER_PRESETS`) rises from the Timer page on a swipe up.
It shows 1, 3, 5, 10, 15 and 30 minutes and Custom, with `.r0 = 100` so the middle circle clears the EdgeButton. The
EdgeButton says Start (Set on Custom). Custom opens the dot dial grown out of its circle.

## 2. Dot dial (`fig_dot_dial_t`)

One dot on an invisible circle, with the value written in the middle.

**Use it** for one value on a circular scale where the position itself is the meaning (minutes on a clock dial, a
heading). **Do not use it** when the user needs to see the scale's marks, or for a percentage (use the completing ring).

**Anatomy** (`dot_dial.c`)
- The dot: radius `.dot` (default 20) on a circle of radius `.r` (default 160), in `primary`.
- The range: `.a0` to `.a1` degrees (default 0 to 330). `.steps` is the detent in degrees (0: continuous).
- Optional disc: `.disc_r` > 0 draws a disc in the field's `disc` colour under the dot (black on `FIG_FIELD_DOT`).
- The middle: the value in `circ_numeral(100)` (80 px when it is longer than 3 characters), `onSurface`, centred 8 px above
  the centre; a second line in `FIG_TYPE_BODY_SMALL`, `onSurfaceVariant`, 58 px below the centre. The app writes both
  through `.text(deg, held, value, sub)`; without it the dial shows the degrees divided by 3.3.

**States**
- At rest: the dot alone.
- Held: the dot grows by 20 % and a 2 px hairline of the track shows in `outlineVariant` at 50 % alpha.
- At an end: dragging past `.a0` or `.a1` squashes the dot along the track by up to 15 % and stretches it across by 8 %.
- Driven from outside: `fig_dot_dial_set` moves the dot without a spring (a running countdown).

**Gestures**
- Grab anywhere on the band, radius 104 to 200, and turn. The angle is relative to the grab.
- A tap on the band moves one detent toward the finger (10° when `.steps` is 0). A tap within 4° of the dot does nothing.
- Release rounds to the nearest detent.
- Knob: one detent, one `.steps` (10° when continuous).
- `.changed(deg, done)` fires on every step and once with `done` on release. `.grabbed` fires when a finger takes it.

**Reference app.** Timer's Custom page (`TIMER_RUN`): 0 to 354° in 6° steps, one minute a detent, on black with no disc.
The middle says "12 min" over "Timer", or "0:00" over "Turn to set". Letting go on a length starts the timer and goes back.

## 3. Twin wheels (`fig_wheels_t`)

Two wheels whose centres sit off the glass, one per half, with a box across the middle that shows the chosen pair.

**Use it** to set two linked numbers at once: hours and minutes, day and month, or two units of a converter. **Do not use
it** for one value (use the dot dial or a list), or for values longer than three characters.

**Anatomy** (`wheels.c`)
- Each wheel's rows lie on a circle of radius 272 whose centre is 340 px off the middle (x −107 and 573). Rows are 15°
  apart, which is 70 px at the middle.
- The wheels: each a disc of radius 316 cut by the glass, filled with `surfaceContainerLow`.
- The next value is below the current one. Values increase downward, as in iOS and Wear time pickers.
- The box: 256 × 80 px, corner radius 20, centred on the screen, filled with `boxFill` (black on black, the page colour on
  `FIG_FIELD_LIGHT`), outlined with a 2 px `outlineVariant` hairline (50 % alpha while a finger drags).
- The box is a lens. Inside it the rows are drawn at `FIG_TYPE_NUMERAL_MEDIUM`'s 80 px × 0.95 in `onSurface`. Outside it
  they are drawn at most 0.58 of that, mixing from `onSurfaceVariant` toward `onSurface` near the box. Each part is clipped
  at the box's edge, so a digit crossing it is cut and never drawn twice.
- A row wider than 100 px inside the box is scaled to fit its half.
- Fades: rows fade out above `.top_fade` (default 70) and below `.bottom_fade` (default 366), each over 30 px. Raise
  `.top_fade` under a top bar capsule and lower `.bottom_fade` to leave room for a line under the wheels.
- Labels: `.label(side, k, out)` writes each row; without it a row is its index as two digits.

**Gestures**
- A vertical drag on either half (radius < 214, y > 70) turns that wheel. A drag up brings the larger values up from below.
- Release: a flick faster than 150 px/s coasts by the fling distance (at most 40 rows). A coast longer than 3 rows uses the
  slow spring.
- A tap on a wheel moves it to the row under the finger.
- Knob: one detent, one row on the wheel touched last (the left one first).
- `.cyclic` wraps a wheel round (hours, minutes). `.changed` fires on release and on a tap.
- `.link(side, i)` drives the other wheel from this one's fractional position, for a converter. At rest each wheel sits on
  a whole row.

**Reference apps**
- Timer's Alarm page (`timer.c`): hours 0 to 23 on the left and minutes 0 to 59 on the right, `.top_fade = 96`,
  `.bottom_fade = 330`, with the repeat and the time until it rings in curved `FIG_TYPE_BODY_EXTRA_SMALL` along the bottom.
- The system's time and date setting (`components/figos/sys/datetime_ui.c`): hours and minutes (12 or 24 rows), then day
  and month, `.top_fade = 96`, `.bottom_fade = 318`.

## 4. Mode dial (`fig_mode_dial_t`)

Buttons on a turning dial. The one at 12 o'clock is chosen and opens into a capsule with its name.

**Use it** to choose one of 3 to 8 named modes, each with an icon, where the choice is applied by a separate action.
**Do not use it** for an action that should happen as soon as it is chosen, or for more items than fit in ±62°.

**Anatomy** (`mode_dial.c`, theme roles only; it has no field)
- Items: `fig_mode_item_t { icon, label, desc }`. Each is a 60 px disc (a rounded rectangle with radius 30) on a circle of
  radius 150, 28° apart.
- The item at 12 o'clock widens into a capsule as wide as its label in `FIG_TYPE_LABEL_MEDIUM` plus 40 px. Its
  neighbours move apart to make room, so two items never merge.
- Colours: an item mixes from `toneKnobHi` to `primary` as it reaches 12 o'clock, and its ink from `onSurface` to
  `onPrimary`. An item shows its icon (30 px) until it is halfway in, then its label.
- Items are drawn within ±62° of 12 o'clock and fade out past ±36°.
- The middle: the chosen item's label in `FIG_TYPE_TITLE_MEDIUM`, `onSurface`, at the centre; its `desc` in
  `FIG_TYPE_BODY_SMALL`, `onSurfaceVariant`, 42 px below.
- The dial has no measurement ticks.

**Gestures**
- A circular drag on the band (radius 104 to 200, outside the EdgeButton) turns the dial. The ends resist.
- Release: the nearest item, projected by the drag's angular velocity × 0.12 s.
- A tap within 48 px of a visible item chooses it.
- Knob: one detent, one item.
- Turning only chooses. The screen's EdgeButton applies the choice. `.changed(i)` fires when the choice changes.

**Reference app.** Sample UI only (`apps/playground`): six home scenes from Morning to Away, each with an icon and a
one-line description. No shipped app uses it yet.

## 5. Thermostat (`fig_thermo_t`)

A large value with the previous value ghosted above it, a tick ruler on a wide arc under one indicator, and a flat
kidney-shaped knob.

**Use it** for one fine value on a linear scale where the change from the last value matters (a temperature, a weight).
**Do not use it** for a value without a meaningful previous value, or on a screen that also needs horizontal swipes.

**Anatomy** (`thermo.c`)
- Range: `.min` to `.max` (default 10 to 30), a step `.inc` (default 0.5) and a tick `.tick` (default 0.1). The ticks are
  7 px apart.
- The value: the whole number in `FIG_TYPE_NUMERAL_DISPLAY` scaled to 96 px, the tenths as a ".5" at 0.4 of that size at cap
  height, centred on the screen at y 208, in `onSurface`.
- The ghost: the previous value at the same size at y 126, in `ghost`. It is drawn only when it differs from the value.
  While a finger drags, the ghost is the value the drag started from.
- The ruler: a band 30 px thick on an arc of radius 640 whose crest is at y 262, in `band`, running across the whole glass.
  Below the band the glass is `lower`. Ticks hang from the band's top: 17 px long and 2.4 px wide at whole numbers, 12 px at
  halves, 7 px at tenths, in `tick`, fading out from 150 to 215 px from the centre line.
- The indicator: one 5 × 18 px mark in `vivid` above the crest at 12 o'clock.
- The knob: a flat superellipse 252 × 124 px centred at y 366 whose bottom edge is pushed up 16 % in the middle, in `knob`,
  mixing to `knobHi` while held. Its own mark is 5 × 52 px in `vivid`. It has no arrows.
- On `FIG_FIELD_HEAT` these are the field's yellow tones. On black they are the seed's tones (`toneBand`, `toneKnob`,
  `toneKnobHi`, `toneGhost`, `toneTick`, `vivid`).

**Gestures**
- A horizontal drag on the knob or the ruler (y 236 to 430, outside the left band) moves the ticks with the finger. Each
  step clicks. The knob's mark is pulled up to 14 px with the finger (`tanh`) and the knob follows it by 0.35; both spring
  back on release. Past either end the ruler resists.
- Release: a flick faster than 150 px/s projects by the fling distance (at most 500 px), then snaps to `.inc`. A long
  projection uses the slow spring.
- A tap on either half of the knob or ruler: one step that way, with a 10 px nudge of the mark.
- Knob: one detent, one `.inc`.
- `.changed(v)` fires on release or a tap, after `*previous` is updated. `fig_thermo_set(t, v, previous)` moves it from code.
- A status line under the knob is the app's to draw.

**Reference app.** Sample UI only (21 with 19.5 ghosted, on black). No shipped app uses it yet.

## 6. Completing ring (`fig_ring_t`)

A thick ring whose filled part is one flat piece with round ends, lying on the unfilled ring. The centre is a button that
switches between up to four parameters.

**Use it** for one to four 0 to 1 values of the same thing (brightness and warmth of a light, a goal's progress that the
user sets). **Do not use it** for a value with meaningful units on a long scale (use the thermostat) or for display only
(use a progress indicator).

**Anatomy** (`ring.c`)
- The ring: inner radius 104, outer radius 176 (72 px thick).
- The unfilled part: one flat colour, `pillRest`, drawn only where the fill is not. No outline.
- The fill: one flat piece in `primary`, from 12 o'clock to the value, full width at every value, with round ends centred
  on 12 o'clock and on the value. At 0 only its round end shows at 12 o'clock. At 1 it is the whole ring.
- Ticks: eight across the band at the octants, 3 px wide and 22 px long. A tick is `onPrimary` where the fill covers it and
  `onPillRest` on the rest. A tick that the fill's round end would cut is not drawn.
- The centre: on a field, a disc of radius 96 in the field's `disc` colour, set in from the ring by an 8 px ring of the
  field. On black there is no disc. Pressed, a disc of radius 98 in `surfaceContainerLow` fades in.
- The centre's text: the value in `FIG_TYPE_NUMERAL_EXTRA_SMALL`, `onSurface`, 14 px above the centre; the parameter's name
  in `FIG_TYPE_BODY_SMALL`, `onSurfaceVariant`, 30 px below; with more than one parameter, a small ▾ under the name.
- Parameters: `fig_ring_param_t { name, value, format }`, 1 to 4, the shown one at `*cur`. Without `format` the value shows
  as a percentage.

**Gestures**
- A circular drag on the ring (radius 88 to 200) sets the value relative to the grab, clamped at 0 and 1. It clicks every 5 %.
- A tap on the ring sets the value to the angle under the finger.
- A tap on the centre moves to the next parameter. The name rises 20 px into place and the ring springs to that
  parameter's value.
- Knob: one detent, 1 %.
- `.changed(param, v, done)` fires on every step and once with `done` on release, a tap or a switch.

**Reference app.** Sample UI only (Brightness and Warmth, on black). No shipped app uses it yet.

## 7. Slice chart (`fig_slices_t`)

A pie of up to eight slices, each a slider along its radius.

**Use it** to set several shares of one whole (time across activities, a mix) where each share is seen against the others.
**Do not use it** for one value, or for more than eight items.

**Anatomy** (`slices.c`, theme roles only)
- Slices: `fig_slice_t { name, value }`, up to `FIG_SLICES_MAX` (8), each 360°/n wide, the first from 12 o'clock.
- Each slice runs from radius 40 to 200, with an 8 px gap between slices and every corner rounded to 16 px.
- The rest: the whole slice in `surfaceContainer`, mixing to `surfaceContainerHigh` while held.
- The fill: the same slice shape with its outer edge brought in to the value, in `primary`. One function draws both, so
  every corner of the fill has the same 16 px radius at every value. The fill's least outer radius is 76, which leaves
  room for both corners. Below 4 % the fill fades to empty.
- Labels: the number in `FIG_TYPE_TITLE_MEDIUM` over the name in `FIG_TYPE_BODY_EXTRA_SMALL`, in `onSurface` on the rest or
  `onPrimary` on the fill. A label sits wholly in the rest or wholly in the fill. When neither has room it steps down to
  `FIG_TYPE_TITLE_SMALL` over the name at 0.85, and past that it shows the number alone.
- `.format` writes the number; without it the number is the value × 10.

**Gestures**
- A drag on a slice (radius 36 to 204) moves its value by the change in distance from the centre. It clicks every tenth.
- A tap on a slice sets its value to the tap's radius.
- Knob: one detent, a tenth, on the slice touched last.
- `.total` > 0 keeps the values summing to it: the other slices give way in proportion.
- `.changed` fires on release or a tap.

**Reference app.** Sample UI only (six slices from Sleep to Rest, on black). No shipped app uses it yet.

## 8. Cross pad (`fig_pad_t`)

Two thin lines and one solid dot on a disc: a two-axis picker, or a display driven by a sensor.

**Use it** to pick or show a point in two dimensions (bright and warm, a tilt). **Do not use it** for one axis (use a
slider).

**Anatomy** (`pad.c`)
- The pad: a disc of radius `.r` (default 182) in the field's `disc` colour (a deeper cream on `FIG_FIELD_PAD`; on black it
  matches the glass).
- The lines: two 2 px lines in `vivid` that stop 16 px short of the disc's edge. No gap where they cross.
- The dot: radius 19 in `vivid`, growing by 18 % while held. No halo. Its travel is the disc's radius minus 31 px.
- Labels: `.labels[4]` (top, right, bottom, left; NULL: none) in `FIG_TYPE_BODY_SMALL`, `onSurfaceVariant`, 22 px outside the
  disc. Top and bottom are level. The sides are set along the circle.
- `*x` and `*y` are each −1 to 1, kept inside the unit circle.

**Modes**
- `FIG_XYPAD_PICKER`: drag the dot anywhere; it keeps its offset from the finger. A tap sends the dot to the tap. `.magnet`
  snaps each axis to 0 within 9 px, with a click, so both together snap to the centre.
- `FIG_XYPAD_RETURNS`: as the picker, and the dot springs back to the centre on release (`FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`).
- `FIG_XYPAD_DRIVEN`: the app moves it with `fig_pad_drive(p, x, y, ang, vline)`: the dot to (x, y), the horizontal line
  turned to `ang` degrees, the vertical line at alpha `vline`. The pad claims no touch in this mode.
- The pad does not take the knob.

**Reference app.** Level (`apps/level/level.c`) on `FIG_FIELD_PAD`, driven by the IMU, radius 178, no labels. Flat, the dot is
the tilt. On an edge, the vertical line fades out, the horizontal line becomes the horizon, and two 3 px marks come in at 3 and
9 o'clock. The reading is drawn under the pad at y 436 in `FIG_TYPE_TITLE_SMALL`, in `vivid` when level and `onSurface`
otherwise. The top button holds the reading.

## What the controls leave out
- No control draws outlines, shadows or gradients, except the twin wheels' 2 px box and the dot dial's hairline while held.
- Every control is drawn in flat tones with round ends.
- The controls carry no artwork of their own. A carousel item's art is the app's `.draw_item`.
