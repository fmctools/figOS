# Installable, sandboxed apps: phase 1

The plan: apps installed from a computer into flash, each in a WebAssembly sandbox, so a bad app
closes and the device keeps running. This file has the benchmark that picked the runtime's mode, the design as built,
what was tested and where, and what is left.

## The decision

**WAMR 2.4.5 (Bytecode Alliance wasm-micro-runtime), fast interpreter, bounds checks in software, instruction metering,
everything an app owns in PSRAM.** It costs the firmware 103 KB of flash and 1.6 KB of internal RAM (statics), and an
app that runs about 86 KB of PSRAM. A frame of a small app that draws through 75 host calls is about 55,000
instructions (QEMU): about a quarter of a millisecond at 240 MHz if every instruction took a cycle; on the board a
callback that runs nothing but WebAssembly does about 6 million instructions a second (below, "On the board"). AOT is out for phase 1: it is faster but runs native code made off the device, which is
no sandbox until modules are signed.

## The benchmark

`tools/wasm/bench/`: one small app (`bench_app.c`) built twice, to wasm32 with wasi-sdk 34 and natively, and run by the
same harness (`bench.c`) under WAMR and directly. A frame is the app's `step` and `draw`, as the OS calls them: a dial of
60 ticks, an arc, a numeral, six rows (a pill and a label each), an icon, a spring: **75 host calls**. The host calls do
the same little work on both sides (a checksum), so the difference is the interpreter and the call boundary; the drawing
itself costs the same for a native and an installed app, and the simulator's cost model already counts it. `kernel(2000)`
is computation alone (a hash and an insertion sort), for the interpreter's speed.

Where it ran:

- **The ESP32-S3, in Espressif's QEMU** (`idf_tools.py install qemu-xtensa`; `tools/wasm/bench/idf/qemu.sh`), from a
  normal ESP-IDF 5.5.2 build for the S3 with octal PSRAM. With `-icount shift=2` each instruction takes 4 ns of the
  machine's time, so the "cycles" the firmware reads are **instructions executed** (IPC 1). The board is slower than
  that (the flash and PSRAM caches, PSRAM's latency): its own numbers are under "On the board" below. The RAM figures are the
  firmware's own (`heap_caps_get_free_size` by pool, and every byte the runtime asked its allocator for): those are the
  board's.
- **The Mac** (`make run` in tools/wasm/bench): for the simulator's sake.
- **The board's build** of figOS with the runtime in it (`idf.py build`, then `idf.py size`, `size-components`), against
  the same tree without it: flash and static RAM. Nothing was flashed.

### Per mode (QEMU, ESP32-S3)

| | Classic interpreter | **Fast interpreter** | AOT (Xtensa, wamrc) |
| --- | --- | --- | --- |
| Runtime's flash (libwamr) | 60.3 KB code, 1.1 KB rodata | **67.8 KB code** | 91.8 KB code (with the interpreter) |
| Runtime's internal RAM (static) | 72 B | **1,104 B** (fast-interp's handler table, 1,052 B, is `.data`) | 2,112 B |
| Internal RAM at run time | +112 B once (the runtime's lock) | **+112 B once** | +112 B once |
| PSRAM, module loaded (2.7 KB module, its copy included) | 4.5 KB | **8.9 KB** (its pre-decoded code) | 20 KB (6.6 KB AOT file) |
| PSRAM, instantiated (one 64 KB page of linear memory) | 73 KB | **77.5 KB** | 88.5 KB |
| PSRAM, with its exec env (8 KB operand stack) | 83 KB | **86 KB** | 97 KB |
| A frame, 75 host calls (instructions) | 83,693 avg, 63,469 best | **55,496 avg, 45,376 best** | crashed (below) |
| The same frame, native C | 1,659 | 1,659 | |
| Ratio, frame | 50× | **33×** | |
| Ratio, computation (kernel) | 68× | **36×** | |
| Native stack used by a call | under 2 KB (the frame loop has 16 KB, internal) | **under 2 KB** | |

On the Mac (fast, an Apple M-series core): a frame 13–15 µs, the kernel 12–14 ms (17–20× native); classic 17 µs.

**AOT.** wamrc 2.4.5 built against Espressif's LLVM fork (xtensa_release_18.1.2) compiles the module for
`--target=xtensa --cpu=esp32s3` (6.6 KB). Loading it first faulted at 0x3a04…: WAMR's ESP-IDF port maps PSRAM code to
the instruction bus at `SOC_IROM_LOW - SOC_IROM_HIGH`, 32 MB below the data bus, which is wrong on the S3; with the S3's
offset (`SOC_IROM_LOW - SOC_DROM_LOW`, `components/wamr/port/espidf_memmap.c`) it loads and instantiates, then crashes
in the module's first function (LoadProhibited) in QEMU. Not chased further: QEMU or WAMR, AOT runs machine code made
on a computer, so an AOT module from anyone can do anything; it needs signing (phase 2) before it can be offered.

**Why fast-interp:** 1.5× the classic interpreter's speed on a frame and 1.9× on computation, for 7.4 KB of flash, 1 KB
of internal RAM and 4 KB more PSRAM per running app. The 1 KB is the only cost in the scarce pool, and it can come back
(below).

### figOS's firmware with installed apps (the board's build, Waveshare 1.75C)

| | Without | With | Difference |
| --- | --- | --- | --- |
| Image | 3,756,887 B | 3,862,111 B | **+105,224 B** (the firmware slot is 6 MiB: 2.2 MiB left) |
| Flash code | 1,344,444 B | 1,436,028 B | +91.6 KB (WAMR 68.6 KB, the rest the glue and the libc it pulls) |
| Flash data | 2,280,296 B | 2,292,880 B | +12.6 KB |
| DIRAM `.data` | 27,048 B | 28,104 B | +1,056 B (fast-interp's handler table) |
| DIRAM `.bss` | 38,256 B | 38,768 B | +512 B (32 app slots in os.c, the launcher's and Settings' rows, the glue) |

Both built from the same commit with the same sdkconfig, in a separate worktree.

**Internal RAM, the constraint.** About 30 KB is free with Wi-Fi up; the floor is FIG_INTERNAL_FLOOR. Installed apps
take 1.6 KB of statics and 112 B at run time, whatever runs: nothing per app. Every per-app structure (the module, its
pre-decoded code, its linear memory, its operand stack, the runtime's tables, the slot with its trampolines' screen and
app records, the transfer buffer, a transaction's chunks) is PSRAM, by WAMR's allocator (`Alloc_With_Allocator` →
`heap_caps_malloc(…, MALLOC_CAP_SPIRAM)`) and its `os_mmap` (PSRAM on the S3 with `WASM_MEM_DUAL_BUS_MIRROR`). The
interpreter runs on the frame loop's stack (internal, 16 KB) and uses under 2 KB of it.

### On the board (2026-11-09, Waveshare 1.75C running a firmware larger than the reference one, Wi-Fi up, figOS of 2026-11-09 with the timing below)

Measured with `app stats ID` (each callback's calls and time, kept in the app's slot in PSRAM; the console prints and
clears them) and the frame loop's own 5-second log lines.

| | Measured |
| --- | --- |
| Internal RAM, Tally loaded at boot and running, an extra app compiled in, polling its server over Wi-Fi | 25.5–25.9 KB free; **lowest since boot 23,795 B**; later boots with no app installed: 23,783–24,511 lowest. No difference an installed app makes shows above the boot-to-boot spread |
| PSRAM free with Tally running | 2,121–2,166 KB |
| Tally's `draw()` | 661–1,588 µs average a call (the toolkit's drawing inside its host calls included), 25 ms at most (the first, with the glyph cache cold); called once per band of a frame |
| A frame with Tally changing (its arc and numeral, 195k px damaged) | **22.6–26.0 ms drawing** (max 32 ms), 3 frames drawn a second while tapping, 0 when still (the loop skips) |
| `enter()`, `start()`, `edge_tap()` | 83 µs, 181 µs, 782–949 µs (a store write) |
| A trap (Crash: a write outside, a bad pointer to `log`) | 59–61 µs to the trap, then the notification on the next frame |
| **10 million instructions** (Crash's loop: no host call, so the 250 ms check never runs) | **1.66 s** (1,663,020 µs): about 6 M instructions a second |

The last line matters: the 250 ms limit is checked only at host calls, so a loop that makes none runs to the
instruction budget, which on the board is 1.66 s of a frozen screen (the device kept running, no watchdog,
Wi-Fi stayed up). 250 ms on the board is about 1.5 million instructions, so FIG_BUDGET_OPS is now 1.5 M
(2026-11-09) and the two limits agree. Phase 2 has the wall-clock check inside long computations.

## The design

### An installed app

A WebAssembly module built against `tools/wasm/figos_app.h` (ABI 1). Its manifest is a custom section `figos_app`
(`FIG_APP(id, name, seed, icon)`), read at install without running anything: an id (a-z 0-9 _ -, at most 15), a name,
a seed colour, an icon from a stable list. Its artwork, as the built-in apps' (`FIG_ICON("NAME.icon")`, made by
`tools/gen-app-icons.py NAME --svg S --out NAME.icon`; 10–20 KB), is a second section, `figos_icon`, copied to PSRAM at
install and boot; without it, or when it's damaged, the icon is the glyph. In the OS it is an ordinary `fig_app_t` in the app list (the launcher,
Settings › Apps, `open ID`), with one screen. Its callbacks are exports, each optional: `start`, `enter`, `step`, `draw`,
`tap`, `press`, `drag`, `top_press`, `frame`, `edge_tap`. Each slot (32) has a set of trampolines, so a `fig_screen_t` and
a `fig_app_t` call into the right instance without a context pointer.

An app that exports `face_draw` is a watch face too, offered in the face picker (design/os/face-model.md §9; added
2026-12-22 with the imports `clock_24h` and `battery`; an older figOS never offers it, and refuses an app that uses those imports). One with
`face_draw` and no `draw` is a face only: it has no `on_open`, so the launcher leaves it out (Settings › Apps has it).
Its `face_aod` export draws the always-on display, once a minute (face-model.md §9); a figOS without it ignores the export.

An app that exports `tile_draw` has a tile, a page right of the face, drawn in the OS's tile layout (added 2026-12-27; an older
figOS ignores the export). `fig_edge_button` called in it is the tile's button, `tile_tap` its tap. The manifest keeps it as
a bit beside the background flag, so an older figOS still reads the record. A trap in either closes the app as any other does,
and the page says so until an update or a restart. Neither may start a sensor, ask for a permission or ask the phone.

Its imports (module `figos`) are a subset of the `fig_` API: drawing (`fill_rrect`, `fill_circle`, `arc`, `line`, `text`
in a type role and alignment, `text_width`, `icon`, the EdgeButton), colours as theme roles (`FIG_RGB` for a colour that's the user's content: a calendar's), the screen
(`display_size`, `keep_on`, `close`), time (`now`, `clock`, `wake_at`), `log`, the store (`store_get`, `store_put`,
`store_delete`, per app, the same quota and power-cut guarantees as `fig_store`), settings (`setting_get`,
`setting_set`) and the lights round the edge (`leds_count`, `leds_angle`, `leds_begin`, `leds_point`, `leds_arc`,
`leds_release`: design/os/leds.md; added 2026-11-10, still ABI 1, as a module that doesn't import them is unchanged; so
everything figos_app.h marks 2026-12-22: the top bar's menu, the crown, sounds, notifications, the faces, the tilt; and its last group: a list (`list`), wrapped text (`text_box`), the phone's services). An install is refused when the module imports anything else, or something by the wrong signature.

`health_today` returns the day's health records after the user allows health access. The original buffer contains heart
rate, SpO2 and stress by hour. A buffer sized to `FIG_HEALTH_INTS` also contains steps, distance, exercise minutes and
stand hours, their goals, and each activity measure by hour. These activity fields were appended, so apps built with
the earlier shorter buffer continue to receive the original records.

The phone's services (`phone_send`, `phone_recv`) are FMC Companion's mini-app RPC (its docs/miniapp-rpc.md: the calendar,
reminders, web requests …), answered by the phone app, which asks the user per app. The OS passes on what starts with
`R1Q` alone, from the app on the screen alone, and right before it says which app that is (`R1I`, its id), so no app can
ask as another. Replies wait in one queue (32 messages, PSRAM, allocated at the first request) for the app that asked
last. Only the CMF Watch Pro 2 has the way there (`board_phone_rpc`); elsewhere `phone_send` says `FIG_ERR_UNSUPPORTED`.

An app that exports `frame` is loaded at boot and stays (it has background work); one with `start` alone is loaded at
boot, runs it and is unloaded at once, so apps' memory at boot doesn't add up; the others when opened, and unloaded 30 s after their screen goes (PSRAM back), or
at once when another app opens or installs and there's no memory for it (the text cache goes then too). A face is loaded when it's first drawn, on the home or in the picker, and one the picker no longer draws is unloaded a second later: only the faces that show stay loaded (about 78 KB each). A face that finds no memory as it loads shows its icon; room is made on the next frame and it tries once more, then every 30 s. An app's statics live in its linear memory, so they last while it's loaded;
what must survive goes in the store, as AGENTS.md says for every app.

### The sandbox

- **Memory.** Every load and store the app makes is bounds-checked by the interpreter (`WASM_DISABLE_HW_BOUND_CHECK`:
  the S3 has no guard pages to trap on; the same option on the Mac, so the simulator behaves as the board). Every
  pointer the app hands the OS comes with its length, and WAMR checks the whole range against the app's memory before
  the host function runs (the `*~` signatures in sys/wasm_apps.c): a bad one is a trap, never a read or write outside.
  Strings are copied out and NUL-terminated by the OS; numbers that would draw nonsense (NaN, ±1e5) draw nothing.
- **Linear memory** is at most 4 pages (256 KB), checked after instantiation; the operand stack is 8 KB. `build.sh` exports
  `__heap_base` and `__data_end`, so WAMR gives an app only its statics and stack of its first page (Tilt Maze 28 KB, not 64).
- **Time.** Each callback may run 1.5 million WebAssembly instructions (WAMR's instruction metering) and 250 ms (checked
  at each host call). Past either, the call traps.
- **A trap** (out of bounds, `unreachable`, the operand stack, a division by zero, the budget) ends the call where it
  is. On the next frame (never inside a draw) the app's screen closes, its instance is freed, and a notification says
  "Crash stopped: It went outside its memory." (or ran out of stack, took too long, divided by zero). The OS goes on;
  the next open starts the app fresh. WAMR's raw message goes to the log (warning, not error).
- **Not a boundary yet:** the OS's own code. A bug in a host function or in WAMR is the OS's; the recovery system
  (blame, quarantine, safe mode) still covers it, blaming the app whose callback was running.

### Storage and power loss

Modules live in the store (core/store.c, the `storage` partition: 9.6 MB on the 32 MB layout, 3.6 MB on the 16 MB one),
under the system owner `figos.apps` with a 4 MB quota for all of them. No new partition: the store already gives
transactions that survive a cut at any byte, tested at every byte in `sys-test`.

- A module is chunks of 3,968 bytes (one record each), `c.ID.GEN.NNN`, written four to a transaction.
- Its manifest `a.ID` (the generation, the size, the CRC-32, the name, seed, icon, whether it has background work) is
  one record, written **after** every chunk. An app is listed only through its manifest.
- A cut before the manifest leaves chunks no manifest names: never listed, and the boot's sweep deletes them. A reinstall
  writes a new generation and switches the manifest in one record: a cut before it keeps the old version working, after
  it the new one; the old chunks go after (or at the next boot's sweep). An uninstall deletes the manifest first (one
  record: gone from the list), then the chunks, the app's data and its settings.
- Loading reads the chunks and checks the size and the CRC against the manifest: a damaged module is listed ("This app
  is damaged. Install it again.") and never run. One there is no memory for now says so ("Not enough memory. Try
  again later.") and is loaded again at its next open.
- `wasm-test` (make test) cuts the power after every transaction of an install, after the manifest, during a reinstall
  and after an uninstall's first record, restarts each time, and checks what is listed, what runs and what is left.

### Install and uninstall

`bin/figos install APP.wasm` and `bin/figos uninstall ID`, to the running simulator or (`--target board`) over the
serial console, the simpler of the two transports (Link would need a host app and a grant). On the board the module goes
in base64 pieces of 360 bytes (`app begin SIZE CRC [VERSION]`, `app data OFFSET B64`…, `app end`), each answered; the
console's task only gathers into PSRAM; the frame loop checks the CRC, reads the manifest, runs a trial load (it loads,
validates, links every import and instantiates, without running `start`), then writes, and prints `@APP installed ID` or
why not. The simulator reads the file (`app file PATH`). `app list` lists them, one line each: `@APP ID "NAME" BYTES
bytes vVERSION[, running][, damaged]`. VERSION is a u32 kept with the app: the store's build number (decimal in `app
begin`, a WP2A package header's at 0x20), 0 when none was given or the app was installed before figOS kept one. Refused:
not a module, no manifest, another ABI, a bad id, a built-in app's id, more than 256 KB, an unknown import, more than
256 KB of memory, 32 installed already.

### The app limit: 48

`MAXAPPS` in os.c is `FIG_APPS_MAX` (sys/fig_wasm.h): 16 built in and 32 installed. An app costs the OS 17
bytes of internal RAM (os.c's per-app arrays: its pointer and quarantine pointer, two wake times, keep-on) plus 4 B in the
launcher's order table and 4 B in Settings' app rows: 48 apps cost 1.2 KB of statics. An installed app's slot (its records
and trampolines' state, ~0.5 KB) is PSRAM, and its runtime (~86 KB) exists only while it runs. 32 installed is what the
trampolines are generated for (`T(k)`, `R(k)` in sys/wasm_apps.c). What must hold 48 apps with it: the launcher's `MAXE`,
Settings' `MAXROWS`, `FIG_LIST_MAX`, the store's `MAX_APPS`. 32 apps with `frame()` don't fit in PSRAM at once (~2.7 MB;
the CMF Watch Pro 2 gives all of figOS 2.5-3.5 MB): the ones that don't fit aren't loaded.

## Tested

In the simulator (`make test`, `bin/figos check`):

- `wasm-test`: the install path through power cuts, refusals (an export with the wrong signature among them), damage: 57 checks.
- `p12-installed-apps.scn` (goldens, damage and layout checks): Tally and Crash installed from files, in the launcher;
  Tally counts and keeps its count across a reopen; Crash's three faults (a write outside its memory, a pointer outside
  its memory handed to `log`, a loop that never returns) each close it with the notification, and Tally runs after.
- `bin/figos install` and `uninstall` against a running headless simulator: install, update, remove, a second remove
  refused.

The power-loss protocol and the host-call boundary were read against WAMR's source and held. That reading found
problems in the export signatures, Settings' lists on an uninstall, a trap during a transition and the console's
handoff between cores, and they are fixed.

On the board (2026-11-09, the Waveshare 1.75C flashed with a larger firmware built on figOS; the CrowPanel
flashed with the same figOS and running): `bin/figos install --target board` Tally (2,046 B, 1.2 s) and Crash (1,170 B,
0.8 s); Tally counts, and kept its count through a reflash and three restarts; Crash's three faults each closed only the
app with "Crash stopped" and the reason ("It went outside its memory." twice, "It took too long to answer."), no restart
(the boot record unchanged, uptime continuous), and Tally ran after. Uninstall removed both (the store back to 0 keys:
Tally's count went with it); a second remove refused. A restart (`reboot`) in the middle of a transfer kept the old
version and left nothing; three restarts right after `app end` (0, 30 and 80 ms) gave either the app whole or no app,
never a damaged one, and no chunks left in the store.

## Phase 2

- On the board still: a real power cut during an install's flash writes (a hand on the cable), the bench app's frame.
- Signing (a key per developer, checked at install), then permissions asked at install (the network, the microphone,
  Link), then install over Link from the Mac.
- More of the API: lists and the toolkit's controls, the top bar, dialogs, notifications, HTTPS, several screens per app.
- AOT once modules are signed (signed by figOS's own build service, compiled there): find the crash, measure the speed.
- fast-interp's handler table out of internal RAM (1 KB: a `const` table, a patch to WAMR).
- A wall-clock budget inside long computations (now checked at host calls; the instruction count bounds the rest).
- The Windows simulator (sys/wasm_none.c stands in: WAMR's Windows port not built there yet).
