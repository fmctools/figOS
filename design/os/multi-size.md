# figOS on round screens from 240 to 466 px

figOS runs on two round boards with different panels. The Waveshare ESP32-S3-Touch-AMOLED-1.75C has a 466 × 466 px
AMOLED. The Elecrow CrowPanel 1.28" rotary display has a 240 × 240 px LCD and a knob. This document says how an app is
written once and runs on both, how the OS scales it, and how to test it at both sizes. The first part is the rules an
app author needs. The numbered sections after it describe the mechanism and the design decisions, for people who
change the OS or port it to another round board. Where this document and the code disagree, the code is right and this
document is out of date.

Status. The OS builds for both boards. The CrowPanel runs on the board and in the simulator at 240 px. Every screen at
240 px is the 466 px layout drawn at 240 / 466 = 0.515 of its size (the reference transform, section 3.4 step 1).
Layouts designed in dp for the small screen (section 3.4 step 2), goldens at 240 px and the density decision D1 are not
done yet. Section 5 lists what is done and what is not.

## Rules for apps on both sizes

1. Write every coordinate, size, radius and stroke width in the 466 reference space. The space is 466 × 466 px with its
   middle at (233, 233). `FIG_REF_W`, `FIG_REF_H` (466) and `FIG_REF_C` (233.0f) in `fig_gfx.h` name it.
2. Use `FIG_REF_W`/`FIG_REF_H` when you mean the width or height of your coordinates. `FIG_W`/`FIG_H` are the panel's
   pixels (466 or 240), so code that lays out with them breaks at 240.
3. Draw only through the public drawing calls (`fig_gfx_*`, `fig_rrect`, `fig_circle`, text, curved text, icons, app
   icons, the toolkit). They map the reference space to the panel. Never write the frame buffer or panel pixels
   (AGENTS.md, Rules, 7: never touch the frame buffer).
4. Read touches, give moving boxes (`.moving_box`, `.moving_boxes`) and give clip rectangles in the reference space.
   The OS maps touches from the panel back to the reference space before your code sees them.
5. Use the type roles (`FIG_TYPE_*`). On a panel narrower than 300 px the OS makes the three smallest roles larger, so
   no text lands under 12 panel px. Text drawn any other way gets no such floor.
6. Do not assume a part of the board exists. Ask `fig_has(FIG_HW_*)` (`fig_hw.h`) before using the motion sensor, the
   speaker, the mic, the battery, the buttons, the knob or the LEDs.
7. If your app cannot work without a part, set `.needs = FIG_HW_*` in `fig_app_t` and list the same part in
   `figos.json` `"needs"` (`imu`, `mic`, `leds`, …). On a board without that part the OS leaves the app out of the
   launcher, tiles, complications and faces, and its `on_start` does not run. `figos check` skips its scenarios there.
8. Do not rely on sound alone. On a board with no speaker `fig_sfx` makes no sound. `FIG_SFX_ALARM` also pulses the LEDs
   on a board that has them (decision D9).
9. On the CrowPanel the knob's press goes home, as a Wear OS crown does. Your app gets the knob's turns (`.rotary` or
   the toolkit's controls) and its hold (`.on_hold`), and never its press (`.on_top_press` is not called). Do not put
   an action only on the top button's press.
10. Toolkit lists and controls take the knob with no app code. A control of your own takes it with
    `fig_rotary_offer` from its screen's `.step`, and with `fig_rotary_focus` when it is touched (section 3.5).
11. Test at both sizes before you ship. `figos check --profile crowpanel-1.28` builds at 240 px and runs every app
    scenario with the same checks as at 466 px, without goldens. `figos sim APP SCENARIO --profile crowpanel-1.28`
    runs one scenario at 240 px. Scenario coordinates stay in the reference space at both sizes.

---

## 1. The two boards

| | Waveshare ESP32-S3-Touch-AMOLED-1.75C | Elecrow CrowPanel 1.28" HMI ESP32 Rotary Display |
| --- | --- | --- |
| Profile | `waveshare-amoled-1.75c` (the default board) | `crowpanel-1.28` |
| Chip | ESP32-S3R8, 8 MB octal PSRAM | ESP32-S3R8, 8 MB octal PSRAM |
| Flash | 32 MB (`partitions.csv`) | 16 MB (`partitions-16mb.csv`) |
| Panel | 466 × 466 CO5300 AMOLED on QSPI, windows on even pixels only, a tearing-effect line | 240 × 240 GC9A01 IPS LCD on SPI at 80 MHz, any window, no tearing-effect line; 10.7 ms a full frame |
| Black | black pixels are off | the backlight is always lit, so black shows as dark grey |
| Touch | CST9217 | CST816D |
| Buttons | top and bottom | the knob's press (the top button) and BOOT on the back (the bottom button) |
| Knob | none | a rotary encoder, 4 edges a detent |
| Motion sensor | QMI8658 | none |
| Audio | ES8311 speaker, ES7210 two mics | none |
| Battery and power-off | AXP2101 | none; it runs while it has 5 V |
| LEDs | none | five WS2812 round the edge |

Each board keeps two RGB888 frames in PSRAM. A 466 px frame is 651,468 bytes. A 240 px frame is 172,800 bytes, 26.5 %
of the pixels.

The physical size of each glass is not measured. The 1.75C profile records 44.5 mm across and the CrowPanel profile
records 31.4 mm. If "1.75 inch" is the diagonal of the 466 px square, the 1.75C's glass is also about 31.4 mm, and the
two glasses are close to the same size with larger pixels on the CrowPanel. Section 6 lists this measurement, because
it decides D1.

design/os/crowpanel.md has the CrowPanel's pins, panel setup and the checks made on the board.

## 2. What depends on the panel's size

These parts of figOS are size-independent and needed no change for 240 px:

- Shapes are analytic and antialiased at any size (`core/shapes.c`).
- Text is rasterised at run time from TTF files at any size in ¼ px steps. Each type role has its own optical-size
  instance of Google Sans Flex, chosen by the role, so a smaller panel needs no new fonts.
- OS icons are vector paths on a 24-unit grid, rasterised once per size (`ui/icons.c`).
- App icons are masks at five disc sizes (128, 92, 66, 48 and 36 px), resampled from the next size up. An app may ship
  a second artwork, `NAME.hd.svg`, used on panels 400 px wide or wider (`tools/gen-app-icons.py`,
  design/round-shell/icons/README.md).
- Angles have no size. The top bar's ±56° and ±62° and TimeText's 70° cap are the same on both boards.
- Colours and springs have no size.

These were written for 466 px. The reference transform keeps them correct at 240 px by scaling them, and the dp layouts
of step 2 will replace them:

- Spacing tokens (`FIG_SPACE_*`, `FIG_PAD_*`) and type roles are px at 2 px a dp.
- Component sizes are px (EdgeButton, list rows, top bar, pills, the launcher's icons, the faces).
- Gesture thresholds in `sys/nav.c` are px (slop 16, top band 56, left band 32, rim band 24; swipe back at half the
  width).
- AGENTS.md "Geometry" states 466 × 466, the middle (233, 233), 2 px a dp, list items 414 px wide, content below
  y 62 and touch targets of at least 96 px. These are reference-space values on every board.

## 3. The mechanism

### 3.1 The board layer

Each board has one C file that implements `components/figos/core/board.h`. The Waveshare 1.75C uses `core/board.c` and
`core/qspi_io.c`. The CrowPanel uses `core/board_crowpanel.c`. The simulator has its own implementation in
`tools/host/src/board_host.c`.

The board is chosen at build time with `FIGOS_BOARD` (a CMake variable or an environment variable). The default is
`waveshare-amoled-1.75c`. With `FIGOS_BOARD=crowpanel-1.28` the top-level `CMakeLists.txt` adds
`sdkconfig.defaults.crowpanel-1.28` to the sdkconfig defaults and defines `FIG_W=240`, `FIG_H=240` and
`FIG_BOARD_CROWPANEL=1`. `components/figos/CMakeLists.txt` compiles that board's file. Each board builds in its own
folder: `bin/figos-board flash` reads the chip's flash size, picks the board, builds it in `build` or
`build-crowpanel` and refuses to flash another board's firmware. By hand, run
`FIGOS_BOARD=crowpanel-1.28 idf.py -B build-crowpanel build`.

`board_caps()` returns what the board has as `BOARD_CAP_*` bits (touch, top, bottom, knob, IMU, speaker, mic, battery,
power-off, LEDs, a tearing-effect line, emissive black). The OS turns them into the public `FIG_HW_*` bits that
`fig_has` answers. A missing part is a normal state and never an error log. A board without a speaker returns NULL from
`board_speaker()`, a board without a battery returns −1 from `board_battery()`, and a board without a motion sensor
returns false from `board_imu_present()`.

### 3.2 The size: fixed at build time, read through `fig_display()`

- `FIG_W`/`FIG_H` are compile-time constants in `fig_gfx.h`. They default to 466, and a build sets them
  (`-DFIG_W=240`). Static arrays and loops keep using them, so the size costs nothing at run time. One firmware image
  serves one board.
- `FIG_CX`/`FIG_CY` are the panel's middle, `FIG_W / 2.0f`.
- `FIG_REF_W`, `FIG_REF_H`, `FIG_REF_C` and `FIG_REF_K` define the reference space (section 3.4). `FIG_REF_K` is
  `FIG_W / 466`, which is 1 on the 466 px board and 0.515 on the 240 px board.
- `fig_display()` returns a `fig_display_t` with `w`, `h` (panel pixels), `cx`, `cy`, `r` (the glass's middle and
  radius in panel pixels), `px_per_dp`, `dp_w` (the canvas in dp), `size_class` and `ref_k`.
- `px_per_dp` is 2 on panels 450 px wide or wider and `FIG_W / 192` on smaller ones, which is 1.25 at 240 px. The 1.25
  value is D1's proposal and is not decided. A build can override it with `FIG_PX_PER_DP`
  (`core/gfx.c`).
- `size_class` is `FIG_SCREEN_SMALL` below 225 dp and `FIG_SCREEN_LARGE` from 225 dp, Wear OS's breakpoint. The 466 px
  board is 233 dp and large. The 240 px board is 192 dp and small.
- An app that reads `fig_display()` instead of writing panel sizes keeps working if figOS ever builds one image for
  several sizes.

### 3.3 Units: dp for content, the glass radius for what follows the edge

The dp layouts of step 2 (section 3.4) use two units, each for one kind of geometry:

1. dp, and sp for type (equal to dp here), for things a finger or an eye needs at a fixed size. These are text, touch
   targets, row heights, button heights, icon sizes, spacing and strokes.
2. Fractions of the glass for things laid out against the round edge. These are TimeText's radius, the top bar's band,
   the EdgeButton's bowl, the scroll indicator's arc, the faces, the rings of the circular controls, the launcher's
   sphere and Wear OS's percentage margins (5.2 % at the sides, 10 % at the top and bottom).

This follows Wear OS (design/round-shell/wear-m3-spec.md §1). The smallest design canvas is 192 dp. Margins are
percentages of the screen. Type is in sp and keeps its size on every screen. Some components switch to a small variant
below 225 dp: the scroll indicator is 5 dp instead of 6 dp, the progress stroke 8 dp instead of 12 dp, and the time
picker's numerals and labels one role smaller. Lists interpolate their transformation between the 192 dp and 240 dp
presets. `sl_spec_for(FIG_H / DP)` already does this interpolation in figOS.

The two densities D1 compares give these sizes:

| | 466 board, 2 px/dp | 240 board, 1.25 px/dp (proposed) | 240 board, 1.0 px/dp (alternative) |
| --- | --- | --- | --- |
| Canvas | 233 dp, large | 192 dp, small | 240 dp, large |
| Touch target 48 dp | 96 px | 60 px | 48 px |
| List row or Button 52 dp | 104 px | 65 px | 52 px |
| EdgeButton Small 56 dp | 112 px | 70 px | 56 px |
| Body Extra Small 10 sp | 20 px | 12.5 px | 10 px |
| Body Medium 14 sp | 28 px | 17.5 px | 14 px |
| Title Medium 16 sp | 32 px | 20 px | 16 px |
| Numeral Large 50 sp | 100 px | 62.5 px | 50 px |
| `FIG_SPACE_M` 8 dp | 16 px | 10 px | 8 px |
| Top bar band 22 dp | 44 px | 27.5 px | 22 px |

The type floor is 12 panel px on every board. Under the reference transform it is enforced by the role sizes. When
`FIG_W < 300`, `core/text_fonts.c` sets Body Small to 26 px, Body Extra Small to 24 px and Label Small to 27 px in the
reference space, with their line heights grown to match. At 0.515 these are 13.4, 12.4 and 13.9 panel px.
`tools/fonts/build-fonts.py` generates these sizes. No run-time check logs text drawn under the floor.

### 3.4 Moving the code to these units

The move has two steps. Every screen runs at 240 px after the first step, and the 466 px output does not change.

1. **The 466 reference transform (done).** Every screen, the toolkit and the system screens draw, hit-test and give
   moving boxes in the 466 reference space on every board. The drawing calls scale that space to the panel by
   `FIG_REF_K` as they draw, and the OS scales touches back by `1 / FIG_REF_K`. On the 466 px board the map is the
   identity and every frame is byte-identical to the frame before the change. On the 240 px board every screen is its
   466 px layout at 0.515 of its size. Section 7 lists what is mapped and why the map sits at the drawing calls.
2. **dp and glass units (not started).** The toolkit (`ui/`) and the system screens (`sys/`) convert first, then each
   app. A converted screen will turn the reference map off around its own drawing and lay itself out from
   `fig_display()`. Today's values are all at 2 px a dp, so the mechanical part of the conversion is px / 2 → dp. Each
   converted screen is then reviewed at 240 px. The invariant is that at 2 px a dp the 466 px output stays
   byte-identical to the current goldens. This step waits for D1.

What scales under step 1, at 0.515 on the 240 px board:

| Kind | How it scales |
| --- | --- |
| Coordinates and sizes | multiplied by `FIG_REF_K` in every `fig_gfx_*` call and in the shape, clip and blit paths |
| Touches | the touched panel pixel's centre divided by `FIG_REF_K` (`sys/os.c`); at 240 px one panel pixel covers about 1.94 reference px |
| Moving boxes and frame clips | given in the reference space, scaled outward to whole panel pixels (`gfx_frame_clip`) |
| Text | laid out in the reference space and rasterised at the panel's size, so lines break in the same places at both sizes |
| Icons and app icons | rasterised at the size × `FIG_REF_K`, at least 2 px |
| Strokes | the width is multiplied by `FIG_REF_K` with no minimum, so a 2 px line is 1.03 panel px |
| Angles | unchanged |

### 3.5 The knob as an input

The knob is an event with an order of owners, as Wear OS's rotary input is. The public API is in `fig_hw.h` and the
screen's field is in `fig_nav.h`:

```c
bool (*rotary)(int detents);                         // fig_screen_t: clockwise positive; true when it used them
void fig_rotary_offer(void *ctl, fig_rotary_fn turn); // a control offers itself for this frame, from .step
void fig_rotary_focus(void *ctl);                    // the control the user touched last has the knob
int  fig_rotary_for(int d, int steps);               // detents to apply for a control of `steps` steps
int  fig_rotary_raw(void);                           // this turn's detents without acceleration
void fig_rotary_level(float v);                      // the value 0…1 the knob is driving, for the LEDs
void fig_rotary_colour(uint32_t rgb);                // the colour the LEDs show this turn
```

`sys/rotary.c` gives each turn to one owner, in this order:

1. An open dialog takes the turn and nothing changes. A turn never confirms or dismisses a dialog.
2. An open menu sheet.
3. The screen's `.rotary`. If it returns false the list or control is at its end and nothing else gets the turn. A
   screen can pass the turn on instead (the face's picker passes it to its list).
4. The control in focus, which is the one touched or turned last.
5. The screen's toolkit list.
6. The only control offered on the screen. If several are offered and none was touched, the first one offered gets it.

Acceleration. One detent is one step when the knob turns slowly. From 8 detents a second each detent moves more, rising
by 0.2 steps per detent a second, up to 5 steps. A pause of 0.25 s or a change of direction resets it to one step. The
setting `knob.accel` is 0 (off), 1 (the default) or 2 (twice as eager). `fig_rotary_for(d, steps)` ignores acceleration
for a control with 20 steps or fewer, so each click on a few stops or modes is one step.

What one detent does in the toolkit:

| Component | One detent |
| --- | --- |
| `fig_list`, the scaling list, a blind's rows, Settings | scrolls one row; at the end of the list it bumps and springs back |
| Pill slider (`fig_pill`) | one stop; with no stops, 1/20 of the range |
| Carousel | one item |
| Dot dial | one dot |
| Twin wheels | one value on the wheel touched last |
| Mode dial | one mode |
| Thermostat | one step of its scale |
| Completing ring | 1 % |
| Slice chart | the focused slice by a tenth |
| Cross pad | nothing, because a 2-D value has no single knob axis |
| Quick settings | brightness, one level |
| Dialogs | taken, nothing changes |
| Launcher, watch face, tiles, notifications | decision D3 |

The CrowPanel has no speaker, so the moving value and the LEDs are the feedback. The OS shows the knob's position or
value on the LEDs (decision D13).

The 466 px board has no knob. The API is the same there and `.rotary` is never called. A circular drag along the rim as
a knob substitute (Wear OS's touch bezel) is not implemented.

The simulator turns the knob with the mouse wheel and the `[` and `]` keys, and presses it with `\` or Enter, on a
profile whose caps include `knob`. Scenarios use `knob +N [S]`, `knob -N [S]`, `knob press`, `knob hold [S]`,
`knob down` and `knob up`. `tools/host/scenarios-240/p9-knob.scn` turns every toolkit control at 240 px.

### 3.6 Boards without a part

| Missing | What the OS does | What apps do |
| --- | --- | --- |
| Motion sensor | `fig_imu_start` returns `FIG_ERR_UNSUPPORTED` with no log; `fig_imu_present()` is false | An app that needs it sets `.needs = FIG_HW_IMU` and is left out (decision D10). Level and Tilt Maze do. |
| Speaker | `fig_sfx` makes no sound; Settings and quick settings hide the sound controls; `FIG_SFX_ALARM` pulses the LEDs | Alarms ring on the LEDs (decision D9). |
| Mic | `fig_mic_start` returns false | An app that needs it sets `.needs = FIG_HW_MIC`. Notes does (decision D15). |
| Battery | no battery in quick settings, Settings or complications | none |
| Power-off | the power menu's Turn off becomes Lock (decision D11) | none |
| Top button | the knob's press is the top button, and it goes home (decision D2) | `.on_hold` works through the knob's hold; `.on_top_press` is not called |
| LEDs | present only on the CrowPanel; `fig_leds_count()` is 0 elsewhere and the `fig_leds_*` calls do nothing (decision D13) | An app that needs them sets `.needs = FIG_HW_LEDS`. Lamp does. |

`figos check --profile ID` reads the profile's `"caps"` and skips the scenarios of an app whose `figos.json` `"needs"`
the profile lacks. A profile without `"caps"` has the 1.75C's parts.

### 3.7 The 16 MB partition layout

The CrowPanel has 16 MB of flash, and the 1.75C's layout (`partitions.csv`) needs 32 MB. `partitions-16mb.csv` keeps
the same partition names and subtypes, so the store, Link's store and the recovery record need no new code. Only sizes
and offsets change. It has two app slots of 5.5 MiB, a 256 KiB core dump, the app store and the Link store, and no
asset banks, ending at 16 MiB.

### 3.8 The simulator and the tests at both sizes

- `tools/host` builds one binary per size. `make` builds 466 px in `build/`. `make SIZE=240` builds 240 px in
  `build-240/` with `-DFIG_W=240 -DFIG_H=240`.
- `bin/figos` reads the profile's width and builds and runs at that size. `figos sim APP SCENARIO --profile
  crowpanel-1.28` and `figos check --profile crowpanel-1.28` run at 240 px. With no `--profile` they run the 1.75C at
  466 px.
- A binary refuses a profile whose size differs from its own and prints the `make SIZE=` to use.
- The simulator window shows the panel at its own pixels. The mouse and every scenario coordinate stay in the
  reference space. The harness maps each coordinate to the panel pixel at the touch (`board_host.c`), and the OS maps
  it back, as on the board.
- `make test SIZE=240` runs every system scenario with `--check` and the damage comparison, without goldens. It checks
  that no `ESP_LOGE` is printed, nothing is drawn outside what is sent, and the panel equals a full render every frame.
- There are no goldens at 240 px yet. Shots at 240 px are not compared.
- The layout check for touch targets (AGENTS.md, Rules, 5: the layout checks) measures 48 dp at the profile's `px_per_dp`. At 240 px that
  is 116.5 reference px, so the toolkit's 96 px targets fail it. `tools/host/allow.txt` allows `small-target@240`
  until D1 is decided. An `allow.txt` line can name a size as `check@SIZE`.
- The LEDs are drawn as dots outside the glass in the window and in shots (`--no-leds` hides them).

Not built yet: goldens in `golden/466/` and `golden/240/` with `make test` running both sizes, semantic taps that find a
target by its label, and size-tagged scenario lines. Until then a few scenarios end in a slightly different state at
240 px, because a touch on one panel pixel covers about 1.94 reference px.

### 3.9 Porting figOS to another round size

1. Write `tools/figos/profiles/<id>.json` with the display size, `px_per_dp` chosen so the canvas lands between 192 and
   240 dp, the inputs and `"caps"`.
2. Write `components/figos/core/board_<id>.c` implementing `board.h`: panel, touch, buttons, knob and the optional
   parts, with `board_caps()` saying which exist.
3. Add the board to the top-level `CMakeLists.txt` (its `FIGOS_BOARD` name, `FIG_W`/`FIG_H`, its sdkconfig defaults)
   and to `components/figos/CMakeLists.txt` (its source file). Add `sdkconfig.defaults.<id>` and a partition file for
   its flash size. Add it to `tools/board/boards.py` for `bin/figos-board`.
4. Run `make test SIZE=<w>` in `tools/host` and `figos check --profile <id>`.

Every screen then runs through the reference transform at `<w> / 466`. Sizes between 240 and 466 px fall in the small
or large class that the dp layouts of step 2 will cover.

## 4. Decisions

Each decision is a design choice made before the code that depends on it. Decided ones are stated as built.

**D1. The density at 240 px. Open.** The proposal is 1.25 px a dp, a 192 dp canvas and Wear OS's small screen, with
text from 12.5 px, targets of 60 px and Wear OS's small-screen component variants. The alternative is 1.0 px a dp, a
240 dp canvas, today's layouts at half size and text from 10 px. If the two glasses are the same physical size, 1.0 px
a dp keeps every element the same physical size and 1.25 px a dp makes each 25 % larger. Measuring both glasses comes
first (section 6). The code uses 1.25 meanwhile (`fig_display()`, the profile, the layout check).

**D2. The input map on the CrowPanel. Decided.** The knob's press is home, as Wear OS's crown is. On the face it opens
the launcher, on the launcher it returns to the face, and in an app it returns to the face. The system's own screens
still take the press (the launcher opens the app in focus). Apps get the knob's turns and its hold, and never its
press. A hold of 0.36 s goes to the app's `.on_hold`. A hold of 0.8 s that no app takes opens the power menu. BOOT, on
the back, is the bottom button. Quick settings' Mute tile becomes Lock.

**D3. A turn where there is no list. Decided.** On the launcher a focus ring moves app to app with the app's name under
it, and the knob's press opens it, so the device works with the knob alone. On the face, a clockwise turn moves through
the tiles one a detent, and an anticlockwise turn moves to the notifications and through their cards. In quick
settings the knob sets the brightness. A dialog takes the turn and nothing changes.

**D4. The watch faces at 240 px. Open.** Today each face scales with the glass at 0.515. The proposal keeps that
scaling, as Wear OS's Watch Face Format scales a face from its own canvas, with complication text at the 12 px floor
and a slot whose text doesn't fit dropping to its icon.

**D5. The launcher grid at 192 dp. Open.** The current grid is three icons a row, 59 dp icons on a 65 dp pitch, 189 dp
across, which does not fit 192 dp. The proposal is three a row with 50 dp icons on a 56 dp pitch. The alternative is the
list view as the default at 240 px.

**D6. The top bar and its blind at 192 dp. Open.** The proposal keeps the pattern with a 22 dp band and the ±56° and
±62° angles, and sets the blind's height cap to 80 % of the height.

**D7. EdgeButton labels. Open.** The Small EdgeButton's label holds about 11 characters at 466 px and about 8 at 192 dp.
The proposal is one label set for both boards, with the lint limit set to the small board's.

**D8. Dialogs, quick settings, notifications and Settings at 192 dp. Open.** The proposal uses Wear OS's small-screen
layouts: AlertDialog with its two buttons side by side and a title of at most 3 lines, notification cards of 2 lines,
and quick settings with only the tiles the board supports.

**D9. Alarms with no speaker. Decided.** Every `FIG_SFX_ALARM` pulses every LED in the app's colour for 1.6 s, also
with the screen off. Apps ring again until the user acts, so the LEDs ring as long as the sound would.

**D10. Apps that need a missing part. Decided.** They are left out (`fig_app_t.needs`). Level and Tilt Maze need the
motion sensor, Notes needs the mic and Lamp needs the LEDs.

**D11. The power menu with no power-off. Decided.** It offers Change face, Restart and Lock. The CrowPanel runs while it
has 5 V and has no battery shown anywhere.

**D12.** This decision concerns an app outside the figOS repository and is not covered here.

**D13. What the LEDs mean. Decided.** The LEDs are a public API in `fig_hw.h`. When no app sets them, the OS owns them.
Their brightness follows the screen's, and they are off when nothing happens. They show one colour at a time: the
colour of what the user is looking at (the app's icon colour, warm white for system screens) or of what the knob is
choosing (`fig_rotary_colour`). The knob shows a steady dot at the current place in a list, or a fill for a value,
gone 1.5 s after the last turn. A new notification is one soft pulse. An alarm pulses until the user acts. With the
screen off they show only an alarm, one dim light at 6 o'clock for notifications that came while it was off, and a
lamp the user turned on. Settings › Lights offers Off, Low, Medium and High.

An app in front can light them itself with `fig_leds_set`, or with `fig_leds_begin`, `fig_leds_point`, `fig_leds_arc`,
`fig_leds_fill`, `fig_leds_alert`, `fig_leds_flash` and `fig_leds_lamp`. Its colours replace the OS's until it lets go
or leaves the front. The five LEDs sit round the edge 72° apart, so an app asks `fig_leds_angle(i)` for each one's
place and never assumes an order. Light is composed in physical units and gamma-encoded once, so a point between two
LEDs keeps the same total brightness. design/os/leds.md has the full design.

**D14. Circular controls and pill sliders at 240 px. Open.** Today the eight circular controls (dot dial, twin wheels,
carousel, mode dial, thermostat, completing ring, slice chart, cross pad) and the pills scale with the glass at 0.515,
and the knob is their main input on the CrowPanel. The proposal keeps the circular controls scaled with the glass,
because they are drawn against the round edge, and gives the pills their dp sizes. Any item closer than 24 px to the
next gets fewer items.

**D15. Text editing with no mic. Decided.** Notes is left out on boards without a mic (`.needs = FIG_HW_MIC`). Notes
exists for quick notes by voice, and a 240 px glass with no keyboard is too small to edit text.

**D16. 2048, Controller and Playground layouts. Open.** The proposal keeps 2048's 4 × 4 board in the inscribed square,
gives Controller two buttons a row when `size_class` is small, and re-lays Playground's pages by hand at 240 px.

## 5. Status

| Phase | Work | Status |
| --- | --- | --- |
| 1 | Size as a build parameter, `fig_display()`, the reference transform, the simulator at 240 px | done |
| 2 | The board layer and the CrowPanel's board file | done |
| 3 | Missing parts: `fig_has`, `.needs`, the absent paths, launcher and quick settings filtering | done |
| 4 | The knob: routing, focus, acceleration, each control's step, the input map | done |
| 5 | dp and glass units in the toolkit and the system screens | not started; waits for D1 |
| 6 | The screens that need design at 240 px (faces, launcher, top bar, EdgeButton labels, dialogs, apps) | not started; waits for D4–D8, D14, D16 |
| 7 | Goldens at both sizes, semantic taps, `make test` running both sizes | not started |
| 9 | The CrowPanel board brought up | done; BOOT's reach with the case on and light-sleep wakes from the knob are unchecked |
| 10 | The porting guide and AGENTS.md "Geometry" in dp | partly done (section 3.9); AGENTS.md waits for phase 5 |

The numbering skips phase 8, which is not part of figOS.

## 6. Facts still to measure

1. The physical diameter of each glass, with calipers. This decides D1.
2. Whether 12.4 px Google Sans Flex is legible on the CrowPanel's IPS panel.
3. Whether BOOT is reachable with the CrowPanel's case on.
4. Whether the knob's press and turn wake the CrowPanel from light sleep.

## 7. The reference transform at the drawing calls

The first plan composed `k = FIG_W / 466` into each screen's root `fig_xf_t`. That would have mixed two spaces in one
call. The circular controls and the pills keep the transform they were drawn with and hit-test and compute their moving
boxes through it, so with the scale inside `fig_xf_t` those values would be panel pixels while the app's own taps and
boxes stayed in reference pixels. The scale therefore sits at the drawing entry points, and everything above them is
in one space.

The calls that map the reference space to the panel are `fig_gfx_*`, text (rasterised at the panel's size; a text
layer keeps a copy rasterised at the panel's scale and laid out as the layer, so its lines break in the same places),
curved text, icons, app icons, the EdgeButton's bowl, `shape_fill_rows`, `shape_clip`, `gfx_frame_clip`,
`gfx_cov_clip` and `gfx_snap_blit`. `core/gfx.h` has `gfx_px` (reference px to panel px) and `gfx_ref` (panel px to
reference px). `GFX_SCALED` is 0 when `FIG_W` is 466, so every map compiles away on the 466 px board.

The paths that wrote panel rows with reference numbers were changed to work in panel pixels. These are `fig_scrim`, the
text view's fade, the split card's row clip, the pill's split of an ink at an edge, the wheels' three text windows, the
seams of concave pill edges and of the thermostat's knob, the EdgeButton sliding a page, and the round glass's row
table (`shape_round_inset`, computed for any `FIG_W`). Seams and splits land on whole panel pixels so the parts meet on
one pixel.

The simulator's semantics tree, used by the layout checks, is in the reference space at every size. Its glass is the
circle of radius 233 about (233, 233).

Known limits at 240 px under the transform, until the dp layouts of step 2:

- Rows that a scaling list shrinks at the top and bottom of the glass become 6–8 panel px tall and cannot be read.
- Complication text on the faces and the face picker's previews are 7–9 panel px.
- Small labels inside controls (the carousel's side items, the slice chart's names, 2048's four-digit tiles) are small.
- Every 96 px touch target is 49 panel px, the EdgeButton is 58 px tall and the text view's handles are 49 px.
