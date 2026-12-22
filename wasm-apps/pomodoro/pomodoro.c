// Pomodoro as an installable app: focus sessions and breaks in cycles, today's count. The built-in one's id and
// settings, so lengths and today's count carry over: pom.focus, pom.short, pom.long (minutes), pom.every (sessions
// before a long break), pom.goal (a day), pom.auto (1: the next phase starts on its own), pom.day + pom.today.
// The dial drains, the digits under it; Start/Pause on the EdgeButton and the top button; the phases and Settings in the
// top bar's blind; on a face its value and a chip while it runs. At a phase's end a notification, and a chime louder
// every 8 s till a touch, five times at most. It counts by the clock of fig_now: a restart ends the session.
#include "../util.h"

FIG_APP("pomodoro", "Pomodoro", "E52B3F", "timelapse");
FIG_ICON("pomodoro.icon");

enum { FOCUS, SHORT, LONG, PH_N };
static const char *const NAME[PH_N] = { "Focus", "Short break", "Long break" }, *const BAR[PH_N] = { "Focus", "Break", "Long" };
static const struct { const char *label, *unit, *key; int lo, hi, step, def; } K[] = {
    { "Focus", " min", "pom.focus", 5, 90, 5, 25 }, { "Short break", " min", "pom.short", 1, 30, 1, 5 },
    { "Long break", " min", "pom.long", 5, 60, 5, 15 }, { "Long break after", " sessions", "pom.every", 2, 8, 1, 4 },
    { "Daily goal", " sessions", "pom.goal", 1, 16, 1, 8 },
};
#define NK 5
static int cfg[NK], autoNext;                                   // cfg[0…2]: the phases' minutes
#define EVERY cfg[3]
#define GOAL cfg[4]
static int phase, running, cycle, today, day, ringing, rings;
static float left;                                              // s, while it isn't running
static double endsAt, nextRing;
static spring_t ring;                                           // the dial: it follows the time left
static float moved;                                             // the ongoing chip's last progress

static float total(void) { return cfg[phase] * 60.0f; }
static float remaining(void) { float r = running ? (float)(endsAt - fig_now()) : left; return r > 0 ? r : 0; }
static int remaining_s(void) { return (int)(remaining() + 0.999f); }
static int armed(void) { return running || left < total() - 0.5f; }
static int icon(void) { return phase == FOCUS ? FIG_I_TIMELAPSE : FIG_I_COFFEE; }
static int put_time(char *b, int n, int s) { return put2(b, put(b, putn(b, n, s / 60), ":"), s % 60); }

static void roll_day(void)                                      // a new day: the count starts again
{
    int d = fig_date();
    if (!d || d == day) return;
    if (day) { today = 0; save_int("pom.today", 0); }
    day = d;
    save_int("pom.day", d);
}

/// What shows follows the state: the bar, the EdgeButton, the faces and the chip.
static void show(void)
{
    fig_top_bar(BAR[phase], LEN(BAR[phase]), icon(), 1);
    const char *e = running ? "Pause" : armed() && left > 0 ? "Resume" : "Start";
    fig_edge_button(e, LEN(e), 0);
    fig_face_changed();
    moved = running ? remaining() / total() : -1;
    if (running) fig_ongoing(moved, endsAt, icon(), phase == FOCUS ? "Focus %T" : "Break %T", 8);
    else fig_ongoing(-1, 0, 0, FIG_S(""));
    double at = running ? endsAt : -1;
    if (ringing && (at < 0 || nextRing < at)) at = nextRing;
    fig_wake_at(at);
}
static void go(void) { if (left <= 0) left = total(); endsAt = fig_now() + left; running = 1; }
static void set_phase(int p, int start) { phase = p; running = 0; left = total(); if (start) go(); }
static void start_pause(void)
{
    ringing = 0;
    if (running) { left = remaining(); running = 0; } else go();
    show();
}

static void phase_done(void)
{
    char t[64];
    const char *title = "Focus done";
    int n, was = phase, next = FOCUS;
    if (was == FOCUS) {
        roll_day();
        save_int("pom.today", ++today);
        next = ++cycle >= EVERY ? LONG : SHORT;
        n = put(t, putn(t, 0, today), " today. Time for a ");
        n = put(t, put(t, putn(t, n, cfg[next]), " min "), next == LONG ? "long break." : "break.");
    } else {
        if (was == LONG || cycle >= EVERY) cycle = 0;
        title = "Break over";
        n = putn(t, put(t, 0, "Focus "), cycle + 1);
        n = putn(t, put(t, n, " of "), EVERY);
        n = put(t, putn(t, put(t, n, " is ready ("), cfg[FOCUS]), " min).");
    }
    set_phase(next, autoNext);
    ringing = 1; rings = 0; nextRing = fig_now();
    fig_notify(title, LEN(title), t, n);
    show();
}

FIG_EXPORT(start) void start(void)
{
    for (int i = 0; i < NK; i++) cfg[i] = load_int(K[i].key, K[i].def, K[i].lo, K[i].hi);
    autoNext = load_int("pom.auto", 0, 0, 1);
    day = load_int("pom.day", 0, 0, 99991231);
    today = load_int("pom.today", 0, 0, 999);
    roll_day();
    set_phase(FOCUS, 0);
}

FIG_EXPORT(frame) void frame(float dt)
{
    (void)dt;
    if (running && remaining() <= 0) phase_done();
    if (ringing && fig_now() >= nextRing) {
        static const float GAIN[] = { 0.6f, 1.0f, 1.4f, 1.9f, 2.5f };
        fig_alarm(GAIN[rings]); fig_vibrate(400, 1);
        nextRing = fig_now() + 8;
        if (++rings >= 5) ringing = 0;
        show();
    }
    if (running) { float p = remaining() / total(); if (moved - p > 0.0025f) { moved = p; fig_ongoing_progress(p); } }
    fig_keep_on(ringing || (running && remaining() <= 10));
}

FIG_EXPORT(face) void face(void)
{
    char b[12];
    int n = running ? 0 : put_time(b, 0, remaining_s());
    fig_face_value(remaining(), 0, total(), running ? endsAt : 0, icon(), b, n);
}

FIG_EXPORT(enter) void enter(void) { ringing = 0; roll_day(); ring = (spring_t){ 0, 0, 0 }; show(); }
static float ring_target(void) { return remaining_s() / total(); }   // whole seconds: one change a second
FIG_EXPORT(step) void step(float dt)
{
    float t = ring_target();
    if (t != ring.to) { if (fabsf(t - ring.v) < 0.01f) ring.v = t; ring.to = t; }   // the second's tick, or a refill
    spring(&ring, dt, 200, 0.8f);
}

#define CY 160.0f
#define R 76.0f
FIG_EXPORT(draw) void draw(void)
{
    int accent = phase == FOCUS ? FIG_C_PRIMARY : FIG_C_TERTIARY;
    float p = roundf(ring.v * 720) / 720;                       // ½° steps: a still dial between them
    fig_fill_circle(233, CY, R, FIG_C_SURFACE_CONTAINER_LOW, 1);
    fig_line(233, CY - R - 6, 233, CY - R - 14, 4, FIG_C_OUTLINE_VARIANT, 1);
    fig_line(233, CY + R + 6, 233, CY + R + 14, 4, FIG_C_OUTLINE_VARIANT, 1);
    fig_line(233 - R - 6, CY, 233 - R - 14, CY, 4, FIG_C_OUTLINE_VARIANT, 1);
    fig_line(233 + R + 6, CY, 233 + R + 14, CY, 4, FIG_C_OUTLINE_VARIANT, 1);
    if (p > 0) fig_wedge(233, CY, R, -90, -90 + 360 * (p > 1 ? 1 : p), accent, 1);
    fig_fill_circle(233, CY, 7, FIG_C_SURFACE_CONTAINER_LOW, 1);
    char b[12];
    fig_text(FIG_T_NUMERAL_MEDIUM, b, put_time(b, 0, remaining_s()), 233, 290, FIG_ALIGN_MIDDLE,
             ringing ? accent : running ? FIG_C_ON_SURFACE : FIG_C_ON_SURFACE_VARIANT, 1);
}

FIG_EXPORT(press) void press(float x, float y, int down) { (void)x; (void)y; if (down && ringing) { ringing = 0; show(); } }
FIG_EXPORT(edge_tap) void edge_tap(void) { start_pause(); }
FIG_EXPORT(top_press) int top_press(void) { start_pause(); fig_sfx(FIG_SFX_CLICK); return 1; }

// ----- the menu: 0 the phases and Settings; 1 Settings; 2 + k a setting's values -----
FIG_EXPORT(menu_count) int menu_count(int m) { return m == 0 ? PH_N + 1 : m == 1 ? NK + 1 : (K[m - 2].hi - K[m - 2].lo) / K[m - 2].step + 1; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    char b[32];
    int n;
    if (m == 0 && i < PH_N) {
        n = put(b, putn(b, 0, cfg[i]), " min");
        if (i == FOCUS) n = putn(b, put(b, putn(b, put(b, n, " \u00B7 "), cycle + 1), "/"), EVERY);
        fig_menu_row(NAME[i], LEN(NAME[i]), b, n, i == FOCUS ? FIG_I_TIMELAPSE : FIG_I_COFFEE);
        return FIG_ROW_CHOICE | (phase == i ? FIG_ROW_ON : 0);
    }
    if (m == 0) { fig_menu_row(FIG_S("Settings"), FIG_S(""), FIG_I_SETTINGS); return FIG_ROW_OPENS(1) | FIG_ROW_APART; }
    if (m == 1 && i < NK) {
        fig_menu_row(K[i].label, LEN(K[i].label), b, put(b, putn(b, 0, cfg[i]), K[i].unit), 0);
        return FIG_ROW_OPENS(2 + i);
    }
    if (m == 1) { fig_menu_row(FIG_S("Start next on its own"), FIG_S(""), 0); return FIG_ROW_SWITCH | FIG_ROW_APART | (autoNext ? FIG_ROW_ON : 0); }
    int v = K[m - 2].lo + i * K[m - 2].step;
    fig_menu_row(b, put(b, putn(b, 0, v), K[m - 2].unit), FIG_S(""), 0);
    return FIG_ROW_CHOICE | (cfg[m - 2] == v ? FIG_ROW_ON : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    if (m == 0 && i < PH_N) { ringing = 0; set_phase(i, 0); }
    else if (m == 1 && i == NK) { autoNext = !autoNext; save_int("pom.auto", autoNext); }
    else if (m >= 2) {
        int idle = !armed();                                    // a phase not started takes its new length now
        cfg[m - 2] = K[m - 2].lo + i * K[m - 2].step;
        save_int(K[m - 2].key, cfg[m - 2]);
        if (idle) left = total();
        if (cycle >= EVERY) cycle = EVERY - 1;
    }
    show();
}
