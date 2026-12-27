// Heart rate, as the stock's: the live reading, and under it today by hour (each hour's lowest to highest as a bar)
// with the day's range. The sensor is held only while the screen shows: its LED costs battery (fig_health.h).
#include "heart.h"

#include <stdio.h>

static const fig_screen_t MAIN;
static bool held;                                           // the sensor, held for MAIN
static bool have;                                           // a reading came (h)
static fig_hr_t h;
static fig_health_day_t day;

static bool allowed(void) { return fig_permission(&HEART_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }
static bool measuring(void) { return allowed() && !(have && (h.bpm || !h.worn)); }

static void on_frame(float dt)
{
    (void)dt;
    bool want = fig_nav_top() == &MAIN && !fig_locked();
    if (want && !held) held = fig_hr_start(&HEART_APP) == FIG_OK;
    if (!want && held) { fig_hr_stop(&HEART_APP); held = false; fig_comp_changed("heart.app"); }
    fig_screen_keep_on(&HEART_APP, want && have && h.worn && !h.bpm);       // the first reading takes a few seconds
}

static void step(float dt)
{
    (void)dt;
    have = fig_hr_get(&HEART_APP, &h);
    if (allowed()) fig_health_today(&HEART_APP, &day);                      // (the OS reads the records every 5 s)
}

// ----- today by hour -----
#define PITCH 11.0f
#define BAR 8.0f
#define CH_X (FIG_REF_C - 12 * PITCH)
#define CH_Y 236.0f                                         // the plot's top and height
#define CH_H 92.0f
static void draw_day(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float lo = day.hr_min - 5, span = day.hr_max + 5 - lo;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        float x = CH_X + i * PITCH + (PITCH - BAR) / 2;
        if (!day.hr_hi[i] || !day.hr_max) { fig_rrect(f, x, CH_Y + CH_H - BAR, BAR, BAR, FIG_RADIUS_FULL(BAR), th->surfaceContainerHigh, a); continue; }
        float y0 = CH_Y + CH_H * (1 - (day.hr_hi[i] - lo) / span), y1 = CH_Y + CH_H * (1 - (day.hr_lo[i] - lo) / span);
        if (y1 - y0 < BAR) y0 = y1 - BAR;
        fig_rrect(f, x, y0, BAR, y1 - y0, FIG_RADIUS_FULL(BAR), th->vivid, a);
    }
    for (int i = 0; i <= 18; i += 6) {
        char t[4];
        snprintf(t, sizeof t, "%d", i);
        fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, CH_X + (i + 0.5f) * PITCH, CH_Y + CH_H + 18, th->onSurfaceVariant, a);
    }
    char r[32] = "No readings today";
    if (day.hr_max) snprintf(r, sizeof r, "%d\u2013%d today", day.hr_min, day.hr_max);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, r, f, FIG_REF_C, CH_Y + CH_H + 52, th->onSurface, a);
}

#define ICON 64.0f
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed()) {
        fig_icon(f, FIG_ICON_HEART, FIG_REF_C, 160, ICON, th->outline, a);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Health data is off", f, FIG_REF_C, 232, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Allow it in Settings \u203A Apps", f, FIG_REF_C, 270, th->onSurfaceVariant, a);
        return;
    }
    char b[8] = "--";
    if (have && h.bpm) snprintf(b, sizeof b, "%d", h.bpm);
    bool ok = b[0] != '-';
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_LARGE;
    float w = fig_text_width(st, b), x = FIG_REF_C - (ICON + FIG_SPACE_S + w) / 2;
    if (!measuring()) fig_icon(f, FIG_ICON_HEART, x + ICON / 2, 118, ICON, ok ? th->vivid : th->outline, a);
    fig_text_mid(st, b, f, x + ICON + FIG_SPACE_S + w / 2, 118, ok ? th->onSurface : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, ok ? "bpm" : measuring() ? "Measuring" : "Not on your wrist", f, FIG_REF_C, 188, th->onSurfaceVariant, a);
    draw_day(f, a);
}
// while it measures: the loading indicator in the heart's place
static float load_x(void) { return FIG_REF_C - (ICON + FIG_SPACE_S + fig_text_width(&FIG_TYPE_NUMERAL_LARGE, "--")) / 2 + ICON / 2; }
static void moving(const fig_xf_t *f, float a) { if (measuring()) fig_loading(f, a, load_x(), 118, FIG_LOADING_S, false); }
static bool box(int b[4]) { return measuring() && fig_loading_box(load_x(), 118, FIG_LOADING_S, b); }

static const fig_screen_t MAIN = { .name = "heart", .app = &HEART_APP, .step = step, .draw = draw, .draw_moving = moving,
                                   .moving_box = box };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- its tile: the last reading over today by hour (the sensor stays off) -----
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed() || fig_health_today(&HEART_APP, &day) != FIG_OK) {
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Health data is off", f, FIG_REF_C, 225, th->onSurfaceVariant, a);
        return;
    }
    char b[8] = "--";
    if (day.hr_last) snprintf(b, sizeof b, "%d", day.hr_last);
    const fig_text_style_t *st = &FIG_TYPE_NUMERAL_SMALL;
    float wn = fig_text_width(st, b), wu = fig_text_width(&FIG_TYPE_BODY_MEDIUM, "bpm"), x = FIG_REF_C - (wn + FIG_SPACE_S + wu) / 2;
    fig_text_mid(st, b, f, x + wn / 2, 142, day.hr_last ? th->onSurface : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "bpm", f, x + wn + FIG_SPACE_S + wu / 2, 148, th->onSurfaceVariant, a);
    fig_xf_t up = fig_xf_in(f, (fig_xf_t){ 1, 0, -58 });                    // the app's own chart, higher
    draw_day(&up, a);
}
static const fig_tile_t TILE = { .draw = tile_draw };

// ----- the face: the last reading (the sensor stays off: the system's own, or this app's) -----
static bool last_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_HEART;
    fig_health_day_t t;
    if (!allowed() || fig_health_today(&HEART_APP, &t) != FIG_OK || !t.hr_last) return false;   // "--"; a tap opens the app
    snprintf(d->text, sizeof d->text, "%d", t.hr_last);
    snprintf(d->title, sizeof d->title, "bpm");
    snprintf(d->desc, sizeof d->desc, "Heart rate %d", t.hr_last);
    return true;
}
// (its id is the app shortcut's: it takes its place, in slots already set to it too)
static const fig_comp_provider_t HEART_LAST = { .id = "heart.app", .name = "Heart rate",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = last_get };
static const fig_comp_provider_t *const HEART_COMPS[] = { &HEART_LAST, NULL };

extern const fig_app_icon_t HEART_ICON;        // heart_icon.c (tools/gen-app-icons.py, design/round-shell/icons/heart.svg)
const fig_app_t HEART_APP = {
    .id = "heart", .name = "Heart rate", .icon = FIG_ICON_HEART, .icon_image = &HEART_ICON, .seed = 0xE52B3F,
    .needs = FIG_HW_HEART | FIG_HW_HEALTH, .on_frame = on_frame, .on_open = on_open,
    .tile = &TILE, .complications = HEART_COMPS,
};
