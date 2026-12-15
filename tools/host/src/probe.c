// The counters behind probe.h: the area (px, clipped to the panel) each fill from app code covers this frame, and
// the part of it drawn translucent. host.c reads and clears them at every gfx_end.
#include <math.h>
#include "gfx.h"
#include "host.h"
#include "widgets.h"
#include "host_sem.h"
#include "fig_gfx.h"

double probe_area, probe_alpha_area;
int probe_framebuffer_calls;

static double clip_area(double x0, double y0, double x1, double y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (y1 > FIG_H) y1 = FIG_H;
    return x1 > x0 && y1 > y0 ? (x1 - x0) * (y1 - y0) : 0;
}
static void note(double area, float a)
{
    if (!(a > 0.004f)) return;
    probe_area += area;
    if (a < 0.99f) probe_alpha_area += area;
}
static double circle_area(double cx, double cy, double r)
{
    double box = clip_area(cx - r, cy - r, cx + r, cy + r), full = 4 * r * r;
    return full > 0 ? box * (M_PI / 4) : 0;            // the box's on-panel share of the disc
}

void probe_fig_rrect(const fig_xf_t *f, float x, float y, float w, float h, float r, fig_color_t c, float a)
{
    note(clip_area(FIG_X(f, x), FIG_Y(f, y), FIG_X(f, x + w), FIG_Y(f, y + h)), a);
    fig_rrect(f, x, y, w, h, r, c, a);
}
void probe_fig_circle(const fig_xf_t *f, float cx, float cy, float r, fig_color_t c, float a)
{
    note(circle_area(FIG_X(f, cx), FIG_Y(f, cy), r * f->k), a);
    fig_circle(f, cx, cy, r, c, a);
}
void probe_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a) { note(clip_area(x, y, x + w, y + h), a); host_sem_ink(x, y, x + w, y + h, a); fig_gfx_fill_rect(x, y, w, h, c, a); }
void probe_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a) { note(clip_area(x, y, x + w, y + h), a); host_sem_ink(x, y, x + w, y + h, a); fig_gfx_fill_rrect(x, y, w, h, r, c, a); }
void probe_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a) { note(circle_area(cx, cy, r), a); host_sem_ink(cx - r, cy - r, cx + r, cy + r, a); fig_gfx_fill_circle(cx, cy, r, c, a); }
// an arc's bounds: its circle's box (a sweep's own would be tighter; the circle's is what it may touch)
void probe_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a)
{
    float o = r + w / 2;
    float x0 = cx + o, y0 = cy + o, x1 = cx - o, y1 = cy - o;
    for (int i = 0; i <= 24; i++) {
        float t = a0 + (a1 - a0) * i / 24, x = cx + o * cosf(t), y = cy + o * sinf(t);
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
    }
    host_sem_ink(x0 - w, y0 - w, x1 + w, y1 + w, a);
    fig_gfx_arc(cx, cy, r, w, a0, a1, c, a);
}
void probe_gfx_scale_rect(int x0, int y0, int x1, int y1, int k) { double ar = clip_area(x0, y0, x1, y1); probe_area += ar; probe_alpha_area += ar; gfx_scale_rect(x0, y0, x1, y1, k); }
uint8_t *probe_gfx_rgb(void) { probe_framebuffer_calls++; return gfx_rgb(); }
