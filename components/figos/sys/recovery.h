// Recovery (design/os/foundation.md): why the board restarted, which app was running when it crashed,
// the boot-fault streak, quarantine, safe mode, and the three resets that survive a power cut.
//
//   - Attribution: before every app callback the OS records the app (fig__blame_push / _pop, in RTC memory that a panic
//     or a watchdog reset keeps). At the next boot a panic or a watchdog reset is blamed on that app.
//   - The streak (in the system record, flash: it survives a power-off too) counts boots that ended in a panic or a
//     watchdog; 60 s of healthy uptime clears it. A streak of 4 boots safe mode (so it's there within 5 boots).
//   - Apps' fault history (also in the record) is separate from the streak: each fault blamed on an app counts for it,
//     and an hour of uptime clears every app's count. An app blamed twice is quarantined (not started, not in the
//     launcher, not the face: Settings › System turns it back on), so one that crashes after a minute every boot is
//     turned off too. A panic is blamed only on the core dump's word (cdinfo.h): a whole dump of this firmware, new since
//     the last one read, whose crashed task is the frame loop's; anything else is the system's (unknown).
//   - Safe mode: no app, no Wi-Fi, no Link, no store: the recovery screen only (sys/recovery_ui.c), drawn with the
//     fonts in the firmware image. By hand: the bottom button pressed 5 times within 3 s in the first 10 s after boot
//     (counted from the start of the boot, before any app starts: a press seen then holds the apps back until the 3 s
//     are up, and after a boot that ended in a fault they wait 2 s for one), Settings › System › Restart in safe mode,
//     or the console's `safe`. The settings (NVS) unreadable (full, or written by a newer firmware) is safe mode too,
//     the partition kept as it is: only a factory reset erases it.
//   - Resets (network, app data, factory) are a journal in the system record: the intent is written, the board restarts,
//     and each step runs at the next boot (a block of flash a frame, the progress on screen), the journal moving on after
//     each. A power cut anywhere repeats the unfinished step at the next boot.
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct fig_app;

#define RECOVERY_ID 24                    // an app id, NUL-padded
#define RECOVERY_QMAX 8                   // apps in quarantine, at most
#define RECOVERY_STREAK_SAFE 4            // faulty boots in a row that start safe mode
#define RECOVERY_BLAME_QUARANTINE 2       // quarantine: the same app blamed this many boots in a row
#define RECOVERY_HEALTHY_S 60             // uptime that clears the streak
#define RECOVERY_APP_HEALTHY_S 3600       // uptime that clears the apps' fault history

typedef enum { FIG_RESET_NONE = 0, FIG_RESET_NETWORK = 1, FIG_RESET_APP_DATA = 2, FIG_RESET_FACTORY = 3 } fig_reset_t;

/// The system record (sysrec partition; versioned, fields only appended).
typedef struct {
    uint32_t version;
    uint8_t streak;                       // boots in a row that ended in a fault
    uint8_t blame_n;                      // of them, in a row, blamed on blame[]
    uint8_t safe_next;                    // the next boot is safe mode (asked for by hand)
    uint8_t reset_kind;                   // a reset under way (fig_reset_t), and its steps done
    uint8_t reset_step;
    uint8_t last_reason;                  // the last fault: its reset reason (esp_reset_reason_t)
    uint16_t faults;                      // faults since the last factory reset
    char blame[RECOVERY_ID];
    char last_app[RECOVERY_ID];           // the last fault's app ("" for the system)
    char last_task[16];                   // and the task that crashed (the core dump's)
    struct { char id[RECOVERY_ID]; uint8_t faults; } q[RECOVERY_QMAX];
    // (appended 2026-10-25)
    uint32_t cd_seen[2];                  // the last core dump read (size, checksum): a dump isn't believed twice
    uint32_t cd_reading[2];               // the dump being read now: a boot that dies reading it makes it toxic
    uint32_t cd_toxic[2];                 // a dump that crashed its reader: skipped until another replaces it
    uint8_t reset_err;                    // the running reset stopped with an error: safe mode, its journal kept
    uint8_t pad_[3];
    struct { char id[RECOVERY_ID]; uint8_t n; } hist[RECOVERY_QMAX];   // apps' faults since the last healthy hour
} fig_sysrec_t;

// ----- the boot -----

/// fig_run, before anything else: the reset reason, the streak, the blamed app, quarantine, safe mode or not.
void recovery_early(void);
/// Safe mode this boot (and the reason, for the screen); a reset is running this boot.
bool fig_safe_mode(void);
const char *recovery_why(void);
bool fig_resetting(void);
/// The frame loop: one step of a running reset (a flash block), then a restart when it's done; the healthy uptime
/// clears the streak. Returns the reset's progress 0…1 (−1: none).
float recovery_frame(double uptime);
/// The last boot's reset in words ("a crash in Notes", "the watchdog", "power on"), for About and the safe screen.
const char *recovery_last_boot(void);

// ----- attribution -----

/// The app whose callback runs from now (NULL: the system's); returns the one before, for fig__blame_pop.
const void *fig__blame_push(const struct fig_app *app);
void fig__blame_pop(const void *was);

// ----- quarantine -----

bool recovery_quarantined(const char *id);
int recovery_quarantine_count(void);
const char *recovery_quarantine_at(int i);
/// Back on; it starts at the next boot.
void recovery_unquarantine(const char *id);

// ----- restarts and resets -----

/// A restart asked for (not a fault): into safe mode or out of it (the streak cleared).
void fig_restart_safe(bool safe) __attribute__((noreturn));
/// Writes the reset's intent and restarts; it runs at the next boot. False (and no restart) when it can't be journaled.
bool fig_reset_start(fig_reset_t kind);
/// Safe mode because a reset kept crashing: its journal is kept; retry (true) or cancel it, then a restart.
bool recovery_reset_pending(void);
void recovery_reset_resolve(bool retry) __attribute__((noreturn));
/// The bottom button was pressed (os.c, and the boot's own poll before the apps start): five within 3 s in the first
/// 10 s after boot is safe mode (asked for here; recovery_poll restarts into it, on the frame loop's task).
void recovery_press(double uptime);
/// The boot's checkpoints and the frame loop: a safe mode asked for by hand restarts into it now.
void recovery_poll(void);
/// fig_run, before the apps' on_start: the manual recovery window (see above). Returns once the apps may start.
/// bottom: reads the button (NULL: a poll task of the boot's feeds recovery_press, as on the board).
void recovery_window(double (*uptime)(void), bool (*bottom)(void));
/// fig_run: the settings couldn't be opened (why: in words): safe mode this boot, the partition left as it is.
void recovery_settings_failed(const char *why);
/// A reset that couldn't go on (its journal couldn't be written): the progress screen says so ("" none).
const char *recovery_reset_error(void);

// ----- for tests (sys/recovery_test.c) -----

/// The policy alone: a boot that ended in a fault (or not), blamed on app (or ""), with safe mode asked for or not.
/// Returns true when this boot is safe mode; *quarantined: the app quarantined by it ("" none).
bool recovery_policy_boot(fig_sysrec_t *r, bool fault, const char *app, const char **quarantined);
/// Healthy uptime (60 s: the streak; an hour: the apps' fault history too): true when the record changed.
bool recovery_policy_healthy(fig_sysrec_t *r);
bool recovery_policy_apps_healthy(fig_sysrec_t *r);
/// An app's faults in the history.
int recovery_app_faults(const fig_sysrec_t *r, const char *id);
bool recovery_quarantined_in(const fig_sysrec_t *r, const char *id);
/// The steps of a reset in order, and whether a key survives Reset app data.
int recovery_reset_steps(fig_reset_t kind);
bool recovery_system_key(const char *key);
/// A product's own keys in the system's settings that Reset app data keeps (true: keep it). The OS's definition is
/// weak and keeps none: a product defines its own to replace it.
bool recovery_product_key(const char *key);
