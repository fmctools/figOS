// Level: a spirit level from the IMU service (imu.h), drawn on the cross pad (fig_pad_t, in its cream field: two
// orange lines and one orange dot, 2026-11-02). Lying flat the dot goes to the raised side (10° at the pad's edge)
// and sits on the crossing within 0.5°; stood on an edge it reads
// the edge's angle in degrees (Auto picks by how it's held, or the menu fixes one). A click when it's level (within
// 0.5°), a hold to freeze the reading (touch and hold the screen, or press the top button; again to let go), and Set
// zero (calibrate on a surface you know is level) in the app menu. figOS's reference app for the IMU service: the
// sensor is started while the screen shows and stopped when it doesn't (the screen left, or locked).
//
// Settings keys: lvl.mode (0 auto, 1 flat, 2 edge), lvl.zx, lvl.zy, lvl.ze (the zero, degrees ×100).
#include "level.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "figos.h"

#define C 233.0f
#define PI_F 3.14159265f
#define DEG (180 / PI_F)

#define FULL_SCALE 10.0f                   // degrees of tilt that put the dot at the pad's edge
#define PAD_R 178.0f                       // the cross pad (cross pad)
#define LEVEL_DEG 0.5f                     // "level": within this (the click, the colour)
#define REARM_DEG 0.8f

enum { MODE_AUTO, MODE_FLAT, MODE_EDGE };
static int mode;                           // the user's choice
static bool edgeNow;                       // what shows (Auto: by how it's held)
static float zx, zy, ze;                   // the zero (degrees)
static int imu = -1;
static fig_imu_t m;
static bool have;
static float tx, ty;                       // tilt x (3 o'clock up +), y (12 o'clock up +)
static float rawEdge;                      // on an edge: the angle of "up" in the glass's plane, unfolded (−180…180)
static float sx, sy, sr;                   // what shows: moves only past a 0.15° deadband, so a level at rest sends nothing
static bool frozen, isLevel, armed = true;
static float fx, fy, fr; static bool fEdge;   // the frozen reading

// The edge reading. The horizon is drawn at the unfolded angle, so it turns continuously all the way round; the number is
// the distance to the nearest side (folded to ±45°). (2026-10-17: both used the folded angle, so at 45° the fold
// flipped from +45 to −45 and the line jumped 90°.)
static float fold45(float r) { return r - 90 * roundf(r / 90); }

static const fig_screen_t MAIN;

// ===== the sensor: on while MAIN shows and the screen is on =====

static void sensor_follow(void)
{
    bool want = fig_nav_has(&MAIN) && fig_nav_top() == &MAIN && !fig_locked();
    if (want && imu < 0) { imu = fig_imu_start(&LEVEL_APP, 30, 2); have = false; }
    if (!want && imu >= 0) { fig_imu_stop(imu); imu = -1; }
    fig_screen_keep_on(&LEVEL_APP, want);                // measuring: the screen stays on (API 1.18)
}

static float wrap180(float d) { while (d > 180) d -= 360; while (d < -180) d += 360; return d; }

static void read_sensor(void)
{
    if (imu < 0 || !fig_imu_get(imu, &m)) return;
    have = true;
    // flat: the tilt about each axis, from where gravity points (the high side's axis reads +)
    tx = atan2f(m.ax, m.az) * DEG - zx;
    ty = atan2f(m.ay, m.az) * DEG - zy;
    // on an edge: the angle of "up" in the glass's plane, 0 with 12 o'clock up; folded to the nearest side (±45°)
    rawEdge = wrap180(atan2f(m.ax, m.ay) * DEG - ze);
    // Auto: on an edge once the glass is within 50° of vertical, flat again past 40° (hysteresis)
    float glassTilt = acosf(fminf(1, fabsf(m.az) / sqrtf(m.ax * m.ax + m.ay * m.ay + m.az * m.az + 1e-6f))) * DEG;
    if (mode == MODE_AUTO) edgeNow = edgeNow ? glassTilt > 40 : glassTilt > 50;
    else edgeNow = mode == MODE_EDGE;
}

static float off_level(void) { return edgeNow ? fabsf(fold45(sr)) : sqrtf(sx * sx + sy * sy); }

static void on_frame(float dt)
{
    (void)dt;
    sensor_follow();
    read_sensor();
    if (!have || frozen) return;
    if (fabsf(tx - sx) >= 0.15f || fabsf(ty - sy) >= 0.15f) { sx = tx; sy = ty; }
    if (fabsf(wrap180(rawEdge - sr)) >= 0.15f) sr = rawEdge;
    float d = off_level();
    bool lv = d < LEVEL_DEG;
    if (lv && armed) { fig_sfx(FIG_SFX_CLICK); armed = false; }      // a click as it comes level
    if (d > REARM_DEG) armed = true;
    isLevel = lv;
}

// ===== the menu: Auto / Flat / Edge, Set zero, Clear zero =====

static void save_zero(void)
{
    char b[16];
    snprintf(b, sizeof b, "%d", (int)lroundf(zx * 100)); fig_settings_set(&LEVEL_APP, "lvl.zx", b);
    snprintf(b, sizeof b, "%d", (int)lroundf(zy * 100)); fig_settings_set(&LEVEL_APP, "lvl.zy", b);
    snprintf(b, sizeof b, "%d", (int)lroundf(ze * 100)); fig_settings_set(&LEVEL_APP, "lvl.ze", b);
}
static bool zeroed(void) { return zx != 0 || zy != 0 || ze != 0; }

static void clear_yes(void *ctx) { (void)ctx; zx = zy = ze = 0; save_zero(); fig_confirm_show(true, "Zero cleared", &LEVEL_APP); }
static void zero_yes(void *ctx)
{
    (void)ctx;
    if (!have) { fig_confirm_show(false, "No reading", &LEVEL_APP); return; }
    // the zero is what it reads now (plus the old zero): this surface is level from now on
    if (edgeNow) ze += fold45(rawEdge); else { zx += tx; zy += ty; }
    save_zero();
    frozen = false;
    fig_confirm_show(true, "Zero set", &LEVEL_APP);
    fig_sfx(FIG_SFX_SUCCESS);
}

static int menu_count(void) { return zeroed() ? 5 : 4; }
static void menu_item(int i, fig_menu_item_t *o)
{
    static const char *const L[] = { "Auto", "Flat", "Edge", "Set zero", "Clear zero" };
    static const char *const S[] = { "As you hold it", "Bubble level", "Edge angle", "On a level surface", "Factory zero" };
    static const int I[] = { FIG_ICON_REFRESH, FIG_ICON_TARGET, FIG_ICON_STRAIGHTEN, FIG_ICON_CENTER_FOCUS, FIG_ICON_RESTART };
    o->label = L[i]; o->sub = S[i]; o->icon = I[i];
    o->checked = i == mode;
    if (i >= 3) { o->kind = FIG_MENU_ACTION; o->apart = i == 3; }   // the zero: set apart from the modes
}
static void menu_pick(int i)
{
    if (i <= MODE_EDGE) {
        mode = i;
        char b[12]; snprintf(b, sizeof b, "%d", mode); fig_settings_set(&LEVEL_APP, "lvl.mode", b);
        if (mode != MODE_AUTO) edgeNow = mode == MODE_EDGE;
    } else if (i == 3) {
        fig_alert_open(&(fig_alert_t){ .app = &LEVEL_APP, .icon = FIG_ICON_CENTER_FOCUS, .title = "Set zero?",
                                       .text = edgeNow ? "Stand the device on an edge you know is level."
                                                       : "Lay the device on a surface you know is level.",
                                       .on_confirm = zero_yes });
    } else {
        fig_alert_open(&(fig_alert_t){ .app = &LEVEL_APP, .icon = FIG_ICON_CENTER_FOCUS, .title = "Clear zero?",
                                       .text = "Level reads against the device's own flat again.", .on_confirm = clear_yes });
    }
}
static const fig_menu_t MENU = { .app = &LEVEL_APP, .title = "Modes", .count = menu_count,
                                 .item = menu_item, .pick = menu_pick };
/// The top bar, as every app's (Pomodoro's is the reference): one blind button at 12 o'clock, the mode; no clock (only
/// time-related apps show it); its blind (fit: four rows take the whole screen, the handle kept): the modes and the zero. The OS draws, presses
/// and opens it.
static fig_top_bar_t bar;
static const fig_top_bar_t *bar_now(void)
{
    bool edge = frozen ? fEdge : edgeNow;
    bar = (fig_top_bar_t){ .n = 1, .slot = {
        { .kind = FIG_SLOT_BLIND, .label = frozen ? "Held" : edge ? "Edge" : "Flat", .menu = &MENU } } };
    return &bar;
}

// ===== the screen =====

static double downAt = -1;                 // a finger down off the selector (a hold freezes)
static bool holdDone;

static void toggle_freeze(void)
{
    if (!frozen && !have) return;
    frozen = !frozen;
    if (frozen) { fx = sx; fy = sy; fr = sr; fEdge = edgeNow; }
    fig_sfx(frozen ? FIG_SFX_ARMED : FIG_SFX_CLICK);
}

static void pad_follow(float dt);
static void main_step(float dt)
{
    if (downAt >= 0 && !holdDone && fig_now() - downAt > 0.5) { holdDone = true; toggle_freeze(); }
    pad_follow(dt);
}

/// Degrees as the screen writes them: one decimal, "0.0°" never "-0.0°".
static void deg_text(char *b, size_t n, float d)
{
    float r = roundf(d * 10) / 10;
    if (r == 0) r = 0;
    snprintf(b, n, "%.1f°", r);
}

// The look: the cross pad in its cream field (fig_field FIG_FIELD_PAD): the dot is the reading, the horizontal line
// the horizon on an edge (the vertical one fades out, two marks at 3 and 9 come in), the reading under the pad, in the
// field's orange when it's level. Quantised to a tenth of a degree and a deadband before that: a level at rest sends
// nothing.
static fig_pad_t P;
static float padX, padY;
static char reading[24];
static bool readingLv;                     // the reading is "Level": in the field's orange
static int readingChg;
static fig_spring_t edgeK;                 // 0 flat … 1 on an edge: the vertical line out, the marks in

static void pad_enter(void)
{
    padX = padY = 0;
    P = (fig_pad_t){ .mode = FIG_XYPAD_DRIVEN, .x = &padX, .y = &padY, .r = PAD_R, .field = FIG_FIELD_PAD };
    fig_pad_init(&P);
    fig_spring_init(&edgeK, edgeNow ? 1 : 0, FIG_SPRING_WEAR_DEFAULT_EFFECTS, 0.005f);
    reading[0] = 0; readingChg = 2;
}

static void pad_follow(float dt)
{
    bool edge = frozen ? fEdge : edgeNow;
    float x = frozen ? fx : sx, y = frozen ? fy : sy, r = frozen ? fr : sr;
    x = roundf(x * 10) / 10; y = roundf(y * 10) / 10; r = roundf(r * 10) / 10;
    bool lv = frozen ? (edge ? fabsf(fold45(r)) : sqrtf(x * x + y * y)) < LEVEL_DEG : isLevel;
    if (!have && !frozen) lv = false;
    if (edge) {
        // the horizon at the unfolded angle, turning the short way round from where it is
        float cur = P.st.la.target, to = lv ? 90 * roundf(r / 90) : r;
        float d = to - cur; while (d > 180) d -= 360; while (d < -180) d += 360;
        fig_pad_drive(&P, 0, 0, cur + d, 0);
    } else {
        float m = sqrtf(x * x + y * y), k = m > 0 ? fminf(1, m / FULL_SCALE) / m : 0;
        fig_pad_drive(&P, lv ? 0 : x * k, lv ? 0 : -y * k, 0, 1);
    }
    fig_spring_to(&edgeK, edge ? 1 : 0);
    fig_spring_step(&edgeK, dt);
    fig_pad_step(&P, dt);
    char t[24], d[16];
    if (!have && !frozen) snprintf(t, sizeof t, "%s", fig_imu_present() ? "Reading the sensor" : "No motion sensor");
    else if (lv) snprintf(t, sizeof t, "%sLevel", frozen ? "Held " : "");
    else { deg_text(d, sizeof d, edge ? fabsf(fold45(r)) : sqrtf(x * x + y * y)); snprintf(t, sizeof t, "%s%s", frozen ? "Held " : "", d); }
    if (strcmp(t, reading) || lv != readingLv) { strcpy(reading, t); readingLv = lv; readingChg = 2; } else if (readingChg) readingChg--;
}

static void main_draw(const fig_xf_t *f, float a) { }

static void main_moving(const fig_xf_t *f, float a)
{
    const fig_field_t *F = fig_field(FIG_FIELD_PAD);
    fig_pad_draw(f, a, &P);
    float e = edgeK.value;
    if (e > 0.01f) {                          // on an edge: two marks at 3 and 9 o'clock, the level the horizon meets
        fig_gfx_line(FIG_X(f, C + 188), FIG_Y(f, C), FIG_X(f, C + 206), FIG_Y(f, C), 3 * f->k, F->vivid, a * e);   // figos-lint: allow (through FIG_X/FIG_Y and f->k)
        fig_gfx_line(FIG_X(f, C - 206), FIG_Y(f, C), FIG_X(f, C - 188), FIG_Y(f, C), 3 * f->k, F->vivid, a * e);   // figos-lint: allow (through FIG_X/FIG_Y and f->k)
    }
    fig_circ_text(&FIG_TYPE_TITLE_SMALL, reading, f, C, 436, 1, readingLv ? F->vivid : F->onSurface, a);
}

static bool main_box(int b[4])
{
    bool on = fig_pad_moving_box(&P, b);
    int q[4] = { 0, 0, 0, 0 };
    if (readingChg) { q[0] = (int)C - 110; q[1] = 416; q[2] = (int)C + 110; q[3] = 456; }
    if (fig_spring_moving(&edgeK)) { q[0] = 20; q[2] = 446; q[1] = (int)C - 6; if (!readingChg) q[3] = (int)C + 6; }
    if (q[2] > q[0]) {
        if (!on) { memcpy(b, q, sizeof q); on = true; }
        else { if (q[0] < b[0]) b[0] = q[0]; if (q[1] < b[1]) b[1] = q[1]; if (q[2] > b[2]) b[2] = q[2]; if (q[3] > b[3]) b[3] = q[3]; }
    }
    return on;
}

static void main_press(float x, float y, bool down)
{
    if (down) { downAt = fig_now(); holdDone = false; }
    if (!down) downAt = -1;
}
static void main_tap(float x, float y)
{
    if (holdDone) return;                               // the hold already acted
    if (frozen) toggle_freeze();                        // a tap lets a held reading go
}
static bool main_drag(int phase, int axis, float dx, float dy, float v) { downAt = -1; return false; }
static bool main_top(void) { toggle_freeze(); return true; }

static const fig_screen_t MAIN = { .name = "level", .app = &LEVEL_APP, .enter = pad_enter, .step = main_step, .draw = main_draw,
                                   .draw_moving = main_moving, .moving_box = main_box, .press = main_press, .tap = main_tap,
                                   .drag = main_drag, .top_press = main_top, .top_bar = bar_now, .field = FIG_FIELD_PAD };

// ===== the app =====

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    frozen = false;
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}
static void on_lock(void) { if (imu >= 0) { fig_imu_stop(imu); imu = -1; } }

static float load_deg(const char *k) { char b[16]; return fig_settings_get(&LEVEL_APP, k, b, sizeof b) ? atoi(b) / 100.0f : 0; }
// the console (the scenarios'): level freeze; level zero (as Set zero confirmed)
static void cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && !strncmp(a, "freeze", 6)) toggle_freeze();
    else if (a && !strncmp(a, "zero", 4)) zero_yes(NULL);
}
static void on_start(void)
{
    char b[4];
    mode = fig_settings_get(&LEVEL_APP, "lvl.mode", b, sizeof b) ? atoi(b) : MODE_AUTO;
    if (mode < 0 || mode > MODE_EDGE) mode = MODE_AUTO;
    zx = load_deg("lvl.zx"); zy = load_deg("lvl.zy"); ze = load_deg("lvl.ze");
    fig_console_add("level", cmd);
}

extern const fig_app_icon_t LEVEL_ICON;      // level_icon.c (tools/gen-app-icons.py, design/round-shell/icons/level.svg)
const fig_app_t LEVEL_APP = {
    .needs = FIG_HW_IMU, /* left out on a board without a motion sensor */ .icon_image = &LEVEL_ICON,
    .id = "level", .name = "Level", .icon = FIG_ICON_TARGET, .seed = 0xD97757,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .on_lock = on_lock,
};
