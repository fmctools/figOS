// The OS's test fixture for the pill family (fig_pill.h): every size, the two axes, the rim slider and the split card,
// on screens of the host only, opened with the console word `pills NAME` (scenarios/p6-pills.scn). No app is registered, so
// the launcher's goldens don't move. The Volume and Brightness pages, the Settings row, Timer and Controller are the
// component in real use; these are the rest of its range.
#include <stdio.h>
#include <string.h>
#include "figos.h"

static float vs = 0.34f, vm = 0.68f, vl = 0.24f, vh = 0.55f, vd = 0.62f, va = 0.42f, vb = 0.76f, vr = 5 / 7.0f, vseek = 0.36f;
static fig_pill_t ps, pm, pl, ph, pd, pa, pb, prow;
static fig_rim_slider_t seek;
static void pct(float v, char *o, int n) { snprintf(o, n, "%d", (int)(v * 100 + 0.5f)); }
static void off_pct(float v, char *o, int n) { if (v <= 0.002f) snprintf(o, n, "Off"); else pct(v, o, n); }
static const float EIGHT[8] = { 0, 1 / 7.f, 2 / 7.f, 3 / 7.f, 4 / 7.f, 5 / 7.f, 6 / 7.f, 1 };
static void row_fmt(float v, char *o, int n) { snprintf(o, n, "%d", (int)(v * 7 + 1.5f)); }

#define EACH(arr) for (fig_pill_t **it = arr; *it; it++)
static void nodraw(const fig_xf_t *f, float a) { }

// ----- sizes -----
static fig_pill_t *SIZES[] = { &ps, &pm, &pl, &ph, NULL };
static void sizes_enter(void)
{
    ps = (fig_pill_t){ .size = FIG_PILL_S, .x = 64, .y = 82, .value = &vs, .icon = FIG_ICON_VOLUME, .format = pct };
    pm = (fig_pill_t){ .size = FIG_PILL_M, .x = 144, .y = 56, .value = &vm, .icon = FIG_ICON_LIGHT_MODE, .format = pct };
    pl = (fig_pill_t){ .size = FIG_PILL_L, .x = 261, .y = 50, .value = &vl, .icon = FIG_ICON_VOLUME, .format = pct };
    ph = (fig_pill_t){ .axis = FIG_PILL_H, .size = FIG_PILL_S, .x = 115, .y = 358, .value = &vh, .icon = FIG_ICON_LIGHT_MODE, .format = pct };
    EACH(SIZES) fig_pill_init(*it);
}
static void sizes_step(float dt) { EACH(SIZES) fig_pill_step(*it, dt); }
static void sizes_moving(const fig_xf_t *f, float a) { EACH(SIZES) fig_pill_draw(f, a, *it); }
static bool sizes_box(int b[4])
{
    bool on = false; int q[4];
    EACH(SIZES) if (fig_pill_moving_box(*it, q)) {
        if (!on) memcpy(b, q, sizeof q);
        else { if (q[0] < b[0]) b[0] = q[0]; if (q[1] < b[1]) b[1] = q[1]; if (q[2] > b[2]) b[2] = q[2]; if (q[3] > b[3]) b[3] = q[3]; }
        on = true;
    }
    return on;
}
static void sizes_press(float x, float y, bool d) { EACH(SIZES) fig_pill_press(*it, x, y, d); }
static void sizes_tap(float x, float y) { EACH(SIZES) if (fig_pill_tap(*it, x, y)) return; }
static bool sizes_drag(int p, int ax, float dx, float dy, float v) { bool t = false; EACH(SIZES) t |= fig_pill_drag(*it, p, ax, dx, dy, v); return t; }
static bool sizes_claim(float x, float y) { return fig_pill_swipe_claim(&ph, x, y); }
static const fig_screen_t SIZES_S = { .name = "pills: sizes", .enter = sizes_enter, .step = sizes_step, .draw = nodraw, .draw_moving = sizes_moving,
                                      .moving_box = sizes_box, .press = sizes_press, .tap = sizes_tap, .drag = sizes_drag, .swipe_claim = sizes_claim };

// ----- continuous disc -----
static fig_pill_t *DISCS[] = { &pd, NULL };
static void disc_enter(void) { pd = (fig_pill_t){ .size = FIG_PILL_DISC, .value = &vd, .icon = FIG_ICON_VOLUME, .icon_off = FIG_ICON_VOLUME_OFF, .format = off_pct }; fig_pill_init(&pd); }
static void disc_step(float dt) { fig_pill_step(&pd, dt); }
static void disc_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &pd); }
static bool disc_box(int b[4]) { return fig_pill_moving_box(&pd, b); }
static void disc_press(float x, float y, bool d) { fig_pill_press(&pd, x, y, d); }
static void disc_tap(float x, float y) { fig_pill_tap(&pd, x, y); }
static bool disc_drag(int p, int ax, float dx, float dy, float v) { return fig_pill_drag(&pd, p, ax, dx, dy, v); }
static const fig_screen_t DISC_S = { .name = "pills: disc", .enter = disc_enter, .step = disc_step, .draw = nodraw, .draw_moving = disc_moving,
                                     .moving_box = disc_box, .press = disc_press, .tap = disc_tap, .drag = disc_drag };

// ----- two halves -----
static void half_enter(void)
{
    pa = (fig_pill_t){ .size = FIG_PILL_HALF_L, .tone = FIG_PILL_TONE_INFO, .value = &va, .icon = FIG_ICON_VOLUME, .icon_off = FIG_ICON_VOLUME_OFF, .format = off_pct };
    pb = (fig_pill_t){ .size = FIG_PILL_HALF_R, .tone = FIG_PILL_TONE_WARNING, .value = &vb, .icon = FIG_ICON_LIGHT_MODE, .format = pct };
    fig_pill_init(&pa); fig_pill_init(&pb);
}
static void half_step(float dt) { fig_pill_step(&pa, dt); fig_pill_step(&pb, dt); }
static void half_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &pa); fig_pill_draw(f, a, &pb); }
static bool half_box(int b[4])
{
    int q[4]; bool x = fig_pill_moving_box(&pa, b), y = fig_pill_moving_box(&pb, q);
    if (y && !x) memcpy(b, q, sizeof q);
    if (x && y) { if (q[0] < b[0]) b[0] = q[0]; if (q[1] < b[1]) b[1] = q[1]; if (q[2] > b[2]) b[2] = q[2]; if (q[3] > b[3]) b[3] = q[3]; }
    return x || y;
}
static void half_press(float x, float y, bool d) { fig_pill_press(&pa, x, y, d); fig_pill_press(&pb, x, y, d); }
static void half_tap(float x, float y) { if (!fig_pill_tap(&pa, x, y)) fig_pill_tap(&pb, x, y); }
static bool half_drag(int p, int ax, float dx, float dy, float v) { bool t = fig_pill_drag(&pa, p, ax, dx, dy, v); return fig_pill_drag(&pb, p, ax, dx, dy, v) || t; }
static const fig_screen_t HALF_S = { .name = "pills: halves", .enter = half_enter, .step = half_step, .draw = nodraw, .draw_moving = half_moving,
                                     .moving_box = half_box, .press = half_press, .tap = half_tap, .drag = half_drag };

// ----- a row at its fixed place, with stops, on a page pushed from content -----
static void row_enter(void)
{
    prow = (fig_pill_t){ .axis = FIG_PILL_H, .size = FIG_PILL_M, .x = 26, .y = 180, .value = &vr, .stops = EIGHT, .n = 8, .no_fold = true,
                         .icon = FIG_ICON_LIGHT_MODE, .format = row_fmt, .nub = 112 };
    fig_pill_init(&prow);
}
static void row_step(float dt) { fig_pill_step(&prow, dt); }
static void row_still(const fig_xf_t *f, float a) { fig_text_mid(&FIG_TYPE_TITLE_LARGE, "Row", f, 233, 110, fig_theme()->onSurface, a); }
static void row_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &prow); }
static bool row_box(int b[4]) { return fig_pill_moving_box(&prow, b); }
static void row_press(float x, float y, bool d) { fig_pill_press(&prow, x, y, d); }
static void row_tap(float x, float y) { fig_pill_tap(&prow, x, y); }
static bool row_drag(int p, int ax, float dx, float dy, float v) { return fig_pill_drag(&prow, p, ax, dx, dy, v); }
static bool row_claim(float x, float y) { return fig_pill_swipe_claim(&prow, x, y); }
static const fig_screen_t ROW_S = { .name = "pills: row", .enter = row_enter, .step = row_step, .draw = row_still, .draw_moving = row_moving,
                                    .moving_box = row_box, .press = row_press, .tap = row_tap, .drag = row_drag, .swipe_claim = row_claim };

// ----- the split card, three controls on black, the rim slider at the bottom -----
static void card(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 171, 72, 124, 124, 16, th->primaryContainer, a);
    fig_icon(f, FIG_ICON_MUSIC_NOTE, 233, 134, 64, th->onPrimaryContainer, a);
    fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Card", f, 233, 232, th->onSurface, a);
}
static const fig_split_t SPLIT = { .edge = 276, .from = FIG_SPLIT_TOP, .draw_card = card };
static void split_enter(void)
{
    seek = (fig_rim_slider_t){ .r = 216, .width = 10, .a0 = 238, .a1 = 122, .dot = 11, .gap = 6, .value = &vseek };
    fig_rim_slider_init(&seek);
}
static void split_step(float dt) { fig_rim_slider_step(&seek, dt); }
static void split_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_split(f, a, &SPLIT);
    static const int IC[3] = { FIG_ICON_SKIP_PREVIOUS, FIG_ICON_PAUSE, FIG_ICON_SKIP_NEXT };
    for (int i = 0; i < 3; i++) {
        float x = 233 + (i - 1) * 96;
        fig_rrect(f, x - 44, 290, 88, 72, 28, th->surfaceContainerHigh, a);
        fig_icon(f, IC[i], x, 326, 40, th->onSurface, a);
    }
}
static void split_moving(const fig_xf_t *f, float a) { fig_rim_slider_draw(f, a, &seek); }
static bool split_box(int b[4]) { return fig_rim_slider_moving_box(&seek, b); }
static void split_press(float x, float y, bool d) { fig_rim_slider_press(&seek, x, y, d); }
static void split_tap(float x, float y) { fig_rim_slider_tap(&seek, x, y); }
static bool split_drag(int p, int ax, float dx, float dy, float v) { return fig_rim_slider_drag(&seek, p, ax, dx, dy, v); }
static bool split_claim(float x, float y) { return fig_rim_slider_hit(&seek, x, y); }
static const fig_screen_t SPLIT_S = { .name = "pills: split", .enter = split_enter, .step = split_step, .draw = split_draw, .draw_moving = split_moving,
                                      .moving_box = split_box, .press = split_press, .tap = split_tap, .drag = split_drag, .swipe_claim = split_claim };

static void pills_cmd(const char *a, const char *b)
{
    static const struct { const char *n; const fig_screen_t *s; } T[] = { { "sizes", &SIZES_S }, { "disc", &DISC_S }, { "halves", &HALF_S }, { "row", &ROW_S }, { "split", &SPLIT_S } };
    for (size_t i = 0; a && i < sizeof T / sizeof T[0]; i++) if (!strncmp(a, T[i].n, strlen(T[i].n))) fixture_push = T[i].s;
}
