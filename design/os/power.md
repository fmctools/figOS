# Power: the screen-off state

figOS needed a real low-power state; until 2026-10-24 locking only put the panel to
sleep: the CPU stayed at 240 MHz, nothing slept, Wi-Fi had no power save, the frame loop polled the buttons every 30 ms
and the touch chip every 50 ms, and the codecs stayed open. This is what figOS does now, how to measure it, and what
was measured.

## What happens

| | Screen on (or something busy) | Screen off, idle |
| --- | --- | --- |
| CPU | 240 MHz (lock `screen-cpu`) | 80 MHz when it runs (DFS), light sleep between interrupts and timers (tickless idle) |
| Light sleep | never (lock `screen-awake`) | automatic: the idle task sleeps until the next timer or interrupt |
| Wi-Fi | no power save | min modem sleep: the radio wakes for the access point's DTIM beacons (setting `pm.ps max`: max modem sleep, every `pm.listen` beacons, 3 by default) |
| Frame loop | paced on the panel's refresh edges | blocked in `pm_wait` until a button, the touch line, an event (`pm_kick`: Link, the HTTPS client, the console) or the next due time |
| Apps' `on_frame` | every frame | only an app with an ongoing activity (once a second) or at its `fig_wake_at` time (API 1.17) |
| Panel | on | SLPIN; its SPI bus let go (a held bus holds the APB clock), its TE interrupt off |
| Speaker codec (ES8311) and amplifier | open from the first sound to 1.5 s after the last | closed (suspended, amplifier off, I2S stopped) |
| Mic codec (ES7210) | open while recording | closed |
| IMU (QMI8658) | on while an app has it started | off, whoever started it |
| Touch (CST9217) | read once a frame | not read; its INT line is a wake source. Its own scanning is left as it is (the driver has no low-power command) |
| Console | polled every 20 ms | every 20 ms with a computer on USB (which also keeps light sleep off: `CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION`), else once a second |

"Busy" (`pm_busy`): a codec open, a durable Link transfer to a host that is up, or `power hold` from the console. It
holds the same two locks and Wi-Fi without power save.

### Wake sources

The bottom button (BOOT, GPIO 0, low when pressed), the top button (PWR through an inverter, GPIO 3, high) and the touch
INT line (GPIO 11, low while the chip has a report) are armed in `pm_wait` as level interrupts through ESP-IDF's GPIO
ISR service and as light-sleep GPIO wake sources (`board_wake_arm`). Each handler turns its own interrupt off (a level
stays active while a button is held) and notifies the frame loop; the loop polls every 30 ms while anything is held and
arms the lines again once they're at rest. Not a raw interrupt handler: the ISR service clears each pin's status, so
nothing is left pending (performance.md, open item 2).

Light sleep isolates every pin that isn't a wake source (ESP-IDF's `PM_SLP_DISABLE_GPIO`, selected with tickless idle).
`board.c` keeps these as they are through it: both resets, the panel's QSPI lines and TE, the I2C bus, the amplifier's
enable, the I2S lines.

### Internal RAM

The light-sleep code must run from IRAM on the S3 (+9.5 KB of IRAM, with the PM and FreeRTOS hooks +10.2 KB of internal
RAM in all, measured with an extra app compiled in). FreeRTOS's non-ISR functions now run from flash instead
(`CONFIG_FREERTOS_PLACE_FUNCTIONS_INTO_FLASH`: that alone makes it even, +0.1 KB), and so do the Wi-Fi driver's TX-path
functions (`CONFIG_ESP_WIFI_IRAM_OPT` off: >10 KB back; the RX path stays in IRAM), because the lowest was already
under the 32 KB gate before this work (~30.6 KB, at the TLS handshakes after boot). Not the heap's functions:
`CONFIG_HEAP_PLACE_FUNCTION_INTO_FLASH` turns off `SPI_MASTER_ISR_IN_IRAM` and the panel's GDMA control in IRAM. CPU
power-down in light sleep stays off: its retention would take 8.6 KB more (for ~0.65 mA).

### USB

ESP-IDF's guard (`CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION`) reads the USB's start-of-frame packets from the tick hook; with
tickless idle it took the cable for gone now and then, let the chip light-sleep with a computer on the port, and the USB
serial died there until a reset (seen on the board on the first flash). So pm.c also holds a lock of its own while the
AXP2101 says USB power is in, checked at each lock and wake and each minute of the power log (a cable put in while it
sleeps holds it within a minute).

## The screen-off timer

Until then the screen only went off with two bottom presses. Now, after Settings › Display › Screen off after (10 s,
15 s by default as on Wear, 30 s, 1 min, 5 min; setting `scr.off`) with no touch or press, it dims to 40 % of the
brightness for the last 3 s (a touch or press puts it back and counts again) and then locks: the same lock and
low-power state, waking on the face. It doesn't count while a finger is down, a button is held, the mic records, a
spoken reply plays or the gesture tour shows. An app keeps it on with `fig_screen_keep_on(&APP, condition)` every
frame, honoured only while one of its screens is on top and for at most 10 minutes after the last touch or press:

| App | Keeps the screen on |
| --- | --- |
| Level | while measuring (its screen shows, the sensor runs) |
| Tilt Maze | while its game shows (you tilt it, you don't touch it) |
| Notes | while a note is open, a recording runs or a dictation is on its way |
| Timer | its last 10 s |
| Pomodoro | its last 10 s and while it rings |
| Controller | while its deck shows (a remote) |

The lint (`figos check`) fails `fig_screen_keep_on(…, true)`: a keep-on is always a condition. The harness's scenarios
run with the timer off unless they pick a length (`p4-screen-off.scn` picks 15 s).

## Measuring

No current meter is at hand, so drain is estimated from the AXP2101: its battery voltage (REG 34H/35H, 1 mV steps) and
its gauge's percent, logged once a minute and at each lock and wake (`power log`, in RTC memory: it outlives a
restart, which matters because putting the cable back in resets the chip when the serial reader opens the port). Light sleep is
counted by an exit callback (the time asleep and the share of each line's interval); `power locks` prints esp_pm's
locks and the time in each mode. Each wake logs its latency: from the input edge (or the console's kick) to the panel
on, and to the first frame queued (its send takes ~16 ms more). Each boot adds a `b` line with its reset reason.

The battery only drains with the USB cable out (plugged in, the AXP2101 charges it, and the USB serial keeps light
sleep off). So: cable out, `lock` (or two presses), wait, cable in, `power log`. The cable going in restarts the board
(the serial reader opening the port resets it); the log survives that, not a power-off. The first try (2026-10-24) kept
it in PSRAM and lost it to that reset. For the "before" run, setting `pm off` and a restart give the old behaviour
with the same log.

## Results

Board, figOS with an extra app compiled in (this change), Wi-Fi to a home network (DTIM 2, beacon 204.8 ms), USB in unless said:

| | Before | After |
| --- | --- | --- |
| Internal RAM, lowest (boot's TLS handshakes, then use) | 30.6 KB | 37.3 KB; 35.7 KB with `pwin`'s task running |
| Locked: locks held | the CPU at 240 MHz, no sleep, Wi-Fi `PS_NONE`, the codecs' I2S, the panel's SPI bus | none but USB's (`power locks`); Wi-Fi min modem sleep 2 s after the lock |
| Locked, a Link session up (Notes) | closed 30 s after nothing needed it | kept: still up 75 s after the lock; a note added while locked was sent (the radio awake for it, then modem sleep again) and the Mac's `note/saved` came back 0.6 s later |
| Wake: on the face | back where it was | on the face, its wake motion |
| Wake latency, console-played (kick → panel on / first frame queued) | — | a tap 1.7 / 17.2 ms; a button 39.9 / 54.1 ms (its press starts 20 ms after the command, then a 30 ms poll) |
| A full-screen animated app screen, `pwin 5000` | 29.7 fps | 29.7 fps, present interval sd 0.8 ms, p99 37 ms (FreeRTOS and Wi-Fi TX from flash: no change seen) |

On battery (the cable out), the screen off, from two runs of the console's `power log` on 2026-10-24 (run B with setting `pm off`, run A with power management on):

| | Before (setting `pm off`, run B) | After (run A) |
| --- | --- | --- |
| Time measured, locked | 20 min (100 → 92 %; a short run, at the top of the charge curve, where the gauge's first steps off the charger are steep) | 2 h 17 min (93 → 92 %), after 17 min locked and 17.6 min with the screen on |
| Drain, gauge | ~24 % an hour | ~0.4-0.9 % an hour (one 1 % step in 2 h 17 min) |
| Drain, voltage | 4086 → 4017 mV in 19 min: ~-220 mV an hour | 4074 → 4063 mV in 2 h: ~-5 mV an hour |
| Light sleep | none (locks held) | 92.5-93.5 % of the time, every minute |
| Wakes from light sleep (a tap, the top button) | — | 6 of 6; 3.9-4.7 ms to the panel on, 13-29 ms to the first frame queued |
| For scale: the screen on, idle on the face (run A) | | 98 → 93 % and 4119 → 4032 mV in 17.6 min: ~17 % an hour |

So locked drains ~25-60 times less by the gauge, ~40 times less by the voltage's slope. The "before" run was short and
starts off a full charge, so take its rate as approximate. No current meter: these are battery-gauge estimates (a power
profiler would measure the current).

