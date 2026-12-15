// __Title__: a focus timer, and figOS's app template. Two screens:
//   home     a list in chord mode (TransformingLazyColumn): Start, Break and Long, today's sessions, "Clear"
//            (an AlertDialog, then a ConfirmationDialog)
//   session  the running timer: a progress ring that sweeps in on a spring, the time left, Pause/Resume (a pill whose
//            width and colour spring between the two) and End (a round button, then an AlertDialog)
// When a session ends on another screen, a notification says so (on_frame runs whatever shows).
//
// Rules this file keeps (AGENTS.md): colours only from fig_theme(), text only in TYPE_* roles, motion only from
// FIG_SPRING_WEAR_* specs, sizes from tokens (FIG_SPACE_*, FIG_RADIUS_*, FIG_STROKE_*, FIG_ICON_*, FIG_STATE_PRESSED,
// FIG_TARGET_MIN, the list's FIG_ROW_W and FIG_LIST_PAD_*), drawing only through the toolkit (fig_widgets.h, fig_list.h,
// fig_dialog.h) and through the transform f at alpha a; nothing blocks; big buffers in PSRAM. Numbers left in the file
// are places on the glass (where the time sits, the ring's radius). Change what it does; keep how it's built.
//
// scenarios/finish.scn plays this template's own flow (a Break runs out, the notification, Clear). Delete it, or
// rewrite it for your app, once the app does something else. figos check runs every scenario, and this one taps
// where the template's buttons are.
// The app's colour seed is written twice, in .seed at the end of this file and in figos.json. The OS reads .seed;
// nothing checks the two, so change both together.
//
// What `figos check` refuses, and the fix (AGENTS.md, "What figos check refuses"):
//   - an EdgeButton label over 11 characters        → one or two words ("Done"), or the icon alone
//   - a wide button whose bottom reaches y 416       → the screen's .edge_action/.edge_tap, fig_list_footer or
//     (fig_rrect, fig_button_draw ≥ 140 px wide)       fig_edge_button: a bottom button is always an EdgeButton
//   - FIG_SLOT_ACTION (gone), two FIG_SLOT_BLINDs    → one FIG_SLOT_BLIND; its blind holds every choice and Settings
//   - a blind with fewer than two rows               → two rows or more (.settings_menu counts as one), or .tool
//   - a status with an icon or a tap, a slot that    → a status is plain text (.icon = -1); Settings is
//     pushes a page, a blind's .settings = &…          .settings_menu = &…, a submenu inside the blind
//   - over 8 KB of .data/.bss in the app             → a static pointer, allocated in on_start with
//                                                      heap_caps_calloc(n, sizeof *p, MALLOC_CAP_SPIRAM)
//                                                      (#include "esp_heap_caps.h"; handle NULL; apps/tiles)
//   - no scenarios/*.scn                             → scenarios/tour.scn: every screen, dialog and motion
//   - vTaskDelay, xTaskCreate, semaphores, sleep     → state and fig_now() in .step or on_frame; fig_wake_at
//   - fig_hex(0x…), fig_rgb(numbers), colour structs → roles from fig_theme()
//   - gfx_text, gfx_rgb, gfx_begin/end, the panel    → fig_text with FIG_TYPE_*, drawn in .draw through f and a
//   - fig_screen_keep_on(&APP, true)                 → fig_screen_keep_on(&APP, condition) every frame
// On a board with LEDs (fig_hw.h): light that moves round the ring is fig_leds_point/_arc (composed in physical light
// by the OS), at places from fig_leds_angle, never assumed; AGENTS.md, "The lights".
// Warned, not refused: printf (ESP_LOGI), malloc/calloc (heap_caps_malloc … MALLOC_CAP_SPIRAM), static arrays of
// 2,048 elements or more, double maths (sinf, sqrtf), fig_gfx_fill_*, literal spring specs, a number where a shape
// or size token belongs (fig_rrect's radius, fig_icon's size, fig_gfx_arc's width, fig_list_reset's pads, * 0.1f).
#include "__name__.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "figos.h"


// ===== state: the app's own, small (it may be static; anything big goes in PSRAM: heap_caps_malloc(…, MALLOC_CAP_SPIRAM)) =====

#define MAX_DONE 8
static struct {
    int minutes;                       // the session's length
    double started, pausedAt, pausedFor;   // fig_now() seconds
    bool running, paused;
    int done[MAX_DONE], ndone;         // today's finished sessions (minutes)
    int version;                       // bumped when the list's rows change
} st;

static double elapsed(void)
{
    if (!st.running) return 0;
    return (st.paused ? st.pausedAt : fig_now()) - st.started - st.pausedFor;
}
static double left(void) { double l = st.minutes * 60.0 - elapsed(); return l > 0 ? l : 0; }
/// Whole seconds and minutes left, rounded up (integers: the ESP32-S3's FPU does float, not double, maths).
static int left_s(void) { return (int)(left() + 0.999); }
static int left_min(void) { return (left_s() + 59) / 60; }

static const fig_screen_t HOME, SESSION;   // (defined below; static, so two apps made from this template link together)

static void start(int minutes)
{
    st.minutes = minutes; st.started = fig_now(); st.pausedFor = 0;
    st.running = true; st.paused = false; st.version++;
    fig_sfx(FIG_SFX_START);
    fig_nav_push(&SESSION, FIG_ENTER_PUSH);
}

static void finish(bool counted)
{
    if (counted && st.ndone < MAX_DONE) st.done[st.ndone++] = st.minutes;
    st.running = st.paused = false;
    st.version++;
}

// ===== home: a list of rows =====

typedef enum { ROW_HEADER, ROW_BUTTON, ROW_SUBHEADER, ROW_NOTE } row_kind;
enum { ACT_NONE, ACT_START, ACT_SHORT, ACT_LONG, ACT_RESUME, ACT_CLEAR };
#define MAX_ROWS 16
static struct { row_kind kind; int action; fig_button_t b; char sub[40]; } rows[MAX_ROWS];
static int nrows, builtVersion = -1, builtMinute = -1;
static fig_list_t *home;               // PSRAM (a list is a few KB)

static void row_button(int action, int kind, int icon, const char *label, const char *sub)
{
    if (nrows == MAX_ROWS) return;
    rows[nrows].kind = ROW_BUTTON; rows[nrows].action = action;
    snprintf(rows[nrows].sub, sizeof rows[nrows].sub, "%s", sub ? sub : "");
    rows[nrows].b = (fig_button_t){ .icon = icon, .label = label, .sub = sub ? rows[nrows].sub : NULL, .kind = kind };
    nrows++;
}
static void row_text(row_kind kind, const char *label)
{
    if (nrows == MAX_ROWS) return;
    rows[nrows].kind = kind; rows[nrows].action = ACT_NONE;
    rows[nrows].b = (fig_button_t){ .icon = -1, .label = label };
    nrows++;
}

#define NOTE_W 340                     // a note row: narrower than a button row (FIG_ROW_W), so its centred lines clear the glass
#define NOTE_TOP 10                    // the note's text below the row's top (and as much below its last line)

static void home_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    switch (rows[i].kind) {
    case ROW_HEADER: fig_list_header(f, a, rows[i].b.label, w / 2, FIG_SPACE_XL); break;
    case ROW_SUBHEADER: fig_list_subheader(f, a, rows[i].b.label, 28, FIG_SPACE_XL); break;   // 28: Wear's ListHeader side inset (14 dp)
    case ROW_NOTE: fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, rows[i].b.label, w - 2 * FIG_SPACE_L, 3, FIG_TEXT_CENTER), f, FIG_SPACE_L, NOTE_TOP, fig_theme()->onSurfaceVariant, a); break;
    case ROW_BUTTON: fig_button_draw(f, a, &rows[i].b, 0, 0, w, h, r, 1, pressed); break;
    }
}

static void home_build(void)
{
    static char runSub[40], doneLabel[MAX_DONE][16];
    nrows = 0;
    row_text(ROW_HEADER, "__Title__");
    if (st.running) {
        int m = left_min();
        snprintf(runSub, sizeof runSub, st.paused ? "Paused, %d min left" : "%d min left", m);
        row_button(ACT_RESUME, FIG_BTN_FILLED, FIG_ICON_PLAY, "Back to session", runSub);
    } else row_button(ACT_START, FIG_BTN_FILLED, FIG_ICON_PLAY, "Start", "25 min focus");
    row_button(ACT_SHORT, FIG_BTN_TONAL, -1, "Break", "5 min");
    row_button(ACT_LONG, FIG_BTN_TONAL, -1, "Long", "50 min");         // peers share one emphasis
    row_text(ROW_SUBHEADER, "Today");
    if (!st.ndone) row_text(ROW_NOTE, "No sessions yet. Finished ones show here.");
    for (int i = 0; i < st.ndone; i++) {
        snprintf(doneLabel[i], sizeof doneLabel[i], "%d min", st.done[i]);
        row_button(ACT_NONE, FIG_BTN_CONTAINER, FIG_ICON_CHECK, doneLabel[i], "Finished");
    }
    // the list's own action, at its end: the footer (an EdgeButton the list reveals at its end), never a last row
    if (st.ndone) fig_list_footer(home, -1, "Clear", true);
    else fig_list_footer_off(home);

    // the list's items: natural height, width and corner radius (0: no shape)
    home->n = nrows; home->draw = home_item;
    for (int i = 0; i < nrows; i++) {
        row_kind k = rows[i].kind;
        home->w[i] = k == ROW_HEADER ? FIG_LIST_HEADER_W : k == ROW_NOTE ? NOTE_W : FIG_ROW_W;
        home->r0[i] = k == ROW_BUTTON ? FIG_RADIUS_L : 0;
        const fig_text_layer_t *note = k == ROW_NOTE ? fig_text_layer(&FIG_TYPE_BODY_SMALL, rows[i].b.label, NOTE_W - 2 * FIG_SPACE_L, 3, FIG_TEXT_CENTER) : NULL;
        home->h[i] = k == ROW_HEADER ? FIG_LIST_HEADER_H : k == ROW_SUBHEADER ? 80 : k == ROW_NOTE ? (int16_t)(2 * NOTE_TOP + (note ? note->box_h : 64))
                                                                                    : (int16_t)fig_button_height(&rows[i].b, FIG_ROW_W);
    }
    builtVersion = st.version;
    builtMinute = st.running ? left_min() : -1;
}

static void home_enter(void)
{
    if (!home) home = fig_list_alloc();
    if (!home) return;
    home_build();
    fig_list_reset(home, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void home_step(float dt)
{
    if (!home) return;
    // only while it's the top screen: a screen sliding away (or still under one) must not change under the motion
    if (fig_nav_top() == &HOME && (builtVersion != st.version || (st.running && left_min() != builtMinute))) {   // the rows changed, or the minute
        int before = home->n;
        bool footer = home->footer.on;
        home_build();
        // a list lays out its count (and its footer's room) at fig_list_reset: a different number of rows, or the
        // footer coming or going, needs one (kept at the end if it was)
        if (home->n != before || home->footer.on != footer) fig_list_reset(home, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, home->sl.at_bottom);
        // (rows whose height changes with the same count need a reset too; this list's don't)
    }
    fig_list_step(home, dt);
}
static void home_draw(const fig_xf_t *f, float a) { if (home) fig_list_draw(home, f, a); }
static void home_press(float x, float y, bool down)
{
    if (!home) return;
    fig_list_press(home, x, y, down);
    if (home->pressed >= 0 && rows[home->pressed].action == ACT_NONE) home->pressed = -1;   // only buttons light up
}

/// An AlertDialog closes itself once ✓ or × is tapped and its callback returns, unless the callback opened another
/// alert or a ConfirmationDialog (fig_confirm_show replaces it). × with nothing to do needs no callback.

static void clear_yes(void *ctx)
{
    (void)ctx;
    st.ndone = 0; st.version++;
    fig_confirm_show(true, "Cleared", &__SYM__);
    fig_sfx(FIG_SFX_SUCCESS);
}

static void home_tap(float x, float y)
{
    int i = home ? fig_list_hit(home, x, y) : -1;
    int act = i == FIG_LIST_FOOTER ? ACT_CLEAR : i >= 0 ? (int)rows[i].action : ACT_NONE;   // the footer: Clear
    switch (act) {
    case ACT_START: start(25); break;
    case ACT_SHORT: start(5); break;
    case ACT_LONG: start(50); break;
    case ACT_RESUME: fig_sfx(FIG_SFX_CLICK); fig_nav_push(&SESSION, FIG_ENTER_PUSH); break;
    case ACT_CLEAR: {
        static char text[48];                         // static: an open alert keeps pointing at its strings
        snprintf(text, sizeof text, "%d finished session%s will be removed.", st.ndone, st.ndone == 1 ? "" : "s");
        fig_sfx(FIG_SFX_CLICK);
        fig_alert_open(&(fig_alert_t){ .app = &__SYM__, .icon = FIG_ICON_CLOSE, .title = "Clear today?", .text = text, .on_confirm = clear_yes });
        break;
    }
    }
}
static bool home_drag(int phase, int axis, float dx, float dy, float v) { return home && fig_list_drag(home, phase, axis, dy); }

static const fig_screen_t HOME = { .name = "__name__", .app = &__SYM__, .time = true, .enter = home_enter, .step = home_step,
                                   .draw = home_draw, .press = home_press, .tap = home_tap, .drag = home_drag };

// ===== session: the ring, the time, Pause/Resume, End =====

#define RING_R 219.0f                  // the ring's middle, 14 px in from the glass
#define RING_GAP 50.0f                 // degrees left open at the top on each side, for TimeText
#define END_Y 296.0f                   // End, round, under the time
#define END_D 80.0f                    // its diameter; its target is FIG_TARGET_MIN across
static fig_spring_t ringIn;                 // the ring's sweep on entering
static bool ringStarted;               // the sweep waits for the push to land, so it's seen
static float splitWas, splitNow;       // where what's left starts on the ring (radians), last frame and this one
static int pressedOn;                  // 1 the pill, 2 End

#define RING_A0 ((-90 + RING_GAP) * FIG_PI / 180)
#define RING_SWEEP ((360 - 2 * RING_GAP) * FIG_PI / 180)
/// Where what's left starts: from the whole seconds the time shows, moved only in whole pixels of the ring's length, so
/// at rest the screen changes once a second, the time and the ring in the same frame. (A fraction from fig_now() moved
/// the ring a little every frame: the whole screen was sent 30 times a second for a countdown that changes once.)
static float ring_split(void)
{
    float len = RING_R * RING_SWEEP;                     // the ring's length in px
    float left01 = st.minutes ? (float)left_s() / (st.minutes * 60) : 1;
    left01 = floorf(left01 * len + 0.5f) / len;
    float shown = left01 * ringIn.value;                 // what's left, as Wear's countdowns show it
    return RING_A0 + RING_SWEEP * (1 - (shown > 0.002f ? shown : 0));
}

static void session_enter(void)
{
    fig_spring_init(&ringIn, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);
    ringStarted = false;
    pressedOn = 0;
    splitWas = splitNow = ring_split();
}
static void session_step(float dt)
{
    if (!ringStarted && !fig_nav_moving()) { fig_spring_to(&ringIn, 1); ringStarted = true; }
    fig_spring_step(&ringIn, dt);
    splitWas = splitNow; splitNow = ring_split();
}

static void session_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    // the time left, and what it is
    int s = left_s();
    char big[16], of[24];
    snprintf(big, sizeof big, "%d:%02d", s / 60, s % 60);
    snprintf(of, sizeof of, "of %d min", st.minutes);
    fig_text_c(&FIG_TYPE_TITLE_SMALL, st.paused ? "Paused" : "Focus", f, FIG_REF_C, 82, st.paused ? th->tertiary : th->onSurfaceVariant, a);
    fig_text_c(&FIG_TYPE_NUMERAL_LARGE, big, f, FIG_REF_C, 124, th->onSurface, a);
    fig_text_c(&FIG_TYPE_BODY_MEDIUM, of, f, FIG_REF_C, 226, th->onSurfaceVariant, a);
    // End: a tonal round button; Pause / Resume: the screen's bottom action (.edge_action: the OS draws the EdgeButton,
    // presses and hit-tests it; a button at the bottom edge is always an EdgeButton)
    fig_circle(f, FIG_REF_C, END_Y, END_D / 2, th->surfaceContainer, a);
    if (pressedOn == 2) fig_circle(f, FIG_REF_C, END_Y, END_D / 2, th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, FIG_ICON_CLOSE, FIG_REF_C, END_Y, FIG_ICON_SIZE_M, th->onSurface, a);
}

/// The ring, the screen's moving part (.draw_moving): what's left, sweeping in from the start as the screen enters, and
/// the track only where it isn't (each pixel drawn once).
static void ring_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float cx = FIG_X(f, FIG_REF_C), cy = FIG_Y(f, FIG_REF_C), r = RING_R * f->k, w = FIG_STROKE_RING * f->k;
    float split = splitNow, end = RING_A0 + RING_SWEEP;
    if (split > RING_A0 + 0.001f) fig_gfx_arc(cx, cy, r, w, RING_A0, split, th->track, a);
    if (split < end - 0.0001f) fig_gfx_arc(cx, cy, r, w, split, end, th->primary, a);
}
/// While the ring sweeps in, only the part of it between last frame's start and this one's changes: its box is all the
/// OS redraws and sends (a whole frame each step cost 26-34 ms on the board by the cost model: a 19.8 fps sweep).
static bool ring_box(int b[4])
{
    if (!fig_spring_moving(&ringIn)) return false;
    float t0 = fminf(splitWas, splitNow), t1 = fmaxf(splitWas, splitNow), pad = FIG_STROKE_RING / 2 + 2;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i <= 16; i++) {
        float t = t0 + (t1 - t0) * i / 16, x = FIG_REF_C + RING_R * cosf(t), y = FIG_REF_C + RING_R * sinf(t);
        x0 = fminf(x0, x); y0 = fminf(y0, y); x1 = fmaxf(x1, x); y1 = fmaxf(y1, y);
    }
    b[0] = (int)floorf(x0 - pad); b[1] = (int)floorf(y0 - pad); b[2] = (int)ceilf(x1 + pad); b[3] = (int)ceilf(y1 + pad);
    return true;
}

static const char *session_edge(int *icon, bool *tonal)
{
    *icon = -1; *tonal = !st.paused;     // labels alone in both states ("Resume" and its icon don't fit together)
    return st.paused ? "Resume" : "Pause";
}
static void pause_resume(void)          // (the OS has made the click)
{
    if (st.paused) { st.pausedFor += fig_now() - st.pausedAt; st.paused = false; }
    else { st.pausedAt = fig_now(); st.paused = true; }
}

static int session_hit(float x, float y)
{
    if ((x - FIG_REF_C) * (x - FIG_REF_C) + (y - END_Y) * (y - END_Y) < (FIG_TARGET_MIN / 2) * (FIG_TARGET_MIN / 2)) return 2;
    return 0;
}
static void session_press(float x, float y, bool down) { pressedOn = down ? session_hit(x, y) : 0; }

static void end_yes(void *ctx)
{
    (void)ctx;
    fig_alert_close();
    finish(false);
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_back();
}

static void session_tap(float x, float y)
{
    switch (session_hit(x, y)) {
    case 2:
        fig_sfx(FIG_SFX_CLICK);
        fig_alert_open(&(fig_alert_t){ .app = &__SYM__, .icon = -1, .title = "End this session?",
                                       .text = "It won't count for today.", .on_confirm = end_yes });
        break;
    }
}

static const fig_screen_t SESSION = { .name = "__name__ session", .app = &__SYM__, .time = true, .enter = session_enter,
                               .step = session_step, .draw = session_draw, .draw_moving = ring_draw, .moving_box = ring_box, .press = session_press, .tap = session_tap,
                               .edge_action = session_edge, .edge_tap = pause_resume };

// ===== the app =====

static void on_open(void);
static void open_home(void *ctx) { (void)ctx; on_open(); }

/// Every frame, whatever shows: a session that runs out ends here, on its screen or not.
static void on_frame(float dt)
{
    (void)dt;
    if (!st.running || st.paused || left() > 0) return;
    finish(true);
    fig_sfx(FIG_SFX_SUCCESS);
    if (fig_nav_showing(&SESSION)) { fig_nav_back(); fig_confirm_show(true, "Session done", &__SYM__); }
    else {
        char text[32];                                 // fig_notify copies it
        snprintf(text, sizeof text, "%d min finished.", st.minutes);
        fig_notify(&__SYM__, "Session done", text, open_home, NULL);
    }
}

static void on_open(void)
{
    if (fig_nav_has(&HOME)) fig_nav_jump(NULL);               // already open underneath: start again from the face, not a second copy
    fig_nav_push(&HOME, FIG_ENTER_PUSH);
}

const fig_app_t __SYM__ = {
    .id = "__name__", .name = "__Title__", .icon = FIG_ICON_PLAY, .seed = __SEED__,
    .on_frame = on_frame, .on_open = on_open,
};
