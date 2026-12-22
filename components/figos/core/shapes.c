// Fast antialiased shapes as spans (see shapes.h for the method). gfx.c's shape functions call these.
#include "fig_os.h"
#include "shapes.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define FAST_DATA DRAM_ATTR   // the few small tables read per edge pixel: internal RAM, not flash
#else
#define FAST_DATA
#endif

// ----- tables -----

// g(z) = 2 / (1 + √(1 + z)) in 1/32768, z from −0.75 in steps of 1/64 (258 entries, 516 bytes). With E = d² − r² and
// w = E / 2r, the distance to the rim is d − r = w · g(E / r²) exactly; the table interpolated is good to ~1e-5.
static const FAST_DATA uint16_t gtab[258] = {
    43691, 43247, 42825, 42422, 42037, 41668, 41314, 40973, 40646, 40330, 40025, 39730, 39445, 39169, 38902, 38642,
    38390, 38145, 37907, 37675, 37449, 37229, 37014, 36805, 36601, 36401, 36206, 36015, 35829, 35646, 35467, 35292,
    35121, 34953, 34788, 34626, 34467, 34312, 34159, 34009, 33861, 33717, 33574, 33434, 33297, 33161, 33028, 32897,
    32768, 32641, 32516, 32393, 32271, 32152, 32034, 31918, 31803, 31691, 31579, 31469, 31361, 31254, 31149, 31045,
    30942, 30840, 30740, 30641, 30544, 30447, 30352, 30258, 30165, 30073, 29982, 29892, 29803, 29715, 29629, 29543,
    29458, 29374, 29291, 29208, 29127, 29047, 28967, 28888, 28810, 28733, 28656, 28581, 28506, 28432, 28358, 28285,
    28213, 28142, 28071, 28001, 27932, 27863, 27795, 27727, 27660, 27594, 27528, 27463, 27399, 27335, 27271, 27208,
    27146, 27084, 27023, 26962, 26902, 26842, 26782, 26724, 26665, 26607, 26550, 26493, 26436, 26380, 26324, 26269,
    26214, 26160, 26106, 26052, 25999, 25946, 25894, 25842, 25790, 25739, 25688, 25638, 25588, 25538, 25488, 25439,
    25390, 25342, 25294, 25246, 25199, 25151, 25105, 25058, 25012, 24966, 24921, 24875, 24830, 24786, 24741, 24697,
    24653, 24610, 24566, 24523, 24481, 24438, 24396, 24354, 24312, 24271, 24230, 24189, 24148, 24108, 24068, 24028,
    23988, 23948, 23909, 23870, 23831, 23793, 23754, 23716, 23678, 23641, 23603, 23566, 23529, 23492, 23455, 23419,
    23383, 23346, 23311, 23275, 23239, 23204, 23169, 23134, 23100, 23065, 23031, 22996, 22962, 22929, 22895, 22862,
    22828, 22795, 22762, 22729, 22697, 22664, 22632, 22600, 22568, 22536, 22504, 22473, 22442, 22410, 22379, 22349,
    22318, 22287, 22257, 22226, 22196, 22166, 22136, 22107, 22077, 22048, 22018, 21989, 21960, 21931, 21902, 21874,
    21845, 21817, 21789, 21761, 21733, 21705, 21677, 21649, 21622, 21594, 21567, 21540, 21513, 21486, 21459, 21433,
    21406, 21380,
};

// The round panel: the first pixel of rows 0…232 that the disc of radius 233 round (233, 233) touches (the rest by
// symmetry: row 465 − y, and x1 = 466 − x0).
#if FIG_W == 466 && FIG_H == 466
#define ROUND_IN(y) round_in[(y) < 233 ? (y) : FIG_H - 1 - (y)]
static const uint8_t round_in[233] = {
    211, 202, 195, 190, 184, 180, 176, 172, 168, 165, 162, 159, 156, 153, 150, 148, 145, 143, 140, 138,
    136, 134, 132, 130, 128, 126, 124, 122, 120, 118, 116, 115, 113, 111, 110, 108, 107, 105, 103, 102,
    100, 99, 98, 96, 95, 94, 92, 91, 90, 88, 87, 86, 85, 83, 82, 81, 80, 79, 78, 76,
    75, 74, 73, 72, 71, 70, 69, 68, 67, 66, 65, 64, 63, 62, 61, 60, 59, 59, 58, 57,
    56, 55, 54, 53, 53, 52, 51, 50, 49, 49, 48, 47, 46, 46, 45, 44, 43, 43, 42, 41,
    40, 40, 39, 38, 38, 37, 37, 36, 35, 35, 34, 33, 33, 32, 32, 31, 30, 30, 29, 29,
    28, 28, 27, 27, 26, 26, 25, 25, 24, 24, 23, 23, 22, 22, 21, 21, 20, 20, 19, 19,
    18, 18, 18, 17, 17, 16, 16, 16, 15, 15, 14, 14, 14, 13, 13, 13, 12, 12, 12, 11,
    11, 11, 10, 10, 10, 9, 9, 9, 8, 8, 8, 8, 7, 7, 7, 7, 6, 6, 6, 6,
    5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2,
    2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};
#else
// another panel (multi-size.md): the same rule, floor(R − √(R² − (R − (y + 1))²)) with R = FIG_W / 2, made once
static uint8_t round_tab[FIG_H / 2 + 1];
static bool round_made;
static const uint8_t *round_in_tab(void)
{
    if (!round_made) {
        const float R = FIG_W / 2.0f;
        for (int y = 0; y <= FIG_H / 2; y++) { float d = R - (y + 1), q = R * R - d * d; round_tab[y] = (uint8_t)floorf(R - sqrtf(q > 0 ? q : 0)); }
        round_made = true;
    }
    return round_tab;
}
#define ROUND_IN(y) round_in_tab()[(y) < FIG_H / 2 ? (y) : FIG_H - 1 - (y)]
#endif

void shape_round_inset(int y, int *x0, int *x1)
{
    if ((unsigned)y >= FIG_H) { *x0 = *x1 = 0; return; }
    int i = ROUND_IN(y);
    *x0 = i; *x1 = FIG_W - i;
}

// ----- the frame's hash (gfx.h): every entry point hashes what it was asked to draw; in a probe it draws nothing -----

// (gfx_op before it: the box it can touch, for the frame's tiles)

#define PROBE(tag, ...) do { const float pv_[] = { __VA_ARGS__ }; gfx_hash_f(100 + (tag), pv_, (int)(sizeof pv_ / sizeof pv_[0])); \
                             if (gfx_op_skip()) return; } while (0)
#define PROBE_XY(tag, xy, n, ...) do { const float pv_[] = { __VA_ARGS__ }; gfx_hash_f(100 + (tag), pv_, (int)(sizeof pv_ / sizeof pv_[0])); \
                                       gfx_hash_f(150, (xy), 2 * ((n) > 0 ? (n) : 0)); if (gfx_op_skip()) return; } while (0)
static void op_xy(const float *xy, int n, float w)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; i++, xy += 2) {
        if (xy[0] < x0) x0 = xy[0];
        if (xy[0] > x1) x1 = xy[0];
        if (xy[1] < y0) y0 = xy[1];
        if (xy[1] > y1) y1 = xy[1];
    }
    gfx_op(x0 - w, y0 - w, x1 + w, y1 + w);
}
void shape_op_arc(float cx, float cy, float r, float w, float a0, float a1)
{
    if (a1 < a0) { float t = a0; a0 = a1; a1 = t; }
    float x0 = -r, y0 = -r, x1 = r, y1 = r;
    if (a1 - a0 < 6.28f) {                     // its ends, and the axes it sweeps past
        const float c0 = cosf(a0), c1 = cosf(a1), s0 = sinf(a0), s1 = sinf(a1), q = 1.5707963f;
        x0 = r * fminf(c0, c1); x1 = r * fmaxf(c0, c1); y0 = r * fminf(s0, s1); y1 = r * fmaxf(s0, s1);
        float k = ceilf(a0 / q);
        for (int i = 0; i < 4 && (k + i) * q <= a1; i++)
            switch ((int)(k + i) & 3) { case 0: x1 = r; break; case 1: y1 = r; break; case 2: x0 = -r; break; default: y0 = -r; }
    }
    gfx_op(cx + x0 - w / 2, cy + y0 - w / 2, cx + x1 + w / 2, cy + y1 + w / 2);
}
/// PROBE for an arc, by sectors of 15°: each hashes only the sweep inside it, so a ring whose end moves changes the tiles
/// round that end, not all of its box. True: nothing to draw.
static bool arc_skip(float cx, float cy, float r, float w, float a0, float a1, float cr, float cg, float cb, float ca)
{
    const float S15 = 0.26179939f;
    if (a1 < a0) { float t = a0; a0 = a1; a1 = t; }
    int k0 = 0, n = 1;
    if (r > 40 && a1 - a0 < 6.3f && fabsf(a0) < 1000) { k0 = (int)floorf(a0 / S15); n = (int)floorf(a1 / S15) - k0 + 1; }   // (else one box)
    bool skip = true;
    for (int i = 0; i < n; i++) {
        const float b0 = n > 1 ? fmaxf(a0, (k0 + i) * S15) : a0, b1 = n > 1 ? fminf(a1, (k0 + i + 1) * S15) : a1;
        shape_op_arc(cx, cy, r, w, b0, b1);
        const float v[] = { cx, cy, r, w, b0, b1, cr, cg, cb, ca };
        gfx_hash_f(105, v, 10);
        if (!gfx_op_skip()) skip = false;
    }
    return skip;
}
#define COLF(c, a) (c).r, (c).g, (c).b, (a)
#define COLC(c) (float)(c).r, (float)(c).g, (float)(c).b, (float)(c).a

// ----- drawing state -----

#define MAXIV 64   // spans a row of a stroke may write before they're merged

typedef struct {
    uint8_t r, g, b, a8;
    uint32_t aq;            // alpha × 255 × 256 (0…65280): edges multiply coverage by this before rounding once
} paint_t;

typedef struct {
    uint8_t *fb;
    int cx0, cy0, cx1, cy1; // clip, [x0, x1) × [y0, y1)
    bool round, touch;
    const int16_t *rx0, *rx1; // shape_clip_rows: each row's own [x0, x1), rows ry0…ry1 (NULL: off)
    int ry0, ry1;
    int bx0, by0, bx1, by1; // what the current shape drew
    uint32_t px;            // pixels written (for the benchmark)
    int niv;
    int16_t iv[MAXIV][2];   // a stroke row's spans in abuf
    uint8_t abuf[FIG_W];    // a stroke or polygon row's alpha (always zero between rows)
} ctx_t;

static ctx_t dctx = { .cx0 = 0, .cy0 = 0, .cx1 = FIG_W, .cy1 = FIG_H, .round = false, .touch = true };

static ctx_t *begin(void)
{
    ctx_t *c = &dctx;
    c->fb = gfx_rgb();
    c->bx0 = c->by0 = 1 << 20;
    c->bx1 = c->by1 = -(1 << 20);
    return c;
}

static void end(ctx_t *c)
{
    if (c->touch && c->bx0 < c->bx1) gfx_touch(c->bx0, c->by0, c->bx1, c->by1);
}

static int rq_x0, rq_y0, rq_x1 = FIG_W, rq_y1 = FIG_H;   // the clip asked for (shape_clip), before the frame clip
void shape__clip_apply(void)
{
    int x0 = rq_x0, y0 = rq_y0, x1 = rq_x1, y1 = rq_y1, f0, g0, f1, g1;
    if (gfx__frame_clip_px(&f0, &g0, &f1, &g1)) {        // a retained frame's (gfx.h): inside it too
        if (x0 < f0) x0 = f0;
        if (y0 < g0) y0 = g0;
        if (x1 > f1) x1 = f1;
        if (y1 > g1) y1 = g1;
    }
    dctx.cx0 = x0; dctx.cy0 = y0; dctx.cx1 = x1; dctx.cy1 = y1;
}
static void clip_px(int x0, int y0, int x1, int y1)
{
    rq_x0 = x0 < 0 ? 0 : x0; rq_y0 = y0 < 0 ? 0 : y0;
    rq_x1 = x1 > FIG_W ? FIG_W : x1; rq_y1 = y1 > FIG_H ? FIG_H : y1;
    shape__clip_apply();
}
void shape_clip(int x0, int y0, int x1, int y1)   // (reference px)
{
    { const float v[4] = { (float)x0, (float)y0, (float)x1, (float)y1 }; gfx_state(GFX_STATE_CLIP); gfx_hash_f(90, v, 4); gfx_state(-1); }
#if GFX_SCALED
    x0 = (int)floorf(gfx_px(x0)); y0 = (int)floorf(gfx_px(y0)); x1 = (int)ceilf(gfx_px(x1)); y1 = (int)ceilf(gfx_px(y1));
#endif
    clip_px(x0, y0, x1, y1);
}
void shape_clip_round(bool on) { const float v = on; gfx_state(GFX_STATE_ROUND); gfx_hash_f(91, &v, 1); gfx_state(-1); dctx.round = on; }
void shape_clip_reset(void)
{
    const float v = 1, w[4] = { 0, 0, FIG_W, FIG_H };
    gfx_state(GFX_STATE_ROUND); gfx_state(GFX_STATE_ROWS);       // (as a frame starts: 0)
    gfx_state(GFX_STATE_CLIP); gfx_hash_f(93, &v, 1); gfx_hash_f(90, w, 4); gfx_state(-1);
    clip_px(0, 0, FIG_W, FIG_H); dctx.round = false; dctx.rx0 = dctx.rx1 = NULL;
}
void shape_clip_rows(const int16_t *x0, const int16_t *x1, int y0, int y1)
{
    gfx_state(GFX_STATE_ROWS);
    { const float v[2] = { (float)y0, (float)y1 }; gfx_hash_f(92, v, 2); }
    if (x0 && x1 && y1 > y0) { gfx_hash_bytes(x0 + y0, (size_t)(y1 - y0) * 2); gfx_hash_bytes(x1 + y0, (size_t)(y1 - y0) * 2); }
    gfx_state(-1);
    dctx.rx0 = x0; dctx.rx1 = x1; dctx.ry0 = y0; dctx.ry1 = y1;
}

static paint_t paint_f(fig_color_t c, float a)
{
    uint32_t v = gfx_grey((uint32_t)shape_u8(c.r) << 16 | shape_u8(c.g) << 8 | shape_u8(c.b));
    paint_t p = { v >> 16, v >> 8, v, shape_u8(a), 0 };
    float q = a * 65280.0f + 0.5f;
    p.aq = a <= 0 ? 0 : a >= 1 ? 65280 : (uint32_t)q;
    return p;
}

static paint_t paint_c(shape_col c)
{
    uint32_t v = gfx_grey((uint32_t)c.r << 16 | c.g << 8 | c.b);
    return (paint_t){ v >> 16, v >> 8, v, c.a, (uint32_t)c.a << 8 };
}

// coverage (0…4096) × the paint's alpha → an 8-bit alpha, rounded once
static inline uint32_t alpha_of(const paint_t *p, uint32_t cov) { return (cov * p->aq + (1u << 19)) >> 20; }

// floor/ceil for floats in pixel range (clamped well past the screen), without libm calls
static inline int ifloor(float v)
{
    if (!(v > -1e6f)) v = -1e6f;
    if (v > 1e6f) v = 1e6f;
    int i = (int)v;
    return i - (v < (float)i);
}
static inline int iceil(float v)
{
    if (!(v > -1e6f)) v = -1e6f;
    if (v > 1e6f) v = 1e6f;
    int i = (int)v;
    return i + (v > (float)i);
}

static inline bool okf(float v) { return isfinite(v); }

// √x for a row's extent, without libm's sqrtf or a divide: the bit-trick reciprocal square root and three Newton
// steps (relative error ~1e-7, a few 1e-5 px across the screen)
static inline float fsqrt(float x)
{
    if (!(x > 0)) return 0;
    union { float f; uint32_t i; } u = { x };
    u.i = 0x5f375a86u - (u.i >> 1);
    float y = u.f, hx = 0.5f * x;
    y *= 1.5f - hx * y * y;
    y *= 1.5f - hx * y * y;
    y *= 1.5f - hx * y * y;
    return x * y;
}

// a row's span [x0, x1) clipped; false when nothing is left
static inline bool clipx(const ctx_t *c, int y, int *x0, int *x1)
{
    int a = *x0 > c->cx0 ? *x0 : c->cx0, b = *x1 < c->cx1 ? *x1 : c->cx1;
    if (c->round) {
        int i = ROUND_IN(y);
        if (a < i) a = i;
        if (b > FIG_W - i) b = FIG_W - i;
    }
    if (c->rx0) {
        if (y < c->ry0 || y >= c->ry1) return false;
        if (a < c->rx0[y - c->ry0]) a = c->rx0[y - c->ry0];
        if (b > c->rx1[y - c->ry0]) b = c->rx1[y - c->ry0];
    }
    *x0 = a; *x1 = b;
    return a < b;
}

static inline void mark(ctx_t *c, int y, int x0, int x1)
{
    if (x0 < c->bx0) c->bx0 = x0;
    if (x1 > c->bx1) c->bx1 = x1;
    if (y < c->by0) c->by0 = y;
    if (y + 1 > c->by1) c->by1 = y + 1;
    c->px += x1 - x0;
}

static inline uint8_t *at(const ctx_t *c, int x, int y) { return c->fb + (y * FIG_W + x) * 3; }

// ----- spans -----

// n pixels of one colour: a store, 12 bytes (4 pixels) as three 32-bit words once aligned
static void fill_rgb(uint8_t *p, int n, uint8_t r, uint8_t g, uint8_t b)
{
    const uint8_t col[3] = { r, g, b };
    int bytes = 3 * n, ph = 0;
    while (((uintptr_t)p & 3) && bytes) { *p++ = col[ph]; ph = ph == 2 ? 0 : ph + 1; bytes--; }
    if (bytes >= 12) {
        uint8_t pat[12];
        for (int i = 0, k = ph; i < 12; i++, k = k == 2 ? 0 : k + 1) pat[i] = col[k];
        uint32_t w0, w1, w2;
        memcpy(&w0, pat, 4); memcpy(&w1, pat + 4, 4); memcpy(&w2, pat + 8, 4);
        uint32_t *q = (uint32_t *)(void *)p;
        int k = bytes / 12;
        for (; k >= 4; k -= 4, q += 12) {
            q[0] = w0; q[1] = w1; q[2] = w2; q[3] = w0; q[4] = w1; q[5] = w2;
            q[6] = w0; q[7] = w1; q[8] = w2; q[9] = w0; q[10] = w1; q[11] = w2;
        }
        for (; k > 0; k--, q += 3) { q[0] = w0; q[1] = w1; q[2] = w2; }
        p = (uint8_t *)q;
        bytes %= 12;
    }
    while (bytes--) { *p++ = col[ph]; ph = ph == 2 ? 0 : ph + 1; }
}

// n pixels with one colour over them at alpha a (0 < a < 255). Over black (a list's dimmed rows, a screen fading in) that's
// one colour: 4 black pixels at a time are stored, not blended
static void blend_run(uint8_t *p, int n, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    uint32_t k = 255 - a, rba = (r | b << 16) * a + 0x800080, ga = g * a, t = (rba + (rba >> 8 & 0xFF00FF)) >> 8;
    const uint32_t over = gfx_grey((t & 0xFF) | shape_div255(ga) << 8 | (t & 0xFF0000));
    const uint32_t br = over & 0xFF, bg = over >> 8 & 0xFF, bb = over >> 16;
    const uint32_t w0 = br | bg << 8 | bb << 16 | br << 24, w1 = bg | bb << 8 | br << 16 | bg << 24, w2 = bb | br << 8 | bg << 16 | bb << 24;
    uint32_t was = 0, now = over;                                // the last pixel, before and after: most are like it
    while (n > 0) {
        int m = n;
        if (n >= 4) {
            if ((uintptr_t)p & 3) m = 1;                             // to a word's start
            else {
                uint32_t *q = (uint32_t *)(void *)p;
                for (; n >= 4 && !(q[0] | q[1] | q[2]); n -= 4, q += 3) { q[0] = w0; q[1] = w1; q[2] = w2; }
                p = (uint8_t *)q;
                m = n < 4 ? n : 4;
            }
        }
        for (n -= m; m > 0; m--, p += 3) {
            const uint32_t v = p[0] | p[1] << 8 | (uint32_t)p[2] << 16;
            if (v != was) {
                was = v;
                t = (v & 0xFF00FF) * k + rba;                       // red and blue in one: shape_div255 of each half
                now = gfx_grey(((t + (t >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF) | shape_div255(ga + p[1] * k) << 8);
            }
            p[0] = now; p[1] = now >> 8; p[2] = now >> 16;
        }
    }
}

// [x0, x1) of row y at alpha a (already clipped and marked)
static inline void run_a(ctx_t *c, int y, int x0, int x1, const paint_t *p, uint32_t a)
{
    if (a >= 255) fill_rgb(at(c, x0, y), x1 - x0, p->r, p->g, p->b);
    else if (a) blend_run(at(c, x0, y), x1 - x0, p->r, p->g, p->b, a);
}

// a span at a coverage that's the same all along it (4096 = inside)
static void span_cov(ctx_t *c, int y, int x0, int x1, const paint_t *p, uint32_t cov)
{
    if (!clipx(c, y, &x0, &x1)) return;
    uint32_t a = cov >= 4096 ? p->a8 : alpha_of(p, cov);
    if (!a) return;
    mark(c, y, x0, x1);
    run_a(c, y, x0, x1, p, a);
}

void shape_span(int y, int x0, int x1, shape_col col)
{
    if ((unsigned)y >= FIG_H || !col.a) return;
    gfx_op(x0, y, x1, y + 1);
    PROBE(20, y, x0, x1, COLC(col));
    ctx_t *c = begin();
    paint_t p = paint_c(col);
    if (y >= c->cy0 && y < c->cy1 && clipx(c, y, &x0, &x1)) { mark(c, y, x0, x1); run_a(c, y, x0, x1, &p, p.a8); }
    end(c);
}

void shape_span_over(int y, int x0, int x1, uint8_t pr, uint8_t pg, uint8_t pb, uint8_t a)
{
    if ((unsigned)y >= FIG_H) return;
    gfx_op(x0, y, x1, y + 1);
    PROBE(21, y, x0, x1, pr, pg, pb, a);
    ctx_t *c = begin();
    if (y >= c->cy0 && y < c->cy1 && clipx(c, y, &x0, &x1)) {
        mark(c, y, x0, x1);
        uint8_t *q = at(c, x0, y);
        if (a >= 255) fill_rgb(q, x1 - x0, pr, pg, pb);
        else for (int i = x0; i < x1; i++, q += 3) shape_over_px(q, pr, pg, pb, a);
    }
    end(c);
}

// ----- circles: E = sx·dx² + sy·dy² − m² (a circle: sx = sy = 1, m = r; an ellipse: m = min(rx, ry), sx = (m/rx)²)
// is d² − m² for the circle of radius m that the ellipse's coverage is measured against. The rim's coverage is
// ½ − (d − m), clamped. -----

typedef struct {
    float m, sx, sy, isx;   // isx = 1 / sx
    float O, I;             // E + m² below O: some coverage; at most I: inside
    int32_t K;              // 2³⁰ / m (m ≥ 1)
    int32_t mq, m2q;        // m in 16.16, m² in E's fixed point (m < 1: exact square root instead of the table)
    int sh;                 // E carries 16 + sh fraction bits (as many as its range on the rim leaves room for)
    float one;              // 2^(16 + sh)
    bool small, exact;      // exact: sx = 1, so stepping E along a row is exact
} circ_t;

static void circ_init(circ_t *k, float rx, float ry)
{
    float m = rx < ry ? rx : ry;
    k->m = m;
    k->exact = rx == ry;
    k->sx = k->exact ? 1 : (m / rx) * (m / rx);
    k->sy = k->exact ? 1 : (m / ry) * (m / ry);
    k->isx = k->exact ? 1 : (rx / m) * (rx / m);
    k->O = (m + 0.5f) * (m + 0.5f);
    k->I = m > 0.5f ? (m - 0.5f) * (m - 0.5f) : -1;
    k->small = !(m >= 1);
    k->K = k->small ? 0 : (int32_t)(1073741824.0f / m);
    // on the rim |E| ≤ m + ¼ and its step |dE| ≤ 2m + 2 (an ellipse's are scaled to its m too): keep
    // (m + 2) · 2^(16 + sh) under 2²⁹, so both fit in 32 bits with room to spare
    int sh = 8;
    while (sh > 0 && (m + 2) * (float)(1 << (16 + sh)) >= 536870912.0f) sh--;
    k->sh = sh;
    k->one = (float)(1 << (16 + sh));
    k->mq = (int32_t)(m * 65536);
    k->m2q = (int32_t)(m * m * k->one + 0.5f);
}

// The pixels of row py the circle round (cx, cy) covers at all, [*s0, *s1], and fully, [*f0, *f1] (empty: f0 > f1).
static bool circ_row(const circ_t *k, float cx, float cy, float py, int *s0, int *s1, int *f0, int *f1)
{
    float dy = py - cy, e = k->sy * dy * dy, rem = k->O - e;
    if (!(rem > 0)) return false;
    float h = fsqrt(rem * k->isx);
    *s0 = ifloor(cx - h - 0.5f) + 1;
    *s1 = iceil(cx + h - 0.5f) - 1;
    if (*s0 > *s1) return false;
    float ri = k->I - e;
    if (ri >= 0) {
        float hi = fsqrt(ri * k->isx);
        *f0 = iceil(cx - hi - 0.5f);
        *f1 = ifloor(cx + hi - 0.5f);
        if (*f0 < *s0) *f0 = *s0;
        if (*f1 > *s1) *f1 = *s1;
    } else { *f0 = *s1 + 1; *f1 = *s1; }
    return true;
}

static inline uint32_t isqrt32(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return r;
}

// coverage 0…4096 from E (16.16 px²)
static inline uint32_t cov_of(const circ_t *k, int32_t E)
{
    int32_t d;   // d − m, 16.16 px
    if (!k->small) {
        int32_t w = (int32_t)(((int64_t)(E >> k->sh) * k->K) >> 31); // E / 2m (16.16 is plenty here)
        if (w > 131072) w = 131072;
        else if (w < -131072) w = -131072;
        int32_t z = (int32_t)(((int64_t)w * k->K) >> 29) + 49152;   // E / m², from −0.75
        if (z < 0) z = 0;
        else if (z > 262143) z = 262143;
        int i = z >> 10, f = z & 1023;
        int32_t g = gtab[i] + (((gtab[i + 1] - gtab[i]) * f) >> 10);
        d = ((w >> 2) * g) >> 13;
    } else {
        int32_t d2 = E + k->m2q;                                    // d², 16 + sh fraction bits (sh = 8 here)
        if (d2 < 0) d2 = 0;
        else if (d2 > (4 << 24) - 1) d2 = (4 << 24) - 1;
        d = (int32_t)(isqrt32((uint32_t)d2 << (12 - k->sh)) << 2) - k->mq;
    }
    int32_t v = (32768 - d + 8) >> 4;
    return v < 0 ? 0 : v > 4096 ? 4096 : (uint32_t)v;
}

typedef struct { int32_t E, dE, dd; } cit_t;

static inline int32_t fxs(float v)   // v already scaled
{
    if (v > 2.0e9f) v = 2.0e9f;
    if (v < -2.0e9f) v = -2.0e9f;
    return (int32_t)(v + (v >= 0 ? 0.5f : -0.5f));
}

static inline int32_t fx16(float v)
{
    v *= 65536.0f;
    if (v > 2.0e9f) v = 2.0e9f;
    if (v < -2.0e9f) v = -2.0e9f;
    return (int32_t)(v + (v >= 0 ? 0.5f : -0.5f));
}

// E at pixel x of row py, and its steps along the row
static inline void cit_start(const circ_t *k, cit_t *it, float cx, float cy, float py, int x)
{
    float dx = x + 0.5f - cx, dy = py - cy;
    it->E = fxs((k->sx * dx * dx + k->sy * dy * dy - k->m * k->m) * k->one);
    it->dE = fxs(k->sx * (2 * dx + 1) * k->one);
    it->dd = fxs(2 * k->sx * k->one);
}

static inline uint32_t cit_next(const circ_t *k, cit_t *it)
{
    uint32_t v = cov_of(k, it->E);
    it->E += it->dE; it->dE += it->dd;
    return v;
}

// pixels [x0, x1) of row y on the circle's rim, blended
static void circ_aa(ctx_t *c, int y, float py, const circ_t *k, float cx, float cy, int x0, int x1, const paint_t *p)
{
    if (x0 >= x1 || !clipx(c, y, &x0, &x1)) return;
    mark(c, y, x0, x1);
    uint8_t *q = at(c, x0, y);
    cit_t it;
    for (int x = x0; x < x1;) {
        int n = x1 - x;
        if (!k->exact && n > 16) n = 16;    // an ellipse's steps aren't exact: start again every 16 pixels
        cit_start(k, &it, cx, cy, py, x);
        for (int i = 0; i < n; i++, q += 3) {
            uint32_t a = alpha_of(p, cit_next(k, &it));
            if (a >= 255) { q[0] = p->r; q[1] = p->g; q[2] = p->b; }
            else if (a) {
                uint32_t ka = 255 - a;
                q[0] = gfx_level(shape_div255(p->r * a + q[0] * ka));
                q[1] = gfx_level(shape_div255(p->g * a + q[1] * ka));
                q[2] = gfx_level(shape_div255(p->b * a + q[2] * ka));
            }
        }
        x += n;
    }
}

// the circle's row y, restricted to pixels [lo, hi]
static void circ_part(ctx_t *c, int y, float py, const circ_t *k, float cx, float cy, int lo, int hi, const paint_t *p)
{
    int s0, s1, f0, f1;
    if (!circ_row(k, cx, cy, py, &s0, &s1, &f0, &f1)) return;
    if (s0 < lo) s0 = lo;
    if (s1 > hi) s1 = hi;
    if (s0 > s1) return;
    if (f0 < s0) f0 = s0;
    if (f1 > s1) f1 = s1;
    if (f0 <= f1) {
        circ_aa(c, y, py, k, cx, cy, s0, f0, p);
        span_cov(c, y, f0, f1 + 1, p, 4096);
        circ_aa(c, y, py, k, cx, cy, f1 + 1, s1 + 1, p);
    } else circ_aa(c, y, py, k, cx, cy, s0, s1 + 1, p);
}

// ----- filled shapes -----

#define MAXR 8000.0f   // radii past this (16 000 px shapes) aren't drawn: E's fixed point has the room up to here
#define MAXW 2000.0f   // the same for a stroke's half width (its distance across is in 1/2²⁰ px)

static void ellipse(ctx_t *c, float cx, float cy, float rx, float ry, const paint_t *p)
{
    if (!(rx > 0) || !(ry > 0) || !okf(cx) || !okf(cy) || !(rx <= MAXR) || !(ry <= MAXR) || !p->aq) return;
    circ_t k;
    circ_init(&k, rx, ry);
    // gfx.c drew within cx ± (rx + 1), cy ± (ry + 1); a long thin ellipse's coverage ramp can reach past that
    int bx0 = ifloor(cx - rx - 1), bx1 = iceil(cx + rx + 1), by0 = ifloor(cy - ry - 1), by1 = iceil(cy + ry + 1);
    float hy = sqrtf(k.O / k.sy);
    int y0 = ifloor(cy - hy - 0.5f) + 1, y1 = iceil(cy + hy - 0.5f) - 1;
    if (y0 < by0) y0 = by0;
    if (y1 > by1) y1 = by1;
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1 - 1) y1 = c->cy1 - 1;
    for (int y = y0; y <= y1; y++) circ_part(c, y, y + 0.5f, &k, cx, cy, bx0, bx1, p);
}

static void rrect(ctx_t *c, float x, float y, float w, float h, float r, const paint_t *p)
{
    if (!okf(x) || !okf(y) || !okf(w) || !okf(h) || !okf(r) || !(w > 0) || !(h > 0) || !p->aq) return;
    float hm = 0.5f * (w < h ? w : h);
    if (r > hm) r = hm;
    if (!(r > 0)) r = 0;
    if (r > MAXR) r = MAXR;
    float cx = x + w / 2, cy = y + h / 2, hx = w / 2 - r, hy = h / 2 - r;
    // columns: some coverage [s0, s1], inside [f0, f1]; a straight edge's ramp is at most one pixel
    int s0 = ifloor(x), s1 = iceil(x + w) - 1, f0 = iceil(x), f1 = ifloor(x + w) - 1;
    if (s0 > s1) return;
    // the middle of a corner row (between the corners' centres)
    int m0 = iceil(cx - hx - 0.5f), m1 = ifloor(cx + hx - 0.5f);
    circ_t k;
    circ_init(&k, r, r);
    int y0 = ifloor(y), y1 = iceil(y + h) - 1;
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1 - 1) y1 = c->cy1 - 1;
    float hw1 = w / 2 + 0.5f;
    uint32_t cl = 4096, cr = 4096;   // coverage of the edge columns s0 and s1
    {
        float v = hw1 - fabsf(s0 + 0.5f - cx);
        cl = v <= 0 ? 0 : v >= 1 ? 4096 : (uint32_t)(v * 4096 + 0.5f);
        v = hw1 - fabsf(s1 + 0.5f - cx);
        cr = v <= 0 ? 0 : v >= 1 ? 4096 : (uint32_t)(v * 4096 + 0.5f);
    }
    for (int yy = y0; yy <= y1; yy++) {
        float py = yy + 0.5f, qy = fabsf(py - cy) - hy;
        if (qy <= 0) {
            // a straight row: min(column coverage, row coverage); the row's is 1 unless r < ½
            float v = r + 0.5f - qy;
            uint32_t cy8 = v >= 1 ? 4096 : (uint32_t)(v * 4096 + 0.5f);
            if (f0 <= f1) {
                if (s0 < f0) span_cov(c, yy, s0, f0, p, cl < cy8 ? cl : cy8);
                span_cov(c, yy, f0, f1 + 1, p, cy8);
                if (s1 > f1) span_cov(c, yy, f1 + 1, s1 + 1, p, cr < cy8 ? cr : cy8);
            } else {
                // narrower than a pixel or two: each column on its own
                for (int px = s0; px <= s1; px++) {
                    float u = hw1 - fabsf(px + 0.5f - cx);
                    uint32_t cc = u <= 0 ? 0 : u >= 1 ? 4096 : (uint32_t)(u * 4096 + 0.5f);
                    span_cov(c, yy, px, px + 1, p, cc < cy8 ? cc : cy8);
                }
            }
        } else {
            float v = r + 0.5f - qy;
            if (v <= 0) continue;
            uint32_t crow = v >= 1 ? 4096 : (uint32_t)(v * 4096 + 0.5f);
            float ccy = py < cy ? cy - hy : cy + hy;
            int a = m0 > s0 ? m0 : s0, b = m1 < s1 ? m1 : s1;
            if (a <= b) span_cov(c, yy, a, b + 1, p, crow);
            circ_part(c, yy, py, &k, cx - hx, ccy, s0, m0 - 1, p);   // m0 ≤ m1 + 1 always
            circ_part(c, yy, py, &k, cx + hx, ccy, m1 + 1, s1, p);
        }
    }
}

// ----- arcs and rings: per row, the outer and inner circles, the two caps and the sweep's two rays cut the row
// into at most 19 pieces; each is inside, outside or on an edge as a whole -----

#define TAU 6.28318531f

enum { OUT, EDGE, IN };
static inline int klass(int x, bool on, int s0, int s1, int f0, int f1)
{
    if (!on || x < s0 || x > s1) return OUT;
    return x >= f0 && x <= f1 ? IN : EDGE;
}

static void arc(ctx_t *c, float cx, float cy, float r, float w, float a0, float a1, const paint_t *p)
{
    if (!okf(cx) || !okf(cy) || !okf(a0) || !okf(a1) || !(w > 0) || !(r >= 0) || !(r + w / 2 <= MAXR) || !p->aq) return;
    if (a1 < a0) { float t = a0; a0 = a1; a1 = t; }
    bool full = a1 - a0 >= TAU;
    float hw = w / 2, ro = r + hw, ri = r - hw;
    bool wide = a1 - a0 > TAU / 2;
    circ_t ko, ki, kc;
    circ_init(&ko, ro, ro);
    bool has_in = ri > -0.5f;
    if (has_in) circ_init(&ki, ri, ri);
    circ_init(&kc, hw, hw);
    float d0x = cosf(a0), d0y = sinf(a0), d1x = cosf(a1), d1y = sinf(a1);
    float p0x = cx + r * d0x, p0y = cy + r * d0y, p1x = cx + r * d1x, p1y = cy + r * d1y;
    float i0 = fabsf(d0y) > 1e-7f ? d0x / d0y : 0, i1 = fabsf(d1y) > 1e-7f ? d1x / d1y : 0;
    float hy = ro + 0.5f;
    int y0 = ifloor(cy - hy - 0.5f) + 1, y1 = iceil(cy + hy - 0.5f) - 1;
    if (!full) {
        // only the rows the sweep and its caps reach (a scroll indicator's short arc is a few dozen rows of the
        // circle's 466): the ends at both radii and the caps, and the top or bottom of the circle if it sweeps past
        float ya = fminf(fminf(p0y, p1y) - hw, fminf(cy + ro * d0y, cy + ro * d1y));
        float yb = fmaxf(fmaxf(p0y, p1y) + hw, fmaxf(cy + ro * d0y, cy + ro * d1y));
        ya = fminf(ya, fminf(cy + ri * d0y, cy + ri * d1y));
        yb = fmaxf(yb, fmaxf(cy + ri * d0y, cy + ri * d1y));
        const float up = -TAU / 4, down = TAU / 4;
        if (up + TAU * ceilf((a0 - up) / TAU) <= a1) ya = cy - ro;
        if (down + TAU * ceilf((a0 - down) / TAU) <= a1) yb = cy + ro;
        int ty0 = ifloor(ya - 1.5f), ty1 = iceil(yb + 1.5f);
        if (ty0 > y0) y0 = ty0;
        if (ty1 < y1) y1 = ty1;
    }
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1 - 1) y1 = c->cy1 - 1;
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f, vy = py - cy;
        int os0, os1, of0, of1, is0 = 0, is1 = -1, if0 = 0, if1 = -1;
        int as0 = 0, as1 = -1, af0 = 0, af1 = -1, bs0 = 0, bs1 = -1, bf0 = 0, bf1 = -1;
        if (!circ_row(&ko, cx, cy, py, &os0, &os1, &of0, &of1)) continue;
        bool hi = has_in && circ_row(&ki, cx, cy, py, &is0, &is1, &if0, &if1);
        bool ha = false, hb = false;
        int cut[20], nc = 0;
        cut[nc++] = os0; cut[nc++] = of0; cut[nc++] = of1 + 1; cut[nc++] = os1 + 1;
        if (hi) { cut[nc++] = is0; cut[nc++] = if0; cut[nc++] = if1 + 1; cut[nc++] = is1 + 1; }
        if (!full) {
            ha = circ_row(&kc, p0x, p0y, py, &as0, &as1, &af0, &af1);
            hb = circ_row(&kc, p1x, p1y, py, &bs0, &bs1, &bf0, &bf1);
            if (ha) { cut[nc++] = as0; cut[nc++] = af0; cut[nc++] = af1 + 1; cut[nc++] = as1 + 1; }
            if (hb) { cut[nc++] = bs0; cut[nc++] = bf0; cut[nc++] = bf1 + 1; cut[nc++] = bs1 + 1; }
            // where the rays cross this row: the first pixel whose centre is past them
            if (fabsf(d0y) > 1e-7f) cut[nc++] = iceil(cx + vy * i0 - 0.5f);
            if (fabsf(d1y) > 1e-7f) cut[nc++] = iceil(cx + vy * i1 - 0.5f);
        }
        for (int i = 1; i < nc; i++) {                // sort (≤ 20) and keep them within the outer circle's row
            int v = cut[i], j = i - 1;
            while (j >= 0 && cut[j] > v) { cut[j + 1] = cut[j]; j--; }
            cut[j + 1] = v;
        }
        for (int i = 0; i + 1 < nc; i++) {
            int xa = cut[i] < os0 ? os0 : cut[i], xb = cut[i + 1] > os1 + 1 ? os1 + 1 : cut[i + 1];
            if (xa >= xb) continue;
            float px = xa + 0.5f, vx = px - cx;
            bool in_sweep = true;
            if (!full) {
                bool c0 = d0x * vy - d0y * vx >= 0, c1 = vx * d1y - vy * d1x >= 0;
                in_sweep = wide ? (c0 || c1) : (c0 && c1);
            }
            int ka = OUT, kb = OUT, ko_ = OUT, ki_ = OUT;
            if (in_sweep) {
                ko_ = klass(xa, true, os0, os1, of0, of1);
                ki_ = klass(xa, hi, is0, is1, if0, if1);
                if (ko_ == OUT || ki_ == IN) continue;
                if (ko_ == IN && ki_ == OUT) { span_cov(c, y, xa, xb, p, 4096); continue; }
            } else {
                ka = klass(xa, ha, as0, as1, af0, af1);
                kb = klass(xa, hb, bs0, bs1, bf0, bf1);
                if (ka == OUT && kb == OUT) continue;
                if (ka == IN || kb == IN) { span_cov(c, y, xa, xb, p, 4096); continue; }
            }
            if (!clipx(c, y, &xa, &xb)) continue;
            mark(c, y, xa, xb);
            cit_t io = { 0, 0, 0 }, ii = io, ia = io, ib = io;
            if (in_sweep) {
                if (ko_ == EDGE) cit_start(&ko, &io, cx, cy, py, xa);
                if (ki_ == EDGE) cit_start(&ki, &ii, cx, cy, py, xa);
            } else {
                if (ka == EDGE) cit_start(&kc, &ia, p0x, p0y, py, xa);
                if (kb == EDGE) cit_start(&kc, &ib, p1x, p1y, py, xa);
            }
            uint8_t *q = at(c, xa, y);
            for (int x = xa; x < xb; x++, q += 3) {
                uint32_t v;
                if (in_sweep) {
                    v = ko_ == EDGE ? cit_next(&ko, &io) : 4096;
                    if (ki_ == EDGE) { uint32_t u = 4096 - cit_next(&ki, &ii); if (u < v) v = u; }
                } else {
                    v = ka == EDGE ? cit_next(&kc, &ia) : 0;
                    if (kb == EDGE) { uint32_t u = cit_next(&kc, &ib); if (u > v) v = u; }
                }
                uint32_t a = alpha_of(p, v);
                if (a >= 255) { q[0] = p->r; q[1] = p->g; q[2] = p->b; }
                else if (a) {
                    uint32_t k = 255 - a;
                    q[0] = gfx_level(shape_div255(p->r * a + q[0] * k));
                    q[1] = gfx_level(shape_div255(p->g * a + q[1] * k));
                    q[2] = gfx_level(shape_div255(p->b * a + q[2] * k));
                }
            }
        }
    }
}

// ----- strokes: per row, each segment that reaches it adds its body (|distance across| is linear along the row)
// and its end caps (circles) into a row of alphas, keeping the largest; then the row is blended once, so joins
// don't double up -----

typedef struct {
    float ax, ay, bx, by;   // A and B − A
    float itx, il2;         // L² / bx: x per unit of t; 1 / L²
    float nx, ny, inx;      // unit normal, 1 / nx
    float ylo, yhi;
    bool deg, tflat, nflat; // zero length; t (or the distance across) doesn't change along a row
} seg_t;

// pixels whose centres are in [lo, hi] / in (lo, hi)
static inline void px_closed(float lo, float hi, int *a, int *b) { *a = iceil(lo - 0.5f); *b = ifloor(hi - 0.5f); }
static inline void px_open(float lo, float hi, int *a, int *b) { *a = ifloor(lo - 0.5f) + 1; *b = iceil(hi - 0.5f) - 1; }

static inline void put_iv(ctx_t *c, int a, int b)   // [a, b) written in abuf
{
    if (c->niv < MAXIV) { c->iv[c->niv][0] = a; c->iv[c->niv][1] = b; c->niv++; }
    else {   // full: fold into the last one (it covers everything between; abuf is zero in the gaps)
        if (a < c->iv[MAXIV - 1][0]) c->iv[MAXIV - 1][0] = a;
        if (b > c->iv[MAXIV - 1][1]) c->iv[MAXIV - 1][1] = b;
    }
}

static inline void amax(uint8_t *d, uint32_t v) { if (v > *d) *d = v; }

// a cap's pixels on this row, within [lo, hi]
static void cap_row(ctx_t *c, int y, float py, const circ_t *k, float cx, float cy, int lo, int hi, const paint_t *p)
{
    int s0, s1, f0, f1;
    if (!circ_row(k, cx, cy, py, &s0, &s1, &f0, &f1)) return;
    if (s0 < lo) s0 = lo;
    if (s1 > hi) s1 = hi;
    int b = s1 + 1;
    if (s0 >= b || !clipx(c, y, &s0, &b)) return;
    s1 = b - 1;
    put_iv(c, s0, b);
    if (f0 < s0) f0 = s0;
    if (f1 > s1) f1 = s1;
    cit_t it;
    int e = f0 <= f1 ? f0 : b;
    if (s0 < e) {
        cit_start(k, &it, cx, cy, py, s0);
        for (int x = s0; x < e; x++) amax(&c->abuf[x], alpha_of(p, cit_next(k, &it)));
    }
    if (f0 <= f1) {
        for (int x = f0; x <= f1; x++) amax(&c->abuf[x], p->a8);
        if (f1 + 1 < b) {
            cit_start(k, &it, cx, cy, py, f1 + 1);
            for (int x = f1 + 1; x < b; x++) amax(&c->abuf[x], alpha_of(p, cit_next(k, &it)));
        }
    }
}

static void flush_row(ctx_t *c, int y, const paint_t *p)
{
    int n = c->niv;
    if (!n) return;
    for (int i = 1; i < n; i++) {
        int16_t a = c->iv[i][0], b = c->iv[i][1];
        int j = i - 1;
        while (j >= 0 && c->iv[j][0] > a) { c->iv[j + 1][0] = c->iv[j][0]; c->iv[j + 1][1] = c->iv[j][1]; j--; }
        c->iv[j + 1][0] = a; c->iv[j + 1][1] = b;
    }
    int i = 0;
    while (i < n) {
        int a = c->iv[i][0], b = c->iv[i][1];
        for (i++; i < n && c->iv[i][0] <= b; i++) if (c->iv[i][1] > b) b = c->iv[i][1];
        mark(c, y, a, b);
        uint8_t *q = at(c, a, y), *ab = c->abuf;
        for (int x = a; x < b;) {
            uint32_t v = ab[x];
            if (v >= 255 || (v && v == p->a8)) {            // inside
                int e = x + 1;
                while (e < b && ab[e] == v) ab[e++] = 0;
                ab[x] = 0;
                if (v >= 255) fill_rgb(q, e - x, p->r, p->g, p->b);
                else blend_run(q, e - x, p->r, p->g, p->b, v);
                q += 3 * (e - x); x = e;
                continue;
            }
            if (v) {
                ab[x] = 0;
                uint32_t k = 255 - v;
                q[0] = gfx_level(shape_div255(p->r * v + q[0] * k));
                q[1] = gfx_level(shape_div255(p->g * v + q[1] * k));
                q[2] = gfx_level(shape_div255(p->b * v + q[2] * k));
            }
            x++; q += 3;
        }
    }
    c->niv = 0;
}

static void stroke(ctx_t *c, const float *xy, int n, float w, const paint_t *p)
{
    if (n < 2 || !(w > 0) || !(w <= 2 * MAXW) || !p->aq) return;
    for (int i = 0; i < 2 * n; i++) if (!okf(xy[i])) return;
    float hw = w / 2, rs = hw + 0.5f, rf = hw - 0.5f;
    seg_t local[32], *sg = n - 1 <= 32 ? local : malloc((n - 1) * sizeof(seg_t));
    if (!sg) return;
    float ylo = 1e9f, yhi = -1e9f;
    for (int i = 0; i < n - 1; i++) {
        seg_t *s = &sg[i];
        s->ax = xy[2 * i]; s->ay = xy[2 * i + 1];
        s->bx = xy[2 * i + 2] - s->ax; s->by = xy[2 * i + 3] - s->ay;
        float l2 = s->bx * s->bx + s->by * s->by;
        s->deg = !(l2 > 1e-12f);
        s->tflat = fabsf(s->bx) < 1e-6f;
        s->itx = s->tflat ? 0 : l2 / s->bx;
        s->il2 = s->deg ? 0 : 1 / l2;
        float il = s->deg ? 0 : 1 / sqrtf(l2);
        s->nx = -s->by * il; s->ny = s->bx * il;
        s->nflat = fabsf(s->nx) < 1e-6f;
        s->inx = s->nflat ? 0 : 1 / s->nx;
        float ya = s->ay, yb = s->ay + s->by;
        s->ylo = (ya < yb ? ya : yb) - rs; s->yhi = (ya > yb ? ya : yb) + rs;
        if (s->ylo < ylo) ylo = s->ylo;
        if (s->yhi > yhi) yhi = s->yhi;
    }
    circ_t k;
    circ_init(&k, hw, hw);
    int y0 = ifloor(ylo), y1 = iceil(yhi);
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1 - 1) y1 = c->cy1 - 1;
    const int BIG = 1 << 20;
    int32_t rsq = fx16(rs * 16);   // hw + ½ in 1/2²⁰ px
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f;
        c->niv = 0;
        for (int i = 0; i < n - 1; i++) {
            const seg_t *s = &sg[i];
            if (py <= s->ylo || py >= s->yhi) continue;
            float bxe = s->ax + s->bx, bye = s->ay + s->by;
            if (s->deg) { cap_row(c, y, py, &k, s->ax, s->ay, -BIG, BIG, p); continue; }
            float vy = py - s->ay;
            // the body: pixels with 0 ≤ t ≤ 1
            int z0, z1;
            bool a_left;                     // cap A is left of the body on this row
            if (!s->tflat) {
                float t0 = (vy * s->by - s->ax * s->bx) * s->il2;
                float pa = -t0 * s->itx, pb = (1 - t0) * s->itx;   // where t = 0 and t = 1
                a_left = pa <= pb;
                px_closed(a_left ? pa : pb, a_left ? pb : pa, &z0, &z1);
            } else {
                float t = vy * s->by * s->il2;
                a_left = true;
                if (t < 0) { cap_row(c, y, py, &k, s->ax, s->ay, -BIG, BIG, p); continue; }
                if (t > 1) { cap_row(c, y, py, &k, bxe, bye, -BIG, BIG, p); continue; }
                z0 = -BIG; z1 = BIG;
            }
            // caps on either side of the body
            if (a_left) {
                cap_row(c, y, py, &k, s->ax, s->ay, -BIG, z0 - 1, p);
                cap_row(c, y, py, &k, bxe, bye, z1 + 1, BIG, p);
            } else {
                cap_row(c, y, py, &k, bxe, bye, -BIG, z0 - 1, p);
                cap_row(c, y, py, &k, s->ax, s->ay, z1 + 1, BIG, p);
            }
            if (z0 > z1) continue;
            // the body's pixels: |distance across| < hw + ½ (some coverage), ≤ hw − ½ (inside)
            float pc = vy * s->ny - s->ax * s->nx;    // distance across at px = 0
            int b0, b1, i0 = 1, i1 = 0;
            if (!s->nflat) {
                float u = (-rs - pc) * s->inx, v = (rs - pc) * s->inx;
                px_open(u < v ? u : v, u < v ? v : u, &b0, &b1);
                if (rf > 0) {
                    u = (-rf - pc) * s->inx; v = (rf - pc) * s->inx;
                    px_closed(u < v ? u : v, u < v ? v : u, &i0, &i1);
                }
            } else {
                if (fabsf(pc) >= rs) continue;
                b0 = -BIG; b1 = BIG;
                if (fabsf(pc) <= rf) { i0 = -BIG; i1 = BIG; }
            }
            if (b0 < z0) b0 = z0;
            if (b1 > z1) b1 = z1;
            int be = b1 + 1;
            if (b0 >= be || !clipx(c, y, &b0, &be)) continue;
            b1 = be - 1;
            put_iv(c, b0, be);
            if (i0 < b0) i0 = b0;
            if (i1 > b1) i1 = b1;
            // distance across in 1/2²⁰ px, stepped along the row
            int32_t dq = fx16(((b0 + 0.5f) * s->nx + pc) * 16), st = fx16(s->nx * 16);
            uint8_t *ab = c->abuf;
            for (int x = b0; x <= b1; x++, dq += st) {
                if (x >= i0 && x <= i1) {          // inside: skip ahead
                    for (int j = x; j <= i1; j++) amax(&ab[j], p->a8);
                    dq += st * (i1 - x); x = i1;
                    continue;
                }
                int32_t v = (rsq - (dq < 0 ? -dq : dq)) >> 8;
                uint32_t cv = v < 0 ? 0 : v > 4096 ? 4096 : (uint32_t)v;
                amax(&ab[x], alpha_of(p, cv));
            }
        }
        flush_row(c, y, p);
    }
    if (sg != local) free(sg);
}

// ----- polygons: per row, 4 sample rows; each crosses the edges where gfx.c's test does (the same expression), so
// the samples inside are the same ones; counts per pixel go into abuf -----

static void poly(ctx_t *c, const float *xy, int n, const paint_t *p)
{
    if (n < 3 || !p->aq) return;
    float lo_x = 1e9f, lo_y = 1e9f, hi_x = -1e9f, hi_y = -1e9f;
    for (int i = 0; i < n; i++) {
        if (!okf(xy[2 * i]) || !okf(xy[2 * i + 1])) return;
        lo_x = fminf(lo_x, xy[2 * i]); hi_x = fmaxf(hi_x, xy[2 * i]);
        lo_y = fminf(lo_y, xy[2 * i + 1]); hi_y = fmaxf(hi_y, xy[2 * i + 1]);
    }
    int x0 = ifloor(lo_x), x1 = iceil(hi_x), y0 = ifloor(lo_y), y1 = iceil(hi_y);
    if (x0 < c->cx0) x0 = c->cx0;
    if (x1 > c->cx1 - 1) x1 = c->cx1 - 1;
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1 - 1) y1 = c->cy1 - 1;
    if (x0 > x1) return;
    uint8_t lut[17];
    for (int i = 0; i <= 16; i++) lut[i] = alpha_of(p, i * 256);
    float local[64], *xs = n <= 64 ? local : malloc(n * sizeof(float));
    if (!xs) return;
    uint8_t *ab = c->abuf;
    for (int y = y0; y <= y1; y++) {
        int rx0 = x0, rx1 = x1 + 1;
        if (!clipx(c, y, &rx0, &rx1)) continue;
        int lo = rx1, hi = rx0;         // what this row wrote
        for (int sy = 0; sy < 4; sy++) {
            float py = y + (sy + 0.5f) / 4;
            int m = 0;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                float xi = xy[2 * i], yi = xy[2 * i + 1], xj = xy[2 * j], yj = xy[2 * j + 1];
                if ((yi > py) != (yj > py)) {
                    float v = (xj - xi) * (py - yi) / (yj - yi) + xi;
                    int k = m++;
                    while (k > 0 && xs[k - 1] > v) { xs[k] = xs[k - 1]; k--; }
                    xs[k] = v;
                }
            }
            // samples (j + ½)/4 in [xs[0], xs[1]), [xs[2], xs[3]), …
            for (int k = 0; k + 1 < m; k += 2) {
                int j0 = iceil(4 * xs[k] - 0.5f), j1 = iceil(4 * xs[k + 1] - 0.5f);
                if (j0 < 4 * rx0) j0 = 4 * rx0;
                if (j1 > 4 * rx1) j1 = 4 * rx1;
                if (j0 >= j1) continue;
                int a = j0 >> 2, b = (j1 - 1) >> 2;
                if (a < lo) lo = a;
                if (b + 1 > hi) hi = b + 1;
                if (a == b) { ab[a] += j1 - j0; continue; }
                ab[a] += 4 - (j0 & 3);
                for (int x = a + 1; x < b; x++) ab[x] += 4;
                ab[b] += ((j1 - 1) & 3) + 1;
            }
        }
        if (lo >= hi) continue;
        mark(c, y, lo, hi);
        uint8_t *q = at(c, lo, y);
        for (int x = lo; x < hi;) {
            uint32_t v = ab[x];
            if (v == 16 && lut[16]) {                       // inside
                int e = x + 1;
                while (e < hi && ab[e] == 16) ab[e++] = 0;
                ab[x] = 0;
                if (lut[16] >= 255) fill_rgb(q, e - x, p->r, p->g, p->b);
                else blend_run(q, e - x, p->r, p->g, p->b, lut[16]);
                q += 3 * (e - x); x = e;
                continue;
            }
            if (v) {
                ab[x] = 0;
                uint32_t a = lut[v], k = 255 - a;
                if (a) {
                    q[0] = gfx_level(shape_div255(p->r * a + q[0] * k));
                    q[1] = gfx_level(shape_div255(p->g * a + q[1] * k));
                    q[2] = gfx_level(shape_div255(p->b * a + q[2] * k));
                }
            }
            x++; q += 3;
        }
    }
    if (xs != local) free(xs);
}

static void rect(ctx_t *c, int x, int y, int w, int h, const paint_t *p)
{
    int x1 = x + w, y1 = y + h;
    if (y < c->cy0) y = c->cy0;
    if (y1 > c->cy1) y1 = c->cy1;
    if (!p->a8) return;
    for (int j = y; j < y1; j++) {
        int a = x, b = x1;
        if (!clipx(c, j, &a, &b)) continue;
        mark(c, j, a, b);
        run_a(c, j, a, b, p, p->a8);
    }
}

// ----- public -----

void shape_fill_rect(int x, int y, int w, int h, shape_col col) { gfx_op(x, y, x + w, y + h); PROBE(1, x, y, w, h, COLC(col)); ctx_t *c = begin(); paint_t p = paint_c(col); rect(c, x, y, w, h, &p); end(c); }
void shape_fill_rrect(float x, float y, float w, float h, float r, shape_col col) { gfx_op(x, y, x + w, y + h); PROBE(2, x, y, w, h, r, COLC(col)); ctx_t *c = begin(); paint_t p = paint_c(col); rrect(c, x, y, w, h, r, &p); end(c); }
void shape_fill_circle(float cx, float cy, float r, shape_col col) { gfx_op(cx - r, cy - r, cx + r, cy + r); PROBE(3, cx, cy, r, COLC(col)); ctx_t *c = begin(); paint_t p = paint_c(col); ellipse(c, cx, cy, r, r, &p); end(c); }
void shape_fill_ellipse(float cx, float cy, float rx, float ry, shape_col col) { gfx_op(cx - rx, cy - ry, cx + rx, cy + ry); PROBE(4, cx, cy, rx, ry, COLC(col)); ctx_t *c = begin(); paint_t p = paint_c(col); ellipse(c, cx, cy, rx, ry, &p); end(c); }
void shape_arc(float cx, float cy, float r, float w, float a0, float a1, shape_col col) { if (arc_skip(cx, cy, r, w, a0, a1, COLC(col))) return; ctx_t *c = begin(); paint_t p = paint_c(col); arc(c, cx, cy, r, w, a0, a1, &p); end(c); }
void shape_ring(float cx, float cy, float r, float w, shape_col col) { shape_arc(cx, cy, r, w, 0, TAU, col); }
void shape_stroke(const float *xy, int n, float w, shape_col col) { op_xy(xy, n, w); PROBE_XY(6, xy, n, (float)n, w, COLC(col)); ctx_t *c = begin(); paint_t p = paint_c(col); stroke(c, xy, n, w, &p); end(c); }
void shape_fill_poly(const float *xy, int n, shape_col col) { op_xy(xy, n, 0); PROBE_XY(7, xy, n, (float)n, COLC(col)); ctx_t *c = begin(); paint_t p = paint_c(col); poly(c, xy, n, &p); end(c); }

void shapes_fill_rect_f(int x, int y, int w, int h, fig_color_t col, float a) { gfx_op(x, y, x + w, y + h); PROBE(11, x, y, w, h, COLF(col, a)); ctx_t *c = begin(); paint_t p = paint_f(col, a); rect(c, x, y, w, h, &p); end(c); }
void shapes_fill_rrect_f(float x, float y, float w, float h, float r, fig_color_t col, float a) { gfx_op(x, y, x + w, y + h); PROBE(12, x, y, w, h, r, COLF(col, a)); ctx_t *c = begin(); paint_t p = paint_f(col, a); rrect(c, x, y, w, h, r, &p); end(c); }
void shapes_fill_ellipse_f(float cx, float cy, float rx, float ry, fig_color_t col, float a) { gfx_op(cx - rx, cy - ry, cx + rx, cy + ry); PROBE(14, cx, cy, rx, ry, COLF(col, a)); ctx_t *c = begin(); paint_t p = paint_f(col, a); ellipse(c, cx, cy, rx, ry, &p); end(c); }
void shapes_arc_f(float cx, float cy, float r, float w, float a0, float a1, fig_color_t col, float a) { if (arc_skip(cx, cy, r, w, a0, a1, COLF(col, a))) return; ctx_t *c = begin(); paint_t p = paint_f(col, a); arc(c, cx, cy, r, w, a0, a1, &p); end(c); }
void shapes_stroke_f(const float *xy, int n, float w, fig_color_t col, float a) { op_xy(xy, n, w); PROBE_XY(16, xy, n, (float)n, w, COLF(col, a)); ctx_t *c = begin(); paint_t p = paint_f(col, a); stroke(c, xy, n, w, &p); end(c); }
void shapes_fill_poly_f(const float *xy, int n, fig_color_t col, float a) { op_xy(xy, n, 0); PROBE_XY(17, xy, n, (float)n, COLF(col, a)); ctx_t *c = begin(); paint_t p = paint_f(col, a); poly(c, xy, n, &p); end(c); }

// ----- on the board: timings, new against gfx.c's old float versions (shapes_ref.c), into a scratch frame -----

#ifdef ESP_PLATFORM
#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "shapes_ref.h"

typedef struct { const char *name; int kind; float v[7]; float a; } bcase_t;
enum { B_RRECT, B_CIRCLE, B_ELLIPSE, B_ARC, B_LINE, B_POLY31, B_TUBE, B_QUAD, B_STAR, B_RECT };

static void bench_xy(int kind, const float *v, float *xy, int *n)
{
    if (kind == B_POLY31) { *n = 31; for (int i = 0; i < 31; i++) { xy[2 * i] = 180 + i * 3.4f; xy[2 * i + 1] = 260 + 12 * sinf(i * 0.6f); } }
    else if (kind == B_TUBE) { *n = 9; for (int i = 0; i < 9; i++) { xy[2 * i] = 130 + i * 25; xy[2 * i + 1] = 240 + 30 * sinf(i * 0.8f); } }
    else if (kind == B_QUAD) {
        *n = 13;
        for (int i = 0; i <= 12; i++) {
            float t = i / 12.0f, u = 1 - t;
            xy[2 * i] = u * u * v[0] + 2 * u * t * v[2] + t * t * v[4];
            xy[2 * i + 1] = u * u * v[1] + 2 * u * t * v[3] + t * t * v[5];
        }
    } else if (kind == B_STAR) {
        *n = 10;
        for (int i = 0; i < 10; i++) { float t = i * 0.6283f, r = i & 1 ? v[0] * 0.45f : v[0]; xy[2 * i] = 233 + r * cosf(t); xy[2 * i + 1] = 233 + r * sinf(t); }
    }
}

static void bench_new(ctx_t *c, const bcase_t *b, const paint_t *p)
{
    float xy[64]; int n = 0;
    const float *v = b->v;
    switch (b->kind) {
    case B_RRECT: rrect(c, v[0], v[1], v[2], v[3], v[4], p); break;
    case B_CIRCLE: ellipse(c, v[0], v[1], v[2], v[2], p); break;
    case B_ELLIPSE: ellipse(c, v[0], v[1], v[2], v[3], p); break;
    case B_ARC: arc(c, v[0], v[1], v[2], v[3], v[4], v[5], p); break;
    case B_LINE: { float l[4] = { v[0], v[1], v[2], v[3] }; stroke(c, l, 2, v[4], p); break; }
    case B_POLY31: case B_TUBE: bench_xy(b->kind, v, xy, &n); stroke(c, xy, n, v[0], p); break;
    case B_QUAD: bench_xy(b->kind, v, xy, &n); stroke(c, xy, n, v[6], p); break;
    case B_STAR: bench_xy(b->kind, v, xy, &n); poly(c, xy, n, p); break;
    case B_RECT: rect(c, (int)v[0], (int)v[1], (int)v[2], (int)v[3], p); break;
    }
}

static void bench_ref(const bcase_t *b, fig_color_t col)
{
    float xy[64]; int n = 0;
    const float *v = b->v;
    switch (b->kind) {
    case B_RRECT: ref_fill_rrect(v[0], v[1], v[2], v[3], v[4], col, b->a); break;
    case B_CIRCLE: ref_fill_circle(v[0], v[1], v[2], col, b->a); break;
    case B_ELLIPSE: ref_fill_ellipse(v[0], v[1], v[2], v[3], col, b->a); break;
    case B_ARC: ref_arc(v[0], v[1], v[2], v[3], v[4], v[5], col, b->a); break;
    case B_LINE: ref_line(v[0], v[1], v[2], v[3], v[4], col, b->a); break;
    case B_POLY31: case B_TUBE: bench_xy(b->kind, v, xy, &n); ref_polyline(xy, n, v[0], col, b->a); break;
    case B_QUAD: ref_quad(v[0], v[1], v[2], v[3], v[4], v[5], v[6], col, b->a); break;
    case B_STAR: bench_xy(b->kind, v, xy, &n); ref_fill_poly(xy, n, col, b->a); break;
    case B_RECT: ref_fill_rect((int)v[0], (int)v[1], (int)v[2], (int)v[3], col, b->a); break;
    }
}

void shapes_bench(void)
{
    static const bcase_t cases[] = {
        { "card rrect 380x104 r52", B_RRECT, { 43, 180, 380, 104, 52 }, 1 },
        { "card rrect a0.6", B_RRECT, { 43, 180, 380, 104, 52 }, 0.6f },
        { "small rrect 60x40 r16", B_RRECT, { 200.3f, 200.6f, 60, 40, 16 }, 1 },
        { "bar rrect 272x6 r3", B_RRECT, { 97, 300, 272, 6, 3 }, 1 },
        { "circle r25", B_CIRCLE, { 233.3f, 233.7f, 25 }, 1 },
        { "circle r100", B_CIRCLE, { 233.3f, 233.7f, 100 }, 1 },
        { "circle r100 a0.5", B_CIRCLE, { 233.3f, 233.7f, 100 }, 0.5f },
        { "eye ellipse 9x14", B_ELLIPSE, { 200.4f, 150.2f, 9, 14 }, 1 },
        { "ellipse 120x60", B_ELLIPSE, { 233, 233, 120, 60 }, 1 },
        { "progress arc r226 w8 270deg", B_ARC, { 233, 233, 226, 8, -1.5708f, 3.1416f }, 1 },
        { "ring r226 w8", B_ARC, { 233, 233, 226, 8, 0, 6.2832f }, 1 },
        { "hold arc r200 w16 120deg", B_ARC, { 233, 233, 200, 16, 0.5236f, 2.618f }, 1 },
        { "scroll arc r222 w8 25deg", B_ARC, { 233, 233, 222, 8, -0.22f, 0.22f }, 1 },
        { "line w3.5", B_LINE, { 60.5f, 390.5f, 77.8f, 407.8f, 3.5f }, 1 },
        { "line w50", B_LINE, { 150, 150, 300, 330, 50 }, 1 },
        { "hairline w1", B_LINE, { 20, 100, 440, 160, 1 }, 1 },
        { "polyline 31pt w2.7", B_POLY31, { 2.7f }, 1 },
        { "polyline 9pt w50", B_TUBE, { 50 }, 1 },
        { "quad w3.6", B_QUAD, { 190, 200, 210, 185, 230, 200, 3.6f }, 1 },
        { "star poly r20", B_STAR, { 20 }, 1 },
        { "star poly r130", B_STAR, { 130 }, 1 },
        { "rect 200x100", B_RECT, { 100, 100, 200, 100 }, 1 },
    };
    uint8_t *buf = heap_caps_calloc(FIG_W * FIG_H, 3, MALLOC_CAP_SPIRAM);
    ctx_t *c = heap_caps_calloc(1, sizeof(ctx_t), MALLOC_CAP_8BIT);
    if (!buf || !c) { printf("@BENCH no memory\n"); heap_caps_free(buf); heap_caps_free(c); return; }
    c->fb = buf; c->cx1 = FIG_W; c->cy1 = FIG_H; c->touch = false;
    uint8_t *saved_ref = ref_fb;
    ref_fb = buf;
    fig_color_t col = fig_rgb(0.9f, 0.85f, 0.8f);
    printf("@BENCH %-28s %8s %10s %10s %8s %9s %9s\n", "primitive", "px", "new us", "old us", "speedup", "new ns/px", "old ns/px");
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const bcase_t *b = &cases[i];
        paint_t p = paint_f(col, b->a);
        c->px = 0;
        bench_new(c, b, &p);                          // warm, and the pixel count
        uint32_t px = c->px ? c->px : 1;
        int n = 0;
        int64_t t0 = esp_timer_get_time(), t1;
        do { bench_new(c, b, &p); n++; t1 = esp_timer_get_time(); } while (t1 - t0 < 40000 && n < 2000);
        double tn = (double)(t1 - t0) / n;
        int m = 0;
        t0 = esp_timer_get_time();
        do { bench_ref(b, col); m++; t1 = esp_timer_get_time(); } while (t1 - t0 < 80000 && m < 200);
        double tr = (double)(t1 - t0) / m;
        printf("@BENCH %-28s %8lu %10.1f %10.1f %7.1fx %9.1f %9.1f\n", b->name, (unsigned long)px, tn, tr, tr / tn, tn * 1000 / px, tr * 1000 / px);
        vTaskDelay(1);
    }
    ref_fb = saved_ref;
    heap_caps_free(buf);
    heap_caps_free(c);
    printf("@BENCH done (px = pixels the new code wrote; both timed into the same PSRAM frame)\n");
}
#endif

// ----- the EdgeButton outline (Compose EdgeButtonShape, as the prototype's edgePath(h)) -----

typedef struct { float cr, ccx, ccy, tpy, rx, ry, ecy; } edge_geo_t;

static edge_geo_t edge_geo(float h, float bp)
{
    const float xsH = 92, C = FIG_REF_C;            // (the 466 reference space: the bowl's geometry is laid out there)
    float fade = 1 - h / xsH;
    if (fade < 0) fade = 0;
    float eh = (116 + (h - xsH) * 1.42f) * (1 - fade) + h * fade;   // the ellipse's height
    float sr = C - bp, ecy = h - eh / 2, ry = eh / 2, rx = fsqrt(ry * sr);
    if (rx > sr) rx = sr;
    float a = fade * 1.5707963f, ca = cosf(a), sa = sinf(a);
    float tpx = C + rx * ca, tpy = ecy + ry * sa;
    float tgx = rx * sa, tgy = -ry * ca, n = fsqrt(tgx * tgx + tgy * tgy);
    if (n > 0) { tgx /= n; tgy /= n; }
    float cr = tpy / (1 + tgx);
    return (edge_geo_t){ cr, tpx + tgy * cr, tpy - tgx * cr, tpy, rx, ry, ecy };
}

// the right edge of the outline at yy below its top (−1: no outline on that line)
static float edge_right(const edge_geo_t *g, float yy, float h)
{
    if (yy < 0 || yy > h) return -1;
    if (yy <= g->tpy) { float d = yy - g->ccy, q = g->cr * g->cr - d * d; return g->ccx + fsqrt(q > 0 ? q : 0); }
    float u = (yy - g->ecy) / g->ry, q = 1 - u * u;
    return FIG_REF_C + g->rx * fsqrt(q > 0 ? q : 0);
}

void shape_fill_edge_dx(float h, float bp, int dx, shape_col col) { shape_fill_edge_xf(h, bp, 1, (float)dx, 0, col); }

// One pixel's share [0, 256] of the sub-row span [l, r) (both in 1/256 px).
static inline uint32_t span_share(int32_t x8, int32_t l, int32_t r)
{
    int32_t a = l > x8 ? l : x8, b = r < x8 + 256 ? r : x8 + 256;
    return b > a ? (uint32_t)(b - a) : 0;
}

void shape_fill_edge_xf(float h, float bp, float k, float tx, float ty, shape_col col)
{
    if (h < 0.5f || !col.a || !(k > 0.01f) || !okf(tx) || !okf(ty)) return;
    gfx_op(gfx_px(FIG_REF_C * (1 - k) + tx), gfx_px(FIG_REF_C + (FIG_REF_H - bp - h - FIG_REF_C) * k + ty),
           gfx_px(FIG_REF_C * (1 + k) + tx), gfx_px(FIG_REF_C + (FIG_REF_H - bp - FIG_REF_C) * k + ty));
    { const float v[9] = { h, bp, COLC(col), k, tx, ty }; gfx_hash_f(123, v, 9); }
    if (gfx_op_skip()) return;
    ctx_t *c = begin();
    paint_t p = paint_c(col);
    edge_geo_t g = edge_geo(h, bp);
    // the bowl is laid out in the reference space (C, FIG_REF_H) and drawn on the panel (Cs): the transform's k and offsets
    // taken to panel pixels (the identity on the 466 board, where Cs is C)
#if GFX_SCALED
    k *= FIG_REF_K; tx = gfx_px(tx); ty = gfx_px(ty);
    const float Cs = FIG_CX;
#else
    const float Cs = FIG_REF_C;
#endif
    const float C = FIG_REF_C, top = FIG_REF_H - bp - h, cx = Cs + tx, ik = 1 / k;
    // the bowl's rows on the screen: its local rows [top, FIG_REF_H − bp) through the transform
    float sy0 = Cs + ty + (top - C) * k, sy1 = Cs + ty + (FIG_REF_H - bp - C) * k;
    int y0 = ifloor(sy0), y1 = iceil(sy1);
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1) y1 = c->cy1;
    for (int y = y0; y < y1; y++) {
        // four sub-rows: each one's span [l, r) on the screen in 1/256 px, from the local outline at that height
        int32_t L[4], R[4], lmin = 1 << 30, lmax = -(1 << 30), rmin = 1 << 30, rmax = -(1 << 30);
        int nv = 0;
        for (int s = 0; s < 4; s++) {
            float ly = C + (y + 0.125f + 0.25f * s - Cs - ty) * ik;         // the sub-row's local y
            float e = edge_right(&g, ly - top, h);
            if (e < C) { L[s] = R[s] = 0; continue; }
            float hw = (e - C) * k;
            L[s] = (int32_t)((cx - hw) * 256); R[s] = (int32_t)((cx + hw) * 256);
            if (R[s] <= L[s]) { L[s] = R[s] = 0; continue; }
            nv++;
            if (L[s] < lmin) lmin = L[s];
            if (L[s] > lmax) lmax = L[s];
            if (R[s] < rmin) rmin = R[s];
            if (R[s] > rmax) rmax = R[s];
        }
        if (!nv) continue;
        // inside every valid sub-row: one span at the row's coverage (nv/4); the rest pixel by pixel
        int in0 = (lmax + 255) >> 8, in1 = rmin >> 8;
        if (in0 < in1) span_cov(c, y, in0, in1, &p, (uint32_t)nv * 1024u);
        else in0 = in1 = (lmin >> 8);
        int e0 = lmin >> 8, e1 = (rmax + 255) >> 8;
        if (e0 < c->cx0) e0 = c->cx0;
        if (e1 > c->cx1) e1 = c->cx1;
        for (int x = e0; x < e1; x++) {
            if (x >= in0 && x < in1) { x = in1 - 1; continue; }
            uint32_t cov = 0;
            int32_t x8 = x * 256;
            for (int s = 0; s < 4; s++) if (R[s] > L[s]) cov += span_share(x8, L[s], R[s]);
            if (!cov) continue;
            uint32_t a = alpha_of(&p, cov * 4);
            int xa = x, xb = x + 1;
            if (!a || !clipx(c, y, &xa, &xb)) continue;
            mark(c, y, xa, xb);
            shape_blend_px(at(c, xa, y), p.r, p.g, p.b, a);
        }
    }
    end(c);
}
#if GFX_SCALED
// the callback answers in reference px: asked at the panel row's reference y, its span taken to panel px
typedef struct { shape_rows_fn rows; void *ctx; } rows_ref_t;
static bool rows_ref(void *vctx, float y, float *x0, float *x1)
{
    rows_ref_t *r = vctx;
    if (!r->rows(r->ctx, gfx_ref(y), x0, x1)) return false;
    *x0 = gfx_px(*x0); *x1 = gfx_px(*x1);
    // a seam the caller put on a whole panel pixel (two spans side by side) lands on it exactly, whatever the rounding
    float q0 = roundf(*x0), q1 = roundf(*x1);
    if (fabsf(*x0 - q0) < 1e-3f) *x0 = q0;
    if (fabsf(*x1 - q1) < 1e-3f) *x1 = q1;
    return true;
}
#endif
void shape_fill_rows(float y0f, float y1f, shape_rows_fn rows, void *ctx, fig_color_t col, float a)
{
    if (a <= 0 || !okf(y0f) || !okf(y1f)) return;
#if GFX_SCALED
    rows_ref_t rr = { rows, ctx };
    rows = rows_ref; ctx = &rr;
    y0f = gfx_px(y0f); y1f = gfx_px(y1f);
#endif
    ctx_t *c = begin();
    paint_t p = paint_f(col, a);
    int y0 = ifloor(y0f), y1 = iceil(y1f);
    if (y0 < c->cy0) y0 = c->cy0;
    if (y1 > c->cy1) y1 = c->cy1;
    for (int y = y0; y < y1; y++) {
        int32_t L[4], R[4], lmin = 1 << 30, lmax = -(1 << 30), rmin = 1 << 30, rmax = -(1 << 30);
        int nv = 0;
        for (int s = 0; s < 4; s++) {
            float l, r;
            L[s] = R[s] = 0;
            if (!rows(ctx, y + 0.125f + 0.25f * s, &l, &r) || !(r > l)) continue;
            L[s] = (int32_t)(l * 256); R[s] = (int32_t)(r * 256);
            if (R[s] <= L[s]) { L[s] = R[s] = 0; continue; }
            nv++;
            if (L[s] < lmin) lmin = L[s];
            if (L[s] > lmax) lmax = L[s];
            if (R[s] < rmin) rmin = R[s];
            if (R[s] > rmax) rmax = R[s];
        }
        if (!nv) continue;
        int in0 = (lmax + 255) >> 8, in1 = rmin >> 8;
        if (in0 < in1) span_cov(c, y, in0, in1, &p, (uint32_t)nv * 1024u);
        else in0 = in1 = (lmin >> 8);
        int e0 = lmin >> 8, e1 = (rmax + 255) >> 8;
        if (e0 < c->cx0) e0 = c->cx0;
        if (e1 > c->cx1) e1 = c->cx1;
        for (int x = e0; x < e1; x++) {
            if (x >= in0 && x < in1) { x = in1 - 1; continue; }
            uint32_t cov = 0;
            int32_t x8 = x * 256;
            for (int s = 0; s < 4; s++) if (R[s] > L[s]) cov += span_share(x8, L[s], R[s]);
            if (!cov) continue;
            uint32_t al = alpha_of(&p, cov * 4);
            int xa = x, xb = x + 1;
            if (!al || !clipx(c, y, &xa, &xb)) continue;
            mark(c, y, xa, xb);
            shape_blend_px(at(c, xa, y), p.r, p.g, p.b, al);
        }
    }
    end(c);
}

void shape_fill_edge(float h, float bp, shape_col col, int16_t *clip_x0, int16_t *clip_x1)
{
    if (h < 0.5f || !col.a) return;
    gfx_op(0, FIG_H - bp - h, FIG_W, FIG_H - bp);
    { const float v[6] = { h, bp, COLC(col) }; gfx_hash_f(122, v, 6); }
    const int dx = 0;
    const bool probe = gfx_op_skip();
    if (probe && !clip_x0) return;
    ctx_t *c = begin();
    paint_t p = paint_c(col);
    edge_geo_t g = edge_geo(h, bp);
    float top = FIG_H - bp - h;
    int y0 = ifloor(top), y1 = iceil(FIG_H - bp);
    // the content's clip rows over every row asked for (a retained frame's clip mustn't change them: they're hashed)
    if (y0 < (clip_x0 ? rq_y0 : c->cy0)) y0 = clip_x0 ? rq_y0 : c->cy0;
    if (y1 > (clip_x0 ? rq_y1 : c->cy1)) y1 = clip_x0 ? rq_y1 : c->cy1;
    if (clip_x0) for (int y = 0; y < FIG_H; y++) clip_x0[y] = clip_x1[y] = 0;
    for (int y = y0; y < y1; y++) {
        // four sub-rows: their right edges in 1/256 px (the left is the mirror image)
        int32_t r[4], rmin = 1 << 30, rmax = -(1 << 30), nv = 0;
        for (int k = 0; k < 4; k++) {
            float e = edge_right(&g, y + 0.125f + 0.25f * k - top, h);
            r[k] = e < FIG_W / 2.0f ? -1 : (int32_t)(e * 256);
            if (r[k] >= 0) { nv++; if (r[k] < rmin) rmin = r[k]; if (r[k] > rmax) rmax = r[k]; }
        }
        if (clip_x0) {
            float e = edge_right(&g, y + 0.5f - top, h);
            int xr = e < FIG_W / 2.0f ? FIG_W / 2 : (int)e;
            clip_x0[y] = (int16_t)(FIG_W - xr); clip_x1[y] = (int16_t)xr;
        }
        if (!nv || probe || y < c->cy0 || y >= c->cy1) continue;
        // the inside of every sub-row: one span at the row's coverage (nv/4)
        int in1 = rmin >> 8, in0 = FIG_W - in1;     // [in0, in1) is inside all valid sub-rows
        if (in0 < in1) span_cov(c, y, in0 + dx, in1 + dx, &p, nv * 1024u);
        // the edges, both sides: each pixel's share of each sub-row
        int e0 = rmin >> 8, e1 = (rmax + 255) >> 8;
        for (int x = e0; x < e1; x++) {
            uint32_t cov = 0;
            int32_t x8 = x << 8;
            for (int k = 0; k < 4; k++) {
                if (r[k] < 0) continue;
                int32_t o = r[k] - x8;
                cov += o <= 0 ? 0 : o >= 256 ? 256 : o;
            }
            if (!cov) continue;
            cov *= 4;                                   // 0…4096
            uint32_t a = alpha_of(&p, cov);
            int xs[2] = { x + dx, FIG_W - 1 - x + dx };
            for (int s = 0; s < 2; s++) {
                int xa = xs[s], xb = xa + 1;
                if (!clipx(c, y, &xa, &xb)) continue;
                mark(c, y, xa, xb);
                uint8_t *q = at(c, xa, y);
                shape_blend_px(q, p.r, p.g, p.b, a);
            }
        }
    }
    end(c);
}

bool shape_edge_contains(float h, float bp, float pad, float x, float y)
{
    if (h < 1) return false;
    edge_geo_t g = edge_geo(h, bp);
    float top = FIG_REF_H - bp - h, yy = y - top;            // (reference px, as the touch)
    if (yy < -pad || y > FIG_REF_H) return false;
    // the outline's half width at that height (its rounded top corners and narrowing bowl counted from the corner's
    // full width down to three quarters of the way: the finger is wider than the glass left below that), grown by pad
    float lo = g.cr < h * 0.5f ? g.cr : h * 0.5f, ye = yy < lo ? lo : yy > h * 0.75f ? h * 0.75f : yy;
    float e = edge_right(&g, ye, h);
    if (e < FIG_REF_C) return false;
    float d = x - FIG_REF_C;
    return (d < 0 ? -d : d) <= e - FIG_REF_C + pad;
}
