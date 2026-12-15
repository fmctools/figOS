// The navigation stack and Wear OS 6's motion between screens (design/round-shell/wear-m3-spec.md §1.9).
//
// - Push (PredictiveBackNavHost): the new screen slides in from +W/2 (spring 300/0.8), scales 0.8 → 1 (500/1) and fades
//   in (1500/1); the old one shrinks to 0.85 (150/1), slides to −W/2 (200/0.8) and fades to 0.6 (1400/1).
// - Back: linear in its progress p: the top screen moves right by p·W and shrinks to 0.8; the one under it comes from
//   −W/2 at 0.8 and 50 % alpha. The bottom button runs it as a 300 ms linear tween; a swipe from the left edge (30 dp)
//   follows the finger and lets go with spring(1500, 1), committing past 50 % or on a fling over 1600 px/s.
// - Sheets come down from the top (quick settings: the screen under dims to 50 %); risers come up from the bottom (the
//   app list: the screen under shrinks to 0.92 and dims). Both follow the finger when pulled.
//
// Immediate mode: nav_frame steps the motion and draws every visible screen through a transform each frame.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_gfx.h"
#include "fig_theme.h"

/// A layer's transform: x' = 233 + tx + (x − 233)·k, y' = 233 + ty + (y − 233)·k, in the 466 reference space
/// (fig_gfx.h: FIG_REF_C is 233; the drawing calls take that space to the panel).
typedef struct { float k, tx, ty; } fig_xf_t;
static inline float FIG_X(const fig_xf_t *f, float x) { return FIG_REF_C + f->tx + (x - FIG_REF_C) * f->k; }
static inline float FIG_Y(const fig_xf_t *f, float y) { return FIG_REF_C + f->ty + (y - FIG_REF_C) * f->k; }
#define FIG_XF_ID ((fig_xf_t){ 1, 0, 0 })
/// g applied inside f.
static inline fig_xf_t fig_xf_in(const fig_xf_t *f, fig_xf_t g) { return (fig_xf_t){ f->k * g.k, f->tx + g.tx * f->k, f->ty + g.ty * f->k }; }

typedef enum { FIG_ENTER_PUSH, FIG_ENTER_SHEET, FIG_ENTER_RISE, FIG_ENTER_OPEN } fig_enter_t;   // OPEN: grows out of an icon (fig_nav_open_from)
enum { FIG_DRAG_BEGIN, FIG_DRAG_MOVE, FIG_DRAG_END };

struct fig_app;

typedef struct fig_screen {
    const char *name;
    const struct fig_app *app;                      // whose it is (its colours, its buttons); NULL: the system's
    bool time;                                     // the TimeText shows over it
    void (*enter)(void);                           // pushed
    void (*step)(float dt);                        // each frame while it's visible
    void (*draw)(const fig_xf_t *f, float a);          // everything it shows, through f, at alpha a (on black)
    /// TimeText's lead ("Focus"), in the primary colour; NULL or "" for none.
    const char *(*lead)(void);
    /// TimeText's alpha on it (its own dialogs may cover it); NULL: 1. Multiplied with ScrollAway's (fig_nav_scroll_away).
    float (*time_alpha)(void);
    // touch, when nav sorts the gestures out (raw is NULL)
    void (*press)(float x, float y, bool down);    // a finger down / up (state layers)
    void (*tap)(float x, float y);
    /// A drag past the slop: FIG_DRAG_BEGIN (axis 0 x, 1 y; return true to own it), then FIG_DRAG_MOVE, FIG_DRAG_END (v px/s).
    bool (*drag)(int phase, int axis, float dx, float dy, float v);
    /// Or every sample itself (a screen that holds to talk, slides, …); it hands gestures to nav with fig_nav_grab().
    void (*raw)(bool on, float x, float y, double t);
    /// The top button pressed while this screen is on top (nothing covering it): true when it takes it. Not taken (and
    /// no app on_top_press takes it): an app's screen → the watch face; the face → the launcher; the launcher → the face.
    bool (*top_press)(void);
    /// The top button held 360 ms (FIG_HOLD_DOWN) and let go (FIG_HOLD_UP) while it's on top: true when it takes it.
    /// Not taken: nothing happens. (Never offered on the face, the launcher, quick settings or the power menu.)
    bool (*top_hold)(int event);
    void *ctx;                                     // the screen's own (a scaffold's rows); fig_nav_current() finds it
    /// The screen's bottom action: the OS draws it as an EdgeButton (Small, 112 px) at the bottom edge, through the
    /// screen's transform, with its pressed state, and hit-tests it from the same outline. Return its label (NULL: no
    /// action now) and set *icon (−1: none; it starts −1) and *tonal (it starts false).
    const char *(*edge_action)(int *icon, bool *tonal);
    /// The bottom action tapped (the OS has made the click).
    void (*edge_tap)(void);
    /// How left-to-right swipes are read (FIG_SWIPE_*). 0 (FIG_SWIPE_BACK): back from anywhere. FIG_SWIPE_CONTENT:
    /// they are the screen's (its drag, or raw), but a swipe that starts in the left edge band (32 px in from the round
    /// edge) is still back.
    uint8_t swipe;
    /// The one small thing on it that moves every frame (a ball, a cursor), drawn over .draw (under its bottom action
    /// and rim button), through the same f and a. NULL: none.
    void (*draw_moving)(const fig_xf_t *f, float a);
    /// Where draw_moving draws now: the screen px box [x0, x1) × [y0, y1) at rest (k 1), everything it may touch;
    /// false: nothing now. While the screen is on top and still, and nothing else on the panel changed since the last
    /// frame (the OS checks: it hashes the frame without the moving part), the OS redraws and sends only this box and
    /// the last frame's, and the panel keeps the rest: a ball rolling over a maze sends ~40 × 40 px a frame, not the maze.
    bool (*moving_box)(int box[4]);
    /// Its top bar now (built each call from state; NULL: TimeText alone at 12 o'clock): one to three slots on the top
    /// arc (an indicator, an action, a blind button, TimeText). The OS draws it through the screen's transform (faded by
    /// its .hidden), presses and opens it, places TimeText in it (no FIG_SLOT_TIME: no clock), and gives a pull down from
    /// a blind button (or from the top band when the bar has exactly one blind) to that blind. A .raw screen gets the
        const struct fig_top_bar *(*top_bar)(void);
    /// A part of it keeps horizontal drags (a horizontal slider, a dial; nav-model §1.3): true when a drag that started
    /// at (x, y) is the screen's and not back, under FIG_SWIPE_BACK. It gets them through .drag, axis 0, as FIG_SWIPE_CONTENT
    /// would. A drag anywhere else is back as ever, and the left edge band (32 px in from the round edge) always is.
    /// NULL: nothing claimed.
    bool (*swipe_claim)(float x, float y);
    /// Its colour field (FIG_FIELD_*, fig_theme.h): the OS fills the glass with it under .draw, through the same
    /// transform, and draws the top bar's capsule in the field's tones. 0: black.
    uint8_t field;
    /// The knob turned while it's on top (fig_hw.h): detents, clockwise positive; true when it used them. NULL: the
    /// OS gives the turn to the control in focus, else the screen's list, else its only control.
    bool (*rotary)(int detents);
    /// Its moving part as several boxes (screen px at rest, up to FIG_MOVING_MAX; returns how many, 0: nothing now),
    /// instead of .moving_box's one: each is redrawn and sent on its own, so parts far apart (a ball at the rim, a
    /// score in the middle) don't make one big box. Needs .draw_moving.
    int (*moving_boxes)(int b[][4], int max);
} fig_screen_t;

#define FIG_MOVING_MAX 6

enum { FIG_SWIPE_BACK = 0, FIG_SWIPE_CONTENT = 1 };
/// The bottom action's height (EdgeButton Small).
#define FIG_EDGE_ACTION_H 112.0f

/// The screen whose callback is running (enter, step, draw, press, tap, drag, raw, top_press, top_hold), else the top
/// one: lets one set of callbacks serve several screens (scaffolds), each with its own ctx.
const fig_screen_t *fig_nav_current(void);
/// For raw screens, which see every sample. The OS reads its own gestures on every screen before the screen does (raw
/// or not: the top edge's quick settings, the left edge's back, back from anywhere under FIG_SWIPE_BACK): when it takes
/// one, a raw screen gets raw(false, …) with fig_nav_raw_cancel() true and no more samples. fig_nav_gesture asks for the OS's
/// decision now, for a drag that started at (x0, y0) and has moved (dx, dy) past the slop (the screen's own slop may
/// come before the OS has decided): true when the OS took it.
bool fig_nav_gesture(float x0, float y0, float dx, float dy);
void fig_nav_push(const fig_screen_t *s, fig_enter_t how);
/// The next push (an app's on_open, from the launcher) grows out of a circle at (cx, cy) radius r instead of sliding in,
/// and goes back into it (the swipe follows the finger toward it). Cleared by that push or fig_nav_open_from(0, 0, 0).
void fig_nav_open_from(float cx, float cy, float r);
/// Back: the top screen goes the way it came (a 300 ms tween for a pushed one).
void fig_nav_back(void);
/// The watch face (show_face): everything above the root goes, with the home motion (the top screen shrinks and dims,
/// the root zooms in from 1.08); a transition running is ended where it was going first.
void fig_nav_home(void);
/// The app launcher (show_launcher), a shell switch: the stack becomes the face with the launcher over it (back from
/// the launcher goes to the face, never to an app that was left), with the same zoom; from the face, the launcher
/// rises as from a swipe up; already showing: nothing.
void fig_nav_launcher(void);
/// The stack becomes root + s at once, no motion (s NULL: the root alone).
void fig_nav_jump(const fig_screen_t *s);
/// A running transition ends now, where it was going (before acting on a button press mid-motion).
void fig_nav_settle(void);
const fig_screen_t *fig_nav_top(void);
const fig_screen_t *fig_nav_root(void);
int fig_nav_depth(void);
/// The screen is on the stack.
bool fig_nav_has(const fig_screen_t *s);
/// A transition is running (screens don't take new gestures then).
bool fig_nav_moving(void);
/// s is on top and nothing moves.
bool fig_nav_showing(const fig_screen_t *s);
/// Anywhere on the stack (shown, under another screen, or coming and going in a transition).
bool fig_nav_on_stack(const fig_screen_t *s);

typedef enum { FIG_GRAB_BACK, FIG_GRAB_SHEET, FIG_GRAB_RISE } fig_grab_t;
/// A gesture handed to nav (by a screen, or picked by nav): it follows the finger from now on. target: the screen a
/// SHEET/RISE pull brings (or the top one, to pull it back away); x0/y0 where the gesture started.
void fig_nav_grab(fig_grab_t k, const fig_screen_t *target, float x0, float y0);
/// In a raw screen's touch-up: true when it ends because nav took the gesture over (not a tap, not a release).
bool fig_nav_raw_cancel(void);
/// The finger is forgotten (the screen locked; a dialog, the notification card or the tour took the finger): the
/// screen it went down on gets its release without a tap (raw: fig_nav_raw_cancel()), and a gesture the OS was following
/// goes back where it started: a cancel never commits. fig_nav_home / fig_nav_launcher / fig_nav_jump do it themselves.
void fig_nav_touch_cancel(void);
/// ScrollAway (Wear's Modifier.scrollAway, M3 ScrollAway.kt): TimeText follows the first item of the screen's scrolling
/// content. offset: how far that item has moved up from where it rests, px (NaN: it is off the screen). Over the first
/// 72 px (36 dp) TimeText scales 1 → 0.5 from the top centre, fades with it and rises 48 px; past that, or when the item
/// is gone, it hides at once; scrolled back within 72 px it fades in again (250 ms, EasingStandard). Call it from the
/// screen's step (each frame, or when the offset changes; it is kept per screen). fig_list_step reports its list's
/// first item, and the launcher's grid its first row, so list screens get it with no code; a screen with other
/// scrolling content reports its own (after fig_list_step: the last report wins). Screens that never report keep it.
void fig_nav_scroll_away(float offset);
/// The theme of the screen being drawn now (inside a draw callback).
const fig_theme_t *fig_theme(void);
