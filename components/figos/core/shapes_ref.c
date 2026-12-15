// The float shapes gfx.c drew with before shapes.c (copied unchanged, except that they draw into ref_fb and don't
// call gfx_touch): the reference for the host test (firmware/test/shapes) and for shapes_bench() on the board.
#include "fig_os.h"
#include "shapes_ref.h"

#include <math.h>
#include <stdbool.h>

uint8_t *ref_fb;

static inline uint8_t u8(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (uint8_t)(v * 255 + 0.5f); }

void ref_over(int x, int y, float r, float g, float b, float a)
{
    if ((unsigned)x >= FIG_W || (unsigned)y >= FIG_H || a <= 0) return;
    uint8_t *p = ref_fb + (y * FIG_W + x) * 3;
    float k = 1 - a;
    p[0] = u8(r + p[0] * k / 255); p[1] = u8(g + p[1] * k / 255); p[2] = u8(b + p[2] * k / 255);
}

void ref_blend(int x, int y, fig_color_t c, float a) { ref_over(x, y, c.r * a, c.g * a, c.b * a, a); }

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static bool clip(float lx, float ly, float hx, float hy, int *x0, int *y0, int *x1, int *y1)
{
    if (!isfinite(lx) || !isfinite(ly) || !isfinite(hx) || !isfinite(hy)) return false;
    lx = fmaxf(lx, -1); ly = fmaxf(ly, -1); hx = fminf(hx, FIG_W); hy = fminf(hy, FIG_H);
    *x0 = (int)floorf(lx); *y0 = (int)floorf(ly); *x1 = (int)ceilf(hx); *y1 = (int)ceilf(hy);
    if (*x0 < 0) *x0 = 0;
    if (*y0 < 0) *y0 = 0;
    if (*x1 > FIG_W - 1) *x1 = FIG_W - 1;
    if (*y1 > FIG_H - 1) *y1 = FIG_H - 1;
    return *x0 <= *x1 && *y0 <= *y1;
}

void ref_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a)
{
    if (!(rx > 0) || !(ry > 0)) return;
    int x0, y0, x1, y1;
    if (!clip(cx - rx - 1, cy - ry - 1, cx + rx + 1, cy + ry + 1, &x0, &y0, &x1, &y1)) return;
    float m = rx < ry ? rx : ry;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float u = (x + 0.5f - cx) / rx, v = (y + 0.5f - cy) / ry, d = sqrtf(u * u + v * v);
            float cov = clampf((1 - d) * m + 0.5f, 0, 1);
            if (cov > 0) ref_blend(x, y, c, a * cov);
        }
}

void ref_fill_rect(int x, int y, int w, int h, fig_color_t c, float a)
{
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (y1 > FIG_H) y1 = FIG_H;
    if (x >= x1 || y >= y1 || a <= 0) return;
    uint8_t r8 = u8(c.r), g8 = u8(c.g), b8 = u8(c.b);
    int ai = (int)(a * 255 + 0.5f);
    for (int j = y; j < y1; j++) {
        uint8_t *p = ref_fb + (j * FIG_W + x) * 3;
        if (ai >= 255) for (int i = x; i < x1; i++, p += 3) { p[0] = r8; p[1] = g8; p[2] = b8; }
        else for (int i = x; i < x1; i++, p += 3) {
            p[0] = (r8 * ai + p[0] * (255 - ai)) / 255; p[1] = (g8 * ai + p[1] * (255 - ai)) / 255; p[2] = (b8 * ai + p[2] * (255 - ai)) / 255;
        }
    }
}

void ref_fill_circle(float cx, float cy, float r, fig_color_t c, float a) { ref_fill_ellipse(cx, cy, r, r, c, a); }

void ref_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a)
{
    int x0, y0, x1, y1;
    r = fminf(r, 0.5f * fminf(w, h));
    if (!clip(x, y, x + w, y + h, &x0, &y0, &x1, &y1)) return;
    for (int py = y0; py <= y1; py++)
        for (int px = x0; px <= x1; px++) {
            float qx = fabsf(px + 0.5f - (x + w / 2)) - (w / 2 - r), qy = fabsf(py + 0.5f - (y + h / 2)) - (h / 2 - r);
            float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - r;
            float cov = clampf(0.5f - d, 0, 1);
            if (cov > 0) ref_blend(px, py, c, a * cov);
        }
}

static void stroke(const float *xy, int n, float w, fig_color_t c, float a)
{
    if (n < 2) return;
    float hw = w / 2, lo_x = 1e9, lo_y = 1e9, hi_x = -1e9, hi_y = -1e9;
    for (int i = 0; i < n; i++) {
        lo_x = fminf(lo_x, xy[2 * i]); hi_x = fmaxf(hi_x, xy[2 * i]);
        lo_y = fminf(lo_y, xy[2 * i + 1]); hi_y = fmaxf(hi_y, xy[2 * i + 1]);
    }
    int x0, y0, x1, y1;
    if (!clip(lo_x - hw - 1, lo_y - hw - 1, hi_x + hw + 1, hi_y + hw + 1, &x0, &y0, &x1, &y1)) return;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float px = x + 0.5f, py = y + 0.5f, best = 1e9;
            for (int i = 0; i < n - 1; i++) {
                float ax = xy[2 * i], ay = xy[2 * i + 1], bx = xy[2 * i + 2] - ax, by = xy[2 * i + 3] - ay;
                float l2 = bx * bx + by * by, t = l2 > 0 ? clampf(((px - ax) * bx + (py - ay) * by) / l2, 0, 1) : 0;
                float ex = px - ax - bx * t, ey = py - ay - by * t, d2 = ex * ex + ey * ey;
                if (d2 < best) best = d2;
            }
            float cov = clampf(hw - sqrtf(best) + 0.5f, 0, 1);
            if (cov > 0) ref_blend(x, y, c, a * cov);
        }
}

void ref_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[4] = { x0, y0, x1, y1 };
    stroke(xy, 2, w, c, a);
}

void ref_polyline(const float *xy, int n, float w, fig_color_t c, float a) { stroke(xy, n, w, c, a); }

void ref_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[2 * 13];
    for (int i = 0; i <= 12; i++) {
        float t = i / 12.0f, u = 1 - t;
        xy[2 * i] = u * u * x0 + 2 * u * t * cx + t * t * x1;
        xy[2 * i + 1] = u * u * y0 + 2 * u * t * cy + t * t * y1;
    }
    stroke(xy, 13, w, c, a);
}

void ref_fill_poly(const float *xy, int n, fig_color_t c, float a)
{
    float lo_x = 1e9, lo_y = 1e9, hi_x = -1e9, hi_y = -1e9;
    for (int i = 0; i < n; i++) {
        lo_x = fminf(lo_x, xy[2 * i]); hi_x = fmaxf(hi_x, xy[2 * i]);
        lo_y = fminf(lo_y, xy[2 * i + 1]); hi_y = fmaxf(hi_y, xy[2 * i + 1]);
    }
    int x0, y0, x1, y1;
    if (!clip(lo_x, lo_y, hi_x, hi_y, &x0, &y0, &x1, &y1)) return;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float px = x + (sx + 0.5f) / 4, py = y + (sy + 0.5f) / 4;
                    bool in = false;
                    for (int i = 0, j = n - 1; i < n; j = i++) {
                        float xi = xy[2 * i], yi = xy[2 * i + 1], xj = xy[2 * j], yj = xy[2 * j + 1];
                        if ((yi > py) != (yj > py) && px < (xj - xi) * (py - yi) / (yj - yi) + xi) in = !in;
                    }
                    hits += in;
                }
            if (hits) ref_blend(x, y, c, a * hits / 16.0f);
        }
}

// What the arc would be as a distance function, per pixel (no reference existed; used only to check shape_arc).
void ref_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a)
{
    if (a1 < a0) { float t = a0; a0 = a1; a1 = t; }
    bool full = a1 - a0 >= 6.2831853f;
    float hw = w / 2, ex0 = cx + r * cosf(a0), ey0 = cy + r * sinf(a0), ex1 = cx + r * cosf(a1), ey1 = cy + r * sinf(a1);
    int x0, y0, x1, y1;
    if (!clip(cx - r - hw - 1, cy - r - hw - 1, cx + r + hw + 1, cy + r + hw + 1, &x0, &y0, &x1, &y1)) return;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float px = x + 0.5f - cx, py = y + 0.5f - cy, rho = sqrtf(px * px + py * py), d;
            float th = atan2f(py, px);
            while (th < a0) th += 6.2831853f;
            while (th > a0 + 6.2831853f) th -= 6.2831853f;
            if (full || th <= a1) d = fabsf(rho - r);
            else {
                float d0 = hypotf(x + 0.5f - ex0, y + 0.5f - ey0), d1 = hypotf(x + 0.5f - ex1, y + 0.5f - ey1);
                d = d0 < d1 ? d0 : d1;
            }
            float cov = clampf(hw - d + 0.5f, 0, 1);
            if (cov > 0) ref_blend(x, y, c, a * cov);
        }
}
