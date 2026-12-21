// A test fixture, not an app (2026-10-17: the Stopwatch app became the Timer app's second page). The OS's own scenarios
// and goldens (make test: the launcher, the buttons, the EdgeButton through a push, an app as the face) were written
// against this small one-screen app with an EdgeButton, so os_test_main.c keeps it, unchanged, under its old id.
// Start and stop with the EdgeButton or the top button, reset with the small one.
#include "fig_os.h"
extern const fig_app_t STOPWATCH_APP;

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define C 233.0f

static double startedAt, elapsed;    // s
static bool running;
static int pressed;                   // 2: reset

static double shown(void) { return elapsed + (running ? fig_now() - startedAt : 0); }

static void sw_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    double t = shown();
    int cs = (int)(t * 100) % 100, s = (int)t % 60, m = (int)(t / 60);
    char big[16], small[8];
    snprintf(big, sizeof big, "%d:%02d", m, s);
    snprintf(small, sizeof small, ".%02d", cs);
    fig_list_header(f, a, "Stopwatch", C, 66);
    float w = fig_text_c(&FIG_TYPE_NUMERAL_LARGE, big, f, C - 24, 120, th->onSurface, a);
    fig_text(&FIG_TYPE_NUMERAL_EXTRA_SMALL, small, f, C - 24 + w / 2 + 4, 162, th->onSurfaceVariant, a);
    // reset: a tonal 80 px circle; start / stop: the screen's bottom action (the OS draws it as the EdgeButton)
    fig_circle(f, C, 288, 40, th->surfaceContainer, a);
    if (pressed == 2) fig_circle(f, C, 288, 40, th->onSurface, a * 0.1f);
    fig_icon(f, FIG_ICON_CLOSE, C, 288, 36, t > 0 ? th->onSurface : th->outline, a);
}

static bool on_reset(float x, float y) { return (x - C) * (x - C) + (y - 288) * (y - 288) < 48 * 48; }
static void sw_press(float x, float y, bool down) { pressed = down && on_reset(x, y) ? 2 : 0; }
static void sw_tap(float x, float y) { if (on_reset(x, y)) { elapsed = 0; startedAt = fig_now(); fig_sfx(FIG_SFX_CLICK); } }

static void start_stop(void)
{
    if (running) { elapsed += fig_now() - startedAt; running = false; } else { startedAt = fig_now(); running = true; }
}
static const char *sw_edge(int *icon, bool *tonal)
{
    *icon = running ? FIG_ICON_PAUSE : FIG_ICON_PLAY; *tonal = running;
    return running ? "Stop" : shown() > 0 ? "Resume" : "Start";
}

// the top button is the app's while it's on top (figos.h): a press starts and stops it, as on a real stopwatch; a hold
// isn't taken (it does nothing)
static bool sw_top_press(void) { start_stop(); fig_sfx(FIG_SFX_CLICK); return true; }

static const fig_screen_t SW = { .name = "stopwatch", .app = &STOPWATCH_APP, .time = true, .draw = sw_draw, .press = sw_press, .tap = sw_tap,
                                 .top_press = sw_top_press, .edge_action = sw_edge, .edge_tap = start_stop };
static void sw_open(void) { fig_nav_push(&SW, FIG_ENTER_PUSH); }

/// The launcher's ring while it runs: the current minute's seconds, like a stopwatch hand.
static float sw_progress(void) { return running ? (float)(shown() - 60 * (int)(shown() / 60)) / 60 : -1; }

// ----- on the watch face (API 1.3): its time as short text; the face counts it up from startedAt while it runs -----
static bool comp_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    double t = shown();
    if (!running && t <= 0) d->type = FIG_COMP_EMPTY;   // never started, or reset ("0:00" in a slot the user chose)
    d->icon = FIG_ICON_STOPWATCH;
    if (running) d->count_from = startedAt - elapsed;
    else {
        int s = (int)t;
        fig_comp_time(d->text, s);
        d->tint = FIG_TINT_QUIET;
    }
    snprintf(d->desc, sizeof d->desc, "Stopwatch%s", running ? ", running" : "");
    (void)type;
    return true;
}
static const fig_comp_provider_t SW_TIME = { .id = "stopwatch.time", .name = "Stopwatch",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = comp_get };
static const fig_comp_provider_t *const SW_COMPS[] = { &SW_TIME, NULL };
// the console (a developer's aid, and the scenarios'): stopwatch run | stop | off | SECONDS [run]
static void cmd_sw(const char *a, const char *b)
{
    if (!a) return;
    char buf[32];
    snprintf(buf, sizeof buf, "%s %s", a, b ? b : "");
    if (!strncmp(buf, "off", 3)) { running = false; elapsed = 0; return; }
    if (!strncmp(buf, "stop", 4)) { if (running) start_stop(); return; }
    if (!strncmp(buf, "run", 3)) { if (!running) start_stop(); return; }
    int s = atoi(buf);
    running = false; elapsed = s;                          // (stopped first: the frame loop never sees a half-set one)
    if (strstr(buf, "run")) start_stop();
}
static void sw_start(void) { (void)cmd_sw; }   // (the console word "stopwatch" is the Timer app's now)
static void sw_frame(float dt)
{
    if (fixture_push) { const fig_screen_t *s = fixture_push; fixture_push = NULL; fig_nav_push(s, FIG_ENTER_PUSH); }
    if (fixture_mistake == 1) for (volatile int spin = 1; spin;) {}           // (mistake spin: never returns)
    if (fixture_mistake == 2) { fixture_mistake = 0; vTaskDelay(pdMS_TO_TICKS(4000)); }   // (mistake block: 4 s)
    static bool was; static double wasT = -1, wasStart;
    (void)dt;
    if (running != was || (running ? startedAt - elapsed != wasStart : shown() != wasT)) {
        was = running; wasT = shown(); wasStart = startedAt - elapsed;
        (void)SW_COMPS;                                      // (stopwatch.time is the Timer app's now)
    }
}

const fig_app_t STOPWATCH_APP = { .id = "stopwatch", .name = "Stopwatch", .icon = FIG_ICON_STOPWATCH, .seed = 0x9BC2E5, .on_open = sw_open,
                                  .progress = sw_progress, .on_frame = sw_frame, .on_start = sw_start, 
                                  .face_screen = &SW,     // it can be the watch face (Settings › Apps › Stopwatch)
                                  .quick_settings = true };   // it opts into quick settings (no blind): the OS's tests of them over an app
