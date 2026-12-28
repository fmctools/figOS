# figOS firmware for the CMF Watch Pro 2

One image, built from this fork: the stock JX402 1.0.0.73 core (Zephyr, BLE, drivers, OTA) with figOS as the whole UI.
The stock firmware stays for its drivers, its OTA and as an API; nothing of the stock UI shows. There is no App Loader:
the stub in app.bin loads figOS itself.

```text
stock app.bin (JX402 1.0.0.73)
  └─ stub/            the figOS stub, on NOR inside app.bin (Rust; the shared hooks are cmf-watch-sdk's fw/wp2-stub)
       │  view 16 (the face) → loads /NAND:/wp2apps/S.pkg into the RES heap, relocates it, calls it with the view's
       │  messages; installs S.pkg from res_e after a flash; refuses the pull-downs and side cards; the AOD hook
       └─ S.pkg       the figOS image (shell/): one relocatable package
            ├─ shell/src      the stock bridge (Rust): view 16's surface and RGB888 posts, touch / crown / button,
            │                 pause under stock popups and screen-off, the motor, the speaker and mic, the settings
            │                 blob, time, battery,
            │                 the memory arena, figOS's thread
            └─ ../ (boards/wp2) and the rest of this repository: figOS (C), its board layer
```

## Build

```bash
boards/wp2/firmware/build          # target/app-wp2.bin and target/S.pkg
boards/wp2/firmware/build --ota    # also target/fw-wp2.bin: the image the stock OTA (or FMC Companion) installs
boards/wp2/firmware/build --ota --version-code N   # its ota.xml version_code (default 0x10000 + STUB_VERSION)
```

Needs Rust with `thumbv7em-none-eabi`, uv, `arm-none-eabi-gcc` with newlib and `llvm-objcopy` on `PATH` (CI: apt
`gcc-arm-none-eabi libnewlib-arm-none-eabi`, `llvm-objcopy` from rustup's `llvm-tools`; only when one is missing the
script re-runs itself inside `nix-shell -p gcc-arm-embedded llvm`) and a cmf-watch-utils checkout with the stock firmware
image (`CMF_WATCH_UTILS`, default `../cmf-watch-utils` next to this repository). `FIGOS_LOG=1` adds figOS's info log
to the UART.

What it does: `stub/` → `target/wp2-stub.bin`; `shell/` (its build.rs runs `make -C boards/wp2` and packs the fonts
into `target/figos-fonts.bin`) → `target/figos.bin`; `pack.py`, in cmf-watch-sdk's Python environment, packs
`S.pkg` (`KIND_SHELL`, slot `0xFC`) and patches the stock app.bin: the stub, `quiet_hog` (no printk from PendSV for a
thread busy over 10 ms), `no_message_popup` (the stock stores phone messages without its popup), the "Paired" popup's close left
without its clock entry, no "goal reached" popup (msgbox 0x103: figOS shows it as a notification, board.c
`goal_note`), the fonts on NOR at `0x10270000` (read in place), res_e holding `S.pkg` with its own version
(and app.bin's table expecting it), About showing `1.0.0.73-figos`.

## cmf-watch-sdk

`cmf-watch-sdk/` is github.com/fmctools/cmf-watch-sdk as a pinned git submodule (MIT): `wp2-core` (stock addresses,
`StubRam`, the package loader, NAND files, PWM), `wp2-stub` (the shared stub: BLE install and INFO, the face guard,
the AOD and view hooks) and `wp2apps` (the app.bin patcher and the OTA image builder) are used from there, not copied.
Bump it with `git -C boards/wp2/firmware/cmf-watch-sdk checkout <rev>` and commit the submodule. Only that one
submodule is needed (not its own `third_party/figOS`).

The code in `stub/`, `shell/src/`, `build` and `pack.py` was moved here from cmf-watch-sdk (`firmwares/figos`, and the
App Loader's `fw/wp2-loader` for the bridge) and stays under the MIT License (`LICENSE-MIT`); the rest of this
repository is Apache-2.0 (NOTICE).

## How it runs

- **Loading.** At view 16's PRELOAD the stub copies `/NAND:E/S.pkg` over `/NAND:/wp2apps/S.pkg` when its header
  differs (once after a flash), loads it with `wp2_core::load` (CRC, relocations, PSRAM sync) and calls its entry,
  `figos_view`, with every message of the view. DELETE frees it.
- **Fallback.** No S.pkg, a bad one (its CRC), no memory or the image refusing PRELOAD (another firmware's fonts): the
  stub points this view instance at the stock table's clock record (left in app.bin as it was) and passes PRELOAD to
  the clock's presenter, so the stock watch face shows; the next PRELOAD of view 16 tries figOS again.
- **Popups.** Closing the stock "Paired" popup (msgbox 267, events 26 and 27) entered the stock clock: over view 16
  that tears the face's view cache down and "jumps 16 -> 16", which creates nothing, and the watch stayed dark until a
  reboot. `pack.py` NOPs that one call (`0x100680C4`), so the popup closes onto figOS as other popups do. The refused
  views' proc (`refuse`) clears the cache's "loading" index, which a refused PRELOAD left set.
- **The image** checks the fonts on NOR (another firmware's NOR refuses the view), lays the view out at PRELOAD, and at
  LAYOUT takes the view's surface (LVGL stops refreshing it), a sourceless full-screen `lv_img` for touch and crown (its
  KNOB callback makes it the knob object), a 10 ms LVGL timer, the RES heap above the stock's floor as figOS's C heap
  (2.5-2.9 MiB: the stock's allocator stops the watch for good when that heap runs out, so it keeps over 1.7 MB; a big
  passing buffer the arena has no room for is borrowed from it, `wp2_res_alloc`) and a thread at priority 14 that runs figOS's coroutine scheduler.
- **Display.** figOS's RGB888 frame is posted to the surface as is; the LCDC converts it (cmf-watch-sdk docs/recon.md,
  "figOS firmware, RGB888 frames"), cutting each channel to RGB565 with no dither, so figOS dithers the frame itself
  before it's posted (`gfx_trunc`, core/gfx.h; else a fading grey goes green, blue and red). figOS's thread queues the frame and posts the view a message; the UI thread posts
  it and gives the buffers their stock fields back once the composer is done. The display driver's draw buffers count
  one more free for each frame the composer is done with, and only LVGL's flush takes one back, so figOS's frames push
  that count past "all free"; the view's destroy (`0x1018F760`) waits for exactly "all free" and hung the UI thread for
  good: the stock OTA's app switch timed out ("app launcher exit timout", the OTA failed). DELETE waits for the
  composer, sets the count to all free (LVGL draws nothing while figOS runs) and only then lets the stock destroy it.
- **Transitions.** Screen transitions are the composer's: two still pictures at each vsync, placed by the stub
  (`stub/src/fx.rs`, the look in `motion.rs`), while figOS draws nothing (docs/wp2-display-engine.md, "Transitions").
- **Input.** Touch down and move with their points, the lift with the last down/move point (the stock's lift point is
  off by up to 80 px); the stock back key (`0x71`, its right swipe) is swallowed, figOS reads its own swipes; the
  crown and the button go to figOS. A key that woke the panel goes nowhere.
- **Pause.** A stock popup over figOS (or another view focused), or a stock OTA under way (its "started" byte
  `0x380484E1`, set at "ota app start" and kept until the reboot), pauses it: the motor off, queued input dropped, PAUSE
  then RESUME (figOS repaints everything); paused, its thread waits in `wp2_event` and draws nothing. Screen-off pauses frames; with the AOD setting on the stub keeps SUSPEND
  from the image and figOS draws its ambient face.
- **Repaint.** figOS sends only what changed, so it must know when the panel lost its picture: when the panel comes on
  (after WAKE: ~165 ms in the emulator, no frame is taken before) or the view gets the focus back, the stock resumes LVGL,
  which draws the view black. The view's message `0xC` or FOCUS then pauses LVGL again and has figOS send every pixel.
- **Sound.** The speaker and the mic are the stock's audio_track and audio_record at 16 kHz (`shell/src/audio.rs`, ported
  from cmf-watch-sdk's loader): every stock audio call runs on the UI tick, figOS's thread only copies samples into a
  6 KiB ring (out) and from an 8 KiB one (in), in `wp2_input_poll`, which waits 10 ms at most while sound plays or the
  mic records. A track or recorder holds a wake lock while it lives; a stock popup (a call, an alarm) closes both and
  drops what waits; the track closes 1.5 s after the last sound. Sounds play but the click and the armed tick, which
  stay the motor's. Whether the recorder gives one channel or two is told by its rate (one second in); channel 0 is
  kept. Not yet heard or recorded on a watch.
- **Idle.** A frame that sent nothing, with no finger down, no button held and the motor off, lets figOS's thread wait
  up to 1 s for input (`host_pace` in boards/wp2 board.c), so a still screen leaves the CPU to the stock (BLE, flash).
  Something that changes with time alone shows up to 1 s late. `FIGOS_LOG=1` builds log the thread's busy share every
  2 s (`cpu busy N% … frames N`).
- **Alarms in deep sleep.** The watch sleeps deeply with the screen off, and the stock may delete the face's view, figOS
  with it. So the wake is the stub's (NOR): one entry of the stock's own scheduler for work in deep sleep
  (cmf-watch-sdk docs/recon.md, "Period tasks"), handed to the image at PRELOAD (`WAKER_MSG`) and registered by
  `wp2_wake_in` with the time an app asked for (`fig_wake_at`). Due, it takes a full wake lock (`0xF3`) for 10 s: the
  panel comes on, the stock brings view 16 and figOS back, and the app acts (Timer rings an alarm up to 3 min late).
  The tick stands still in deep sleep; `wp2_clock_sync` (rtos.c) adds what it missed from the PMU's clock.
- **Where the battery goes.** The console's `power` and Settings' Diagnostics: the share of the time in deep sleep and
  with the screen on, and the battery since figOS started. DVFS stays locked (below), so deep sleep is what saves.
- **Hang.** figOS's thread shows it lives at every `wp2_event` and file call; the UI thread's tick restarts the watch
  when it has been silent for 20 s while the UI ran (a gap in the UI's own ticks counts from then), never during a stock
  OTA. A hung figOS can't be stopped safely mid-call, and a frozen face stayed till the battery ran out. Emulator:
  the console's `crash irq` (a spin on figOS's thread) → `[figos] hung: no sign of life for 20018 ms`, and figOS back.
- **Time.** The stock's clock, which Nothing X's time sync sets. FMC Companion says the time and its offset in a message
  of its own (`R1T`, companion docs/miniapp-rpc.md "The time"; board.c `phone_time`): figOS keeps the difference to the
  stock's clock, which stays as it is, till Nothing X syncs or a restart (the Companion says it again when it connects).
  Not over the stock's `0x8004`: a watch more than 2 min ahead answers that one with a factory recovery.
- **Time zone.** The phone's offset (Nothing X's time sync sets the stock's `gSysTimeZone`, the Companion's `R1T` says
  it) goes to figOS as a computer's on USB does, the console's `clock EPOCH STD-3 UTC+3` (Settings shows "UTC+3"), when
  it changed since last seen (settings `wp2.zone` and `wp2.kzone`, one for each app) and figOS's zone reads otherwise: a
  zone the user chose that agrees stays, with its summer-time rule.
- **Stop.** DELETE asks figOS's thread to stop at its next `wp2_event` (500 ms at most) before it aborts it, so it never
  dies inside a stock call. figOS exiting reboots the watch (no dark view 16 without figOS); no memory for the arena
  refuses PRELOAD, so the stock face shows (Fallback).
- **Motor**: the stock PWM at ~31 Hz, capped at 2 s of continuous run. **Settings**: figOS's key/value blob in
  `/NAND:/wp2apps/S.dat` (12-byte header with CRC, written to `S.new` and renamed), the file the App Loader kept for
  the shell slot, so settings carry over. **The store** (apps' data, installed apps, the answers to permission questions) and the recovery record:
  figOS's partitions as files, `/NAND:/wp2apps/FSTORE.bin` (2 MB) and `FREC.bin` (8 KB), made all 0xFF at the first
  boot and written in place (boards/wp2 part_wp2.c, `wp2_file_io`). **Time** and **battery** from the stock; the screen wake lock while figOS asks
  for it; the launcher's "return to watch face" off while figOS runs; DVFS level 60 taken once and
  never given back: a step down retimes the PSRAM figOS runs from, and crashed the watch at random (boards/wp2 board.c
  `hold_clock`).
- **The phone.** "Phone connected" (quick settings, Settings) is the stock's link flag, set by Nothing X's time sync, or
  FMC Companion on the stub's channel (`wp2_host_link`), which never sets that flag. Music goes over
  the stock's protocol and needs the flag. So does Find phone with Nothing X connected; with the Companion alone it is a
  message on the Companion's channel (`R1F`, findphone.c). The link flag and the stock's message list (ANCS and the phone app) are read
  from its RAM (`wp2_phone_link`, `wp2_note`, `wp2_message`); boards/wp2 board.c polls every 250 ms and posts a new
  message as figOS's notification: it lights the panel with a full wake lock, the card and figOS's buzz follow, only
  into the list under do-not-disturb (cmf-watch-sdk docs/recon.md, "figOS firmware, phone link and messages"). A tap opens its
  whole text (what the stock keeps: 181 bytes) and leaves it in the list. Its app's name and icon come from the stock's
  app type (`phone_apps.c`, made by `phone_apps.py`); the stock knows 31 iPhone apps and
  doesn't keep which one any other was, so `pack.py` writes Slack, Mail, Calendar and others over the ids of
  apps few have (`phone_apps.py` BUNDLES). Any other iPhone app keeps the bell but has its name: the figOS stub's
  `message()` keeps the bundle id in the stock's entry (pack.py MESSAGE_CALL), and `phone_names.c` makes the name of it.
  The stock's per-app filter (Nothing X's switches) is held open by board.c:
  every app the phone sends is shown, so choose them on the phone.
- **Companion.** The stub answers BLE INFO as every FMC stub does: `StubVersion` (19) on slot `0xFE`, so FMC Companion
  reads a patched watch, not stock. The App Loader slot (`0xFF`) is empty.

## Installed apps over BLE

figOS's installed apps (WebAssembly in WAMR's sandbox: design/os/installable-apps.md) run on the watch too: WAMR 2.4.5,
fast interpreter, Thumb with the soft-float calling convention, on a one-thread platform (boards/wp2/wamr/). They are
installed over the stub's host channel: each MSG (0x90A5) to the running slot is one line of figOS's console, run on
figOS's thread (board.c `link_poll`, at most 250 ms after it came); the console's "@" answers come back as EVENTs
(syscalls.c `_write`; "@OK app data" stays on the watch). A MSG that starts with `R1` is no line but a reply of the
phone's services to an installed app (`fig__wasm_phone`); its requests go out as EVENTs (`board_phone_rpc`). The lines are the console's `app` command, so the same as over
a cable to the other boards:

```bash
uv run --project boards/wp2/firmware/cmf-watch-sdk python boards/wp2/firmware/wasm.py --address ADDR install APP.wasm
… wasm.py --address ADDR list                 # @APP ID "NAME" BYTES bytes vVERSION
… wasm.py --address ADDR remove ID           # (--hci-port N: the emulator)
```

The module goes into the store (FSTORE.bin), so it stays through a restart. Tested in the emulator: Tally installed,
listed after a machine reset and running, Crash installed, Tally removed.

**As a package, from the store.** An app also travels as a WP2A package of kind 3 (`KIND_WASM`, cmf-watch-sdk
docs/figos-apps.md), the way the store installs every app:

```bash
… wp2apps pack APP.wasm --kind wasm --version 1 --output APP.wp2app
… wp2apps install APP.wp2app --address ADDR     # only onto a figOS watch; figOS takes figOS apps only
```

The stub, built with wp2-stub's `figos` feature (stub/Cargo.toml), keeps it in `/NAND:/wp2apps/W.pkg` (slot `0xFB`) and
puts `pkg` in figOS's inbox. figOS installs the module from it, as `app end` does, and deletes the file (board.c
`pkg_poll`; also at start, for a package that came while it didn't run). The header's version (u32 at 0x20) is kept with
the app and shown by `list` as `v<N>`; `wasm.py install --version N` gives one too (else 0). The same feature makes the
stub refuse native apps and the App Loader. A stub without it, the released ones included, refuses kind 3. Tested in the
emulator: Tally installed by `wp2apps install` and listed; a native app refused by the CLI and, sent straight to slot 0
or `0xFB`, by the stub.

## Not yet

- Notifications from a real phone (the emulator has none: its test writes an entry into the stock's list, Cyrillic
  cut mid-letter included: the board trims a broken last character, which figOS would show as U+FFFD).
- The phone's zone is a fixed offset: a summer-time change shows once the phone syncs the time again.
