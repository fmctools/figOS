// Flashlight, as the stock's: pages of light swiped sideways (white, red, green, blue, white blinking), each the whole
// glass. It opens at the user's brightness; a tap puts the panel at full, another tap back. A swipe right on the first
// page, the left edge or the top button puts it away. Opened from the launcher or quick settings' tile.
#include "flashlight.h"

#include <math.h>

enum { WHITE, RED, GREEN, BLUE, BLINK, NPAGES };
#define BLINK_S 0.5f                                        // on, then off, this long each

static const fig_screen_t MAIN;
static fig_spring_t pg;                                     // the page shown, fractional while it slides
static int page;
static bool full, lit = true, dragging;
static float pgAtDown, downX, downY, blinkT;

static fig_color_t light(int p)
{
    const fig_theme_t *th = fig_theme();
    switch (p) {
    case RED: return th->error;
    case GREEN: return th->success;
    case BLUE: return th->info;
    default: return fig_field(FIG_FIELD_LIGHT)->field;    // white, and the blink's
    }
}

static void enter(void) { full = false; lit = true; blinkT = 0; fig_spring_init(&pg, (float)page, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f); }

static void step(float dt)
{
    fig_spring_step(&pg, dt);
    blinkT = page == BLINK && !dragging ? fmodf(blinkT + dt, 2 * BLINK_S) : 0;     // lit from the start, still while it slides
    lit = blinkT < BLINK_S;
}

static void draw(const fig_xf_t *f, float a)
{
    for (int p = 0; p < NPAGES; p++) {
        float off = (p - pg.value) * FIG_REF_W;
        if (fabsf(off) >= FIG_REF_W) continue;
        if (p == BLINK && !lit) continue;                   // the dark half of a blink: the black glass
        fig_circle(f, FIG_REF_C + off, FIG_REF_C, FIG_REF_C, light(p), a);
    }
    fig_page_indicator(f, a, NPAGES, pg.value);
}

static void press(float x, float y, bool down) { if (down) { downX = x; downY = y; } }

static void tap(float x, float y)
{
    (void)x; (void)y;
    full = !full;
    fig_sfx(FIG_SFX_CLICK);
}

static void go_page(int p) { if (p != page) { page = p; fig_sfx(FIG_SFX_CLICK); } fig_spring_to(&pg, (float)page); }
static bool drag(int phase, int axis, float dx, float dy, float v)
{
    (void)dy;
    if (phase == FIG_DRAG_BEGIN) {
        if (axis == 1) return false;
        if (page == 0 && dx > 0) { fig_nav_grab(FIG_GRAB_BACK, NULL, downX, downY); return false; }   // right on the first page: back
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
        to = to < 0 ? 0 : to > last ? (int)last : to;
        fig_spring_init(&pg, pg.value, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f);
        go_page(to);
    }
    return true;
}

static void on_frame(float dt)
{
    (void)dt;
    bool on = fig_nav_top() == &MAIN;
    fig_screen_keep_on(&FLASHLIGHT_APP, on);
    fig_screen_full_brightness(&FLASHLIGHT_APP, on && full);
}

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }

static const fig_screen_t MAIN = { .name = "flashlight", .app = &FLASHLIGHT_APP, .enter = enter, .step = step, .draw = draw,
                                   .press = press, .tap = tap, .drag = drag, .swipe = FIG_SWIPE_CONTENT };

const fig_app_t FLASHLIGHT_APP = {
    .id = "flashlight", .name = "Flashlight", .icon = FIG_ICON_LIGHTBULB, .seed = 0xFACD35,
    .on_frame = on_frame, .on_open = on_open,
};
