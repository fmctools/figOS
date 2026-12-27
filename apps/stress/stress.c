// Stress: the system's latest score, today by hour (each hour's lowest to highest as a bar), and a measurement now.
// The score is the watch's own (fig_health.h): beat-to-beat variation, but also yesterday's sleep and steps, so the app
// says what the number is called and doesn't tell anyone how they feel.
#include "stress.h"

#include <stdio.h>

static const fig_screen_t MAIN;
static fig_health_day_t day;
static fig_measure_state_t ms;                              // this app's measurement
static bool shown;                                          // MAIN was in front last frame
static int value;                                           // its answer

static bool allowed(void) { return fig_permission(&STRESS_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }
static bool showing(void) { return fig_nav_top() == &MAIN && !fig_locked(); }
static bool measuring(void) { return ms == FIG_MEASURE_RUNNING; }

static void on_frame(float dt)
{
    (void)dt;
    bool on = showing();
    if (!on && shown) { fig_measure_stop(&STRESS_APP); ms = FIG_MEASURE_IDLE; fig_comp_changed("stress.app"); }   // (the slot: a new reading)
    shown = on;
    fig_screen_keep_on(&STRESS_APP, measuring());            // (with it off the measurement stops)
}
static void enter(void)
{
    ms = FIG_MEASURE_IDLE;
}
static void step(float dt)
{
    (void)dt;
    if (!allowed()) return;
    fig_measure_state_t was = ms;
    ms = fig_measure_get(&STRESS_APP, &value);
    if (was == FIG_MEASURE_RUNNING && ms != was && ms != FIG_MEASURE_IDLE) fig_sfx(ms == FIG_MEASURE_DONE ? FIG_SFX_SUCCESS : FIG_SFX_FAILURE);
    fig_health_today(&STRESS_APP, &day);                     // (the OS reads the records every 5 s)
}
static int latest(void) { return ms == FIG_MEASURE_DONE ? value : day.stress_last; }
static const char *level(int v) { return v < 30 ? "Relaxed" : v < 60 ? "Normal" : v < 80 ? "Medium" : "High"; }   // (the system's bounds)

// ----- today by hour: each hour's lowest to highest -----
#define PITCH 11.0f
#define BAR 8.0f
#define CH_X (FIG_REF_C - 12 * PITCH)
#define CH_Y 196.0f                                         // the plot's top and height
#define CH_H 72.0f
static void draw_day(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    int lo = 0, hi = 0;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        if (!day.stress_hi[i]) continue;
        if (!lo || day.stress_lo[i] < lo) lo = day.stress_lo[i];
        if (day.stress_hi[i] > hi) hi = day.stress_hi[i];
    }
    const float base = 0, span = 100 - base;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        float x = CH_X + i * PITCH + (PITCH - BAR) / 2;
        if (!day.stress_hi[i]) { fig_rrect(f, x, CH_Y + CH_H - BAR, BAR, BAR, FIG_RADIUS_FULL(BAR), th->surfaceContainerHigh, a); continue; }
        float y0 = CH_Y + CH_H * (1 - (day.stress_hi[i] - base) / span), y1 = CH_Y + CH_H * (1 - (day.stress_lo[i] - base) / span);
        if (y1 - y0 < BAR) y0 = y1 - BAR;
        fig_rrect(f, x, y0, BAR, y1 - y0, FIG_RADIUS_FULL(BAR), th->vivid, a);
    }
    for (int i = 0; i <= 18; i += 6) {
        char t[4];
        snprintf(t, sizeof t, "%d", i);
        fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, CH_X + (i + 0.5f) * PITCH, CH_Y + CH_H + 18, th->onSurfaceVariant, a);
    }
    char r[32] = "No readings today";
    if (hi) snprintf(r, sizeof r, "%d\u2013%d today", lo, hi);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, r, f, FIG_REF_C, CH_Y + CH_H + 50, th->onSurface, a);
}

#define ICON FIG_ICON_SIZE_XL
#define TOP_Y 98.0f                                         // the value's middle
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed()) {
        fig_icon(f, FIG_ICON_STRESS, FIG_REF_C, 160, ICON, th->outline, a);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Health data is off", f, FIG_REF_C, 232, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Allow it in Settings \u203A Apps", f, FIG_REF_C, 270, th->onSurfaceVariant, a);
        return;
    }
    int v = measuring() ? 0 : latest();
    char b[8] = "--";
    if (v) snprintf(b, sizeof b, "%d", v);
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_MEDIUM;
    float w = fig_text_width(st, b), x = FIG_REF_C - (ICON + FIG_SPACE_S + w) / 2;
    if (!measuring()) fig_icon(f, FIG_ICON_STRESS, x + ICON / 2, TOP_Y, ICON, v ? th->vivid : th->outline, a);
    fig_text_mid(st, b, f, x + ICON + FIG_SPACE_S + w / 2, TOP_Y, v ? th->onSurface : th->onSurfaceVariant, a);
    const char *say = measuring() ? "Keep your wrist still" : ms == FIG_MEASURE_FAILED ? "Couldn't measure"
                    : ms == FIG_MEASURE_OFF_WRIST ? "Not on your wrist" : v ? level(v) : "Not measured yet";
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, say, f, FIG_REF_C, 160, th->onSurfaceVariant, a);
    draw_day(f, a);
}
// while it measures: the loading indicator in the icon's place
static float load_x(void) { return FIG_REF_C - (ICON + FIG_SPACE_S + fig_text_width(&FIG_TYPE_NUMERAL_MEDIUM, "--")) / 2 + ICON / 2; }
static void moving(const fig_xf_t *f, float a) { if (measuring()) fig_loading(f, a, load_x(), TOP_Y, FIG_LOADING_S, false); }
static bool box(int b[4]) { return measuring() && fig_loading_box(load_x(), TOP_Y, FIG_LOADING_S, b); }

static const char *edge(int *icon, bool *tonal)
{
    (void)icon;
    *tonal = measuring();
    return !allowed() ? NULL : measuring() ? "Stop" : "Measure";
}
static void edge_tap(void)
{
    if (measuring()) fig_measure_stop(&STRESS_APP);
    else fig_measure_start(&STRESS_APP, FIG_MEASURE_STRESS);
}

static const fig_screen_t MAIN = { .name = "stress", .app = &STRESS_APP, .enter = enter, .step = step, .draw = draw,
                                   .draw_moving = moving, .moving_box = box, .edge_action = edge, .edge_tap = edge_tap };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- its tile: the latest reading over today by hour; Measure opens the app measuring -----
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed() || fig_health_today(&STRESS_APP, &day) != FIG_OK) {
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Health data is off", f, FIG_REF_C, 225, th->onSurfaceVariant, a);
        return;
    }
    char b[8] = "--";
    if (day.stress_last) snprintf(b, sizeof b, "%d", day.stress_last);
    fig_text_mid(&FIG_TYPE_NUMERAL_SMALL, b, f, FIG_REF_C, 146, day.stress_last ? th->onSurface : th->onSurfaceVariant, a);
    draw_day(f, a);
}
static const char *tile_button(int *icon) { (void)icon; return allowed() ? "Measure" : NULL; }
static void tile_measure(void)
{
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(FIG_REF_C, FIG_REF_H - 56, 56);        // (out of the button)
    on_open();
    fig_measure_start(&STRESS_APP, FIG_MEASURE_STRESS);
}
static const fig_tile_t TILE = { .draw = tile_draw, .button = tile_button, .on_button = tile_measure };

// ----- the face: the latest reading (nothing is measured for it) -----
static bool last_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_STRESS;
    fig_health_day_t t;
    if (!allowed() || fig_health_today(&STRESS_APP, &t) != FIG_OK || !t.stress_last) return false;   // "--"; a tap opens the app
    snprintf(d->text, sizeof d->text, "%d", t.stress_last);
    snprintf(d->desc, sizeof d->desc, "Stress %d", t.stress_last);
    d->max = 100; d->value = t.stress_last;
    return true;
}
// (its id is the app shortcut's: it takes its place)
static const fig_comp_provider_t LAST = { .id = "stress.app", .name = "Stress", .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = last_get };
static const fig_comp_provider_t *const COMPS[] = { &LAST, NULL };

extern const fig_app_icon_t STRESS_ICON;       // stress_icon.c (tools/gen-app-icons.py, design/round-shell/icons/stress.svg)
const fig_app_t STRESS_APP = {
    .id = "stress", .name = "Stress", .icon = FIG_ICON_STRESS, .icon_image = &STRESS_ICON, .seed = 0xD97757,
    .needs = FIG_HW_HEALTH, .on_frame = on_frame, .on_open = on_open, .tile = &TILE, .complications = COMPS,
};
