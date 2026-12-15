// The circular controls' shared parts (fig_circular.h; design/round-shell/circular/circular.md): their geometry,
// colours, springs and gestures.
// Angles in these files are degrees, 0 at 12 o'clock, clockwise.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "fig_os.h"
#include "figos.h"
#include "shapes.h"

#define CC 233.0f
#define PI_F FIG_PI
#define D2R (PI_F / 180.0f)

static inline float cclamp(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static inline float cclamp01(float v) { return cclamp(v, 0, 1); }
static inline float clerp(float a, float b, float t) { return a + (b - a) * t; }
static inline float csmooth(float a, float b, float x) { float t = cclamp01((x - a) / (b - a)); return t * t * (3 - 2 * t); }
static inline float cmod(float a, float n) { float r = fmodf(a, n); return r < 0 ? r + n : r; }
static inline float cwrap180(float d) { return cmod(d + 180, 360) - 180; }
static inline float cdist(float x, float y) { return hypotf(x - CC, y - CC); }
/// The angle of (x, y) round the screen's middle: 0 at 12 o'clock, clockwise, 0…360.
static inline float cang(float x, float y) { float a = atan2f(x - CC, CC - y) / D2R; return a < 0 ? a + 360 : a; }
static inline void cpolar(float a, float r, float cx, float cy, float *x, float *y) { *x = cx + r * sinf(a * D2R); *y = cy - r * cosf(a * D2R); }
static inline fig_color_t cmix(fig_color_t a, fig_color_t b, float k) { return fig_color_mix(a, b, cclamp01(k)); }
/// Inside the left edge band the OS keeps for back (x < centre, within 32 px of the glass).
static inline bool cleft_band(float x, float y) { return x < CC && cdist(x, y) > 201; }

// the controls' type roles: numerals, titles, labels, body. Its numerals are proportional, at the
// normal width and the optical size of their pixel size: numeralDisplay (96 px) scaled (crisp: rasterised at that size)
const fig_text_style_t *circ_numeral(int px);
#define R_NXL circ_numeral(120)
#define R_NL circ_numeral(100)
#define R_NM circ_numeral(80)
#define R_NXS (&FIG_TYPE_NUMERAL_EXTRA_SMALL)
#define R_TM (&FIG_TYPE_TITLE_MEDIUM)
#define R_TS (&FIG_TYPE_TITLE_SMALL)
#define R_LM (&FIG_TYPE_LABEL_MEDIUM)
#define R_BS (&FIG_TYPE_BODY_SMALL)
#define R_BXS (&FIG_TYPE_BODY_EXTRA_SMALL)

/// The controls' springs.
#define S_DEF FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL
#define S_FAST FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL
#define S_SLOW FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL
#define S_FX FIG_SPRING_WEAR_DEFAULT_EFFECTS
#define S_FXFAST FIG_SPRING_WEAR_FAST_EFFECTS

/// Touch gives the knob's light (rotary.c; design/os/leds.md, Components): circ_touch on a drag's start or a tap that sets
/// the value; circ_lit from the step each frame, with where the control is (0…1), whether that's a value (the gauge
/// filled) or a place (a point on it), and whether it's changing (held or springing).
void fig__touch_begin(void *ctl);
void fig__touch_lit(void *ctl, float level, bool value, bool changing);
#define circ_touch(ctl) fig__touch_begin(ctl)
#define circ_lit(ctl, level, value, changing) fig__touch_lit(ctl, level, value, changing)
/// A control on the ring lights the LEDs where it draws itself (rotary.c fig__ring_lit; design/os/leds.md section 8):
/// circ_ring_turn from its .rotary; circ_ring from its step each frame: its head (a dot, a fill's end) at `head` degrees
/// (0 at 12, clockwise, as the controls' angles), an arc `half` degrees either side of it, at `level` 0…1, and a sweep
/// behind it from `from` over `len` degrees (len 0: none), in `c`.
void fig__ring_turn(void *ctl);
void fig__ring_lit(void *ctl, float head, float half, float level, float from, float len, uint32_t rgb, bool changing);
static inline uint32_t circ_hex(fig_color_t c)
{
    int r = (int)(cclamp01(c.r) * 255 + 0.5f), g = (int)(cclamp01(c.g) * 255 + 0.5f), b = (int)(cclamp01(c.b) * 255 + 0.5f);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}
#define circ_ring_turn(ctl) fig__ring_turn(ctl)
static inline void circ_ring(void *ctl, float head, float half, float level, float from, float len, fig_color_t c, bool changing)
{
    fig__ring_lit(ctl, head * D2R, half * D2R, level, from * D2R, len * D2R, circ_hex(c), changing);
}

/// A spring heading to t with this spec.
static inline void cto(fig_spring_t *s, fig_spring_spec_t sp, float t) { s->spec = sp; fig_spring_to(s, t); }
/// Following the finger: there now, still.
static inline void csnap(fig_spring_t *s, fig_spring_spec_t sp, float v) { s->spec = sp; fig_spring_snap(s, v); }

/// Android's fling distance for a velocity (px/s; Compose's SplineBasedFloatDecayAnimationSpec, 2 px a dp).
float circ_fling(float v);
/// A click, at most one every 40 ms (a click a detent; there is no vibration motor).
void circ_click(void);

/// One line whose middle is at (x, y) the way the controls set it (the baseline at y + 0.35 em), scaled k about it,
/// aligned 0 left, 1 centre, 2 right at x; through f. Returns its width (unscaled).
float circ_text(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, float k, int align, fig_color_t c,
                float a);
float circ_text_w(const fig_text_style_t *st, const char *s, float k);

/// The field's colours (fig_field), as the controls read them.
const fig_field_t *circ_pal(int field);

static inline void cbox_union(int *b, bool *on, float x0, float y0, float x1, float y1)
{
    int q[4] = { (int)floorf(x0) - 1, (int)floorf(y0) - 1, (int)ceilf(x1) + 1, (int)ceilf(y1) + 1 };
    if (q[0] < 0) q[0] = 0;
    if (q[1] < 0) q[1] = 0;
    if (q[2] > FIG_REF_W) q[2] = FIG_REF_W;
    if (q[3] > FIG_REF_H) q[3] = FIG_REF_H;
    if (q[2] <= q[0] || q[3] <= q[1]) return;
    if (!*on) { memcpy(b, q, sizeof q); *on = true; return; }
    if (q[0] < b[0]) b[0] = q[0];
    if (q[1] < b[1]) b[1] = q[1];
    if (q[2] > b[2]) b[2] = q[2];
    if (q[3] > b[3]) b[3] = q[3];
}
