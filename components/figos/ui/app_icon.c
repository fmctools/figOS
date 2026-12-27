// App icon artwork (app_icon.h).
#include "fig_os.h"
#include "fig_app_icon.h"

#include <math.h>
#include <string.h>

#include "figos.h"
#include "widgets.h"

// A mask's frame placement: its top left (ox, oy) and the frame px a mask px covers (k), the frame pixels whose centres
// map inside it ([p0, p1] × [q0, q1]: u = (p + 0.5 − ox) / k − 0.5 within 0…w − 1), and the 16.16 steps.
typedef struct { const fig_mask_t *m; const uint8_t *px, *ext; float ox, oy, k; int p0, p1, q0, q1; int32_t du; } place_t;

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define EXT_ALLOC(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM)
#define EXT_CALLOC(n) heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM)
#define EXT_FREE(p) heap_caps_free(p)
#else
#include <stdlib.h>
#define EXT_ALLOC(n) malloc(n)
#define EXT_CALLOC(n) calloc(1, n)
#define EXT_FREE(p) free(p)
#endif
#define NEXT 96

// A mask's columns for frame pixels x0…x0 + n − 1: per pixel its source column and weight (sx < 0: outside).
typedef struct { int16_t sx[256]; uint8_t wx[256]; int a, b; } cols_t;

// The drawing's working buffers, in PSRAM (allocated at boot: at the first draw the watch's heap could be full, and the
// icons were bare discs): as statics they were 4.6 KB of .bss, which on
// the board is internal RAM, the network's. Read through the data cache they draw as fast (launcher scroll frames:
// 24.6 ms against 24.4 with them internal, within the run-to-run spread): a few KB, hot, read in order (the columns,
// the coverage rows) or 1 KB (the dimmed palette).
typedef struct { const uint8_t *px; uint8_t *ext; } ext_t;   // a mask's row extents (mask_ext)
typedef struct {
    ext_t exts[NEXT];
    uint8_t cg[256], ca[256];                     // picture_draw: one row of the glyph's and the accent's coverage
    cols_t CG, CA, C;                             // the glyph's and accent's columns; the colour art's
    uint32_t dp[256];                             // colour_draw: the palette, dimmed once per draw
    const uint32_t *last; int lastD;              //   (for this palette and dim)
} scratch_t;
static scratch_t *S;
static bool scratch(void)
{
    if (!S && (S = EXT_CALLOC(sizeof *S)) != NULL) S->lastD = -1;
    return S != NULL;
}
void fig__app_icon_init(void) { scratch(); }

// Each mask row's first and last non-zero column, worked out once per mask (PSRAM on the board), so a row's sampling
// skips the transparent ends (most of a glyph's box): ext[2·y], ext[2·y + 1]; an empty row has first > last.
static const uint8_t *mask_ext(const fig_mask_t *m)
{
    ext_t *exts = S->exts;
    for (int i = 0; i < NEXT; i++) {
        if (exts[i].px == m->px) return exts[i].ext;
        if (exts[i].px) continue;
        uint8_t *e = EXT_ALLOC((size_t)m->h * 2);
        if (!e) return NULL;
        for (int y = 0; y < m->h; y++) {
            const uint8_t *r = m->px + y * m->w;
            int f = 0, l = m->w - 1;
            while (f < m->w && !r[f]) f++;
            while (l >= 0 && !r[l]) l--;
            if (f > l) { f = 255; l = 0; }
            e[2 * y] = (uint8_t)f; e[2 * y + 1] = (uint8_t)l;
        }
        exts[i].px = m->px; exts[i].ext = e;
        return e;
    }
    return NULL;
}

/// An installed app's artwork is about to be freed: what was worked out from its bytes goes (another icon's may land there).
void fig__app_icon_forget(const fig_app_icon_t *ic)
{
    if (!S || !ic) return;
    if (S->last == ic->pal) { S->last = NULL; S->lastD = -1; }
    for (int i = 0; i < NEXT; i++)
        for (int k = 0; k < ic->nc && k < 6; k++)
            if (S->exts[i].px && S->exts[i].px == ic->img[k].m.px) { EXT_FREE(S->exts[i].ext); S->exts[i] = (ext_t){ 0 }; }
}

static bool place(place_t *P, const fig_mask_t *m, int d, float bx, float by, float s)
{
    P->m = m;
    if (!m->px || m->w < 2 || m->h < 2) return false;
    P->k = s / d;
    P->ox = bx + m->x * P->k; P->oy = by + m->y * P->k;
    P->p0 = (int)ceilf(P->ox + 0.5f * P->k - 0.5f); P->p1 = (int)floorf(P->ox + (m->w - 0.5f) * P->k - 0.5f);
    P->q0 = (int)ceilf(P->oy + 0.5f * P->k - 0.5f); P->q1 = (int)floorf(P->oy + (m->h - 0.5f) * P->k - 0.5f);
    P->du = (int32_t)(65536.0f / P->k);
    if (!(P->p0 <= P->p1 && P->q0 <= P->q1)) return false;
    P->px = m->px;
    P->ext = mask_ext(m);
    return true;
}

static void cols(const place_t *P, int x0, int n, cols_t *C)
{
    C->a = P->p0 > x0 ? P->p0 : x0; C->b = P->p1 < x0 + n - 1 ? P->p1 : x0 + n - 1;
    const int wmax = (P->m->w - 1) << 16;
    int32_t u = (int32_t)(((C->a + 0.5f - P->ox) / P->k - 0.5f) * 65536.0f);
    for (int i = C->a; i <= C->b; i++, u += P->du) {
        int32_t uu = u < 0 ? 0 : u > wmax ? wmax : u;
        int sx = uu >> 16, wx = (uu >> 8) & 255;
        if (sx >= P->m->w - 1) { sx = P->m->w - 2; wx = 256 - 1; }       // (the last column: its own value, nearly)
        C->sx[i - x0] = (int16_t)sx; C->wx[i - x0] = (uint8_t)wx;
    }
}

// One row of a mask's bilinear coverage for frame pixels x0…x0 + n − 1 (0 outside it) into out; false: all zero.
static bool sample_row(const place_t *P, const cols_t *C, int q, int x0, uint8_t *out, int *lo, int *hi)
{
    if (q < P->q0 || q > P->q1 || C->a > C->b) return false;
    const fig_mask_t *m = P->m;
    const int w = m->w, hmax = (m->h - 1) << 16;
    int32_t v = (int32_t)(((q + 0.5f - P->oy) / P->k - 0.5f) * 65536.0f);
    v = v < 0 ? 0 : v > hmax ? hmax : v;
    const int sy = v >> 16, wy = (v >> 8) & 255;
    const int sy1 = sy + 1 < m->h ? sy + 1 : sy;
    const uint8_t *r0 = P->px + sy * w, *r1 = P->px + sy1 * w;
    int i0 = C->a - x0, i1 = C->b - x0;
    if (P->ext) {   // the columns that can see a non-zero pixel of either row: sx ∈ [first − 1, last]
        int f = P->ext[2 * sy] < P->ext[2 * sy1] ? P->ext[2 * sy] : P->ext[2 * sy1];
        int l = P->ext[2 * sy + 1] > P->ext[2 * sy1 + 1] ? P->ext[2 * sy + 1] : P->ext[2 * sy1 + 1];
        if (f > l) return false;
        while (i0 <= i1 && C->sx[i0] < f - 1) i0++;
        while (i1 >= i0 && C->sx[i1] > l) i1--;
    }
    unsigned any = 0;
    for (int i = i0; i <= i1; i++) {
        int sx = C->sx[i], wx = C->wx[i];
        unsigned a00 = r0[sx], a01 = r0[sx + 1], a10 = r1[sx], a11 = r1[sx + 1], c;
        unsigned or4 = a00 | a01 | a10 | a11;
        if (!or4) c = 0;
        else if ((a00 & a01 & a10 & a11) == 255) c = 255;
        else {
            unsigned t = a00 * (256 - wx) + a01 * wx, bb = a10 * (256 - wx) + a11 * wx;   // 16.8
            c = (t * (256 - wy) + bb * wy + 32768) >> 16;
        }
        out[i] = (uint8_t)c;
        any |= c;
    }
    *lo = i0; *hi = i1;
    return any != 0;
}

/// The inclusive box [x0, x1] × [y0, y1] cut to the frame clip (gfx.h).
static void frame_clip(int *x0, int *y0, int *x1, int *y1)
{
    int a, b, c, d;
    if (!gfx__frame_clip_px(&a, &b, &c, &d)) return;
    if (*x0 < a) *x0 = a;
    if (*y0 < b) *y0 = b;
    if (*x1 > c - 1) *x1 = c - 1;
    if (*y1 > d - 1) *y1 = d - 1;
}

// The picture over the disc in one pass: each pixel of the masks' box gets the disc's colour with the glyph's then the
// accent's over it, written once. The disc is already there (drawn at alpha a over what was under it), so at alpha
// a < 1 the pixel moves by (colour − disc) · a, which is exactly the icon at alpha a over what was under it.
static void picture_draw(const fig_icon_masks_t *m, float bx, float by, float s, uint32_t disc, uint32_t gc, uint32_t ac, int A)
{
    if (!scratch()) return;
    place_t G, Ac;
    bool hg = place(&G, &m->glyph, m->d, bx, by, s), ha = place(&Ac, &m->accent, m->d, bx, by, s);
    if (!hg && !ha) return;
    int p0 = hg ? G.p0 : Ac.p0, p1 = hg ? G.p1 : Ac.p1, q0 = hg ? G.q0 : Ac.q0, q1 = hg ? G.q1 : Ac.q1;
    if (ha) { if (Ac.p0 < p0) p0 = Ac.p0; if (Ac.p1 > p1) p1 = Ac.p1; if (Ac.q0 < q0) q0 = Ac.q0; if (Ac.q1 > q1) q1 = Ac.q1; }
    int cy0, cy1;
    gfx__cov_clip_px(&cy0, &cy1);
    if (p0 < 0) p0 = 0;
    if (p1 > FIG_W - 1) p1 = FIG_W - 1;
    if (q0 < cy0) q0 = cy0;
    if (q1 > cy1 - 1) q1 = cy1 - 1;
    int n = p1 - p0 + 1;
    int c0 = p0, c1 = p1;                                 // of them, the frame clip's (the columns still step from p0)
    frame_clip(&c0, &q0, &c1, &q1);
    if (c0 > c1 || q0 > q1 || n > 256) return;
    gfx_touch(c0, q0, c1 + 1, q1 + 1);
    const int dr = disc >> 16 & 255, dg = disc >> 8 & 255, db = disc & 255;
    const int gr = gc >> 16 & 255, gg = gc >> 8 & 255, gb = gc & 255;
    const int ar = ac >> 16 & 255, ag = ac >> 8 & 255, ab = ac & 255;
    if (A > 256) A = 256;
    uint8_t *cg = S->cg, *ca = S->ca;
    cols_t *CG = &S->CG, *CA = &S->CA;
    if (hg) cols(&G, p0, n, CG);
    if (ha) cols(&Ac, p0, n, CA);
    memset(cg, 0, n); memset(ca, 0, n);
    uint8_t *fb = gfx_rgb();
    int gl = 0, gh = -1, al = 0, ah = -1;                 // the columns each sampled last (cleared before the next)
    for (int q = q0; q <= q1; q++) {
        if (gh >= gl) memset(cg + gl, 0, gh - gl + 1);
        if (ah >= al) memset(ca + al, 0, ah - al + 1);
        gl = al = 0; gh = ah = -1;
        bool anyg = hg && sample_row(&G, CG, q, p0, cg, &gl, &gh), anya = ha && sample_row(&Ac, CA, q, p0, ca, &al, &ah);
        if (!anyg && !anya) continue;
        int i0 = anyg ? gl : al, i1 = anyg ? gh : ah;
        if (anya && anyg) { if (al < i0) i0 = al; if (ah > i1) i1 = ah; }
        if (i0 < c0 - p0) i0 = c0 - p0;
        if (i1 > c1 - p0) i1 = c1 - p0;
        uint8_t *px = fb + (q * FIG_W + p0 + i0) * 3;
        for (int i = i0; i <= i1; i++, px += 3) {
            int kg = anyg ? cg[i] : 0, ka = anya ? ca[i] : 0;
            if (!(kg | ka)) continue;
            int r, g, b;
            if (kg == 255) { r = gr; g = gg; b = gb; }
            else { kg += kg >> 7; r = dr + (((gr - dr) * kg) >> 8); g = dg + (((gg - dg) * kg) >> 8); b = db + (((gb - db) * kg) >> 8); }
            if (ka == 255) { r = ar; g = ag; b = ab; }
            else if (ka) { ka += ka >> 7; r += ((ar - r) * ka) >> 8; g += ((ag - g) * ka) >> 8; b += ((ab - b) * ka) >> 8; }
            if (A >= 256) { px[0] = (uint8_t)r; px[1] = (uint8_t)g; px[2] = (uint8_t)b; continue; }
            int x;
            x = px[0] + (((r - dr) * A) >> 8); px[0] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
            x = px[1] + (((g - dg) * A) >> 8); px[1] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
            x = px[2] + (((b - db) * A) >> 8); px[2] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
        }
    }
}

static uint32_t dim_rgb(uint32_t c, int D)
{
    return ((((c >> 16) & 255) * D >> 8) << 16) | ((((c >> 8) & 255) * D >> 8) << 8) | ((c & 255) * D >> 8);
}

// The colour form: the art's palette indices over the disc, bilinear in fixed point. The disc is already drawn (at alpha
// a, dimmed); a pixel whose four samples are all the disc (index 0) is left as it is; else the colour (pal, dimmed)
// written at A = 256, or moved by (colour − disc) · a below it, as in picture_draw.
static void colour_draw(const fig_app_icon_t *ic, const fig_icon_image_t *im, float bx, float by, float s, int D, int A)
{
    if (!scratch()) return;
    place_t P;
    if (!place(&P, &im->m, im->d, bx, by, s)) return;
    int p0 = P.p0, p1 = P.p1, q0 = P.q0, q1 = P.q1, cy0, cy1;
    gfx__cov_clip_px(&cy0, &cy1);
    if (p0 < 0) p0 = 0;
    if (p1 > FIG_W - 1) p1 = FIG_W - 1;
    if (q0 < cy0) q0 = cy0;
    if (q1 > cy1 - 1) q1 = cy1 - 1;
    const int n = p1 - p0 + 1;
    int c0 = p0, c1 = p1;                                 // of them, the frame clip's (the columns still step from p0)
    frame_clip(&c0, &q0, &c1, &q1);
    if (c0 > c1 || q0 > q1 || n > 256) return;
    gfx_touch(c0, q0, c1 + 1, q1 + 1);
    // the palette, dimmed once per draw (not per pixel)
    uint32_t *dp = S->dp;
    const uint32_t *pal = ic->pal;
    const int np = ic->npal > 256 ? 256 : ic->npal;
    // always a copy (the hot loop reads it four times a pixel; 1 KB that stays in the data cache), dimmed here once per
    // draw, not per pixel
    if (S->last != pal || S->lastD != D) {
        for (int i = 0; i < np; i++) dp[i] = D < 256 ? dim_rgb(pal[i], D) : pal[i];
        S->last = pal; S->lastD = D;
    }
    pal = dp;
    const uint32_t disc = pal[0];
    const int dr = disc >> 16 & 255, dg = disc >> 8 & 255, db = disc & 255;
    if (A > 256) A = 256;
    cols_t *Cp = &S->C;
    cols(&P, p0, n, Cp);
    const fig_mask_t *m = P.m;
    const int w = m->w, hmax = (m->h - 1) << 16;
    uint8_t *fb = gfx_rgb();
    for (int q = q0; q <= q1; q++) {
        if (q < P.q0 || q > P.q1 || Cp->a > Cp->b) continue;
        int32_t v = (int32_t)(((q + 0.5f - P.oy) / P.k - 0.5f) * 65536.0f);
        v = v < 0 ? 0 : v > hmax ? hmax : v;
        const int sy = v >> 16, wy = (v >> 8) & 255, sy1 = sy + 1 < m->h ? sy + 1 : sy;
        const uint8_t *r0 = P.px + sy * w, *r1 = P.px + sy1 * w;
        int i0 = Cp->a - p0, i1 = Cp->b - p0;
        if (P.ext) {
            int f = P.ext[2 * sy] < P.ext[2 * sy1] ? P.ext[2 * sy] : P.ext[2 * sy1];
            int l = P.ext[2 * sy + 1] > P.ext[2 * sy1 + 1] ? P.ext[2 * sy + 1] : P.ext[2 * sy1 + 1];
            if (f > l) continue;
            while (i0 <= i1 && Cp->sx[i0] < f - 1) i0++;
            while (i1 >= i0 && Cp->sx[i1] > l) i1--;
        }
        if (i0 < c0 - p0) i0 = c0 - p0;
        if (i1 > c1 - p0) i1 = c1 - p0;
        uint8_t *px = fb + (q * FIG_W + p0 + i0) * 3;
        const uint32_t iy = 256 - wy;
        for (int i = i0; i <= i1; i++, px += 3) {
            const int sx = Cp->sx[i];
            const unsigned k00 = r0[sx], k01 = r0[sx + 1], k10 = r1[sx], k11 = r1[sx + 1];
            if (!(k00 | k01 | k10 | k11)) continue;                       // the disc, already drawn
            uint32_t c;
            if (k00 == k01 && k10 == k11) {                               // one vertical blend (or none)
                if (k00 == k10) c = pal[k00];
                else {
                    const uint32_t c0 = pal[k00], c1 = pal[k10];
                    c = (((c0 & 0xFF00FF) * iy + (c1 & 0xFF00FF) * wy) >> 8 & 0xFF00FF) | (((c0 & 0xFF00) * iy + (c1 & 0xFF00) * wy) >> 8 & 0xFF00);
                }
            } else if (k00 == k10 && k01 == k11) {                        // one horizontal blend
                const uint32_t wx = Cp->wx[i], ix = 256 - wx, c0 = pal[k00], c1 = pal[k01];
                c = (((c0 & 0xFF00FF) * ix + (c1 & 0xFF00FF) * wx) >> 8 & 0xFF00FF) | (((c0 & 0xFF00) * ix + (c1 & 0xFF00) * wx) >> 8 & 0xFF00);
            } else {                                                         // R|B and G two at a time, 8-bit weights
                const uint32_t wx = Cp->wx[i], ix = 256 - wx;
                const uint32_t c00 = pal[k00], c01 = pal[k01], c10 = pal[k10], c11 = pal[k11];
                uint32_t rb0 = ((c00 & 0xFF00FF) * ix + (c01 & 0xFF00FF) * wx) >> 8 & 0xFF00FF;
                uint32_t g0 = ((c00 & 0xFF00) * ix + (c01 & 0xFF00) * wx) >> 8 & 0xFF00;
                uint32_t rb1 = ((c10 & 0xFF00FF) * ix + (c11 & 0xFF00FF) * wx) >> 8 & 0xFF00FF;
                uint32_t g1 = ((c10 & 0xFF00) * ix + (c11 & 0xFF00) * wx) >> 8 & 0xFF00;
                c = ((rb0 * iy + rb1 * wy) >> 8 & 0xFF00FF) | ((g0 * iy + g1 * wy) >> 8 & 0xFF00);
            }
            const int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
            if (A >= 256) { px[0] = (uint8_t)r; px[1] = (uint8_t)g; px[2] = (uint8_t)b; continue; }
            int x;
            x = px[0] + (((r - dr) * A) >> 8); px[0] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
            x = px[1] + (((g - dg) * A) >> 8); px[1] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
            x = px[2] + (((b - db) * A) >> 8); px[2] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
        }
    }
}

/// The flat and colour forms: the disc with the OS's analytic circle, then the masks (or the colour art) of the smallest
/// made size at or above it.
static void flat_draw(const fig_xf_t *f, float a, const fig_app_icon_t *ic, float cx, float cy, float d, float dim)
{
    const float X = FIG_X(f, cx), Y = FIG_Y(f, cy), s = d * f->k;
    if (s < 1) return;
    const int D = (int)(fminf(fmaxf(dim, 0), 1) * 256 + 0.5f), A = (int)(fminf(a, 1) * 256 + 0.5f);
    fig_color_t disc = fig_hex(dim_rgb(ic->disc, D));
    fig_gfx_fill_circle(X, Y, s / 2, disc, a);
    {   // the frame's hash for the masks (the disc hashes itself)
        uintptr_t p = (uintptr_t)ic;
        const float v[7] = { (float)(p & 0xFFFFFF), (float)(p >> 24), X, Y, s, (float)A, (float)D };
        gfx_op(gfx_px(X - s / 2), gfx_px(Y - s / 2), gfx_px(X + s / 2), gfx_px(Y + s / 2));
        gfx_hash_f(141, v, 7);
        if (gfx_op_skip()) return;
    }
#if GFX_SCALED
    // the masks are drawn on the panel: the disc's box in panel px (the disc above maps itself)
    const float sp = gfx_px(s), bx = gfx_px(X - s / 2), by = gfx_px(Y - s / 2);
#else
    const float sp = s, bx = X - s / 2, by = Y - s / 2;
#endif
    if (ic->nc && ic->pal) {   // the colour form (API 1.8)
        const fig_icon_image_t *im = &ic->img[0];
        for (int i = 0; i < ic->nc && i < 6; i++) if (ic->img[i].d >= sp - 0.01f && ic->img[i].d < im->d) im = &ic->img[i];
        colour_draw(ic, im, bx, by, sp, D, A);
        return;
    }
    const fig_icon_masks_t *m = &ic->mask[0];
    for (int i = 0; i < ic->nm && i < 6; i++) if (ic->mask[i].d >= sp - 0.01f && ic->mask[i].d < m->d) m = &ic->mask[i];
    picture_draw(m, bx, by, sp, dim_rgb(ic->disc, D), dim_rgb(ic->glyph, D), dim_rgb(ic->accent, D), A);
}

bool fig_app_icon_art(const fig_xf_t *f, float a, const fig_app_icon_t *ic, float cx, float cy, float d, float dim)
{
    if (!ic) return false;
    bool flat = !ic->n && (ic->nm || (ic->nc && ic->pal));
    if (!flat && !ic->n) return false;
    if (a <= 0.004f) return true;
    if (flat) { flat_draw(f, a, ic, cx, cy, d, dim); return true; }
#if GFX_SCALED
    // drawn on the panel: its size and place in panel px
    int s = (int)(gfx_px(d * f->k) + 0.5f);
    if (s < 4) return true;
    if (s > ic->size[0].w) s = ic->size[0].w;
    int x0 = (int)floorf(gfx_px(FIG_X(f, cx)) - s / 2.0f + 0.5f), y0 = (int)floorf(gfx_px(FIG_Y(f, cy)) - s / 2.0f + 0.5f);
#else
    int s = (int)(d * f->k + 0.5f);
    if (s < 4) return true;
    if (s > ic->size[0].w) s = ic->size[0].w;                    // never above its largest (drawn smaller instead)
    int x0 = (int)floorf(FIG_X(f, cx) - s / 2.0f + 0.5f), y0 = (int)floorf(FIG_Y(f, cy) - s / 2.0f + 0.5f);
#endif
    int A = (int)(fminf(a, 1) * 256 + 0.5f), D = (int)(fminf(fmaxf(dim, 0), 1) * 256 + 0.5f);
    {   // the frame's hash (gfx.h)
        uintptr_t p = (uintptr_t)ic;
        const float v[7] = { (float)(p & 0xFFFFFF), (float)(p >> 24), (float)x0, (float)y0, (float)s, (float)A, (float)D };
        gfx_op(x0, y0, x0 + s, y0 + s);
        gfx_hash_f(140, v, 7);
        if (gfx_op_skip()) return true;
    }
    // the pre-made size to sample: this size exactly, else the smallest above it (scaled down while drawing, bilinear in
    // 16.16 fixed point, premultiplied). No resampling into caches: the launcher's sphere asks for a new size for every
    // row on every frame, and a resample per size cost ~500 ms a frame.
    const fig_bitmap_t *bm = &ic->size[0];
    for (int i = 0; i < ic->n; i++) if (ic->size[i].w >= s && ic->size[i].w < bm->w) bm = &ic->size[i];
    const uint32_t *px = bm->px;
    int sw = bm->w;
    int cy0, cy1;
    gfx__cov_clip_px(&cy0, &cy1);
    int i0 = x0 < 0 ? -x0 : 0, i1 = x0 + s > FIG_W ? FIG_W - x0 : s;
    int j0 = y0 < cy0 ? cy0 - y0 : 0, j1 = y0 + s > cy1 ? cy1 - y0 : s;
    {
        int a = x0 + i0, b = y0 + j0, c = x0 + i1 - 1, d = y0 + j1 - 1;
        frame_clip(&a, &b, &c, &d);
        i0 = a - x0; j0 = b - y0; i1 = c + 1 - x0; j1 = d + 1 - y0;
    }
    if (i0 >= i1 || j0 >= j1) return true;
    gfx_touch(x0 + i0, y0 + j0, x0 + i1, y0 + j1);
    uint8_t *fb = gfx_rgb();
    int AD = (A * D) >> 8;
    const int32_t step = (int32_t)(((int64_t)sw << 16) / s);       // source px per output px, 16.16
    const int32_t off = step / 2 - 32768;                           // sample at pixel centres
    for (int j = j0; j < j1; j++) {
        int32_t fy = off + j * step; if (fy < 0) fy = 0;
        int sy = fy >> 16, wy = (fy >> 8) & 255, sy1 = sy + 1 < sw ? sy + 1 : sy;
        const uint32_t *r0 = px + sy * sw, *r1 = px + sy1 * sw;
        uint8_t *q = fb + ((y0 + j) * FIG_W + x0 + i0) * 3;
        for (int i = i0; i < i1; i++, q += 3) {
            int32_t fx = off + i * step; if (fx < 0) fx = 0;
            int sx = fx >> 16, wx = (fx >> 8) & 255, sx1 = sx + 1 < sw ? sx + 1 : sx;
            uint32_t p00 = r0[sx], p01 = r0[sx1], p10 = r1[sx], p11 = r1[sx1];
            if (!((p00 | p01 | p10 | p11) >> 24)) continue;         // all transparent
            uint32_t p;
            if (p00 == p01 && p00 == p10 && p00 == p11) p = p00;      // flat icons: most samples sit inside one colour
            else {                                                     // two channels at a time (R|B, G|A), 8-bit weights
                uint32_t ix = 256 - wx, iy = 256 - wy;
                uint32_t rb0 = ((p00 & 0x00FF00FF) * ix + (p01 & 0x00FF00FF) * wx) >> 8 & 0x00FF00FF;
                uint32_t ga0 = ((p00 >> 8 & 0x00FF00FF) * ix + (p01 >> 8 & 0x00FF00FF) * wx) >> 8 & 0x00FF00FF;
                uint32_t rb1 = ((p10 & 0x00FF00FF) * ix + (p11 & 0x00FF00FF) * wx) >> 8 & 0x00FF00FF;
                uint32_t ga1 = ((p10 >> 8 & 0x00FF00FF) * ix + (p11 >> 8 & 0x00FF00FF) * wx) >> 8 & 0x00FF00FF;
                uint32_t rb = (rb0 * iy + rb1 * wy) >> 8 & 0x00FF00FF;
                uint32_t ga = (ga0 * iy + ga1 * wy) >> 8 & 0x00FF00FF;
                p = rb | ga << 8;
            }
            uint32_t pa = p >> 24;
            if (!pa) continue;
            int sa = (int)(pa * A) >> 8, inv = 255 - sa;
            int r = (int)((p & 255) * AD) >> 8, g = (int)(((p >> 8) & 255) * AD) >> 8, b = (int)(((p >> 16) & 255) * AD) >> 8;
            if (inv == 0) { q[0] = (uint8_t)r; q[1] = (uint8_t)g; q[2] = (uint8_t)b; continue; }
            q[0] = (uint8_t)(r + (q[0] * inv + 127) / 255);
            q[1] = (uint8_t)(g + (q[1] * inv + 127) / 255);
            q[2] = (uint8_t)(b + (q[2] * inv + 127) / 255);
        }
    }
    return true;
}

void fig_app_icon_dim(const fig_xf_t *f, float a, const fig_app_t *app, float cx, float cy, float d, float dim)
{
    if (app && app->icon_image && fig_app_icon_art(f, a, app->icon_image, cx, cy, d, dim)) return;
    const fig_theme_t *th = fig_theme();
    fig_color_t bg = th->primary, on = th->onPrimary;
    bg = fig_rgb(bg.r * dim, bg.g * dim, bg.b * dim); on = fig_rgb(on.r * dim, on.g * dim, on.b * dim);
    if (app && app->draw_icon) {
        app->draw_icon(f, a, cx, cy, d);
        if (dim < 0.996f) {
            float r = d / 2, k = f->k;
            gfx_scale_rect((int)gfx_px(FIG_X(f, cx) - r * k) - 1, (int)gfx_px(FIG_Y(f, cy) - r * k) - 1, (int)gfx_px(FIG_X(f, cx) + r * k) + 2,
                           (int)gfx_px(FIG_Y(f, cy) + r * k) + 2, (int)(dim * 256 + 0.5f));
        }
        return;
    }
    fig_circle(f, cx, cy, d / 2, bg, a);
    fig_icon(f, app ? app->icon : FIG_ICON_INFO, cx, cy, d * 0.6f, on, a);
}

void fig_app_icon(const fig_xf_t *f, float a, const fig_app_t *app, float cx, float cy, float d) { fig_app_icon_dim(f, a, app, cx, cy, d, 1); }
