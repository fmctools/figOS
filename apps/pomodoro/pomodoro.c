// Pomodoro: focus sessions and breaks in cycles (25 min focus, 5 min break, a 15 min break after every 4th focus), with
// a count of today's finished sessions. figOS's reference app for a timer that lives on the watch face:
//   main      a dial that drains (a Time Timer wedge in the phase's colour), the time left under it; Start/Pause as the
//             screen's EdgeButton and on the top button; the phase as the top bar's blind button, TimeText beside it
//             (its blind: pick a phase, or Settings; the focus row says where the cycle is: "25 min · 2/4")
//   settings  a submenu inside the phase blind (lengths, the long-break interval, the daily goal, start the next phase
//             on its own), each length a submenu of its values: nothing leaves the blind sideways
//   face      two complication providers (pomodoro.left: the time left; pomodoro.today: sessions against the goal), an
//             ongoing activity while it runs, a tile (the dial, Start/Pause)
// At each phase change: a notification and a rising chime that repeats louder every 8 s (the board has no vibration
// motor) until the device is touched or a button pressed, five times at most.
//
// Settings keys: pom.focus, pom.short, pom.long (minutes), pom.every (focus sessions before a long break), pom.goal
// (sessions a day), pom.auto (1: the next phase starts on its own), pom.day + pom.today (today's count, kept).
#include "pomodoro.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "figos.h"
#include "esp_heap_caps.h"


// ===== state =====

typedef enum { PH_FOCUS, PH_SHORT, PH_LONG, PH_N } phase_t;
static const char *const PH_NAME[PH_N] = { "Focus", "Short break", "Long break" };
static const char *const PH_SHORT_NAME[PH_N] = { "Focus", "Break", "Long" };   // the blind button's (with TimeText beside it, ±62°)

static struct {
    int len[PH_N];                   // minutes
    int every, goal;
    bool autoNext;
} cfg = { { 25, 5, 15 }, 4, 8, false };

static struct {
    phase_t phase;
    bool running;
    float left;                      // s, while not running
    double endsAt;                   // fig_now() when the phase ends, while running
    int cycleDone;                   // focus sessions finished in this cycle (0…every−1)
    int today, day;                  // finished today, and which day that is (yyyymmdd; 0: the clock isn't set)
    // the chime after a phase change
    bool ringing;
    int rings;
    double nextRing;
} st;

static float total(void) { return cfg.len[st.phase] * 60.0f; }
static float remaining(void)
{
    if (!st.running) return st.left;
    float r = (float)(st.endsAt - fig_now());
    return r > 0 ? r : 0;
}
static int remaining_s(void) { return (int)(remaining() + 0.999f); }
/// Started (running, or paused part-way): the face shows the time left.
static bool armed(void) { return st.running || st.left < total() - 0.5f; }

static int today_key(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year + 1900 < 2025) return 0;            // no time yet (no Wi-Fi since boot): no day to count against
    return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}
static void save_int(const char *k, int v) { char b[16]; snprintf(b, sizeof b, "%d", v); fig_settings_set(&POMODORO_APP, k, b); }
static int load_int(const char *k, int def, int lo, int hi)
{
    char b[16];
    if (!fig_settings_get(&POMODORO_APP, k, b, sizeof b)) return def;
    int v = atoi(b);
    return v < lo ? lo : v > hi ? hi : v;
}
/// A new day: the count starts again.
static void roll_day(void)
{
    int d = today_key();
    if (d && !st.day) { st.day = d; save_int("pom.day", d); return; }   // the clock came: today's count so far is today's
    if (d && d != st.day) { st.day = d; st.today = 0; save_int("pom.day", d); save_int("pom.today", 0); }
}

static void stop_ringing(void) { st.ringing = false; }

static void start_pause(void)                    // the EdgeButton's, the tile's and the top button's (the click is made)
{
    stop_ringing();
    if (st.running) { st.left = remaining(); st.running = false; }
    else { if (st.left <= 0) st.left = total(); st.endsAt = fig_now() + st.left; st.running = true; }
}

/// A phase, at its full length, paused (or running when go).
static void set_phase(phase_t p, bool go)
{
    st.phase = p; st.running = false; st.left = total();
    if (go) { st.endsAt = fig_now() + st.left; st.running = true; }
}

// ===== the face: complications, the ongoing activity =====

static bool left_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    if (!armed()) d->type = FIG_COMP_EMPTY;                  // (the phase's length shows in a slot the user chose)
    d->icon = st.phase == PH_FOCUS ? FIG_ICON_TIMELAPSE : FIG_ICON_COFFEE;
    d->min = 0; d->max = total(); d->value = remaining();
    if (st.running) d->count_to = st.endsAt;
    else fig_comp_time(d->text, remaining_s());
    snprintf(d->desc, sizeof d->desc, "%s%s", PH_NAME[st.phase], st.running ? ", running" : armed() ? ", paused" : "");
    return true;
}
static bool today_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_TIMELAPSE;
    d->min = 0; d->max = cfg.goal; d->value = st.today < cfg.goal ? st.today : cfg.goal;
    snprintf(d->text, sizeof d->text, "%d", st.today);
    snprintf(d->desc, sizeof d->desc, "%d of %d sessions today", st.today, cfg.goal);
    d->tint = st.today ? FIG_TINT_NORMAL : FIG_TINT_QUIET;
    return true;
}
static const fig_comp_provider_t POM_LEFT = { .id = "pomodoro.left", .name = "Time left",
    .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = left_get };
static const fig_comp_provider_t POM_TODAY = { .id = "pomodoro.today", .name = "Sessions today",
    .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = today_get };
static const fig_comp_provider_t *const POM_COMPS[] = { &POM_LEFT, &POM_TODAY, NULL };

static int ongoing = -1;
/// What the face shows follows the state: the providers asked again, the ongoing activity started, moved or ended.
static void face_follow(void)
{
    static bool wasRunning; static int wasPhase = -1, wasToday = -1, wasGoal; static float wasLeft = -1; static double wasEnds;
    bool same = st.running == wasRunning && (int)st.phase == wasPhase && (st.running ? st.endsAt == wasEnds : st.left == wasLeft);
    if (same && st.today == wasToday && cfg.goal == wasGoal) {
        if (st.running && ongoing >= 0) fig_ongoing_update(ongoing, remaining() / total(), NULL);
        return;
    }
    if (st.today != wasToday || cfg.goal != wasGoal) fig_comp_changed("pomodoro.today");
    wasToday = st.today; wasGoal = cfg.goal;
    if (same) return;
    wasRunning = st.running; wasPhase = st.phase; wasLeft = st.left; wasEnds = st.endsAt;
    fig_comp_changed("pomodoro.left");
    if (ongoing >= 0) { fig_ongoing_end(ongoing); ongoing = -1; }
    if (st.running)
        ongoing = fig_ongoing_start(&POMODORO_APP, &(fig_ongoing_t){ .icon = st.phase == PH_FOCUS ? FIG_ICON_TIMELAPSE : FIG_ICON_COFFEE, .progress = remaining() / total(),
            .status = st.phase == PH_FOCUS ? "Focus %T" : "Break %T", .count_to = st.endsAt, .same_as = "pomodoro.left" });
}

// ===== a phase ends =====

static const fig_screen_t MAIN;
static void open_main(void *data)
{
    (void)data;
    stop_ringing();
    if (fig_nav_top() == &MAIN) return;
    if (fig_nav_depth() == 1) fig_nav_push(&MAIN, FIG_ENTER_PUSH);
    else fig_nav_jump(&MAIN);
}

static void phase_done(void)
{
    char title[32], text[64];
    phase_t was = st.phase, next;
    if (was == PH_FOCUS) {
        roll_day();
        st.today++;
        save_int("pom.today", st.today);
        if (!st.day) st.day = today_key();
        st.cycleDone++;
        next = st.cycleDone >= cfg.every ? PH_LONG : PH_SHORT;
        snprintf(title, sizeof title, "Focus done");
        snprintf(text, sizeof text, "%d today. Time for a %d min %s.", st.today, cfg.len[next], next == PH_LONG ? "long break" : "break");
    } else {
        if (was == PH_LONG || st.cycleDone >= cfg.every) st.cycleDone = 0;
        next = PH_FOCUS;
        snprintf(title, sizeof title, "Break over");
        snprintf(text, sizeof text, "Focus %d of %d is ready (%d min).", st.cycleDone + 1, cfg.every, cfg.len[PH_FOCUS]);
    }
    set_phase(next, cfg.autoNext);
    st.ringing = true; st.rings = 0; st.nextRing = fig_now();
    fig_notify(&POMODORO_APP, title, text, open_main, NULL);
}

static void on_frame(float dt)
{
    (void)dt;
    if (st.running && remaining() <= 0) phase_done();
    if (st.ringing && fig_now() >= st.nextRing) {
        // louder each time: 0.6, 1.0, 1.4, 1.9, 2.5 of the usual level (the speaker's volume scales them all)
        static const float GAIN[] = { 0.6f, 1.0f, 1.4f, 1.9f, 2.5f };
        fig_sfx_gain(FIG_SFX_ALARM, GAIN[st.rings]);
        st.nextRing = fig_now() + 8;
        if (++st.rings >= (int)(sizeof GAIN / sizeof GAIN[0])) st.ringing = false;
    }
    face_follow();
    // the screen off (API 1.17): on_frame at the phase's end, and at each ring of the alarm
    if (st.running) fig_wake_at(&POMODORO_APP, st.ringing && st.nextRing < st.endsAt ? st.nextRing : st.endsAt);
    else if (st.ringing) fig_wake_at(&POMODORO_APP, st.nextRing);
    fig_screen_keep_on(&POMODORO_APP, st.ringing || (st.running && remaining() <= 10));   // its last 10 s and the alarm (API 1.18)
}

// ===== the main screen =====

static const fig_menu_t SETTINGS_M;

static int menu_count(void) { return PH_N; }
static void menu_item(int i, fig_menu_item_t *out)
{
    static char sub[PH_N][24];
    if (i == PH_FOCUS) snprintf(sub[i], sizeof sub[i], "%d min · %d/%d", cfg.len[i], st.cycleDone + 1, cfg.every);
    else snprintf(sub[i], sizeof sub[i], "%d min", cfg.len[i]);
    out->label = PH_NAME[i]; out->sub = sub[i];
    out->icon = i == PH_FOCUS ? FIG_ICON_TIMELAPSE : FIG_ICON_COFFEE;
    out->checked = (int)st.phase == i;
}
/// A phase picked: it starts again from its full length (picking the current one resets it), paused.
static void menu_pick(int i) { stop_ringing(); set_phase((phase_t)i, false); }
static const fig_menu_t MENU = { .app = &POMODORO_APP, .title = "Phases", .count = menu_count,
                                 .item = menu_item, .pick = menu_pick, .settings_menu = &SETTINGS_M };

// the dial (a Time Timer): a disc of track with the time left as a wedge from 12 o'clock, in the phase's colour
// (primary for focus, tertiary for a break), four ticks at 12, 3, 6 and 9; the digits under it; Start/Pause is the
// EdgeButton; the phase is the top bar's blind button at 12 o'clock with TimeText beside it, which grows the phase menu
// out of it as a blind (the OS draws, presses and opens it: the screen's .top_bar).
#define DIAL_CY 160.0f
#define DIAL_R 76.0f
static fig_spring_t ring;                // the fraction left as drawn: it follows the time left, and refills on a spring
static fig_top_bar_t bar;
static const fig_top_bar_t *bar_now(void)
{
    bar = (fig_top_bar_t){ .n = 2, .slot = {
        { .kind = FIG_SLOT_BLIND, .icon = st.phase == PH_FOCUS ? FIG_ICON_TIMELAPSE : FIG_ICON_COFFEE, .label = PH_SHORT_NAME[st.phase], .menu = &MENU },
        { .kind = FIG_SLOT_TIME } } };
    return &bar;
}

static float ring_target(void) { return total() > 0 ? remaining_s() / total() : 0; }   // whole seconds: one change a second
static void main_enter(void) { fig_spring_init(&ring, 0, FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL, 0.0005f); }
static void main_step(float dt)
{
    float t = ring_target();
    if (fabsf(t - ring.target) > 0.0001f) {
        if (fabsf(t - ring.value) < 0.01f && !fig_spring_moving(&ring)) fig_spring_snap(&ring, t);   // the second's tick: no motion
        else if (!fig_nav_moving()) fig_spring_to(&ring, t);                                          // a refill, or entering
    }
    fig_spring_step(&ring, dt);
}

/// The wedge: frac of the disc from 12 o'clock clockwise, in ½° steps (a still dial sends nothing between them).
static void wedge(const fig_xf_t *f, float a, float cx, float cy, float r, float frac, fig_color_t c)
{
    frac = roundf(frac * 720) / 720;
    if (frac <= 0.0007f) return;
    if (frac >= 0.9993f) { fig_circle(f, cx, cy, r, c, a); return; }
    float xy[2 * 124];
    int n = 0, steps = 2 + (int)(frac * 120);
    xy[n++] = FIG_X(f, cx); xy[n++] = FIG_Y(f, cy);
    for (int i = 0; i <= steps; i++) {
        float t = -FIG_PI / 2 + 2 * FIG_PI * frac * i / steps;
        xy[n++] = FIG_X(f, cx + r * cosf(t)); xy[n++] = FIG_Y(f, cy + r * sinf(t));
    }
    fig_gfx_fill_poly(xy, n / 2, c, a);   // figos-lint: allow (through XX/YY and f->k)
}

static void main_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    bool focus = st.phase == PH_FOCUS;
    fig_color_t accent = focus ? th->primary : th->tertiary;
    fig_circle(f, FIG_REF_C, DIAL_CY, DIAL_R, th->surfaceContainerLow, a);
    for (int q = 0; q < 4; q++) {
        float t = q * FIG_PI / 2, c0 = cosf(t), s0 = sinf(t), r0 = DIAL_R + 6, r1 = DIAL_R + 14;
        fig_gfx_line(FIG_X(f, FIG_REF_C + r0 * c0), FIG_Y(f, DIAL_CY + r0 * s0), FIG_X(f, FIG_REF_C + r1 * c0), FIG_Y(f, DIAL_CY + r1 * s0), FIG_STROKE_MARK * f->k, th->outlineVariant, a);   // figos-lint: allow (through XX/YY and f->k)
    }
    wedge(f, a, FIG_REF_C, DIAL_CY, DIAL_R, ring.value, accent);
    fig_circle(f, FIG_REF_C, DIAL_CY, 7, th->surfaceContainerLow, a);
    int s = remaining_s();
    char big[16];
    snprintf(big, sizeof big, "%d:%02d", s / 60, s % 60);
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, big, f, FIG_REF_C, 290, st.ringing ? accent : st.running ? th->onSurface : th->onSurfaceVariant, a);
}

static const char *main_edge(int *icon, bool *tonal)
{
    // labels alone, in every state (an icon that comes and goes with the label's length would flicker: "Resume" and
    // its icon don't fit the content window together)
    *icon = -1; *tonal = st.running;
    if (st.running) return "Pause";
    if (st.left < total() - 0.5f && st.left > 0) return "Resume";
    return "Start";
}
static void main_press(float x, float y, bool down)
{
    if (down) stop_ringing();                        // any touch stops the chime
}
static bool main_top(void) { start_pause(); fig_sfx(FIG_SFX_CLICK); return true; }

static const fig_screen_t MAIN = { .name = "pomodoro", .app = &POMODORO_APP, .time = true, .enter = main_enter, .step = main_step,
                                   .draw = main_draw, .press = main_press, .top_press = main_top,
                                   .edge_action = main_edge, .edge_tap = start_pause, .top_bar = bar_now };

// ===== Settings: a submenu of the phase blind (its rows come down in place, "‹ Back" above them; nothing is pushed):
// each length a submenu of its values (radio rows), the auto start a switch =====

typedef struct { const char *label; int *v; int lo, hi, step; const char *unit, *key; } knob_t;
static const knob_t KNOBS[] = {
    { "Focus", &cfg.len[PH_FOCUS], 5, 90, 5, "min", "pom.focus" },
    { "Short break", &cfg.len[PH_SHORT], 1, 30, 1, "min", "pom.short" },
    { "Long break", &cfg.len[PH_LONG], 5, 60, 5, "min", "pom.long" },
    { "Long break after", &cfg.every, 2, 8, 1, "sessions", "pom.every" },
    { "Daily goal", &cfg.goal, 1, 16, 1, "sessions", "pom.goal" },
};
#define NK (int)(sizeof KNOBS / sizeof KNOBS[0])

static char (*kvals)[24];                // [32], PSRAM: the shown knob's values as rows ("25 min"; one submenu at a time)
static char ksubs[NK][24];
static int k_count(int k) { return (KNOBS[k].hi - KNOBS[k].lo) / KNOBS[k].step + 1; }
static void k_item(int k, int i, fig_menu_item_t *o)
{
    int v = KNOBS[k].lo + i * KNOBS[k].step;
    if (!kvals && !(kvals = heap_caps_calloc(32, sizeof *kvals, MALLOC_CAP_SPIRAM))) return;
    snprintf(kvals[i & 31], sizeof kvals[0], "%d %s", v, KNOBS[k].unit);
    o->label = kvals[i & 31]; o->kind = FIG_MENU_CHOICE; o->checked = v == *KNOBS[k].v;
}
static void k_pick(int k, int i)
{
    const knob_t *kn = &KNOBS[k];
    int nv = kn->lo + i * kn->step;
    bool idle = !st.running && st.left >= total() - 0.5f;               // a phase not started takes its new length now
    *kn->v = nv;
    save_int(kn->key, nv);
    if (idle) st.left = total();
    if (st.cycleDone >= cfg.every) st.cycleDone = cfg.every - 1;
}
#define KNOB_MENU(K)                                                                                                    \
    static int kc##K(void) { return k_count(K); }                                                                       \
    static void ki##K(int i, fig_menu_item_t *o) { k_item(K, i, o); }                                                   \
    static void kp##K(int i) { k_pick(K, i); }
KNOB_MENU(0) KNOB_MENU(1) KNOB_MENU(2) KNOB_MENU(3) KNOB_MENU(4)
static const fig_menu_t KMENU[NK] = {
    { .app = &POMODORO_APP, .title = "Focus", .count = kc0, .item = ki0, .pick = kp0 },
    { .app = &POMODORO_APP, .title = "Short break", .count = kc1, .item = ki1, .pick = kp1 },
    { .app = &POMODORO_APP, .title = "Long break", .count = kc2, .item = ki2, .pick = kp2 },
    { .app = &POMODORO_APP, .title = "Long break after", .count = kc3, .item = ki3, .pick = kp3 },
    { .app = &POMODORO_APP, .title = "Daily goal", .count = kc4, .item = ki4, .pick = kp4 },
};

static int set_count(void) { return NK + 1; }
static void set_item(int i, fig_menu_item_t *o)
{
    if (i < NK) {
        snprintf(ksubs[i], sizeof ksubs[i], "%d %s", *KNOBS[i].v, KNOBS[i].unit);
        o->label = KNOBS[i].label; o->sub = ksubs[i]; o->kind = FIG_MENU_SUBMENU; o->submenu = &KMENU[i];
    } else { o->label = "Start next on its own"; o->kind = FIG_MENU_SWITCH; o->on = cfg.autoNext; o->apart = true; }
}
static void set_pick(int i) { if (i == NK) { cfg.autoNext = !cfg.autoNext; save_int("pom.auto", cfg.autoNext); } }
static const fig_menu_t SETTINGS_M = { .app = &POMODORO_APP, .title = "Settings", .count = set_count,
                                       .item = set_item, .pick = set_pick };

// ===== the tile: the ring, the time left, Start/Pause =====

static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    bool focus = st.phase == PH_FOCUS;
    fig_circle(f, FIG_REF_C, 186, 62, th->surfaceContainerLow, a);
    wedge(f, a, FIG_REF_C, 186, 62, ring_target(), focus ? th->primary : th->tertiary);
    int s = remaining_s();
    char big[16], sub[40];
    snprintf(big, sizeof big, "%d:%02d", s / 60, s % 60);
    snprintf(sub, sizeof sub, "%s · %d today", PH_NAME[st.phase], st.today);
    fig_text_mid(&FIG_TYPE_NUMERAL_SMALL, big, f, FIG_REF_C, 282, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, sub, f, FIG_REF_C, 322, th->onSurfaceVariant, a);
}
static const char *tile_button(int *icon) { bool t; return main_edge(icon, &t); }
static void tile_tap(float x, float y) { fig_sfx(FIG_SFX_CLICK); stop_ringing(); fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120); fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void tile_start(void) { start_pause(); fig_sfx(FIG_SFX_CLICK); }
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap, .button = tile_button,
                                 .on_button = tile_start };

// ===== the app =====

static void on_open(void)
{
    stop_ringing();
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// the console (a developer's aid, and the scenarios'): pomodoro focus|short|long [SECONDS_LEFT] [run]; pomodoro today N;
// pomodoro cycle N
static void cmd(const char *a, const char *rest)
{
    if (!a) return;
    char buf[64], w[16] = "";
    int n = 0;
    snprintf(buf, sizeof buf, "%s %s", a, rest ? rest : "");     // (the board splits off the first word; the host doesn't)
    sscanf(buf, "%15s %d", w, &n);
    if (!strcmp(w, "today")) { st.today = n; return; }
    if (!strcmp(w, "cycle")) { st.cycleDone = n < cfg.every ? n : cfg.every - 1; return; }
    phase_t p = !strcmp(w, "short") ? PH_SHORT : !strcmp(w, "long") ? PH_LONG : PH_FOCUS;
    stop_ringing();
    set_phase(p, false);
    if (n > 0) st.left = (float)n;
    if (strstr(buf, "run")) { st.endsAt = fig_now() + st.left; st.running = true; }
}

static void on_start(void)
{
    cfg.len[PH_FOCUS] = load_int("pom.focus", 25, 5, 90);
    cfg.len[PH_SHORT] = load_int("pom.short", 5, 1, 30);
    cfg.len[PH_LONG] = load_int("pom.long", 15, 5, 60);
    cfg.every = load_int("pom.every", 4, 2, 8);
    cfg.goal = load_int("pom.goal", 8, 1, 16);
    cfg.autoNext = load_int("pom.auto", 0, 0, 1);
    st.day = load_int("pom.day", 0, 0, 99991231);
    st.today = load_int("pom.today", 0, 0, 999);
    roll_day();
    set_phase(PH_FOCUS, false);
    fig_console_add("pomodoro", cmd);
}
static float progress(void) { return st.running ? remaining() / total() : -1; }

extern const fig_app_icon_t POMODORO_ICON;      // pomodoro_icon.c (tools/gen-app-icons.py, design/round-shell/icons/pomodoro.svg)
const fig_app_t POMODORO_APP = { .icon_image = &POMODORO_ICON,
    .id = "pomodoro", .name = "Pomodoro", .icon = FIG_ICON_TIMELAPSE, .seed = 0xE52B3F,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .progress = progress,
    .tile = &TILE, .complications = POM_COMPS,
};
