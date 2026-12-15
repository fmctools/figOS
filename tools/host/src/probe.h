// Force-included (-include) into an app's sources by the simulator's build, never into the OS: each fill the app
// draws goes through a counter first (probe.c), so the budgets can say how much of the screen the app's own code
// paints each frame, how much of it translucent, and whether it touches the frame buffer itself.
#pragma once
#include "fig_nav.h"

void probe_fig_rrect(const fig_xf_t *f, float x, float y, float w, float h, float r, fig_color_t c, float a);
void probe_fig_circle(const fig_xf_t *f, float cx, float cy, float r, fig_color_t c, float a);
void probe_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a);
void probe_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a);
void probe_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a);
void probe_gfx_scale_rect(int x0, int y0, int x1, int y1, int k);
uint8_t *probe_gfx_rgb(void);
void probe_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a);
#define fig_rrect probe_fig_rrect
#define fig_circle probe_fig_circle
#define fig_gfx_fill_rect probe_gfx_fill_rect
#define fig_gfx_fill_rrect probe_gfx_fill_rrect
#define fig_gfx_fill_circle probe_gfx_fill_circle
#define gfx_scale_rect probe_gfx_scale_rect
#define gfx_rgb probe_gfx_rgb
#define fig_gfx_arc probe_gfx_arc
// plain malloc in app code, counted in the pool the board's malloc uses (over 32 bytes: PSRAM; rtos.c)
#include <stdlib.h>
void *probe_malloc(size_t n);
void *probe_calloc(size_t n, size_t s);
void *probe_realloc(void *p, size_t n);
void probe_free(void *p);
#define malloc probe_malloc
#define calloc probe_calloc
#define realloc probe_realloc
#define free probe_free
