// Fast antialiased shapes for the 466 × 466 RGB888 frame (gfx.c's `fb`), in integers where it counts.
//
// Every shape is drawn row by row as spans: the part of a row that is fully inside is a plain fill (a write-only
// store when the colour is opaque), and only the few pixels at each end of the span (a rounded corner, a circle's
// rim, a stroke's edge) compute coverage. Coverage there comes from E = d² − r² (fixed point with 16 to 24 fraction
// bits, stepped along the row with adds) through a 258-entry correction table: no sqrtf, no division, no float blending
// per pixel. Blending is 8-bit: (x + 128 + ((x + 128) >> 8)) >> 8 is x / 255 rounded, exactly, for every product of
// two bytes.
//
// The results match gfx.c's float distance-function versions (kept in shapes_ref.c) to within 2 levels a channel;
// the host test in firmware/test/shapes checks that over thousands of random shapes.
//
// Coordinates are pixels, as floats (sub-pixel positions and radii); a pixel's centre is at (x + 0.5, y + 0.5). Panel
// pixels, except where a call says reference px (the 466 space of fig_gfx.h, mapped here): shape_clip, shape_fill_rows,
// shape_fill_edge_xf and shape_edge_contains.
// Angles are radians, 0 at 3 o'clock, increasing clockwise on the screen (y points down).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "gfx.h"

/// A straight (not premultiplied) colour and an alpha, 8 bits each.
typedef struct { uint8_t r, g, b, a; } shape_col;

static inline uint8_t shape_u8(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (uint8_t)(v * 255 + 0.5f); }
static inline shape_col shape_col_of(fig_color_t c, float a) { return (shape_col){ shape_u8(c.r), shape_u8(c.g), shape_u8(c.b), shape_u8(a) }; }

/// x / 255, rounded, for 0 ≤ x ≤ 255 · 255 (exact over that whole range; checked by the host test).
static inline uint32_t shape_div255(uint32_t x) { x += 128; return (x + (x >> 8)) >> 8; }

/// One pixel (p → its 3 bytes) with c over it at alpha a (0…255).
static inline void shape_blend_px(uint8_t *p, uint8_t r, uint8_t g, uint8_t b, uint32_t a)
{
    if (a >= 255) { p[0] = r; p[1] = g; p[2] = b; return; }
    if (!a) return;
    uint32_t k = 255 - a;
    p[0] = shape_div255(r * a + p[0] * k);
    p[1] = shape_div255(g * a + p[1] * k);
    p[2] = shape_div255(b * a + p[2] * k);
}

/// One pixel with a premultiplied colour (pr, pg, pb already × a) over it; saturates.
static inline void shape_over_px(uint8_t *p, uint8_t pr, uint8_t pg, uint8_t pb, uint32_t a)
{
    uint32_t k = 255 - (a > 255 ? 255 : a), v;
    v = pr + shape_div255(p[0] * k); p[0] = v > 255 ? 255 : v;
    v = pg + shape_div255(p[1] * k); p[1] = v > 255 ? 255 : v;
    v = pb + shape_div255(p[2] * k); p[2] = v > 255 ? 255 : v;
}

// ----- spans (clipped; mark what they draw with gfx_touch) -----

/// Pixels [x0, x1) of row y in c (opaque: a plain store, 4 bytes at a time).
void shape_span(int y, int x0, int x1, shape_col c);
/// Pixels [x0, x1) of row y with a premultiplied colour over them.
void shape_span_over(int y, int x0, int x1, uint8_t pr, uint8_t pg, uint8_t pb, uint8_t a);

// ----- shapes -----

/// A pixel-aligned rectangle: no antialiasing.
void shape_fill_rect(int x, int y, int w, int h, shape_col c);
/// A rounded rectangle; r is clamped to half the shorter side (r = h / 2 is a capsule).
void shape_fill_rrect(float x, float y, float w, float h, float r, shape_col c);
void shape_fill_circle(float cx, float cy, float r, shape_col c);
/// An axis-aligned ellipse (with gfx.c's coverage: (1 − |p/r|) · min(rx, ry) + ½).
void shape_fill_ellipse(float cx, float cy, float rx, float ry, shape_col c);
/// A stroked arc of the circle of radius r round (cx, cy), w wide, from angle a0 to a1 (either order), with round
/// caps; a sweep of 2π or more is a full ring (no caps).
void shape_arc(float cx, float cy, float r, float w, float a0, float a1, shape_col c);
/// A full ring (an arc of 2π).
void shape_ring(float cx, float cy, float r, float w, shape_col c);
/// A polyline of n points (x, y pairs), w wide, with round caps and joins.
void shape_stroke(const float *xy, int n, float w, shape_col c);
/// A filled polygon (even-odd), 4 × 4 samples a pixel.
void shape_fill_poly(const float *xy, int n, shape_col c);

// ----- clipping -----

/// The pixels [x0, x1) of row y that the round panel shows (the disc of radius 233 round the screen's middle, any
/// pixel it touches). Rows off the screen get x0 = x1 = 0.
void shape_round_inset(int y, int *x0, int *x1);
/// Clip everything drawn from now on to [x0, x1) × [y0, y1) (reference px; intersected with the screen).
void shape_clip(int x0, int y0, int x1, int y1);
/// Also clip every span to the round panel (off by default).
void shape_clip_round(bool on);
/// Also clip every span of rows [y0, y1) to [x0[y − y0], x1[y − y0]); rows outside are clipped away. NULL: off. The
/// arrays must stay valid while it's on. shape_clip_reset turns it off too.
void shape_clip_rows(const int16_t *x0, const int16_t *x1, int y0, int y1);
/// The whole screen again, not round.
void shape_clip_reset(void);
/// (gfx.c's) The clip again after the frame clip changed (gfx_frame_clip): the one asked for, inside it.
void shape__clip_apply(void);

/// A shape given by its rows: rows(ctx, y, &x0, &x1) says the span of the horizontal line at screen y (false: nothing
/// on it). Four lines a pixel row, as shape_fill_edge; each pixel inside all four is a plain fill, and only the ends
/// compute coverage. Rows outside [y0, y1) and the clip aren't asked for. The caller hashes what it draws (gfx_hash_f) and
/// doesn't call it while probing.
typedef bool (*shape_rows_fn)(void *ctx, float y, float *x0, float *x1);
void shape_fill_rows(float y0, float y1, shape_rows_fn rows, void *ctx, fig_color_t col, float a);

/// The EdgeButton silhouette (Compose's EdgeButtonShape, the prototype's edgePath(h)) h px tall, bp px from the bottom
/// edge, concentric with the screen: two corner arcs over half an ellipse; below 92 px it narrows into the compact
/// shape. Antialiased with four sub-rows a row; the row extents are computed once per sub-row (no float per pixel).
/// clip_x0/clip_x1 (FIG_H entries each, or NULL) get each row's inside [x0, x1) for clipping the content to it.
void shape_fill_edge(float h, float bp, shape_col c, int16_t *clip_x0, int16_t *clip_x1);
/// The same bowl moved dx px sideways (an EdgeButton on a page that slides).
void shape_fill_edge_dx(float h, float bp, int dx, shape_col c);
/// The same bowl through a layer's transform (fig_xf_t: x' = 233 + tx + (x − 233)·k, y' likewise with ty): scaled,
/// slid and lifted with its screen, concentric with the transformed screen. One geometry for every frame of a
/// transition (there is no stand-in shape); identity gives exactly shape_fill_edge.
void shape_fill_edge_xf(float h, float bp, float k, float tx, float ty, shape_col c);
/// Whether (x, y) (local, untransformed px) is inside the bowl h px tall, bp from the bottom, grown by pad px.
bool shape_edge_contains(float h, float bp, float pad, float x, float y);

// ----- for gfx.c: the same shapes with a float colour and alpha (alpha kept at 16 bits through the edges) -----

void shapes_fill_rect_f(int x, int y, int w, int h, fig_color_t c, float a);
void shapes_fill_rrect_f(float x, float y, float w, float h, float r, fig_color_t c, float a);
void shapes_fill_ellipse_f(float cx, float cy, float rx, float ry, fig_color_t c, float a);
void shapes_arc_f(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a);
void shapes_stroke_f(const float *xy, int n, float w, fig_color_t c, float a);
void shapes_fill_poly_f(const float *xy, int n, fig_color_t c, float a);

/// n px at p stored with one colour by the loop the shapes use (boards/wp2: its console's detest times the stock's
/// blitter against it).
void shape__fill_px(uint8_t *p, int n, uint8_t r, uint8_t g, uint8_t b);
/// The same with the colour over them at alpha a, 1…254 (the shapes' blend_run).
void shape__blend_px(uint8_t *p, int n, uint8_t r, uint8_t g, uint8_t b, uint8_t a);

/// On the board: times every primitive (new and the old float version) into a scratch frame in PSRAM and logs
/// µs a call and ns a pixel. Draws nothing on the screen. For the console (e.g. a "bench" command).
void shapes_bench(void);
/// gfx_op (gfx.h) for an arc: r its middle, w its width, panel px.
void shape_op_arc(float cx, float cy, float r, float w, float a0, float a1);

// ----- temporary: a profile of the span loops on the watch (-DFIG_SPAN_PROF, the console's `spans`) -----
#ifdef FIG_SPAN_PROF
typedef struct { uint32_t calls, px; uint64_t cycles; } fig_span_t;
extern fig_span_t fig__span[4][5];      // fill, blend, mask, image × a span of ≤ 8, ≤ 32, ≤ 128, ≤ 300, more px
extern bool fig__span_on;
#define SPAN_NOW() (*(volatile uint32_t *)0xE0001004)                    // the core's cycle counter (DWT CYCCNT)
#define SPAN_IN(n) const uint32_t span_n = (uint32_t)(n), span_t = fig__span_on ? SPAN_NOW() : 0
#define SPAN_OUT(kind) do { if (fig__span_on) { \
    fig_span_t *s_ = &fig__span[kind][span_n <= 8 ? 0 : span_n <= 32 ? 1 : span_n <= 128 ? 2 : span_n <= 300 ? 3 : 4]; \
    s_->calls++; s_->px += span_n; s_->cycles += SPAN_NOW() - span_t; } } while (0)
#else
#define SPAN_IN(n) do {} while (0)
#define SPAN_OUT(kind) do {} while (0)
#endif
