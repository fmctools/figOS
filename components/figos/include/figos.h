// figOS: a small-screen OS for the ESP32-S3 AMOLED board, looking and moving like Wear OS 6
// (Material 3 Expressive). Apps register here and get the OS's services and its UI toolkit.
//
// This one include is the whole app API: the headers in components/figos/include. What isn't there is the OS's own.
//
// An app: fig_app_t below, registered from main before fig_run(). Its screens (fig_screen_t, nav.h) are pushed onto the
// one stack; nav draws them through a transform, so every transition is the OS's.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "fig_err.h"
#include "fig_gfx.h"
#include "fig_theme.h"
#include "fig_text.h"
#include "fig_curved_text.h"
#include "fig_icons.h"
#include "fig_nav.h"
#include "fig_spring.h"
#include "fig_audio.h"
#include "fig_app_icon.h"
#include "fig_widgets.h"
#include "fig_loading.h"
#include "fig_pill.h"
#include "fig_circular.h"
#include "fig_list.h"
#include "fig_dialog.h"
#include "fig_sheet.h"
#include "fig_menu.h"
#include "fig_top_bar.h"
#include "fig_textview.h"
#include "fig_text_edit.h"
#include "fig_talkbar.h"
#include "fig_face.h"
#include "fig_perm.h"
#include "fig_store.h"
#include "fig_settings.h"
#include "fig_imu.h"
#include "fig_health.h"
#include "fig_gps.h"
#include "fig_phone.h"
#include "fig_http.h"
#include "fig_place.h"
#include "fig_link.h"
#include "fig_link_status.h"
#include "fig_console.h"
#include "fig_hw.h"
#include "fig_notifications.h"

// The C SDK's version. It is experimental: compile your app from source against the firmware it ships in. A later
// version may change or remove anything, and it says so in AGENTS.md. There is no binary compatibility: apps are compiled
// into the firmware, and a struct may grow, or a field move, in any release.
#define FIG_API_MAJOR 0
#define FIG_API_MINOR 2

enum { FIG_HOLD_DOWN, FIG_HOLD_UP };

struct fig_tile;

typedef struct fig_app {
    const char *id, *name;
    int icon;                                      // an OS icon (FIG_ICON_*), or −1 and draw_icon
    /// Its own icon, centred on (cx, cy) in a size px circle (the app list, notifications).
    void (*draw_icon)(const fig_xf_t *f, float a, float cx, float cy, float size);
    uint32_t seed;                                 // its accent: its screens' colour scheme
    uint32_t (*seed_now)(void);                    // or a seed that changes (NULL: seed)
    void (*on_start)(void);                        // once, after the OS's services are up
    /// Every frame while the screen is on, whatever shows (background work). While it's off the frame loop
    /// sleeps: on_frame runs only for an app with an ongoing activity (once a second) and at the time it asked for with
    /// fig_wake_at (a timer's end, an alarm's next ring); dt is then at most 0.1 s: read fig_now() for the time.
    void (*on_frame)(float dt);
    void (*on_open)(void);                         // opened from the app list or the face: push its first screen
    /// The top button held 360 ms (FIG_HOLD_DOWN) and let go (FIG_HOLD_UP) while one of its screens is on top (and that
    /// screen's top_hold didn't take it): true when it takes it. (The bottom button is the system's.)
    bool (*on_hold)(int event);
    /// The top button pressed while one of its screens is on top (and that screen's top_press didn't take it): true
    /// when it takes it; not taken, the OS goes to the watch face.
    bool (*on_top_press)(void);
    /// The screen locked (the bottom button's second press): stop what shouldn't go on unseen (Notes stops a recording).
    void (*on_lock)(void);
    /// The launcher's state on its icon: a count badge (0: none; e.g. unread items) and a progress ring
    /// (0…1 of something running; < 0: none). NULL: none.
    int (*badge)(void);
    float (*progress)(void);
    /// Its tile (a page right of the watch face, reached with a swipe left; fig_tile_t below). NULL: none.
    const struct fig_tile *tile;
    /// Its complication providers (face.h), NULL-terminated: what the faces' slots can show from it. NULL: none.
    const fig_comp_provider_t *const *complications;
    /// Its hero: a live element of its own on the Companion face (face.h). NULL: none.
    const fig_face_hero_t *hero;
    /// The screen it shows as the watch face, when the user makes it the face (Settings › Apps, the face picker, or
    /// its own setting through fig_face_app_request): home, the top button and the launcher's back go there. NULL: it
    /// can't be the face.
    const struct fig_screen *face_screen;
    /// A watch face it draws, offered in the face picker beside the OS's: the whole glass, from state only, through f at
    /// alpha a. The home stays the OS's (the pages, the pulls, the long press, the unread dot at 9 o'clock and the
    /// ongoing chip at 6 over it). false: it can't now, and the OS's own face shows. Goes before face_screen.
    bool (*face_draw)(const fig_xf_t *f, float a);
    /// The same face on an always-on display (the screen off, the panel lit): drawn once a minute and shown until the
    /// next, so no seconds; few lit pixels on black, an AMOLED spends on each. The theme's
    /// colours are at 60 % there. NULL or false: the OS's time and
    /// date instead.
    bool (*face_aod)(const fig_xf_t *f, float a);
    /// Its icon as rendered artwork (ui/app_icon.h: tools/gen-app-icons.py makes it from an SVG): the launcher, the
    /// notifications, its tile, Settings and the ongoing chip draw it. NULL: draw_icon, else .icon on a disc.
    const fig_app_icon_t *icon_image;
    /// Quick settings come down over its screens (a swipe down from the top band) only when this is true and the screen
    /// has no blind (top bar or rim sheet). Inside apps the pull down is the app's (nav-model §1.2): a screen with a
    /// blind never gets quick settings. false (the default): the pull down is its blind's, or the screen's own drag.
    bool quick_settings;
    /// Bytes its data may take in the store (fig_store.h); 0: FIG_STORE_QUOTA_DEFAULT (256 KB).
    uint32_t store_quota;
    /// The parts it can't work without (FIG_HW_* or'ed, fig_hw.h; Android's required features): on a board without
    /// them the OS leaves it out (no launcher entry, tile, complication or face; its on_start doesn't run). 0: none.
    uint32_t needs;
    /// Notification sources this app requests: FIG_NOTIFY_SOURCE_ALL, or an OR of source bits. 0: no access.
    uint32_t notification_sources;
    /// Among apps granted the same source, the highest priority receives notification taps. Ties: first registered.
    int8_t notification_priority;
    /// Called after on_open when a permitted notification is tapped; receives its source, title and body.
    void (*on_notification)(const fig_notification_t *notification);
    /// Set only on notification-attribution descriptors (e.g. WhatsApp), not on apps requesting notification access.
    uint32_t notification_source;
} fig_app_t;

// ----- tiles pages right of the watch face, one per app that has one, in the order apps register -----
// The Wear tile's primary layout: the OS draws the title slot (the app's icon and the title, under TimeText) and the
// bottom slot (an EdgeButton, Small); the app draws the main slot between them, in its own colours (fig_theme()), and
// may draw across the whole screen (a ring round the edge). Draw from state only: a tile that doesn't change sends
// nothing (the frame is skipped).
typedef struct fig_tile {
    const char *title;                             // the title slot (NULL: the app's name)
    /// The main slot: y 110…340 is clear of the title and the EdgeButton (466 × 466 coordinates through f, alpha a).
    void (*draw)(const fig_xf_t *f, float a);
    /// A tap anywhere but the EdgeButton (open the app at the right place; fig_nav_open_from first to grow it out of what
    /// was tapped). NULL: the app's on_open.
    void (*tap)(float x, float y);
    /// The EdgeButton's label and icon (FIG_ICON_*, or -1) now; NULL or a NULL label: no EdgeButton.
    const char *(*button)(int *icon);
    /// The EdgeButton tapped (NULL: the app's on_open, grown out of the button).
    void (*on_button)(void);
} fig_tile_t;

#define FIG_APP_ID_MAX 23
/// Adds an app, from main before fig_run. FIG_OK, or an error, also logged and shown on the screen at boot: FIG_ERR_ARG
/// (no id, a bad id, no name), FIG_ERR_EXISTS (its id is taken), FIG_ERR_FULL (48 apps at most, built-in and installed).
fig_err_t fig_app_register(const fig_app_t *app);
int fig_app_count(void);
const fig_app_t *fig_app_at(int i);
/// The app whose screen is on top (NULL: the system's).
const fig_app_t *fig_app_foreground(void);
uint32_t fig_app_seed(const fig_app_t *app);

// ----- the watch face (fig_face.h has the complications, the hero and ongoing activities) -----

/// The app as the watch face (its face_screen): the app that is (NULL: a watch face is).
const fig_app_t *fig_face_app(void);
/// The user's choice (Settings › Apps › <app> › Use as watch face, or the app's own settings): on or off, at once.
void fig_face_app_set(const fig_app_t *app, bool on);
/// The app asks to be the face: the OS asks the user once (an AlertDialog); on_answer(yes) after (may be NULL). Asked
/// before: the answer stands (no dialog), on_answer gets it.
void fig_face_app_request(const fig_app_t *app, void (*on_answer)(bool yes));

// ----- notifications: a card that slides down over whatever shows (4 s), with a sound -----

void fig_notify(const fig_app_t *app, const char *title, const char *text, void (*on_tap)(void *ctx), void *ctx);
/// The same, with up to 32 bytes of data copied into the notification: on_tap gets a pointer to that copy, so
/// it stays right for as long as the notification is kept. The last 20 are kept in the notifications list (a swipe
/// right on the watch face), newest first; a tap there (or on the arriving card) calls on_tap and removes it; on_tap
/// NULL: the app's on_open; with neither, its whole text opens and it stays in the list. Tapped from the list, the app
/// should push its screen (fig_nav_depth() == 1: from the face).
void fig_notify_with(const fig_app_t *app, const char *title, const char *text, void (*on_tap)(void *data), const void *data, int n);

// ----- the OS -----

/// Boots the board and the services, starts the apps, and runs the frame loop (never returns).
void fig_run(void);
/// The system's own seed (its screens' colours: setting "seed", else #8858F8).
uint32_t fig_system_seed(void);
/// Seconds since boot, as the frame loop counts them.
double fig_now(void);
/// The screen is off (two presses of the bottom button); any button press or a touch turns it back on, on the device
/// face (the app's screens leave the stack: save state in on_lock).
bool fig_locked(void);
/// While the screen is off, run the app's on_frame at fig_now() ≥ t: a timer's end, an alarm's next ring
/// (without it, on_frame doesn't run with the screen off unless the app has an ongoing activity). One time per app: a
/// later call replaces it; t < 0 clears it; it's used up when on_frame runs at or after it. Call it on the frame loop.
void fig_wake_at(const struct fig_app *app, double t);
/// The screen goes off by itself after the user's "Screen off after" (15 s by default) with no touch or
/// press, dimming for its last 3 s. While `on` and one of the app's screens is on top, it stays on: call it every frame
/// with the condition (Level while measuring, a game while it's played, a timer's last 10 s and while it rings), never
/// with a constant true (the lint fails it). The OS turns the screen off anyway 10 minutes after the last touch or press.
void fig_screen_keep_on(const struct fig_app *app, bool on);
/// The panel at full brightness, whatever the user's setting, while `on` and one of the app's screens is on top (a
/// flashlight); the user's brightness comes back when it isn't. Called every frame with the condition, as keep_on.
void fig_screen_full_brightness(const struct fig_app *app, bool on);
/// The power menu (the bottom button's hold): Change face, Restart, Turn off, Cancel.
void fig_power_menu(void);
/// The OS's own screens, for apps that link to them.
extern const fig_screen_t FIG_SCREEN_QS, FIG_SCREEN_SETTINGS, FIG_SCREEN_LAUNCHER;
/// The OS's own Settings artwork (the launcher's Settings entry).
extern const fig_app_icon_t FIG_SETTINGS_ICON;
