// Activity, as the stock's: the day's rings (calories, exercise, stand, from the outside in), then steps, calories,
// exercise and stand, a page each (swiped sideways, or the knob). A page is the count, its goal as the gauge round the
// rim, and the day by hour. The system counts them; this only reads
// (fig_health.h), so they're right however rarely it is opened. It is a watch face too: the rings under an analog clock.
#include "activity.h"

#include <math.h>
#include <stdio.h>
#include <time.h>

enum { RINGS, STEPS, KCAL, EXERCISE, STAND, NPAGES };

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
/// What page p counts: today's, its goal, its icon, unit and colour.
typedef struct { int v, goal, icon; const char *unit; fig_color_t c; } metric_t;
static metric_t metric(int p)
{
    const fig_theme_t *th = fig_theme();
    switch (p) {
    case STEPS: return (metric_t){ day.steps, day.steps_goal, FIG_ICON_STEPS, "steps", th->vivid };
    case KCAL: return (metric_t){ day.kcal, day.kcal_goal, FIG_ICON_FIRE, "kcal", th->ringMove };
    case EXERCISE: return (metric_t){ day.active_min, day.active_goal, FIG_ICON_EXERCISE, "min", th->ringExercise };
    default: return (metric_t){ day.stand, day.stand_goal, FIG_ICON_STAND, "h", th->ringStand };
    }
}
static int hour(int p, int i) { return p == STEPS ? day.steps_h[i] : p == KCAL ? day.kcal_h[i] : p == EXERCISE ? day.active_h[i] : day.stand_h[i]; }
static float part(int p)                                    // of the goal, 0…1; 0 without one
{
    metric_t m = metric(p);
    return m.v <= 0 || m.goal <= 0 ? 0 : m.v >= m.goal ? 1 : (float)m.v / (float)m.goal;
}

// ----- the rings: the stock's three, in its order -----
#define NRINGS 3
static const int RING[NRINGS] = { KCAL, EXERCISE, STAND };
#define RING_R(i) (FIG_REF_C - FIG_SPACE_L - FIG_SPACE_XXS - FIG_STROKE_RING_L / 2 - (i) * (FIG_STROKE_RING_L + FIG_SPACE_XXS))   // (clear of the page dots)
static void draw_rings(const fig_xf_t *f, float a)
{
    float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, FIG_REF_C), w = FIG_STROKE_RING_L * f->k;
    for (int i = 0; i < NRINGS; i++) {
        fig_color_t c = metric(RING[i]).c;
        float v = part(RING[i]), r = RING_R(i) * f->k;
        if (v < 1) fig_gfx_arc(cx, cy, r, w, 0, 2 * FIG_PI, fig_color_dim(c, FIG_RING_TRACK), a);
        if (v > 0) fig_gfx_arc(cx, cy, r, w, -FIG_PI / 2, -FIG_PI / 2 + 2 * FIG_PI * v, c, a);
    }
}
#define LINE_H 52.0f
static void draw_summary(const fig_xf_t *f, float a, float cx, bool left)   // each ring's icon and count, centred on cx or from it (its goal is on its page)
{
    const fig_theme_t *th = fig_theme();
    for (int i = 0; i < NRINGS; i++) {
        metric_t m = metric(RING[i]);
        char n[16];
        count(n, sizeof n, m.v);
        float y = FIG_REF_C + (i - 1) * LINE_H, wn = fig_text_width(&FIG_TYPE_TITLE_MEDIUM, n), wu = fig_text_width(&FIG_TYPE_BODY_MEDIUM, m.unit);
        float x = left ? cx : cx - (FIG_ICON_SIZE_M + FIG_SPACE_S + wn + FIG_SPACE_XS + wu) / 2;
        fig_icon(f, m.icon, x + FIG_ICON_SIZE_M / 2, y, FIG_ICON_SIZE_M, m.c, a);
        x += FIG_ICON_SIZE_M + FIG_SPACE_S;
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, n, f, x + wn / 2, y, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, m.unit, f, x + wn + FIG_SPACE_XS + wu / 2, y, th->onSurfaceVariant, a);
    }
}

#define PITCH 11.0f
#define BAR 8.0f
#define CH_Y 250.0f                                         // the plot's top and height
#define CH_H 76.0f
static void draw_page(const fig_xf_t *f, float a, int p, float cx)
{
    if (p == RINGS) { draw_summary(f, a, cx, false); return; }
    const fig_theme_t *th = fig_theme();
    metric_t m = metric(p);
    char n[16], t[48];
    fig_icon(f, m.icon, cx, 78, FIG_ICON_SIZE_L, m.c, a);
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, count(n, sizeof n, m.v), f, cx, 144, th->onSurface, a);
    if (m.goal > 0) snprintf(t, sizeof t, "of %s %s", count(n, sizeof n, m.goal), m.unit);
    else snprintf(t, sizeof t, "%s", m.unit);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, t, f, cx, 204, th->onSurfaceVariant, a);

    int top = 1;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) if (hour(p, i) > top) top = hour(p, i);
    float x0 = cx - 12 * PITCH;
    for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
        float h = BAR + (CH_H - BAR) * hour(p, i) / top;    // an empty hour: a dot
        fig_rrect(f, x0 + i * PITCH + (PITCH - BAR) / 2, CH_Y + CH_H - h, BAR, h, FIG_RADIUS_FULL(BAR), hour(p, i) ? m.c : th->surfaceContainerHigh, a);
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
        fig_icon(f, FIG_ICON_STEPS, FIG_REF_C, 160, FIG_ICON_SIZE_XL, th->outline, a);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Health data is off", f, FIG_REF_C, 232, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Allow it in Settings \u203A Apps", f, FIG_REF_C, 270, th->onSurfaceVariant, a);
        return;
    }
    for (int p = 0; p < NPAGES; p++) {
        float off = p - pg.value;
        if (fabsf(off) < 0.999f) draw_page(f, a, p, FIG_REF_C + off * FIG_REF_W);
    }
    // the gauge is the resting page's: gone while they slide (a ring round the rim makes each frame a whole-panel send,
    // half the frame rate), back with the next one's value as it lands
    float ga = a * (1 - GAUGE_FADE * fabsf(pg.value - roundf(pg.value)));
    int at = (int)roundf(pg.value);
    if (ga > 0 && at <= RINGS) draw_rings(f, ga);
    else if (ga > 0) {
        int p = at < NPAGES ? at : NPAGES - 1;
        float v = part(p);
        float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, FIG_REF_C), r = GAUGE_R * f->k, w = FIG_STROKE_RING * f->k;
        fig_gfx_arc(cx, cy, r, w, GAUGE_0, GAUGE_0 + GAUGE_SWEEP, th->track, ga);
        if (v > 0) fig_gfx_arc(cx, cy, r, w, GAUGE_0, GAUGE_0 + GAUGE_SWEEP * v, metric(p).c, ga);
    }
    fig_page_indicator(f, a, NPAGES, pg.value);
}

static void go_page(int p) { if (p != page) { page = p; fig_sfx(FIG_SFX_CLICK); } fig_spring_to(&pg, (float)page); }
static void press(float x, float y, bool down) { if (down) { downX = x; downY = y; } }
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
                                   .press = press, .drag = drag, .rotary = rotary, .swipe = FIG_SWIPE_CONTENT };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- its tile: the rings, small, and their counts beside them -----
static void tile_draw(const fig_xf_t *f, float a)
{
    if (!allowed() || fig_health_today(&ACTIVITY_APP, &day) != FIG_OK) {
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Health data is off", f, FIG_REF_C, 225, fig_theme()->onSurfaceVariant, a);
        return;
    }
    const float k = 0.5f, dy = 225 - FIG_REF_C;
    fig_xf_t rings = fig_xf_in(f, (fig_xf_t){ k, 136 - FIG_REF_C, dy }), text = fig_xf_in(f, (fig_xf_t){ 1, 0, dy });
    draw_rings(&rings, a);
    draw_summary(&text, a, 258, true);
}
static void tile_tap(float x, float y)
{
    (void)x; (void)y;
    fig_sfx(FIG_SFX_CLICK);
    page = RINGS;
    fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120);
    on_open();
}
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap };

// ----- the face: steps and calories (toward their goals where the slot has a ring), distance -----
static bool today(fig_comp_data_t *d, int icon, fig_health_day_t *t)
{
    d->icon = icon;
    return allowed() && fig_health_today(&ACTIVITY_APP, t) == FIG_OK;       // (false: "--"; a tap opens the app)
}
static bool amount(fig_comp_data_t *d, int v, int goal, const char *unit)      // (no unit drawn: the icon says it, and five digits fill a slot)
{
    if (v < 0) return false;
    if (v < 10000) count(d->text, sizeof d->text, v);
    else snprintf(d->text, sizeof d->text, "%d.%dk", v / 1000, v % 1000 / 100);
    d->max = goal > 0 ? goal : 1;
    d->value = goal > 0 ? v : 0;
    snprintf(d->desc, sizeof d->desc, "%d %s", v, unit);
    return true;
}
static bool steps_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    fig_health_day_t t;
    return today(d, FIG_ICON_STEPS, &t) && amount(d, t.steps, t.steps_goal, "steps");
}
static bool kcal_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    fig_health_day_t t;
    return today(d, FIG_ICON_FIRE, &t) && amount(d, t.kcal, t.kcal_goal, "kcal");
}
static bool dist_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    fig_health_day_t t;
    if (!today(d, FIG_ICON_STRAIGHTEN, &t) || t.dist_m < 0) return false;
    snprintf(d->text, sizeof d->text, "%d.%d", t.dist_m / 1000, t.dist_m % 1000 / 100);
    snprintf(d->title, sizeof d->title, "km");
    snprintf(d->desc, sizeof d->desc, "%s km", d->text);
    return true;
}
static void open_steps(void) { page = STEPS; on_open(); }                   // (the distance is on its page)
static void open_kcal(void) { page = KCAL; on_open(); }
#define COUNTED (FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT))
static const fig_comp_provider_t C_STEPS = { .id = "activity.steps", .name = "Steps", .types = COUNTED, .get = steps_get, .on_tap = open_steps };
static const fig_comp_provider_t C_DIST = { .id = "activity.dist", .name = "Distance", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = dist_get, .on_tap = open_steps };
static const fig_comp_provider_t C_KCAL = { .id = "activity.kcal", .name = "Calories", .types = COUNTED, .get = kcal_get, .on_tap = open_kcal };
static const fig_comp_provider_t *const ACTIVITY_COMPS[] = { &C_STEPS, &C_DIST, &C_KCAL, NULL };

// ----- its watch face, in the manner of the Apple Watch's Activity Analog: the day's rings under the hands -----
// The rings are the app's own, where its first page has them. Inside them two slots (the date and the steps until the
// user picks others) stand on the axis the hour hand is away from, so it never covers them.
#define SLOT_AT 68.0f                                       // the slots' middles, from the glass's
#define SLOT_D 92.0f
#define HOUR_R 98.0f
#define MINUTE_R 178.0f
/// A line from r0 to r1 from the middle (r0 < 0: past it) at `turn` of the dial (0…1 clockwise from 12).
static void ray(const fig_xf_t *f, float a, float turn, float r0, float r1, float w, fig_color_t c)
{
    float s = sinf(turn * 2 * FIG_PI), k = -cosf(turn * 2 * FIG_PI);
    fig_gfx_line(FIG_X(f, FIG_REF_C + s * r0), FIG_Y(f, FIG_REF_C + k * r0), FIG_X(f, FIG_REF_C + s * r1), FIG_Y(f, FIG_REF_C + k * r1), w * f->k, c, a);   // figos-lint: allow (through FIG_X/FIG_Y and f->k)
}
/// A hand: a slim stem from the middle, then its blade, on a black edge that parts it from the rings.
static void hand(const fig_xf_t *f, float a, float turn, float r, float w, fig_color_t c, fig_color_t black)
{
    ray(f, a, turn, FIG_SPACE_L, r + FIG_STROKE_HAIRLINE, w + FIG_SPACE_XS, black);
    ray(f, a, turn, 0, FIG_SPACE_XL, FIG_STROKE_TRACK, c);
    ray(f, a, turn, FIG_SPACE_XL, r, w, c);
}
/// The same as an outline: few lit pixels for the always-on display.
static void hollow(const fig_xf_t *f, float a, float turn, float r, float w, fig_color_t c, fig_color_t black)
{
    ray(f, a, turn, FIG_SPACE_XL, r, w, c);
    ray(f, a, turn, FIG_SPACE_XL, r, w - FIG_STROKE_MARK - FIG_STROKE_HAIRLINE, black);
    ray(f, a, turn, FIG_SPACE_S, FIG_SPACE_XL, FIG_STROKE_HAIRLINE, c);
}
/// The time as turns of the hour, minute and second hands; false with no time.
static bool turns(float *hour, float *min, float *sec)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year + 1900 < 2024) return false;
    int s = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
    *hour = (float)(s % 43200) / 43200; *min = (float)(s % 3600) / 3600; *sec = (float)t.tm_sec / 60;
    return true;
}
static void read_day(void)                                  // (cheap: the OS reads the records every 5 s)
{
    if (!allowed() || fig_health_today(&ACTIVITY_APP, &day) != FIG_OK) day = (fig_health_day_t){ 0 };
}
static bool face_draw(const fig_xf_t *f, float a)
{
    float hour, min, sec;
    if (!turns(&hour, &min, &sec)) return false;
    const fig_theme_t *th = fig_theme();
    const fig_color_t black = fig_color_dim(th->onSurface, 0);
    read_day();
    draw_rings(f, a);
    for (int i = 0; i < 12; i++)
        ray(f, a, (float)i / 12, FIG_REF_C - FIG_SPACE_L + FIG_SPACE_XXS, FIG_REF_C - FIG_SPACE_XS, FIG_STROKE_MARK, i % 3 ? th->outline : th->onSurface);
    bool upright = fabsf(sinf(hour * 2 * FIG_PI)) > 0.7071f;
    fig_face_slot(f, a, 0, upright ? FIG_REF_C : FIG_REF_C + SLOT_AT, upright ? FIG_REF_C - SLOT_AT : FIG_REF_C, SLOT_D, "sys.date", th->primary, black, th->surfaceContainerHigh);
    fig_face_slot(f, a, 1, upright ? FIG_REF_C : FIG_REF_C - SLOT_AT, upright ? FIG_REF_C + SLOT_AT : FIG_REF_C, SLOT_D, "activity.steps", th->primary, black, th->surfaceContainerHigh);
    hand(f, a, hour, HOUR_R, FIG_STROKE_RING, th->onSurface, black);
    hand(f, a, min, MINUTE_R, FIG_STROKE_INDICATOR, th->onSurface, black);
    ray(f, a, sec, -FIG_SPACE_XXL, FIG_REF_C - FIG_SPACE_L, FIG_STROKE_MARK, th->primary);
    fig_circle(f, FIG_REF_C, FIG_REF_C, FIG_SPACE_XS, th->primary, a);
    fig_circle(f, FIG_REF_C, FIG_REF_C, FIG_SPACE_XXS, black, a);
    return true;
}
/// The always-on display, once a minute: what of each ring is filled as a thin arc, the hands hollow; no seconds, no slots.
static bool face_aod(const fig_xf_t *f, float a)
{
    float hour, min, sec;
    if (!turns(&hour, &min, &sec)) return false;
    const fig_theme_t *th = fig_theme();
    const fig_color_t black = fig_color_dim(th->onSurface, 0);
    read_day();
    for (int i = 0; i < NRINGS; i++) {
        float v = part(RING[i]);
        if (v > 0) fig_gfx_arc(FIG_X(f, FIG_REF_C), FIG_Y(f, FIG_REF_C), RING_R(i) * f->k, FIG_STROKE_MARK * f->k, -FIG_PI / 2, -FIG_PI / 2 + 2 * FIG_PI * v, metric(RING[i]).c, a);
    }
    for (int i = 0; i < 12; i += 3) ray(f, a, (float)i / 12, FIG_REF_C - FIG_SPACE_L + FIG_SPACE_XXS, FIG_REF_C - FIG_SPACE_XS, FIG_STROKE_MARK, th->outline);
    hollow(f, a, hour, HOUR_R, FIG_STROKE_RING, th->onSurface, black);
    ray(f, a, min, FIG_SPACE_L, MINUTE_R + FIG_STROKE_HAIRLINE, FIG_STROKE_INDICATOR + FIG_SPACE_XS, black);
    hollow(f, a, min, MINUTE_R, FIG_STROKE_INDICATOR, th->onSurface, black);
    return true;
}

extern const fig_app_icon_t ACTIVITY_ICON;     // activity_icon.c (tools/gen-app-icons.py, design/round-shell/icons/activity.svg)
const fig_app_t ACTIVITY_APP = {
    .id = "activity", .name = "Activity", .icon = FIG_ICON_STEPS, .icon_image = &ACTIVITY_ICON, .seed = 0xF3AE07,
    .needs = FIG_HW_HEALTH, .on_open = on_open, .tile = &TILE, .complications = ACTIVITY_COMPS,
    .face_draw = face_draw, .face_aod = face_aod,
};
