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
#define FIG_EXPORT(name)
#define FIG_IMPORT(name)
#else
#define FIG_APP(id, name, seed, icon) \
    __asm__(".section .custom_section.figos_app,\"\",@\n.ascii \"abi=1\\nid=" id "\\nname=" name "\\nseed=" seed "\\nicon=" icon "\\n\"\n.text\n")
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
    FIG_C_COUNT
};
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
    FIG_I_COFFEE, FIG_I_MUSIC_NOTE, FIG_I_LIGHTBULB, FIG_I_UNDO, FIG_I_SUNNY, FIG_I_LOCK, FIG_I_COUNT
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
