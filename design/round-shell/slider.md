# The pill slider, the rim slider and the split card

figOS has one shape family for continuous values on the round glass. A capsule, or the disc (a capsule with equal
sides), is cut by a domed edge into two segments with a gap between them: the fill and the rest. The same shape scales
from an inline slider to a page-filling disc, and the same split laid on a circle is the rim slider. This document
gives the rules for the shape, its sizes, its motion and touch, which axis a slider takes, and the split card built
from it. The API is `components/figos/include/fig_pill.h` (the code is `ui/pill.c`). AGENTS.md ("The pill slider")
has a complete screen to copy.

## 1. The shape

1. The fill and the rest are two segments with a gap. Neither is a clip of the other. A disc is a capsule with equal
   sides, so a small capsule and the 454 × 454 disc are one shape on one spring.
2. The disc runs to 6 px from the glass (a circle of radius 227 round the centre), as the EdgeButton does.
3. On the disc the fill is an EdgeButton grown. Below the edge its sides follow the EdgeButton's ellipse, `ry = (116 +
   (H − 92) × 1.42) / 2` and `rx = √(ry × 227)`, where H is the fill's height. At H 92 it is the XS button and at H 112
   the Small one. From H 192 the ellipse eases to the glass circle by H 262. Above H 262 the fill's sides are the glass
   circle and only the edge moves. The halves, and a disc with a `.floor`, use the circle throughout.
4. The value rides the edge, in the rest, ahead of the finger. When the rest has no room left, the value hops into the
   fill. The icon sits at the fill's root and stays there.
5. Icon and value are drawn twice, each colour clipped to its segment, so they stay legible when an edge crosses them.
   At rest neither crosses an edge.

| Part | Rule |
| --- | --- |
| Inner corners | S, M, L: 17 % of the width, 6 to 18 px. Disc: 40 px at H 112, rising to 60 px at H 262. Half: 40 px. A corner is never over 40 % of its segment's height, so two corners fit side by side. |
| Gap | S, M, L: 8.5 % of the width, 6 to 10 px. Disc and halves: 16 px. 25 % narrower while held. |
| Fill edge (dome) | S and M: 4 % of the width. L: 8 px. Half: 6 px. Disc: 0 at H 112, 10 px from H 262. On a half the dome spans the chord the glass leaves at that height, so its apex is the middle of what shows. |
| Rest's edge | Its own dome, 3 px the other way on the disc and halves (30 % of the fill's dome on S, M, L), so the gap stays near parallel. |
| Ends | The edge's position is one continuous curve of the value, from 0 (the fill gone) to 1 (the rest gone). Between 8 % and 92 % it runs between the fill's least and the rest's least. The last 8 % at each end closes the segment, steeper but always moving. A closing segment keeps its corners at 40 % of its height and fades over its last 12 px, so it never ends as a sliver. `.no_fold` keeps both segments at their least at 0 and 1. |
| Fill's least (`.nub`) | With an icon: the icon's root plus half the icon plus 12 px (Disc 92, M 88, S 62, half 100). Without one: half the width, at least 12 px. |
| Rest's least (`.nub_hi`) | Disc 52, half 96, otherwise 32 % of the width, at least 10 px. |
| Value's air | 26 px from the edge on the disc and halves, 18 px on M and L, 10 px on S. |

### 1.1 Colours

- The fill is `primary` with `onPrimary` ink. With `.tonal` it is `primaryContainer` with `onPrimaryContainer`, for a
  slider that sits under a brighter action (Timer's Start).
- The rest is the role `pillRest` with `onPillRest`. In a neutral scheme it is the scheme's grey. In a vivid scheme it is
  a dark tone of the hue opposite the seed's.
- `.tone` picks another pair. `FIG_PILL_TONE_NEUTRAL` is the primary on a grey rest, and `FIG_PILL_TONE_QUIET` is a
  light grey on the same rest. Use the two for two sliders on one page: they differ in lightness and share one family
  (Controller's sound page, Sample UI's halves). `FIG_PILL_TONE_INFO`, `_WARNING` and `_SUCCESS` take a semantic hue
  each (fill, rest and ink from that role). Use them only when the colour means something. The same tones apply to the
  rim slider and `fig_split`.

## 2. Sizes

| Size | Vertical | Horizontal | Value role | Use |
| --- | --- | --- | --- | --- |
| `FIG_PILL_S` | 64 × 216 | 236 × 64 | `FIG_TYPE_BODY_SMALL` | inline; its target grows to 96 px |
| `FIG_PILL_M` | 104 × 268 | 414 × 104 | `FIG_TYPE_TITLE_MEDIUM` | a list row |
| `FIG_PILL_L` | 150 × 300 | none | `FIG_TYPE_TITLE_LARGE` | beside content |
| `FIG_PILL_HALF_L`, `_HALF_R` | 214 wide, 454 tall | none | `FIG_TYPE_NUMERAL_EXTRA_SMALL` | two sliders on one page |
| `FIG_PILL_DISC` | 454 × 454 | none | `FIG_TYPE_NUMERAL_SMALL` | a whole page |

`.value_role` overrides the value's type role. S, M and L are placed by `.x` and `.y` (the box's top-left). A half or
the disc places itself.

## 3. Motion and touch

1. **Drag.** A drag is relative, past the 16 px slop, on the slider's own axis. A drag on the other axis isn't the
   slider's. The fill follows the finger with no lag.
2. **Release.** The value springs on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` to where it was let go, or to the
   nearest stop. `.changed(v, done, ctx)` is called on each step with `done` false, and once on release with `done`
   true. Save on `done`.
3. **The edge is the only part that bends.** Its dome grows with the finger's velocity, by 0.022 × velocity (px/s), from
   −(0.9 × dome + 6) px up to 34 px on the disc and halves (14 % of the width on S, M, L), then returns on
   `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`. The rest's edge moves 0.6 of that the other way.
4. **Tap.** On S, M and L a tap sets the value at the finger (or the nearest stop). On a disc or a half a tap moves one
   stop toward the finger, or 1/16 without stops, and a tap in the first 300 ms after the page opens does nothing. A
   slider that fills the screen must not jump on a stray touch. `.tap_sets` makes a disc or half set the value instead,
   for a page where a stray touch costs nothing (Timer's length).
5. **Stops.** `.stops` (each 0…1) and `.n`. While dragged, the fill stays on the finger and the value steps under it,
   with `FIG_SFX_CLICK` at each stop (there is no vibration motor). On release the fill springs to the stop. Stops must
   be at least `FIG_PILL_STOP_MIN` (24 px) apart, because a stop closer than the slop can't be aimed at. Closer stops
   are logged as an error at run time, so `figos check` fails.
6. **The value's side.** The value hops between the rest and the fill on `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`, with
   ±14 px of hysteresis. `.center_value` centres it in the fill instead, for a number too big to ride the edge.
7. **The knob.** One detent is one stop, or 1/20 of the range without stops. A slider with few stops takes one stop a
   click however fast the knob turns (`fig_rotary_for`). The toolkit offers the slider to the knob and lights the LEDs
   for it with no app code (design/os/leds.md).
8. **Sound.** A tap or a stop that changes the value clicks.

Do: keep the value in your own `float` and point `.value` at it. Changing it moves the pill.
Don't: draw a ✕ or a top row on a slider page. Back is the swipe. Don't put a second way to close on a full-screen
slider, because on a round screen it costs the top or the slider.

## 4. The rule for axes

**A slider's drag axis is perpendicular to the way its surface leaves.** This follows from the two axes in
`nav-model.md`.

| Surface | Leaves | So the slider is | Example |
| --- | --- | --- | --- |
| A page pushed from content | sideways | vertical | the Volume and Brightness pages, Timer's setting page, Controller's sound page |
| A list row | the list scrolls vertically | horizontal, with `.swipe_claim` | Settings › Display |
| A blind | upward | horizontal | a tool blind's slider |

A full-screen slider is therefore vertical, and a swipe right on its page is still back. Never put a disc or a half on a
`FIG_SWIPE_CONTENT` screen. The OS logs that as an error at run time, so `figos check` fails. A horizontal pill in a row
keeps its drags with `fig_pill_swipe_claim` as the screen's `.swipe_claim`.

## 5. Anatomy of a screen with a pill

- `.enter`: fill the struct, then `fig_pill_init(&P)` (on every enter).
- `.step`: `fig_pill_step(&P, dt)`.
- `.draw`: everything that doesn't change, or nothing.
- `.draw_moving`: `fig_pill_draw(f, a, &P)`, with `.moving_box` returning `fig_pill_moving_box(&P, b)`. Only the box that
  changes is sent.
- `.press`, `.tap`, `.drag`: forward to `fig_pill_press`, `fig_pill_tap`, `fig_pill_drag`.
- **A row in a list.** The item draws nothing and keeps its `f`. The screen's `.draw_moving` draws the pill through that
  `f`, so only its band is sent. Press, tap and `fig_pill_swipe_claim` work in screen px. See `sys/settings_app.c`,
  Display (an M row, 8 stops, `.no_fold`, `.nub = 112`).
- **Over an EdgeButton.** Set `.floor` (the y of the fill's root above the button), `.tonal`, `.center_value`, and
  `.nub` / `.nub_hi` so the stops stay 24 px apart. See Timer's setting page (`apps/timer/timer.c`).
- **Two on a page.** `FIG_PILL_HALF_L` and `_HALF_R`, with the moving box the union of the two. See
  `apps/controller` (the sound page).
- **A level behind an icon.** `fig_pill_level(f, a, x, y, w, h, r, level, c)` draws a tonal band from the bottom up,
  uncut, inside a capsule. Quick settings' Volume and Brightness tiles use it, and a tap on the tile opens the disc page
  grown out of the tile (`fig_nav_open_from`); a swipe right folds it back.

## 6. The rim slider

`fig_rim_slider_t` is the pill's split laid on a circle: fill, gap, dot, gap, rest.

- Fields: `.r` and `.width` (to the stroke's middle, px), `.a0` and `.a1` (degrees clockwise from 12 o'clock; value 0
  at `.a0`; `.a1` below `.a0` runs anticlockwise), `.dot` (radius, px), `.gap` (degrees each side of the dot),
  `.value`, `.changed`, `.tone`.
- Calls: `_init`, `_step`, `_draw`, `_press`, `_tap`, `_drag`, `_hit`, `_moving_box`.
- A drag round it is relative. A tap sets. Its target is the ring in to 60 px from the arc. Give the screen a
  `.swipe_claim` built on `fig_rim_slider_hit`. While held the dot grows 30 % and the gap 35 %.
- It may hold the bottom of a screen in place of an EdgeButton.
- Examples: a seek bar at the bottom, r 216, 10 px wide, 116° from 238° to 122° (`tools/host/src/fixture_pills.c`);
  Controller's dial, r 160, 18 px wide, 296° (`apps/controller`).

## 7. The split card (`fig_split`)

`fig_split(f, a, &(fig_split_t){ .edge, .from, .tone, .draw_card })` draws a card in the fill's shape over black, with
content below it on black.

- The card is a segment running to 6 px from the glass, with a 16 px dome. Its edge reaches y 240 to 290 in the middle
  (`.edge`). `.from` is `FIG_SPLIT_TOP` or `FIG_SPLIT_BOTTOM`.
- `.draw_card` draws over the card's container (`surfaceContainer`, or the tone's). Its shapes are clipped to the card.
  Text isn't clipped, so keep it inside, and give text on art its own scrim.
- Below the card, inside the chord, nothing goes in the last 50 px but an EdgeButton or a rim slider.
- The top bar sits on the card, unchanged: one capsule whose blind comes down over everything.

## 8. What a frame costs

Damage is the bounding box of what changed this frame and the last, sent between the glass's edges (the cost model:
design/os/performance.md).

- Put the pill in `.draw_moving` and nothing that changes in `.draw`. At rest the value settles, `moving_box` returns
  false, and the frame is skipped.
- Above H 262 only the band around the edge is redrawn (the distance moved, both domes, the corners and the gap, about
  80 to 140 rows, plus the value beside it). On the board a drag there runs at about 54 fps.
- Below H 262 the disc's sides change on every row of the fill, so the box runs from the edge to the root (about 100k to
  127k px a frame). On the board that is a steady 30 fps, every second refresh. This is the price of the EdgeButton
  shape.
- A half sends about 25k to 40k px a frame and runs at about 59 fps on the board. An M row sends about 10k px.
- A centred value (`.center_value`) widens the box from the edge to the number. Timer's setting page sends about 92k px
  a frame for that reason.
- Every fill is opaque, drawn as spans with antialiased ends, with no alpha, mask or buffer, so AGENTS.md's rule 8 (no
  translucent full-screen fills) is not at risk.

## 9. Reference apps and scenarios

- `sys/settings_app.c`: the Volume page (a disc, 11 stops), the Brightness page (a disc, 8 stops from 1/8 to 1, so its
  lowest isn't a fold), the Lights page on the CrowPanel, and Display's M row.
- `apps/timer`: the setting page, a disc over the EdgeButton with `.tap_sets`, `.center_value` and `.tonal`.
- `apps/controller`: the sound page (two halves, `FIG_PILL_TONE_QUIET` and `_NEUTRAL`) and the dial (a rim slider).
- `apps/playground` (Sample UI): the Sliders page, every size, the halves, the row and the rim slider.
- `tools/host/scenarios/p6-pills.scn`: the golden tour of the whole family, on host-only fixture screens
  (`tools/host/src/fixture_pills.c`).
