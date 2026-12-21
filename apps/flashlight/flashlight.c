// Flashlight: the glass one light flat colour (FIG_FIELD_LIGHT), the panel at full brightness and kept on while it
// shows. A tap, a swipe right or the top button puts it away. Opened from the launcher or quick settings' tile.
#include "flashlight.h"

static const fig_screen_t MAIN;

static void draw(const fig_xf_t *f, float a) { (void)f; (void)a; }   // the field is the light
static void tap(float x, float y) { (void)x; (void)y; fig_nav_back(); }

static void on_frame(float dt)
{
    (void)dt;
    bool on = fig_nav_top() == &MAIN;
    fig_screen_keep_on(&FLASHLIGHT_APP, on);
    fig_screen_full_brightness(&FLASHLIGHT_APP, on);
}

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }

static const fig_screen_t MAIN = { .name = "flashlight", .app = &FLASHLIGHT_APP, .draw = draw, .tap = tap,
                                   .field = FIG_FIELD_LIGHT };

const fig_app_t FLASHLIGHT_APP = {
    .id = "flashlight", .name = "Flashlight", .icon = FIG_ICON_LIGHTBULB, .seed = 0xFACD35,
    .on_frame = on_frame, .on_open = on_open,
};
