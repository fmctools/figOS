// Activity, as the stock's: the day's steps and active calories, a page each (swiped sideways, or the knob). A page is
// the count, its goal as the gauge round the rim, and the day by hour. The system counts them; this only reads
// (fig_health.h), so they're right however rarely it is opened.
#include "activity.h"

#include <math.h>
#include <stdio.h>

enum { STEPS, KCAL, NPAGES };

static fig_health_day_t day;
static fig_spring_t pg;                                     // the page shown, fractional while it slides
static int page;
static bool dragging;
static float pgAtDown, downX, downY;

static bool allowed(void) { return fig_permission(&ACTIVITY_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }

static void enter(void)
{
    dragging = false;
    fig_spring_init(&pg, (float)page, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.001f);
    fig_permission_request(&ACTIVITY_APP, FIG_PERM_HEALTH, NULL, NULL);     // (asks only while there's no answer yet)
}
static void step(float dt)
{
    fig_spring_step(&pg, dt);
    if (allowed()) fig_health_today(&ACTIVITY_APP, &day);                   // (the OS reads the records every 5 s)
}

/// 8432 → "8,432"; "--" for a count the system doesn't know.
static const char *count(char *b, size_t n, int v)
{
    if (v < 0) snprintf(b, n, "--");
    else if (v < 1000) snprintf(b, n, "%d", v);
    else snprintf(b, n, "%d,%03d", v / 1000, v % 1000);
    return b;
}
static float part(int p)                                    // of the goal, 0…1; 0 without one
{
    int v = p == STEPS ? day.steps : day.kcal, g = p == STEPS ? day.steps_goal : day.kcal_goal;
    return v <= 0 || g <= 0 ? 0 : v >= g ? 1 : (float)v / (float)g;
}

#define PITCH 11.0f
#define BAR 8.0f
#define CH_Y 250.0f                                         // the plot's top and height
#define CH_H 76.0f
static void draw_page(const fig_xf_t *f, float a, int p, float cx)
{
    const fig_theme_t *th = fig_theme();
    int v = p == STEPS ? day.steps : day.kcal, goal = p == STEPS ? day.steps_goal : day.kcal_goal;
    const uint16_t *hr = p == STEPS ? day.steps_h : day.kcal_h;
    char n[16], t[48];
    fig_icon(f, p == STEPS ? FIG_ICON_STEPS : FIG_ICON_FIRE, cx, 78, FIG_ICON_SIZE_L, th->vivid, a);
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, count(n, sizeof n, v), f, cx, 144, th->onSurface, a);
    const char *unit = p == STEPS ? "steps" : "kcal";
    if (goal > 0) snprintf(t, sizeof t, "of %s %s", count(n, sizeof n, goal), unit);
    else snprintf(t, sizeof t, "%s", unit);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, t, f, cx, 204, th->onSurfaceVariant, a);

    int top = 1;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) if (hr[i] > top) top = hr[i];
    float x0 = cx - 12 * PITCH;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        float h = BAR + (CH_H - BAR) * hr[i] / top;         // an empty hour: a dot
        fig_rrect(f, x0 + i * PITCH + (PITCH - BAR) / 2, CH_Y + CH_H - h, BAR, h, FIG_RADIUS_FULL(BAR), hr[i] ? th->vivid : th->surfaceContainerHigh, a);
    }
    for (int i = 0; i <= 18; i += 6) {
        snprintf(t, sizeof t, "%d", i);
        fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, x0 + (i + 0.5f) * PITCH, CH_Y + CH_H + 18, th->onSurfaceVariant, a);
    }
    if (p == STEPS && day.dist_m > 0) {
        snprintf(t, sizeof t, "%d.%d km", day.dist_m / 1000, day.dist_m % 1000 / 100);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, t, f, cx, CH_Y + CH_H + 50, th->onSurface, a);
    }
}

#define GAUGE_R (FIG_REF_C - FIG_SPACE_XXS - FIG_STROKE_RING / 2)
#define GAUGE_0 (FIG_PI * 0.75f)                            // from 7:30 over the top to 4:30: the bottom is the page dots'
#define GAUGE_SWEEP (FIG_PI * 1.5f)
#define GAUGE_FADE 40.0f                                    // gone a fortieth of a page away (12 px)
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed()) {
        bool no = fig_permission(&ACTIVITY_APP, FIG_PERM_HEALTH) == FIG_PERM_DENIED;
        fig_icon(f, FIG_ICON_STEPS, FIG_REF_C, 160, FIG_ICON_SIZE_XL, th->outline, a);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, no ? "Health data is off" : "Needs health data", f, FIG_REF_C, 232, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, no ? "Allow it in Settings \u203A Apps" : "Tap to allow", f, FIG_REF_C, 270, th->onSurfaceVariant, a);
        return;
    }
    for (int p = 0; p < NPAGES; p++) {
        float off = p - pg.value;
        if (fabsf(off) < 0.999f) draw_page(f, a, p, FIG_REF_C + off * FIG_REF_W);
    }
    // the gauge is the resting page's: gone while they slide (a ring round the rim makes each frame a whole-panel send,
    // half the frame rate), back with the next one's value as it lands
    float ga = a * (1 - GAUGE_FADE * fabsf(pg.value - roundf(pg.value)));
    if (ga > 0) {
        float v = part((int)roundf(pg.value) <= STEPS ? STEPS : KCAL);
        float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, FIG_REF_C), r = GAUGE_R * f->k, w = FIG_STROKE_RING * f->k;
        fig_gfx_arc(cx, cy, r, w, GAUGE_0, GAUGE_0 + GAUGE_SWEEP, th->track, ga);
        if (v > 0) fig_gfx_arc(cx, cy, r, w, GAUGE_0, GAUGE_0 + GAUGE_SWEEP * v, th->vivid, ga);
    }
    fig_page_indicator(f, a, NPAGES, pg.value);
}

static void go_page(int p) { if (p != page) { page = p; fig_sfx(FIG_SFX_CLICK); } fig_spring_to(&pg, (float)page); }
static void press(float x, float y, bool down) { if (down) { downX = x; downY = y; } }
static void tap(float x, float y)
{
    (void)x; (void)y;
    if (fig_permission(&ACTIVITY_APP, FIG_PERM_HEALTH) != FIG_PERM_ASK) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_permission_request(&ACTIVITY_APP, FIG_PERM_HEALTH, NULL, NULL);
}
static bool drag(int phase, int axis, float dx, float dy, float v)          // (as Flashlight's pages)
{
    (void)dy;
    if (phase == FIG_DRAG_BEGIN) {
        if (axis == 1) return false;
        if ((page == 0 || !allowed()) && dx > 0) { fig_nav_grab(FIG_GRAB_BACK, NULL, downX, downY); return false; }   // right on the first page: back
        if (!allowed()) return false;
        dragging = true; pgAtDown = pg.value;
        return true;
    }
    if (!dragging) return false;
    float p = pgAtDown - dx / FIG_REF_W, last = NPAGES - 1;
    pg.value = p < 0 ? p * 0.3f : p > last ? last + (p - last) * 0.3f : p;
    if (phase == FIG_DRAG_END) {
        dragging = false;
        int from = (int)roundf(pgAtDown);
        int to = v < -500 ? from + 1 : v > 500 ? from - 1 : (int)roundf(pg.value);
        fig_spring_init(&pg, pg.value, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.001f);
        go_page(to < 0 ? 0 : to > last ? (int)last : to);
    }
    return true;
}
static bool rotary(int n)
{
    int to = page + (n > 0 ? 1 : -1);
    if (!allowed() || to < 0 || to >= NPAGES) return false;
    go_page(to);
    return true;
}

static const fig_screen_t MAIN = { .name = "activity", .app = &ACTIVITY_APP, .enter = enter, .step = step, .draw = draw,
                                   .press = press, .tap = tap, .drag = drag, .rotary = rotary, .swipe = FIG_SWIPE_CONTENT };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

extern const fig_app_icon_t ACTIVITY_ICON;     // activity_icon.c (tools/gen-app-icons.py, design/round-shell/icons/activity.svg)
const fig_app_t ACTIVITY_APP = {
    .id = "activity", .name = "Activity", .icon = FIG_ICON_STEPS, .icon_image = &ACTIVITY_ICON, .seed = 0xF3AE07,
    .needs = FIG_HW_HEALTH, .on_open = on_open,
};
