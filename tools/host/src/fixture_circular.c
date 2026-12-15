// The OS's test fixture for the circular controls (fig_circular.h): each control on a screen of the host only, opened
// with the console word `circular NAME` (scenarios/p8-circular.scn). No app is registered, so the launcher's goldens don't
// move. The apps that use them (Timer's Alarm page and Custom, Level, Sample UI) are the controls in
// real use; these are their goldens as OS components.
#include <stdio.h>
#include <string.h>
#include "figos.h"

static void cnodraw(const fig_xf_t *f, float a) { }

// ----- carousel -----
static int ck = 1;
static const int CMIN[] = { 4, 7, 10, 12, 18, 20, 45 };
static const char *const CNAME[] = { "Tea", "Egg", "Pasta", "Pizza", "Rice", "Nap", "Bread" };
static void c_item(const fig_xf_t *f, float a, int i, float x, float y, float r, float lit, void *ctx)
{
    const fig_theme_t *th = fig_theme();
    float k = r / 110;
    fig_circle(f, x, y, r, (fig_color_t){ th->surfaceContainerLow.r + (th->surfaceContainer.r - th->surfaceContainerLow.r) * lit,
                                          th->surfaceContainerLow.g + (th->surfaceContainer.g - th->surfaceContainerLow.g) * lit,
                                          th->surfaceContainerLow.b + (th->surfaceContainer.b - th->surfaceContainerLow.b) * lit }, a);
    char s[8]; snprintf(s, sizeof s, "%d", CMIN[i]);
    fig_circ_text(&FIG_TYPE_NUMERAL_LARGE, s, f, x, y - 6 * k, k * 0.84f * 0.9f, th->onSurface, a * (0.6f + 0.4f * lit));
    fig_circ_text(&FIG_TYPE_BODY_SMALL, "min", f, x, y + 44 * k, k, th->onSurfaceVariant, a * (0.6f + 0.4f * lit));
}
static const char *c_name(int i, void *ctx) { return CNAME[i]; }
static fig_carousel_t CAR;
static void car_enter(void) { CAR = (fig_carousel_t){ .n = 7, .value = &ck, .draw_item = c_item, .name = c_name }; fig_carousel_init(&CAR); }
static void car_step(float dt) { fig_carousel_step(&CAR, dt); }
static void car_mv(const fig_xf_t *f, float a) { fig_carousel_draw(f, a, &CAR); }
static bool car_box(int b[4]) { return fig_carousel_moving_box(&CAR, b); }
static void car_press(float x, float y, bool d) { fig_carousel_press(&CAR, x, y, d); }
static void car_tap(float x, float y) { fig_carousel_tap(&CAR, x, y); }
static bool car_drag(int p, int ax, float dx, float dy, float v) { return fig_carousel_drag(&CAR, p, ax, dx, dy, v); }
static bool car_claim(float x, float y) { return fig_carousel_claim(&CAR, x, y); }
static const fig_screen_t CAR_S = { .name = "circular: carousel", .enter = car_enter, .step = car_step, .draw = cnodraw, .draw_moving = car_mv,
                                    .moving_box = car_box, .press = car_press, .tap = car_tap, .drag = car_drag, .swipe_claim = car_claim };

// ----- dot dial -----
static float dv = 150;
static fig_dot_dial_t DOT;
static void dot_text(float deg, bool held, char *v, int nv, char *s, int ns, void *ctx) { snprintf(v, nv, "%d", (int)(deg / 6 + 0.5f)); snprintf(s, ns, "Minutes"); }
static void dot_enter(void) { DOT = (fig_dot_dial_t){ .value = &dv, .a0 = 0, .a1 = 330, .steps = 6, .disc_r = 204, .field = FIG_FIELD_DOT, .text = dot_text }; fig_dot_dial_init(&DOT); }
static void dot_step(float dt) { fig_dot_dial_step(&DOT, dt); }
static void dot_mv(const fig_xf_t *f, float a) { fig_dot_dial_draw(f, a, &DOT); }
static bool dot_box(int b[4]) { return fig_dot_dial_moving_box(&DOT, b); }
static void dot_press(float x, float y, bool d) { fig_dot_dial_press(&DOT, x, y, d); }
static void dot_tap(float x, float y) { fig_dot_dial_tap(&DOT, x, y); }
static bool dot_drag(int p, int ax, float dx, float dy, float v) { return fig_dot_dial_drag(&DOT, p, ax, dx, dy, v); }
static bool dot_claim(float x, float y) { return fig_dot_dial_claim(&DOT, x, y); }
static const fig_screen_t DOT_S = { .name = "circular: dot dial", .enter = dot_enter, .step = dot_step, .draw = cnodraw, .draw_moving = dot_mv,
                                    .moving_box = dot_box, .press = dot_press, .tap = dot_tap, .drag = dot_drag, .swipe_claim = dot_claim,
                                    .field = FIG_FIELD_DOT };

// ----- twin wheels, dark and light -----
static int wh = 9, wm = 50;
static fig_wheels_t WH;
static bool wlight;
static void wh_enter(void)
{
    WH = (fig_wheels_t){ .w = { { .n = 24, .cyclic = true, .value = &wh }, { .n = 60, .cyclic = true, .value = &wm } },
                         .field = wlight ? FIG_FIELD_LIGHT : 0 };
    fig_wheels_init(&WH);
}
static void wh_step(float dt) { fig_wheels_step(&WH, dt); }
static void wh_mv(const fig_xf_t *f, float a) { fig_wheels_draw(f, a, &WH); }
static bool wh_box(int b[4]) { return fig_wheels_moving_box(&WH, b); }
static void wh_press(float x, float y, bool d) { fig_wheels_press(&WH, x, y, d); }
static void wh_tap(float x, float y) { fig_wheels_tap(&WH, x, y); }
static bool wh_drag(int p, int ax, float dx, float dy, float v) { return fig_wheels_drag(&WH, p, ax, dx, dy, v); }
static const fig_screen_t WH_S = { .name = "circular: wheels", .enter = wh_enter, .step = wh_step, .draw = cnodraw, .draw_moving = wh_mv,
                                   .moving_box = wh_box, .press = wh_press, .tap = wh_tap, .drag = wh_drag };
static const fig_screen_t WHL_S = { .name = "circular: wheels light", .enter = wh_enter, .step = wh_step, .draw = cnodraw, .draw_moving = wh_mv,
                                    .moving_box = wh_box, .press = wh_press, .tap = wh_tap, .drag = wh_drag, .field = FIG_FIELD_LIGHT };

// ----- mode dial -----
static int mk = 2;
static const fig_mode_item_t MODES[] = { { FIG_ICON_SUNNY, "Morning", "Kitchen on, blinds open" }, { FIG_ICON_LAPTOP, "Work", "Desk lamp on, 4000 K" },
                                         { FIG_ICON_COFFEE, "Dinner", "Dining room at 40 %" }, { FIG_ICON_MUSIC_NOTE, "Music", "Living room speakers on" },
                                         { FIG_ICON_CLEAR_NIGHT, "Night", "All lights off but the hall" }, { FIG_ICON_LOCK, "Away", "Lights off, doors locked" } };
static fig_mode_dial_t MD;
static void md_enter(void) { MD = (fig_mode_dial_t){ .items = MODES, .n = 6, .value = &mk }; fig_mode_dial_init(&MD); }
static void md_step(float dt) { fig_mode_dial_step(&MD, dt); }
static void md_mv(const fig_xf_t *f, float a) { fig_mode_dial_draw(f, a, &MD); }
static bool md_box(int b[4]) { return fig_mode_dial_moving_box(&MD, b); }
static void md_press(float x, float y, bool d) { fig_mode_dial_press(&MD, x, y, d); }
static void md_tap(float x, float y) { fig_mode_dial_tap(&MD, x, y); }
static bool md_drag(int p, int ax, float dx, float dy, float v) { return fig_mode_dial_drag(&MD, p, ax, dx, dy, v); }
static bool md_claim(float x, float y) { return fig_mode_dial_claim(&MD, x, y); }
static const fig_screen_t MD_S = { .name = "circular: mode dial", .enter = md_enter, .step = md_step, .draw = cnodraw, .draw_moving = md_mv,
                                   .moving_box = md_box, .press = md_press, .tap = md_tap, .drag = md_drag, .swipe_claim = md_claim };

// ----- thermostat -----
static float tv = 21, tp = 19.5f;
static fig_thermo_t TH;
static void th_enter(void) { TH = (fig_thermo_t){ .value = &tv, .previous = &tp, .field = FIG_FIELD_HEAT }; fig_thermo_init(&TH); }
static void th_step(float dt) { fig_thermo_step(&TH, dt); }
static void th_mv(const fig_xf_t *f, float a) { fig_thermo_draw(f, a, &TH); }
static bool th_box(int b[4]) { return fig_thermo_moving_box(&TH, b); }
static void th_press(float x, float y, bool d) { fig_thermo_press(&TH, x, y, d); }
static void th_tap(float x, float y) { fig_thermo_tap(&TH, x, y); }
static bool th_drag(int p, int ax, float dx, float dy, float v) { return fig_thermo_drag(&TH, p, ax, dx, dy, v); }
static bool th_claim(float x, float y) { return fig_thermo_claim(&TH, x, y); }
static const fig_screen_t TH_S = { .name = "circular: thermostat", .enter = th_enter, .step = th_step, .draw = cnodraw, .draw_moving = th_mv,
                                   .moving_box = th_box, .press = th_press, .tap = th_tap, .drag = th_drag, .swipe_claim = th_claim,
                                   .field = FIG_FIELD_HEAT };

// ----- completing ring -----
static float rb = 0.62f, rw = 0.35f;
static int rcur;
static void r_pct(float v, char *o, int n) { snprintf(o, n, "%d%%", (int)(v * 100 + 0.5f)); }
static void r_k(float v, char *o, int n) { snprintf(o, n, "%d K", (int)((2700 + (6500 - 2700) * v) / 100 + 0.5f) * 100); }
static const fig_ring_param_t RP[] = { { "Brightness", &rb, r_pct }, { "Warmth", &rw, r_k } };
static fig_ring_t RG;
static void rg_enter(void) { RG = (fig_ring_t){ .params = RP, .n = 2, .cur = &rcur, .field = FIG_FIELD_RING }; fig_ring_init(&RG); }
static void rg_step(float dt) { fig_ring_step(&RG, dt); }
static void rg_mv(const fig_xf_t *f, float a) { fig_ring_draw(f, a, &RG); }
static bool rg_box(int b[4]) { return fig_ring_moving_box(&RG, b); }
static void rg_press(float x, float y, bool d) { fig_ring_press(&RG, x, y, d); }
static void rg_tap(float x, float y) { fig_ring_tap(&RG, x, y); }
static bool rg_drag(int p, int ax, float dx, float dy, float v) { return fig_ring_drag(&RG, p, ax, dx, dy, v); }
static bool rg_claim(float x, float y) { return fig_ring_claim(&RG, x, y); }
static const fig_screen_t RG_S = { .name = "circular: ring", .enter = rg_enter, .step = rg_step, .draw = cnodraw, .draw_moving = rg_mv,
                                   .moving_box = rg_box, .press = rg_press, .tap = rg_tap, .drag = rg_drag, .swipe_claim = rg_claim,
                                   .field = FIG_FIELD_RING };

// ----- slice chart -----
static float sv[6] = { 0.8f, 0.65f, 0.2f, 0.35f, 0.3f, 0.5f };
static const fig_slice_t SL[] = { { "Sleep", &sv[0] }, { "Work", &sv[1] }, { "Move", &sv[2] }, { "Read", &sv[3] }, { "Friends", &sv[4] }, { "Rest", &sv[5] } };
static fig_slices_t SC;
static void sc_enter(void) { SC = (fig_slices_t){ .items = SL, .n = 6 }; fig_slices_init(&SC); }
static void sc_step(float dt) { fig_slices_step(&SC, dt); }
static void sc_mv(const fig_xf_t *f, float a) { fig_slices_draw(f, a, &SC); }
static bool sc_box(int b[4]) { return fig_slices_moving_box(&SC, b); }
static void sc_press(float x, float y, bool d) { fig_slices_press(&SC, x, y, d); }
static void sc_tap(float x, float y) { fig_slices_tap(&SC, x, y); }
static bool sc_drag(int p, int ax, float dx, float dy, float v) { return fig_slices_drag(&SC, p, ax, dx, dy, v); }
static bool sc_claim(float x, float y) { return fig_slices_claim(&SC, x, y); }
static const fig_screen_t SC_S = { .name = "circular: slices", .enter = sc_enter, .step = sc_step, .draw = cnodraw, .draw_moving = sc_mv,
                                   .moving_box = sc_box, .press = sc_press, .tap = sc_tap, .drag = sc_drag, .swipe_claim = sc_claim };

// ----- cross pad -----
static float px_ = -0.42f, py_ = 0.5f;
static fig_pad_t PD;
static void pd_enter(void) { PD = (fig_pad_t){ .x = &px_, .y = &py_, .r = 178, .labels = { "Bright", "Warm", "Dim", "Cool" }, .magnet = true, .field = FIG_FIELD_PAD }; fig_pad_init(&PD); }
static void pd_step(float dt) { fig_pad_step(&PD, dt); }
static void pd_mv(const fig_xf_t *f, float a) { fig_pad_draw(f, a, &PD); }
static bool pd_box(int b[4]) { return fig_pad_moving_box(&PD, b); }
static void pd_press(float x, float y, bool d) { fig_pad_press(&PD, x, y, d); }
static void pd_tap(float x, float y) { fig_pad_tap(&PD, x, y); }
static bool pd_drag(int p, int ax, float dx, float dy, float v) { return fig_pad_drag(&PD, p, ax, dx, dy, v); }
static bool pd_claim(float x, float y) { return fig_pad_claim(&PD, x, y); }
static const fig_screen_t PD_S = { .name = "circular: pad", .enter = pd_enter, .step = pd_step, .draw = cnodraw, .draw_moving = pd_mv,
                                   .moving_box = pd_box, .press = pd_press, .tap = pd_tap, .drag = pd_drag, .swipe_claim = pd_claim,
                                   .field = FIG_FIELD_PAD };

static void circular_cmd(const char *a, const char *rest)
{
    (void)rest;
    const fig_screen_t *s = NULL;
    wlight = false;
    if (!a) return;
    if (!strcmp(a, "carousel")) s = &CAR_S;
    else if (!strcmp(a, "dot")) s = &DOT_S;
    else if (!strcmp(a, "wheels")) s = &WH_S;
    else if (!strcmp(a, "wheels-light")) { wlight = true; s = &WHL_S; }
    else if (!strcmp(a, "mode")) s = &MD_S;
    else if (!strcmp(a, "thermo")) s = &TH_S;
    else if (!strcmp(a, "ring")) s = &RG_S;
    else if (!strcmp(a, "slices")) s = &SC_S;
    else if (!strcmp(a, "pad")) s = &PD_S;
    if (s) fixture_push = s;                     // (pushed on the frame loop: os_test_main.c)
}
