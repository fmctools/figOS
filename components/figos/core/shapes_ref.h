// gfx.c's float shapes as they were before shapes.c, drawing into ref_fb (466 × 466 RGB888): the reference that the
// host test and shapes_bench() compare against. Not used for drawing.
#pragma once
#include <stdint.h>

#include "gfx.h"

extern uint8_t *ref_fb;

void ref_over(int x, int y, float r, float g, float b, float a);
void ref_blend(int x, int y, fig_color_t c, float a);
void ref_fill_rect(int x, int y, int w, int h, fig_color_t c, float a);
void ref_fill_circle(float cx, float cy, float r, fig_color_t c, float a);
void ref_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a);
void ref_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a);
void ref_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a);
void ref_polyline(const float *xy, int n, float w, fig_color_t c, float a);
void ref_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a);
void ref_fill_poly(const float *xy, int n, fig_color_t c, float a);
/// An arc as a per-pixel distance function (atan2, hypot): the reference for shape_arc.
void ref_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a);
