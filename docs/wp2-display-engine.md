# CMF Watch Pro 2: the Display Engine, what it gives figOS's renderer, and where the watch's time and memory go

Findings of 2026-12-23 and 24, from the work to make figOS faster on this watch (`boards/wp2`). Firmware JX402 `1.0.0.73`,
`app.bin` (base `0x10000000`). The measurements with dates are in design/os/performance.md ("The watch's small frames
at 60" and the two sections after it); this file is the whole picture: the hardware, how to call it, what was measured,
what is in figOS now, how to measure on a watch, and what is still open.

Confidence: **watch** = run on a watch, **code** = read in the firmware or the vendor's source, **guess** = not checked.

## In short

| Question | Answer | Confidence |
|---|---|---|
| Is there graphics hardware? | Yes: a 2D blitter, the Display Engine (`de_acts`), and a VeriSilicon VG-Lite GPU | code |
| Can figOS's thread use the engine on its own RGB888 frame? | Yes: fill and blend work in place, bytes R, G, B as figOS's | watch |
| Opaque fills through it | No gain: 3.70 ms a whole screen against 3.30 for figOS's loop and 3.05 for `memset` | watch |
| Blends through it | 3.5 to 7.6 times the loops' speed on large areas, level under about 24 × 24 px | watch |
| Does that make scrolls several times faster? | No: text at its own size, what the engine can take, is 6 to 8 % of a scroll's CPU time | host |
| Where a scroll's time goes | A third in the dither's pass over the frame; the rest is the whole glass drawn again each frame, no part over a fifth | host |
| What would make a scroll several times faster | Not drawing again what only moved. The lists' look prevents it today: a decision, below | code |
| In figOS now | Cached text layers of an even width, 3,000 px or more, go through it, on at boot behind a guard | code, host |
| The engine in real frames (while the composer sends one) | Not measured | — |

## The hardware

- SoC Actions ATS3089C ("Leopard"), Cortex-M33. The console's `diag` reported the CPU at 187 MHz during the
  measurements (watch).
- Display Engine `de_acts`: fill, blit, blend of an A8 mask with a colour, compose of up to three layers, scaling and
  rotation, a colour table. The stock's composer and its LVGL both use it, each with its own instance (code).
- VG-Lite GPU, registers at `0x40070000`. Not tried. The vendor's `libvg_lite.a` is hard-float and a different version
  from the stock's build of it (code).
- Hardware JPEG. Not tried.
- The vendor's SDK is public: `github.com/lvgl/lv_port_actions_technology`, commit
  `26f51e584940d5b141cd1d09d2629d69b595f579` (the one `cmf-watch-utils/emulator/build.py` pins). Under
  `action_technology_sdk/`: `bootloader/drivers/display/engine/private/de_leopard.c` (the driver),
  `bootloader/include/drivers/display/display_engine.h`, `bootloader/framework/dma2d/dma2d_hal.c`,
  `bootloader/framework/display/composer/display_composer.c`. The functions below were checked against the watch's
  binary by disassembly.
- The emulator (`cmf-watch-utils/emulator/hw/ats3089c.c`) models only what the stock UI uses of the engine and the GPU,
  and its display takes a frame at once: engine drawing and composer timing need a watch.

## The engine as the stock exposes it

A Zephyr `struct device` at `0x101DF060`: `{ name, config, api (+8), state, data (+16) }`. Its API table is at
`0x101F6D9C`, one word a function:

| Word | Function | Address |
|---|---|---|
| 0 | control | |
| 1 | open `(dev, flags) → instance` | `0x1010B3A9` |
| 2 | close `(dev, instance)` | `0x101BFDCD` |
| 3 | get_capabilities | `0x1010B205` |
| 4 | register_callback | |
| 5 | fill | `0x2FFB3691` (RAM) |
| 6 | blit | |
| 7 | blend | `0x2FFB35F1` (RAM) |
| 8 | transform | |
| 9 | compose | |
| 10 | set_clut | |
| 11 | poll `(dev, instance, timeout_ms)` | `0x101BFDBB` |

The RAM functions are copied from flash: flash address = RAM address − `0x1FD5EF82` (fill at `0x1025470E`).

- **Capabilities** (watch): output formats `0xA9` = RGB_888, ARGB_8888, BGR_565, XRGB_8888; input formats `0x003FFFE9`;
  at most 512 × 512, pitch 4095.
- **Formats**: `PIXEL_FORMAT_RGB_888 = BIT(0)`, `A8 = BIT(16)`. A colour is ARGB in one word (blue the low byte). On an
  RGB_888 target `0xFF112233` is stored as bytes `11 22 33`, which is figOS's frame's order (watch).
- **A buffer** (`display_buffer_t`): `buf_size` +0, `pixel_format` +4, `pitch` +8, `width` +12, `height` (u16) +16,
  `px_ofs` (u8) +20, `addr` +24.
- **Its state** (the device's data): open count +0, `display_sync_en` +9, `op_mode` +10, a mutex +0x4C.
- **fill** `(dev, instance, dest, colour)`.
- **blend** `(dev, instance, dest, fg, fg_color, bg, bg_color)`. Background and target may be the same buffer (in place).
  `fg` NULL: a plane of `fg_color`, its alpha the colour's. `fg` an A8 buffer: each pixel is `fg_color`'s colour, its
  alpha the mask's times `fg_color`'s. A layer whose frame isn't its buffer's size is scaled.
- **Alignment** (the vendor's driver): a 16-bit buffer needs an even address and pitch, a 32-bit one multiples of 4;
  8-bit and 24-bit ones have no rule. A pitch that isn't the width runs in "stride" mode. On the watch only masks whose
  pitch is their width were run.
- **PSRAM and the CPU's cache**: the engine reads and writes PSRAM past the CPU's cache. Before a call, flush and
  invalidate the rows it touches, the mask's too (`wp2_core::load::sync_psram`); nothing else may read them until
  `poll` returns. A whole frame's sync took under 1 ms (watch).
- The stock's wake lock that keeps the panel on: `0x101B59A9(0x105)`.

figOS's calls are in `boards/wp2/firmware/shell/src/de.rs`: `wp2_de_fill` (the probe), `wp2_de_rect`, `wp2_de_blend`.
Each opens an instance, syncs the cache, calls, polls up to 500 ms and closes. A poll that times out turns the engine
off for the rest of the boot.

## Measured on the watch

Each pass waited for (`poll`), the screen still, so the composer sent no frame meanwhile. No call was refused.

**Fills** (`detest`), ms a rectangle: the engine 0.04 / 0.21 / 0.77 / 1.50 / 3.50 for 32 × 32 / 200 × 60 / 466 × 100 /
300 × 300 / 466 × 466, about 16 ns a pixel and under 0.04 ms a call. Every pixel right, nothing outside the rectangle.
Against a loop of byte stores that is 3.5 to 4 times faster, but figOS doesn't store bytes: for the whole screen the
engine's call took 3.70 ms, figOS's `fill_rgb` 3.30 and `memset` 3.05. All three are bound by PSRAM. Fills stay the
loop's.

**Blends** (`deblend`), in place over grey, colour FF8000, ms a pass, engine / figOS's loop (`blend_run` for the colour,
`gfx_cov_row`'s loop for the masks). "alpha": the colour at 128, no mask. "text": an A8 mask 60 % empty, the rest mostly
full. "edges": an A8 mask that is a ramp.

| Size | alpha | text | edges |
|---|---|---|---|
| 466 × 466 | 7.00 / 53.40 | 7.80 / 33.90 | 8.00 / 60.60 |
| 466 × 200 | 3.05 / 22.60 | 3.55 / 14.55 | 3.55 / 26.15 |
| 414 × 104 | 1.62 / 10.70 | 1.84 / 6.68 | 1.80 / 12.08 |
| 200 × 40 | 0.16 / 2.12 | 0.66 / 1.18 | 0.56 / 2.12 |
| 300 × 16 | 0.30 / 1.24 | 0.32 / 0.56 | 0.34 / 1.28 |
| 64 × 32 | 0.14 / 0.60 | 0.22 / 0.30 | 0.18 / 0.56 |

The engine: 32 to 37 ns a pixel whatever the mask, 0.1 to 0.2 ms a call. The loops: 246 ns a pixel for a colour at an
alpha, 280 for a ramp, 156 for the text-like mask. The engine's pixels differ from the loops' by at most 2 levels of
255. Under about 24 × 24 and 120 × 8 the two are level.

Two things keep this from being a frame's speed-up as it stands:

- `blend_run` doesn't blend over black, it stores (four black pixels at a time), and most of the UI is on black. The
  246 ns is over grey.
- The renderer blends by spans (a shape's rows, a glyph's rows), the engine by rectangles.

## In figOS now

- **Text layers through the engine** (`gfx_cov_rect` → `gfx_hw_cov`, core/gfx.c; `de_cov`, boards/wp2/board.c): a cached
  text layer drawn at its own size, uncut across, 3,000 px or more (`GFX_HW_COV_MIN`), is one blend. Anything else, and
  any call the engine refuses, is the rows' loop as before. Scaled or turned text and single glyphs don't go through it.
- **Only even widths, the mask's address a multiple of 4** (`de_cov`): what `deblend` ran. 68 of 103 layers that size
  in a scroll of Calendar's agenda have an odd width (337, 223, 271, 243, 275 px) (host), so most text is still the
  loop's until `deblend` runs odd widths on a watch.
- **Not the engine's: the top bar's label blinking with letters missing** (a person's report on the watch, 2026-12-23;
  the simulator's label is the same in every frame). Curved text rasterises each glyph with stb_truetype on text.c's
  88 KB scratch, and nothing reset the scratch for it: once full, every outline and edge list came from the heap, which
  the watch shares with the installed apps, and a glyph that got no memory was kept blank (code). The icons did the same
  (`ui/icons.c`), and a still screen kept the hole. Now curved glyphs and icons live in text.c's glyph cache and are
  made on its scratch, both taken once at start, so a full heap can't blank them (`sys-test`). Not confirmed on a watch.
- **Its guard.** It is on at boot without having been measured in real frames. The setting `de.try` counts the boots
  that used the engine and did not stay up 5 minutes; after two it stays off until the console's `de on`. Off in safe
  mode. What the guard doesn't catch: text drawn wrong without a crash.
- **The host never runs it** (its pixels aren't the loops'), so goldens and the check against the full re-render stay
  the loops'. `-DGFX_HW_COV_SELFTEST` plays the hook with the loop: the bench's 49,607 frames keep their hashes, the
  hook called over 25,000 times, about 5,900 px a call.
- **Small frames at 60** (`fig__frame_period`, sys/os.c): the watch's loop runs at 30 a second and doubles while frames
  are small (under 8 ms of figOS's thread, the display done with the one before inside 15 ms, twice in a row). On the
  watch 282 loop rounds ran at 60 during a run of app opens and closes (watch); how it looks was not judged.
- **Solid fills through the engine** were written, measured and taken out.

The watch's console, for this work:

| Command | |
|---|---|
| `detest [W [H [N]]]` | the engine's fill against a byte loop, figOS's loop and `memset` |
| `deblend [W [H [N]]]` | the engine's blend against figOS's loops, and the worst difference in a pixel |
| `de`, `de on`, `de off` | the layers, pixels and refusals since the last `de`; the switch |
| `spans on`, a motion, `spans` | the time in the fill, blend, mask and image loops by span length (≤ 8, ≤ 32, ≤ 128, ≤ 300, more), against the frame loop's work. Temporary, `-DFIG_SPAN_PROF` in boards/wp2/Makefile; turns the core's cycle counter on |
| `fps` twice | the frames sent between the two, the loop rounds at 60, `@SEND` (the composer's times), `@WORK` (ms of figOS's work a frame sent) |
| `awake S` | the panel kept on for S seconds (900 at most), for a measurement with nobody at the watch |
| `diag` | how the last run ended, the CPU's clock, the stock's free memory |

## Measuring on a watch from a computer

- Build `boards/wp2/firmware/build --ota`, send `target/fw-wp2.bin` with cmf-watch-utils' `tools/ota_client.py` (about
  2.5 MB, 3 minutes, the watch restarts). When the watch refuses the update session, `tools/cmf_watch.py pair` first;
  the phone's app must then bind again.
- **A console session that binds unloads figOS.** `wasm.py console` (wp2apps `with_watch`) resumes a cached session
  key; after any restart of the watch that key is stale, so it binds again, and the stock opens its "Paired" popup over
  figOS's view. figOS is unloaded (the stub answers running slot `0xFF`, "no ABI 1.1 app runs") until someone presses
  a key on the watch. It looked like figOS dying a minute after every update. The way round is a session on the
  stub's own key, `link.Session().open_channel(gatt)` in place of `handshake`: no bind, no popup, console lines and
  `AT` commands work on it. With figOS already unloaded: `AT REBOOT` on such a session, 45 s, then the console.
- macOS keeps the watch's connection after a session, and the next one doesn't find it: turn the computer's Bluetooth
  off and on. The watch doesn't advertise while the phone holds it.
- The tools print the pairing secret, the session key and the watch's serial number: never copy their output into a
  log, an issue or a commit.

## Not measured

- The engine while the composer sends a frame: every timing above is with the screen still.
- `spans` on real motion: where a scroll's or a transition's frame goes. The firmware has it; the watch was out of
  reach when it was built.
- What the text layers' route saves in a real frame, and whether text looks right through it.
- The engine's blend with an odd width, an odd mask pitch, or a mask that doesn't start at an allocation: `deblend 337
  105` is the first (its mask rows are the same, so a wrong pitch shows as rows that differ from the first).
- One `fps` window over eight app opens and closes read 312 frames in 46.8 s and 119 ms of work a frame sent. The
  window includes the pauses between commands, and what the 119 ms holds was not taken apart: no conclusion from it.

## Where a scroll's time goes, and the decision it leaves

The simulator's profile of 2026-12-24 (design/os/performance.md, "Where a scroll's CPU time goes"; the table and how it
was taken are there). In short, of the code the watch also runs, Settings and Calendar's agenda scrolled:

- `gfx__dither`, 32 %: the pass at `gfx_end` that puts every pixel on the panel's levels. It rewrites 37 to 43 % of the
  pixels it visits, because the dimmed rows' containers and apps' own colours are flat colours off those levels.
- Text 23 to 33 % (at its own size 6 to 8 %, by the callers of `gfx_cov_row`; the rest is the shrunk rows'), round shapes about 10 %, fills and blends 10
  to 14 %.
- The frame's hash was 13 % in Settings: every icon hashed by its bytes at every draw. Fixed (an icon is known by its id
  and size), same frames.

So no loop is the cost: the cost is that every frame of a scroll draws the whole glass. The stock is fast on the same
hardware because it moves ready pictures (code). figOS's lists can't as they look now: a row shrinks and dims as it
nears the edge, and that zone is 35 to 60 % of the list's height at each end (`ui/scaling_list.c`, Wear's
`min_trans_h`…`max_trans_h`), so nearly every row is another picture at every frame.

**The decision, not taken** (asked 2026-12-24; the owner will decide later):

1. Lists on the watch without the rows' shrinking: full size, cut by the glass at the edge. A scroll's frame is then
   the last one moved and the strip that came in. Guess: 3 to 5 times less work a frame. The lists stop looking like
   Wear's, and text may be cut at the very edge.
2. The shrinking kept to a narrow band at each end (say 15 % of the height); the middle moves. Guess: 1.5 to 2 times.
3. The look kept. Then what is left is smaller: a cheaper dither (flat fills written on the panel's levels in the first
   place, the pass kept to what was blended) and the engine for text once odd widths are run on a watch.

1 and 2 can be checked for pixels on a computer (the simulator compares each frame with a full re-render). Their speed
needs a watch.

## Not tried, in the order worth trying

1. **Transitions as one engine call.** The renderer already keeps a screen's picture and draws it scaled and faded
   (`gfx_snap_blit`), in software. The engine scales and composes layers. A transition's frame would be a call, not a
   redraw.
2. **A list's scroll as a blit.** Move what is drawn and draw only the strip that came in. With the lists' look as it
   is almost no row keeps its shape (the section above): it needs the decision there.
3. **Translucent shapes**: merge equal spans of following rows into a rectangle and blend it once. Worth it only where
   the picture under them isn't black; `spans` says how often that is.
4. **Scaled text**: its rows into a mask, then one blend.
5. **VG-Lite.** The largest piece of work: the stock's library is another version than the vendor's.

## Memory, as far as it was looked at

Nothing here was measured apart from the first line; the console's `mem` gives the heap's totals.

- figOS takes one arena of 2,560 to 2,944 KB from the heap it shares with the stock (`take_arena`, shell/src/main.rs).
  The stock then had 1,598 KB free, 1,089 at its lowest since boot (`diag`, watch). At 0 the watch resets.
- The largest users, by the code: two whole RGB888 frames, 651 KB each (core/gfx.c, `fbs`); a screen's picture for
  transitions, 434 KB, allocated at the first one; the text layers' cache, up to 256 KB (`TEXT_LAYER_BUDGET`); an
  installed app's memory, up to 256 KB each; the glyph cache, 384 KB of pictures, a 48 KB
  table and an 88 KB scratch, for text, curved text and icons (core/text.c). Until 2026-12-27 the last two were blocks
  of their own on the heap, up to 120 KB and 60 KB in the host's scenarios, and the table had a spare of 48 KB.
- The first thing to check: the stock's surface has two buffers of its own. If figOS draws into its own frames and
  copies, one or both of them (0.65 to 1.3 MB) could go.
- Smaller: free the transition's picture after the transition (an allocation of 434 KB a transition); smaller text
  caches (text rasterised again more often).
