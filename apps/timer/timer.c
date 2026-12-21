// Timer: the clock tools in one app (2026-10-17: Timer and Stopwatch were consolidated; 2026-11-03:
// the Alarm is its third page). Three pages side by side, Pixel Device's way: one strong element (the digits), two
// round buttons under them in the same places on the first two (the secondary on the left, the primary on the right),
// nothing at the bottom edge but the page dots.
//   Timer      a countdown; while one is set, an 8 px ring at the rim empties; the presets (1–30 min and Custom) on
//              the carousel of circles (the list button, or a swipe up): the middle one (or Start) sets it and it
//              runs back on this page; Custom is the dot dial, let go on a length and it runs here; with none set, a tap on the digits opens the setting page (the pill slider: rest,
//              fill, Start, 1 to 60 minutes); when it ends: a sound and a notification
//   Stopwatch  a count-up with hundredths; reset and start/stop
//   Alarm      one wake alarm on the twin wheels (fig_circular.h; hours left, minutes right, the next value below the
//              current one); under them the repeat and when it rings ("Mon–Fri · Rings in 9 h 12 min", "Daily ·
//              Rings Mon 07:30"); a tap there brings the repeat's blind (Off, Once, Mon–Fri, Daily, then Settings: Get
//              louder, Test the sound) down from the top, TimeText staying centred (its capsule is never shown). It rings at its time (fig_wake_at with the screen off), louder each time until a touch, with a
//              notification
// Swipe left for the next page, right for the one before; a swipe right on the Timer page (or from the left edge) is
// back. The top button starts and pauses what the page shows (and stops a ringing alarm). On the face: timer.left (a
// countdown) and stopwatch.time (a count-up), an ongoing activity while the timer runs, a tile (the timer). The
// launcher's ring: the timer's time left, else the stopwatch's minute. Pomodoro is its own app (a dial that drains).
//
// Settings keys: tmr.page (the page it opens on: 0 timer, 1 stopwatch, 2 alarm); al.h, al.m (the alarm's time), al.rep
// (0 off, 1 once, 2 Mon–Fri, 3 daily), al.loud (0/1), as the Alarm app kept them. The old Stopwatch app had none to
// migrate; its complication id (stopwatch.time) and console word (stopwatch) are kept, so faces and scenarios keep working.
#include "timer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "figos.h"

static const char *TAG = "timer";


// ===== the timer =====

static float total = 300;            // s
static float left_ = 300;            // s, while paused
static double endsAt;                // fig_now() when it ends, while running
static bool running;
static bool armed;                   // a timer is set (started once, or a preset chosen): the face and the ring show it

static float remaining(void)
{
    if (!running) return left_;
    float r = (float)(endsAt - fig_now());
    return r > 0 ? r : 0;
}

static void toggle(void)
{
    if (running) { left_ = remaining(); running = false; }
    else { if (left_ <= 0) left_ = total; endsAt = fig_now() + left_; running = true; armed = true; }
}
static void start_pause(void) { toggle(); fig_sfx(FIG_SFX_CLICK); }
static void reset(void) { running = false; left_ = total; armed = false; fig_sfx(FIG_SFX_CLICK); }

// ===== the stopwatch =====

static double swStart, swElapsed;    // s
static bool swRunning;
static double sw_shown(void) { return swElapsed + (swRunning ? fig_now() - swStart : 0); }
static void sw_toggle(void)
{
    if (swRunning) { swElapsed += fig_now() - swStart; swRunning = false; } else { swStart = fig_now(); swRunning = true; }
}
static void sw_reset(void) { swRunning = false; swElapsed = 0; }

// ===== the alarm (the Alarm app's, 2026-11-02, moved here) =====

static const char *const REPEAT[] = { "Off", "Once", "Mon–Fri", "Daily" };
static int hh = 7, mm = 30, rep = 2;
static bool louder = true;
static bool ringing; static int rings; static double nextRing; static int rangKey = -1;

static void al_save(void)
{
    char b[8];
    snprintf(b, sizeof b, "%d", hh); fig_settings_set(&TIMER_APP, "al.h", b);
    snprintf(b, sizeof b, "%d", mm); fig_settings_set(&TIMER_APP, "al.m", b);
    snprintf(b, sizeof b, "%d", rep); fig_settings_set(&TIMER_APP, "al.rep", b);
    fig_settings_set(&TIMER_APP, "al.loud", louder ? "1" : "0");
}
// the clock: minutes until it rings (−1: the time isn't known yet, or it's off)
static bool now_local(struct tm *t) { time_t s = time(NULL); localtime_r(&s, t); return t->tm_year + 1900 >= 2024; }
static bool day_ok(int wday) { return rep == 1 || rep == 3 || (rep == 2 && wday >= 1 && wday <= 5); }
static int minutes_to(void)
{
    struct tm t;
    if (rep == 0 || !now_local(&t)) return -1;
    int now = t.tm_hour * 60 + t.tm_min, at = hh * 60 + mm;
    for (int d = 0; d < 8; d++) {
        int m = d * 1440 + at - now;
        if (m <= 0 && d == 0) continue;
        if (day_ok((t.tm_wday + d) % 7)) return m;
    }
    return -1;
}
static void al_status(char *o, int n)
{
    if (rep == 0) { snprintf(o, n, "Off"); return; }
    static const char *const DAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    int m = minutes_to();
    struct tm t;
    const char *r = REPEAT[rep];                         // the repeat first: "Mon–Fri · Rings in 5 h 16 min"
    if (m < 0) snprintf(o, n, "%s · Rings at %02d:%02d", r, hh, mm);
    else if (m < 1440) snprintf(o, n, "%s · Rings in %d h %d min", r, m / 60, m % 60);
    else if (now_local(&t)) snprintf(o, n, "%s · Rings %s %02d:%02d", r, DAY[(t.tm_wday + (t.tm_hour * 60 + t.tm_min + m) / 1440) % 7], hh, mm);
    else snprintf(o, n, "%s · Rings at %02d:%02d", r, hh, mm);
}
static void stop_ringing(void) { ringing = false; }
static void open_alarm(void *ctx);
static void ring_now(void)
{
    ringing = true; rings = 0; nextRing = fig_now();
    char s[32]; snprintf(s, sizeof s, "%02d:%02d", hh, mm);
    fig_notify(&TIMER_APP, "Alarm", s, open_alarm, NULL);
    ESP_LOGI(TAG, "Alarm ringing: %s", s);
}
static volatile bool ringAsked, saveAsked;   // the console's `alarm …` (its own task): acted on on the frame loop
/// Each frame: rings at its minute; returns when on_frame must run next with the screen off (0: no need).
static double al_frame(void)
{
    double wake = 0;
    if (ringAsked) { ringAsked = false; ring_now(); }
    if (saveAsked) { saveAsked = false; al_save(); }
    struct tm t;
    if (rep != 0 && now_local(&t)) {
        int key = t.tm_yday * 1440 + t.tm_hour * 60 + t.tm_min;
        if (t.tm_hour == hh && t.tm_min == mm && day_ok(t.tm_wday) && key != rangKey) {
            rangKey = key;
            ring_now();
            if (rep == 1) { rep = 0; al_save(); }
        }
        int m = minutes_to();
        if (m > 0) wake = fig_now() + (m * 60 - t.tm_sec);       // its next ring
    }
    if (ringing && fig_now() >= nextRing) {
        // louder each time (there is no vibration motor): 0.6 … 2.5 of the usual level, every 6 s, until a touch
        static const float GAIN[] = { 0.6f, 1.0f, 1.4f, 1.9f, 2.5f, 2.5f, 2.5f, 2.5f };
        fig_sfx_gain(FIG_SFX_ALARM, louder ? GAIN[rings] : 1.0f);
        nextRing = fig_now() + 6;
        if (++rings >= (int)(sizeof GAIN / sizeof GAIN[0])) ringing = false;
    }
    if (ringing) wake = nextRing;
    return wake;
}

static void open_main(void *ctx);

// ===== on the watch face (API 1.3) =====

/// timer.left: a ranged value that empties (the face counts it down from endsAt), or short text; EMPTY with no timer set
/// ("0:00" in a slot the user chose).
static bool comp_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    float r = remaining();
    d->icon = FIG_ICON_HOURGLASS;
    if (!armed) { d->type = FIG_COMP_EMPTY; fig_comp_time(d->text, 0); d->tint = FIG_TINT_QUIET; snprintf(d->desc, sizeof d->desc, "Timer"); return true; }
    d->min = 0; d->max = total; d->value = r;
    if (running) d->count_to = endsAt;
    else fig_comp_time(d->text, (int)(r + 0.999f));
    snprintf(d->desc, sizeof d->desc, "Timer%s", running ? ", running" : r <= 0 ? ", done" : ", paused");
    (void)type;
    return true;
}
/// stopwatch.time: its time as short text; the face counts it up from its start while it runs.
static bool sw_comp_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    double t = sw_shown();
    d->icon = FIG_ICON_STOPWATCH;
    if (!swRunning && t <= 0) d->type = FIG_COMP_EMPTY;      // (its "0:00" shows in a slot the user chose)
    if (swRunning) d->count_from = swStart - swElapsed;
    else { fig_comp_time(d->text, (int)t); d->tint = FIG_TINT_QUIET; }
    snprintf(d->desc, sizeof d->desc, "Stopwatch%s", swRunning ? ", running" : "");
    (void)type;
    return true;
}
static const fig_comp_provider_t TIMER_LEFT = { .id = "timer.left", .name = "Timer",
    .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = comp_get };
static const fig_comp_provider_t SW_TIME = { .id = "stopwatch.time", .name = "Stopwatch",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = sw_comp_get };
static const fig_comp_provider_t *const TIMER_COMPS[] = { &TIMER_LEFT, &SW_TIME, NULL };

static int ongoing = -1;
static void face_follow(void)
{
    static bool wasRunning, wasArmed; static float wasLeft = -1, wasTotal = -1; static double wasEnds;
    if (!(running == wasRunning && armed == wasArmed && total == wasTotal && (running ? endsAt == wasEnds : left_ == wasLeft))) {
        wasRunning = running; wasArmed = armed; wasLeft = left_; wasTotal = total; wasEnds = endsAt;
        fig_comp_changed("timer.left");
        if (ongoing >= 0) { fig_ongoing_end(ongoing); ongoing = -1; }      // a new end time: the activity again, on it
        if (running)
            ongoing = fig_ongoing_start(&TIMER_APP, &(fig_ongoing_t){ .icon = FIG_ICON_HOURGLASS,
                                        .progress = total > 0 ? remaining() / total : 0, .status = "Timer %T", .count_to = endsAt });
    } else if (running && ongoing >= 0) fig_ongoing_update(ongoing, total > 0 ? remaining() / total : 0, NULL);
    static bool swWas; static double swWasT = -1, swWasStart;
    if (swRunning != swWas || (swRunning ? swStart - swElapsed != swWasStart : sw_shown() != swWasT)) {
        swWas = swRunning; swWasT = sw_shown(); swWasStart = swStart - swElapsed;
        fig_comp_changed("stopwatch.time");
    }
}

static void on_frame(float dt)
{
    (void)dt;
    face_follow();
    if (running && remaining() <= 0) {
        running = false; left_ = 0;
        fig_sfx(FIG_SFX_SUCCESS);
        fig_notify(&TIMER_APP, "Timer", "Time's up", open_main, NULL);
    }
    // the screen off: on_frame at the timer's end or the alarm's next ring, whichever comes first (API 1.17: one per app)
    double wake = al_frame();
    if (running && (wake <= 0 || endsAt < wake)) wake = endsAt;
    if (wake > 0) fig_wake_at(&TIMER_APP, wake);
    fig_screen_keep_on(&TIMER_APP, (running && remaining() <= 10) || ringing);   // its last 10 s, and the alarm (API 1.18)
}

// ===== the screen: two pages =====

extern const fig_screen_t TIMER_PRESETS, TIMER_SET;
static const fig_screen_t TIMER_MAIN;

#define NPAGES 3
static int page;                     // 0 timer, 1 stopwatch, 2 alarm (where it rests)
static fig_spring_t pg;                  // the page as drawn (0…1)
static fig_spring_t swPrimaryX;          // the stopwatch's primary button: in the middle until it has a time, then right
static int pressed;                  // 1 secondary, 2 primary
static bool dragging, wheelDrag, swallow;
static float pgAtDown, downX, downY;

// the buttons: the same places on both pages (a 96 px target round the smaller one)
#define BTN_Y 322.0f
#define SEC_X (FIG_REF_C - 62)
#define SEC_R 42.0f
#define PRI_X (FIG_REF_C + 52)
#define PRI_R 52.0f

static void save_page(void) { char b[4]; snprintf(b, sizeof b, "%d", page); fig_settings_set(&TIMER_APP, "tmr.page", b); }

static void round_btn_at(const fig_xf_t *f, float a, float cx, float cy, float r, int icon, bool filled, bool down)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, cx, cy, r, filled ? th->primary : th->surfaceContainer, a);
    if (down) fig_circle(f, cx, cy, r, filled ? th->onPrimary : th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, icon, cx, cy, filled ? r * 0.92f : r * 0.86f, filled ? th->onPrimary : th->onSurface, a);
}
static void round_btn(const fig_xf_t *f, float a, float cx, float r, int icon, bool filled, bool down) { round_btn_at(f, a, cx, BTN_Y, r, icon, filled, down); }

static void draw_timer(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float r = remaining(), k = f->k;
    if (armed) {                                         // the ring at the rim (its middle at r 225), only while a timer is set
        const float a0 = -60 * FIG_PI / 180, sweep = 300 * FIG_PI / 180, frac = total > 0 ? r / total : 0;
        fig_gfx_arc(FIG_X(f, FIG_REF_C), FIG_Y(f, FIG_REF_C), 225 * k, FIG_STROKE_TRACK * k, a0, a0 + sweep, th->surfaceContainer, a);
        if (frac > 0.002f) fig_gfx_arc(FIG_X(f, FIG_REF_C), FIG_Y(f, FIG_REF_C), 225 * k, FIG_STROKE_TRACK * k, a0, a0 + sweep * frac, th->primary, a);
    }
    char cap[24], big[16];
    int s = (int)(r + 0.999f), m = (int)(total + 0.5f) / 60;
    if (!armed) snprintf(cap, sizeof cap, "Timer");
    else if (r <= 0) snprintf(cap, sizeof cap, "Time's up");
    else if (!running) snprintf(cap, sizeof cap, "Paused");
    else snprintf(cap, sizeof cap, "%d min timer", m);
    if (s >= 3600) snprintf(big, sizeof big, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(big, sizeof big, "%d:%02d", s / 60, s % 60);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, cap, f, FIG_REF_C, 112, armed && r <= 0 ? th->primary : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, big, f, FIG_REF_C, 196, armed && !running && r > 0 ? th->onSurfaceVariant : th->onSurface, a);
    bool cur = page == 0;
    round_btn(f, a, SEC_X, SEC_R, armed ? FIG_ICON_CLOSE : FIG_ICON_LIST, false, cur && pressed == 1);
    round_btn(f, a, PRI_X, PRI_R, running ? FIG_ICON_PAUSE : FIG_ICON_PLAY, true, cur && pressed == 2);
}

static void draw_stopwatch(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    double t = sw_shown();
    int cs = (int)(t * 100) % 100, s = (int)t;
    char big[16], small[8];
    if (s >= 3600) snprintf(big, sizeof big, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(big, sizeof big, "%d:%02d", s / 60, s % 60);
    snprintf(small, sizeof small, ".%02d", cs);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Stopwatch", f, FIG_REF_C, 112, th->onSurfaceVariant, a);
    // the minutes and seconds and the hundredths as one group, centred; the hundredths sit on the same baseline
    const fig_text_style_t *bs = &FIG_TYPE_NUMERAL_LARGE, *ss = &FIG_TYPE_NUMERAL_EXTRA_SMALL;
    float wb = fig_text_width(bs, big), ws = fig_text_width(ss, small), x = FIG_REF_C - (wb + FIG_SPACE_XXS + ws) / 2;
    fig_text_mid(bs, big, f, x + wb / 2, 196, th->onSurface, a);
    float capB = fig_text_cap_height(bs), capS = fig_text_cap_height(ss);
    fig_text_mid(ss, small, f, x + wb + FIG_SPACE_XXS + ws / 2, 196 + capB / 2 - capS / 2, th->onSurfaceVariant, a);
    bool cur = page == 1, has = t > 0;
    float px = swPrimaryX.value, ra = a * fminf(1, fmaxf(0, (px - FIG_REF_C) / (PRI_X - FIG_REF_C)));
    if (ra > 0.004f) round_btn(f, ra, SEC_X, SEC_R, FIG_ICON_CLOSE, false, cur && pressed == 1);
    round_btn(f, a, px, PRI_R, swRunning ? FIG_ICON_PAUSE : FIG_ICON_PLAY, true, cur && pressed == 2);
    (void)has;
}

// the alarm page: the twin wheels in the Clock's own colours (black, its neutral greys, cream numerals), the status under
// them. Drawn as the screen's moving part, so a turn sends only the wheel that turns (fig_wheels_moving_box)
static fig_wheels_t W;
static char alStatus[56];
static int stchg;
#define STATUS_Y 424.0f
#define STATUS_R 212.0f             // the status's feet on this circle (the page dots are at 223)
static void al_changed(void *ctx) { al_save(); ESP_LOGI(TAG, "Alarm at %02d:%02d", hh, mm); }
static void al_init(void)
{
    W = (fig_wheels_t){ .w = { { .n = 24, .cyclic = true, .value = &hh }, { .n = 60, .cyclic = true, .value = &mm } },
                        .changed = al_changed, .top_fade = 96, .bottom_fade = 330 };   // clear of the status
    fig_wheels_init(&W);
    alStatus[0] = 0;
}
static void al_step(float dt)
{
    fig_wheels_step(&W, dt);
    char s[56];
    al_status(s, sizeof s);
    if (strcmp(s, alStatus)) { strcpy(alStatus, s); stchg = 2; } else if (stchg) stchg--;
}
static void draw_alarm(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_wheels_draw(f, a, &W);
    // along the bottom of the glass, above the page dots: a straight line this long is cut by the chord
    fig_curved_style_t st = fig_curved_bottom(&FIG_TYPE_BODY_EXTRA_SMALL);
    st.cx = FIG_X(f, FIG_REF_C); st.cy = FIG_Y(f, FIG_REF_C); st.radius = STATUS_R * f->k; st.px *= f->k; st.max_sweep = 96;
    fig_curved_draw(&st, alStatus, ringing ? th->primary : th->onSurfaceVariant, a);
}

// the alarm page's top bar: the repeat's blind, its capsule kept hidden so TimeText stays centred and whole at the top
// as on the other pages (2026-11-03); the repeat is in the status line, and a tap there brings the blind down
static int set_count(void) { return 2; }
static void set_item(int i, fig_menu_item_t *o)
{
    if (i == 0) { o->label = "Get louder"; o->kind = FIG_MENU_SWITCH; o->on = louder; }
    else { o->label = "Test the sound"; o->kind = FIG_MENU_ACTION; }
}
static void set_pick(int i)
{
    if (i == 0) { louder = !louder; al_save(); }
    else { fig_sfx(FIG_SFX_ALARM); ESP_LOGI(TAG, "FIG_SFX_ALARM (test)"); }
}
static const fig_menu_t AL_SETTINGS = { .app = &TIMER_APP, .title = "Settings", .count = set_count, .item = set_item, .pick = set_pick };
static int rep_count(void) { return 4; }
static void rep_item(int i, fig_menu_item_t *o) { o->label = REPEAT[i]; o->checked = i == rep; }
static void rep_pick(int i) { rep = i; al_save(); }
static const fig_menu_t REPEAT_M = { .app = &TIMER_APP, .title = "Repeat", .count = rep_count, .item = rep_item, .pick = rep_pick,
                                     .settings_menu = &AL_SETTINGS };
static fig_top_bar_t bar;
static const fig_top_bar_t *bar_now(void)
{
    if (pg.value - (NPAGES - 2) <= 0.002f) return NULL;
    bar = (fig_top_bar_t){ .n = 2, .slot = { { .kind = FIG_SLOT_BLIND, .label = REPEAT[rep], .menu = &REPEAT_M }, { .kind = FIG_SLOT_TIME } },
                           .hidden = 1 };
    return &bar;
}

static void m_step(float dt)
{
    fig_spring_step(&pg, dt);
    fig_spring_to(&swPrimaryX, sw_shown() > 0 ? PRI_X : FIG_REF_C);
    fig_spring_step(&swPrimaryX, dt);
    al_step(dt);
}

static void m_draw(const fig_xf_t *f, float a)
{
    float p = pg.value;
    if (p < 0.999f) { fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, -p * FIG_REF_W, 0 }); draw_timer(&g, a); }
    if (p > 0.001f && p < 1.999f) { fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, (1 - p) * FIG_REF_W, 0 }); draw_stopwatch(&g, a); }
    fig_page_indicator(f, a, NPAGES, p);
}
static void m_moving(const fig_xf_t *f, float a)
{
    float p = pg.value;
    if (p > 1.001f) { fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, (2 - p) * FIG_REF_W, 0 }); draw_alarm(&g, a); }
}
static bool m_box(int b[4])
{
    if (dragging || fig_spring_moving(&pg)) { b[0] = 0; b[1] = 0; b[2] = FIG_REF_W; b[3] = FIG_REF_H; return true; }   // paging: all of it
    if (page != 2) return false;
    bool on = fig_wheels_moving_box(&W, b);
    if (stchg) {
        int q[4] = { (int)FIG_REF_C - 180, 352, (int)FIG_REF_C + 180, 450 };   // the curved status's whole arc (96° at r 212)
        if (!on) { memcpy(b, q, sizeof q); on = true; }
        else { if (q[0] < b[0]) b[0] = q[0]; if (q[1] < b[1]) b[1] = q[1]; if (q[2] > b[2]) b[2] = q[2]; if (q[3] > b[3]) b[3] = q[3]; }
    }
    return on;
}

static int hit(float x, float y)
{
    if (page == 2) return 0;
    float dy = y - BTN_Y;
    float sx = page ? SEC_X : SEC_X, px = page ? swPrimaryX.value : PRI_X;
    bool secShown = page == 0 || sw_shown() > 0;
    if ((x - px) * (x - px) + dy * dy < (PRI_R + 4) * (PRI_R + 4)) return 2;
    if (secShown && (x - sx) * (x - sx) + dy * dy < (FIG_TARGET_MIN / 2) * (FIG_TARGET_MIN / 2)) return 1;
    if (page == 0 && !armed && x >= FIG_REF_C - 150 && x < FIG_REF_C + 150 && y >= 148 && y < 244) return 3;   // the digits: the setting page
    return 0;
}
static void m_press(float x, float y, bool down)
{
    pressed = down ? hit(x, y) : 0;
    if (down) { downX = x; downY = y; swallow = ringing; stop_ringing(); }   // the touch that stops it does nothing else
    if (page == 2) fig_wheels_press(&W, x, y, down);
}
static void m_tap(float x, float y)
{
    int h = hit(x, y);
    if (swallow) { swallow = false; return; }
    if (page == 2) {
        if (y > STATUS_Y - 40 && fabsf(x - FIG_REF_C) < 160) { fig_sfx(FIG_SFX_CLICK); fig_top_bar_open(bar_now(), 0); return; }   // the repeat
        fig_wheels_tap(&W, x, y);
        return;
    }
    if (page == 0) {
        if (h == 2) start_pause();
        else if (h == 1) { if (armed) reset(); else { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&TIMER_PRESETS, FIG_ENTER_RISE); } }
        else if (h == 3) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&TIMER_SET, FIG_ENTER_PUSH); }
    } else {
        if (h == 2) { sw_toggle(); fig_sfx(FIG_SFX_CLICK); }
        else if (h == 1) { sw_reset(); fig_sfx(FIG_SFX_CLICK); }
    }
}
static void go_page(int p) { if (p != page) { page = p; save_page(); fig_sfx(FIG_SFX_CLICK); } fig_spring_to(&pg, (float)page); }
static bool m_drag(int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN) {
        pressed = 0;
        if (axis == 1) {
            if (page == 0) { if (dy < 0) fig_nav_grab(FIG_GRAB_RISE, &TIMER_PRESETS, FIG_REF_C, FIG_REF_H); return false; }   // a swipe up: the presets rise
            if (page == 2) { wheelDrag = fig_wheels_drag(&W, phase, axis, dx, dy, v); return wheelDrag; }
            return false;
        }
        if (page == 0 && dx > 0) { fig_nav_grab(FIG_GRAB_BACK, NULL, downX, downY); return false; }   // right on the first page: back
        dragging = true; pgAtDown = pg.value;
        return true;
    }
    if (wheelDrag) { bool t = fig_wheels_drag(&W, phase, axis, dx, dy, v); if (phase == FIG_DRAG_END) wheelDrag = false; return t; }
    if (!dragging) return false;
    float p = pgAtDown - dx / FIG_REF_W, last = NPAGES - 1;
    pg.value = p < 0 ? p * 0.3f : p > last ? last + (p - last) * 0.3f : p;
    if (phase == FIG_DRAG_END) {
        dragging = false;
        int from = (int)roundf(pgAtDown);
        int to = v < -500 ? from + 1 : v > 500 ? from - 1 : (int)roundf(pg.value);
        to = to < 0 ? 0 : to > NPAGES - 1 ? NPAGES - 1 : to;
        fig_spring_init(&pg, pg.value, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f);
        go_page(to);
    }
    return true;
}
static bool m_top_press(void)
{
    if (ringing) { stop_ringing(); fig_sfx(FIG_SFX_CLICK); return true; }
    if (page == 0) start_pause();
    else if (page == 1) { sw_toggle(); fig_sfx(FIG_SFX_CLICK); }
    else return false;                                   // the alarm page: nothing to start (the OS goes to the face)
    return true;
}
static void m_enter(void)
{
    fig_spring_init(&pg, (float)page, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f);
    fig_spring_init(&swPrimaryX, sw_shown() > 0 ? PRI_X : FIG_REF_C, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.05f);
    dragging = wheelDrag = false;
    al_init();
}

static const fig_screen_t TIMER_MAIN = { .name = "timer", .app = &TIMER_APP, .time = true, .enter = m_enter, .step = m_step,
                                         .draw = m_draw, .draw_moving = m_moving, .moving_box = m_box, .press = m_press,
                                         .tap = m_tap, .drag = m_drag, .top_press = m_top_press, .top_bar = bar_now,
                                         .swipe = FIG_SWIPE_CONTENT };

// from the notifications list (the home is the only screen): pushed over it; from the arriving card: at once
static void open_main(void *ctx)
{
    (void)ctx;
    page = 0; fig_spring_snap(&pg, 0);
    if (fig_nav_top() == &TIMER_MAIN) return;
    if (fig_nav_depth() == 1) fig_nav_push(&TIMER_MAIN, FIG_ENTER_PUSH);
    else fig_nav_jump(&TIMER_MAIN);
}
static void open_alarm(void *ctx)
{
    (void)ctx;
    stop_ringing();
    page = 2; fig_spring_snap(&pg, 2);
    if (fig_nav_top() == &TIMER_MAIN) return;
    if (fig_nav_depth() == 1) fig_nav_push(&TIMER_MAIN, FIG_ENTER_PUSH);
    else fig_nav_jump(&TIMER_MAIN);
}

// ===== the presets: the carousel, each a flat disc with its minutes, Custom
// last; the middle one (a tap, or Start) sets and starts the timer, and the running dot dial grows out of it =====

static const int MINUTES[] = { 1, 3, 5, 10, 15, 30, 0 };    // 0: Custom (the dot dial turned from 0)
#define NP (int)(sizeof MINUTES / sizeof MINUTES[0])
static int pk = 2;                   // the preset in the middle (5 min)
static fig_carousel_t K;
static void draw_preset(const fig_xf_t *f, float a, int i, float x, float y, float r, float lit, void *ctx)
{
    const fig_theme_t *th = fig_theme();
    static fig_text_style_t nc;
    static bool made;
    if (!made) { nc = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 84 * 0.9f / 96); made = true; }
    float k = r / 110, al = a * (0.6f + 0.4f * lit);
    fig_circle(f, x, y, r, fig_color_mix(th->surfaceContainerLow, th->surfaceContainer, lit), a);
    fig_color_t ink = fig_color_mix(th->onSurfaceVariant, th->onSurface, lit);
    if (MINUTES[i]) {
        char s[8];
        snprintf(s, sizeof s, "%d", MINUTES[i]);
        fig_circ_text(&nc, s, f, x, y - 6 * k, k, ink, al);
        fig_circ_text(&FIG_TYPE_BODY_SMALL, "min", f, x, y + 44 * k, k, th->onSurfaceVariant, al);
    } else {
        fig_icon(f, FIG_ICON_ADD, x, y - 4 * k, FIG_ICON_SIZE_XL * k, ink, al);
        fig_circ_text(&FIG_TYPE_BODY_SMALL, "Custom", f, x, y + 46 * k, k, th->onSurfaceVariant, al);
    }
}
extern const fig_screen_t TIMER_RUN;
static void p_start(int i, float cx, float cy, float r)
{
    fig_sfx(FIG_SFX_CLICK);
    page = 0; fig_spring_snap(&pg, 0);
    if (MINUTES[i]) {                    // a preset: set and running, back on the Timer page (as Start there)
        total = left_ = MINUTES[i] * 60.0f; armed = true; endsAt = fig_now() + left_; running = true;
        ESP_LOGI(TAG, "Timer: %d min", MINUTES[i]);
        fig_nav_back();
        return;
    }
    // Custom: the dot dial grows out of its circle over the Timer page; let go on a length and it runs there
    ESP_LOGI(TAG, "Custom: turn the dot to set");
    fig_nav_jump(&TIMER_MAIN);
    fig_nav_open_from(cx, cy, r);
    fig_nav_push(&TIMER_RUN, FIG_ENTER_PUSH);
}
static void p_picked(int i, float x, float y, float r, void *ctx) { p_start(i, x, y, r); }
static void p_enter(void)
{
    K = (fig_carousel_t){ .n = NP, .value = &pk, .r0 = 100, .draw_item = draw_preset, .picked = p_picked };   // (r 100: clear of Start)
    fig_carousel_init(&K);
}
static void p_step(float dt) { fig_carousel_step(&K, dt); }
static void p_draw(const fig_xf_t *f, float a) { (void)f; (void)a; }
static void p_moving(const fig_xf_t *f, float a) { fig_carousel_draw(f, a, &K); }
static bool p_box(int b[4]) { return fig_carousel_moving_box(&K, b); }
static void p_press(float x, float y, bool d) { fig_carousel_press(&K, x, y, d); }
static void p_tap(float x, float y) { fig_carousel_tap(&K, x, y); }
static bool p_drag(int ph, int ax, float dx, float dy, float v) { return fig_carousel_drag(&K, ph, ax, dx, dy, v); }
static bool p_claim(float x, float y) { return fig_carousel_claim(&K, x, y); }
static const char *p_edge(int *icon, bool *tonal) { *icon = -1; return MINUTES[pk] ? "Start" : "Set"; }
static void p_edge_tap(void) { p_start(pk, FIG_REF_C, FIG_REF_C, 100); }
const fig_screen_t TIMER_PRESETS = { .name = "timer presets", .app = &TIMER_APP, .time = true, .enter = p_enter, .step = p_step,
                                     .draw = p_draw, .draw_moving = p_moving, .moving_box = p_box, .press = p_press, .tap = p_tap,
                                     .drag = p_drag, .swipe_claim = p_claim, .edge_action = p_edge, .edge_tap = p_edge_tap };

// ===== Custom: the dot dial in Timer's colours, a minute a detent from 0 to 59: turn it and let go on
// a length, and the timer runs on the Timer page =====

static float rdeg;                   // 6° a minute
static fig_dot_dial_t RD;
static void run_text(float deg, bool held, char *v, int nv, char *s, int ns, void *ctx)
{
    int m = (int)roundf(deg / 6);
    if (held || m > 0) { snprintf(v, nv, "%d min", m); snprintf(s, ns, "Timer"); return; }
    snprintf(v, nv, "0:00"); snprintf(s, ns, "Turn to set");
}
static void run_changed(float deg, bool done, void *ctx)
{
    if (!done) return;
    float s = roundf(deg / 6) * 60;
    if (s <= 0) return;                              // turned back to 0: nothing set
    total = left_ = s; armed = true; endsAt = fig_now() + s; running = true;
    ESP_LOGI(TAG, "Custom timer: %d min", (int)(s / 60));
    fig_nav_back();
}
static void run_enter(void)
{
    rdeg = 0;
    RD = (fig_dot_dial_t){ .value = &rdeg, .a0 = 0, .a1 = 354, .steps = 6, .text = run_text, .changed = run_changed };
    fig_dot_dial_init(&RD);
}
static void run_step(float dt) { fig_dot_dial_step(&RD, dt); }
static void run_still(const fig_xf_t *f, float a) { (void)f; (void)a; }
static void run_moving(const fig_xf_t *f, float a) { fig_dot_dial_draw(f, a, &RD); }
static bool run_box(int b[4]) { return fig_dot_dial_moving_box(&RD, b); }
static void run_press(float x, float y, bool d) { fig_dot_dial_press(&RD, x, y, d); }
static void run_tap(float x, float y) { fig_dot_dial_tap(&RD, x, y); }
static bool run_drag(int p, int ax, float dx, float dy, float v) { return fig_dot_dial_drag(&RD, p, ax, dx, dy, v); }
static bool run_claim(float x, float y) { return fig_dot_dial_claim(&RD, x, y); }
const fig_screen_t TIMER_RUN = { .name = "timer custom", .app = &TIMER_APP, .time = true, .enter = run_enter, .step = run_step,
                                 .draw = run_still, .draw_moving = run_moving, .moving_box = run_box, .press = run_press, .tap = run_tap,
                                 .drag = run_drag, .swipe_claim = run_claim };

// ===== the setting page: the pill's three segments of one disc, the rest, the fill, Start =====

static const int SET_MIN[] = { 1, 5, 10, 15, 20, 30, 45, 60 };
#define NS (int)(sizeof SET_MIN / sizeof SET_MIN[0])
static const float SET_AT[NS] = { 0, 1 / 7.0f, 2 / 7.0f, 3 / 7.0f, 4 / 7.0f, 5 / 7.0f, 6 / 7.0f, 1 };
static fig_pill_t setP;
static float setV;
static int set_min(float v) { return SET_MIN[(int)(v * (NS - 1) + 0.5f)]; }
static void set_format(float v, char *out, int n) { snprintf(out, n, "%d:00", set_min(v)); }
static void set_changed(float v, bool done, void *ctx) { (void)done; (void)ctx; total = left_ = set_min(v) * 60.0f; }
static void set_enter(void)
{
    int best = 0, m = (int)(total / 60 + 0.5f);
    for (int i = 1; i < NS; i++) if (abs(SET_MIN[i] - m) < abs(SET_MIN[best] - m)) best = i;
    setV = SET_AT[best];
    setP = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &setV, .stops = SET_AT, .n = NS, .format = set_format, .changed = set_changed,
                         .floor = FIG_REF_H - 6 - FIG_EDGE_ACTION_H - FIG_SPACE_S, .tonal = true, .center_value = true, .no_fold = true, .tap_sets = true,
                         .nub = 92, .nub_hi = 54, .value_role = &FIG_TYPE_NUMERAL_MEDIUM };
    fig_pill_init(&setP);
}
static void set_step(float dt) { fig_pill_step(&setP, dt); }
static void set_still(const fig_xf_t *f, float a) { (void)f; (void)a; }
static void set_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &setP); }
static bool set_box(int b[4]) { return fig_pill_moving_box(&setP, b); }
static void set_press(float x, float y, bool d) { fig_pill_press(&setP, x, y, d); }
static void set_tap(float x, float y) { fig_pill_tap(&setP, x, y); }
static bool set_drag(int p, int axis, float dx, float dy, float v) { return fig_pill_drag(&setP, p, axis, dx, dy, v); }
static const char *set_edge(int *icon, bool *tonal) { *icon = -1; return "Start"; }
static void set_start(void) { toggle(); fig_nav_back(); }
const fig_screen_t TIMER_SET = { .name = "timer setting", .app = &TIMER_APP, .time = true, .enter = set_enter, .step = set_step, .draw = set_still,
                                 .draw_moving = set_moving, .moving_box = set_box, .press = set_press, .tap = set_tap, .drag = set_drag,
                                 .edge_action = set_edge, .edge_tap = set_start };

// ===== its tile: the time left and its length; Start / Pause on the EdgeButton (no ring: one strong element) =====

static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float r = remaining();
    int s = (int)(r + 0.999f), m = (int)(total + 0.5f);
    char big[16], of[24];
    snprintf(big, sizeof big, "%d:%02d", s / 60, s % 60);
    if (running) snprintf(of, sizeof of, "of %d:%02d", m / 60, m % 60);
    else if (armed && r > 0) snprintf(of, sizeof of, "Paused");
    else snprintf(of, sizeof of, "%d:%02d timer", m / 60, m % 60);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, big, f, FIG_REF_C, 200, running || !armed ? th->onSurface : th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, of, f, FIG_REF_C, 270, th->onSurfaceVariant, a);
}
static const char *tile_button(int *icon)
{
    float r = remaining();
    *icon = -1;                                          // labels alone in every state ("Resume" doesn't fit with its icon)
    return running ? "Pause" : r < total && r > 0 ? "Resume" : "Start";
}
static void tile_tap(float x, float y) { fig_sfx(FIG_SFX_CLICK); page = 0; fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120); fig_nav_push(&TIMER_MAIN, FIG_ENTER_PUSH); }
static const fig_tile_t TIMER_TILE = { .draw = tile_draw, .tap = tile_tap,
                                       .button = tile_button, .on_button = start_pause };

// ===== the app =====

static void t_open(void)
{
    // the page it was left on; the stopwatch when only it is running; the alarm while it rings
    if (ringing) { stop_ringing(); page = 2; }
    else if (swRunning && !running) page = 1;
    else if (running) page = 0;
    if (fig_nav_has(&TIMER_MAIN)) fig_nav_jump(NULL);         // already open underneath: start again from the face, not a second copy
    fig_nav_push(&TIMER_MAIN, FIG_ENTER_PUSH);
}

// the console (a developer's aid, and the scenarios'): timer SECONDS [run] (a timer of that length, running or not),
// timer TOTAL LEFT [run], timer off (no timer), timer page 0|1; stopwatch run | stop | off | SECONDS [run]
static void cmd_timer(const char *a, const char *b)
{
    if (!a) return;
    char buf[48];
    snprintf(buf, sizeof buf, "%s %s", a, b ? b : "");
    if (!strncmp(buf, "off", 3)) { running = false; left_ = total; armed = false; return; }
    if (!strncmp(buf, "page", 4)) { page = atoi(buf + 4); page = page < 0 ? 0 : page > NPAGES - 1 ? NPAGES - 1 : page; fig_spring_snap(&pg, (float)page); return; }
    int t = 0, l = -1;
    char w[8] = "";
    if (sscanf(buf, "%d %d %7s", &t, &l, w) < 2) { l = t; sscanf(buf, "%d %7s", &t, w); }
    if (t <= 0) return;
    bool run = !strcmp(w, "run") || strstr(buf, "run") != NULL;
    running = false;                                     // (the frame loop never sees a half-set timer)
    total = (float)t; left_ = (float)(l >= 0 ? l : t); armed = true;
    if (run) { endsAt = fig_now() + left_; running = true; }
}
static void cmd_sw(const char *a, const char *b)
{
    if (!a) return;
    char buf[32];
    snprintf(buf, sizeof buf, "%s %s", a, b ? b : "");
    if (!strncmp(buf, "off", 3)) { sw_reset(); return; }
    if (!strncmp(buf, "stop", 4)) { if (swRunning) sw_toggle(); return; }
    if (!strncmp(buf, "run", 3)) { if (!swRunning) sw_toggle(); return; }
    int s = atoi(buf);
    swRunning = false; swElapsed = s;
    if (strstr(buf, "run")) sw_toggle();
}
// alarm HH:MM [off|once|weekdays|daily] (sets it as the wheels would), alarm ring (rings now, as at its time)
static void cmd_alarm(const char *a, const char *b)
{
    if (!a) return;
    if (!strcmp(a, "ring")) { ringAsked = true; printf("@OK alarm ring\n"); return; }   // figos-lint: allow (the board console's reply)
    int h, m;
    if (sscanf(a, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) { hh = h; mm = m; }
    if (b) {
        static const char *const W_[] = { "off", "once", "weekdays", "daily" };
        for (int i = 0; i < 4; i++) if (!strncmp(b, W_[i], strlen(W_[i]))) rep = i;
    }
    saveAsked = true;
    printf("@OK alarm %02d:%02d %d\n", hh, mm, rep);   // figos-lint: allow (the board console's reply)
}
static int load(const char *k, int d) { char b[8]; return fig_settings_get(&TIMER_APP, k, b, sizeof b) ? atoi(b) : d; }
static void t_start(void)
{
    page = load("tmr.page", 0);
    if (page < 0 || page > NPAGES - 1) page = 0;
    hh = load("al.h", 7) % 24; mm = load("al.m", 30) % 60; rep = load("al.rep", 2); louder = load("al.loud", 1) != 0;
    if (hh < 0) hh = 7;
    if (mm < 0) mm = 30;
    if (rep < 0 || rep > 3) rep = 2;
    fig_console_add("timer", cmd_timer);
    fig_console_add("stopwatch", cmd_sw);
    fig_console_add("alarm", cmd_alarm);
}
static float t_progress(void)
{
    if (running && total > 0) return remaining() / total;
    if (swRunning) { double t = sw_shown(); return (float)(t - 60 * (int)(t / 60)) / 60; }
    return -1;
}

extern const fig_app_icon_t TIMER_ICON;      // timer_icon.c (tools/gen-app-icons.py, design/round-shell/icons/timer.svg)
const fig_app_t TIMER_APP = { .icon_image = &TIMER_ICON, .id = "timer", .name = "Timer", .icon = FIG_ICON_TIMER, .seed = 0xFACD35, .on_open = t_open, .on_start = t_start,
                              .on_frame = on_frame, .progress = t_progress, .tile = &TIMER_TILE, .complications = TIMER_COMPS };   // not a face (2026-10-23: a timer is not a watch face)
