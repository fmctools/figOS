// The pill slider, the rim slider and the split card: design/round-shell/slider.md. The
// shapes are distance fields solved analytically: a segment is an outer curve
// (the glass's circle, a capsule, a half of the disc, EdgeButton's ellipse) cut by a domed edge, with a fillet between
// them solved once a frame, then spans row by row: one sqrtf a line and side, and no alpha, so rule 5 isn't at risk.
#include "fig_os.h"
#include "figos.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "shapes.h"

#define C 233.0f
#define DISC 454.0f
#define DISC_TOP 6.0f
#define GLASS_R 227.0f
#define PI_F FIG_PI
static const char *TAG = "pill";
#define END_V 0.08f                   // the stretch of value at each end where a segment closes
#define CLOSE_PX 12.0f                // a closing segment fades over its last px: no sliver on the rim
#define HALF_TIP 8.0f                 // a half's full shape starts this far below the disc's top: its corners' tips

static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static inline float clamp01(float v) { return clampf(v, 0, 1); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smooth(float a, float b, float x) { float t = clamp01((x - a) / (b - a)); return t * t * (3 - 2 * t); }
static inline float rootf(float v) { return v > 0 ? sqrtf(v) : 0; }

// ----- a curve bounding a side: a vertical line, or an ellipse (a circle when rx = ry) -----

typedef struct { bool line; float x, cx, cy, rx, ry; } bound_t;

static inline float bound_x(const bound_t *b, int sg, float y)
{
    if (b->line) return b->x;
    float u = (y - b->cy) / b->ry, q = 1 - u * u;
    return q > 0 ? b->cx + sg * b->rx * sqrtf(q) : NAN;
}

// a fillet: the circle F, r touching the outer curve at y = yo and the cut at (xc, yc)
typedef struct { bool on; float fx, fy, r, yo, xc, yc; } fillet_t;

/// The fillet of radius r between bound b (side sg) and the cut: the circle round (bc, dy) of radius rd (concave: outside
/// it; rd 0: the line y = e), everything in coordinates where the region lies below the cut.
static fillet_t fillet_solve(const bound_t *b, int sg, float bc, float e, float dy, float rd, bool concave, float r)
{
    fillet_t o = { .r = r };
    const float want = concave ? rd + r : rd - r;
#define ERR(fx, fy) (rd > 0 ? (concave ? hypotf((fx) - bc, (fy) - dy) - want : want - hypotf((fx) - bc, (fy) - dy)) : (fy) - (e + r))
    float fx, fy, yo;
    if (b->line) {
        fx = b->x - sg * r;
        float d = fx - bc;
        if (rd > 0) { float q = want * want - d * d; if (q <= 0) return o; fy = concave ? dy + sqrtf(q) : dy - sqrtf(q); } else fy = e + r;
        yo = fy;
    } else {
        float ua = clampf((e - 40 - b->cy) / b->ry, -0.998f, 0.998f), ub = clampf((e + 2.6f * r + 60 - b->cy) / b->ry, -0.998f, 0.998f);
        float x, y; int i;
        for (i = 0, x = y = 0, fx = fy = 0; i < 13; i++) {
            float u = (ua + ub) / 2, q = rootf(1 - u * u), nx = sg * q / b->rx, ny = u / b->ry, n = hypotf(nx, ny);
            x = b->cx + sg * b->rx * q; y = b->cy + b->ry * u;
            fx = x - r * nx / n; fy = y - r * ny / n;
            if (ERR(fx, fy) < 0) ua = u; else ub = u;
        }
        if (fabsf(ERR(fx, fy)) > 1.5f) return o;
        yo = y;
    }
    o.fx = fx; o.fy = fy; o.yo = yo;
    if (rd > 0) { float d = hypotf(fx - bc, fy - dy), k = rd / d; o.xc = bc + (fx - bc) * k; o.yc = dy + (fy - dy) * k; }
    else { o.xc = fx; o.yc = e; }
    if (!concave && rd > 0 && o.yc > dy) return o;       // past the dome's widest: no corner to round
    o.on = true;
    return o;
}

// ----- a vertical segment: the outer sides, cut across, in local px -----

enum { ROWS_ALL, ROWS_L, ROWS_R };
typedef struct {
    float k, ox, oy;                  // screen = local · k + o
    float y0, y1;                     // its rows
    float bc, e, mirror;              // the cut's middle, its apex; mirror (not 0): the region lies above the cut, and the
                                      // cut's numbers are in y flipped about it
    float rd, dy; bool concave;       // the dome's circle (rd 0: straight)
    float seam;                       // screen x: a concave edge's rows are two spans, drawn side by side, meeting here
    bound_t b[2];                     // the outer curve, left and right
    bool capsule;                     // b[i].cy, .ry are the two end circles' centres, .rx their radius, over straight sides
    fillet_t fil[2], corner[4];       // at the cut; at the outer curve's corners (top L, top R, bottom L, bottom R)
    int mode;
} vseg_t;

static float outer_x(const vseg_t *s, int i, float y)
{
    int sg = i ? 1 : -1;
    const fillet_t *ct = &s->corner[i], *cb = &s->corner[2 + i];
    if (ct->on && y < ct->yo) return ct->fx + sg * rootf(ct->r * ct->r - (y - ct->fy) * (y - ct->fy));
    if (cb->on && y > cb->yo) return cb->fx + sg * rootf(cb->r * cb->r - (y - cb->fy) * (y - cb->fy));
    const bound_t *b = &s->b[i];
    if (s->capsule) {
        float yy = y < b->cy ? y - b->cy : y > b->ry ? y - b->ry : 0, q = b->rx * b->rx - yy * yy;
        return q > 0 ? b->cx + sg * sqrtf(q) : NAN;
    }
    return bound_x(b, sg, y);
}

// the dome's half-width at a line; past its centre (a small circle, a deep bend) a convex dome no longer narrows the shape
static inline float dome_dx(const vseg_t *s, float yr)
{
    if (!s->concave && yr > s->dy) return s->rd;
    return rootf(s->rd * s->rd - (yr - s->dy) * (yr - s->dy));
}

static bool vseg_rows(void *ctx, float sy, float *x0, float *x1)
{
    const vseg_t *s = ctx;
    float y = (sy - s->oy) / s->k;
    if (y < s->y0 || y >= s->y1) return false;
    float yr = s->mirror ? 2 * s->mirror - y : y, o[2], in[2] = { NAN, NAN };
    if (!s->concave && yr < s->e) return false;
    for (int i = 0; i < 2; i++) {
        int sg = i ? 1 : -1;
        const fillet_t *f = &s->fil[i];
        float v, d = f->on ? rootf(f->r * f->r - (yr - f->fy) * (yr - f->fy)) : 0;
        if (!f->on) {                                    // no fillet (a fold): the outer curve, the dome cuts it
            v = outer_x(s, i, y);
            if (s->rd > 0 && !s->concave) { float dx = s->bc + sg * dome_dx(s, yr); v = i ? fminf(v, dx) : fmaxf(v, dx); }
            else if (s->concave && yr < s->e) in[i] = s->bc + sg * dome_dx(s, yr);
        } else if (s->concave) {
            if (yr < f->fy - f->r) return false;
            v = yr < f->yo ? f->fx + sg * d : outer_x(s, i, y);
            if (yr < s->e) in[i] = yr >= f->yc ? s->bc + sg * dome_dx(s, yr) : f->fx - sg * d;
        } else {
            v = yr < f->yc && s->rd > 0 ? s->bc + sg * dome_dx(s, yr) : yr < f->yo ? f->fx + sg * d : outer_x(s, i, y);
        }
        if (isnan(v)) return false;
        o[i] = v;
    }
    float l = o[0] * s->k + s->ox, r = o[1] * s->k + s->ox;
    if (s->mode == ROWS_R) { l = fmaxf(l, s->seam); if (!isnan(in[1])) l = fmaxf(l, in[1] * s->k + s->ox); }
    else if (s->mode == ROWS_L) { r = fminf(r, s->seam); if (!isnan(in[0])) r = fminf(r, in[0] * s->k + s->ox); }
    *x0 = l; *x1 = r;
    return true;
}

/// A dome that bends s px over the width X, apex at e, region below: its circle.
static void vseg_cut(vseg_t *v, float X, float e, float s)
{
    v->e = e; v->concave = s < -0.25f; v->rd = v->dy = 0;
    if (fabsf(s) < 0.25f) return;
    v->rd = (X * X / 4 + s * s) / (2 * fabsf(s));
    v->dy = s > 0 ? e + v->rd : e - v->rd;
}

/// The fillets at the cut, of radius r, the outer curve as it is in the cut's coordinates (mirrored for a segment above it).
static void vseg_fillets_at(vseg_t *v, float r);
/// A segment too short for r (it needs two fillets side by side in its height) gets the largest that fits: never a sharp corner.
static void vseg_fillets(vseg_t *v, float r)
{
    for (int k = 0; k < 6; k++, r *= 0.75f) {
        vseg_fillets_at(v, r);
        if (v->fil[0].on && v->fil[1].on) return;
    }
}
static void vseg_fillets_at(vseg_t *v, float r)
{
    for (int i = 0; i < 2; i++) {
        bound_t b = v->b[i];
        int sg = i ? 1 : -1;
        if (v->capsule) {                                // the straight side, or the end circle nearest
            bound_t ln = { .line = true, .x = b.cx + sg * b.rx };
            float top = v->mirror ? 2 * v->mirror - b.ry : b.cy, bot = v->mirror ? 2 * v->mirror - b.cy : b.ry;
            fillet_t f = fillet_solve(&ln, sg, v->bc, v->e, v->dy, v->rd, v->concave, r);
            if (f.on && f.yo >= top && f.yo <= bot) { v->fil[i] = f; continue; }
            float c = fabsf(v->e - top) < fabsf(v->e - bot) ? top : bot;
            bound_t el = { .cx = b.cx, .cy = c, .rx = b.rx, .ry = b.rx };
            v->fil[i] = fillet_solve(&el, sg, v->bc, v->e, v->dy, v->rd, v->concave, r);
            continue;
        }
        if (v->mirror && !b.line) b.cy = 2 * v->mirror - b.cy;
        v->fil[i] = fillet_solve(&b, sg, v->bc, v->e, v->dy, v->rd, v->concave, r);
    }
}

static void vseg_fill(vseg_t *v, const fig_xf_t *f, fig_color_t c, float a)
{
    v->k = f->k; v->ox = C + f->tx - C * f->k; v->oy = C + f->ty - C * f->k;
    const float g[] = { v->y0, v->y1, v->bc, v->e, v->mirror, v->rd, v->dy, v->fil[0].r, v->fil[0].fy, v->fil[1].fy, v->b[0].rx, v->b[0].ry,
                        v->b[0].cy, v->b[1].x, v->k, v->ox, v->oy, c.r, c.g, c.b, a };
    gfx_op(0, gfx_px(v->y0 * v->k + v->oy), FIG_W, gfx_px(v->y1 * v->k + v->oy));
    gfx_hash_f(141, g, sizeof g / sizeof g[0]);
    if (gfx_op_skip()) return;
    float y0 = v->y0 * v->k + v->oy, y1 = v->y1 * v->k + v->oy;
    if (v->concave) {
        v->seam = gfx_ref(roundf(gfx_px(v->bc * v->k + v->ox)));   // (a whole panel pixel: gfx.h)
        v->mode = ROWS_L; shape_fill_rows(y0, y1, vseg_rows, v, c, a);
        v->mode = ROWS_R; shape_fill_rows(y0, y1, vseg_rows, v, c, a);
    } else { v->mode = ROWS_ALL; shape_fill_rows(y0, y1, vseg_rows, v, c, a); }
}

// ----- a horizontal segment: a capsule cut across -----

typedef struct {
    float k, ox, oy, top, bot, cy, R, xl, xr;       // the capsule
    float e, rd, du; bool concave;                  // the cut's apex and circle
    float r, v, fu, qv;                             // its fillets: radius, centre (fu, cy ± v), contact at cy ± qv
    bool rest;                                      // the part after the cut: x flipped about e
} hseg_t;

static void hseg_cut(hseg_t *h, float e, float s, float r)
{
    h->e = e; h->concave = s < -0.25f; h->rd = 0; h->du = 0; h->r = 0;
    float v = (h->bot - h->top) / 2 - r;
    bool flat = fabsf(s) < 0.25f;
    float X = h->bot - h->top;
    if (!flat) { h->rd = (X * X / 4 + s * s) / (2 * fabsf(s)); h->du = s > 0 ? e - h->rd : e + h->rd; }
    if (flat) { h->r = r; h->v = v; h->fu = e - r; h->qv = v; return; }
    float w = h->concave ? h->rd + r : h->rd - r, q = w * w - v * v;
    if (q <= 0) return;
    h->r = r; h->v = v;
    h->fu = h->concave ? h->du - sqrtf(q) : h->du + sqrtf(q);
    h->qv = v * h->rd / w;
}

static bool hseg_rows(void *ctx, float sy, float *x0, float *x1)
{
    const hseg_t *h = ctx;
    float y = (sy - h->oy) / h->k;
    if (y < h->top || y >= h->bot) return false;
    float dy = fabsf(y - h->cy), cap = rootf(h->R * h->R - dy * dy);
    float capL = h->xl + h->R - cap, capR = h->xr - h->R + cap, x;
    if (h->r > 0 && dy > h->qv) x = h->fu + rootf(h->r * h->r - (dy - h->v) * (dy - h->v));
    else if (h->rd > 0) x = h->concave ? h->du - rootf(h->rd * h->rd - dy * dy) : h->du + rootf(h->rd * h->rd - dy * dy);
    else x = h->e;
    float l = capL, r = capR;
    if (h->rest) l = fmaxf(capL, 2 * h->e - x); else r = fminf(capR, x);
    if (!(r > l)) return false;
    *x0 = l * h->k + h->ox; *x1 = r * h->k + h->ox;
    return true;
}

static void hseg_fill(hseg_t *h, const fig_xf_t *f, fig_color_t c, float a)
{
    h->k = f->k; h->ox = C + f->tx - C * f->k; h->oy = C + f->ty - C * f->k;
    const float g[] = { h->top, h->bot, h->xl, h->xr, h->e, h->rd, h->r, h->rest, h->k, h->ox, h->oy, c.r, c.g, c.b, a };
    gfx_op(gfx_px(h->xl * h->k + h->ox), gfx_px(h->top * h->k + h->oy), gfx_px(h->xr * h->k + h->ox), gfx_px(h->bot * h->k + h->oy));
    gfx_hash_f(142, g, sizeof g / sizeof g[0]);
    if (gfx_op_skip()) return;
    shape_fill_rows(h->top * h->k + h->oy, h->bot * h->k + h->oy, hseg_rows, h, c, a);
}

// ----- the pill's measures: slider.md's tables -----

typedef struct {
    float x, y, w, h;                 // the box
    float X, L, bc, cy;               // across, along, the middle of each
    float tmin, tmax;                 // the fill's root and the rest's end, along it
    float icT, icS, gap0, gap, ri, s0;
    bool big, bowl, half;
    const fig_text_style_t *role;
    float lo, hi;                     // the crest where the fill and the rest keep their least (at rest, values END…1 − END)
    float c0, c1;                     // the crest at value 0 and at 1: the fill gone, the rest gone
    float v0, v1;                     // the values at lo and hi
    float tip;                        // a half's shape starts this far from the box's top and bottom
} geo_t;

static geo_t geo_of(const fig_pill_t *p)
{
    geo_t g = { 0 };
    bool h = p->axis == FIG_PILL_H;
    switch (p->size) {
    case FIG_PILL_S: g.w = 64; g.h = 216; g.icS = 32; g.icT = 34; g.role = &FIG_TYPE_BODY_SMALL; if (h) { g.w = 236; g.h = 64; g.icT = 36; } break;
    case FIG_PILL_M: g.w = 104; g.h = 268; g.icS = 44; g.icT = 54; g.role = &FIG_TYPE_TITLE_MEDIUM; if (h) { g.w = 414; g.h = 104; g.icT = 56; } break;
    case FIG_PILL_L: g.w = 150; g.h = 300; g.icS = 56; g.icT = 76; g.role = &FIG_TYPE_TITLE_LARGE; break;
    case FIG_PILL_HALF_L: case FIG_PILL_HALF_R:
        g.w = 214; g.h = DISC; g.icS = 44; g.icT = 66; g.role = &FIG_TYPE_NUMERAL_EXTRA_SMALL; g.half = true; break;
    default: g.w = g.h = DISC; g.icS = 52; g.icT = 54; g.role = &FIG_TYPE_NUMERAL_SMALL; break;
    }
    g.x = p->x; g.y = p->y;
    if (p->size >= FIG_PILL_HALF_L) { g.y = g.x = DISC_TOP; if (g.half) g.x = (p->size == FIG_PILL_HALF_L ? C - 118 : C + 118) - g.w / 2; }
    if (p->value_role) g.role = p->value_role;
    g.X = h ? g.h : g.w; g.L = h ? g.w : g.h;
    g.bc = g.x + g.w / 2; g.cy = g.y + g.h / 2;
    g.big = g.X > 200;
    g.gap0 = g.big ? 16 : clampf(g.X * 0.085f, 6, 10);
    g.ri = g.half ? 40 : g.big ? 60 : clampf(g.X * 0.17f, 6, 18);
    g.s0 = g.half ? 6 : g.big ? 10 : g.X * 0.04f;
    if (p->size == FIG_PILL_L) g.s0 = 8;
    g.bowl = p->size == FIG_PILL_DISC && !p->floor;
    g.tmin = p->floor ? g.y + g.h - p->floor : 0;
    g.tmax = g.L;
    if (!p->icon) g.icS = 0;
    float nub = p->nub ? p->nub : p->icon ? g.icT + g.icS / 2 + 12 : fmaxf(g.X * 0.5f, 12);
    float nubHi = p->nub_hi ? p->nub_hi : g.half ? 96 : g.big ? 52 : fmaxf(g.X * 0.32f, 10);
    g.lo = g.tmin + nub; g.hi = g.tmax - nubHi - g.gap0;
    g.gap = g.gap0;
    g.tip = g.half ? HALF_TIP : 0;
    // one curve from "the fill gone" to "the rest gone": the last stretches are steeper, never a jump (slider.md)
    if (p->no_fold) { g.c0 = g.lo; g.c1 = g.hi; g.v0 = 0; g.v1 = 1; }
    else {
        g.c0 = g.tmin + g.tip - g.gap0; g.c1 = g.tmax - g.tip; g.v0 = END_V; g.v1 = 1 - END_V;
    }
    return g;
}

/// The crest at a value: straight between (0, c0), (v0, lo), (v1, hi), (1, c1).
static float crest_at(const geo_t *g, float v)
{
    v = clamp01(v);
    if (v < g->v0) return lerpf(g->c0, g->lo, v / g->v0);
    if (v > g->v1) return lerpf(g->hi, g->c1, (v - g->v1) / (1 - g->v1));
    return g->v1 > g->v0 ? lerpf(g->lo, g->hi, (v - g->v0) / (g->v1 - g->v0)) : g->lo;
}
/// The value at a crest.
static float value_of_crest(const geo_t *g, float c)
{
    if (c <= g->c0) return 0;
    if (c >= g->c1) return 1;
    if (c < g->lo) return g->v0 * (c - g->c0) / (g->lo - g->c0);
    if (c > g->hi) return g->v1 + (1 - g->v1) * (c - g->hi) / (g->c1 - g->hi);
    return g->v0 + (g->v1 - g->v0) * (c - g->lo) / (g->hi - g->lo);
}

static float crest_of(const fig_pill_t *p, const geo_t *g) { return crest_at(g, p->st.v.value); }

static inline float stop_near(const fig_pill_t *p, float v)
{
    if (!p->stops || p->n < 1) return v;
    float b = p->stops[0];
    for (int i = 1; i < p->n; i++) if (fabsf(p->stops[i] - v) < fabsf(b - v)) b = p->stops[i];
    return b;
}
static int stop_index(const fig_pill_t *p, float v)
{
    int b = 0;
    for (int i = 1; i < p->n; i++) if (fabsf(p->stops[i] - v) < fabsf(p->stops[b] - v)) b = i;
    return b;
}

typedef struct { fig_color_t fill, onFill, rest, onRest; } tones_t;
static tones_t tones_of(const fig_theme_t *th, int tone, bool tonal)
{
    switch (tone) {
    case FIG_PILL_TONE_INFO: return (tones_t){ th->info, th->onInfo, th->infoContainer, th->onInfoContainer };
    case FIG_PILL_TONE_WARNING: return (tones_t){ th->warning, th->onWarning, th->warningContainer, th->onWarningContainer };
    case FIG_PILL_TONE_SUCCESS: return (tones_t){ th->success, th->onSuccess, th->successContainer, th->onSuccessContainer };
    case FIG_PILL_TONE_NEUTRAL: return (tones_t){ th->primary, th->onPrimary, th->surfaceContainerHigh, th->onSurface };
    case FIG_PILL_TONE_QUIET: return (tones_t){ th->onSurfaceVariant, th->surfaceContainer, th->surfaceContainerHigh, th->onSurface };
    default: break;
    }
    return (tones_t){ tonal ? th->primaryContainer : th->primary, tonal ? th->onPrimaryContainer : th->onPrimary, th->pillRest, th->onPillRest };
}

static float ride_pad(const geo_t *g) { return g->big ? 26 : g->X > 90 ? 18 : 10; }
static void value_text(const fig_pill_t *p, float v, char *out, int n) { out[0] = 0; if (p->format) p->format(v, out, n); }
static float value_len(const fig_pill_t *p, const geo_t *g, const char *s)
{
    return p->axis == FIG_PILL_V ? fig_text_cap_height(g->role) * 1.07f : fig_text_width(g->role, s);
}
/// The value rides in the rest while the rest has room for it, else in the fill; ±14 px of hysteresis.
static bool want_side(const fig_pill_t *p, const geo_t *g, const char *s)
{
    if (!p->format || p->center_value) return false;
    float l = value_len(p, g, s), pad = ride_pad(g), top = g->tmax - (g->half ? 100 : g->big ? 70 : pad + l / 2);
    float c = crest_at(g, p->st.v.target), need = g->gap0 + pad + l / 2, room = top - c;
    if (c < g->lo) return true;
    return p->st.side.target > 0.5f ? room > need - 14 : room > need + 14;
}
static float rider_t(const fig_pill_t *p, const geo_t *g, float c, float gap, float restS, const char *s)
{
    if (p->center_value) return (g->tmin + c) / 2;
    float pad = ride_pad(g), l = value_len(p, g, s);
    float in = c - pad - l / 2, out = c + gap + pad + l / 2 + fabsf(restS) * 0.2f, t = lerpf(in, out, p->st.side.value);
    float hi = g->tmax - (g->half ? 100 : g->big ? 70 : pad + l / 2), lo = p->icon ? g->icT + g->icS / 2 + pad * 0.7f + l / 2 : g->tmin + pad;
    return clampf(t, lo, hi);
}

// ----- life -----

// touch gives the knob's light (rotary.c; design/os/leds.md, Components)
void fig__touch_begin(void *ctl);
void fig__touch_lit(void *ctl, float level, bool value, bool changing);

#define MOVING(k) fig_spring_moving(&t->k)

void fig_pill_init(fig_pill_t *p)
{
    fig_pill_state_t *t = &p->st;
    float v = p->value ? clamp01(*p->value) : 0;
    memset(t, 0, sizeof *t);
    t->f = FIG_XF_ID;
    fig_spring_init(&t->v, v, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.0005f);
    fig_spring_init(&t->ds, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.05f);
    fig_spring_init(&t->press, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.01f);
    fig_spring_init(&t->side, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.005f);
    geo_t g = geo_of(p);
    char s[16];
    value_text(p, stop_near(p, v), s, sizeof s);
    bool sd = want_side(p, &g, s);
    t->side.target = sd; fig_spring_snap(&t->side, sd ? 1 : 0);
    t->stop = p->stops ? stop_index(p, v) : -1;
    for (int i = 1; p->stops && i < p->n; i++)
        if (fabsf(crest_at(&g, p->stops[i]) - crest_at(&g, p->stops[i - 1])) < FIG_PILL_STOP_MIN - 0.01f)
            ESP_LOGE(TAG, "stops %d and %d are %.0f px apart: at least %.0f (a stop under the slop can't be aimed at)", i - 1, i,
                     fabsf(crest_at(&g, p->stops[i]) - crest_at(&g, p->stops[i - 1])), FIG_PILL_STOP_MIN);
}

// The knob (fig_hw.h; design/os/multi-size.md 3.5): one detent is one stop, or 1/20 of the range without stops; the
// value lands on that grid and springs there as a tap's does, `changed` called as a finished touch (done).
static bool pill_turn(void *ctl, int d)
{
    fig_pill_t *p = ctl;
    fig_pill_state_t *t = &p->st;
    if (t->dragging || !d) return false;
    float cur = t->v.target, v;
    if (p->stops && p->n > 0) {
        d = fig_rotary_for(d, p->n);                     // (a few stops: a click a stop, however fast)
        int i = stop_index(p, cur) + d;                  // from the nearest stop (the one the value shows)
        v = p->stops[i < 0 ? 0 : i >= p->n ? p->n - 1 : i];
    } else v = clamp01((roundf(cur * 20) + d) / 20);
    fig_rotary_level(v);
    if (fabsf(v - cur) < 1e-5f) return false;           // at its end
    fig_sfx(FIG_SFX_CLICK);
    fig_spring_kick(&t->ds, v > cur ? 300 : -300);
    fig_spring_to(&t->v, v);
    t->stop = p->stops ? stop_index(p, v) : -1;
    if (p->value) *p->value = v;
    if (p->changed) p->changed(v, true, p->ctx);
    return true;
}

void fig_pill_step(fig_pill_t *p, float dt)
{
    fig_pill_state_t *t = &p->st;
    fig_rotary_offer(p, pill_turn);
    if (!t->dragging && p->value && fabsf(*p->value - t->v.target) > 1e-4f) fig_spring_to(&t->v, clamp01(*p->value));
    geo_t g = geo_of(p);
    if (t->dragging && dt > 0) {                         // the edge bends with the finger's speed
        t->vel = lerpf(t->vel, (t->tnow - t->tlast) / dt, 0.4f);
        t->tlast = t->tnow;
        fig_spring_to(&t->ds, clampf(t->vel * 0.022f, -g.s0 * 0.9f - 6, g.big ? 34 : g.X * 0.14f));
    }
    fig_spring_step(&t->v, dt); fig_spring_step(&t->ds, dt); fig_spring_step(&t->press, dt);
    fig_spring_step(&t->side, dt);
    fig__touch_lit(p, clamp01(t->v.value), true, t->dragging || MOVING(v));   // a finger's change: the knob's light (rotary.c)
    if (!t->dragging && (t->v.value < -0.001f || t->v.value > 1.001f)) {   // the value never overshoots: that energy goes to the edge
        float o = t->v.value < 0 ? -t->v.value : t->v.value - 1, tg = t->v.target;
        fig_spring_kick(&t->ds, o * 60 * (t->v.value < 0 ? -1 : 1));
        fig_spring_snap(&t->v, clamp01(t->v.value));
        fig_spring_to(&t->v, tg);
    }
    char s[16];
    value_text(p, stop_near(p, clamp01(t->v.value)), s, sizeof s);
    fig_spring_to(&t->side, want_side(p, &g, s) ? 1 : 0);
    t->age += dt;
}

static bool local(const fig_pill_t *p, float x, float y, float *lx, float *ly)
{
    const fig_xf_t *f = &p->st.f;
    if (f->k <= 0) return false;
    *lx = C + (x - C - f->tx) / f->k; *ly = C + (y - C - f->ty) / f->k;
    return true;
}

bool fig_pill_hit(const fig_pill_t *p, float x, float y)
{
    geo_t g = geo_of(p);
    float lx, ly;
    if (!local(p, x, y, &lx, &ly)) return false;
    if (p->size >= FIG_PILL_HALF_L) {
        if (hypotf(lx - C, ly - C) > C) return false;
        if (p->size == FIG_PILL_HALF_L) return lx < C;
        if (p->size == FIG_PILL_HALF_R) return lx >= C;
        return true;
    }
    float padx = fmaxf(0, (96 - g.w) / 2), pady = fmaxf(0, (96 - g.h) / 2);
    return lx >= g.x - padx && lx < g.x + g.w + padx && ly >= g.y - pady && ly < g.y + g.h + pady;
}

void fig_pill_press(fig_pill_t *p, float x, float y, bool down)
{
    fig_pill_state_t *t = &p->st;
    if (down) t->down_in = fig_pill_hit(p, x, y);
    if (down && t->down_in) fig_rotary_focus(p);
    if (t->dragging) return;
    fig_spring_to(&t->press, down && t->down_in ? 1 : 0);
}

static float value_at(const fig_pill_t *p, const geo_t *g, float x, float y)
{
    float lx, ly, t;
    if (!local(p, x, y, &lx, &ly)) return 0;
    t = p->axis == FIG_PILL_V ? g->y + g->h - ly : lx - g->x;
    return value_of_crest(g, t);
}

static void set_value(fig_pill_t *p, float v, bool done)
{
    if (p->value) *p->value = v;
    if (p->changed) p->changed(v, done, p->ctx);
}

bool fig_pill_tap(fig_pill_t *p, float x, float y)
{
    fig_pill_state_t *t = &p->st;
    if (!fig_pill_hit(p, x, y)) return false;
    fig_spring_to(&t->press, 0);
    geo_t g = geo_of(p);
    bool screenful = p->size >= FIG_PILL_HALF_L && !p->tap_sets;
    if (screenful && t->age < 0.3f) return true;         // a stray touch as the page opens
    float at = value_at(p, &g, x, y), cur = t->v.target, v;
    if (!screenful) v = stop_near(p, at);
    else if (p->stops) {
        int i = stop_index(p, cur) + (at > cur ? 1 : -1);
        v = p->stops[i < 0 ? 0 : i >= p->n ? p->n - 1 : i];
    } else v = clamp01(cur + (at > cur ? 1 : -1) / 16.0f);
    if (v != cur) { fig_sfx(FIG_SFX_CLICK); fig_spring_kick(&t->ds, v > cur ? 300 : -300); fig__touch_begin(p); }
    fig_spring_to(&t->v, v);
    t->stop = p->stops ? stop_index(p, v) : -1;
    set_value(p, v, true);
    return true;
}

bool fig_pill_drag(fig_pill_t *p, int phase, int axis, float dx, float dy, float vel)
{
    fig_pill_state_t *t = &p->st;
    float d = p->axis == FIG_PILL_V ? -dy : dx;
    if (phase == FIG_DRAG_BEGIN) {
        if (axis != (p->axis == FIG_PILL_V ? 1 : 0) || !t->down_in) return false;
        t->dragging = true; t->v0 = t->v.value; t->t0 = d; t->tnow = t->tlast = d; t->vel = 0;   // from where the drag locks: the slop never shows as a jump
        fig__touch_begin(p);
        t->v.spec = FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL;
        fig_spring_to(&t->press, 1);
        return true;
    }
    if (!t->dragging) return false;
    geo_t g = geo_of(p);
    t->tnow = d;
    float v = value_of_crest(&g, crest_at(&g, t->v0) + d - t->t0);   // a pixel of finger is a pixel of edge, end to end
    if (phase == FIG_DRAG_MOVE) {
        if (p->stops) {                                  // the fill stays on the finger; the value steps under it
            int i = stop_index(p, v);
            if (i != t->stop) { t->stop = i; fig_sfx(FIG_SFX_CLICK); set_value(p, p->stops[i], false); }
        } else set_value(p, v, false);
        fig_spring_snap(&t->v, v);
        return true;
    }
    // released: the value on its spring, the bend's energy back on the default one
    float to = p->stops ? stop_near(p, t->v.value) : clamp01(t->v.value);
    t->dragging = false;
    t->v.spec = FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL;
    t->v.velocity = 0;
    fig_spring_to(&t->v, to); t->v.resting = false;
    t->ds.spec = FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL;
    t->ds.velocity = clampf(t->vel * 0.9f, -500, 500);
    fig_spring_to(&t->ds, 0); t->ds.resting = false;
    fig_spring_to(&t->press, 0);
    set_value(p, to, true);
    return true;
}

bool fig_pill_swipe_claim(const fig_pill_t *p, float x, float y) { return p->axis == FIG_PILL_H && fig_pill_hit(p, x, y); }

// ----- drawing -----

typedef struct { bool text; int icon; const char *s; float t, half; } ink_t;

static void ink_at(const fig_pill_t *p, const geo_t *g, const ink_t *k, const fig_xf_t *f, fig_color_t c, float a)
{
    bool v = p->axis == FIG_PILL_V;
    float x = v ? g->bc : g->x + k->t, y = v ? g->y + g->h - k->t : g->cy;
    if (g->half && !k->text) {                           // the icon on the chord's middle: low down the box's is by the glass
        float q = sqrtf(GLASS_R * GLASS_R - (y - C) * (y - C));
        x = p->size == FIG_PILL_HALF_L ? (C - 8 + C - q) / 2 : (C + 8 + C + q) / 2;
    }
    if (k->text) fig_text_mid(g->role, k->s, f, x, y, c, a);
    else fig_icon(f, k->icon, x, y, g->icS, c, a);
}

/// Each colour only inside its own segment: the two parts of an ink that an edge is passing.
static void ink_draw(const fig_pill_t *p, const geo_t *g, const ink_t *k, const fig_xf_t *f, float a, float c, float gap, fig_color_t fill, fig_color_t rest)
{
    float split = c + gap / 2;
    if (k->t + k->half <= split) { ink_at(p, g, k, f, fill, a); return; }
    if (k->t - k->half >= split) { ink_at(p, g, k, f, rest, a); return; }
    bool v = p->axis == FIG_PILL_V;
    // the split on the panel's pixels (even, as the frame clip takes them), so the two parts meet exactly there
    int cx0 = 0, cy0 = 0, cx1 = FIG_W, cy1 = FIG_H;
    bool had = gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1);
    int at = (int)roundf(gfx_px(v ? FIG_Y(f, g->y + g->h - split) : FIG_X(f, g->x + split))) & ~1;
    if (v) {                                             // the root is below
        if (at < cy1) { gfx__frame_clip_set_px(cx0, at > cy0 ? at : cy0, cx1, cy1); ink_at(p, g, k, f, fill, a); }
        if (at > cy0) { gfx__frame_clip_set_px(cx0, cy0, cx1, at < cy1 ? at : cy1); ink_at(p, g, k, f, rest, a); }
    } else {
        if (at > cx0) { gfx__frame_clip_set_px(cx0, cy0, at < cx1 ? at : cx1, cy1); ink_at(p, g, k, f, fill, a); }
        if (at < cx1) { gfx__frame_clip_set_px(at > cx0 ? at : cx0, cy0, cx1, cy1); ink_at(p, g, k, f, rest, a); }
    }
    if (had) gfx__frame_clip_set_px(cx0, cy0, cx1, cy1); else gfx_frame_clip_off();
}

/// cr: a half's corners where its line meets the glass (scaled by what the segment's height leaves).
static void vertical_outer(vseg_t *v, const fig_pill_t *p, const geo_t *g, bool bowl, float ry, float cr)
{
    memset(v->b, 0, sizeof v->b);
    v->bc = g->bc; v->capsule = false;
    memset(v->corner, 0, sizeof v->corner);
    if (p->size < FIG_PILL_HALF_L) {                     // S, M, L
        float r = g->w / 2;
        v->capsule = true;
        v->b[0] = v->b[1] = (bound_t){ .cx = g->bc, .cy = g->y + r, .rx = r, .ry = g->y + g->h - r };
    } else if (bowl) {                                   // EdgeButton's law: bottom on y 460
        float rx = fminf(sqrtf(ry * GLASS_R), GLASS_R);
        v->b[0] = v->b[1] = (bound_t){ .cx = C, .cy = 460 - ry, .rx = rx, .ry = ry };
    } else {
        v->b[0] = v->b[1] = (bound_t){ .cx = C, .cy = C, .rx = GLASS_R, .ry = GLASS_R };
        if (g->half) {                                   // the inner side is a line, rounded into the glass at each end
            int i = p->size == FIG_PILL_HALF_L ? 1 : 0, sg = i ? 1 : -1;
            float lx = C + (i ? -8.0f : 8.0f), r = cr, fx = lx - sg * r, q = rootf((GLASS_R - r) * (GLASS_R - r) - (fx - C) * (fx - C));
            v->b[i] = (bound_t){ .line = true, .x = lx };
            v->corner[i] = (fillet_t){ .on = true, .fx = fx, .fy = C - q, .r = r, .yo = C - q };
            v->corner[2 + i] = (fillet_t){ .on = true, .fx = fx, .fy = C + q, .r = r, .yo = C + q };
        }
    }
}

/// A half's dome spans the chord the glass leaves at y, so its apex is the middle of what shows: level and symmetric at
/// every height, however far the glass has cut the half. Returns the chord's width, sets v->bc; s scales with it.
static float half_chord(vseg_t *v, float y, float r)
{
    int line = v->b[0].line ? 0 : 1;
    y = clampf(y, DISC_TOP + HALF_TIP, 460 - HALF_TIP);
    float lx = v->b[line].x, q = rootf(GLASS_R * GLASS_R - (y - C) * (y - C)), gx = C + (line ? -q : q), w = fabsf(lx - gx);
    v->bc = (lx + gx) / 2;
    if (line ? v->bc > lx - r : v->bc < lx + r) v->bc = line ? lx - r : lx + r;   // the apex never past the line's corner
    return w;
}

/// The first and last rows of the outer shape (the tips of a half's corners; the box otherwise).
static void outer_rows(const vseg_t *v, const geo_t *g, float *a, float *b)
{
    *a = g->y; *b = g->y + g->h;
    for (int i = 0; i < 2; i++) {
        const fillet_t *t = &v->corner[i], *u = &v->corner[2 + i];
        if (t->on) { float k = GLASS_R / (GLASS_R - t->r); *a = C + (t->fy - C) * k; }
        if (u->on) { float k = GLASS_R / (GLASS_R - u->r); *b = C + (u->fy - C) * k; }
    }
}

// the segments, as the drawing and the shape check both see them; each returns its edge's y

static float rest_build(vseg_t *v, const fig_pill_t *p, const geo_t *g, float c, float gap, float restS, float rr)
{
    float e = g->y + g->h - c - gap, y0, y1, h = e - g->y;
    memset(v, 0, sizeof *v);
    vertical_outer(v, p, g, false, 0, fminf(40, fmaxf(1, (h - g->tip) * 0.4f)));
    outer_rows(v, g, &y0, &y1);
    if (g->half) { v->corner[2].on = v->corner[3].on = false; y1 = fminf(y1, e + 1); }   // the cut's own fillets are its lower corners
    v->mirror = e; v->y0 = y0;
    float w = g->half ? half_chord(v, e, rr) : g->X;
    vseg_cut(v, w, e, restS * w / g->X);
    v->y1 = fminf(y1, v->concave ? e + 40 : e + 0.01f);
    vseg_fillets(v, rr);
    return e;
}

static float fill_build(vseg_t *v, const fig_pill_t *p, const geo_t *g, float c, float H, float s, float r)
{
    float ry = H <= 192 ? fmaxf(30, (116 + (H - 92) * 1.42f) / 2) : lerpf(129, GLASS_R, smooth(192, 262, H));
    memset(v, 0, sizeof *v);
    float e = g->y + g->h - c, y0, y1;
    vertical_outer(v, p, g, g->bowl, ry, fminf(40, fmaxf(1, (H - g->tip) * 0.4f)));
    outer_rows(v, g, &y0, &y1);
    if (g->half) v->corner[0].on = v->corner[1].on = false;    // the cut's own fillets are its upper corners
    if (p->floor) {                                      // a straight root above the EdgeButton, 40 px corners
        for (int i = 0; i < 2; i++) {
            bound_t b = v->b[i]; int sg = i ? 1 : -1;
            b.cy = 2 * p->floor - b.cy;
            fillet_t q = fillet_solve(&b, sg, C, p->floor, 0, 0, false, 40);
            if (q.on) { q.fy = 2 * p->floor - q.fy; q.yo = 2 * p->floor - q.yo; q.yc = p->floor; v->corner[2 + i] = q; }
        }
        y1 = p->floor;
    }
    v->y0 = fmaxf(y0, s < -0.25f ? e - 60 : e); v->y1 = y1;
    float w = g->half ? half_chord(v, e, r) : g->X;
    vseg_cut(v, w, e, s * w / g->X);
    vseg_fillets(v, r);
    return e;
}

void fig_pill_draw(const fig_xf_t *f, float a, fig_pill_t *p)
{
    fig_pill_state_t *t = &p->st;
    t->f = *f;
    if (a <= 0.004f) return;
    const fig_theme_t *th = fig_theme();
    geo_t g = geo_of(p);
    const fig_screen_t *scr = fig_nav_current();
    if (p->size >= FIG_PILL_HALF_L && scr && scr->swipe == FIG_SWIPE_CONTENT && !t->told && !gfx_probing()) {
        t->told = true;
        ESP_LOGE(TAG, "a slider that fills the screen on \"%s\", a screen with FIG_SWIPE_CONTENT: a swipe right must stay back", scr->name);
    }
    tones_t tn = tones_of(th, p->tone, p->tonal);
    fig_color_t fillC = tn.fill, onFill = tn.onFill;
    float c = crest_of(p, &g), gap = g.gap0 * (1 - 0.25f * t->press.value), H = c - g.tmin;
    float bowlT = g.bowl ? smooth(112, 262, H) : 1, ri = g.bowl ? lerpf(40, 60, bowlT) : g.ri;
    float s = (g.bowl ? g.s0 * bowlT : g.s0) + t->ds.value, restS = (g.big ? 3 : g.s0 * 0.3f) - t->ds.value * 0.6f;
    float r = fminf(ri, fmaxf(1, (H - g.tip) * 0.4f)), rr = fminf(ri, fmaxf(1, (g.tmax - g.tip - c - gap) * 0.4f));
    bool fillOn = H - g.tip > 0.5f, restOn = c + gap < g.c1 - 0.5f;
    if (p->axis == FIG_PILL_V) {
        float bottom = g.y + g.h;
        vseg_t v = { 0 };
        if (restOn) {
            float e = rest_build(&v, p, &g, c, gap, restS, rr);
            vseg_fill(&v, f, tn.rest, a * clamp01((g.tmax - g.tip - c - gap) / CLOSE_PX));
            t->reach_hi = fmaxf(v.fil[0].on ? v.fil[0].yo - e : 0, v.fil[1].on ? v.fil[1].yo - e : 0);
        }
        if (fillOn) {
            float e = fill_build(&v, p, &g, c, H, s, r);
            vseg_fill(&v, f, fillC, a * (p->no_fold ? 1 : clamp01((H - g.tip) / CLOSE_PX)));
            t->reach_lo = fmaxf(v.fil[0].on ? v.fil[0].yo - e : 0, v.fil[1].on ? v.fil[1].yo - e : 0);
            if (g.bowl) fig__edge_drawn++;               // the bottom band's check: this is the bowl
        }
    } else {
        hseg_t h = { .top = g.y, .bot = g.y + g.h, .cy = g.cy, .R = g.h / 2, .xl = g.x, .xr = g.x + g.w };
        if (restOn) { hseg_cut(&h, g.x + c + gap, restS, rr); h.rest = true; hseg_fill(&h, f, tn.rest, a); }
        if (fillOn) { hseg_cut(&h, g.x + c, s, r); h.rest = false; hseg_fill(&h, f, fillC, a); }
    }
    char txt[16];
    float shown = p->stops ? stop_near(p, clamp01(t->v.value)) : clamp01(t->v.value);
    value_text(p, shown, txt, sizeof txt);
    if (p->icon) {
        ink_t k = { .icon = p->icon_off && stop_near(p, t->v.target) <= 0.002f ? p->icon_off : p->icon, .t = g.icT, .half = g.icS / 2 };
        ink_draw(p, &g, &k, f, a, c, gap, onFill, tn.onRest);
    }
    if (txt[0]) {
        ink_t k = { .text = true, .s = txt, .t = rider_t(p, &g, c, gap, restS, txt), .half = value_len(p, &g, txt) / 2 + 2 };
        ink_draw(p, &g, &k, f, a, c, gap, onFill, tn.onRest);
    }
}

bool fig_pill_moving_box(const fig_pill_t *p, int box[4])
{
    const fig_pill_state_t *t = &p->st;
    if (!t->dragging && !MOVING(v) && !MOVING(ds) && !MOVING(press) && !MOVING(side)) return false;
    geo_t g = geo_of(p);
    float c = crest_of(p, &g), s = fabsf(g.s0) + fabsf(t->ds.value), rs = fabsf(3 - t->ds.value * 0.6f);
    float ra = fmaxf(g.ri, t->reach_lo), rb = fmaxf(g.ri, t->reach_hi);
    float a = c - s - ra - 24, b = c + g.gap0 + fmaxf(s, rs) + rb + 24;
    char txt[16];
    value_text(p, p->stops ? stop_near(p, clamp01(t->v.value)) : clamp01(t->v.value), txt, sizeof txt);
    if (txt[0]) { float rt = rider_t(p, &g, c, g.gap0, 3, txt), l = value_len(p, &g, txt) / 2 + 14; a = fminf(a, rt - l); b = fmaxf(b, rt + l); }
    if ((g.bowl && c - g.tmin < 270) || c < g.icT + 80) a = 0;
    if (g.half && (c < g.lo || c > g.hi)) { a = 0; b = g.tmax; }   // a half closing changes all along its fillets
    if (a < g.tmin + 60) a = 0;                          // near an end the fillets shrink: the whole segment changes
    if (b > g.tmax - 60) b = g.tmax;
    float x0, y0, x1, y1;
    if (p->axis == FIG_PILL_V) { x0 = g.x - 2; x1 = g.x + g.w + 2; y0 = g.y + g.h - b; y1 = g.y + g.h - a; }
    else { y0 = g.y - 2; y1 = g.y + g.h + 2; x0 = g.x + a; x1 = g.x + b; }
    const fig_xf_t *f = &t->f;
    box[0] = (int)floorf(FIG_X(f, x0)); box[1] = (int)floorf(FIG_Y(f, y0));
    box[2] = (int)ceilf(FIG_X(f, x1)); box[3] = (int)ceilf(FIG_Y(f, y1));
    return true;
}

void fig_pill_level(const fig_xf_t *f, float a, float x, float y, float w, float h, float r, float level, fig_color_t c)
{
    if (level <= 0.004f) return;
    int top = (int)floorf(FIG_Y(f, y + h * (1 - clamp01(level)))), bot = (int)ceilf(FIG_Y(f, y + h));
    shape_clip(0, top, FIG_REF_W, bot);
    fig_rrect(f, x, y, w, h, r, c, a);
    shape_clip_reset();
}

// ----- the rim slider -----

static inline float ang_of(const fig_rim_slider_t *s, float v) { return lerpf(s->a0, s->a1, v); }
static inline float rad_of(float deg) { return (deg - 90) * PI_F / 180; }
/// The value at a point, unclamped: wrapped to the nearest turn round the arc's middle.
static float rim_at(const fig_rim_slider_t *s, float x, float y)
{
    const fig_xf_t *f = &s->st.f;
    float lx = C + (x - C - f->tx) / f->k, ly = C + (y - C - f->ty) / f->k;
    float d = atan2f(lx - C, C - ly) * 180 / PI_F, mid = (s->a0 + s->a1) / 2;
    while (d - mid > 180) d -= 360;
    while (d - mid < -180) d += 360;
    return (d - s->a0) / (s->a1 - s->a0);
}

void fig_rim_slider_init(fig_rim_slider_t *s)
{
    memset(&s->st, 0, sizeof s->st);
    s->st.f = FIG_XF_ID;
    fig_spring_init(&s->st.v, s->value ? clamp01(*s->value) : 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.0005f);
    fig_spring_init(&s->st.press, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.01f);
}
/// The knob: one detent 1/20 of the arc (the rim slider has no stops), as a tap sets it.
static bool rim_turn(void *ctl, int d)
{
    fig_rim_slider_t *s = ctl;
    if (s->st.dragging || !d) return false;
    d = fig_rotary_for(d, 20);                           // (20 steps: a click a step)
    float cur = s->st.v.target, v = clamp01((roundf(cur * 20) + d) / 20);
    fig_rotary_level(v);
    if (fabsf(v - cur) < 1e-5f) return false;
    fig_sfx(FIG_SFX_CLICK);
    fig_spring_to(&s->st.v, v);
    if (s->value) *s->value = v;
    if (s->changed) s->changed(v, true, s->ctx);
    return true;
}
void fig_rim_slider_step(fig_rim_slider_t *s, float dt)
{
    fig_rotary_offer(s, rim_turn);
    if (!s->st.dragging && s->value && fabsf(*s->value - s->st.v.target) > 1e-4f) fig_spring_to(&s->st.v, clamp01(*s->value));
    fig_spring_step(&s->st.v, dt); fig_spring_step(&s->st.press, dt);
    fig__touch_lit(s, clamp01(s->st.v.value), true, s->st.dragging || fig_spring_moving(&s->st.v));
}
void fig_rim_slider_draw(const fig_xf_t *f, float a, fig_rim_slider_t *s)
{
    const fig_theme_t *th = fig_theme();
    s->st.f = *f;
    float v = clamp01(s->st.v.value), an = ang_of(s, v), sg = s->a1 > s->a0 ? 1 : -1, gp = s->gap * (1 + 0.35f * s->st.press.value);
    float sweep = fabsf(s->a1 - s->a0), cx = FIG_X(f, C), cy = FIG_Y(f, C), R = s->r * f->k, w = s->width * f->k;
    tones_t tn = tones_of(th, s->tone, false);
    if (v > 0.012f + gp / sweep) fig_gfx_arc(cx, cy, R, w, rad_of(s->a0), rad_of(an - sg * gp), tn.fill, a);
    if (v < 0.988f - gp / sweep) fig_gfx_arc(cx, cy, R, w, rad_of(an + sg * gp), rad_of(s->a1), tn.rest, a);
    float t = rad_of(an);
    fig_circle(f, C + s->r * cosf(t), C + s->r * sinf(t), s->dot * (1 + 0.3f * s->st.press.value), tn.fill, a);
}
bool fig_rim_slider_hit(const fig_rim_slider_t *s, float x, float y)
{
    const fig_xf_t *f = &s->st.f;
    float d = hypotf(x - FIG_X(f, C), y - FIG_Y(f, C)) / f->k, v = rim_at(s, x, y);
    return d >= s->r - 60 && d <= C && v >= -0.03f && v <= 1.03f;
}
void fig_rim_slider_press(fig_rim_slider_t *s, float x, float y, bool down)
{
    if (down) { s->st.down_in = fig_rim_slider_hit(s, x, y); s->st.x0 = x; s->st.y0 = y; }
    if (down && s->st.down_in) fig_rotary_focus(s);
    if (!s->st.dragging) fig_spring_to(&s->st.press, down && s->st.down_in ? 1 : 0);
}
static void rim_set(fig_rim_slider_t *s, float v, bool done)
{
    if (s->value) *s->value = v;
    if (s->changed) s->changed(v, done, s->ctx);
}
bool fig_rim_slider_tap(fig_rim_slider_t *s, float x, float y)
{
    if (!fig_rim_slider_hit(s, x, y)) return false;
    float v = clamp01(rim_at(s, x, y));
    fig__touch_begin(s);
    fig_spring_to(&s->st.press, 0);
    fig_sfx(FIG_SFX_CLICK);
    fig_spring_to(&s->st.v, v);
    rim_set(s, v, true);
    return true;
}
bool fig_rim_slider_drag(fig_rim_slider_t *s, int phase, int axis, float dx, float dy, float vel)
{
    fig_rim_state_t *t = &s->st;
    if (phase == FIG_DRAG_BEGIN) {
        if (!t->down_in) return false;
        t->dragging = true; t->grab_v = t->v.value; t->grab_a = rim_at(s, t->x0, t->y0);
        fig__touch_begin(s);
        fig_spring_to(&t->press, 1);
    }
    if (!t->dragging) return false;
    float v = clamp01(t->grab_v + rim_at(s, t->x0 + dx, t->y0 + dy) - t->grab_a);
    if (phase == FIG_DRAG_END) {
        t->dragging = false;
        fig_spring_to(&t->press, 0);
        fig_spring_to(&t->v, v);
        rim_set(s, v, true);
        return true;
    }
    fig_spring_snap(&t->v, v);
    rim_set(s, v, false);
    return true;
}
bool fig_rim_slider_moving_box(const fig_rim_slider_t *s, int box[4])
{
    const fig_rim_state_t *t = &s->st;
    if (!t->dragging && !fig_spring_moving(&t->v) && !fig_spring_moving(&t->press)) return false;
    float th = rad_of(ang_of(s, clamp01(t->v.value))), px = C + s->r * cosf(th), py = C + s->r * sinf(th);
    float m = s->dot * 1.3f + s->width + (s->gap * 1.35f + 2) * s->r * PI_F / 180 + 4;
    box[0] = (int)(px - m); box[1] = (int)(py - m); box[2] = (int)(px + m) + 1; box[3] = (int)(py + m) + 1;
    return true;
}

// ----- the split card -----

static int16_t *splitRows;            // [2][FIG_H], PSRAM

void fig_split(const fig_xf_t *f, float a, const fig_split_t *s)
{
    if (a <= 0.004f) return;
    const fig_theme_t *th = fig_theme();
    if (!splitRows) splitRows = heap_caps_malloc(2 * FIG_H * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    vseg_t v = { 0 };
    v.bc = C;
    v.b[0] = v.b[1] = (bound_t){ .cx = C, .cy = C, .rx = GLASS_R, .ry = GLASS_R };
    if (s->from == FIG_SPLIT_TOP) { v.mirror = s->edge; v.y0 = DISC_TOP; v.y1 = s->edge + 0.01f; }
    else { v.y0 = s->edge; v.y1 = 460; }
    vseg_cut(&v, DISC, s->edge, 16);
    vseg_fillets(&v, 60);
    vseg_fill(&v, f, s->tone ? tones_of(th, s->tone, false).rest : th->surfaceContainer, a);
    if (!s->draw_card) return;
    if (!splitRows) { if (gfx_probing()) s->draw_card(f, a); return; }
    // the card's rows on the panel (panel px: shape_clip_rows clips spans), each asked of the shape at its reference y
    int y0 = (int)ceilf(gfx_px(v.y0 * v.k + v.oy)), y1 = (int)floorf(gfx_px(v.y1 * v.k + v.oy));
    y0 = y0 < 0 ? 0 : y0; y1 = y1 > FIG_H ? FIG_H : y1;
    v.mode = ROWS_ALL;
    for (int y = y0; y < y1; y++) {
        float l = 0, r = 0;
        vseg_rows(&v, gfx_ref(y + 0.5f), &l, &r);
        splitRows[y - y0] = (int16_t)ceilf(gfx_px(l)); splitRows[FIG_H + y - y0] = (int16_t)floorf(gfx_px(r));
    }
    shape_clip_rows(splitRows, splitRows + FIG_H, y0, y1);
    s->draw_card(f, a);
    shape_clip_reset();
}

// ----- the shape check (figos-host sys-test): every value of a slider draws two clean segments -----

/// A segment's rows: both fillets found, one contiguous run of rows, its width rising to one maximum and falling (no lump,
/// no stray row), and symmetric about its dome where both sides are the glass. 0: fine, else which rule.
static int vseg_clean(vseg_t *v)
{
    if (!v->fil[0].on || !v->fil[1].on) return 1;
    v->k = 1; v->ox = v->oy = 0; v->mode = ROWS_ALL;
    float last = -1; bool fell = false, ended = false, any = false;
    for (float y = v->y0 + 0.25f; y < v->y1; y += 0.5f) {
        float l, r;
        if (!vseg_rows(v, y, &l, &r) || !(r > l)) { if (any) ended = true; continue; }
        if (ended) return 2;                             // a stray row past a gap
        any = true;
        float w = r - l;
        if (fell && w > last + 0.6f) return 3;           // a lump
        if (w < last - 0.6f) fell = true;
        last = w;
        if (!v->b[0].line && !v->b[1].line && fabsf((l + r) / 2 - v->bc) > 0.6f) return 4;
    }
    return any ? 0 : 5;
}

int fig__pill_shape_check(const fig_pill_t *p, float value)
{
    fig_pill_t q = *p;
    q.value = NULL;
    geo_t g = geo_of(&q);
    q.st.v.value = q.st.v.target = value;
    q.st.ds.value = 0; q.st.press.value = 0;
    float c = crest_of(&q, &g), H = c - g.tmin, gap = g.gap0, bottom = g.y + g.h;
    float bowlT = g.bowl ? smooth(112, 262, H) : 1, ri = g.bowl ? lerpf(40, 60, bowlT) : g.ri;
    float s = g.bowl ? g.s0 * bowlT : g.s0, restS = g.big ? 3 : g.s0 * 0.3f;
    float r = fminf(ri, fmaxf(1, (H - g.tip) * 0.4f)), rr = fminf(ri, fmaxf(1, (g.tmax - g.tip - c - gap) * 0.4f));
    if (p->axis == FIG_PILL_H) return 0;                 // (a capsule cut straight: nothing the glass can spoil)
    if (value >= 1 && c + gap < g.c1 - 0.5f && !q.no_fold) return 31;   // at 1 not a pixel of rest
    if (value <= 0 && H - g.tip > 0.5f && !q.no_fold) return 32;        // at 0 not a pixel of fill
    if (c + gap < g.c1 - 2 && c + gap > g.tmin + g.tip + 1) {           // (out of that the rest is gone, or the whole shape)
        vseg_t v;
        rest_build(&v, &q, &g, c, gap, restS, rr);
        int bad = vseg_clean(&v);
        if (bad) return 10 + bad;
    }
    if (H - g.tip > 2) {
        vseg_t v;
        fill_build(&v, &q, &g, c, H, s, r);
        int bad = vseg_clean(&v);
        if (bad) return 20 + bad;
    }
    return 0;
}
