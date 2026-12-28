// figos_app.h: an installable figOS app, compiled to WebAssembly (design/os/installable-apps.md). ABI 1.
//
// An installed app runs in a sandbox: its memory is its own (every access is bounds-checked, and every pointer it
// hands the OS is checked against that memory), and a fault (an access outside it, `unreachable`, a stack overflow,
// a callback that runs past its time) closes the app with a short message; the OS keeps running.
//
// Build (wasi-sdk; tools/wasm/build.sh does it):
//   clang --target=wasm32 -O2 -nostdlib -Wl,--no-entry -Wl,--export-dynamic … -o app.wasm app.c
// Install: bin/figos install app.wasm (the simulator, or --target board); remove: bin/figos uninstall ID.
//
// The app: FIG_APP(...) once, then the callbacks it has (each optional) as FIG_EXPORT functions:
//
//   FIG_APP("hello", "Hello", "D97757", "play");       // id (a-z 0-9 _ -, ≤ 15), name, seed colour (hex), icon (below)
//   FIG_EXPORT(enter) void enter(void) { … }           // its screen opened
//   FIG_EXPORT(step) void step(float dt) { … }         // each frame while its screen shows
//   FIG_EXPORT(draw) void draw(void) { … }             // draw the screen, from state only (466 × 466 coordinates)
//   FIG_EXPORT(tap) void tap(float x, float y) { … }   // a tap
//   FIG_EXPORT(press) void press(float x, float y, int down) { … }   // a finger down (1) and up (0): pressed states
//   FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v) { … }   // FIG_DRAG_*: 1 to own it
//   FIG_EXPORT(top_press) int top_press(void) { … }    // the top button: 1 when the app takes it
//   FIG_EXPORT(frame) void frame(float dt) { … }       // every frame, its screen showing or not (background work:
//                                                      // keep it cheap); with the screen off only when fig_wake_at is due
//   FIG_EXPORT(edge_tap) void edge_tap(void) { … }     // its EdgeButton (fig_edge_button) tapped
//   FIG_EXPORT(rotary) int rotary(int detents) { … }   // the knob or the crown, clockwise positive: 1 when it's used
//   FIG_EXPORT(menu_count) int menu_count(int m)       // the menu under its top bar's button (fig_top_bar): m 0, and
//   FIG_EXPORT(menu_item) int menu_item(int m, int i)  //   its submenus 1…7. menu_item gives the row (fig_menu_row) and
//   FIG_EXPORT(menu_pick) void menu_pick(int m, int i) //   returns FIG_ROW_*; all three, or there is no button. 32 rows
//   FIG_EXPORT(list_row) void list_row(int i, float w, float h, float r, int pressed) { … }   // its list (fig_list):
//                                                      //   row i drawn in its own coordinates, (0, 0) … (w, h)
//   FIG_EXPORT(list_tap) void list_tap(int i) { … }    // a tap on row i (tap() has the taps beside the rows)
//   FIG_EXPORT(face) void face(void) { … }             // a watch face asks for its value: fig_face_value (nothing: an
//                                                      //   empty slot). Only an app with a frame(). Its tile too, when
//                                                      //   it has no tile_draw() and the user gives it a page (a tile held)
//   FIG_EXPORT(tile_draw) void tile_draw(void) { … }   // its tile, a page right of the watch face (a swipe left): the main
//                                                      //   slot, y 110…340, from state only. The OS draws the icon and the name
//                                                      //   above it; fig_edge_button() in here is the tile's own button (say it
//                                                      //   every time; none: no button), a tap elsewhere opens the app. enter()
//                                                      //   hasn't run (start() has): read what it shows from the store. No
//                                                      //   sensor, no phone, no permission dialog from here or tile_tap()
//   FIG_EXPORT(tile_tap) void tile_tap(void) { … }     // the tile's button tapped (without it: the app opens). An older
//                                                      //   figOS ignores both: no tile
//   FIG_EXPORT(face_draw) void face_draw(void) { … }   // the app is a watch face too: it draws the whole glass, from the
//                                                      //   time and its state only (a still face sends nothing). Offered in
//                                                      //   the face picker; the OS keeps every touch, and draws the unread
//                                                      //   dot (16, 233) and the running task's chip (233, 428, 52 across)
//                                                      //   over it. With no draw(), the app is a face only: not in the launcher
//   FIG_EXPORT(face_moving) void face_moving(void) { … } // the part of it that moves at every frame: fig_face_ring
//   FIG_EXPORT(face_aod) void face_aod(void) { … }     // the same face on the always-on display, the screen off: drawn once a
//                                                      //   minute (no seconds), the colours at 60 %. Few lit pixels: thin or hollow
//                                                      //   shapes on black. Without it the OS shows its own time and date (as
//                                                      //   does a figOS from before 2026-12-23, which ignores it)
//
// Rules: as AGENTS.md's for native apps. Colours only as FIG_C_* roles, text only in FIG_T_* roles, never block (a
// callback has FIG_BUDGET_MS and FIG_BUDGET_OPS), draw from state (a still screen sends nothing). The C library's pure
// parts (string.h, math.h: sinf, memcpy …) link from wasi-sdk's libc; nothing that does I/O (printf) does.
#pragma once
#include <stdint.h>

#define FIG_ABI 1
#define FIG_BUDGET_MS 250             // a callback's time (the frame loop's), past it the app is closed
#define FIG_BUDGET_OPS 1500000        // and its WebAssembly instructions

// the manifest: a custom section "figos_app" the OS reads at install, without running the app
#ifdef FIG_APP_NATIVE                 // (the benchmark builds the same app natively to compare)
#define FIG_APP(id, name, seed, icon)
#define FIG_ICON(file)
#define FIG_EXPORT(name)
#define FIG_IMPORT(name)
#else
#define FIG_APP(id, name, seed, icon) \
    __asm__(".section .custom_section.figos_app,\"\",@\n.ascii \"abi=1\\nid=" id "\\nname=" name "\\nseed=" seed "\\nicon=" icon "\\n\"\n.text\n")
/// Its icon's artwork, once, after FIG_APP: FIG_ICON("hello.icon"), a file beside the source made from an SVG by
/// tools/gen-app-icons.py hello --svg hello.svg --out hello.icon. Without it (and on a figOS before it) the icon is
/// FIG_APP's glyph on a disc of the seed's colour.
#define FIG_ICON(file) __asm__(".section .custom_section.figos_icon,\"\",@\n.incbin \"" file "\"\n.text\n")
#define FIG_EXPORT(name) __attribute__((export_name(#name)))
#define FIG_IMPORT(name) __attribute__((import_module("figos"), import_name(#name)))
#endif

// ----- colour roles (the app's scheme, from its seed: fig_theme_t) -----
enum {
    FIG_C_PRIMARY, FIG_C_ON_PRIMARY, FIG_C_PRIMARY_CONTAINER, FIG_C_ON_PRIMARY_CONTAINER, FIG_C_PRIMARY_DIM,
    FIG_C_TERTIARY, FIG_C_ON_TERTIARY, FIG_C_SURFACE_CONTAINER_LOW, FIG_C_SURFACE_CONTAINER, FIG_C_SURFACE_CONTAINER_HIGH,
    FIG_C_ON_SURFACE, FIG_C_ON_SURFACE_VARIANT, FIG_C_OUTLINE, FIG_C_OUTLINE_VARIANT, FIG_C_ERROR, FIG_C_ON_ERROR,
    FIG_C_ERROR_CONTAINER, FIG_C_ON_ERROR_CONTAINER, FIG_C_TRACK, FIG_C_SUCCESS, FIG_C_WARNING, FIG_C_INFO,
    FIG_C_BACKGROUND,                 // black
    FIG_C_SEED, FIG_C_SUCCESS_CONTAINER,   // (figOS of 2026-12-22 on; an older one draws them black)
    FIG_C_COUNT
};
/// A colour that is the user's content (their calendar's, a photo's) or a watch face's own palette, 0xRRGGBB, in place of
/// a role (face_aod's 60 % doesn't touch it: take a dimmer one there). An app's own parts take the roles. (With fig_list and the phone's services: an older figOS refuses those apps.)
#define FIG_RGB(rgb) (1 << 24 | (rgb))
// ----- type roles (Wear's type scale) -----
enum {
    FIG_T_DISPLAY_LARGE, FIG_T_DISPLAY_MEDIUM, FIG_T_DISPLAY_SMALL, FIG_T_TITLE_LARGE, FIG_T_TITLE_MEDIUM, FIG_T_TITLE_SMALL,
    FIG_T_LABEL_LARGE, FIG_T_LABEL_MEDIUM, FIG_T_LABEL_SMALL, FIG_T_BODY_LARGE, FIG_T_BODY_MEDIUM, FIG_T_BODY_SMALL,
    FIG_T_NUMERAL_EXTRA_LARGE, FIG_T_NUMERAL_LARGE, FIG_T_NUMERAL_MEDIUM, FIG_T_NUMERAL_SMALL, FIG_T_NUMERAL_EXTRA_SMALL,
    FIG_T_COUNT
};
enum { FIG_ALIGN_LEFT, FIG_ALIGN_CENTER, FIG_ALIGN_RIGHT, FIG_ALIGN_MIDDLE /* centred on (x, y) both ways */ };
// ----- icons (a stable subset of the OS's; the manifest names them in lower case: "play") -----
enum {
    FIG_I_NONE, FIG_I_CHECK, FIG_I_CLOSE, FIG_I_ADD, FIG_I_REMOVE, FIG_I_PLAY, FIG_I_PAUSE, FIG_I_STOP, FIG_I_REFRESH,
    FIG_I_SETTINGS, FIG_I_INFO, FIG_I_TIMER, FIG_I_LIST, FIG_I_EDIT, FIG_I_TROPHY, FIG_I_TARGET, FIG_I_GRID, FIG_I_BOLT,
    FIG_I_COFFEE, FIG_I_MUSIC_NOTE, FIG_I_LIGHTBULB, FIG_I_UNDO, FIG_I_SUNNY, FIG_I_LOCK,
    FIG_I_TIMELAPSE, FIG_I_RESTART, FIG_I_CENTER, FIG_I_COUNT
};
enum { FIG_DRAG_BEGIN, FIG_DRAG_MOVE, FIG_DRAG_END };
// errors (as fig_err.h)
#define FIG_OK 0
#define FIG_ERR_FULL (-5)             // the device's storage is full
#define FIG_ERR_TOO_BIG (-6)          // the value is longer than the buffer (cap bytes were copied)
#define FIG_ERR_ARG (-11)
#define FIG_ERR_QUOTA (-12)           // past the app's quota (256 KB): nothing written
#define FIG_ERR_NOT_FOUND (-13)
#define FIG_ERR_IO (-14)

// ----- drawing: 466 × 466 coordinates, through the screen's transform; inside draw() only -----
FIG_IMPORT(fill_rrect) void fig_fill_rrect(float x, float y, float w, float h, float r, int color, float alpha);
FIG_IMPORT(fill_circle) void fig_fill_circle(float cx, float cy, float r, int color, float alpha);
FIG_IMPORT(arc) void fig_arc(float cx, float cy, float r, float width, float deg0, float deg1, int color, float alpha);
FIG_IMPORT(line) void fig_line(float x0, float y0, float x1, float y1, float width, int color, float alpha);
/// Text in a type role at (x, top) aligned left, centred or right on x; FIG_ALIGN_MIDDLE centres it on (x, y). Its width.
FIG_IMPORT(text) float fig_text(int type, const char *s, int n, float x, float y, int align, int color, float alpha);
FIG_IMPORT(text_width) float fig_text_width(int type, const char *s, int n);
FIG_IMPORT(icon) void fig_icon(int icon, float cx, float cy, float size, int color, float alpha);
/// The EdgeButton at the bottom (the OS draws and hit-tests it; edge_tap() when tapped): a label (n 0: none), an icon.
FIG_IMPORT(edge_button) void fig_edge_button(const char *label, int n, int icon);
// ----- the screen and time -----
FIG_IMPORT(display_size) int fig_display_size(void);              // 466 (or 240 on the CrowPanel: coordinates stay 466)
FIG_IMPORT(now) double fig_now(void);                              // seconds since boot
FIG_IMPORT(clock) int fig_clock(void);                             // the local time: seconds since midnight (-1: not set)
FIG_IMPORT(clock_ms) int fig_clock_ms(void);                       // the same in milliseconds, for a hand that sweeps
FIG_IMPORT(wake_at) void fig_wake_at(double t);                    // frame() then, even with the screen off (-1: none)
FIG_IMPORT(keep_on) void fig_keep_on(int on);                      // keep the screen on while its screen shows
FIG_IMPORT(close) void fig_close(void);                            // leave its screen (as back)
FIG_IMPORT(log) void fig_log(const char *s, int n);                // a line in the device's log
// ----- the lights round the edge (the CrowPanel's five; count 0 without; fig_hw.h, design/os/leds.md) -----
// Each frame the picture changes: leds_begin, then points and arcs (radians clockwise from 12; rgb 0xRRGGBB, level
// 0…1, perceptual). The OS adds them as light, so a point between two lights is shared with no dip; the app owns the
// lights while its screen shows (leds_release lets go). Positions come from fig_leds_angle, never assumed.
FIG_IMPORT(leds_count) int fig_leds_count(void);
FIG_IMPORT(leds_angle) float fig_leds_angle(int i);                // where light i is (−1: none)
FIG_IMPORT(leds_begin) void fig_leds_begin(void);                  // the picture again: all dark, the app's own
FIG_IMPORT(leds_point) void fig_leds_point(float angle, int rgb, float level);
FIG_IMPORT(leds_arc) void fig_leds_arc(float angle, float half_width, int rgb, float level);
FIG_IMPORT(leds_release) void fig_leds_release(void);              // back to the OS's lights
/// A light shown at `shown` gliding to `target` (radians) over dt s: the short way round, 14/s (as the OS's).
static inline float fig_leds_glide(float shown, float target, float dt)
{
    float d = target - shown;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    float k = dt > 0 ? dt * 14 : 0;
    return shown + d * (1 - 1 / (1 + k + k * k / 2 + k * k * k / 6));   // ≈ 1 − e^−k (without libm)
}
// ----- its data: the store (keys 1–31 bytes, values ≤ 3,968; per app, kept through power cuts) and settings -----
FIG_IMPORT(store_get) int fig_store_get(const char *key, int klen, void *buf, int cap);   // length, or FIG_ERR_NOT_FOUND …
FIG_IMPORT(store_put) int fig_store_put(const char *key, int klen, const void *v, int len);   // FIG_OK or an error
FIG_IMPORT(store_delete) int fig_store_delete(const char *key, int klen);
FIG_IMPORT(setting_get) int fig_setting_get(const char *key, int klen, char *out, int cap);   // length, or -1
FIG_IMPORT(setting_set) int fig_setting_set(const char *key, int klen, const char *v, int vlen); // 1: kept

// ----- the watch: heart rate, GPS, health records, the phone, the motor (fig_health.h, fig_gps.h, fig_phone.h) -----
// FIG_ERR_UNSUPPORTED on a device without them. Heart rate, the records and the GPS are personal data (never log or
// send them): their start and read calls ask the user the first time, and answer FIG_ERR_DENIED until allowed. Start a
// sensor in enter() and stop it when leaving: it costs battery. With the screen off a started one goes on only while the app
// has a running task (fig_ongoing): a workout.
#define FIG_ERR_DENIED (-1)
#define FIG_ERR_OFFLINE (-2)
#define FIG_ERR_UNSUPPORTED (-10)
FIG_IMPORT(hr_start) int fig_hr_start(void);       // FIG_OK: measuring, or asking the user
FIG_IMPORT(hr_stop) void fig_hr_stop(void);
FIG_IMPORT(hr_bpm) int fig_hr_bpm(void);           // -1: no reading (not started, not allowed, none yet); 0: off the wrist
FIG_IMPORT(gps_start) int fig_gps_start(void);     // as hr_start
FIG_IMPORT(gps_stop) void fig_gps_stop(void);
/// out: lat, lon (degrees), altitude (m), satellites. 1: a fix, 0: still looking, -1: off or not allowed.
FIG_IMPORT(gps_get) int fig_gps_get(double *out, int bytes);
// today's records as ints: FIG_H_KCAL, _GOAL, _HR_MIN, _HR_MAX, then 24 per row from FIG_H_ROW(row) (FIG_H_HR_LO … _STRESS_HI;
// 0: no record that hour)
enum { FIG_H_KCAL, FIG_H_GOAL, FIG_H_HR_MIN, FIG_H_HR_MAX, FIG_H_HOURS_AT };
enum { FIG_H_HR_LO, FIG_H_HR_HI, FIG_H_SPO2_LO, FIG_H_SPO2_HI, FIG_H_STRESS_LO, FIG_H_STRESS_HI };
#define FIG_H_ROW(row) (FIG_H_HOURS_AT + 24 * (row))
enum { FIG_H_STEPS = FIG_H_HOURS_AT + 6 * 24, FIG_H_STEPS_GOAL, FIG_H_DISTANCE_M,
       FIG_H_ACTIVE_MIN, FIG_H_ACTIVE_GOAL, FIG_H_STAND, FIG_H_STAND_GOAL, FIG_H_ACTIVITY_HOURS_AT };
enum { FIG_H_STEPS_H, FIG_H_KCAL_H, FIG_H_ACTIVE_H, FIG_H_STAND_H };
#define FIG_H_ACTIVITY_ROW(row) (FIG_H_ACTIVITY_HOURS_AT + 24 * (row))
#define FIG_HEALTH_INTS (FIG_H_ACTIVITY_HOURS_AT + 4 * 24)
// Activity totals and hourly rows are appended to preserve the original health_today buffer layout. An older, shorter
// buffer still gets the heart-rate, SpO2 and stress rows; FIG_HEALTH_INTS includes the full day's activity records.
FIG_IMPORT(health_today) int fig_health_today(int *out, int bytes);   // FIG_OK, FIG_ERR_DENIED …
/// the last night: valid, start, end (UTC), n, then n × (kind 0…3, seconds) (fig_health.h: kinds aren't named yet)
#define FIG_SLEEP_INTS (4 + 2 * 50)
FIG_IMPORT(health_sleep) int fig_health_sleep(int *out, int bytes);
FIG_IMPORT(phone_linked) int fig_phone_linked(void);
FIG_IMPORT(media_state) int fig_media_state(void);  // -1: none; bit 0 available, bit 1 playing
FIG_IMPORT(media_text) int fig_media_text(int artist, char *out, int cap);   // the title (0) or artist (1): length, -1 none
enum { FIG_MEDIA_PLAY = 1, FIG_MEDIA_PAUSE, FIG_MEDIA_PREVIOUS, FIG_MEDIA_NEXT, FIG_MEDIA_VOLUME_UP, FIG_MEDIA_VOLUME_DOWN };
FIG_IMPORT(media_cmd) int fig_media_cmd(int cmd);  // FIG_OK, FIG_ERR_OFFLINE …
// the phone's forecast as ints (°C; a code is the phone app's, 1…26): FIG_W_TEMP … FIG_W_RECEIVED, then 24 × (temp, code)
// from FIG_W_HOURS_AT (hour i is (first hour + i) % 24; -999: none), then 7 × (lo, hi, code) from FIG_W_DAYS_AT
enum { FIG_W_TEMP, FIG_W_CODE, FIG_W_FIRST_HOUR, FIG_W_SUNRISE, FIG_W_SUNSET, FIG_W_RECEIVED, FIG_W_HOURS_AT };
#define FIG_W_DAYS_AT (FIG_W_HOURS_AT + 2 * 24)
#define FIG_WEATHER_INTS (FIG_W_DAYS_AT + 3 * 7)
FIG_IMPORT(weather_get) int fig_weather_get(int *out, int bytes);       // FIG_OK, FIG_ERR_NOT_FOUND (none)
FIG_IMPORT(weather_city) int fig_weather_city(char *out, int cap);      // length, -1 none
// ----- all from here to fig_vibrate: figOS of 2026-12-22 on (an older one refuses an app that uses them) -----
/// Its top bar's button at 12 o'clock (label, FIG_I_* or 0), which brings its menu down; time 1: the clock beside it.
FIG_IMPORT(top_bar) void fig_top_bar(const char *label, int n, int icon, int time);
FIG_IMPORT(menu_row) void fig_menu_row(const char *label, int n, const char *sub, int sn, int icon);   // in menu_item()
enum { FIG_ROW_CHOICE, FIG_ROW_SWITCH, FIG_ROW_ACTION, FIG_ROW_SUBMENU, FIG_ROW_INFO, FIG_ROW_ON = 8, FIG_ROW_APART = 16 };
#define FIG_ROW_OPENS(m) (FIG_ROW_SUBMENU | (m) << 8)              // the submenu m (more than its own menu's number)
FIG_IMPORT(wedge) void fig_wedge(float cx, float cy, float r, float deg0, float deg1, int color, float alpha);   // a pie slice
FIG_IMPORT(confirm) void fig_confirm(int ok, const char *s, int n);   // the ConfirmationDialog, while its screen shows
FIG_IMPORT(date) int fig_date(void);                               // yyyymmdd (0: not set)
FIG_IMPORT(notify) void fig_notify(const char *title, int tn, const char *text, int n);   // one in 4 s; a tap opens the app
FIG_IMPORT(alarm) void fig_alarm(float gain);                      // the alarm's chime (0…2.5), from frame() too; one in 4 s
/// A running task as a chip on every face: progress 0…1 (< 0: over), the time it ends (fig_now; 0: none), an icon and a
/// status ("%T": the time left). Only an app with a frame(). fig_ongoing_progress moves it.
FIG_IMPORT(ongoing) void fig_ongoing(float progress, double count_to, int icon, const char *status, int n);
FIG_IMPORT(ongoing_progress) void fig_ongoing_progress(float progress);
/// In face(): the value between lo and hi, counting down to count_to (0: no) or a text (≤ 7 characters).
FIG_IMPORT(face_value) void fig_face_value(float v, float lo, float hi, double count_to, int icon, const char *s, int n);
/// For a face: the user's 24-hour setting (1), and the battery: % | 256 while charging (-1: none, or not known). Added
/// with face_draw: a figOS before it refuses an app that uses them.
FIG_IMPORT(clock_24h) int fig_clock_24h(void);
FIG_IMPORT(battery) int fig_battery(void);
FIG_IMPORT(face_changed) void fig_face_changed(void);              // ask face() again (a countdown needs no asking)
FIG_IMPORT(swipe_content) void fig_swipe_content(int on);          // 1: left-to-right swipes are drag()'s too, not back (the
                                                                   // left edge's back stays); in enter()
enum { FIG_SFX_CLICK, FIG_SFX_SUCCESS, FIG_SFX_FAILURE, FIG_SFX_START };
FIG_IMPORT(sfx) void fig_sfx(int kind);                            // while its screen shows
FIG_IMPORT(imu_start) int fig_imu_start(int hz);                   // FIG_OK, or no sensor; stop it when it isn't needed
FIG_IMPORT(imu_stop) void fig_imu_stop(void);
/// The acceleration in g, in the screen's axes: x to 3 o'clock, y to 12, z out of the glass. 1: read, 0: none yet
FIG_IMPORT(imu_get) int fig_imu_get(float *xyz, int bytes);
FIG_IMPORT(vibrate) void fig_vibrate(int ms, float strength);           // one buzz (≤ 2000 ms, 0…1); nothing without a motor
// ----- all from here to the helpers: figOS with the phone's services (an older one refuses an app that uses them) -----
/// Wear's list for the round screen, over what draw() drew: the OS scrolls it (a finger, the crown), shrinks its rows at
/// the edges and shows the scroll indicator. rows: each one's height, 414 wide with corners of 36 (r in list_row; a shape
/// drawn 0, 0, w, h, r fits), or minus the height of a header, 320 wide with none; 64 rows at most, none: no list. top:
/// the row to begin at, -1 to stay where it is. Not in draw(). Vertical drags are the list's, not drag()'s.
FIG_IMPORT(list) void fig_list(const int *rows, int bytes, int top);
/// Text wrapped to w in at most `lines` lines (the last ends in …), its box's top-left at (x, y). Its height; outside
/// draw() it only measures (a row's height).
FIG_IMPORT(text_box) float fig_text_box(int type, const char *s, int n, float x, float y, float w, int lines, int align, int color, float alpha);
/// The phone's services (the calendar, …): FMC Companion's mini-app RPC, protocol R1 (its docs/miniapp-rpc.md). send: a
/// request, "R1Q" id method args, ≤ 128 bytes, only while its screen shows; the OS tells the phone which app asks, and the
/// user allows it there. FIG_OK (on its way: no promise of an answer), FIG_ERR_BUSY (try in a moment), FIG_ERR_OFFLINE …
/// recv: the next reply ("R1A" …) for this app: its length, 0 for none yet. Ask it each step(). "R1C" (3 bytes) comes on
/// its own: the user changed the app's settings on the phone (storage.get, 0x60, reads them); it may get lost, so read them
/// in enter() too.
#define FIG_PHONE_MSG 128
#define FIG_ERR_BUSY (-7)
FIG_IMPORT(phone_send) int fig_phone_send(const void *msg, int n);
FIG_IMPORT(phone_recv) int fig_phone_recv(void *msg, int cap);

// ----- from here to the helpers: a face's dial and slots (an older figOS refuses an app that uses them) -----
/// A short text on the circle r round the middle of the glass, its middle at `deg` (as fig_arc: 0 to the right, clockwise),
/// its capitals centred on r, upright on both halves: a dial's numerals.
FIG_IMPORT(text_arc) void fig_text_arc(int type, const char *s, int n, float r, float deg, int color, float alpha);
/// In face_draw(): a slot for a value the user picks (hold the face, Edit; the OS lists what the apps give, draws it, opens
/// it on a tap and keeps the choice). i 0…2, a circle d across at (cx, cy); it may move between frames (with a hand).
/// def, n: what it shows until the user picks ("sys.battery", "sys.date", "heart.app", …; n 0: nothing). accent on disc, a
/// ring round it; a value with a range as a ring of ticks; FIG_C_BACKGROUND as disc: neither, and a plain arc. 1: something shows there. d 0: only that answer, to lay the
/// face out first (while the slots are edited every one is there). Not in face_aod(): 0.
FIG_IMPORT(face_slot) int fig_face_slot(int i, float cx, float cy, float d, const char *def, int n, int accent, int disc, int ring);
/// The face's palettes (in face_draw() and face_aod(), first and every time): a colour for each (FIG_RGB or a role), 8 at
/// most, that stands for it when the user picks one (hold the face, Edit: a swipe, the crown or a tap on its dot).
/// bytes: sizeof colors. The one picked, 0 until then; the OS keeps it.
FIG_IMPORT(face_palette) int fig_face_palette(const int *colors, int bytes);
/// A ring that turns round the face smoothly (from fig_clock_ms): draw it in the export face_moving(), called after
/// face_draw() and over it, and say here, in face_draw(), every time, what face_moving() keeps to: outside the circle r
/// round the middle, and the box (w 0: none), where face_draw() draws nothing. While the rest stands still a frame is
/// face_moving() alone, some 3 times cheaper.
FIG_IMPORT(face_ring) void fig_face_ring(float r, float x, float y, float w, float h);

// ----- from here to the helpers: the microphone (figOS of 2026-12-28 on; an older one refuses an app that uses it) -----
/// Records while its screen is in front (the system stops it otherwise and shows that the mic is on), up to 30 s. The user
/// is asked the first time: FIG_ERR_DENIED until they allowed it (call it again on the next tap). FIG_ERR_BUSY: taken.
FIG_IMPORT(mic_start) int fig_mic_start(void);
/// 1: someone spoke, 0: silence, FIG_ERR_NOT_FOUND: nothing was recording (the system stopped it).
FIG_IMPORT(mic_stop) int fig_mic_stop(void);
FIG_IMPORT(mic_level) float fig_mic_level(void);                   // 0…1 while it records; -1: it doesn't
/// The recording's samples from the at-th on, 16 kHz mono, while it runs (the first second comes late) and for some seconds
/// after the stop: how many were copied, 0 for none (yet).
FIG_IMPORT(mic_read) int fig_mic_read(int at, int16_t *out, int bytes);

// ----- helpers (no libc needed) -----
static inline int fig_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
/// v in decimal into b (≥ 12 bytes); its length.
static inline int fig_itoa(int v, char *b)
{
    char t[12]; int n = 0, k = 0; unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) b[k++] = '-';
    while (n) b[k++] = t[--n];
    b[k] = 0;
    return k;
}
#define FIG_S(lit) (lit), (int)(sizeof(lit) - 1)            // a literal as (pointer, length)
