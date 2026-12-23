# Tutorial: a first app

This tutorial makes two small apps:

1. **Counter**, a C app compiled into the firmware: a number from 0 to 20 on the toolkit's stepper. A tap on + or −
   changes it, and so does the CrowPanel's knob. The count is saved in the app's store. On the CrowPanel the five LEDs
   show the count as a gauge, and reaching 20 flashes them in the success colour.
2. **Beads**, a WebAssembly app installed without reflashing: an EdgeButton adds a bead, and on the CrowPanel a light
   glides round the edge to the newest bead.

You need the simulator's tools (`bin/figos doctor`, [getting started](getting-started.md)). The board steps need
ESP-IDF 5.5.2 and an Elecrow CrowPanel 1.28". Run every command from the repository's root.

## Part 1: a C app

### Make the app

```bash
bin/figos new app counter
```

```
made apps/counter: counter.c, counter.h, figos.json, CMakeLists.txt, scenarios/tour.scn and finish.scn
registered COUNTER_APP in main/main.c and counter in main/CMakeLists.txt (REQUIRES)
```

The template is a focus timer with two screens, a list and dialogs. `new app` also registers the app in `main/` so the
board's build includes it. (`--no-register` makes an app only the simulator knows.)

### Write it

Replace `apps/counter/counter.c` with:

```c
// Counter: a number from 0 to 20 on figOS's stepper. Tap + or -, or turn the knob; the count is kept in the app's
// store, so it survives a restart. On a board with LEDs the ring shows the count as a gauge, and reaching 20 flashes
// the lights in the success colour.
#include "counter.h"

#include <stdio.h>

#include "figos.h"

#define MAX 20

static int count, pressed;            // pressed: the stepper's +1 / -1 under a finger, 0 for none

/// A theme colour as 0xRRGGBB, the form the lights take.
static uint32_t hex_of(fig_color_t c)
{
    return (uint32_t)(c.r * 255) << 16 | (uint32_t)(c.g * 255) << 8 | (uint32_t)(c.b * 255);
}

/// Sets the count, saves it, lights the ring's gauge and, at the top, flashes the lights. false: no change.
static bool set_count(int v)
{
    v = v < 0 ? 0 : v > MAX ? MAX : v;
    fig_rotary_level((float)v / MAX);                 // the gauge on the lights, for a tap as for a turn
    if (v == count) return false;
    count = v;
    fig_store_put(&COUNTER_APP, "count", &count, sizeof count);
    fig_sfx(FIG_SFX_CLICK);
    if (count == MAX) fig_leds_flash(&COUNTER_APP, hex_of(fig_theme()->success));
    return true;
}

// The knob: offered every frame from .step; the OS calls turn() with the detents.
static bool turn(void *ctl, int d) { (void)ctl; return set_count(count + fig_rotary_for(d, MAX)); }
static void step(float dt) { (void)dt; fig_rotary_offer(&count, turn); }

static void draw(const fig_xf_t *f, float a)
{
    char s[8];
    snprintf(s, sizeof s, "%d", count);
    fig_stepper(f, a, s, "Count", FIG_ICON_ADD, pressed);
}
static void press(float x, float y, bool down) { pressed = down ? fig_stepper_hit(x, y) : 0; }
static void tap(float x, float y)
{
    int h = fig_stepper_hit(x, y);
    pressed = 0;
    if (h) set_count(count + h);
}

static const fig_screen_t HOME = { .name = "counter", .app = &COUNTER_APP, .step = step, .draw = draw,
                                   .press = press, .tap = tap };

static void on_start(void)
{
    int n;
    if (fig_store_get(&COUNTER_APP, "count", &count, sizeof count, &n) != FIG_OK || n != sizeof count) count = 0;
}

static void on_open(void)
{
    if (fig_nav_has(&HOME)) fig_nav_jump(NULL);
    fig_nav_push(&HOME, FIG_ENTER_PUSH);
}

const fig_app_t COUNTER_APP = {
    .id = "counter", .name = "Counter", .icon = FIG_ICON_ADD, .seed = 0xF3AE07,
    .on_start = on_start, .on_open = on_open,
};
```

What each part does:

- **The screen** (`fig_screen_t HOME`) has a `draw` callback that draws from state only, and `press` and `tap`
  callbacks that get touch points in the 466 × 466 reference space. On the CrowPanel's 240 px panel the OS scales the
  same coordinates.
- **The stepper** (`fig_stepper`, `fig_stepper_hit`) is a toolkit control: + at the top, − at the bottom, the value
  and a label between them.
- **The knob**: `fig_rotary_offer` in `.step` offers the screen's own control to the knob each frame, and the OS calls
  `turn` with the number of detents. `fig_rotary_for(d, MAX)` takes one step a click for a short range however fast the
  knob turns. On the Waveshare board, which has no knob, nothing calls `turn`.
- **The lights**: `fig_rotary_level` fills the OS's gauge on the LEDs (from 8 o'clock over the top to 4 o'clock) to
  the count's share of 20, and `fig_leds_flash` flashes them once. The colour comes from the app's theme
  (`fig_theme()->success`), because colour literals are refused by `figos check`. On a board without LEDs both calls do
  nothing.
- **The store**: `fig_store_put` writes the count to flash in a transaction that survives a power cut, and `on_start`
  reads it back at boot.
- **The app** (`fig_app_t COUNTER_APP`): its id, its name in the launcher, its icon and its seed colour (one of the
  shipped schemes' seeds).

### Write its scenario

`figos check` refuses an app without a scenario. Delete `apps/counter/scenarios/finish.scn` (it tests the template's
timer) and replace `apps/counter/scenarios/tour.scn` with:

```
# Counter's tour: open it, step up and down with taps and the knob, then reach 20 (bin/figos sim counter tour).
wait 0.5
open counter
wait 0.8
expect screen counter
shot 01-open
tap 233 100
wait 0.4
tap 233 100
wait 0.4
expect text 2
shot 02-plus-two
tap 233 366
wait 0.4
expect text 1
knob +5
wait 0.6
expect text 6
shot 03-knob
knob +20 1
wait 0.8
expect text 20
shot 04-top
```

Coordinates are in the 466 reference space on both boards. Each `expect` fails the run, with a PNG of the screen, if
the screen does not show what it says.

### Run it in the simulator

```bash
bin/figos sim counter tour --profile crowpanel-1.28
```

```
.../apps/counter/scenarios/tour.scn: 163 frames, 5.35 s, 7027 px sent a frame on average; check: ok (...)
layout: ok (7 screens at rest checked; 0 problems)
colour: ok (0 problems)
budgets on crowpanel-1.28 (draw cost not calibrated on the board yet: estimates):
  ok   smooth                   0 of 160 frames (0%) on the glass over 33.3 ms on crowpanel-1.28 (at most 10%); ...
  ok   no stalls                0 frames over 100 ms (worst 22.7 ms, frame 17, screen counter)
  ok   idle                     a still screen sent 0 px a second (...)
  ...
contact sheet: .../tools/host/build-240/sim/counter/tour/contact.png
```

`--profile crowpanel-1.28` builds the 240 × 240 CrowPanel simulator, which has the knob and draws the five LEDs round
the glass from the values the app sent (`NAME.leds.png` beside each shot). Without it, the run is on the 466 × 466
Waveshare build. The shot after `knob +5`:

![Counter at 6 in the CrowPanel simulator, with the LED gauge lit](images/tutorial-counter.png)

To try it by hand, open the window: `bin/figos sim counter --profile crowpanel-1.28`, then use the mouse wheel as the
knob.

### Check it

```bash
bin/figos check counter --profile crowpanel-1.28
```

```
== counter: 1 scenario(s) against the budgets
  ok   tour.scn: .../tools/host/build-240/check/counter/tour
  ok   tour.scn: 163 frames, the panel equals the full render every frame
  ok   static RAM             counter: 0.0 KB of .data/.bss (limit 8 KB on the board: internal RAM)
== the host harness (tools/host: make test, scenarios in tools/host/scenarios)
  host harness: PASS (3318 checks)
== PASS
```

`check` lints the source (colour literals, blocking calls, bottom buttons that aren't EdgeButtons, and the rest of the
list in [apps.md](apps.md)), measures the app's static RAM, runs every scenario against the frame budgets, compares
every frame with a full re-render, and (without `--quick`) runs the host harness's own tests. The full check takes
about 6–7 minutes on a MacBook Pro, because the harness runs the whole OS's scenarios. `bin/figos check counter
--quick` skips the harness and takes about a minute or less. Use `--quick` while you edit, and run the full check
before a pull request.
`bin/figos lint counter` runs the lint alone.

### Flash it to the CrowPanel

```bash
bin/figos-board flash --board crowpanel-1.28
```

This builds the firmware with Counter in it and flashes the board. Counter is in the launcher (press the knob for home,
the BOOT button on the back for the launcher). Turn the knob on Counter's screen: the number changes one step a click
and the LEDs fill as a gauge. Look at it from the computer:

```bash
bin/figos dev --target board open counter
bin/figos dev --target board console in knob +5
bin/figos-board shot counter-board.png
```

The screen turns off after 15 seconds without input. A knob turn on a dark screen wakes it to the watch face.

### Remove it

To go back to the reference firmware, delete the app and its registration, then flash again:

```bash
rm -r apps/counter
git checkout -- main/main.c main/CMakeLists.txt
bin/figos-board flash --board crowpanel-1.28
```

## Part 2: a WebAssembly app, installed without reflashing

An installed app is one `.wasm` file built against `tools/wasm/figos_app.h` (ABI 1, a subset of the C API). It runs in
a sandbox: every memory access is checked, a callback has 250 ms and 1.5 million instructions, and a fault closes only
the app. The API for installed apps has drawing, text, icons, an EdgeButton, touch, time, the store, settings and the
LEDs. It has no knob input and no toolkit controls yet.

### Get the compiler

```bash
tools/wasm/get-wasi-sdk.sh        # once: wasi-sdk 34, an official release, checked, into ~/.figos-cache
```

### Write it

Save this as `wasm-apps/beads/beads.c`:

```c
// Beads: an installable figOS app. The EdgeButton adds a bead, a tap on the number takes one away (0 to 10). The beads
// sit on a ring on the screen; on a board with LEDs a light glides round the edge to the newest bead's place.
#include "figos_app.h"

FIG_APP("beads", "Beads", "9BC2E5", "add");

#define MAX 10
#define TAU 6.2831853f
static int count;
static float shown;                        // the light's angle now (radians clockwise from 12)

static float angle_of(int i) { return TAU * (float)i / MAX; }

FIG_EXPORT(start) void start(void)
{
    if (fig_store_get(FIG_S("count"), &count, sizeof count) != (int)sizeof count) count = 0;
}
FIG_EXPORT(enter) void enter(void) { fig_edge_button(FIG_S("Add"), FIG_I_ADD); }

static void set(int v)
{
    if (v < 0 || v > MAX || v == count) return;
    count = v;
    fig_store_put(FIG_S("count"), &count, sizeof count);
}
FIG_EXPORT(edge_tap) void edge_tap(void) { set(count + 1); }
FIG_EXPORT(tap) void tap(float x, float y)
{
    float dx = x - 233, dy = y - 200;
    if (dx * dx + dy * dy < 80 * 80) set(count - 1);
}

FIG_EXPORT(step) void step(float dt)
{
    if (!fig_leds_count()) return;
    fig_leds_begin();
    if (count) {
        shown = fig_leds_glide(shown, angle_of(count - 1), dt);
        fig_leds_point(shown, 0x9BC2E5, 1);     // the app's seed, as an RGB value
    }
}

FIG_EXPORT(draw) void draw(void)
{
    for (int i = 0; i < MAX; i++) {          // ten beads on a ring, the first at 12 o'clock
        float a = angle_of(i) * 57.29578f - 90; // degrees, 0 at 3 o'clock
        fig_arc(233, 233, 120, 22, a - 1, a + 1, i < count ? FIG_C_PRIMARY : FIG_C_TRACK, 1);
    }
    char b[12];
    int n = fig_itoa(count, b);
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, b, n, 233, 200, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}
```

- `FIG_APP(id, name, seed, icon)` is the manifest. The OS reads it at install without running the app. The seed is a
  hex colour, and the app gets the shipped scheme nearest it by hue, as a C app does: use one of the eight shipped seeds
  (`D97757`, `F3AE07`, `9BC2E5`, `FACD35`, `E52B3F`, `FA674F`, `8AD7A7`, `FFB0CF`). Beads uses `9BC2E5`.
- Each callback is an export, and each is optional: `start` runs at boot, `enter` when the screen opens, `step` each
  frame while it shows, `draw` to draw, `tap`, and `edge_tap` for the EdgeButton.
- Strings and buffers are passed as a pointer and a length (`FIG_S("literal")`), and the OS checks the whole range
  against the app's memory.
- Drawing colours are theme roles (`FIG_C_*`). LED calls take a plain `0xRRGGBB` value instead, because the LEDs aren't
  drawn through the theme: the OS sends that colour to the lights as it is. Beads gives them its seed's value.
- `fig_leds_begin`, `fig_leds_point` and `fig_leds_glide` are the same LED calls as the C API's. With no LEDs,
  `fig_leds_count()` is 0 and `step` returns.

### Build it

```bash
tools/wasm/build.sh wasm-apps/beads/beads.c
```

```
wasm-apps/beads/beads.wasm: 2144 bytes
```

### Install it in the simulator

Start the CrowPanel simulator headless, install the file, and drive it:

```bash
bin/figos sim --headless --profile crowpanel-1.28 &
bin/figos install wasm-apps/beads/beads.wasm
```

```
ok beads: installed (2144 bytes)
```

```bash
bin/figos dev open beads
bin/figos dev tap 233 420          # the EdgeButton: three times
bin/figos dev tap 233 420
bin/figos dev tap 233 420
bin/figos dev tap 233 200          # the number: one bead away
bin/figos dev shot beads
bin/figos dev leds
```

```
ok leds 000000 263f5b 000000 000000 000000
```

`leds` prints what was sent to the five LEDs. The light for the second bead (at 36°) is on the LED nearest it.

![Beads at 2 in the CrowPanel simulator, one LED lit](images/tutorial-beads.png)

Install the same file again after a change: it is an update, and the app's stored count stays.

```
ok beads: updated (2144 bytes)
```

Remove it, with its data and settings:

```bash
bin/figos uninstall beads
bin/figos dev quit
```

```
ok beads: removed
```

### Install it on the CrowPanel

The board must run figOS (any build: no reflash for this). Installing goes over the USB serial console:

```bash
bin/figos install --target board wasm-apps/beads/beads.wasm
bin/figos dev --target board open beads
bin/figos uninstall --target board beads
```

The module goes to the board in pieces of 360 bytes. The board checks it, loads it once as a trial without running
`start`, then writes it to flash and lists it in the launcher and Settings › Apps. A power cut during the install
leaves either the old version or the new one, never a damaged one.

What the installer refuses: a file that isn't a WebAssembly module, no manifest, another ABI, a bad id or a built-in
app's id, a module over 256 KB, an import that isn't in `figos_app.h`, memory over 256 KB, and a 17th installed app.

## Next

- [apps.md](apps.md): where the API is and the rules every app must pass.
- [AGENTS.md](../AGENTS.md): the full API, the toolkit, the scenario language.
- `apps/` (C) and `wasm-apps/tally` (WebAssembly): the reference apps.
