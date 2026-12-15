// The picture: one FIG_W × FIG_H frame in PSRAM, drawn in the device's design space (198 × 242 points, scaled to fit the
// round screen) and sent to the panel only where it changed.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The panel's size in pixels, set by the board at build time (-DFIG_W=240 -DFIG_H=240 for the 240 px CrowPanel; the
// 466 px Waveshare board when unset). design/os/multi-size.md §3.2.
#ifndef FIG_W
#define FIG_W 466
#endif
#ifndef FIG_H
#define FIG_H FIG_W
#endif
/// The panel's middle, in pixels.
#define FIG_CX (FIG_W / 2.0f)
#define FIG_CY (FIG_H / 2.0f)

// The 466 reference space (multi-size.md §3.4 step 1). Every screen, the toolkit and the system screens are still laid
// out in 466 × 466 px with the middle at (233, 233): their coordinates, sizes, touches and moving boxes are in that space
// on every board. The drawing calls map it to the panel (× FIG_W / 466) as they draw, and touches come back from the panel
// divided by the same. On the 466 board the map is the identity and nothing changes. Code that means "the width of my
// coordinates" writes FIG_REF_W, not FIG_W (FIG_W is the panel's pixels).
#define FIG_REF_W 466
#define FIG_REF_H 466
#define FIG_REF_C 233.0f
/// Panel pixels per reference pixel: 1 on the 466 board, 240 / 466 = 0.515 on the 240 one.
#define FIG_REF_K ((float)FIG_W / (float)FIG_REF_W)

/// The display, for code that lays itself out by the panel (multi-size.md §3.2). Until a screen is converted to dp
/// (phase 5) its coordinates are the 466 reference space above, whatever this says.
typedef enum { FIG_SCREEN_SMALL, FIG_SCREEN_LARGE } fig_size_class_t;   // below 225 dp / from 225 dp (Wear's breakpoint)
typedef struct {
    int w, h;              // panel pixels
    float cx, cy, r;       // the glass's middle and radius, in panel pixels
    float px_per_dp;       // the board's density (2 on the 466 board; decision D1 for the 240 one)
    float dp_w;            // the canvas in dp (w / px_per_dp)
    fig_size_class_t size_class;
    float ref_k;           // the reference transform's scale: panel pixels per 466-space pixel (FIG_REF_K)
} fig_display_t;
const fig_display_t *fig_display(void);

typedef struct { float r, g, b; } fig_color_t;

/// A pixel-aligned rectangle (pixel art): no antialiasing, fast.
void fig_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a);

// shapes, in pixels, antialiased (spans with integer coverage and blending: shapes.c)
void fig_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a);
void fig_gfx_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a);
void fig_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a);
/// A round-capped line.
void fig_gfx_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a);
/// A polyline with round joins (a curve as points).
void fig_gfx_polyline(const float *xy, int n, float w, fig_color_t c, float a);
void fig_gfx_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a);
void fig_gfx_fill_poly(const float *xy, int n, fig_color_t c, float a);
/// A stroked arc round (cx, cy), radius r to the stroke's middle, w wide, from angle a0 to a1 (radians, 0 at 3
/// o'clock, clockwise on screen), round caps; a sweep of 2π or more is a ring. Progress round the edge, hold-to-allow.
void fig_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a);

static inline fig_color_t fig_rgb(float r, float g, float b) { return (fig_color_t){ r, g, b }; }
static inline fig_color_t fig_hex(uint32_t h) { return (fig_color_t){ ((h >> 16) & 255) / 255.0f, ((h >> 8) & 255) / 255.0f, (h & 255) / 255.0f }; }
/// Two colours blended: a at t = 0, b at t = 1 (two theme roles, e.g. a carousel item lighting up as it reaches the middle).
static inline fig_color_t fig_color_mix(fig_color_t a, fig_color_t b, float t) { return (fig_color_t){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t }; }
/// A colour toward black, still opaque: c at k = 1, black at k = 0 (a dimmed cell drawn over others, where alpha would show through).
static inline fig_color_t fig_color_dim(fig_color_t c, float k) { return (fig_color_t){ c.r * k, c.g * k, c.b * k }; }

/// π as a float (the FPU is single precision): angles in radians for fig_gfx_arc and sinf/cosf.
#define FIG_PI 3.14159265f

// ----- unchanged frames are not drawn or sent -----
// Every drawing entry point (the shapes, text, curved text, gfx_scale_row) adds what it was asked to draw to a running
// hash of the frame. The frame loop can run its drawing as a probe first: nothing is written, only the hash is taken;
// when it equals the hash of the frame on the panel, the frame is skipped (no gfx_begin, no drawing, no send). Code
// that writes the frame itself (gfx_rgb) calls gfx_hash_dirty() and returns while gfx_probing().

// ----- retained frames a frame that redraws only a box, the panel keeping the rest -----
// For a still screen with one small moving part (a ball): the frame loop draws the whole frame through a clip around
// the part (where it is now and where it was), sends only that, and the panel keeps showing the rest. Every writer
// honours the clip (shapes, text, rows); a bitmap blit that can't is trimmed back to it at gfx_end.

