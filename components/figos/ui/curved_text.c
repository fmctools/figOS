#include "sem.h"
#include "fig_os.h"
#include "shapes.h"
#include "curved_text.h"
#include "esp_timer.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define CT_ALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM)
#define CT_FREE(p) heap_caps_free(p)
#else
#define CT_ALLOC(n) calloc(1, (n))
#define CT_FREE(p) free(p)
#endif

// declarations only: stb_truetype's implementation is compiled once, in gfx.c
#include "third_party/stb_truetype.h"

#define PI 3.14159265f
#define TAU 6.2831853f
#define ANGLES 1024                      // angle buckets a turn
#define SLOTS 512                        // glyphs kept

// the fonts text.c knows (Google Sans Flex instances per type role), opened here on first use
static stbtt_fontinfo *fonts;                 // [TF_COUNT], PSRAM (4.7 KB of internal RAM was the network's)
static bool opened[TF_COUNT];
static bool ready;
static uint8_t gamma_lut[256];                // the same coverage gamma as text.c (TEXT_GAMMA 1.6), so arcs match

static stbtt_fontinfo *font(int id)
{
    if (!fonts) fonts = CT_ALLOC(TF_COUNT * sizeof *fonts);
    if (!opened[id]) { stbtt_InitFont(&fonts[id], text_fonts[id].data, stbtt_GetFontOffsetForIndex(text_fonts[id].data, 0)); opened[id] = true; }
    return &fonts[id];
}

typedef struct {
    uint64_t key;                        // 0: empty
    uint32_t used;                       // when it was last drawn (for eviction)
    int16_t x0, y0, w, h;                // the bitmap's offset from the glyph's origin pixel, and size
    uint8_t *bm;
} cglyph_t;

static cglyph_t *slots;
static uint32_t clock_;
static int hits, misses, kept;
int ct__alloc_fail;                      // (tests) the next N glyph pictures get no memory

static void init(void)
{
    if (ready) return;
    for (int i = 0; i < 256; i++) gamma_lut[i] = (uint8_t)lroundf(powf(i / 255.0f, 1 / 1.6f) * 255);
    slots = CT_ALLOC(SLOTS * sizeof(cglyph_t));
    ready = true;
}

void ct_stats(int *h, int *m, int *k) { if (h) *h = hits; if (m) *m = misses; if (k) *k = kept; }

void ct_flush(void)
{
    if (!slots) return;
    for (int i = 0; i < SLOTS; i++) { CT_FREE(slots[i].bm); slots[i] = (cglyph_t){ 0 }; }
    kept = 0;
}

static uint32_t utf8(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *s = (const char *)p;
    return c;
}

/// One outline point turned (font units, y up), and the turned bounds grown to hold it.
static void turn(stbtt_vertex_type *x, stbtt_vertex_type *y, float c, float s, float *lx, float *ly, float *hx, float *hy)
{
    float u = *x, w = *y, ru = u * c + w * s, rw = w * c - u * s;
    *x = (stbtt_vertex_type)lroundf(ru);
    *y = (stbtt_vertex_type)lroundf(rw);
    *lx = fminf(*lx, ru); *hx = fmaxf(*hx, ru);
    *ly = fminf(*ly, rw); *hy = fmaxf(*hy, rw);
}

/// The glyph's outline turned by the bucket's angle (in font units, y up), rasterised at size4/4 px, offset by a
/// quarter-pixel position.
static void rasterise(cglyph_t *g, int f, int size4, uint32_t cp, int ab, int sx, int sy)
{
    stbtt_fontinfo *fi = font(f);
    float sc = stbtt_ScaleForMappingEmToPixels(fi, size4 / 4.0f);
    stbtt_vertex *v = NULL;
    text__scratch_reset();
    int n = stbtt_GetCodepointShape(fi, (int)cp, &v);
    g->w = g->h = 0; g->bm = NULL;
    if (n <= 0 || !v) { if (v) stbtt_FreeShape(fi, v); return; }
    // screen rotation φ (y down) maps the glyph's x axis to (cos φ, sin φ); in font units (y up) that's
    // u' = u cos φ + v sin φ, v' = v cos φ − u sin φ
    float phi = ab * (TAU / ANGLES), c = cosf(phi), s = sinf(phi);
    float lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
    for (int i = 0; i < n; i++) {
        turn(&v[i].x, &v[i].y, c, s, &lx, &ly, &hx, &hy);
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic) turn(&v[i].cx, &v[i].cy, c, s, &lx, &ly, &hx, &hy);
        if (v[i].type == STBTT_vcubic) turn(&v[i].cx1, &v[i].cy1, c, s, &lx, &ly, &hx, &hy);
    }
    float fx = sx / 4.0f, fy = sy / 4.0f;
    // as stbtt_GetGlyphBitmapBoxSubpixel, a pixel wider each side for the rounding of the turned points
    int ix0 = (int)floorf(lx * sc + fx) - 1, iy0 = (int)floorf(-hy * sc + fy) - 1;
    int ix1 = (int)ceilf(hx * sc + fx) + 1, iy1 = (int)ceilf(-ly * sc + fy) + 1;
    int w = ix1 - ix0, h = iy1 - iy0;
    if (w <= 0 || h <= 0 || w > 400 || h > 400) { stbtt_FreeShape(fi, v); return; }
    g->bm = ct__alloc_fail > 0 ? (ct__alloc_fail--, NULL) : CT_ALLOC((size_t)w * h);
    if (!g->bm) { stbtt_FreeShape(fi, v); return; }
    stbtt__bitmap gbm = { w, h, w, g->bm };
    extern volatile int64_t text_raster_us; extern volatile int text_raster_n;
    int64_t tr0 = esp_timer_get_time();
    stbtt_Rasterize(&gbm, 0.35f, v, n, sc, sc, fx, fy, ix0, iy0, 1, NULL);
    text_raster_us += esp_timer_get_time() - tr0; text_raster_n++;
    stbtt_FreeShape(fi, v);
    for (int i = 0; i < w * h; i++) g->bm[i] = gamma_lut[g->bm[i]];
    g->x0 = ix0; g->y0 = iy0; g->w = w; g->h = h;
}

static cglyph_t *glyph(int f, int size4, uint32_t cp, int ab, int sx, int sy)
{
    uint64_t key = 1ull | ((uint64_t)(cp & 0x1FFFFF) << 1) | ((uint64_t)(size4 & 0x3FF) << 22) |
                   ((uint64_t)(ab & (ANGLES - 1)) << 32) | ((uint64_t)(sx & 3) << 42) | ((uint64_t)(sy & 3) << 44) | ((uint64_t)(f & 0x3F) << 46);
    uint32_t hsh = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) % SLOTS;
    cglyph_t *victim = NULL;
    clock_++;
    for (int i = 0; i < 8; i++) {
        cglyph_t *g = &slots[(hsh + i) % SLOTS];
        if (g->key == key) { g->used = clock_; hits++; return g; }
        if (!g->key) { if (!victim || victim->key) victim = g; }
        else if (!victim || (victim->key && g->used < victim->used)) victim = g;
    }
    // not kept: into an empty slot of the eight, or over the one drawn longest ago
    if (victim->key) { CT_FREE(victim->bm); kept--; }
    rasterise(victim, f, size4, cp, ab, sx, sy);
    misses++;
    // no picture of a glyph that has an outline: the heap had no block (the watch's is shared with the installed apps).
    // The other glyphs go and it is tried again; still none, and it isn't kept, so the next frame tries again. Kept
    // blank, a label stood with letters missing until the glyph was evicted
    if (!victim->bm && !stbtt_IsGlyphEmpty(font(f), stbtt_FindGlyphIndex(font(f), (int)cp))) {
        ct_flush();
        rasterise(victim, f, size4, cp, ab, sx, sy);
        if (!victim->bm) { victim->key = 0; return victim; }
    }
    victim->key = key; victim->used = clock_;
    kept++;
    return victim;
}

/// (tests) Whether the glyph has its picture.
bool ct__glyph(int f, int size4, uint32_t cp) { init(); return glyph(f, size4, cp, 0, 0, 0)->bm != NULL; }

static void blit(const cglyph_t *g, int ox, int oy, int cr, int cg, int cb, int a256)
{
    if (!g->bm) return;
    int x0 = ox + g->x0, y0 = oy + g->y0, x1 = x0 + g->w, y1 = y0 + g->h;
    int i0 = x0 < 0 ? -x0 : 0, j0 = y0 < 0 ? -y0 : 0;
    int i1 = x1 > FIG_W ? g->w - (x1 - FIG_W) : g->w, j1 = y1 > FIG_H ? g->h - (y1 - FIG_H) : g->h;
    int fx0, fy0, fx1, fy1;
    if (gfx__frame_clip_px(&fx0, &fy0, &fx1, &fy1)) {      // a retained frame's clip (gfx.h)
        if (x0 + i0 < fx0) i0 = fx0 - x0;
        if (y0 + j0 < fy0) j0 = fy0 - y0;
        if (x0 + i1 > fx1) i1 = fx1 - x0;
        if (y0 + j1 > fy1) j1 = fy1 - y0;
    }
    if (i0 >= i1 || j0 >= j1) return;
    gfx_touch(x0 + i0, y0 + j0, x0 + i1, y0 + j1);
    uint8_t *fb = gfx_rgb();
    for (int j = j0; j < j1; j++) {
        const uint8_t *src = g->bm + j * g->w;
        uint8_t *p = fb + ((y0 + j) * FIG_W + x0 + i0) * 3;
        for (int i = i0; i < i1; i++, p += 3) {
            int k = (src[i] * a256) >> 8;
            if (!k) continue;
            int q = 255 - k;
            p[0] = (uint8_t)((cr * k + p[0] * q + 127) / 255);
            p[1] = (uint8_t)((cg * k + p[1] * q + 127) / 255);
            p[2] = (uint8_t)((cb * k + p[2] * q + 127) / 255);
        }
    }
}

fig_curved_style_t fig_curved_top(const fig_text_style_t *t)
{
    // Wear: TimeText 2 dp from the edge (PaddingDefaults.edgePadding), MaxSweepAngle 70°; 2 px a dp here
    return (fig_curved_style_t){ t->font, t->size, FIG_CURVED_TOP, FIG_REF_C, FIG_REF_C, FIG_REF_C - 4, -90, 70, t->tracking };
}

fig_curved_style_t fig_curved_bottom(const fig_text_style_t *t)
{
    return (fig_curved_style_t){ t->font, t->size, FIG_CURVED_BOTTOM, FIG_REF_C, FIG_REF_C, FIG_REF_C - 4, 90, 70, t->tracking };
}

typedef struct { float sc, rb; int size4; } metrics_t;

static metrics_t metrics(const fig_curved_style_t *st)
{
    metrics_t m;
    stbtt_fontinfo *fi = font(st->font);
    m.size4 = (int)(st->px * 4 + 0.5f);
    m.sc = stbtt_ScaleForMappingEmToPixels(fi, m.size4 / 4.0f);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(fi, &asc, &desc, &gap);
    // the baseline's radius: the tops (ascent) at the edge at the top, the feet (descent) at the bottom
    m.rb = st->side == FIG_CURVED_TOP ? st->radius - asc * m.sc : st->radius + desc * m.sc;
    if (m.rb < 1) m.rb = 1;
    return m;
}

static float width(const fig_curved_style_t *st, const metrics_t *m, const char *s, const char *end)
{
    stbtt_fontinfo *fi = font(st->font);
    float pen = 0;
    uint32_t prev = 0;
    while (*s && (!end || s < end)) {
        uint32_t cp = utf8(&s);
        if (prev) pen += stbtt_GetCodepointKernAdvance(fi, (int)prev, (int)cp) * m->sc + st->spacing;
        int adv, lsb;
        stbtt_GetCodepointHMetrics(fi, (int)cp, &adv, &lsb);
        pen += adv * m->sc;
        prev = cp;
    }
    return pen;
}

float fig_curved_ascent(const fig_curved_style_t *st)
{
    init();
    stbtt_fontinfo *fi = font(st->font);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(fi, &asc, &desc, &gap);
    return asc * stbtt_ScaleForMappingEmToPixels(fi, (int)(st->px * 4 + 0.5f) / 4.0f);
}

float fig_curved_sweep(const fig_curved_style_t *st, const char *s)
{
    init();
    metrics_t m = metrics(st);
    return width(st, &m, s, NULL) / m.rb * (180 / PI);
}

/// The text, cut to max_sweep with … at the end when it's longer.
static const char *fit(const fig_curved_style_t *st, const metrics_t *m, const char *s, char *buf, size_t cap)
{
    if (st->max_sweep <= 0) return s;
    float limit = st->max_sweep * (PI / 180) * m->rb;
    if (width(st, m, s, NULL) <= limit) return s;
    float ell = width(st, m, "…", NULL) + st->spacing;
    size_t n = strlen(s);
    if (n > cap - 4) n = cap - 4;
    memcpy(buf, s, n); buf[n] = 0;
    while (n > 0 && width(st, m, buf, NULL) + ell > limit) {
        do n--; while (n > 0 && ((uint8_t)buf[n] & 0xC0) == 0x80);
        buf[n] = 0;
    }
    while (n > 0 && buf[n - 1] == ' ') buf[--n] = 0;
    memcpy(buf + n, "…", 4);
    return buf;
}

void fig_curved_draw(const fig_curved_style_t *st, const char *text, fig_color_t c, float a)
{
    init();
    if (!slots || !text || !*text || a <= 0) return;
    const float v[13] = { st->font, st->px, st->side, st->cx, st->cy, st->radius, st->angle, st->max_sweep, st->spacing, c.r, c.g, c.b, a };
#if GFX_SCALED
    // reference px → the panel: every length of the style at its scale (the angles stay)
    fig_curved_style_t ps = *st;
    ps.px *= FIG_REF_K; ps.cx = gfx_px(ps.cx); ps.cy = gfx_px(ps.cy); ps.radius = gfx_px(ps.radius); ps.spacing *= FIG_REF_K;
    st = &ps;
#endif
    metrics_t m = metrics(st);
    char buf[160];
    const char *s = fit(st, &m, text, buf, sizeof buf);
    stbtt_fontinfo *fi = font(st->font);
    float total = width(st, &m, s, NULL), dir = st->side == FIG_CURVED_TOP ? 1 : -1;
    float th0 = st->angle * (PI / 180) - dir * total / 2 / m.rb;
    // (the semantics tree is in the 466 reference space: the style's lengths, on the panel here, back over FIG_REF_K)
    FIG_SEM(host_sem_curved(s, st->cx / FIG_REF_K, st->cy / FIG_REF_K, (st->side == FIG_CURVED_TOP ? m.rb + st->px * 0.8f : m.rb + st->px * 0.2f) / FIG_REF_K,
                            st->px / FIG_REF_K, th0 * 180 / PI, (th0 + dir * total / m.rb) * 180 / PI, a));
    // the frame's hash (gfx.h), over its band: an em and a half each side of the baseline and of its ends
    const float pad = 1.5f * st->px / m.rb;
    shape_op_arc(st->cx, st->cy, m.rb, 3 * st->px, th0 - pad * dir, th0 + dir * (total / m.rb + pad));
    gfx_hash_f(80, v, 13);
    gfx_hash_bytes(text, strlen(text));
    if (gfx_op_skip()) return;
    int cr = (int)(fminf(fmaxf(c.r, 0), 1) * 255 + 0.5f), cg = (int)(fminf(fmaxf(c.g, 0), 1) * 255 + 0.5f);
    int cb = (int)(fminf(fmaxf(c.b, 0), 1) * 255 + 0.5f), a256 = (int)(fminf(a, 1) * 256);
    float pen = 0;
    uint32_t prev = 0;
    while (*s) {
        uint32_t cp = utf8(&s);
        if (prev) pen += stbtt_GetCodepointKernAdvance(fi, (int)prev, (int)cp) * m.sc + st->spacing;
        int adv_u, lsb;
        stbtt_GetCodepointHMetrics(fi, (int)cp, &adv_u, &lsb);
        float adv = adv_u * m.sc;
        // the glyph's middle on the baseline circle, and the tangent there
        float th = th0 + dir * (pen + adv / 2) / m.rb;
        float phi = th + dir * (PI / 2);
        float bx = st->cx + m.rb * cosf(th), by = st->cy + m.rb * sinf(th);
        float ox = bx - cosf(phi) * adv / 2, oy = by - sinf(phi) * adv / 2;   // its origin, half an advance back
        if (cp != ' ') {
            float t = phi / TAU;
            int ab = (int)lroundf((t - floorf(t)) * ANGLES) & (ANGLES - 1);
            int ix = (int)floorf(ox), iy = (int)floorf(oy);
            int sx = (int)lroundf((ox - ix) * 4), sy = (int)lroundf((oy - iy) * 4);
            if (sx == 4) { sx = 0; ix++; }
            if (sy == 4) { sy = 0; iy++; }
            blit(glyph(st->font, m.size4, cp, ab, sx, sy), ix, iy, cr, cg, cb, a256);
        }
        pen += adv;
        prev = cp;
    }
}

void fig_text_arc(const fig_text_style_t *t, const char *s, const fig_xf_t *f, float cx, float cy, float r, float deg, fig_color_t c, float a)
{
    init();
    const bool low = sinf(deg * (PI / 180)) > -0.01f;
    fig_curved_style_t st = { t->font, t->size * f->k, low ? FIG_CURVED_BOTTOM : FIG_CURVED_TOP, FIG_X(f, cx), FIG_Y(f, cy), 1000, deg, 0, t->tracking * f->k };
    const float base = r * f->k + (low ? 0.5f : -0.5f) * fig_text_cap_height(t) * f->k;    // the baseline's radius
    // a numeral or two, straight within a pixel of the arc: one upright picture of it, turned. No glyph is rasterised for its
    // angle, so a ring of them can turn, and the face shrink, at every frame
    const fig_text_layer_t *l = fig_text_layer(t, s, 0, 1, FIG_TEXT_LEFT);
    const float w = l ? l->box_w * f->k : 1e9f;
    if (l && !l->nemoji && w * w < 8 * base) {
        const float th = deg * (PI / 180), dir = low ? -1 : 1, half = w / 2 / base, pad = 1.5f * st.px / base, rb = gfx_px(base);
        const float v[] = { t->font, st.px, st.cx, st.cy, base, deg, c.r, c.g, c.b, a };
        FIG_SEM(host_sem_curved(s, st.cx, st.cy, base + st.px * (low ? 0.2f : 0.8f), st.px, (th - dir * half) * 180 / PI, (th + dir * half) * 180 / PI, a));
        shape_op_arc(gfx_px(st.cx), gfx_px(st.cy), rb, gfx_px(3 * st.px), th - half - pad, th + half + pad);
        gfx_hash_f(81, v, 10);
        gfx_hash_bytes(s, strlen(s));
        if (!gfx_op_skip())
            text__layer_turned(l, l->box_w / 2, floorf(fig_text_baseline(t) + 0.5f), gfx_px(st.cx) + rb * cosf(th), gfx_px(st.cy) + rb * sinf(th),
                               gfx_px(f->k), th + dir * (PI / 2), c, a);
        return;
    }
    st.radius += base - metrics(&st).rb;
    fig_curved_draw(&st, s, c, a);
}
