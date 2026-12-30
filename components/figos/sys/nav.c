#include "fig_os.h"
#include "nav.h"
#include "recovery.h"

#include <math.h>
#include <string.h>
#include <stdio.h>
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "sem.h"
#include "audio.h"
#include "shapes.h"
#include "gfx.h"
#include "fig_list_detail.h"
#include "figos.h"
#include "widgets.h"
#include "menu.h"
#include "top_bar.h"

extern const fig_screen_t FIG_SCREEN_FACE;

#define W ((float)FIG_REF_W)   // (the 466 reference space: fig_gfx.h)
#define MAXDEPTH 8

static struct { const fig_screen_t *s; fig_enter_t how; float ox, oy, or_, sa; bool fade; } stack[MAXDEPTH];   // fade: it goes back as a card does (below)
static void touch_drop_root(void);   // or_: an OPEN's icon;
                                                                                                // sa: its ScrollAway offset
static float openX, openY, openR;   // fig_nav_open_from, for the next push
static int depth;

typedef enum { T_NONE, T_PUSH, T_POP, T_SHEET_IN, T_SHEET_OUT, T_RISE_IN, T_RISE_OUT, T_OPEN_IN, T_OPEN_OUT, T_HOME, T_CARD_IN, T_CARD_OUT } tkind;
static struct {
    tkind k;
    const fig_screen_t *a, *b;    // in: a under, b coming; out/pop: a leaving (the top), b under it
    fig_spring_t bx, bs, ba, as, ax, aa;   // push
    fig_spring_t p;                  // the others: progress 0…1
    bool tween, interactive;
    float tt;                    // the button's back: 300 ms linear
} T;

static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static const fig_screen_t *scr(const fig_screen_t *s) { return s; }
static const fig_theme_t *cur_theme;
static const fig_screen_t *cur_screen;      // fig_nav_current()
const fig_screen_t *fig_nav_current(void) { return cur_screen ? cur_screen : depth ? stack[depth - 1].s : NULL; }
// (a screen's callback runs blamed on its app: a crash in it is the app's, recovery.h)
#define CALL(s, fn, ...) do { const fig_screen_t *k_ = (s); if (k_->fn) { const fig_screen_t *was_ = cur_screen; cur_screen = k_; \
                               const void *b_ = fig__blame_push(k_->app); k_->fn(__VA_ARGS__); fig__blame_pop(b_); cur_screen = was_; } } while (0)

const fig_screen_t *fig_nav_top(void) { return stack[depth - 1].s; }
const fig_screen_t *fig_nav_root(void) { return stack[0].s; }
bool fig_nav_has(const fig_screen_t *s) { for (int i = 0; i < depth; i++) if (stack[i].s == s) return true; return false; }
int fig_nav_depth(void) { return depth; }
bool fig_nav_moving(void) { return T.k != T_NONE; }
const char *fig__nav_transition(void)
{
    static const char *const N[] = { "", "push", "pop", "sheet in", "sheet out", "rise in", "rise out", "open", "close", "home", "card", "uncard" };
    return N[T.k];
}
float fig__drag_v;
bool fig_nav_showing(const fig_screen_t *s) { return T.k == T_NONE && depth && fig_nav_top() == s; }
bool fig_nav_on_stack(const fig_screen_t *s) { for (int i = 0; i < depth; i++) if (stack[i].s == s) return true; return false; }

void nav_init(const fig_screen_t *root)
{
    depth = 1; stack[0].s = root; stack[0].how = FIG_ENTER_PUSH; stack[0].sa = 0;
    T.k = T_NONE;
    CALL(root, enter);
}

void nav_set_root(const fig_screen_t *root)
{
    if (!root || !depth || stack[0].s == root) return;
    if (depth == 1) touch_drop_root();
    stack[0].s = root; stack[0].how = FIG_ENTER_PUSH; stack[0].sa = 0;
    CALL(root, enter);
}

static void enter(const fig_screen_t *s, fig_enter_t how)
{
    if (depth == MAXDEPTH) return;
    stack[depth].s = s; stack[depth].how = how; stack[depth].sa = 0; stack[depth].fade = false; depth++;
    CALL(s, enter);
}

static const fig_screen_t *snapS;
static unsigned moveNo;               // which transition this is
static void finish(void)
{
    extern void fig__home_reset(void);
    if (T.k == T_CARD_IN && !stack[depth - 1].fade) fig__home_reset();   // (the home under recents: now the shrinking picture is done)
    T.k = T_NONE; moveNo++; T.interactive = false; snapS = NULL; gfx_snap_release();
}
static void touch_drop(void);         // (gestures, below) a finger's gesture ends where it is: the stack is changing

// ----- screens change only on the frame loop -----
//
// Navigation (push, back, home, launcher, jump, open_from) and the dialogs run on the frame loop's task: they change
// state the frame being drawn reads, and on the board the frame loop runs on one core while the console, Link and the
// HTTPS client's tasks run on the other. A call from any other task (an app's console command, a task of its own) is
// a bug: on the board it is logged (ESP_LOGE) and done at the start of the next frame, on the frame loop; on the host
// (tools/host) the run stops with the call and the task named, so `figos check` and `make test` fail on it.
static TaskHandle_t loopTask;
void fig__loop_task_set(void) { loopTask = xTaskGetCurrentTaskHandle(); }
#ifdef HOST
#include <unistd.h>
extern bool host_on_driver(void);      // the harness's scenario driver: it runs only between frames (rtos.c)
#endif
bool fig__on_loop(void)
{
    if (!loopTask || xTaskGetCurrentTaskHandle() == loopTask) return true;
#ifdef HOST
    if (host_on_driver()) return true;
#endif
    return false;
}

typedef enum { D_PUSH = 1, D_BACK, D_HOME, D_LAUNCHER, D_JUMP, D_OPEN_FROM, D_ALERT, D_CONFIRM, D_ALERT_CLOSE, D_CONFIRM_CLOSE, D_CLOSE_NOW, D_PUT_AWAY } dop_t;
typedef struct { volatile uint8_t ready; uint8_t op; bool ok; int how; const fig_screen_t *s; float x, y, r; void *p; } defer_t;
#define NDEFER 8
static defer_t dq[NDEFER];
static uint32_t dqHead, dqTail;

/// True when the caller is not on the frame loop: the call was logged and queued for the next frame (the board), or the
/// run stopped (the host). `what` names the call.
static bool wrong_task(const char *what, defer_t d)
{
    if (fig__on_loop()) return false;
    const char *task = pcTaskGetName(NULL);
#ifdef HOST
    fprintf(stderr, "host: %s() called from task \"%s\": screens and dialogs change only on the frame loop. On the board this is "
                    "an error, done a frame late; a console command or another task must hand it to the frame loop (set a flag "
                    "and act on it in on_frame, as os.c's open and home do)\n", what, task ? task : "?");
    fflush(stderr);
    _exit(5);
#else
    ESP_LOGE("nav", "%s() from task %s: only the frame loop changes screens; done at the next frame", what, task ? task : "?");
    uint32_t i = __atomic_fetch_add(&dqHead, 1, __ATOMIC_ACQ_REL);
    if (i - __atomic_load_n(&dqTail, __ATOMIC_ACQUIRE) >= NDEFER) { ESP_LOGE("nav", "%s() dropped: %d calls already wait", what, NDEFER); if (d.p) heap_caps_free(d.p); return true; }
    defer_t *q = &dq[i % NDEFER];
    d.ready = 0;
    *q = d;
    __atomic_store_n(&q->ready, 1, __ATOMIC_RELEASE);
    return true;
#endif
}

void fig_nav_open_from(float cx, float cy, float r)
{
    if (wrong_task("fig_nav_open_from", (defer_t){ .op = D_OPEN_FROM, .x = cx, .y = cy, .r = r })) return;
    openX = cx; openY = cy; openR = r;
}

// open from an icon: spring (1, 260), as nav-model §5 (the button-driven open, ~8 frames at 30 fps); the way in a little
// quicker, (1, 400): 95% there in 240 ms, not 295 (2026-11-08: quick settings' sliders opened slowly)
static const fig_spring_spec_t OPEN_SPEC = { 260, 1 }, OPEN_IN_SPEC = { 400, 1 };

void fig_nav_push(const fig_screen_t *s, fig_enter_t how)
{
    if (wrong_task("fig_nav_push", (defer_t){ .op = D_PUSH, .s = s, .how = how })) return;
    if (T.k != T_NONE || depth == MAXDEPTH || fig_nav_top() == s) return;
    if (how == FIG_ENTER_PUSH && openR > 0) how = FIG_ENTER_OPEN;
    if (how == FIG_ENTER_OPEN && openR <= 0) how = FIG_ENTER_PUSH;
    const fig_screen_t *prev = fig_nav_top();
    enter(s, how);
    stack[depth - 1].ox = openX; stack[depth - 1].oy = openY; stack[depth - 1].or_ = openR;
    openR = 0;
    T.a = prev; T.b = s; T.tween = T.interactive = false;
    if (how == FIG_ENTER_OPEN) {
        T.k = T_OPEN_IN;
        fig_spring_init(&T.p, 0, OPEN_IN_SPEC, 0.0005f); fig_spring_to(&T.p, 1);
    } else if (how == FIG_ENTER_PUSH) {
        T.k = T_PUSH;
        fig_spring_init(&T.bx, W / 2, (fig_spring_spec_t){ 300, 0.8f }, 0.3f); fig_spring_to(&T.bx, 0);
        fig_spring_init(&T.bs, 0.8f, (fig_spring_spec_t){ 500, 1 }, 0.0005f); fig_spring_to(&T.bs, 1);
        fig_spring_init(&T.ba, 0, (fig_spring_spec_t){ 1500, 1 }, 0.002f); fig_spring_to(&T.ba, 1);
        fig_spring_init(&T.as, 1, (fig_spring_spec_t){ 150, 1 }, 0.0005f); fig_spring_to(&T.as, 0.85f);
        fig_spring_init(&T.ax, 0, (fig_spring_spec_t){ 200, 0.8f }, 0.3f); fig_spring_to(&T.ax, -W / 2);
        fig_spring_init(&T.aa, 1, (fig_spring_spec_t){ 1400, 1 }, 0.002f); fig_spring_to(&T.aa, 0.6f);
    } else {
        T.k = how == FIG_ENTER_SHEET ? T_SHEET_IN : T_RISE_IN;
        fig_spring_init(&T.p, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.0005f); fig_spring_to(&T.p, 1);
    }
}

/// Recents opening (sys/recents.c): the push just made shows as the screen that was there stepping back while recents
/// fades in on top of it. From recents it goes back as it came (a riser).
bool fig__nav_card_from(const fig_screen_t *old)
{
    if (T.k != T_RISE_IN || !old || old == T.b) return false;
    T.a = old; T.k = T_CARD_IN;
    fig_spring_init(&T.p, 0, OPEN_IN_SPEC, 0.0005f); fig_spring_to(&T.p, 1);
    return true;
}

/// The same, for a screen that goes back the way it came: fading out as what's under it steps forward.
void fig__nav_fade_from(const fig_screen_t *old)
{
    if (fig__nav_card_from(old)) stack[depth - 1].fade = true;
}

static void start_out(bool tween)
{
    fig_enter_t how = stack[depth - 1].how;
    T.a = fig_nav_top(); T.b = stack[depth - 2].s; T.interactive = false;
    T.k = how == FIG_ENTER_SHEET ? T_SHEET_OUT : how == FIG_ENTER_RISE ? T_RISE_OUT : how == FIG_ENTER_OPEN ? T_OPEN_OUT : T_POP;
    if (stack[depth - 1].fade) T.k = T_CARD_OUT;
    T.tween = tween && T.k == T_POP; T.tt = 0;
    fig_spring_init(&T.p, 0, T.k == T_POP ? (fig_spring_spec_t){ 1500, 1 } : T.k == T_OPEN_OUT ? OPEN_SPEC : FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.0005f);
    if (!T.tween) fig_spring_to(&T.p, 1);
}

void fig_nav_back(void)
{
    if (wrong_task("fig_nav_back", (defer_t){ .op = D_BACK })) return;
    if (T.k != T_NONE || depth < 2) return;
    start_out(true);
}

/// Back to s, somewhere under the top (OS only: a picker's Set that goes back past the screen it came through): the
/// screens between go at once, the top one with the back motion. s not on the stack, or a transition running: nothing.
void fig__nav_back_to(const fig_screen_t *s)
{
    if (T.k != T_NONE || depth < 2) return;
    int i = depth - 2;
    while (i >= 0 && stack[i].s != s) i--;
    if (i < 0) return;
    if (i < depth - 2) { stack[i + 1] = stack[depth - 1]; depth = i + 2; }
    start_out(true);
}

static bool is_out(tkind k) { return k == T_POP || k == T_SHEET_OUT || k == T_RISE_OUT || k == T_OPEN_OUT || k == T_HOME || k == T_CARD_OUT; }

/// A running transition ends now, where it was going (a finger's: where it is).
static void settle(void)
{
    if (T.k == T_NONE) return;
    if (T.k != T_PUSH) {
        float to = T.interactive ? (T.p.value >= 0.5f ? 1 : 0) : T.tween ? 1 : T.p.target;
        if (is_out(T.k) ? to >= 0.5f : to < 0.5f) depth--;
    }
    finish();
}

void fig_nav_settle(void) { settle(); }

// home: spring (1, 260) on p; the top screen shrinks toward 0.88 (1 − 0.3p) and dims to black by 40 %; the face under
// it comes up from 30 % and settles from 1.08 to 1 (nav-model §5 "Home"); a zoom, never the back motion's slide
void fig_nav_home(void)
{
    if (wrong_task("fig_nav_home", (defer_t){ .op = D_HOME })) return;
    touch_drop();
    settle();
    if (depth < 2) return;
    if (depth > 2) { stack[1] = stack[depth - 1]; depth = 2; }
    T.a = fig_nav_top(); T.b = stack[0].s; T.interactive = T.tween = false; T.k = T_HOME;
    fig_spring_init(&T.p, 0, OPEN_SPEC, 0.0005f); fig_spring_to(&T.p, 1);
}

void fig_nav_launcher(void)
{
    if (wrong_task("fig_nav_launcher", (defer_t){ .op = D_LAUNCHER })) return;
    touch_drop();
    settle();
    if (!depth) return;
    if (fig_nav_top() == &FIG_SCREEN_LAUNCHER) return;
    if (depth == 1) { fig_nav_push(&FIG_SCREEN_LAUNCHER, FIG_ENTER_RISE); return; }
    // [face, launcher, the screen being left]: it goes with the home motion, the launcher comes up under it
    bool had = depth >= 3 && stack[1].s == &FIG_SCREEN_LAUNCHER;      // it was under the app: as it was left
    const fig_screen_t *top = fig_nav_top();
    stack[2] = stack[depth - 1];
    stack[1].s = &FIG_SCREEN_LAUNCHER; stack[1].how = FIG_ENTER_RISE; if (!had) stack[1].sa = 0;
    depth = 3;
    if (!had) { const fig_screen_t *was = cur_screen; cur_screen = &FIG_SCREEN_LAUNCHER; if (FIG_SCREEN_LAUNCHER.enter) FIG_SCREEN_LAUNCHER.enter(); cur_screen = was; }
    T.a = top; T.b = &FIG_SCREEN_LAUNCHER; T.interactive = T.tween = false; T.k = T_HOME;
    fig_spring_init(&T.p, 0, OPEN_SPEC, 0.0005f); fig_spring_to(&T.p, 1);
}

void fig_nav_jump(const fig_screen_t *s)
{
    if (wrong_task("fig_nav_jump", (defer_t){ .op = D_JUMP, .s = s })) return;
    touch_drop();
    finish();
    depth = 1;
    if (s && s != stack[0].s) enter(s, FIG_ENTER_PUSH);
}

// The dialogs' side (dialog.c): the same check, the alert's copy in PSRAM until the frame loop takes it.
bool fig__dialog_wrong_task(const char *what, int op, bool ok, void *copy)
{
    int o = !strcmp(what, "fig_alert_open") ? D_ALERT : !strcmp(what, "fig_confirm_show") ? D_CONFIRM : !strcmp(what, "fig_alert_close") ? D_ALERT_CLOSE
          : !strcmp(what, "fig_confirm_close") ? D_CONFIRM_CLOSE : !strcmp(what, "fig_alert_put_away") ? D_PUT_AWAY : D_CLOSE_NOW;
    (void)op;
    return wrong_task(what, (defer_t){ .op = (uint8_t)o, .ok = ok, .p = copy });
}

/// The calls other tasks made since the last frame, in order (the frame loop, at the start of each frame).
void fig__nav_deferred(void)
{
    for (;;) {
        defer_t *q = &dq[dqTail % NDEFER];
        if (dqTail == __atomic_load_n(&dqHead, __ATOMIC_ACQUIRE) || !__atomic_load_n(&q->ready, __ATOMIC_ACQUIRE)) return;
        defer_t d = *q;
        __atomic_store_n(&q->ready, 0, __ATOMIC_RELEASE);
        __atomic_fetch_add(&dqTail, 1, __ATOMIC_ACQ_REL);
        extern void fig__dialog_deferred(int op, bool ok, void *p);
        switch (d.op) {
        case D_PUSH: fig_nav_push(d.s, (fig_enter_t)d.how); break;
        case D_BACK: fig_nav_back(); break;
        case D_HOME: fig_nav_home(); break;
        case D_LAUNCHER: fig_nav_launcher(); break;
        case D_JUMP: fig_nav_jump(d.s); break;
        case D_OPEN_FROM: fig_nav_open_from(d.x, d.y, d.r); break;
        default: fig__dialog_deferred(d.op - D_ALERT, d.ok, d.p); break;
        }
    }
}

// ----- gestures: one recogniser for every screen (nav-model §1.3) -----
//
// Idle → Pending → Owned (the OS: a sheet, a riser, back; or the screen: its drag, or raw samples) → Settling, or
// Cancelled. A finger goes down: the edge zones it is in are frozen (the top band, 56 px; the left band, 32 px in from
// the round edge; both wider for a finger already moving fast inward on its first interval, below), the screen gets
// its press. Past the 16 px slop the OS decides, in this order:
//   1. a top-edge start moving down within 55° of vertical: quick settings (on every screen but quick settings);
//   2. on quick settings, a stroke up within 55° of vertical, from anywhere on it (its edges too): put it away;
//   3. a left-edge start moving right (within 45° of horizontal; 35° in the top-left corner, where 1 wins): back;
//   4. otherwise the axis locks when one component is 1.4× the other (a finger that landed within 24 px of the rim, its
//      first samples skewed by the panel's edge, waits for 32 px first); between those cones it stays pending until
//      32 px, then the larger wins. A horizontal lock to the right is back under FIG_SWIPE_BACK (with somewhere to go
//      back to, and not where the screen's .swipe_claim keeps it); everything else is the screen's (its drag gets FIG_DRAG_BEGIN with the axis; a raw screen keeps its
//      samples).
// Once owned, the owner keeps the finger until it lifts: no axis switch, no hand-over as the finger curves; reversing
// only moves the progress back. A raw screen sees samples while pending; when the OS takes the gesture it gets
// raw(false) with fig_nav_raw_cancel(). A finger landing on a sheet or riser still settling catches it where it is. Lifting
// commits past half way, or on a fling over 800 px/s toward it after 24 px of travel; a fling as hard the other way
// cancels even past half way (velocity from the last 100 ms of timestamped samples, clamped to 4000 px/s). A touch
// that drops out for a sample mid-pull lets the sheet go, and the finger's return catches it again where it is (no
// release is delayed to bridge it: that would cost every swipe a frame).

#define SLOP 16.0f
#define LOCK_RATIO 1.4f
#define AMBIGUOUS 32.0f
#define TAN55 1.428f                  // tan 55°: |dx| ≤ 1.428·|dy| is within 55° of vertical
#define TOP_BAND 56.0f                // the top edge zone (px from the top of the glass, at the first sample)
#define LEFT_BAND 32.0f               // the left edge zone (px in from the round edge)
#define RIM_BAND 24.0f                // a finger landing this close to the round edge came in from the bezel
// A finger already moving fast when first seen came in over the edge: touch is read once a frame (17–33 ms), so a
// quick edge swipe is first seen 20–50 px in. Its zone is then judged from where it was heading from: up to 80 px from
// the top, 56 px in from the left, if its first interval moved inward at 1200 px/s or more (a list's flick rarely
// starts that high, that fast: TimeText sits there).
#define TOP_FAST 80.0f
#define LEFT_FAST 56.0f
#define FAST_ENTRY 1200.0f
#define TRAVEL_MIN 24.0f
#define VMAX 4000.0f

bool nav_trace;

static struct {
    bool down, moved, ignore, raw, owned, grabbed, rawCancel, decided, zTop, zLeft, zRim, edgeBtn, wasEdge, caught, second;
    int barSlot;                      // the top bar's slot the finger went down on (−1: none)
    const fig_screen_t *s;            // the screen the finger went down on: every callback of this gesture goes to it
    float catchTarget;                // a caught sheet's target before the catch (a touch that doesn't move gives it back)
    int axis;
    float x0, y0, x, y, gx0, gy0, cx0, cy0;
    double t0, tLast;
    vtrack_t vx, vy;
} G;
static fig_grab_t gk;

bool fig_nav_raw_cancel(void) { return G.rawCancel; }

static float left_edge_at(float y) { float d = y - 233; float q = 233 * 233 - d * d; return 233 - (q > 0 ? sqrtf(q) : 0); }
static int policy_of(const fig_screen_t *s) { return s->swipe; }

static const char *owner_name(void)
{
    if (G.ignore) return "ignored";
    if (G.grabbed) return gk == FIG_GRAB_BACK ? "os:back" : gk == FIG_GRAB_SHEET ? "os:sheet" : "os:rise";
    if (G.owned) return G.axis ? "screen:v" : "screen:h";
    if (G.raw) return G.decided ? "raw" : "raw:pending";
    return G.moved ? (G.decided ? "none" : "pending") : "press";
}
static void trace(const char *ev, bool on, float x, float y, double t)
{
    if (!nav_trace) return;
    printf("@T %.3f %s %d %.0f %.0f owner=%s top=%s k=%d p=%.3f\n", t, ev, on, x, y, owner_name(), depth ? fig_nav_top()->name : "-",
           (int)T.k, T.k != T_NONE ? T.p.value : 0.0f);
}

void fig_nav_grab(fig_grab_t k, const fig_screen_t *target, float x0, float y0)
{
    if (T.k != T_NONE || !depth) return;
    const fig_screen_t *top = fig_nav_top();
    if (k == FIG_GRAB_SHEET && target == &FIG_SCREEN_QS && top != &FIG_SCREEN_QS && !fig__nav_qs_allowed(top)) return;   // not over this screen
    bool out = k == FIG_GRAB_BACK || top == target;                      // back, or pushing the top one back away
    if (out ? depth < 2 : (depth == MAXDEPTH || !target)) return;    // it couldn't: nothing changes hands
    gk = k;
    if (G.down) {                                                    // the finger's: the screen lets go of it
        if (G.raw) { G.rawCancel = true; CALL(G.s, raw, false, G.x, G.y, G.t0); G.raw = false; }
        if (G.owned) { CALL(G.s, drag, FIG_DRAG_END, G.axis, G.x - G.x0, G.y - G.y0, 0); G.owned = false; }
    }
    if (out) start_out(false);
    else { fig_nav_push(target, k == FIG_GRAB_SHEET ? FIG_ENTER_SHEET : FIG_ENTER_RISE); fig_spring_snap(&T.p, 0); }
    if (T.k == T_NONE) return;
    if (!G.down) { fig_spring_to(&T.p, 1); return; }                    // no finger (a tap asked): it just goes
    G.grabbed = G.decided = true;
    G.gx0 = G.x0; G.gy0 = G.y0;                                      // from where the finger went down
    G.cx0 = G.x; G.cy0 = G.y;
    T.interactive = true;
}

// rises and sheets follow the finger over 80 % of the height (nav-model §5); back follows it over the width
#define VSPAN (0.8f * W)
#define VFLING 800.0f
#define HFLING 800.0f

static bool vertical_grab(void) { return (T.k == T_SHEET_IN || T.k == T_RISE_IN || T.k == T_SHEET_OUT || T.k == T_RISE_OUT) && gk != FIG_GRAB_BACK; }

/// How far along the grabbed gesture the finger is, 0…1.
static float grab_progress(float x, float y)
{
    switch (T.k) {
    case T_POP: case T_OPEN_OUT: case T_CARD_OUT: return clamp01((x - G.gx0) / W);
    case T_SHEET_IN: return clamp01((y - G.gy0) / VSPAN);
    case T_SHEET_OUT: return gk == FIG_GRAB_BACK ? clamp01((x - G.gx0) / W) : clamp01((G.gy0 - y) / VSPAN);
    case T_RISE_IN: return clamp01((G.gy0 - y) / VSPAN);
    case T_RISE_OUT: return gk == FIG_GRAB_BACK ? clamp01((x - G.gx0) / W) : clamp01((y - G.gy0) / VSPAN);
    default: return 0;
    }
}

/// The finger's velocity toward the grabbed gesture's end (px/s) and how far it has travelled that way since it took
/// it (px).
static float grab_velocity(float *travel)
{
    float v, d;
    float vx = vtrack_velocity(&G.vx), vy = vtrack_velocity(&G.vy);
    float ddx = G.x - G.cx0, ddy = G.y - G.cy0;
    switch (T.k) {
    case T_POP: case T_OPEN_OUT: case T_CARD_OUT: v = vx; d = ddx; break;
    case T_SHEET_IN: v = vy; d = ddy; break;
    case T_RISE_IN: v = -vy; d = -ddy; break;
    case T_SHEET_OUT: if (gk == FIG_GRAB_BACK) { v = vx; d = ddx; } else { v = -vy; d = -ddy; } break;
    case T_RISE_OUT: if (gk == FIG_GRAB_BACK) { v = vx; d = ddx; } else { v = vy; d = ddy; } break;
    default: v = d = 0;
    }
    *travel = d;
    return v > VMAX ? VMAX : v < -VMAX ? -VMAX : v;
}

/// The grabbed gesture lets go (commit or not) and settles on a spring from the finger's velocity.
static void grab_settle(bool go, float v)
{
    bool vertical = vertical_grab();
    T.interactive = false;
    if (T.k == T_POP || T.k == T_OPEN_OUT) T.p.spec = (fig_spring_spec_t){ 1500, 1 };
    T.p.velocity = v / (vertical ? VSPAN : W);
    fig_spring_to(&T.p, go ? 1 : 0);
    T.p.resting = false;
}

static void grab_release(void)
{
    if (G.caught && !G.moved) { T.interactive = false; fig_spring_to(&T.p, G.catchTarget); T.p.resting = false; return; }   // a tap on it: as it was going
    float travel, v = grab_velocity(&travel);
    float fling = vertical_grab() ? VFLING : HFLING;
    bool go;
    if (v <= -fling) go = false;                                     // a hard fling back: cancelled, even past half way
    else if (v >= fling && travel >= TRAVEL_MIN) go = true;          // a fling toward it
    else go = T.p.value >= 0.5f;
    grab_settle(go, v);
}

/// A cancel is not a release: the gesture goes back where it started, whatever the finger did.
static void grab_cancel(void)
{
    if (G.caught) { T.interactive = false; fig_spring_to(&T.p, G.catchTarget); T.p.resting = false; return; }   // as it was going
    grab_settle(false, 0);
}

/// A finger landing on a sheet or riser that is still settling catches it where it is (it follows the finger from
/// there, as if it had been grabbed at this progress).
static bool catch_settling(float x, float y)
{
    if (T.interactive || T.tween) return false;
    // a screen on its way in (opened from its icon or tile, pushed): a touch ends the motion and is the new screen's,
    // so a hand that opens a slider and slides at once isn't ignored until the spring has settled (621 ms)
    if (T.k == T_OPEN_IN || T.k == T_PUSH || T.k == T_CARD_IN) { settle(); return false; }
    // all but there (a back and the home motion too): it ends; the touch is the screen's
    if (fabsf(T.p.value - T.p.target) < 0.05f) { settle(); return false; }
    if (T.k != T_SHEET_IN && T.k != T_SHEET_OUT && T.k != T_RISE_IN && T.k != T_RISE_OUT) return false;
    float p = clamp01(T.p.value);
    G.catchTarget = T.p.target;
    gk = (T.k == T_SHEET_IN || T.k == T_SHEET_OUT) ? FIG_GRAB_SHEET : FIG_GRAB_RISE;
    switch (T.k) {
    case T_SHEET_IN: case T_RISE_OUT: G.gy0 = y - p * VSPAN; break;
    default: G.gy0 = y + p * VSPAN; break;
    }
    G.gx0 = x; G.cx0 = x; G.cy0 = y;
    T.interactive = true; T.p.target = T.p.value; T.p.resting = true;
    G.grabbed = G.decided = G.caught = true;
    return true;
}

static int entry_of(const fig_screen_t *s) { for (int i = depth - 1; i >= 0; i--) if (stack[i].s == s) return i; return -1; }

// ----- the top bar (fig_screen_t.top_bar, ui/top_bar.h) -----

static bool is_face_screen(const fig_screen_t *s);
const fig_top_bar_t *fig__nav_bar(const fig_screen_t *s)
{
    if (!s || !s->top_bar) return NULL;
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    const fig_top_bar_t *b = s->top_bar();
    if (b && is_face_screen(s) && isnan(fig__top_bar_time_from(b)) && b->n < FIG_TOP_BAR_MAX) {   // the face keeps its clock
        static fig_top_bar_t *fb;
        if (!fb) fb = heap_caps_calloc(1, sizeof *fb, MALLOC_CAP_SPIRAM);
        if (fb) {
            *fb = *b;
            fb->slot[fb->n++] = (fig_slot_t){ .kind = FIG_SLOT_TIME };
            b = fb;
        }
    }
    fig__blame_pop(wasB); cur_screen = was;
    return b;
}
static bool has_blind(const fig_screen_t *s) { return fig_top_bar_blinds(fig__nav_bar(s)) > 0; }
bool fig__nav_qs_allowed(const fig_screen_t *s)
{
    if (!s) return false;
    if (s == &FIG_SCREEN_FACE || s == &FIG_SCREEN_LAUNCHER) return true;   // the face (its notifications, tiles), the launcher
    return s->app && s->app->quick_settings && !has_blind(s);
}
/// The blind a pull down from where the finger went down opens: from a blind button, its own; from the top band (not on
/// a status) when the bar has exactly one blind, that one; else −1.
static int pull_slot(const fig_screen_t *s)
{
    const fig_top_bar_t *b = fig__nav_bar(s);
    if (!b || fig_menu_up() || b->hidden > 0.5f) return -1;
    int i = fig__top_bar_at(b, G.x0, G.y0);
    if (i >= 0 && b->slot[i].kind == FIG_SLOT_BLIND) return b->slot[i].menu ? i : -1;
    if (i >= 0 && b->slot[i].kind != FIG_SLOT_TIME) return -1;         // a status: nothing
    if (!G.zTop || fig_top_bar_blinds(b) != 1) return -1;              // two or more: it never guesses
    for (int k = 0; k < b->n && k < FIG_TOP_BAR_MAX; k++) if (b->slot[k].kind == FIG_SLOT_BLIND) return b->slot[k].menu ? k : -1;
    return -1;
}
/// The blind follows the finger from now on (a raw screen lets go of it first).
static void pull_blind(const fig_screen_t *s, int k)
{
    if (G.raw) { G.rawCancel = true; CALL(s, raw, false, G.x, G.y, G.t0); G.raw = false; }
    if (G.owned) { CALL(s, drag, FIG_DRAG_END, G.axis, G.x - G.x0, G.y - G.y0, 0); G.owned = false; }
    const fig_top_bar_t *b = fig__nav_bar(s);
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    if (b) fig__menu_pull_slot(b->slot[k].menu, b, k, G.x0, G.y0, G.x, G.y, G.tLast);
    fig__blame_pop(wasB); cur_screen = was;
    G.decided = true; G.ignore = true;                               // the blind has the finger now (os.c gives it the samples)
}

/// .swipe_claim: the screen keeps horizontal drags from where this finger went down.
static bool claimed(const fig_screen_t *s)
{
    if (!s->swipe_claim) return false;
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    bool c = s->swipe_claim(G.x0, G.y0);
    fig__blame_pop(wasB); cur_screen = was;
    return c;
}

/// The OS's reading of a drag from (x0, y0) that has moved (dx, dy) past the slop (the order above). force: decide
/// the axis now even in the ambiguous cone (a raw screen asking with fig_nav_gesture). Returns true when it decided
/// (G.decided); the OS took it when G.grabbed.
static bool decide(const fig_screen_t *s, float dx, float dy, bool force)
{
    float ax = fabsf(dx), ay = fabsf(dy), d = hypotf(dx, dy);
    if (dy > 0 && ax <= TAN55 * dy && s != &FIG_SCREEN_QS) {
        // a pull down: the app's blind (from its button, or from the band when the bar has exactly one), else quick
        // settings where they may come (the system's screens; an app that opted in and has no blind)
        int k = pull_slot(s);
        if (k >= 0) { pull_blind(s, k); return true; }
        if (G.zTop && fig__nav_qs_allowed(s)) {
            fig_nav_grab(FIG_GRAB_SHEET, &FIG_SCREEN_QS, G.x0, G.y0);
            if (G.grabbed) return true;
        }
    }
    if (s == &FIG_SCREEN_QS && dy < 0 && ax <= TAN55 * ay) {
        fig_nav_grab(FIG_GRAB_SHEET, &FIG_SCREEN_QS, G.x0, G.y0);
        if (G.grabbed) return true;
    }
    if (G.zLeft && dx > 0 && depth > 1 && ay <= (G.zTop ? dx / TAN55 : dx)) {
        fig_nav_grab(FIG_GRAB_BACK, NULL, G.x0, G.y0);
        if (G.grabbed) return true;
    }
    // a finger that came in over the rim: its first samples are skewed (the panel's edge, the finger flattening), so the
    // axis waits for 32 px of travel instead of locking on the slop's first 16
    if (G.zRim && d < AMBIGUOUS && !force) return false;
    int axis = -1;
    if (ay >= LOCK_RATIO * ax) axis = 1;
    else if (ax >= LOCK_RATIO * ay) axis = 0;
    else if (d >= AMBIGUOUS || force) axis = ax > ay ? 0 : 1;
    if (axis < 0) return false;
    G.decided = true; G.axis = axis;
    if (axis == 0 && dx > 0 && depth > 1 && policy_of(s) == FIG_SWIPE_BACK && !claimed(s)) {
        fig_nav_grab(FIG_GRAB_BACK, NULL, G.x0, G.y0);
        if (G.grabbed) return true;
    }
    if (G.raw) return true;                                          // the raw screen keeps its samples
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    bool own = s->drag && s->drag(FIG_DRAG_BEGIN, axis, dx, dy, 0);
    fig__blame_pop(wasB); cur_screen = was;
    G.owned = own && !G.grabbed;                                     // (a drag that grabbed for the OS has let go)
    return true;
}

bool fig_nav_gesture(float x0, float y0, float dx, float dy)
{
    if (!depth) return false;
    if (G.down && G.decided) return G.grabbed;                       // the OS has read this drag already
    if (T.k != T_NONE) return false;
    if (!G.down) { G.x0 = x0; G.y0 = y0; G.zTop = y0 < TOP_BAND; G.zLeft = x0 - left_edge_at(y0) < LEFT_BAND; }
    decide(G.down ? G.s : fig_nav_top(), dx, dy, true);
    return G.grabbed;
}

// the bottom action (fig_screen_t.edge_action): its label now (NULL: none)
static const char *edge_label(const fig_screen_t *s, int *icon, bool *tonal)
{
    *icon = -1; *tonal = false;
    return s && s->edge_action ? s->edge_action(icon, tonal) : NULL;
}
static bool edge_on(const fig_screen_t *s, float x, float y)
{
    int icon; bool tonal;
    const char *l = edge_label(s, &icon, &tonal);
    return (l || icon > 0) && fig_edge_button_hit(FIG_EDGE_ACTION_H, x, y);
}
static bool edgePressed;

static int barPressed = -1;
void fig_top_bar_pressed(int slot) { barPressed = slot; }

/// The finger lifted (for good: not a bridged dropout).
static void finger_up(double t)
{
    const fig_screen_t *s = G.s;
    G.down = false;
    trace("up", false, G.x, G.y, t);
    if (G.ignore) return;
    if (G.grabbed) { if (T.interactive) grab_release(); return; }
    if (G.raw) { CALL(s, raw, false, G.x, G.y, t); return; }
    if (G.edgeBtn) {
        G.edgeBtn = false; edgePressed = false;
        if (!G.moved && s->edge_tap) { fig_sfx(FIG_SFX_CLICK); const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app); s->edge_tap(); fig__blame_pop(wasB); cur_screen = was; }
        return;
    }
    if (G.barSlot >= 0) {
        int k = G.barSlot;
        G.barSlot = -1; barPressed = -1;
        const fig_top_bar_t *b = fig__nav_bar(s);
        if (!G.moved && b) { const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app); fig_top_bar_open(b, k); fig__blame_pop(wasB); cur_screen = was; }
        return;
    }
    if (G.owned) { fig__drag_v = vtrack_velocity(G.axis ? &G.vy : &G.vx); CALL(s, drag, FIG_DRAG_END, G.axis, G.x - G.x0, G.y - G.y0, fig__drag_v); return; }
    if (G.moved || G.wasEdge) return;                                // (its press ended at the slop)
    CALL(s, press, G.x, G.y, false);
    CALL(s, tap, G.x0, G.y0);
}

void fig_nav_touch_cancel(void)
{
    if (!G.down) return;
    const fig_screen_t *s = G.s;
    G.down = false; edgePressed = false;
    trace("cancel", false, G.x, G.y, 0);
    if (G.ignore) return;
    if (G.grabbed) { if (T.interactive) grab_cancel(); return; }
    if (G.raw) { G.rawCancel = true; CALL(s, raw, false, G.x, G.y, G.t0); G.raw = false; return; }   // fig_nav_raw_cancel(): no tap
    if (G.edgeBtn) { G.edgeBtn = false; return; }
    if (G.barSlot >= 0) { G.barSlot = -1; barPressed = -1; return; }
    if (G.owned) { fig__drag_v = 0; CALL(s, drag, FIG_DRAG_END, G.axis, G.x - G.x0, G.y - G.y0, 0); return; }
    if (!G.moved && !G.wasEdge) CALL(s, press, G.x, G.y, false);
}

/// From a screen's press: the finger stopped content that was gliding, so its lift is no tap (Android's lists); a drag is.
void fig__nav_tap_off(void) { if (G.down) G.wasEdge = true; }

/// The finger on the glass now, if there is one (a screen that drags something after a long press).
bool fig__nav_finger(float *x, float *y)
{
    if (!G.down || G.ignore) return false;
    *x = G.x; *y = G.y;
    return true;
}

static void touch_drop_root(void) { touch_drop(); }

// the stack changes under a finger (home, the launcher, a jump): its gesture ends there, as a cancel; the rest of the
// touch is ignored (no later screen gets samples it never saw begin)
static void touch_drop(void)
{
    if (!G.down) return;
    fig_nav_touch_cancel();
    G.down = true; G.ignore = true;
}

void nav_touch(bool on, float x, float y, double t)
{
    const fig_screen_t *s = G.down ? G.s : fig_nav_top();
    if (on && !G.down) {
        memset(&G, 0, sizeof G);
        G.barSlot = -1;
        G.down = true; G.s = s; G.x0 = G.x = x; G.y0 = G.y = y; G.t0 = G.tLast = t;
        vtrack_reset(&G.vx); vtrack_reset(&G.vy);
        vtrack_add(&G.vx, t, x); vtrack_add(&G.vy, t, y);
        G.zTop = y < TOP_BAND;
        G.zLeft = x - left_edge_at(y) < LEFT_BAND;
        G.zRim = 233 - hypotf(x - 233, y - 233) < RIM_BAND;
        if (T.k != T_NONE && !catch_settling(x, y) && T.k != T_NONE) G.ignore = true;   // (settled: T_NONE, read below)
        if (T.k == T_NONE && !G.ignore) {
            s = G.s = fig_nav_top();
            G.raw = s->raw != NULL;
            const fig_top_bar_t *bb = G.raw || fig_menu_up() ? NULL : fig__nav_bar(s);
            int hs = bb ? fig_top_bar_hit(bb, x, y) : -1;
            if (!G.raw && edge_on(s, x, y)) { G.edgeBtn = G.wasEdge = true; edgePressed = true; }
            else if (hs >= 0) { G.barSlot = hs; G.wasEdge = true; barPressed = hs; }
            else if (G.raw) CALL(s, raw, true, x, y, t);
            else CALL(s, press, x, y, true);
        }
        trace("down", true, x, y, t);
        return;
    }
    if (!G.down) return;
    if (!on) {
        finger_up(t);
        return;
    }
    if (!G.second && t > G.t0) {                             // the first interval: a fast entry over the edge?
        G.second = true;
        float it = 1.0f / (float)(t - G.t0), vx = (x - G.x0) * it, vy = (y - G.y0) * it;
        if (!G.zTop && G.y0 < TOP_FAST && vy >= FAST_ENTRY) G.zTop = true;
        if (!G.zLeft && G.x0 - left_edge_at(G.y0) < LEFT_FAST && vx >= FAST_ENTRY) G.zLeft = true;
    }
    G.x = x; G.y = y; G.tLast = t;
    vtrack_add(&G.vx, t, x); vtrack_add(&G.vy, t, y);
    trace("move", true, x, y, t);
    if (G.ignore) return;
    float dx = x - G.x0, dy = y - G.y0;
    if (G.grabbed) {
        if (!G.moved && hypotf(dx, dy) > SLOP) G.moved = true;
        if (T.interactive) { T.p.value = grab_progress(x, y); T.p.target = T.p.value; T.p.resting = true; }
        return;
    }
    if (!G.moved && hypotf(dx, dy) > SLOP) {
        G.moved = true;
        if (G.edgeBtn) { edgePressed = false; G.edgeBtn = false; }   // not a tap on it: the drag is read as any other
        else if (G.barSlot >= 0) {
            // a drag down from a blind button pulls its blind with the finger (decide's first rule); any other drag
            // from a slot is read as any other
            G.barSlot = -1; barPressed = -1;
        }
        else if (!G.raw) CALL(s, press, G.x0, G.y0, false);
    }
    if (G.moved && !G.decided) {
        decide(s, dx, dy, false);
        if (G.grabbed) return;
    }
    if (G.raw) { CALL(s, raw, true, x, y, t); return; }     // a raw screen reads its own gestures (and asks fig_nav_gesture)
    if (G.owned) CALL(s, drag, FIG_DRAG_MOVE, G.axis, dx, dy, 0);
}

// ----- the frame -----

static void step_transition(float dt)
{
    switch (T.k) {
    case T_NONE: return;
    case T_PUSH: {
        bool m = false;
        fig_spring_t *sp[6] = { &T.bx, &T.bs, &T.ba, &T.as, &T.ax, &T.aa };
        for (int i = 0; i < 6; i++) m |= fig_spring_step(sp[i], dt);
        if (!m) finish();
        return;
    }
    default:
        if (T.interactive) return;
        if (T.tween) { T.tt += T.tt > 0 ? dt : fminf(dt, 1 / 30.0f); T.p.value = clamp01(T.tt / 0.3f); if (T.tt >= 0.3f) { T.p.value = 1; T.p.resting = true; } }
        else fig_spring_step(&T.p, dt);
        if (T.tween ? T.tt >= 0.3f : !fig_spring_moving(&T.p)) {
            bool out = is_out(T.k);
            if (out && T.p.value >= 0.5f) depth--;                       // it went
            else if (!out && T.p.value < 0.5f) depth--;                  // pulled in a little and let go: it goes back
            finish();
        }
    }
}

#define NAV_PROF 192
extern char *nav_prof;
void nav_prof_add(const char *what, int64_t t0);
void nav_prof_add(const char *what, int64_t t0)
{
    if (nav_prof && !gfx_probing()) {
        size_t n = strlen(nav_prof);
        if (n < NAV_PROF - 24) snprintf(nav_prof + n, NAV_PROF - n, "%s %.1f; ", what, (esp_timer_get_time() - t0) / 1000.0);
    }
}
static void black_disc(float cx, float cy, float r, float a)
{
    int64_t t0 = esp_timer_get_time();
    if (a > 0.004f) fig_gfx_fill_circle(cx, cy, r, fig_rgb(0, 0, 0), a > 0.996f ? 1 : a);
    nav_prof_add("black disc", t0);
}


const fig_theme_t *nav_theme_of(const fig_screen_t *s)
{
    return fig_theme_for_seed(s && s->app ? fig_app_seed(s->app) : fig_system_seed());
}
const fig_theme_t *fig_theme(void) { return cur_theme ? cur_theme : fig_theme_for_seed(fig_system_seed()); }
void fig__set_theme(const fig_theme_t *t) { cur_theme = t; }

static const fig_xf_t *outer;          // nav_draw's f
static float outerA;
// what each screen's drawing took this frame (gfx logs it with a slow frame); in PSRAM (internal RAM is the scarce kind)
char *nav_prof;
static void draw(const fig_screen_t *s, fig_xf_t f, float a)
{
    a *= outerA;
    if (a <= 0.004f || !s->draw) return;
    fig_xf_t g = fig_xf_in(outer, f);
    cur_theme = nav_theme_of(s);
    int64_t t0 = esp_timer_get_time();
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    fig__in_screen = true;
    FIG_SEM(int wasPart = host_sem_part(SEM_PART_SCREEN));
    if (s->field) {                                // its colour field: the glass filled, under everything it draws
        const fig_field_t *F = fig_field(s->field);
        fig_gfx_fill_circle(FIG_X(&g, 233), FIG_Y(&g, 233), 234 * g.k, F->field, a);
    }
    s->draw(&g, a);
    if (s->draw_moving && !fig__nav_still_only) s->draw_moving(&g, a);   // its moving part (API 1.9), over the rest
    if (s->edge_action) {                          // the scaffold's bottom action, through the same transform
        int icon; bool tonal;
        const char *l = edge_label(s, &icon, &tonal);
        FIG_SEM(host_sem_part(SEM_PART_CHROME));
        if (l || icon > 0) fig_edge_button(&g, a, FIG_EDGE_ACTION_H, icon, l, tonal, edgePressed && s == fig_nav_top() && T.k == T_NONE);
        FIG_SEM(host_sem_part(SEM_PART_SCREEN));
    }
    const fig_top_bar_t *bar = fig__nav_bar(s);
    if (bar) {                                     // its top bar, through the same transform (its blind's slot not under the blind)
        if (!gfx_probing()) {
            fig__top_bar_check(s->name, bar);
        }
        int skip = -1; float others = 1;
        bool top = s == fig_nav_top();
        if (!(top && fig__menu_covers_slot(&skip, &others))) skip = -1;
        // a list scrolled under the bar: what passes under it fades out, so its text never reads through the capsule
        int si = entry_of(s);
        if (si >= 0 && !(stack[si].sa <= 0)) {
            float off = stack[si].sa;
            fig_scrim(&g, a * (isnan(off) ? 1 : clamp01(off / 32)), 52, 92);
        }
        if (s->field) {                            // on a colour field the capsule is a tone of it, its ink the field's
            static fig_theme_t *bt;
            if (!bt) bt = heap_caps_calloc(1, sizeof *bt, MALLOC_CAP_SPIRAM);
            if (bt) {
                const fig_field_t *F = fig_field(s->field);
                *bt = *cur_theme;
                bt->surfaceContainerHigh = F->bar; bt->onSurface = F->barInk; bt->primary = F->barInk;
                bt->onSurfaceVariant = F->barInk;
                cur_theme = bt;
            }
        }
        FIG_SEM(host_sem_part(SEM_PART_CHROME));
        fig__top_bar_draw(&g, a, bar, top && T.k == T_NONE ? barPressed : -1, skip, others);
        FIG_SEM(host_sem_part(SEM_PART_SCREEN));
    }
    fig__in_screen = false;
    FIG_SEM(host_sem_part(wasPart));
    fig__blame_pop(wasB); cur_screen = was;
    if (nav_prof && !gfx_probing()) {
        size_t n = strlen(nav_prof);
        if (n < NAV_PROF - 24) snprintf(nav_prof + n, NAV_PROF - n, "%s %.1f k%.2f; ", s->name, (esp_timer_get_time() - t0) / 1000.0, f.k);
    }
    cur_theme = NULL;
}
static void black_disc_o(float cx, float cy, float r, float a) { black_disc(FIG_X(outer, cx), FIG_Y(outer, cy), r * outer->k, a * outerA); }
/// The screen under a sheet or a riser, drawn only in the rows the other one leaves (screen y0…y1): the frame is black
/// where it isn't, so nothing has to be painted over it (painting those rows black cost 15–19 ms a frame on the board,
/// and drawing the face under them as much again: a pull-down at 15 fps, 2026-11-05).
static void draw_rows(const fig_screen_t *s, fig_xf_t f, float a, float y0, float y1)
{
    if (outerA <= 0.004f || outer->k != 1 || outer->tx != 0 || outer->ty != 0) {      // under a dialog's transform: as before
        draw(s, f, a);
        return;
    }
    int a0 = (int)floorf(y0 < 0 ? 0 : y0), b0 = (int)ceilf(y1 > FIG_REF_H ? FIG_REF_H : y1);
    if (b0 <= a0) return;
    // inside a region of a retained frame (os.c draw_regions): only what both leave, and the region's clip back after
    int x0, ry0, x1, ry1;
    bool had = gfx__frame_clip_px(&x0, &ry0, &x1, &ry1);
    gfx_frame_clip(0, a0, FIG_REF_W, b0);
    if (!had) { draw(s, f, a); gfx_frame_clip_end_clean(); return; }
    int cx0, cy0, cx1, cy1;
    gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1);
    if (cy0 < ry0) cy0 = ry0;
    if (cy1 > ry1) cy1 = ry1;
    if (cy0 < cy1) { gfx__frame_clip_set_px(x0, cy0, x1, cy1); draw(s, f, a); }
    gfx__frame_clip_set_px(x0, ry0, x1, ry1);
}
/// A screen under a disc that grows or slides over it (an app opening, a page pushed), drawn once as a picture and then
/// copied each frame, scaled, dimmed and only outside the disc (gfx_snap_*): it doesn't change while it's under (a screen
/// stepping still looks the same for 300 ms). Not under a dialog's transform, nor a probe: then drawn as before.
static int snapK = -1;
static void under_disc(const fig_screen_t *s, fig_xf_t f, float a, float cx, float cy, float r, float al)
{
    bool plain = outer->k == 1 && outer->tx == 0 && outer->ty == 0 && outerA >= 0.996f && !gfx_probing();
    if (gfx_probing()) gfx_hash_dirty();                // (the probe draws it another way: it can't say what changed)
    if (plain && (snapS != s || snapK != (int)T.k)) {
        snapS = NULL;
        if (gfx_snap_begin()) { draw(s, FIG_XF_ID, 1); gfx_snap_end(); snapS = s; snapK = (int)T.k; }
    }
    if (!plain || snapS != s) { draw(s, f, a); black_disc_o(cx, cy, r, al); return; }
    int64_t t0 = esp_timer_get_time();
    gfx_snap_blit(f.k, f.tx, f.ty, a, cx, cy, r, al >= 0.95f ? 1 : al);   // (under 5 % of it would show through: not worth painting)
    nav_prof_add("under (picture)", t0);
}
/// A screen shrunk about the middle and dimmed toward black, from the same kind of picture, as the bottom layer.
static void picture(const fig_screen_t *s, float k, float a)
{
    if (a <= 0.004f) return;
    bool plain = outer->k == 1 && outer->tx == 0 && outer->ty == 0 && outerA >= 0.996f && !gfx_probing();
    if (gfx_probing()) gfx_hash_dirty();
    if (plain && (snapS != s || snapK != (int)T.k)) {
        snapS = NULL;
        if (gfx_snap_begin()) { draw(s, FIG_XF_ID, 1); gfx_snap_end(); snapS = s; snapK = (int)T.k; }
    }
    if (!plain || snapS != s) { draw(s, (fig_xf_t){ k, 0, 0 }, a); return; }
    int64_t t0 = esp_timer_get_time();
    gfx_snap_blit(k, 0, 0, a, 0, 0, 0, 0);
    nav_prof_add("stepping back (picture)", t0);
}
void fig__nav_draw_screen(const fig_screen_t *s)
{
    const fig_xf_t *was = outer; const float wasA = outerA;
    static const fig_xf_t id = { 1, 0, 0 };
    outer = &id; outerA = 1;
    draw(s, FIG_XF_ID, 1);
    outer = was; outerA = wasA;
}
/// The black disc covers the whole glass (opaque): what's under it can't show.
static bool covers_glass(float cx, float cy, float r, float al) { return al >= 0.95f && hypotf(cx - 233, cy - 233) + 233 <= r; }

// ----- ScrollAway (M3 ScrollAway.kt; the round shell's prototype, index.html appChrome) -----
// maxScrollOut 36 dp, motion fraction 1 → 0.5 (scale and alpha, pivot at the top centre), maxOffset 24 dp up; hiding is
// instant, showing fades alpha in over 250 ms (DurationMedium1) and moves progress over 200 ms (DurationShort4), both
// EasingStandard; progress snaps while scrolling between two non-zero values. Not ported: M3 also brings TimeText back
// over the content when the screen is new or idle 2 s after a scroll (ScreenStage); here it stays away until the first
// item is back, so list rows never sit under it (decided 2026-10-17).
#define SA_OUT 72.0f
#define SA_RISE 48.0f
typedef struct { float from, to, t, dur; bool on; } tween_t;
static struct { const fig_screen_t *s; bool first; float tP, tA, p, al; tween_t tp, ta; } SA = { .first = true, .tA = 1, .al = 1 };

/// CubicBezierEasing(0.2, 0, 0, 1): EasingStandard.
static float ease_standard(float x)
{
    const float x1 = 0.2f, y1 = 0, x2 = 0, y2 = 1;
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    float s = x;
    for (int i = 0; i < 8; i++) {
        float u = 1 - s;
        float bx = 3 * u * u * s * x1 + 3 * u * s * s * x2 + s * s * s - x;
        float dx = 3 * u * u * x1 + 6 * u * s * (x2 - x1) + 3 * s * s * (1 - x2);
        if (fabsf(dx) < 1e-6f) break;
        s = clamp01(s - bx / dx);
    }
    float u = 1 - s;
    return 3 * u * u * s * y1 + 3 * u * s * s * y2 + s * s * s;
}
static void tween_start(tween_t *t, float from, float to, float dur) { *t = (tween_t){ from, to, 0, dur, true }; }
static float tween_step(tween_t *t, float dt)
{
    t->t += dt;
    float u = clamp01(t->t / t->dur);
    if (u >= 1) t->on = false;
    return lerpf(t->from, t->to, ease_standard(u));
}

static void sa_targets(float off, float *tP, float *tA)
{
    if (isnan(off) || off > SA_OUT) { *tP = 1; *tA = 0; }
    else { *tP = clamp01(off / SA_OUT); *tA = 1; }
}

void fig_nav_scroll_away(float offset)
{
    int i = entry_of(fig_nav_current());
    if (i >= 0) stack[i].sa = offset;
}

static void sa_step(float dt)
{
    if (!depth) return;
    const fig_screen_t *top = fig_nav_top();
    if (top != SA.s) { SA.s = top; SA.first = true; }
    float tP, tA;
    sa_targets(stack[depth - 1].sa, &tP, &tA);
    if (tA != SA.tA) {
        SA.tA = tA;
        if (SA.first || tA == 0) { SA.al = tA; SA.ta.on = false; }
        else tween_start(&SA.ta, SA.al, tA, 0.25f);
    }
    if (tP != SA.tP) {
        bool snap = SA.first || (tP != 0 && SA.tP != 0);
        SA.tP = tP;
        if (snap) { SA.p = tP; SA.tp.on = false; }
        else tween_start(&SA.tp, SA.p, tP, 0.2f);
    }
    if (SA.ta.on) SA.al = tween_step(&SA.ta, dt);
    if (SA.tp.on) SA.p = tween_step(&SA.tp, dt);
    SA.first = false;
}

// ----- a transition the board shows (board.h board_move) -----
//
// The springs and the fingers above stay what they are; what differs is what's drawn: the destination once, at rest, and
// then only where the two pictures are. Its screens don't step meanwhile (they would move unseen), and it ends once it is
// under a pixel from its end. Over a page or a sheet the look is nav_draw's; an app opening, closing and home are a zoom
// through the dark (the board scales one picture at a time).
static struct { unsigned no, tried; int depth, rd; const fig_screen_t *s; board_move_t how; bool freshTop, fresh; tkind k; float last, dt; } M = { .tried = ~0u };

static float move_out(void)
{
    float p = clamp01(T.p.value);
    if (T.k == T_PUSH) return clamp01(T.bx.value / (W / 2));
    if (T.k == T_SHEET_IN || T.k == T_RISE_IN) return 1 - p;
    if (T.tween) { float q = 1 - p; return 1 - q * q * q; }                  // the button's back: eased out
    return p;
}
static board_move_t move_how(void)
{
    switch (T.k) {
    case T_SHEET_IN: return BOARD_MOVE_UP;
    case T_RISE_IN: return BOARD_MOVE_DOWN;
    case T_SHEET_OUT: return gk == FIG_GRAB_BACK && T.interactive ? BOARD_MOVE_RIGHT : BOARD_MOVE_UP;
    case T_RISE_OUT: return gk == FIG_GRAB_BACK && T.interactive ? BOARD_MOVE_RIGHT : BOARD_MOVE_DOWN;
    case T_OPEN_IN: return BOARD_MOVE_ZOOM_IN;
    case T_HOME: return BOARD_MOVE_ZOOM_OUT;
    case T_OPEN_OUT: return T.interactive ? BOARD_MOVE_RIGHT : BOARD_MOVE_ZOOM_OUT;
    default: return BOARD_MOVE_RIGHT;
    }
}
void fig__nav_rest(bool on)
{
    bool out = is_out(on ? T.k : M.k);
    if (on) {
        M.k = T.k; M.rd = depth;
        if (out) depth--;
        T.k = T_NONE; M.depth = depth; M.s = fig_nav_top();
        SA.first = true; sa_step(0);                                     // TimeText as it stands there
    } else { T.k = M.k; depth = M.rd; SA.first = true; sa_step(0); }
}
int fig__nav_move(bool alone)
{
    if (gfx_moving() && !alone && T.k != T_NONE && M.no == moveNo) { touch_drop(); settle(); }   // a card or a dialog comes over it: it lands
    if (gfx_moving() && (T.k == T_NONE || M.no != moveNo)) gfx_move_end(depth == M.depth && fig_nav_top() == M.s);
    if (T.k == T_NONE || T.k == T_CARD_IN || T.k == T_CARD_OUT || !board_moves()) return 0;
    if (!gfx_moving()) {
        if (M.tried == moveNo) return 0;                                 // (drawn from its start, or it can't be kept back)
        M.tried = moveNo;
        if (!alone || (is_out(T.k) && (depth < 2 || stack[depth - 2].s != T.b))) return 0;
        M.no = moveNo; M.how = move_how(); M.freshTop = !is_out(T.k) && T.k != T_OPEN_IN;
        M.fresh = true; M.last = move_out();
        return 1;
    }
    float out = move_out();
    // (a finger is followed, not foreseen)
    gfx_move(M.how, M.freshTop, out, T.interactive || M.dt <= 0 ? 0 : (out - M.last) / M.dt);
    M.last = out;
    return 2;
}
static bool move_there(void)
{
    if (!gfx_moving() || T.interactive || T.tween || T.k == T_NONE) return false;
    return fabsf(T.k == T_PUSH ? T.bx.value / (W / 2) : T.p.value - T.p.target) < 1.0f / W;
}

/// A screen's ScrollAway alpha, from its offset alone (screens in a transition).
static float sa_alpha_of(const fig_screen_t *s)
{
    int i = entry_of(s);
    if (i < 0) return 1;
    float tP, tA;
    sa_targets(stack[i].sa, &tP, &tA);
    return tA * lerpf(1, 0.5f, tP);
}

float nav_time_xf(fig_xf_t *f)
{
    *f = FIG_XF_ID;
    if (T.k != T_NONE || !depth) return 1;
    float m = lerpf(1, 0.5f, SA.p);
    // the text's size in 0.05 steps: each size is rasterised once and kept (curved_text.c), not every frame
    float k = roundf(m * 20) / 20;
    *f = (fig_xf_t){ k, 0, -SA_RISE * SA.p - 233.0f + 233.0f * k };   // scaled about (233, 0), then up
    return m * (SA.tA == 0 ? 0 : SA.al);
}

/// An app's screen that is the watch face now (its face_screen while the user made the app the face): it keeps the
/// clock even when the app shows none (2026-10-19: only time-related apps show the clock; the face always does).
static bool is_face_screen(const fig_screen_t *s)
{
    const fig_app_t *fa = fig_face_app();
    return s && fa && fa->face_screen == s;
}

static float time_of(const fig_screen_t *s)
{
    if (!s->time && !is_face_screen(s)) return 0;
    float a = s->time_alpha ? s->time_alpha() : 1;
    const fig_top_bar_t *b = fig__nav_bar(s);
    if (b && isnan(fig__top_bar_time_from(b))) a *= b->hidden;     // a bar without the clock (back as it hides)
    return T.k == T_NONE ? a : a * sa_alpha_of(s);         // on top and still: nav_time_xf has its ScrollAway
}

void nav_step(float dt)
{
    if (gfx_moving()) {
        if (M.fresh) { M.fresh = false; dt = fminf(dt, 1 / 60.0f); }     // (drawing the destination took its time: not the motion's)
        M.dt = dt;
        step_transition(dt);
        if (move_there()) settle();
        if (T.k != T_NONE) return;                                       // two still pictures: nothing steps under them
    } else step_transition(dt);
    // each visible screen steps, but one sliding away is frozen: what it shows doesn't change while it leaves (the
    // pushed-over screen, and the top one going back or being put away)
    if (T.k == T_NONE) CALL(fig_nav_top(), step, dt);
    else if (T.k == T_PUSH || is_out(T.k)) {
        CALL(T.b, step, dt);                                     // push: b comes in; out: b is the one under
    } else { CALL(T.a, step, dt); CALL(T.b, step, dt); }
    sa_step(dt);
}

bool fig__nav_still_only;
/// The top screen's moving part as boxes (.moving_boxes, or .moving_box's one): how many (0: none now).
int fig__nav_moving_boxes(int b[][4], int max)
{
    if (T.k != T_NONE || !depth) return 0;
    const fig_screen_t *s = fig_nav_top();
    if (!s->draw_moving || (!s->moving_boxes && !s->moving_box)) return 0;
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    int n = s->moving_boxes ? s->moving_boxes(b, max) : s->moving_box(b[0]) ? 1 : 0;
    fig__blame_pop(wasB); cur_screen = was;
    return n < 0 ? 0 : n > max ? max : n;
}

bool fig__nav_moving_box(int box[4])
{
    if (T.k != T_NONE || !depth) return false;
    const fig_screen_t *s = fig_nav_top();
    if (s->moving_boxes) {                                // several: their union (for callers that want one)
        int b[FIG_MOVING_MAX][4], n = fig__nav_moving_boxes(b, FIG_MOVING_MAX);
        if (!n) return false;
        box[0] = b[0][0]; box[1] = b[0][1]; box[2] = b[0][2]; box[3] = b[0][3];
        for (int i = 1; i < n; i++) {
            if (b[i][0] < box[0]) box[0] = b[i][0];
            if (b[i][1] < box[1]) box[1] = b[i][1];
            if (b[i][2] > box[2]) box[2] = b[i][2];
            if (b[i][3] > box[3]) box[3] = b[i][3];
        }
        return true;
    }
    if (!s->draw_moving || !s->moving_box) return false;
    const fig_screen_t *was = cur_screen; cur_screen = s; const void *wasB = fig__blame_push(s->app);
    bool on = s->moving_box(box);
    fig__blame_pop(wasB); cur_screen = was;
    return on;
}

static const fig_screen_t *timeScreen;          // whose TimeText shows (nav_draw)
float nav_time_from(float *beside)
{
    const fig_top_bar_t *b = fig__nav_bar(timeScreen);
    float from = fig__top_bar_time_from(b);
    *beside = isnan(from) ? 0 : 1 - b->hidden;
    return from;
}

float nav_draw(const fig_xf_t *of, float oa, const char **leadOut)
{
    if (!nav_prof) { nav_prof = heap_caps_calloc(1, NAV_PROF, MALLOC_CAP_SPIRAM); }
    if (nav_prof && !gfx_probing()) nav_prof[0] = 0;
    outer = of; outerA = oa;

    float tta = 0, q = 0;
    const fig_screen_t *lead = fig_nav_top();
    float ta = 0, tb = 0;
    switch (T.k) {
    case T_NONE: {
        const fig_screen_t *s = fig_nav_top();
        float cy;                                  // an app menu's blind at rest over it: only the rows under its edge,
        if (!fig__menu_cover_y(&cy)) draw(s, FIG_XF_ID, 1);                        // none under a full one (a character
        else if (cy < FIG_REF_H) draw_rows(s, FIG_XF_ID, 1, cy, FIG_REF_H);       // drawn under it cost half its frame)
        tta = time_of(s);
        break;
    }
    case T_PUSH:
        if (!covers_glass(233 + T.bx.value, 233, 233 * T.bs.value, clamp01(T.ba.value)))
            under_disc(T.a, (fig_xf_t){ T.as.value, T.ax.value, 0 }, clamp01(T.aa.value), 233 + T.bx.value, 233, 233 * T.bs.value,
                       clamp01(T.ba.value));
        draw(T.b, (fig_xf_t){ T.bs.value, T.bx.value, 0 }, clamp01(T.ba.value));
        q = clamp01(T.ba.value);
        break;
    case T_POP: {
        float p = clamp01(T.p.value), sa = lerpf(1, 0.8f, p);
        draw(T.b, (fig_xf_t){ lerpf(0.8f, 1, p), lerpf(-W / 2, 0, p), 0 }, lerpf(0.5f, 1, p));
        black_disc_o(233 + p * W, 233, 233 * sa, 1);
        draw(T.a, (fig_xf_t){ sa, p * W, 0 }, 1);
        q = p;
        break;
    }
    case T_SHEET_IN: {
        float p = clamp01(T.p.value), y = lerpf(-W, 0, p);
        draw_rows(T.a, FIG_XF_ID, 1 - 0.5f * p, y + W, W);
        draw(T.b, (fig_xf_t){ 1, 0, y }, 1);
        q = p;
        break;
    }
    case T_SHEET_OUT: {
        float p = clamp01(T.p.value), y = -p * W;
        draw_rows(T.b, FIG_XF_ID, 1 - 0.5f * (1 - p), y + W, W);
        draw(T.a, (fig_xf_t){ 1, 0, y }, 1);
        q = p;
        break;
    }
    case T_RISE_IN: {
        float p = clamp01(T.p.value), y = lerpf(W, 0, p);
        draw_rows(T.a, (fig_xf_t){ lerpf(1, 0.92f, p), 0, 0 }, 1 - 0.6f * p, 0, y);
        draw(T.b, (fig_xf_t){ 1, 0, y }, 1);
        q = p;
        break;
    }
    case T_OPEN_IN: case T_OPEN_OUT: {
        // the app grows out of its icon (OPEN_IN, p 0 → 1) or goes back into it (OPEN_OUT, p 0 → 1 = gone): its scale
        // from the icon's radius to 1, its centre from the icon's to the screen's; invisible while small (alpha over
        // p 0.15–0.45 of the way open); the screen under grows to 1.06 and dims to 10 %
        bool in = T.k == T_OPEN_IN;
        const fig_screen_t *app = in ? T.b : T.a, *under = in ? T.a : T.b;
        int si = in ? depth - 1 : depth - 1;
        float p = clamp01(T.p.value), o = in ? p : 1 - p;               // o: how open it is
        float r0 = stack[si].or_ / 233.0f, k = lerpf(r0, 1, o);
        float cx = lerpf(stack[si].ox, 233, o), cy = lerpf(stack[si].oy, 233, o);
        float al = clamp01((o - 0.15f) / 0.3f);
        if (!covers_glass(cx, cy, 233 * k, al))              // nearly open: the app covers it all, the screen under isn't drawn
            under_disc(under, (fig_xf_t){ lerpf(1, 1.06f, o), 0, 0 }, lerpf(1, 0.1f, o), cx, cy, 233 * k, al);
        draw(app, (fig_xf_t){ k, cx - 233, cy - 233 }, al);
        q = in ? p : p;
        break;
    }
    case T_CARD_IN: {
        // the old screen steps back (shrinks a little and dims away) and recents fades in on top of it
        float p = clamp01(T.p.value);
        picture(T.a, 1 - 0.15f * p, clamp01((1 - p) / 0.8f));
        draw(T.b, FIG_XF_ID, clamp01((p - 0.2f) / 0.7f));
        q = p;
        break;
    }
    case T_CARD_OUT: {
        float p = clamp01(T.p.value);
        picture(T.b, 0.85f + 0.15f * p, clamp01(p / 0.8f));
        draw(T.a, FIG_XF_ID, clamp01((0.8f - p) / 0.7f));
        q = p;
        break;
    }
    case T_HOME: {
        // no blending: the face (dimmed, zooming in from 1.08) is drawn under the top screen, which is opaque (a black
        // disc under it) and dims to black by 40 %; the face only comes up from 30 %, so they barely overlap
        float p = clamp01(T.p.value), pa = clamp01(1 - p / 0.4f), pb = clamp01((p - 0.3f) / 0.5f);
        if (pb > 0) draw(T.b, (fig_xf_t){ 1.08f - 0.08f * ease_standard(p), 0, 0 }, pb);
        if (pa > 0) {
            float k = 1 - 0.3f * p;
            black_disc_o(233, 233, 233 * k, 1);
            draw(T.a, (fig_xf_t){ k, 0, 0 }, pa);
        }
        q = p;
        break;
    }
    case T_RISE_OUT: {
        float p = clamp01(T.p.value), y = p * W;
        draw_rows(T.b, (fig_xf_t){ lerpf(0.92f, 1, p), 0, 0 }, lerpf(0.4f, 1, p), 0, y);
        draw(T.a, (fig_xf_t){ 1, 0, y }, 1);
        q = p;
        break;
    }
    }
    if (T.k != T_NONE) {
        // where things are going: TimeText fades between the two screens' (the sheet carries its own: the app's is
        // gone in the first quarter of the pull, and back in the last)
        bool in = T.k == T_PUSH || T.k == T_SHEET_IN || T.k == T_RISE_IN;
        const fig_screen_t *from = T.a, *to = T.b;
        (void)in;
        ta = time_of(from);
        tb = time_of(to);
        if (T.k == T_SHEET_IN) tta = ta * (1 - clamp01(q / 0.25f));
        else if (T.k == T_SHEET_OUT) tta = tb * clamp01((q - 0.75f) / 0.25f);
        else if (T.k == T_HOME) tta = tb > 0 ? tb * clamp01((q - 0.6f) / 0.4f) : ta * clamp01(1 - q / 0.35f);
        else tta = lerpf(ta, tb, q);
        lead = q < 0.5f ? from : to;
    }
    *leadOut = lead->lead ? lead->lead() : NULL;
    timeScreen = lead;
    return tta;
}
