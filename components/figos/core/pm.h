// The power service (design/os/power.md): ESP-IDF's power management (the CPU between 80 and
// 240 MHz, automatic light sleep, tickless idle), Wi-Fi's power save, and the frame loop's wait while the screen is off.
//
// Two locks keep the chip awake and at full speed while the screen is on or something is busy (sound, the microphone,
// a Link transfer); Wi-Fi has no power save then. With the screen off and nothing busy both go: the CPU runs at 80 MHz
// when it runs and sleeps lightly in between (the idle task sleeps until the next timer or interrupt), and Wi-Fi is in
// modem sleep (the radio wakes for the access point's beacons; the access point keeps frames until then). The frame
// loop blocks in pm_wait: the buttons' and the touch controller's lines wake it (GPIO wake sources, board.c), and so
// does pm_kick (an event for it: Link, the HTTPS client, the console).
//
// Setting "pm" "off" (then a restart): none of it, as before 2026-10-24 (the locks held for good, Wi-Fi awake, the codecs
// open, the frame loop polling the buttons every 30 ms), to compare. "pm.ps" "max": Wi-Fi's max modem sleep (it wakes
// every listen interval, setting "pm.listen", rather than every DTIM beacon); "none": no modem sleep at all, for access
// points that drop a sleeping device's frames (the rest of the power service as usual).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    PM_SPEAKER = 1 << 0,              // the speaker's codec is open (audio.c)
    PM_MIC = 1 << 1,                  // the microphones' codec is open (audio.c)
    PM_LINK = 1 << 2,                 // a Link transfer is going (durable messages to a host that is up)
    PM_DEV = 1 << 3,                  // the console asked (`power hold`)
    PM_NET = 1 << 4,                  // an app's transfer is going (a clip up, a reply down): light sleep and modem sleep
                                      // stretched a weak link's round trips until uploads broke off (on battery only:
                                      // USB power keeps the chip awake, so the bench never saw it)
} pm_busy_t;

/// Once, after the board and Wi-Fi are set up.
void pm_init(void);
/// False with the setting "pm" "off".
bool pm_enabled(void);
/// The screen on: held awake at full speed, Wi-Fi without power save. Off: as low as what's busy allows.
void pm_screen(bool on);
/// Something works while the screen is off (any task; not from an ISR).
void pm_busy(pm_busy_t what, bool on);
/// The locks are held now (the screen is on, something is busy, or "pm" is off): a task that polls can poll fast.
bool pm_awake(void);

/// The frame loop's wait with the screen off: until a button or the touch line goes active, pm_kick, or ms passes (−1:
/// no limit). Lines already active aren't armed (it returns within 30 ms: the caller polls while something is held).
/// True when an input line or a kick woke it.
bool pm_wait(int ms);
/// From any task: the frame loop has something to do now.
void pm_kick(void);
/// When the input edge (or the kick) that ended the last pm_wait came, µs since boot (0: it timed out).
int64_t pm_woken_at(void);

/// Light sleep since boot: time asleep, the number of sleeps.
void pm_sleep_stats(int64_t *slept_us, uint32_t *sleeps);

/// The power log (`power log` on the console): a line every minute and at each lock and wake (battery voltage and
/// percent, the light-sleep share since the line before), and each wake's latency, kept in PSRAM since boot.
void pm_log(char what, float wake_panel_ms, float wake_frame_ms);
/// When the log wants its next line, µs since boot (the frame loop wakes for it while the screen is off).
int64_t pm_log_due(void);
