// The circular controls (design/round-shell/circular/circular.md). This header and its code are the source of the
// controls' geometry, colours, springs and gestures. Eight controls, each drawn and touched like the pill slider
// (fig_pill.h): fields set by the app, then _init on enter; _step in step; _draw in .draw_moving with _moving_box as the
// screen's .moving_box (only what moves is sent); _press, _tap, _drag forwarded from the screen; _claim as .swipe_claim
// where a horizontal drag is the control's and not back. Angles are degrees, 0 at 12 o'clock, clockwise. Each control
// reads its colours from the theme, or from a colour field (fig_theme.h: .field, the same id as its screen's).
//
// A click a detent (fig_sfx, at most one every 40 ms); the finger drives the value 1:1; release springs to the detent
// (EXPRESSIVE_DEFAULT_SPATIAL); a flick projects with Android's fling and the spring starts at the finger's speed.
#pragma once
#include <stdbool.h>
#include "fig_nav.h"
#include "fig_spring.h"
#include "fig_text.h"

/// One line of text centred on (x, y) as the circular controls set it (the baseline at y + 0.35 em), scaled k about its
/// middle (smoothly, for text that grows and shrinks), through f. Returns its width at k 1.
float fig_circ_text(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, float k, fig_color_t c, float a);

// ===== 1. Carousel: a big circle in the middle, its neighbours smaller and dimmed, past the glass =====
// Every quantity is a function of the continuous position: an item d places from the middle sits 194·d px off it (linear
// to the first neighbour, so the middle stays under the finger), its radius and light ease from r 110, lit, to r 62,
// dimmed. The item's name above it changes in place. It lives on an app's root and claims the horizontal drags on its
// row (.swipe_claim = its _claim; the left edge stays back). A tap on a side circle brings it in; on the middle: .picked.
typedef struct { fig_spring_t p, held, pr; float p0, x0, y0; int last; bool drag; fig_xf_t f; } fig_carousel_state_t;
typedef struct {
    int n;                            // items
    int *value;                       // the middle one, yours
    float cy, r0, r1, pitch;          // 0: 233 (the glass's centre), 110, 62, 194
    /// The item i as a circle at (x, y) of radius r (lit 1 in the middle … 0 at a side), at alpha a, through f.
    void (*draw_item)(const fig_xf_t *f, float a, int i, float x, float y, float r, float lit, void *ctx);
    const char *(*name)(int i, void *ctx);   // its name above (titleMedium, y 72); NULL: none
    void (*picked)(int i, float x, float y, float r, void *ctx);   // the middle tapped (grow the next screen out of it)
    void (*changed)(int i, void *ctx);       // the middle changed (on release)
    void *ctx;
    fig_carousel_state_t st;
} fig_carousel_t;
void fig_carousel_init(fig_carousel_t *c);
void fig_carousel_step(fig_carousel_t *c, float dt);
void fig_carousel_draw(const fig_xf_t *f, float a, fig_carousel_t *c);
void fig_carousel_press(fig_carousel_t *c, float x, float y, bool down);
bool fig_carousel_tap(fig_carousel_t *c, float x, float y);
bool fig_carousel_drag(fig_carousel_t *c, int phase, int axis, float dx, float dy, float v);
bool fig_carousel_moving_box(const fig_carousel_t *c, int box[4]);
bool fig_carousel_claim(const fig_carousel_t *c, float x, float y);
/// Bring item i to the middle (springs there).
void fig_carousel_go(fig_carousel_t *c, int i);

// ===== 2. Dot dial: just a dot on an invisible circle =====
// Grab anywhere on the band (r 104…200) and turn: relative to the grab, so nothing jumps on touch-down. While held a
// hairline shows the track; at an end the dot squashes. The value in the middle.
typedef struct { fig_spring_t a, held, sq; float last, acc, g0, x0, y0; int lastK, tchg, hlchg; bool drag, hl; char txt[48]; fig_xf_t f; } fig_dot_dial_state_t;
typedef struct {
    float *value;                     // degrees, a0…a1, yours
    float r, dot;                     // 0: 160, 20 (the dot's radius)
    float a0, a1;                     // its range (a1 0: 330)
    float steps;                      // degrees a detent (0: continuous)
    float disc_r;                     // a disc in the field's .disc colour under it (black in FIG_FIELD_DOT; 0: none)
    int field;                        // FIG_FIELD_*: its colours
    /// The middle's two lines now (the value and a word under it); NULL: the degrees.
    void (*text)(float deg, bool held, char *value, int nv, char *sub, int ns, void *ctx);
    void (*changed)(float deg, bool done, void *ctx);   // each step; done on release
    void (*grabbed)(void *ctx);       // a finger took it
    void *ctx;
    fig_dot_dial_state_t st;
} fig_dot_dial_t;
void fig_dot_dial_init(fig_dot_dial_t *d);
void fig_dot_dial_step(fig_dot_dial_t *d, float dt);
void fig_dot_dial_draw(const fig_xf_t *f, float a, fig_dot_dial_t *d);
void fig_dot_dial_press(fig_dot_dial_t *d, float x, float y, bool down);
/// A tap on the band: one detent toward the finger.
bool fig_dot_dial_tap(fig_dot_dial_t *d, float x, float y);
bool fig_dot_dial_drag(fig_dot_dial_t *d, int phase, int axis, float dx, float dy, float v);
bool fig_dot_dial_moving_box(const fig_dot_dial_t *d, int box[4]);
bool fig_dot_dial_claim(const fig_dot_dial_t *d, float x, float y);
/// The value set from outside (a running timer): the dot there now.
void fig_dot_dial_set(fig_dot_dial_t *d, float deg);
bool fig_dot_dial_held(const fig_dot_dial_t *d);

// ===== 3. Twin wheels: two circles turning inside ours =====
// Two wheels whose centres are off the glass, each one's rows on its r 272 circle, 15° apart. The box is a lens: inside
// it the rows are drawn at the chosen size, outside at the wheel's, each cut by its edge. The next value is below the
// current one (values increase downward, as iOS's and Wear's time pickers): a drag up brings the larger ones up from
// below. Vertical drags, one wheel a half; flick and snap. .link drives one wheel from the other (a converter).
typedef struct { fig_spring_t i, held; int last; bool mv; } fig_wheel_state_t;
typedef struct {
    int n;                            // rows
    bool cyclic;                      // wraps round (hours, minutes)
    int *value;                       // the chosen row, yours
    fig_wheel_state_t st;
} fig_wheel_t;
typedef struct { int side, hlchg, focus; float y0, i0, x0, py0; bool drag, hl; fig_xf_t f; } fig_wheels_state_t;
typedef struct {
    fig_wheel_t w[2];                 // left, right
    /// The row k of a wheel (side 0 left, 1 right) as text.
    void (*label)(int side, int k, char *out, int n, void *ctx);
    /// Linked: the other wheel's row (fractional) for this one's position i; NULL: free.
    float (*link)(int side, float i, void *ctx);
    void (*changed)(void *ctx);       // on release, or a tap
    void *ctx;
    int field;                        // FIG_FIELD_LIGHT: the wheels' light page
    float top_fade;                   // rows fade out above this y (0: 70; 96 under a capsule)
    float bottom_fade;                // and below this one (0: 366; less leaves room for a line under them)
    fig_wheels_state_t st;
} fig_wheels_t;
void fig_wheels_init(fig_wheels_t *w);
void fig_wheels_step(fig_wheels_t *w, float dt);
void fig_wheels_draw(const fig_xf_t *f, float a, fig_wheels_t *w);
void fig_wheels_press(fig_wheels_t *w, float x, float y, bool down);
bool fig_wheels_tap(fig_wheels_t *w, float x, float y);
bool fig_wheels_drag(fig_wheels_t *w, int phase, int axis, float dx, float dy, float v);
bool fig_wheels_moving_box(const fig_wheels_t *w, int box[4]);
/// A wheel's position now (fractional rows; a linked converter reads it while it turns).
float fig_wheels_pos(const fig_wheels_t *w, int side);
/// The wheel being dragged (0, 1), or -1.
int fig_wheels_dragging(const fig_wheels_t *w);

// ===== 4. Mode dial: buttons on a turning dial, the one at 12 o'clock chosen, no ticks =====
// Items are discs d 60 on r 150, 28° apart; the one at 12 o'clock opens into a capsule with its name; the middle says
// what it does. Turning only chooses: the screen's EdgeButton applies.
typedef struct { int icon; const char *label, *desc; } fig_mode_item_t;
typedef struct { fig_spring_t rot; float last, acc, r0, vel, x0, y0; double t; int lastK, tchg; bool drag; fig_xf_t f; char centre[96]; } fig_mode_dial_state_t;
typedef struct {
    const fig_mode_item_t *items; int n;
    int *value;                       // the chosen one, yours
    void (*changed)(int i, void *ctx);
    void *ctx;
    fig_mode_dial_state_t st;
} fig_mode_dial_t;
void fig_mode_dial_init(fig_mode_dial_t *m);
void fig_mode_dial_step(fig_mode_dial_t *m, float dt);
void fig_mode_dial_draw(const fig_xf_t *f, float a, fig_mode_dial_t *m);
void fig_mode_dial_press(fig_mode_dial_t *m, float x, float y, bool down);
bool fig_mode_dial_tap(fig_mode_dial_t *m, float x, float y);
bool fig_mode_dial_drag(fig_mode_dial_t *m, int phase, int axis, float dx, float dy, float v);
bool fig_mode_dial_moving_box(const fig_mode_dial_t *m, int box[4]);
bool fig_mode_dial_claim(const fig_mode_dial_t *m, float x, float y);

// ===== 5. Thermostat: a ruler on a big arc, a flat kidney knob, the value with the last one ghosted behind =====
// A horizontal drag on the knob or the ruler moves the ticks under one indicator; the knob's mark is pulled with the finger
// and springs back. A tap on either half of the knob: one step. Draw it on FIG_FIELD_HEAT.
typedef struct { fig_spring_t s, knob, held; float s0, from, x0, y0; float lastK; int tchg; bool drag; char txt[32]; fig_xf_t f; } fig_thermo_state_t;
typedef struct {
    float *value, *previous;          // yours: the value, and the one before it (ghosted)
    float min, max, inc, tick;        // 0: 10, 30, 0.5, 0.1
    int field;                        // FIG_FIELD_HEAT
    void (*changed)(float v, void *ctx);   // on release (or a tap), with *previous updated
    void *ctx;
    fig_thermo_state_t st;
} fig_thermo_t;
void fig_thermo_init(fig_thermo_t *t);
void fig_thermo_step(fig_thermo_t *t, float dt);
void fig_thermo_draw(const fig_xf_t *f, float a, fig_thermo_t *t);
void fig_thermo_press(fig_thermo_t *t, float x, float y, bool down);
bool fig_thermo_tap(fig_thermo_t *t, float x, float y);
bool fig_thermo_drag(fig_thermo_t *t, int phase, int axis, float dx, float dy, float v);
bool fig_thermo_moving_box(const fig_thermo_t *t, int box[4]);
bool fig_thermo_claim(const fig_thermo_t *t, float x, float y);
/// The value moved from outside (a room picked): the ruler springs there.
void fig_thermo_set(fig_thermo_t *t, float v, float previous);

// ===== 6. Completing ring: a thick ring, the filled part one flat piece with round ends on the unfilled ring =====
// Full width at every value; at 0 its round end alone at 12 o'clock; at 1 one ring. Drag round it or tap it to set. The
// centre is a button: a tap moves to the next parameter (the name rises in, the ring springs to its value).
typedef struct { const char *name; float *value; void (*format)(float v, char *out, int n); } fig_ring_param_t;
typedef struct { fig_spring_t v, pc, held, press; float last, acc, v0, x0, y0, ex, ey; bool drag, full, wide; int lastK, tchg; char txt[48]; fig_xf_t f; } fig_ring_state_t;
typedef struct {
    const fig_ring_param_t *params; int n;   // 1…4
    int *cur;                         // the parameter shown, yours
    int field;                        // FIG_FIELD_RING: a warm grey, the centre black
    bool complete_sound;              // FIG_SFX_SUCCESS when it closes
    void (*changed)(int param, float v, bool done, void *ctx);   // each step; done on release, a tap or a switch
    void *ctx;
    fig_ring_state_t st;
} fig_ring_t;
void fig_ring_init(fig_ring_t *r);
void fig_ring_step(fig_ring_t *r, float dt);
void fig_ring_draw(const fig_xf_t *f, float a, fig_ring_t *r);
void fig_ring_press(fig_ring_t *r, float x, float y, bool down);
bool fig_ring_tap(fig_ring_t *r, float x, float y);
bool fig_ring_drag(fig_ring_t *r, int phase, int axis, float dx, float dy, float v);
bool fig_ring_moving_box(const fig_ring_t *r, int box[4]);
bool fig_ring_claim(const fig_ring_t *r, float x, float y);

// ===== 7. Slice chart: each slice is a slider along its radius =====
// The fill is the slice's own shape with its outer edge brought in: every corner keeps the same radius at every value.
// Labels sit wholly in the rest or wholly in the fill. .total: the values keep that sum (the others give way).
#define FIG_SLICES_MAX 8
typedef struct { const char *name; float *value; } fig_slice_t;
typedef struct { fig_spring_t v[FIG_SLICES_MAX], h[FIG_SLICES_MAX]; int held, gi, focus, lastK[FIG_SLICES_MAX]; float r0, v0, x0, y0; bool drag, mv[FIG_SLICES_MAX]; fig_xf_t f; } fig_slices_state_t;
typedef struct {
    const fig_slice_t *items; int n;
    float total;                      // 0: free
    void (*format)(float v, char *out, int n);   // NULL: v × 10
    void (*changed)(void *ctx);
    void *ctx;
    fig_slices_state_t st;
} fig_slices_t;
void fig_slices_init(fig_slices_t *s);
void fig_slices_step(fig_slices_t *s, float dt);
void fig_slices_draw(const fig_xf_t *f, float a, fig_slices_t *s);
void fig_slices_press(fig_slices_t *s, float x, float y, bool down);
bool fig_slices_tap(fig_slices_t *s, float x, float y);
bool fig_slices_drag(fig_slices_t *s, int phase, int axis, float dx, float dy, float v);
bool fig_slices_moving_box(const fig_slices_t *s, int box[4]);
bool fig_slices_claim(const fig_slices_t *s, float x, float y);

// ===== 8. Cross pad: two clean lines and one solid dot on a field =====
// Picker: drag the dot anywhere (it keeps its offset), tap to send it; .magnet snaps near an axis with a click. Returns:
// it springs back to the middle. Driven: an app moves it (Level, from the IMU), and touch is the screen's.
enum { FIG_XYPAD_PICKER, FIG_XYPAD_RETURNS, FIG_XYPAD_DRIVEN };
typedef struct { fig_spring_t px, py, held, la, lv; float gx, gy, x0, y0; int snap; bool drag; fig_xf_t f; } fig_pad_state_t;
typedef struct {
    int mode;                         // FIG_XYPAD_*
    float *x, *y;                     // −1…1 each (inside the unit circle), yours
    float r;                          // the pad's radius (0: 182)
    const char *labels[4];            // top, right, bottom, left (NULL: none)
    bool magnet;
    int field;                        // FIG_FIELD_PAD
    void (*changed)(float x, float y, void *ctx);
    void *ctx;
    fig_pad_state_t st;
} fig_pad_t;
void fig_pad_init(fig_pad_t *p);
void fig_pad_step(fig_pad_t *p, float dt);
void fig_pad_draw(const fig_xf_t *f, float a, fig_pad_t *p);
void fig_pad_press(fig_pad_t *p, float x, float y, bool down);
bool fig_pad_tap(fig_pad_t *p, float x, float y);
bool fig_pad_drag(fig_pad_t *p, int phase, int axis, float dx, float dy, float v);
bool fig_pad_moving_box(const fig_pad_t *p, int box[4]);
bool fig_pad_claim(const fig_pad_t *p, float x, float y);
/// Driven: the dot to (x, y), the horizontal line turned to ang degrees, the vertical line at alpha vline (0: gone).
void fig_pad_drive(fig_pad_t *p, float x, float y, float ang, float vline);
