// Sleep: the last night as the system recorded it (fig_health_sleep), three pages swiped sideways or with the knob: the
// time asleep toward the goal (the gauge round the rim) with the night's stages over time, the time in each stage, and
// the last seven nights. The system keeps one night only, so the app keeps its own list of them in its store.
#include "sleep.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { NIGHT, STAGES, WEEK, NPAGES };
enum { AWAKE, REM, LIGHT, DEEP, NSTAGES };                  // fig_sleep_t's kinds, the chart's rows from the top
#define GOAL_MIN (8 * 60)                                   // ponytail: a constant, as no health app here has settings
#define DAY_S 86400

static int page;
static fig_spring_t pg;                                     // the page shown, fractional while it slides
static bool dragging;
static float pgAtDown, downX, downY;

static bool allowed(void) { return fig_permission(&SLEEP_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }

// ----- the nights -----
typedef struct { int32_t day; uint32_t start, end, sec[NSTAGES]; } night_t;   // day: the one it was slept into (day_of); 0: free
#define NIGHTS 30
static night_t nights[NIGHTS];                              // as the store has them, in no order
static fig_sleep_t z;                                       // the system's record: the last night it knows, however old
static night_t last;                                        // the same, summed

static int day_of(time_t t)                                 // local days, one number each
{
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_year * 365 + (tm.tm_year - 1) / 4 + tm.tm_yday;
}
static int stage_of(int kind) { return kind < NSTAGES ? kind : AWAKE; }       // (a gap between two parts of the night: up)
static int asleep_min(const night_t *n) { return (int)((n->sec[REM] + n->sec[LIGHT] + n->sec[DEEP] + 30) / 60); }
/// The record is last night's: over for less than a day.
static bool fresh(const fig_sleep_t *s) { return s->valid && time(NULL) - s->end < DAY_S; }

static void sum(night_t *n, const fig_sleep_t *s)
{
    // (the day six hours on: a night that breaks before midnight, or goes on after a short one, is still the next day's)
    *n = (night_t){ .day = day_of(s->end + 6 * 3600), .start = (uint32_t)s->start, .end = (uint32_t)s->end };
    for (int i = 0; i < s->n; i++) n->sec[stage_of(s->stage[i].kind)] += s->stage[i].seconds;
}
/// Reads the record; a night the list hasn't is kept (the same night grown: in its place; full: the oldest goes).
static void look(void)
{
    if (!allowed() || fig_health_sleep(&SLEEP_APP, &z) != FIG_OK || !z.valid) return;
    if (last.start == (uint32_t)z.start && last.end == (uint32_t)z.end) return;
    sum(&last, &z);
    fig_comp_changed("sleep.app");
    night_t *at = &nights[0];
    for (int i = 0; i < NIGHTS; i++) {
        night_t *n = &nights[i];
        if (n->day == last.day || n->start == last.start) { at = n; break; }
        if (n->day < at->day) at = n;
    }
    if (at->day > last.day || !memcmp(at, &last, sizeof last)) return;
    *at = last;
    fig_store_put(&SLEEP_APP, "nights", nights, sizeof nights);
}
static void on_start(void)
{
    int n;
    if (fig_store_get(&SLEEP_APP, "nights", nights, sizeof nights, &n) != FIG_OK || n != sizeof nights) memset(nights, 0, sizeof nights);
}
static void on_frame(float dt)                              // unopened, it still sees each night: the record stands all day
{
    (void)dt;
    static double next;
    if (fig_now() < next) return;
    next = fig_now() + 300;
    look();
}
static void step(float dt)
{
    fig_spring_step(&pg, dt);
    look();                                                 // (the OS reads the records every 5 s)
}
static void enter(void)
{
    dragging = false;
    fig_spring_init(&pg, (float)page, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.001f);
}

// ----- parts -----
static fig_color_t stage_color(int s)                       // warm: awake; the sleep in one hue, darker as it's deeper
{
    const fig_theme_t *th = fig_theme();
    return s == AWAKE ? th->tertiary : s == REM ? th->primary : s == LIGHT ? th->vivid : fig_color_mix(th->vivid, th->toneField, 0.5f);
}
/// "7h 12m" centred, the figures big; min < 0: "--".
static void draw_total(const fig_xf_t *f, float a, float cx, float cy, int min)
{
    const fig_theme_t *th = fig_theme();
    const fig_text_style_t *big = &FIG_TYPE_NUMERAL_MEDIUM, *unit = &FIG_TYPE_TITLE_MEDIUM;
    if (min < 0) { fig_text_mid(big, "--", f, cx, cy, th->onSurfaceVariant, a); return; }
    char h[8], m[8];
    snprintf(h, sizeof h, "%d", min / 60);
    snprintf(m, sizeof m, "%02d", min % 60);
    float wh = fig_text_width(big, h), wm = fig_text_width(big, m), uh = fig_text_width(unit, "h"), um = fig_text_width(unit, "m");
    float x = cx - (wh + uh + wm + um + 2 * FIG_SPACE_XXS + FIG_SPACE_S) / 2, uy = cy + 14;   // (the units on the figures' baseline)
    fig_text_mid(big, h, f, x + wh / 2, cy, th->onSurface, a); x += wh + FIG_SPACE_XXS;
    fig_text_mid(unit, "h", f, x + uh / 2, uy, th->onSurfaceVariant, a); x += uh + FIG_SPACE_S;
    fig_text_mid(big, m, f, x + wm / 2, cy, th->onSurface, a); x += wm + FIG_SPACE_XXS;
    fig_text_mid(unit, "m", f, x + um / 2, uy, th->onSurfaceVariant, a);
}
/// The top every page with a total shares (as Activity's): the moon, the total, a line under it.
static void draw_head(const fig_xf_t *f, float a, float cx, int min, const char *line)
{
    const fig_theme_t *th = fig_theme();
    fig_icon(f, FIG_ICON_CLEAR_NIGHT, cx, 78, FIG_ICON_SIZE_L, min < 0 ? th->outline : th->vivid, a);
    draw_total(f, a, cx, 144, min);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, line, f, cx, 204, th->onSurfaceVariant, a);
}
/// A page with nothing to show: what and what to do.
static void draw_nothing(const fig_xf_t *f, float a, float cx, const char *what, const char *hint)
{
    const fig_theme_t *th = fig_theme();
    fig_icon(f, FIG_ICON_CLEAR_NIGHT, cx, 160, FIG_ICON_SIZE_XL, th->outline, a);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, what, f, cx, 232, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, hint, f, cx, 270, th->onSurfaceVariant, a);
}

// ----- the night: its stages over time, a row each, joined where one turns into the next -----
#define CH_W 308.0f
#define CH_Y 238.0f                                         // the chart's top
#define ROW 24.0f
#define BAR 18.0f
static void draw_night(const fig_xf_t *f, float a, float cx)
{
    const fig_theme_t *th = fig_theme();
    char t[24];
    snprintf(t, sizeof t, "of %d h", GOAL_MIN / 60);
    draw_head(f, a, cx, asleep_min(&last), t);
    float x0 = cx - CH_W / 2, all = 0, at = 0;
    for (int i = 0; i < z.n; i++) all += z.stage[i].seconds;
    for (int pass = 0; pass < 2 && all > 0; pass++) {       // the joins, then the bars over them
        at = 0;
        for (int i = 0; i < z.n; i++) {
            int s = stage_of(z.stage[i].kind);
            float x = x0 + CH_W * at / all, w = CH_W * z.stage[i].seconds / all, y = CH_Y + s * ROW;
            at += z.stage[i].seconds;
            if (pass) { fig_rrect(f, x, y, w < 4 ? 4 : w, BAR, FIG_SPACE_XXS, stage_color(s), a); continue; }
            if (!i) continue;
            int p = stage_of(z.stage[i - 1].kind), top = p < s ? p : s;
            fig_rrect(f, x - FIG_STROKE_HAIRLINE / 2, CH_Y + top * ROW + BAR / 2, FIG_STROKE_HAIRLINE, (p + s - 2 * top) * ROW, 0, th->outline, a);
        }
    }
    for (int i = 0; i < 2; i++) {
        time_t at2 = i ? z.end : z.start;
        struct tm tm;
        localtime_r(&at2, &tm);
        snprintf(t, sizeof t, "%d:%02d", tm.tm_hour, tm.tm_min);              // ponytail: 24 h always (as Notes): apps can't ask the setting
        float w = fig_text_width(&FIG_TYPE_BODY_SMALL, t);
        fig_text_mid(&FIG_TYPE_BODY_SMALL, t, f, i ? x0 + CH_W - w / 2 : x0 + w / 2, CH_Y + NSTAGES * ROW + 16, th->onSurfaceVariant, a);
    }
}

// ----- the time in each stage, of the whole night -----
#define ST_W 300.0f
#define ST_Y 100.0f                                         // the first line's middle
#define ST_H 74.0f
static void draw_stages(const fig_xf_t *f, float a, float cx)
{
    static const char *const NAME[NSTAGES] = { "Awake", "REM", "Light", "Deep" };
    const fig_theme_t *th = fig_theme();
    float x0 = cx - ST_W / 2, all = 0;
    for (int s = 0; s < NSTAGES; s++) all += last.sec[s];
    for (int s = 0; s < NSTAGES; s++) {
        float y = ST_Y + s * ST_H;
        int m = (int)((last.sec[s] + 30) / 60);
        char t[16];
        if (m < 60) snprintf(t, sizeof t, "%dm", m);
        else snprintf(t, sizeof t, "%dh %02dm", m / 60, m % 60);
        float wn = fig_text_width(&FIG_TYPE_BODY_MEDIUM, NAME[s]), wt = fig_text_width(&FIG_TYPE_TITLE_SMALL, t);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, NAME[s], f, x0 + wn / 2, y, th->onSurfaceVariant, a);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, t, f, x0 + ST_W - wt / 2, y, th->onSurface, a);
        float w = all > 0 ? ST_W * last.sec[s] / all : 0;
        fig_rrect(f, x0, y + 22, ST_W, FIG_STROKE_INDICATOR, FIG_RADIUS_FULL(FIG_STROKE_INDICATOR), th->surfaceContainerHigh, a);
        if (w > 0) fig_rrect(f, x0, y + 22, fmaxf(w, FIG_STROKE_INDICATOR), FIG_STROKE_INDICATOR, FIG_RADIUS_FULL(FIG_STROKE_INDICATOR), stage_color(s), a);
    }
}

// ----- the last seven nights, today's last, and the goal as a line across them -----
#define WK_PITCH 44.0f
#define WK_BAR 24.0f
#define WK_Y 240.0f                                         // the plot's top and height
#define WK_H 96.0f
static void draw_week(const fig_xf_t *f, float a, float cx)
{
    const fig_theme_t *th = fig_theme();
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int today = day_of(now), min[7], n = 0, total = 0, top = GOAL_MIN;
    for (int i = 0; i < 7; i++) {
        min[i] = 0;
        for (int k = 0; k < NIGHTS; k++) if (nights[k].day == today - 6 + i) min[i] = asleep_min(&nights[k]);
        if (min[i]) { n++; total += min[i]; }
        if (min[i] > top) top = min[i];
    }
    if (!n) { draw_nothing(f, a, cx, "No nights this week", "Wear the watch in bed"); return; }
    char t[32];
    snprintf(t, sizeof t, n == 1 ? "1 night" : "average of %d nights", n);
    draw_head(f, a, cx, (total + n / 2) / n, t);
    float x0 = cx - 3.5f * WK_PITCH, goal = WK_Y + WK_H * (1 - (float)GOAL_MIN / top);
    for (int i = 0; i < 7; i++) {
        float x = x0 + (i + 0.5f) * WK_PITCH, h = fmaxf(WK_H * min[i] / top, WK_BAR);
        if (min[i]) fig_rrect(f, x - WK_BAR / 2, WK_Y + WK_H - h, WK_BAR, h, FIG_SPACE_XS, th->vivid, a);
        else fig_rrect(f, x - 4, WK_Y + WK_H - 8, 8, 8, FIG_RADIUS_FULL(8), th->surfaceContainerHigh, a);   // (no record: a dot, as the days' charts)
        char d[2] = { "SMTWTFS"[(tm.tm_wday + 1 + i) % 7], 0 };
        fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, d, f, x, WK_Y + WK_H + 20, i == 6 ? th->onSurface : th->onSurfaceVariant, a);
    }
    fig_rrect(f, x0, goal - FIG_STROKE_HAIRLINE / 2, 7 * WK_PITCH, FIG_STROKE_HAIRLINE, 0, th->onSurfaceVariant, a);
    snprintf(t, sizeof t, "%dh", GOAL_MIN / 60);
    fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, t, f, x0 + 7 * WK_PITCH + FIG_SPACE_XS + fig_text_width(&FIG_TYPE_BODY_EXTRA_SMALL, t) / 2, goal, th->onSurfaceVariant, a);
}

// ----- the pages (as Activity's) -----
#define GAUGE_R (FIG_REF_C - FIG_SPACE_XXS - FIG_STROKE_RING / 2)
#define GAUGE_0 (FIG_PI * 0.75f)                            // from 7:30 over the top to 4:30: the bottom is the page dots'
#define GAUGE_SWEEP (FIG_PI * 1.5f)
#define GAUGE_FADE 40.0f                                    // gone a fortieth of a page away (12 px)
static void draw_page(const fig_xf_t *f, float a, int p, float cx)
{
    if (p == WEEK) draw_week(f, a, cx);
    else if (!fresh(&z)) draw_nothing(f, a, cx, "No sleep last night", "Wear the watch in bed");
    else if (p == NIGHT) draw_night(f, a, cx);
    else draw_stages(f, a, cx);
}
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!allowed()) { draw_nothing(f, a, FIG_REF_C, "Health data is off", "Allow it in Settings \u203A Apps"); return; }
    for (int p = 0; p < NPAGES; p++) {
        float off = p - pg.value;
        if (fabsf(off) < 0.999f) draw_page(f, a, p, FIG_REF_C + off * FIG_REF_W);
    }
    // the gauge is the resting night's: gone while the pages slide (as Activity's: a ring round the rim sends the whole panel)
    float ga = a * (1 - GAUGE_FADE * fabsf(pg.value - NIGHT));
    if (ga > 0 && fresh(&z)) {
        float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, FIG_REF_C), r = GAUGE_R * f->k, w = FIG_STROKE_RING * f->k;
        float v = fminf((float)asleep_min(&last) / GOAL_MIN, 1);
        fig_gfx_arc(cx, cy, r, w, GAUGE_0, GAUGE_0 + GAUGE_SWEEP, th->track, ga);
        if (v > 0) fig_gfx_arc(cx, cy, r, w, GAUGE_0, GAUGE_0 + GAUGE_SWEEP * v, th->vivid, ga);
    }
    fig_page_indicator(f, a, NPAGES, pg.value);
}

static void go_page(int p) { if (p != page) { page = p; fig_sfx(FIG_SFX_CLICK); } fig_spring_to(&pg, (float)page); }
static void press(float x, float y, bool down) { if (down) { downX = x; downY = y; } }
static bool drag(int phase, int axis, float dx, float dy, float v)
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
    float p = pgAtDown - dx / FIG_REF_W, end = NPAGES - 1;
    pg.value = p < 0 ? p * 0.3f : p > end ? end + (p - end) * 0.3f : p;
    if (phase == FIG_DRAG_END) {
        dragging = false;
        int from = (int)roundf(pgAtDown);
        int to = v < -500 ? from + 1 : v > 500 ? from - 1 : (int)roundf(pg.value);
        fig_spring_init(&pg, pg.value, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.001f);
        go_page(to < 0 ? 0 : to >= NPAGES ? NPAGES - 1 : to);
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

static const fig_screen_t MAIN = { .name = "sleep", .app = &SLEEP_APP, .enter = enter, .step = step, .draw = draw,
                                   .press = press, .drag = drag, .rotary = rotary, .swipe = FIG_SWIPE_CONTENT };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    page = NIGHT;
    look();
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- the face: last night's sleep, toward the goal where the slot has a ring -----
static bool last_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_CLEAR_NIGHT;
    fig_sleep_t s;
    if (!allowed() || fig_health_sleep(&SLEEP_APP, &s) != FIG_OK || !fresh(&s)) return false;   // "--"; a tap opens the app
    night_t n;
    sum(&n, &s);
    int m = asleep_min(&n);
    snprintf(d->text, sizeof d->text, "%dh%02d", m / 60, m % 60);
    snprintf(d->desc, sizeof d->desc, "Asleep %d h %d min", m / 60, m % 60);
    d->max = GOAL_MIN; d->value = m;
    return true;
}
// (its id is the app shortcut's: it takes its place)
static const fig_comp_provider_t LAST = { .id = "sleep.app", .name = "Sleep", .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = last_get };
static const fig_comp_provider_t *const COMPS[] = { &LAST, NULL };

extern const fig_app_icon_t SLEEP_ICON;        // sleep_icon.c (tools/gen-app-icons.py, design/round-shell/icons/sleep.svg)
const fig_app_t SLEEP_APP = {
    .id = "sleep", .name = "Sleep", .icon = FIG_ICON_CLEAR_NIGHT, .icon_image = &SLEEP_ICON, .seed = 0x8858F8,
    .needs = FIG_HW_HEALTH, .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .complications = COMPS,
};
