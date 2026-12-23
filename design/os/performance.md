# Performance: the panel path, frame pacing, and what things cost

Measured on the board (Waveshare ESP32-S3-Touch-AMOLED-1.75C, CO5300 466 × 466 over QSPI at 80 MHz, 8 MB octal PSRAM
at 80 MHz, CPU 240 MHz, Wi-Fi up) on 2026-10-17. Every number below comes from the frame log (every 5 s), from
`pwin MS` (the same numbers over a window), or from `pbench`. "Full send" means a full-screen update: about 141k pixels
on the wire after the round-glass chord clipping.

## How to measure

| Console command | What it does |
| --- | --- |
| `pwin MS` | The loop's and the panel's numbers over the next MS ms only: drawing time, send split, refresh timing, present interval (mean, sd, p50/p95/p99, max) |
| `drag x0 y0 x1 y1 secs`, `tap x y` | A finger played from the console (panel pixels), so transitions can be repeated: `drag 233 400 233 100 0.2` raises the app list from the face, `drag 233 20 233 420 0.25` pulls quick settings |
| `pbench` | The scan-out's pieces alone on core 1: conversion from PSRAM and from internal RAM, PSRAM read, memset, CPU and GDMA copy bandwidth |
| `pvar 0\|2` | Which conversion loop the sender uses (0, the default; 2, by column) |
| `bench` | The shape primitives (runs on the low-priority console task, so its times are inflated by whatever else runs) |
| settings `te 0`, `fps 30`, `pio idf\|queue\|polled` | Turn refresh timing off (frames go out as soon as drawn, as before), cap the loop at 30 fps, pick the old panel IO paths (for A/B) |

The frame log also prints, for any frame whose drawing takes over 40 ms, which screen took how long
(`slow frame: drawing 66.8 ms, …; face 39.9 k1.00; quick settings 12.8 k1.00`), and, on every touch-down, the
frame's path to the glass (`touch to photon: …`).

## Where a full send's time went (before)

Full send 19.4 ms, 137 ns a pixel, against 50 ns a pixel for the wire alone (80 MHz × 4 lines, 2 bytes a pixel):

| Part | ms a full send | Note |
| --- | --- | --- |
| RGB888 → RGB565 with dither (reading the frame from PSRAM) | 12.6 | 93 ns/px in use; 65 ns/px when the source is in internal RAM: two thirds compute, one third PSRAM |
| Clearing the sent rows (zero-on-send) | 1.3 | |
| `esp_lcd_panel_draw_bitmap` | 5.2 | 49 bands × ~106 us: ESP-IDF's SPI panel IO sends each command as two polled transactions, each taking the bus lock and draining the queue: five transactions a band |
| Last wait | 0.1 | |

The wire was idle about half the time: conversion of band n+1 already overlapped band n's DMA, and a band converts
(~250 us) slower than it transmits (~140 us).

PSRAM, measured with the other core drawing: 62 MB/s reading through the cache, 40 MB/s for memset (write-allocate),
60 MB/s CPU copy to internal RAM, 10 MB/s GDMA copy a row at a time.

## Experiments

| # | Experiment | Before → after | Kept |
| --- | --- | --- | --- |
| 1 | Panel IO: queue every transaction (`spi_device_queue_trans`) | draw_bitmap 5.2 → 4.7 ms; queueing costs ~25 us of CPU a transaction (queue + interrupt) | no (setting `pio queue`) |
| 2 | Panel IO: hold the bus for good, one polled transaction a command (opcode, address and data in one) | draw_bitmap 5.2 → 3.1 ms; full send 19.4 → 17.7 ms (125 ns/px) | as fallback (`pio polled`) |
| 3 | Panel IO: short commands (CASET, RASET, brightness, NOP) and the pixel DMA programmed straight on the SPI peripheral's registers, reusing spi_master's DMA channel | draw_bitmap 3.1 → 2.2 ms | **yes** (default) |
| 4 | Conversion with 32-bit loads (three words for four pixels) | 65 → 106 ns/px (internal source) | no |
| 5 | Conversion one dither column at a time (no register spills) | 65 → 58 ns/px alone, but 15.5 → 18 ms a full send in use (with the other core drawing) | no (`pvar 2`) |
| 6 | Data cache autoload (hardware prefetch) over the frames | no change at sizes 0 and 1; at size 2 the console stopped answering until a reset | no |
| 7 | Octal PSRAM at 120 MHz | not buildable here: ESP-IDF 5.5 runs 120 MHz octal PSRAM only with the MSPI core clock at 240 MHz, which it pairs only with 120 MHz flash; this board's GD25Q256 (id C84019) isn't in IDF's high-performance-mode list, and IDF marks 120 MHz octal PSRAM as experimental and temperature-sensitive (±20 °C from boot can crash PSRAM accesses). Not tried on hardware | no |
| 8 | Panel clock above 80 MHz | not possible: 80 MHz is the ESP32-S3 GP-SPI master's maximum (the `pclk` setting is clamped to it). The wire is not the limit anyway (it's idle half the time) | — |
| 9 | Larger bands (fewer transactions) | not tried: 16-row bands need 2 × 15 KB of internal DMA RAM, over the RAM gate; with experiment 3 a band's commands cost ~45 us, so the gain would be ~1 ms | — |
| 10 | Fading a layer (`gfx_scale_row`): four bytes a word, two multiplies, no per-byte branch (bit-exact) | the face drawn at alpha < 1: 58 → 40 ms a frame; worst transition frame 90 → 67 ms | **yes** |
| 11 | Tearing-effect line | Not in Waveshare's BSP; found by probing the free pins: **GPIO 13**, 59.4 Hz (16.825 ms, ±20 us), high for 624 us (vertical blanking) | **yes** |
| 12 | Sends timed against the refresh, loop paced on refresh edges (below) | face present interval sd 0.4–1.4 ms, max 47 ms → sd 0.01–0.3 ms, max 34 ms; no tearing by construction | **yes** (`te 0` turns it off) |
| 13 | Send planning: start at the earliest tear-free moment instead of waiting for the next edge | touch-to-photon pipeline 53.5 → 36.6 ms on the face, 34.5 ms on quick settings | **yes** |
| 14 | Some layers straight in RGB565 (no dither) | not tried: the conversion is compute-bound (65 of ~93 ns/px), so a 565 layer would still be read from PSRAM and copied; and the dither is what keeps gradients and fades from banding. A second frame format would touch every drawing path for at most ~25 % of the send | no |

Microbenchmarks mislead here: experiment 5 won alone and lost in use. Every choice above was checked live with `pwin`.

## Refresh timing (tearing, pacing)

The CO5300 raises its TE line for ~0.6 ms of blanking at the start of each refresh, then scans rows top to bottom in
the rest of the ~16.8 ms period. Writing rows y0…y1 in time S is tear-free when, for some refresh k, the writes stay
behind refresh k − 1's scan (it shows all of the old frame) and ahead of refresh k's (it shows all of the new). Rows
go out at an even rate, so the sender checks the first and last row only, and starts at the earliest such moment
(`gfx.c sender`), predicting S from the last sends with 15 % margin:

- a fast send (shorter than the scan) right after an edge: the refresh that follows shows all of it;
- a slow one (a full send, ~15–20 ms) once the scan has passed its first row: the next refresh shows all of it, as
  long as it ends within two periods;
- with no TE edges (panel asleep) it sends at once.

The frame loop (`os.c pace`) starts each frame on every k-th refresh edge, k = the fewest periods that hold both the
frame's own work and the sender's last send; k rises after two overruns in a row and falls after ten frames that
would have fitted one fewer. So frames come at an even 59.4, 29.7 or 19.8 a second, never a mix. Animation steps are
then a constant dt. Setting `fps 30` makes k at least 2.

## Final numbers (this build, on the board)

| | Before | After |
| --- | --- | --- |
| Full send | 19.4 ms, 137 ns/px | 15.8 ms (conversion 12.2, clear 1.4, commands 2.2), 117 ns/px on the face; 17–20 ms while another screen is drawn (PSRAM shared) |
| Face (an animated character scene, full screen every frame) | 31 fps (the old loop's 30 fps cap), present interval mean 32.1 ms, sd 0.4–1.4, max 47 | 29.7 fps, interval 33.6 ms, sd 0.01–0.3 (send start), max 34; on the glass exactly every second refresh |
| Full-screen transitions (app list rise, list fling, quick settings) | 19–26 fps average, interval sd 15–25 ms, p95 64, max 90–108 | 18–23 fps, paced at every 2nd or 3rd refresh (33.6 / 50.4 ms), worst frame 67–71 ms (the first one) |
| Drawing a transition frame | 25–42 ms average, worst 85–110 | 25–42 ms average, worst 62–71 |
| Touch → the frame's first row on the glass (pipeline, from the touch sample) | — (frames sent whenever ready, tearing) | 36.6 ms face, 34.5 ms quick settings; add up to one frame interval for touch sampling (the loop reads the touch controller once a frame) |
| Internal RAM free / lowest since boot | 34,479 / 30,799 | ~32,750 / ~28,700 (**2.1 KB under the 30 KB gate: see open items**) |
| Host harness (`tools/host`, `make test`) | PASS | PASS (all goldens bit-exact, damage-limited panel equals the full render every frame) |

Stability: no resets or panel errors over the measured runs (minutes per build, ~25 builds). No multi-hour soak was
run: the board stopped answering over USB after a later experimental build (see open items).

## The ceiling, and what sets it

- **PSRAM bandwidth is the limit, not the panel.** Everything full-screen moves through ~60 MB/s of shared PSRAM:
  a full-screen layer drawn into the frame is ~1.3 MB of traffic (cache fills and write-backs), the sender's read +
  clear another ~1.3 MB. At 60 fps that is ~150 MB/s, beyond what octal PSRAM at 80 MHz gives through the cache with
  both cores contending. Drawing one full-screen layer costs ~16–20 ms; a transition that draws two screens and fades
  one costs 25–40 ms.
- **The send**: ~13–16 ms full screen, under one refresh only when nothing else is drawing hard. With the conversion
  at its compute floor (~65 ns/px) and no PSRAM contention, ~10 ms is the floor; the wire alone is 7 ms.
- So: **small changes run at 59.4 fps; one full-screen layer moving runs at 29.7; two full-screen layers (a
  transition between screens) run at 19.8–29.7.** 60 fps full-screen motion needs the shell's screens to stop going
  through the PSRAM frame: draw them per band in internal RAM at scan-out (the "scan-out compositing" of
  the engine notes), so a shell screen costs no PSRAM traffic at all. That is the next step for
  smoothness, and an architecture change, not a tuning one.

## Rules for UI and motion design

Costs on this board (one core drawing, the other sending; 16.8 ms per refresh):

| Thing | Cost | Rule |
| --- | --- | --- |
| A frame's damage | everything inside the bounding box of what changed (this frame and the last) is converted and sent at ~115 ns/px; a full disc is ~141k px ≈ 16 ms | Keep moving things small and together. Two small changes far apart (top and bottom) cost the whole box between them |
| Full-screen movement (pager, swipe, list scroll, screen transitions) | ≥ 1 full-screen layer drawn (16–20 ms) + a full send (13–20 ms) | Runs at 29.7 fps at best. Design these motions to read well at 30 fps: springs, no fast linear sweeps; avoid moving two full-screen layers at once |
| Partial movement (a button press, a toggle, a slider, TimeText, a card) | a 400 × 104 area: ~1–2 ms drawing + ~5 ms sending | 59.4 fps. Prefer motion inside a bounded region |
| Alpha on a large layer (fading a whole screen or a character) | an extra pass over the layer in PSRAM: ~13–20 ms full screen | Fade small things. For a screen behind a sheet or dialog, prefer a short dim at the start and end, or scale without alpha |
| Scale (transform k ≠ 1) | the layer is redrawn at that size: costs what drawing it costs, nothing extra for shapes and cached text; character scenes redraw fully | Fine for shapes and text; avoid animating the scale of the character scene and a screen together |
| Gradients | free at scan-out (the dither is always on); drawing a gradient costs per pixel like any fill | Use them; they don't band |
| Shapes (rounded rectangles, circles, arcs) | interior rows are span fills, edges analytic; a 380 × 104 card is a few ms in PSRAM | Fine; big filled areas cost by area |
| Text | cached glyph blits are cheap; a new size or a new glyph is rasterised once (~0.3 ms a glyph) | Don't animate text size continuously; a first frame with many new glyphs can take +10 ms (seen at boot: 29 glyphs, 10.7 ms) |
| First frame of a screen | 60–70 ms seen (first draw of a list, glyphs, the under-screen fade) | Start transitions with a frame whose content is already cached, or accept one slow frame |
| Rate | the loop paces to 59.4 / 29.7 / 19.8 fps automatically; a frame that overruns twice drops the rate rather than stutter | Design motion for 30 fps full-screen, 60 fps partial |

## The cost model (the simulator's estimate of a frame on the board, 2026-11-07)

The simulator (`tools/host`, `--budget`, `figos check`) estimates each frame's work on this board from the run on the
Mac: `send = pixels sent × 117 ns` (the full send above: 15.8 ms, 117 ns/px on the face, QSPI at 80 MHz), `draw = the
Mac's thread CPU time drawing the frame × draw_scale`, `work = max(send, draw) + 0.5 ms`. It then runs the board's
pacing (`os.c pace`) on that work: a frame starts on every k-th refresh edge (16.825 ms), k the fewest periods that hold
the work + 1.5 ms, rising after two frames that need more, falling after three that would fit one fewer, at most 3, a
late frame waiting for the next edge after it. So each frame's time on the glass is a whole number of refreshes (59.4,
29.7 or 19.8 fps), as on the board. The profile holds the numbers (`tools/figos/profiles/waveshare-amoled-1.75c.json`,
`cost`).

**draw_scale is 210**, fitted to four board measurements against the same firmware run in the simulator on the reference Mac (a 14-inch MacBook Pro)
(per-frame Mac draw times from three runs each, their median per frame; the frames' `--frames` dumps and
`figos-host model` reproduce it):

| Board measurement | Firmware | Frames in the simulator (Mac draw, median; px) | Model at 210 | Board |
| --- | --- | --- | --- | --- |
| Quick settings' pull-down over an app | 2026-11-05, before the faster transitions | p4-quick-settings 182–200: 173 µs; 174,620 px | 37.2 ms: 3 refreshes, 19.8 fps (slow) | 15 fps: 3 or more refreshes |
| The same | 2026-11-05, the faster transitions (the screen under a sheet drawn only in the rows it shows) | the same frames: 99 µs; 158,624 px | 26.2 ms: 2 refreshes, 29.7 fps | 30 fps: 2 refreshes |
| Timer's presets moving | 2026-11-03 | Timer's tour, "timer presets" frames: 132 µs; 170,156 px | 31.0 ms | 26.1 ms mean work (pacing lines, board log), 23.3 ms without the extra app's own on_frame (~2.8 ms) |
| Sample UI's list scrolling | 2026-11-03 | Sample UI's tour, "playground: list" frames: 179 µs; 170,156 px | 39.2 ms | 36.1 ms mean work (median of five 5 s windows), 33.3 ms without the extra app's on_frame |

**Its error**: on the two work measurements +33 % (Timer's presets) and +18 % (Sample UI's list), 27 % RMS: the model
overestimates. The quick settings pair is classified as the board measured it, with about 10 % of margin either side of
two refreshes (37.2 ms against 33.65; 26.2 against 33.65). A lower scale fits the work points better (190: +21 % and
+7 %) but calls the slower pull-down 33.7 ms, on the line; above ~330 the faster one turns slow. An earlier estimate of ~250 (from the
p95 draw time of one run) sits inside that range. The QS measurements are a product's firmware built on figOS (its face and apps
under the sheet), the simulator's are figOS's fixture (a Stopwatch under it): the pair calibrates the boundary, not the absolute.

What it doesn't model: PSRAM contention that makes a send 17–20 ms while another screen is drawn (the send term uses
the face's 117 ns/px), the first frame of a motion (glyphs rasterised, a layer's picture), Wi-Fi and Link work on the
other core, and Macs other than the reference one (`FIGOS_HOST_TIMING=warn` for other machines). Re-fit when the drawing code or
the Mac changes: dump frames with `figos-host run SCN --frames F.txt`, judge another build's with `figos-host model
F.txt --profile P.json`, and compare with `pwin` or the pacing lines on the board.

**The smooth budget** fails when more than 10 % of frames stay on the glass longer than two refreshes, or when any
motion (5 frames or more drawn in a row) averages under 25 fps, however short: a 300 ms transition at 19.8 fps fails
even when the rest of the run is still.

**Pacing in the simulator** (`--pace`, and `figos sim APP SCN`'s films, GIF and MP4): the fake clock waits each frame
for its modelled refresh edge, so a frame's step is the board's dt, and recordings repeat each frame for the refreshes
it stays on the glass (encoded at 59.4 fps): a GIF shows the board's cadence and its stutter. The shots and goldens come
from the unpaced run (33 ms frames), which stays deterministic.

## Unchanged frames (2026-10-17)

At rest the frame loop draws a frame first as a probe (each drawing entry point hashes what it would draw; nothing is
written) and skips it when the hash equals the frame on the panel: no drawing, no send; the loop still waits for each
refresh edge, so input stays at 59.4 Hz. Measured on the board (frame log, 5 s windows):

| Screen | Before | After |
| --- | --- | --- |
| Battery screen / any static screen (apps grid, paused timer) | 23.7 fps, 207k px a send, 27.6 ms drawing a frame | 0 frames drawn or sent (298 of 298 loops skipped), loop 2.6–3.0 ms |
| Face (an animated character scene) | 29.7 fps, 140k px a send, 17.6 ms drawing | 4.6–6 frames drawn a second (the scene's own changes), the rest skipped |
| Apps grid while dragging (rubber band; 4 entries) | — | 26 fps mean, present interval p50 33.6 ms (every 2nd refresh), p95 52 ms; drawing 24 ms, 172k px a send |

Internal RAM after the same pass: free ~35.6 KB, lowest 31.5–31.8 KB in normal use (gate ≥ 30 KB met); 30.5 KB while
the `pwin` measuring task (3 KB internal stack) runs. Recovered: heartbeat stack to PSRAM (3 KB), console line buffer
(512 B), profiler string (64 B), two TE semaphores and the send timer's semaphore replaced by task notifications, the
setup semaphore deleted. The raw TE interrupt (`TE_RAW_ISR`, ~0.5 KB more) is built but off.

## Launcher grid scroll with 24 entries (2026-10-17)

The grid with figOS's four entries barely scrolls, so for this measurement only the launcher reads a debug setting,
`dbg.grid` N, that adds N placeholder entries after Settings (`bin/figos-board set dbg.grid 20`; set back to 0 after,
as on a shipping board). Board: a product's firmware built on figOS (its app, Stopwatch, Timer, Settings + 20 placeholders: 8 rows), Wi-Fi up.
"Scroll": a finger dragged 280 px over 1.6 s, down and back (`drag 233 400 233 120 1.6`); "fling": six flings, 280 px
in 0.1 s, alternately up and down the whole grid. Numbers from `pwin` over each run (the rests between flings excluded
from the rate: frames are skipped there).

| | Before | After |
| --- | --- | --- |
| Scroll: drawing a frame | 46 ms (max 58) | 21–30 ms (max 40) |
| Scroll: frames every 2 / 3 refreshes | 0 % / 100 %: **19.8 fps**, present p50 51 ms | 50–80 % at 2: **24–27 fps**, present p50 34–51 ms, p95 49–58 |
| Fling: drawing a frame | 43 ms (max 53) | 27 ms (max 31–37) |
| Fling: frames in the same six flings | 33 | 77–82 |
| Fling: frames every 2 / 3 refreshes | 0 % / 100 %: **19.8 fps** (p50 51 ms, p95 64) | 49–80 % at 2: **24–27 fps** mean, **29.7 fps** p50 in the better run (p50 34 ms, p95 64) |

Where a fling frame's 43 ms went (timed in grid_draw on the board, 20-frame averages): the icons' glyphs scaled per
frame 21 ms, the circles 15–17 ms, the scroll indicator 8–10 ms, the EdgeButton 0–3 ms; the glyph cache was not the
cost (≤ 16 rasterisations when a size first appears, 0 after), nor the rim dimming (a colour multiply: free). Changes:

1. **Scroll indicator, 9 → 2 ms** (`shapes.c arc`): a short arc walked every row of its whole circle (466 rows, each
   with four circle-row solves and a sort) for the ~50 rows it covers. It now walks only the rows its sweep and caps
   reach. Same pixels (goldens bit-exact).
2. **Scaled glyphs, 21 → 9 ms** (`text.c text_layer_draw_scaled`): the source column and fraction of each destination
   column are worked out once per draw instead of per pixel, the columns whose two source columns are both inside the
   bitmap are blended without bounds checks, and empty source cells are skipped. Same pixels. It also draws only the
   rows inside `gfx_cov_clip` now.
3. **Pacing after a rest** (`os.c pace`): k kept the rate of the last motion across a rest. The launcher's rise (k = 3)
   left the grid's flings at every third refresh, and a 6–10-frame fling ended before ten fitting frames could bring
   k down. After six skipped frames (0.1 s at rest) k starts again at 2.
4. Tried and dropped: drawing each circle and its glyph in bands of 24 rows so the glyph blends over rows still in the
   cache: drawing went up, 27 → 31 ms (each band repeats the circle's and the glyph's setup). Kept but no measurable
   gain: the grid's circles clip to the round glass (`shape_clip_round`).

What's left is the circles (~14 ms for ~15 discs, ~90 ns a pixel: PSRAM write bandwidth, the "one full-screen layer"
ceiling above) and the glyphs (~9 ms). A frame's work is now ~29–30 ms and the send from its edge ~27 ms, both just
under two refreshes (33.6 ms), so the grid runs at 29.7 fps when nothing else contends and drops single frames to
19.8 when the network or a first-time glyph adds a few ms. More than that needs the scan-out compositing above (the
shell's screens drawn per band in internal RAM), not tuning.

## Open items

1. ~~**Internal RAM is 2.1 KB under the gate**~~ (met: see "Unchanged frames" above) (lowest ~28.7 KB vs 30 KB). New internal allocations: the GPIO ISR
   service for the TE pin (~400 B: a table for every pin), three binary semaphores (~270 B), the panel IO's mutex and
   SPI device, the console's larger command table, the slow-frame profiler's 64-byte string, the TE timer. Options:
   register the TE interrupt with `gpio_isr_register` instead of the ISR service (tried once: the board stopped
   answering right after that build, see 2, so it needs a careful retry); wake the sender and the loop with task
   notifications instead of semaphores; drop the profiler string.
2. **The board stopped answering over USB** after flashing the build with `gpio_isr_register`: the 2nd-stage
   bootloader log appeared, then nothing, and esptool can't connect. Likely cause (from reading the code): the raw handler
   cleared only GPIO 13's interrupt status, but the touch driver enables a falling-edge interrupt on GPIO 11 (touch
   INT); its first edge latched a status bit nobody cleared, core 1 re-entered the handler for ever, the interrupt
   watchdog reset the chip, and the USB port re-enumerated every cycle (only the bootloader log gets through). The
   source is back on the ISR service, which clears every pending bit (the last build that ran, plus two hardening
   fixes: the direct SPI waits are bounded, the send timer is stopped before re-arming). Recover: replug holding BOOT
   (download mode), then `bin/figos-board flash`.
3. Verify by eye that nothing tears and the direct-register pixel path draws correctly (the screenshot command reads
   the frame, not the glass).
4. A multi-hour soak of this build (refresh timing, direct SPI path) with Wi-Fi and audio in use.

## A screen's moving part (2026-10-18, Tilt Maze, API 1.9)

A frame is the bounding box of everything drawn this frame and the last, so a ball rolling over a maze sent the whole
maze every frame (~140k px, ~16 ms to send, plus the maze drawn again): 30 fps at best. A screen can now name its
moving part (`fig_screen_t.draw_moving`, `.moving_box`). Each frame the OS probes the frame without it (the hash only);
when that equals the last frame's, it draws the whole frame through a clip around the part's box now and last frame
(`gfx_frame_clip`: shapes, text, rows and the curved text honour it; a blit that can't is cleared back at `gfx_end`),
and `gfx_retain` sends only that box, the panel keeping the rest. The clip is on even pixels (the panel's windows).
`figos check` now compares every app scenario frame by frame with a full re-render (as `make test` does the OS's).

Board, figOS with an extra app compiled in, Tilt Maze level 1 with `imu inject circle 0.4 2.5` (the ball rolling all the time), 5 s windows:

| | |
| --- | --- |
| Rate | 59.5 frames drawn a second, every refresh (298 of 298 frames redrew only the moving part) |
| Present interval | mean 16.82 ms, sd 0.57, p95 18, max 19.4 |
| A frame's send | ~1k px, 0.4 ms |
| Loop | 8.0 ms: touch read ~2.1, apps' on_frame ~2.8 (an extra app compiled in), the still-frame probe 0.5, drawing 2.5, the ball's physics 0.1 |
| Internal RAM | free 37.5 KB, lowest 35.5 KB |

First board run, before two fixes: 37 fps, because the clear-back of unclipped writers took the bounding box of all of
them (TimeText at the top, the ball at the bottom: most of the frame); now the curved text clips itself and the
clear-back keeps up to eight separate boxes.

## Only what changed (2026-12-21)

The probe (Unchanged frames, above) now also says where a frame changed. Each drawing call gives a box round what it
draws (`gfx_op`) and its hash goes to the tiles that box touches, 16 × 16 over the panel; `gfx_damage` compares them with
the panel's tiles, and os.c `draw_damage` draws only the changed ones again, as up to three regions under
`gfx_frame_clip`. Over 60 % of the glass, or when something can't say where it draws, the whole frame is drawn as before.

- **A new drawing call**: `gfx_op` with a box that covers everything it may touch, its hash after that, then
  `if (gfx_op_skip()) return;`. A box that is too small leaves old pixels on the glass: `make test` compares every frame
  with a full render. A pass that sets the frame clip itself gives no tiles.
- **A clip inside a region**: intersect with the clip that is on and put that one back (nav.c `draw_rows`, pill.c
  `ink_draw`). `gfx_frame_clip_off` there would draw outside the region.
- **Boards that show whole buffers** (the watch): the buffers keep their pictures, and a frame starts by copying what the
  last one changed from the other buffer. `figos-host run --whole` plays such a board; `make test` runs every scenario
  with it too.

The simulator, figOS's 24 scenarios (8,223 frames drawn before), pixels sent and drawing time on the Mac, the probe included:

| | Before | After |
| --- | --- | --- |
| Pixels sent, all frames | 1,106 M | 752 M |
| The same, a board that shows whole buffers | 1,383 M | 936 M |
| Drawing, all frames | 1.43 s | 1.17 s |
| Pixels sent by frames that change under 5 % of the glass | 356 M | 50 M |

Not measured on a board or the watch. Full-screen motion (a page pushed, the launcher scrolled) changes most of the glass
and costs what it did: that is about three quarters of what is still sent.

### The watch's full frames (2026-12-22)

The watch's log of the day before (figOS with the row hashes): a page slide drew for 45 ms, waited for no buffer, and still
sent a frame only every 65 ms. The 16 ms between were the hash of every row pair before the post (650 KB of PSRAM read),
which only trimmed rows the damage tiles now leave out before drawing. It's gone. The text loops (gfx_cov_row,
layer_scaled_px) and blend_run do two channels a multiply and skip gaps four pixels at a time, with the same bytes out.

The emulator (instructions counted, no memory waits), the launcher scrolled: a frame drawn in 25.2 -> 21.8 ms, the median
between frames 47 -> 38 ms (the loop's own cap is 33); a full frame's send 27 -> 10 ms on the flashlight's pages. Not measured
on the watch.

Then the transitions and the lists. More than half of the watch's slow frames were an app opening or closing: the screen
under it copied from its picture (28 ms), then the app's fading black disc blended over it (6-14 ms). `gfx_snap_blit` now takes
the disc's alpha and writes each pixel once, at its final weight, and skips the picture's black. A list's rows near the edge are
dimmed, so their containers were blended with the black under them; `blend_run` stores that one colour over black, 4
pixels at a time. Shifting ready rows was dropped: only the middle one or two rows are drawn at full size.

The same emulator, frames over 40 ms aside from an opening's first (it draws the picture): opening and closing 2048, 52-57 ms
-> none, the mean 35 -> 26 ms; Settings scrolled, the mean 17 -> 13 ms, the slowest 34 -> 22. Not measured on the watch.

### The watch's small frames at 60 (2026-12-23)

The watch's loop ran every frame at 30 a second (boards/wp2/Makefile, `FRAME_HZ`): a bare 60 kept the CPU from the stock
firmware whenever a frame took longer than its period. Now the period halves while frames are small
(`fig__frame_period`, sys/os.c): the frame took under 8 ms of figOS's thread (the stock keeps half the CPU or more) and
the display was done with the one before inside 15 ms, two such frames in a row; the first that isn't one goes back to
30. Both numbers are measured each frame, so full-screen motion paces as before. The watch's console `fps` says how many
loop rounds ran at 60.

Not measured on the watch. The emulator's display takes a frame at once, so it can't say how long the stock composer
takes for a small area: if that is as long as for a whole frame (~33 ms), the rule never holds and nothing changes.

### The watch's Display Engine fills RGB888, no faster than the shapes' loop (2026-12-23)

The CMF Watch Pro 2's stock has a 2D blitter, the Display Engine (`de_acts`: fill, blit, blend of an A8 mask with a
colour, three layers, scaling), which its composer and LVGL use. The console's `detest [W [H [N]]]` (boards/wp2 board.c,
firmware/shell/src/de.rs) fills a rectangle inside a frame-wide RGB888 buffer in PSRAM through it, from figOS's thread.
On the watch, CPU at 187 MHz, each fill waited for (`poll`), no frame with the composer meanwhile:

| Rectangle | Engine, ms | A loop of byte stores, ms |
| --- | --- | --- |
| 32 × 32 | 0.04 | 0.06 |
| 200 × 60 | 0.21 | 0.85 |
| 466 × 100 | 0.77 | 2.60 |
| 300 × 300 | 1.50 | 6.12 |
| 466 × 466 | 3.50 | 11.95 |

The engine takes RGB888 as its target (bytes R, G, B, as figOS's frame), wrote every pixel and nothing outside the
rectangle, at about 16 ns a pixel and under 0.04 ms a call. But the shapes don't store bytes: `fill_rgb` (shapes.c)
stores 32-bit words, and the frame's clear is memset. The whole screen, 20 times each:

| | ms |
| --- | --- |
| the engine as the renderer would call it (an instance opened, the rows' cache synced, the fill waited for) | 3.70 |
| the shapes' loop | 3.30 |
| memset | 3.05 |

All three are bound by PSRAM, not by the CPU, so the engine has nothing to win on an opaque fill, and a smaller
rectangle only adds its call. Solid fills stay the loop's. Not measured: its fills while the composer sends a frame.

### Its blend is 3.5 to 7.6 times the loops' speed on large areas (2026-12-23)

The console's `deblend W H N` blends in place over grey, through the engine (blend, API word 7: open, cache sync, the
call, poll, close, all in the time) and through the renderer's own loops (`blend_run` for the colour, `gfx_cov_row`'s
loop for the masks), N times each. Colour FF8000; "alpha": the colour at 128, no mask; "text": an A8 mask 60 % empty,
the rest mostly full; "edges": an A8 mask that is a ramp (every pixel blended). ms a pass, engine / loop:

| Size | alpha | text | edges |
| --- | --- | --- | --- |
| 466 × 466 | 7.00 / 53.40 | 7.80 / 33.90 | 8.00 / 60.60 |
| 466 × 200 | 3.05 / 22.60 | 3.55 / 14.55 | 3.55 / 26.15 |
| 414 × 104 | 1.62 / 10.70 | 1.84 / 6.68 | 1.80 / 12.08 |
| 200 × 40 | 0.16 / 2.12 | 0.66 / 1.18 | 0.56 / 2.12 |
| 300 × 16 | 0.30 / 1.24 | 0.32 / 0.56 | 0.34 / 1.28 |
| 64 × 32 | 0.14 / 0.60 | 0.22 / 0.30 | 0.18 / 0.56 |

The engine: about 32 to 37 ns a pixel whatever the mask, and 0.1 to 0.2 ms a call. The loops: 246 ns a pixel for a
colour at an alpha, 280 for a mask of edges, 156 for the text-like one (they skip empty pixels). No call was refused.
The engine's pixels differ from the loops' by at most 2 levels of 255 (rounding), every row the same. Under about
24 × 24 and 120 × 8 the two are level (the clock's 1 ms over 50 passes can't part them).

So a blend is the CPU's cost, and the engine takes it for one rectangle a call. Routed so far: a cached text layer
drawn at its own size and uncut across, 3,000 px or more (`gfx_cov_rect` → `gfx_hw_cov`, the watch's `de_cov`): one
call a layer in place of its rows' loop. It is on at boot though not yet measured in real frames (the engine has only
been timed with the screen still, never while the composer sends a frame), so it has a guard: the setting `de.try`
counts the boots that used it and did not stay up 5 minutes, and after two it stays off (the console's `de on|off`;
`de` counts the layers, pixels and refusals). Off in safe mode. On the host the bench's 49,607 frames keep their hashes with the hook played by the loop
(`-DGFX_HW_COV_SELFTEST`; over 25,000 calls, about 5,900 px each). Not routed: translucent shapes, which the renderer
blends by spans and stores without blending over black, and scaled or turned text. The console's `spans` (the loops
timed by span length) says where the rest of a frame goes. The engine's pixels aren't the loops' (a rounding step), so
the host never runs it: goldens and the check against the full re-render stay the loops'.

### Where a scroll's CPU time goes, by the simulator's profile (2026-12-24)

No watch was in reach, so this is the simulator as a board that shows whole buffers (`run --whole`, the watch's
`gfx_trunc` dither on), sampled with macOS `sample` at 1 ms while a list is dragged up and down 150 times. Only the code
the watch also runs is counted (the simulator's panel, its semantics tree and its frame copies are left out). The Mac's
memory is fast: on the watch loops that read or write the whole frame weigh more than here.

| | Settings scrolled | Calendar's agenda scrolled |
| --- | --- | --- |
| `gfx__dither` (the pass over the frame at `gfx_end`) | 32 % | 32 % |
| `gfx_cov_row` (text at its size, and the rows of scaled text) | 13 % | 19 % |
| `layer_scaled_px` (text of the rows shrunk near the rim) | 10 % | 14 % |
| `gfx_hash_bytes` (the frame's hash) | 13 % | 1 % |
| `blend_run`, `fill_rgb` | 7 %, 7 % | 6 %, 4 % |
| round shapes (`circ_aa`, `arc`, `circ_row`) | 10 % | 9 % |

- **The hash was the icons'.** An icon's layer isn't a cached text layer, so `probe_layer` hashed all its bytes at every
  draw, in the probe and in the drawing. It is known by its id and size now (`text__layer_known`): 175 of 1,323 samples
  -> none. The bench's 49,607 frame hashes are unchanged.
- **The dither rewrites four pixels of ten.** Of the 4-pixel groups it visits in these scrolls 22 to 31 % are black
  (read and skipped), 30 to 41 % already stand on the panel's levels (read and compared), 37 to 43 % are written again:
  the dimmed rows' containers and an app's own colours are flat colours off the panel's levels. Not changed yet.
- **Nothing else is one large cost.** The rest is the whole glass drawn again at every frame of a scroll: text, shapes
  and fills each take a tenth or two. A scroll gets several times faster only by not drawing again what only moved.

## Notes dictation: release → words in the note (2026-10-20)

Dictating into a note felt close to a minute on the device. Measured from the moment the mic is let go to
`note/dictated` received (the device's own log line, `note/dictated dN (live|file): X ms after release`).

**Before** (board log, 2026-10-20, a 10.2 s phrase, the durable file path, the old host):

```
I (451211) notes: note/dictate d8 into n6ad712ef1: 10.2 s
W (453154) link-net: a record didn't go out: closing
I (453158) link: Notes host: protocol error
I (460369) link: Notes host: timed out
I (465831) link: Notes host: not reachable
I (470811) link-net: session up: TCP connect to HELLO in 348 ms (IK handshake 126.5 ms of it)
I (473596) notes: note/dictated d8: "Okay. Just testing to see if we can really replace this text."
```

22.4 s, made of: a 4 KB file chunk met a full TCP send buffer and `write_all` gave up after 0.5 s of EAGAIN and closed
the session; the reconnect took 17.6 s (backoff 1 s, a 5 s handshake timeout against a host busy transcribing, then
"not reachable" and backoff again); the file went again and was transcribed. Power save was not the cause: the board
runs `WIFI_PS_NONE` already (core/net.c; the log's `wifi:pm start, type: 0`), so there was nothing to switch off.

**What changed (device side; the host's half is in link/examples/notes)**

- `link_net.c`: each session has its own output buffer (two whole records). The protocol's sealed records go into it
  in order and TCP takes what it can (non-blocking); the rest goes when the socket is writable. A full send buffer is
  backpressure, never a reason to close: frames from the frame loop wait in the session's own backlog (12) until there's
  room for a whole record, and `link_net_room()` shrinks so durable sending and live messages (`fig_link_send` NOW now
  returns `FIG_ERR_BUSY`) pace themselves. A backlog TCP takes nothing of for 25 s closes the session. Log:
  `TCP's send buffer was full for N ms (up to B bytes waited here): sent, no drop`.
- `link.c`: a session that was up more than 5 s and drops while wanted (the app in front, durable messages, a request
  in flight) is dialled again at once (the cached address, 1.5 s to connect) instead of after the backoff. The handshake
  timeout is 3 s (it takes about 0.3 s on the LAN).
- Notes: when the host says `notes.dictate.live` and is connected, the clip goes as live `note/dictate/audio` messages
  (≤ 3,900 bytes of the ADPCM WAV each, paced by `FIG_ERR_BUSY`), then `REQ note/dictate/live` (8 s, plus 1 s per 8 s
  of audio). Any failure (a send, the timeout, an error reply) sends the durable `note/dictate` file instead; the host
  answers a file for an already-answered dictation from memory. `sel` (the selected words being replaced, ≤ 200 bytes)
  goes in both.
- Testing aids: the board's console `mic inject [off]` makes every recording the built-in phrase ("Call the plumber on
  Thursday at five.", 3.0 s, `assets/test/dictation.pcm`, 96 KB of flash); the simulator's `FIGOS_SIM_LINK_RATE=40000`
  makes its sessions' sends see EAGAIN past that many bytes a second (the Mac's loopback never fills a buffer).

**After, on the board** (figOS with an extra app compiled in + this change, Wi-Fi to the Mac, the Notes host of 2026-10-20
with Apple Intelligence clean-up; `mic inject`, the 3.0 s phrase, 24,380 bytes): ten dictations in a row, release →
`note/dictated`: **742, 457, 273, 407, 340, 375, 543, 342, 511, 294 ms** (median 391 ms, worst 742 ms, the first after
boot). No session drop, no "send buffer full" line (24 KB fits lwIP's 32 KB send buffer). Internal RAM lowest 33.0 KB.

```
I (78298) audio: mic inject: the recording is the built-in phrase (3.0 s)
I (78325) notes: note/dictate d11 into n6ad710a61: 3.0 s, 24380 bytes, live
I (78562) notes: note/dictated d11 (live): 273 ms after release: "call the plumber on Thursday at 5"
```

What this doesn't cover: the board's own microphone (the phrase is injected after the recording stops; voice activity
and encoding run as usual), and a drop on the board (the host wasn't stopped for it). Both were done in the simulator:

**In the simulator** (`figos sim notes --link`, `FIGOS_SIM_MIC_WAV`, a second host as the README says: app id
`dev.figos.example.notes.test`, port 52300, Whisper 50072, the rules cleaner):

| Case | release → note/dictated |
| --- | --- |
| live, 3.0 s, loopback | 306, 208, 243, 211 ms (one 1,652 ms: the host's clean-up took 1.45 s) |
| live, 3.0 s, `FIGOS_SIM_LINK_RATE=40000` (send buffer full for ~535 ms each) | 759, 754, 765, 760, 786, 765 ms |
| live, 24.7 s (200 KB), 40 KB/s | 5,311 and 5,283 ms (5 s of it the transfer; full for 5 s, no drop) |
| live, host killed right after release | the request ended with the session (1 ms), the file queued; redialled at once ("not reachable" 3.1 s later, then backoff); host started again: file sent, `note/dictated d25 (file)` |
