# Host harness: the firmware on the Mac (or a Windows PC)

`tools/host` builds the firmware (the OS in `components/figos`, the apps, and a project's `main/`) with clang on
macOS, against stand-ins for the ESP-IDF APIs they call, and writes PNGs of the panel. Nothing is flashed and nothing
in the firmware is changed: the harness compiles the sources from wherever `ROOT` points.

```bash
cd tools/host
make                 # build/figos-host
make test            # goldens, the damage check, damage-limited vs full renders, the OS's motion (os-motion.txt)
make update-goldens  # after an intended visual change
make os-baseline     # after an intended change to the OS's motion: os-motion.txt written again (look at it first)
make ROOT=/path/to/project test       # another ESP-IDF project that uses figOS (its main/ and apps/)
```

What's compiled: the OS's drawing (`core/gfx.c shapes.c text.c text_fonts.c theme.c`), its toolkit (`ui/`) and system
UI (`sys/`, with `os.c`'s frame loop calling the harness's `gfx_begin`/`gfx_end` wrappers), every app in `APP_DIRS`
(by default `ROOT/apps/*` and figOS's `apps/*`), and `ROOT/main/main.c` (its `app_main` runs as the "main" task).
`src/board_host.c` plays the board, audio, network, settings (in memory, ssid "Home-5G") and the console (apps'
commands are callable). The firmware's wall clock is fixed (`-Dtime=host_time`: 2026-10-17 15:37 UTC plus the fake
clock), so TimeText and the face read 3:37 every run. The run starts on the watch face.

## What runs

| Piece | On the host |
| --- | --- |
| the OS (`core/` drawing, `ui/`, `sys/`), the apps, `main.c` | compiled unchanged |
| `sys/os.c` | compiled unchanged, with `-Dgfx_begin=host_gfx_begin -Dgfx_end=host_gfx_end` so the harness can check each frame around the real calls |
| FreeRTOS tasks, semaphores, queues (`src/rtos.c`) | Each task is a pthread, but only one runs at a time. A task gives up the CPU only when it blocks, delays, ends, or makes a higher-priority task ready (FreeRTOS preemption). gfx's sender (priority 6) sends each frame inside `gfx_end`. Every run is identical frame for frame. |
| Task stacks | Each task gets the stack size it asked for on the board times `FIGOS_HOST_STACK_SCALE` (default 2), rounded up to whole pages (16 KB at least), with an unmapped guard page under it. Running into the guard stops the run: `host: stack overflow in task "NAME"` (exit 7). The stack is filled with a pattern; `--check` fails a run in which a task used more than its size × the scale, and `-v` prints every task's use. `uxTaskGetStackHighWaterMark` is measured. The main task (the frame loop) asks for 16 KB, the board's `CONFIG_ESP_MAIN_TASK_STACK_SIZE`. macOS and Linux only: on Windows (winpthreads takes a stack size, not a stack the harness made) a task gets its size × the scale (64 KB at least) with no guard page and no pattern, so an overflow isn't caught or named, nothing is measured, `--check` says "task stacks not checked on Windows", and `make test` skips `mistakes/stack-overflow.scn`. |
| The task watchdog (`esp_task_wdt_*`) | A watched task (the frame loop) not fed for 3 s of the fake clock (it blocked) or for 5 s of the Mac's time while it runs (an endless loop) stops the run with where the frame loop was: `host: watchdog: task "main" not fed for …; the frame loop was in: apps, app ID, screen NAME` (exit 6). On the board both are a task-watchdog reset. |
| The console (`console CMD ARGS`) | Runs on a task of its own named "console" (6 KB, priority 3), as on the board; the scenario waits until the command returns. |
| Screens changed from the wrong task | `fig_nav_push`, `_back`, `_home`, `_launcher`, `_jump`, `_open_from` and the dialogs (`fig_alert_open`, `_close`, `_put_away`, `fig_confirm_show`, `_close`, `fig_dialogs_close_now`) called from any task other than the frame loop stop the run: `host: fig_nav_push() called from task "console"` (exit 5). On the board the same call logs an error and is done at the start of the next frame, on the frame loop (`sys/nav.c`). The scenario driver may call them: it runs only between frames. |
| `esp_timer_get_time` | A fake clock. It moves only when every task waits, and jumps to the earliest wake-up. Drawing takes no time, so the frame loop runs at exactly 33 ms per frame. |
| `esp_random` | xorshift, seeded with `--seed` (default 1) or `seed N` in a scenario |
| `heap_caps_*` | `malloc`, counted per pool, and finite from the first frame: what was live then plus the board's free memory at the end of boot with the apps registered and Wi-Fi up (the profile's `internal_free_kb` 30, `psram_free_kb` 4,270, `dma_largest_kb` 28). Past it an allocation returns NULL, as on the board, and the budget "no failed allocations" fails naming the first (its size, pool, task). `heap_caps_get_free_size`, `_minimum_free_size` and `_largest_free_block` say what's left (the OS's 5 s line and its 30 KB floor warning read them). A task's stack comes out of internal RAM (or PSRAM `…WithCaps`). App code's plain `malloc`/`calloc`/`realloc`/`free` are counted too (`src/probe.h`): 32 bytes or less internal RAM, more PSRAM, as `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` places them. `alloc fail internal\|psram\|any N` in a scenario makes the next N allocations from that pool fail |
| `esp_lcd_panel_draw_bitmap` | copies gfx's RGB565 bands, after the dither and byte swap, into `host_panel` (466 × 466). The panel PNG is this buffer. |
| `board_*`, `audio_*`, `net_*`, `settings_*`, `console_*` (`src/board_host.c`) | touch, buttons and accelerometer come from the scenario; recording is a flag; nothing plays |
| `EMBED_FILES` | `embed.sh` turns every font the OS embeds (and the files apps add, below) into `build/embed.c` with the same `_binary_…_start` symbols |

## Apps with their own host part (`host.mk`, `src/host_ext.h`)

An app compiled as it is needs nothing: every `.c` in its folder is built. An app that needs more (its own network
client played by the scenario, its own scenario words, a contact sheet, embedded files) has a `host.mk` in its folder.
The Makefile includes it with `APP` (the app's folder) and `APP_B` (its build folder) set; it adds to:

- `APP_OBJS`: its objects, with their rules (compile with `$(CFLAGS) $(FW_FLAGS) $(APP_PROBE)`);
- `EXT_OBJS`: its extension, a C file that registers a `host_ext_t` (`HOST_EXT(...)`, `src/host_ext.h`): scenario
  words the harness doesn't know, a tag on each frame's hash, a report after a run, the simulator's scroll wheel, and
  `figos-host sheet`;
- `EMBED`: files to embed;
- `NET_OBJS` when `NET` is `real`: its real network client (the simulator's network build).

Copy `APP` and `APP_B` into names of your own at the top (`MYAPP := $(APP)`): recipes run after every app's `host.mk`
has been read. A product built on figOS as a submodule keeps it beside its app, for example `firmware/apps/PRODUCT/host.mk`
with its extension in `firmware/apps/PRODUCT/host/PRODUCT_host.c`.

## Scenarios

`scenarios/*.scn`: one command per line, `#` for comments. Coordinates are panel pixels (0–465). Times are seconds of
the fake clock.

| Command | What it does |
| --- | --- |
| `wait S` | let the frame loop run for S seconds |
| `frames N` | wait until N more frames have been drawn |
| `shot NAME` | write `NAME.png` (the panel, after dither) and `NAME.rgb.png` (the RGB888 frame handed to `gfx_end`) |
| `open ID`, `home` | jump into an app's first screen (from the face) / back to the face |
| `tap X Y [S]` | a finger down for S seconds (0.1 by default), then up |
| `hold X Y [S]` | the same, 1 s by default |
| `drag X0 Y0 X1 Y1 S` | a finger moving from one point to the other over S seconds, resting one frame at the end, then up |
| `down X Y`, `move X Y`, `up` | a finger by hand |
| `swipe up\|down\|left\|right\|back` | a finger across the middle (back: from the left edge) |
| `press top\|bottom` | a short click |
| `button top\|bottom down\|up\|press\|hold\|double` | the buttons by hand, or press 80 ms, hold 800 ms, two presses 120 ms apart |
| `battery N` | `board_battery` |
| `voice L` | `audio_level()` (0–1; −1 none) |
| `finger on\|off` | a fingertip instead of a mouse point: the touch reports a contact's centroid, which can't come within 16 px of the glass's edge, with ±1.5 px of jitter; a drag lifts while still moving (its release velocity, no 50 ms rest); `swipe back` starts 22 px in, where a fingertip first reports at the edge. Touch is read once a frame: with `--pace` at the board's 59.4, 29.7 or 19.8 Hz, else 30 Hz |
| `tilt G`, `accel AX AY AZ`, `shake` | the accelerometer, in g |
| `invalidate [mid]` | `gfx_invalidate()`; mid: while the next partial frame is being drawn, as a watch waking does |
| `alloc fail internal\|psram\|any N` | the next N allocations from that pool return NULL (allocation-failure injection) |
| `seed N`, `log TEXT` | reseed `esp_random`; print a line with the time and frame number |
| `film NAME N [EVERY]` | the next N frames (every EVERYth) on one strip: `NAME.film.png` |
| `record DIR`, `record stop` | every frame as `DIR/f00001.png` … |
| `expect screen NAME`, `expect app ID` | the screen on top (its `.name`) / the app in front (`system` for the OS's own) must be that now |
| `expect text WORDS`, `expect no-text WORDS` | text containing WORDS is (is not) on the screen in the last frame drawn: any text the toolkit drew (`fig_text`, a layer, curved text such as TimeText or the top bar's labels) |
| `expect dialog`, `expect no-dialog`, `expect still` | a dialog is up / none is / no screen transition is running |
| `expect setting KEY VALUE` | a system setting (`bright`, `vol`, …) has that value now |
| `expect target WORDS` | a touch target labelled with WORDS is on the screen (a button's label, a list row is `row N`) |
| `expect leds lit N`, `expect leds dark` | exactly N of the board's LEDs (`host_leds`, what `sys/leds.c` sent this frame) are lit (a channel over 2) / none is; the failure lists each LED's RGB |
| `knob +N\|-N [S]`, `knob press\|hold [S]\|down\|up` | a board with a knob (caps `"knob"`): N detents (spread over S s, 0.03 s each) / its press (the top button), 80 ms, held 0.8 s (or S), by hand |
| `ambient on\|off` | the board's always-on display (`board_ambient`): the screen off and the panel lit, the face drawn once a minute; off wakes it |
| `leds on\|off` | a board with LEDs (caps `"leds"`): each `shot NAME` also writes `NAME.leds.png`, the panel (black outside the glass) in a margin where each LED glows just outside the glass at its own angle round the rim (`fig_leds_angle`), and the contact sheet's cells and `film` strips show them too (`src/leds_view.c`); `NAME.png` stays as it is. On by default; `--no-leds` on the command line turns it off from the start (`--leds` is still accepted and changes nothing) |
| `frame-ms N` | the frame loop waits N ms between frames instead of 33 (a loop as slow as the board's; `frame-ms 0`: back to 33) |

A failed `expect` fails the run (exit 1): the line and what was there instead are printed (`FAIL tour.scn:155: expect
screen notes settings: the screen is "notes"`), and `expect-fail-L155.png` shows the screen at that moment, titled
with the reason (it goes on the contact sheet too). In the simulator (`figos dev expect …`) the reply is `err …`. Put one
after each tap that should open something: a tap that misses then fails the run instead of shooting other screens.

Any other word goes to the apps' extensions (`host_ext.h`): a product built on figOS documents its own words.

Run one by hand:

```bash
build/figos-host run scenarios/p2-face.scn --out build/out/p2-face --check
build/figos-host run scenarios/p2-face.scn --out /tmp/f --dump-frame 120 --dump-frame 121   # any frames as PNGs
```

`--check` fails the run when a frame starts with pixels left in the buffer after `gfx_begin` (something was drawn
outside the rectangles gfx sends and clears; the first such frame is written as `stale-frameNNNN.png`), or when the
firmware logs an error (`ESP_LOGE`). `--hashes FILE` writes a CRC of the panel for every frame. `--fresh` clears the
whole buffer and resends the whole frame every frame. `--whole` plays a board that shows whole buffers (the watch, its
channels cut to RGB565, the dither in the frame: `gfx_trunc`): the
panel is the last buffer given, and a pixel that changed outside the area given with it is an error. `--moves` is such a board that also shows the screen transitions itself from two still frames
(`board_move`, core/board.h; the watch's composer, here in software). `-v` prints the firmware's logs.

## Tests (`make test`, `test.sh`)

1. Every scenario in `SCENARIOS` (default `scenarios/`) runs with `--check`. Each `shot` is compared with
   `GOLDEN/<scenario>__<shot>.png` (default `golden/`).
2. When an extension makes a contact sheet (`figos-host sheet`), it is compared with `GOLDEN/sheet.png`.
3. Damage tracking: every scenario runs damage-limited and `--fresh`, then both again with `--whole`, and the panel's CRC must be the same
   after every frame. A panel built only from the bands gfx sends must equal a full render, in both buffers. When a
   frame differs, the first one is written from both runs (`build/out/damage-<scenario>-limited/`, `-whole/`) with a diff. A `--moves` run of each scenario must end on the picture
   its `--whole` run ends on.

4. Mistakes the harness must catch (`mistakes/*.scn`): each plants one mistake through the fixture's `console mistake
   WHAT` and must fail with the exit code and the words its `# expect-exit N` and `# expect-text WORDS` lines give.
   `push` (a screen changed from the console's task: exit 5), `spin` (a frame callback that never returns: exit 6),
   `block` (one that blocks for 4 s: exit 6), `stack` (a task that runs past the 2 KB it asked for: exit 7; skipped on
   Windows, which doesn't check task stacks: `# needs stack-check`), and
   `alloc-fail.scn` (the next internal allocation fails: a task's stack finds no room, an error).

Tolerance: a pixel differs when one channel is off by more than `TOL` (8). A picture fails when more than `MAX`
(0.001, i.e. 0.1 %) of its pixels differ: `TOL=0 MAX=0 make test` for exact. Diffs are written to `build/out/diff/`:
the picture in dim grey, red where a pixel is over the tolerance, amber where it differs within it.

The goldens show the firmware as it was when they were made. After an intended change to how something looks, run
`make test`, look at the diffs, then `make update-goldens`.

figOS's own scenarios (`scenarios/`) run a fixture main, `src/os_test_main.c` (Stopwatch and Timer only, built in
`build/os-test`), not `main/main.c`, so a reference app added to `main/` doesn't move the OS's goldens (`TEST_MAIN`
picks it; it is empty for another project). A project with more apps keeps its own scenarios and goldens and passes
`ROOT`, `SCENARIOS`, `GOLDEN` and `B`; its `make test` runs its own main.

## The semantics tree and the layout checks (`src/sem.c`, `src/host_sem.h`, `components/figos/ui/sem.h`)

In host builds the toolkit records what each frame drew, in the 466 reference space at every panel size: text (its
string, the box of its ink, how much of its ink is off the glass; `fig_text`, layers, curved text), touch targets
(`fig_button_draw`, `fig_compact_button` grown to 96 px tall as Wear's CompactButton is, the EdgeButton, list rows, the
top bar's buttons), the top bar's slots and TimeText, the boxes the OS gives a callback (a list row, a hero, a tile's
main slot) and any drawing past them, and each list's last row as it rests at the end of the list (a copy of the list
scrolled there). The OS's calls are `FIG_SEM(...)`, nothing on the board. What a screen draws is its own; the top bar,
TimeText and the EdgeButton are the OS's over it; dialogs, notifications, the tour and the blind are over everything.
`expect text` and `expect target` read it.

The layout checks run on it each time a screen comes to rest (a drawn frame followed by a skipped one, with no finger,
button, transition, dialog or notification, the screen on), in every `--check` run (`make test`, `figos check`, `figos
sim`). Each problem fails the run once, with `layout-CHECK-N.png`: the screen then, the problem boxed in red and what it
meets in amber, titled with the problem.

| Check | Fails |
| --- | --- |
| `glass-clip` | text mostly on the glass with more than 8 px of its ink outside the circle (cut by the edge); text inside a list's rows isn't judged (rows scroll off the glass) |
| `small-target` | a touch target under 48 dp either way (96 px at 466; at 240 48 × 1.25 panel px, 116 px of the 466 layout); a list's rows are the list's |
| `top-bar-overlap` | a screen's own text or target (not a list's rows) under the top bar's slots or TimeText |
| `text-overlap` | two texts of a screen, both over half alpha, whose ink overlaps by over a quarter of the smaller |
| `list-end` | a list's last row, scrolled to the end, not at full size, its container cut by the glass, or not hit by a tap on its middle (the footer over it) |
| `outside-box` | drawing more than 2 px past the box the OS gave the callback (a list row, a hero, a tile's main slot): a hero's level drawing spilling across the face editor |

What a check finds that is a design call, not a mistake, goes in an allow list (`--allow FILE`): `tools/host/allow.txt`
(figOS's own: test.sh and bin/figos pass it) and an app's `apps/NAME/allow.txt` (bin/figos). A line `check | screen |
label  # why`; `check@SIZE` matches only at that panel size. The screen and the label match as substrings, or `*`
for any. The budgets are stricter: a `smooth`, `no stalls` or `idle` line must name the check and one screen exactly
(the screen's `.name`), it excuses only that screen's frames, and the run prints how many frames each line excused. A
budget line with `*` for the screen excuses nothing, and `figos check` fails an app whose allow.txt has one.

## Colour (`src/colour.c`)

Every shot and film frame of a `--check` run goes through two checks, on 8 × 8 blocks inside the glass, the panel's
RGB565 dither averaged out by each block's mean:

| Check | Fails |
| --- | --- |
| `neutral-tint` | a flat area (the frame flat before the dither) shown as a warm grey: chroma 6–22 levels at a luminance of 16–120 with red the largest, over 256 px or more. The old Timer button's (49, 44, 33) shows as (48, 46, 39): chroma 9. A neutral grey is under 6, a chosen colour over 22; cool tints (the system scheme's violet greys, Material's neutral variant) read as grey and aren't judged |
| `dither-cast` | on a shot, the dither moving a flat area's R or B against G by 4 levels or more on average (the shown mean against the frame's before the dither), over 256 px or more, at a luminance up to 160, channels within 8 of 0 or 255 left out (clamped) |

**Found by it, not enforced:** the dither (`core/gfx.c`, offsets −4…+3, floored) shows every dark colour about 4 levels
lower in red and blue and 2 in green: a 2-level green cast on dark greys (Settings › Display's row, (23, 24, 23)) and a
slight darkening everywhere. The threshold sits above it; a dither that rounds would remove it (every golden changes,
so it needs a look on the glass first).

Each problem fails the run once, with `colour-CHECK-N.png` (the picture, the area boxed). An `--allow` line `check |
SHOT | *` accepts one (the shot's name, or a film's `NAME+FRAME`, stands for the screen). `figos-host colour PANEL.png
[PANEL.rgb.png] …` runs them on any pictures (another build's shots, a board shot).

**Goldens by colour region** (`compare`, `make test`, `figos check`): besides ±8 a pixel and 0.1 % of them, a picture
fails when a flat area of 256 px or more moved its mean colour by more than 2.5 levels in a channel: each pixel of a
cast can be inside ±8 (the dither's amplitude), the area's colour can't. The diff shows the area boxed in blue.

**The glass view** (`--glass`: shots also as `NAME.glass.png`; `figos sim --glass`: the window): each level through the
profile's `glass` transform (a transfer per channel, a black level, a 3 × 3 matrix to the display's primaries), encoded
for an sRGB display. **Uncalibrated**: `"measured": false`, gamma 2.4, black 0, no matrix, until the CO5300 is measured
(a colorimeter or photographed grey and R/G/B ramps): measured curves go in `curve_r`, `curve_g`, `curve_b` (33 points,
linear light at codes 0, 8, …, 256) and replace gamma.

## The OS's network in scenario runs (`src/http_host.c`)

The HTTPS client (`core/http.h`) is played by the scenario: `http reply MATCH STATUS FILE` (a request whose URL
contains MATCH gets STATUS and FILE's contents, relative to the scenario's folder, 0.3 s of the fake clock later; `-`:
an empty body; the latest rule for a MATCH wins), `http fail MATCH` (status 0), `http offline on|off` (every request
gets status 0, and `fig_http_online()` says false), `http hold` / `http release` (answers wait / come), `http clear`.
An unmatched request gets status 0 and a warning. The run's report lists the requests. With `NET=real` the real client
(`core/http.c`, esp_http_client over libcurl) is compiled instead. cJSON (`third_party/cJSON`, MIT) is always linked.

## What doesn't port

- The two cores: work an app splits across cores runs one part after another on the host, so races between cores are
  not exercised. What the host does check is which task calls navigation and the dialogs (above).
- Timing: drawing takes no time on the fake clock, so the fps and send numbers the OS logs mean nothing here. Measure
  performance on the board (the budgets below estimate it).
- `core/board.c`, `audio.c`, `net.c`, `console.c`, `settings.c` are not compiled: their headers' functions are played by
  `src/board_host.c`.
- The panel's gamma and the look of the AMOLED: the PNG holds the RGB565 values that are sent, nothing more. The glass
  view (`--glass`) is a transform for it, uncalibrated until measured (Colour, above).

## Proposed firmware hook (not made)

**The RGB565 conversion, callable** (`gfx.c`). The harness used to check in the same process that the panel equals the
whole frame dithered. That check needed a copy of `send_frame`'s dither, and the copy went stale the day the dither
moved to tables with centred offsets, so it was removed; the comparison against a full render covers the same ground.
A hook would bring the faster check back without a copy:

```c
#ifdef HOST
/// One pixel as send_frame would put it on the wire (before the byte swap).
uint16_t gfx_host_565(const uint8_t *rgb, int x, int y);
#endif
```

## The simulator, budgets and one-app builds (bin/figos uses these)

```bash
build/figos-host run SCN --out DIR --budget --report r.json --contact sheet.png --record frames/ --profile P.json
build/figos-host sim [BOOT.scn] --out DIR --profile P.json --settings nvs.txt [--sim-opt headless] [--sim-opt socket=PATH] [--sim-opt zoom=2]
make B=build/app-NAME APP_DIR=../../apps/NAME APP_SYM=NAME_APP APP_ID=NAME build/app-NAME/figos-host
```

- `sim`: the firmware in real time on the Mac's clock and time zone, in an SDL2 window (when `sdl2-config` is found
  at build time), and/or headless. The window shows the glass at its true diameter when the Mac display's pixels per
  inch are known (`--sim-opt ppi=N`; `bin/figos sim --ppi N`, `FIGOS_SIM_PPI`, or `~/.figos/sim/display.json`
  `{"ppi": N}`; else the profile's `sim_display_ppi`, 254 for a 14-inch MacBook Pro): `glass_mm` (44.5 for the 1.75C, 31.4
  for the CrowPanel) at that density, times `zoom`; without a ppi, one panel pixel is one screen pixel. A click on the
  bezel (outside the glass) isn't a touch. On a board with a knob (caps `"knob"`, the CrowPanel) the scroll wheel turns it
  (a notch toward you a detent clockwise), as do `]` and `[`, and `\` or Enter presses it (held while held); otherwise
  the wheel goes to the apps' extensions. On a board with LEDs (caps `"leds"`) the window has a margin round the glass: each LED glows
  just outside the glass at its own angle round the rim, as on the device (off: faint dots). `--sim-opt finger`: the mouse as a fingertip; `glass`: the glass view;
  `pace`: the board's cadence; a Unix socket takes one command a line (the
  scenario language plus `info`, `log N`, `budgets`, `quit`), each reply ending in a line `.`. Settings live in the
  `--settings` file. `src/sim.c`. `bin/figos` gives each checkout its own socket at a short path,
  `$TMPDIR/figos-HASH.sock` (`FIGOS_SIM_SOCKET` overrides it), so two checkouts' simulators run at once; the simulator
  stops with the reason when the path is over 103 bytes, another simulator answers on it, or it can't be made.
  On Windows the socket is TCP on 127.0.0.1 and the socket file, `%TEMP%\figos-HASH.sock` from `bin/figos`, holds
  `tcp PORT PID` (`tools/board/boards.py`, `ctl_connect`, reads the port). A simulator starting there connects to the
  port an existing file names and stops with the reason when another simulator answers on it; otherwise it replaces
  the file whole (written beside it, then moved over it) and stops with the reason when it can't write or move it. At
  quit it removes the file only while the file still names its own port and process. `test_sim_socket.py` (in
  `make test`) checks this on each system.
- `--contact-scale 1` (`figos sim --full`): the contact sheet and films at full scale (each panel pixel a sheet pixel,
  so the dither's grain shows); 2, half scale, by default.
- Windows: the same Makefile in MSYS2's clang64 (`bin/figos` runs it there; by hand, an "MSYS2 CLANG64" shell), a
  static `figos-host.exe`, Winsock for the sockets, `src/win_compat.h` forced in for the few POSIX names MinGW lacks
  and `src/thread_clock.c` for the frame task's CPU time on every system (on Windows QueryThreadCycleTime: MinGW's
  thread clock moves in 15.6 ms ticks); the draw timing and the semantics recorder's time taken out of it read that one
  clock. `make test`
  takes `PYTHON=` for the Python it runs (bin/figos passes its own).
- `--budget` / `--report`: the profile's cost model per frame (pixels sent × ns/px, the Mac's thread CPU time for the
  frame × draw_scale) and the budgets (smooth, stalls, full-screen alpha from app code, idle, frame-buffer access, heap
  growth after `open`, errors, stale pixels). **idle**: per screen, the pixels sent a second while it stands still
  (from 2 s after the last touch, button, tilt, transition, dialog or notification; a frame that redrew only the
  screen's `.draw_moving` part doesn't count), over the time at rest plus a second; at most the profile's
  `idle_px_per_s` (360,000 at 466: a change goes out in two whole frames, one per buffer, so a time in seconds is about
  two frames a second; 96,000 at 240). The report lists each screen's rate (`"idle"`). `FIGOS_HOST_IDLE_LOG=1` prints
  each frame sent at rest. `--allow FILE` (up to 4): a line `check | screen | label  # why` accepts what a check finds
  as a design call (printed as allowed, with the why); `bin/figos` passes `apps/NAME/allow.txt`. A budget line names
  one screen (above) and prints `allowed smooth: screen S, N frames drawn, M of them slow (why)`.
  `FIGOS_HOST_TIMING=warn` prints smooth, stalls and OS motion as warnings instead of failures: draw_scale is a factor
  for the reference Mac (a 14-inch MacBook Pro), so on a machine of another speed (a slower or busy computer) those say little.
  figOS's `make test` sets `FIGOS_HOST_TIMING=warn` unless you set it; `FIGOS_HOST_TIMING=strict` fails on all of them.
- **Whose frame it is.** Each frame is the OS's while a screen transition runs (push, pop, open, close, sheet, rise,
  home), a dialog or the top bar's blind is up, a notification card shows, or a system screen (the face, the launcher,
  quick settings) is on top; otherwise it is the app's. The app's smooth and no-stalls budgets count only the app's
  frames, and its slowest motion is a run of its own frames. The OS's frames are printed as one more line, `OS motion`
  (`os` when they miss the rules, never `FAIL` in an app's run): how many by kind and how many slow, the slowest OS
  motion, the worst frame. The report has `"os_motion"`, and each of `"slow_frames"` has `"os"`, the kind or "".
  `FIGOS_HOST_FRAME_LOG=1` prints every frame: Mac µs, glyphs, px, the estimate, k, the screen and the kind.
- `--os-budget` (figOS's `make test`, test.sh): the OS's motion is a budget. With `--os-baseline os-motion.txt` a
  scenario that has a line there (`NAME SLOW% WORST_MS`, written by `make os-baseline`) is compared with it: the
  line says when its share of slow OS frames grew by more than 10 points, or its worst OS frame by more than 30 % and
  past 100 ms. It warns by default, because the share moves with the Mac's load (the same tree measures 18 to 35 % on
  one Mac from run to run); `FIGOS_HOST_TIMING=strict` makes it fail, to judge a change to the OS's motion on an idle
  Mac. A scenario without a line is held to the smooth and no-stalls rules themselves. The line also says when the OS's motion misses those
  rules: most of figOS's transitions do by the cost model (design/os/performance.md, the ceiling). `--os-record FILE`
  appends the run's numbers as its line.
- The cost model (design/os/performance.md, "The cost model"): per frame, work = max(px × `send_ns_per_px`, Mac draw
  µs × `draw_scale` + glyphs rasterised × `glyph_ms`) + `overhead_ms`; then the board's pacing (`os.c pace`) on it:
  each frame stays on the glass a whole number of refreshes (`refresh_ms`, 16.825; k 1-3, a late frame to the next
  edge). The report has `refreshes_per_frame` and `slowest_motion`; films label each frame `+N · MS ms · kK`.
  **smooth** fails over `slow_share` of the app's frames longer than two refreshes on the glass, or a motion of the
  app's (5 frames or more drawn in a row) whose median frame is under `motion_fps` (25). **no stalls** fails on an app's
  frame over `stall_ms` (100). The harness's own work (the semantics tree, a glyph's rasterising) is taken out of the
  Mac's time.
- `--pace`: the frame loop waits for each frame's modelled refresh edge (the fake clock moves as the board's would); a
  recording then has one picture per refresh (`fps.txt`: 59.4) so a GIF plays at the board's cadence. `figos sim APP
  SCN` makes its films, GIF and MP4 from a second, paced run; shots, goldens and budgets come from the unpaced one.
  `--sim-opt pace`: the window at the board's cadence.
- `--frames FILE`: each frame's `frame t mac_draw_us px moving screen`; `figos-host model FILE --profile P.json` runs
  the cost model and the budgets on such a file (another build's run): how draw_scale was fitted and checked.
- One-app builds: `APP_DIR` alone, its sources compiled with `src/probe.h` forced in (counts what app code paints),
  and a generated main registers `APP_SYM` alone.
- `make NET=real`: esp_http_client over libcurl (`src/http_curl.c`, headers in `stubs-net/`), plus whatever the apps'
  `host.mk` add for it. Requests run on their own pthreads while the task waits in `vTaskDelay`.
- `rtos.c`: `host_realtime` (the simulator's clock), live/peak heap per pool, the log ring. `board_host.c`: the
  settings file, `qspi_us_*` (gfx.c's frame log counters).

## Files

```
tools/host/
  Makefile, test.sh, embed.sh, README.md
  allow.txt          figOS's own allow list (design calls the checks would otherwise fail)
  os-motion.txt      the OS's motion per scenario (make os-baseline writes it)
  src/host.c         the driver: run / sheet / compare, the scenario reader, the per-frame checks, the cost model
  src/host_ext.h, .c apps' extensions: the interface and the registry
  src/rtos.c         FreeRTOS, the clock, heap_caps, esp_random, logs
  src/board_host.c   the panel buffer, board/audio/net/settings/console stand-ins
  src/http_host.c    the HTTPS client played by the scenario
  src/net_host.c     the network service's stand-in
  src/sem.c          the semantics tree and the layout checks
  src/colour.c       the colour checks
  src/leds_view.c    the board's LEDs drawn round the glass
  src/png.c          PNG write/read (zlib)
  src/sim.c          the simulator: window (SDL2), control socket
  src/probe.h, .c    counters for app code (forced into one-app builds)
  src/http_curl.c    esp_http_client over libcurl (NET=real)
  src/os_test_main.c the fixture main of figOS's own scenarios, with fixture_stopwatch.c, fixture_pills.c and
                     fixture_circular.c
  src/sys_test.c, textview_test.c, wasm_test.c, link_test.c, fuzz.c   unit tests run by make test
  stubs/, stubs-net/ ESP-IDF headers
  scenarios/         figOS's 24 scenarios (below)
  scenarios-240/     p9-knob, run on the CrowPanel's profile
  mistakes/          the mistakes the harness must catch
  golden/            reference PNGs
```

## figOS's scenarios

`scenarios/` holds 24 scenarios. Each file's first lines say what it covers.

| Scenario | What it covers |
| --- | --- |
| `p2-face` | the face with its complications, the push into the battery screen, the top button, the swipe back from the left edge |
| `p2-buttons` | the bottom button (launcher, lock on a double press), wake, the power menu, the top button as an app's |
| `p2-gestures` | the gesture recogniser: quick settings over an app, closing them, curved strokes, reversals, a fling, a cancel |
| `p2-home` | the home pager: notifications left of the face, tiles right of it, the page indicator, Clear all, the empty state |
| `p2-launcher` | the grid raised from the face, its rubber band, the list view, an app grown out of its icon, the pull down that puts it away |
| `p2-system` | quick settings, volume, brightness, battery, the app list, the stopwatch, Settings, Wi-Fi, About, TimeText scrolling away |
| `p2-tour` | the gesture tour started from Settings › Gestures, each step, Skip |
| `p3-app-face` | an app as the face (`face_screen`), turned on and off |
| `p3-face-edit` | the face picker, the editor, a slot's provider list |
| `p3-face-escape` | the way back to the picker when an app is the face: the power menu's Change face and Settings › Face |
| `p3-faces` | the four faces with every data set, the digit roll on the minute |
| `p12-picker` | the face picker with several installed faces: pictures, none of them left running; one chosen while memory is short shows, not the OS's |
| `p3-link` | figOS Link's system UI: pairing, a host app's request, Allow, a device's page, Forget |
| `p4-open-then-slide` | a page opened from a quick settings tile takes a finger at once |
| `p4-quick-settings` | who owns the pull down from the top: the system's screens, an app that opts in, an app that doesn't |
| `p4-screen-off` | the screen-off timer: the dim, the lock, a touch that resets it, an app that keeps the screen on |
| `p5-quarantine` | an app quarantined after two crashes, and Settings › System turning it back on |
| `p5-resetting` | a factory reset under way at boot: the progress screen |
| `p5-safe-mode` | safe mode after four faulty boots: the recovery screen, Factory reset's confirmations |
| `p6-pills` | the pill slider family on fixture screens, the rim slider, the split card |
| `p7-capture` | the device capture's shadow of what reached the panel |
| `p8-circular` | the eight circular controls on fixture screens |
| `p10-time` | the time without Wi-Fi: "Time not set", Settings › Date & time, the pickers, the zone, 12/24 h |
| `p11-wifi` | Settings › Wi-Fi, a network's page, the backoff's states, setup from a phone |
| `p12-installed-apps` | two WebAssembly apps installed from files: Tally runs and keeps its count, Crash's three faults close only Crash |

A run prints the sounds asked for (`fig_sfx`, dropped while recording as on the board).
