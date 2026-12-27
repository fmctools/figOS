#include "fig_os.h"
#include "text.h"
#include "esp_timer.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

// stb_truetype allocates only while it rasterises (outline points, edges, the active-edge list). That goes to a
// scratch arena reset before each glyph; anything bigger than the arena falls back to the PSRAM heap.
static void *scratch_alloc(size_t n);
static void scratch_free(void *p);
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_malloc(x, u) ((void)(u), scratch_alloc(x))
#define STBTT_free(x, u) ((void)(u), scratch_free(x))
// no aborts: its asserts are its own debugging (a sliver of an edge out of place) and "no memory", which its code then
// handles (the glyph stays blank). One of those restarted the watch
#define STBTT_assert(x) ((void)0)
#include "third_party/stb_truetype.h"

#define PSRAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

// Coverage gamma, applied once when a glyph is rasterised: cov' = 255 · (cov / 255)^(1 / TEXT_GAMMA).
// The frame blends in sRGB values, so a half-covered pixel of white on black comes out at 128, which the eye reads as
// much darker than half (linear-light blending would give ~188): stems look thin and light. 1.6 (cov' = cov^0.625)
// puts a half-covered pixel at ~165, between the two: stems keep their weight without the bloat of full correction
// (2.2) on small sizes. Tuned for light text on black (Wear is dark only); dark text on light would come out bold.
// To be judged on the panel (PLAN risk 4), not in screenshots.
#define TEXT_GAMMA 1.6f

static const char *TAG = "text";

// ----- fonts -----

typedef struct {
    stbtt_fontinfo info;
    bool ok;
    int ascent, descent, upem;        // font units (descent positive)
    int cap;                          // cap height: the top of 'H' (font units)
    uint32_t ckrn;                    // offset of the class-kerning table in the font data, 0 if none
    uint16_t lgi[256];                // glyph index of each Latin-1 codepoint (0xFFFF: not looked up yet)
} font_t;

static font_t *fonts;                 // TF_COUNT of them, in PSRAM
static uint8_t *gamma_lut;            // 256 entries, in PSRAM
static uint8_t *scratch;              // the rasteriser's arena
static size_t scratch_used;
// the active edges alone are asked for 2,000 at a time, 28 bytes each on a 32-bit chip: with 48 KB every new glyph took
// 56 KB from the heap, and there was no glyph (then an abort) without a free block that big
#define SCRATCH_BYTES (88 * 1024)

static void *scratch_alloc(size_t n)
{
    n = (n + 7) & ~(size_t)7;
    if (scratch && scratch_used + n <= SCRATCH_BYTES) {
        void *p = scratch + scratch_used;
        scratch_used += n;
        return p;
    }
    return heap_caps_malloc(n, PSRAM);
}

static void scratch_free(void *p)
{
    if (p && !(scratch && (uint8_t *)p >= scratch && (uint8_t *)p < scratch + SCRATCH_BYTES)) heap_caps_free(p);
}

static void init(void);
static void glyphs_init(void);
static bool layers_init(void);

// curved_text.c rasterises with the same stb_truetype: its glyphs start on an empty scratch too. Without this they
// filled it (nothing of theirs reset it) and then took every outline and edge list from the heap
void text__scratch_reset(void) { scratch_used = 0; }
void *text__scratch(size_t n)
{
    init();
    return scratch && scratch_used + n + 7 <= SCRATCH_BYTES ? scratch_alloc(n) : NULL;
}


static bool ready;

static void init(void)
{
    if (ready) return;
    ready = true;
    fonts = heap_caps_calloc(TF_COUNT, sizeof(font_t), PSRAM);
    scratch = heap_caps_malloc(SCRATCH_BYTES, PSRAM);
    gamma_lut = heap_caps_malloc(256, PSRAM);
    if (!fonts || !scratch || !gamma_lut) { ESP_LOGE(TAG, "no memory for the fonts"); return; }
    for (int i = 0; i < TF_COUNT; i++) {
        font_t *f = &fonts[i];
        const uint8_t *d = text_fonts[i].data;
        f->ok = stbtt_InitFont(&f->info, d, stbtt_GetFontOffsetForIndex(d, 0)) != 0;
        if (!f->ok) { ESP_LOGE(TAG, "font %s didn't load", text_fonts[i].name); continue; }
        int a, de, g;
        stbtt_GetFontVMetrics(&f->info, &a, &de, &g);
        f->ascent = a; f->descent = -de;
        int bx0, by0, bx1, by1;
        f->cap = stbtt_GetCodepointBox(&f->info, 'H', &bx0, &by0, &bx1, &by1) ? by1 : a * 7 / 10;
        f->upem = ttUSHORT(f->info.data + f->info.head + 18);
        f->ckrn = stbtt__find_table(f->info.data, f->info.fontstart, "CKRN");
        if (f->ckrn && ttUSHORT(f->info.data + f->ckrn) != 1) f->ckrn = 0;
        memset(f->lgi, 0xFF, sizeof f->lgi);
    }
    for (int i = 0; i < 256; i++) gamma_lut[i] = (uint8_t)lroundf(255.0f * powf(i / 255.0f, 1.0f / TEXT_GAMMA));
    glyphs_init();
    layers_init();
}

// ----- colour glyphs (emoji): from a board's source (text_emoji_source), for what no font has -----

#define TF_EMOJI 255                  // a placed glyph's font id when it is one (its gi: the codepoint)
static const text_emoji_t *emo;
struct fig__text_emoji { uint32_t cp; int16_t x, y; uint16_t q; };   // in a layer: its top-left from the box's, raster px

// its side and advance at a size in ¼ px, and its top from the baseline (it sits a little below, as text's descenders)
static inline int emoji_side(int q) { int s = (int)lroundf(q / 4.0f * 1.12f); return s < 1 ? 1 : s; }
static inline float emoji_adv(int q) { return emoji_side(q) + q / 4.0f * 0.12f; }
static inline int emoji_top(int q) { return -(int)lroundf(emoji_side(q) * 0.84f); }

// characters that only shape what's around them (variation selectors, the joiner, skin tones, tags): no room, no ink
static inline bool invisible(uint32_t cp)
{
    return cp == 0x200D || (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0000 && cp <= 0xE007F);
}

void *text__font(int id) { init(); return &fonts[id].info; }
static inline font_t *font_of(int id) { return (unsigned)id < TF_COUNT && fonts && fonts[id].ok ? &fonts[id] : NULL; }

static int glyph_index(font_t *f, uint32_t cp)
{
    if (cp < 256) {
        if (f->lgi[cp] == 0xFFFF) f->lgi[cp] = (uint16_t)stbtt_FindGlyphIndex(&f->info, (int)cp);
        return f->lgi[cp];
    }
    return stbtt_FindGlyphIndex(&f->info, (int)cp);
}

// Kerning between two glyphs of one font, in font units.
static int kern(font_t *f, int g1, int g2)
{
    if (!f->ckrn) return f->info.kern || f->info.gpos ? stbtt_GetGlyphKernAdvance(&f->info, g1, g2) : 0;
    uint8_t *t = f->info.data + f->ckrn;
    int n = ttUSHORT(t + 2), R = ttUSHORT(t + 6), shift = t[8];
    if (g1 >= n || g2 >= n) return 0;
    int l = t[10 + g1], r = t[10 + n + g2];
    if (!l || !r) return 0;
    return (int)(int8_t)t[10 + 2 * n + l * R + r] * (1 << shift);
}

// A size in quarter pixels, so sizes that animate don't make a new set of glyphs for every frame.
static inline int size_q(float px) { int q = (int)lroundf(px * 4); return q < 1 ? 1 : q > 4095 ? 4095 : q; }
static inline float em_scale(font_t *f, int q) { return (q / 4.0f) / f->upem; }

// ----- UTF-8 -----

/// The next codepoint of s (stopping at end or a NUL); malformed bytes come out as U+FFFD, one at a time.
static const char *utf8_next(const char *s, const char *end, uint32_t *cp)
{
    const uint8_t *p = (const uint8_t *)s, *e = (const uint8_t *)end;
    uint32_t c = *p++;
    int more = c < 0x80 ? 0 : c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
    if (more < 0) { *cp = 0xFFFD; return (const char *)p; }
    c &= more == 3 ? 0x07 : more == 2 ? 0x0F : more == 1 ? 0x1F : 0x7F;
    for (int i = 0; i < more; i++) {
        if (p >= e || (*p & 0xC0) != 0x80) { *cp = 0xFFFD; return (const char *)p; }
        c = (c << 6) | (*p++ & 0x3F);
    }
    if ((more == 2 && c < 0x800) || (more == 3 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c < 0xE000))
        c = 0xFFFD;
    *cp = c;
    return (const char *)p;
}

static inline const char *end_of(const char *s, int n) { return n < 0 ? s + strlen(s) : s + strnlen(s, (size_t)n); }

// ----- glyph cache: open addressing, bitmaps in a two-half arena -----
//
// A glyph's bitmap goes into the newer half of the arena. When that half is full, the older half's glyphs are
// dropped (the table rebuilt without them), the older half becomes the newer one and fills again. A glyph found in
// the older half is copied into the newer (if it fits), so glyphs in use survive a flip. No malloc or free per glyph,
// no fragmentation; the cost of a flip is re-rasterising what hasn't been used since the one before.
//
// Key (64 bits): font id (8) | size in ¼ px (12) | horizontal position in ¼ px (2) | glyph index (16) | valid bit.
// The old cache packed (codepoint, font, size) into 32 bits with 2 bits for the font, so a fifth font aliased the
// first; glyph indices (not codepoints) also keep the tabular figures and the fallback font apart.

// Curved text and the icons keep their pictures here too (text.h, text__pic): bit 61 or 60 of the key.

typedef text__pic_t gslot_t;

#define GSLOTS 2048                   // a power of two; rebuilt (as a flip) past 3/4 full
#define GPROBE 32
#define ARENA_HALF (192 * 1024)

static gslot_t *gtab;                 // the table
static uint8_t *arena[2];
static size_t arena_used;             // in the newer half
static int newer, gcount;
static text_stats_t st_counts;
volatile int64_t text_raster_us; volatile int text_raster_n;   // rasterising glyphs (gfx logs slow frames with it)

static void glyphs_init(void)
{
    gtab = heap_caps_calloc(GSLOTS, sizeof(gslot_t), PSRAM);
    arena[0] = heap_caps_malloc(ARENA_HALF, PSRAM);
    arena[1] = heap_caps_malloc(ARENA_HALF, PSRAM);
    if (!gtab || !arena[0] || !arena[1]) ESP_LOGE(TAG, "no memory for the glyph cache");
}

static inline uint32_t mix(uint64_t k)
{
    k ^= k >> 33; k *= 0xff51afd7ed558ccdULL; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ULL; k ^= k >> 33;
    return (uint32_t)k;
}

static gslot_t *slot_for(gslot_t *tab, uint64_t key)
{
    uint32_t h = mix(key);
    for (int i = 0; i < GPROBE; i++) {
        gslot_t *s = &tab[(h + i) & (GSLOTS - 1)];
        if (!s->key || s->key == key) return s;
    }
    return NULL;
}

/// Drop the older half: rebuild the table with the newer half's glyphs only, and start filling the older half.
static void flip(void)
{
    // the newer half's, set aside in the scratch (past what a glyph being made holds there) and put back into an empty table
    const size_t was = scratch_used;
    int n = 0, kept = 0;
    for (int i = 0; i < GSLOTS; i++) n += gtab[i].key && gtab[i].half == newer;
    gslot_t *keep = scratch_alloc((size_t)n * sizeof(gslot_t));      // (NULL: no room, and they are all made again)
    for (int i = 0, k = 0; keep && i < GSLOTS; i++) if (gtab[i].key && gtab[i].half == newer) keep[k++] = gtab[i];
    memset(gtab, 0, GSLOTS * sizeof(gslot_t));
    for (int i = 0; keep && i < n; i++) {
        gslot_t *d = slot_for(gtab, keep[i].key);
        if (d) { *d = keep[i]; kept++; }
    }
    scratch_free(keep);
    scratch_used = was;
    gcount = kept;
    newer ^= 1;
    arena_used = 0;
    st_counts.glyph_flips++;
}

static uint8_t *arena_alloc(size_t n, bool may_flip)
{
    n = (n + 3) & ~(size_t)3;
    if (n > ARENA_HALF) return NULL;
    if (arena_used + n > ARENA_HALF) {
        if (!may_flip) return NULL;
        flip();
    }
    uint8_t *p = arena[newer] + arena_used;
    arena_used += n;
    return p;
}

const text__pic_t *text__pic(uint64_t key)
{
    init();
    if (!gtab || !arena[0] || !arena[1]) return NULL;
    key |= 1ULL << 63;
    gslot_t *s = slot_for(gtab, key);
    if (!s || s->key != key) { st_counts.glyph_misses++; return NULL; }
    st_counts.glyph_hits++;
    if (s->half != newer && s->w > 0) {       // in use again: into the newer half, if there's room without a flip
        size_t n = (size_t)s->w * s->h * (key >> 62 & 1 ? 4 : 1);
        uint8_t *p = arena_alloc(n, false);
        if (p) { memcpy(p, s->bm, n); s->bm = p; s->half = newer; }
    }
    return s;
}

const text__pic_t *text__pic_new(uint64_t key, int w, int h, int ox, int oy)
{
    init();
    if (!gtab || !arena[0] || !arena[1]) return NULL;
    key |= 1ULL << 63;
    if (gcount >= GSLOTS * 3 / 4) flip();           // the table's getting full: drop the older half's
    uint8_t *bm = NULL;
    if (w > 0 && h > 0 && !(bm = arena_alloc((size_t)w * h, true))) return NULL;   // (may flip: the slot is looked up after)
    gslot_t *s = slot_for(gtab, key);
    if (!s) { flip(); s = slot_for(gtab, key); }    // a long probe run: rebuild (bm, if any, stays until the next)
    if (!s) return NULL;
    if (!s->key) gcount++;
    int half = bm ? (bm >= arena[1] && bm < arena[1] + ARENA_HALF) : newer;   // the half its bitmap is in
    *s = (gslot_t){ key, bm, (int16_t)w, (int16_t)h, (int16_t)ox, (int16_t)oy, (uint8_t)half };
    return s;
}

/// A glyph's bitmap at this size and quarter-pixel position (w or h 0: nothing to draw). Good until the next call.
static const gslot_t *glyph(int fid, int gi, int q, int phase)
{
    static gslot_t none;
    font_t *f = font_of(fid);
    if (!f || !gtab || !arena[0] || !arena[1]) return &none;
    uint64_t key = (uint64_t)fid << 32 | (uint64_t)q << 20 | (uint64_t)phase << 16 | (uint32_t)gi;
    const gslot_t *s = text__pic(key);
    if (s) return s;
    float sc = em_scale(f, q), sx = phase / 4.0f;
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBoxSubpixel(&f->info, gi, sc, sc, sx, 0, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || (size_t)w * h > ARENA_HALF) w = h = 0;
    s = text__pic_new(key, w, h, x0, y0);
    if (!s) return &none;
    uint8_t *bm = s->bm;
    if (bm) {
        scratch_used = 0;
        int64_t tr0 = esp_timer_get_time();
#ifdef HOST
        { extern void host_sem_time(bool); host_sem_time(true); }   // (tools/host prices a glyph at the board's cost instead)
#endif
        stbtt_MakeGlyphBitmapSubpixel(&f->info, bm, w, h, w, sc, sc, sx, 0, gi);
        text_raster_us += esp_timer_get_time() - tr0; text_raster_n++;
        for (int i = 0; i < w * h; i++) bm[i] = gamma_lut[bm[i]];
#ifdef HOST
        { extern void host_sem_time(bool); host_sem_time(false); }
#endif
    }
    return s;
}

/// An emoji at a size in ¼ px: side × side premultiplied R G B A, resampled from the source (supersampled bilinear).
static const gslot_t *emoji_glyph(uint32_t cp, int q)
{
    static gslot_t none;
    if (!emo || !gtab || !arena[0] || !arena[1]) return &none;
    uint64_t key = 1ULL << 63 | 1ULL << 62 | (uint64_t)q << 32 | cp;
    const gslot_t *was = text__pic(key);
    if (was) return was;
    int S = emo->side, D = emoji_side(q);
    if (S <= 0 || S > 128 || D > 256) return &none;
    scratch_used = 0;
    uint32_t *src = scratch_alloc((size_t)S * S * 4);
    if (!src) return &none;
    bool got = emo->pixels(cp, src);
    if (gcount >= GSLOTS * 3 / 4) flip();
    uint8_t *bm = got ? arena_alloc((size_t)D * D * 4, true) : NULL;
    gslot_t *s = slot_for(gtab, key);
    if (!s) { flip(); s = slot_for(gtab, key); }
    if (!s) { scratch_free(src); return &none; }
    if (bm) {
        for (int i = 0; i < S * S; i++) {            // premultiplied, so the edges don't fringe when resampled
            uint32_t v = src[i], a = v >> 24;
            src[i] = a << 24 | ((v >> 16 & 255) * a + 127) / 255 << 16 | ((v >> 8 & 255) * a + 127) / 255 << 8 |
                     ((v & 255) * a + 127) / 255;
        }
        int n = (S + D - 1) / D;                      // taps a side: 1 when enlarged, more when shrunk
        float step = (float)S / D;
        for (int y = 0; y < D; y++)
            for (int x = 0; x < D; x++) {
                uint32_t acc[4] = { 0, 0, 0, 0 };
                for (int j = 0; j < n; j++)
                    for (int i = 0; i < n; i++) {
                        float sx = (x + (i + 0.5f) / n) * step - 0.5f, sy = (y + (j + 0.5f) / n) * step - 0.5f;
                        int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
                        int fx = (int)((sx - x0) * 256), fy = (int)((sy - y0) * 256);
                        for (int c = 0; c < 4; c++) {
                            int sh = c == 3 ? 24 : 16 - 8 * c;
                            #define PX(xx, yy) ((xx) < 0 || (yy) < 0 || (xx) >= S || (yy) >= S ? 0 : (int)(src[(yy) * S + (xx)] >> sh & 255))
                            int top = PX(x0, y0) * (256 - fx) + PX(x0 + 1, y0) * fx;
                            int bot = PX(x0, y0 + 1) * (256 - fx) + PX(x0 + 1, y0 + 1) * fx;
                            #undef PX
                            acc[c] += (uint32_t)((top * (256 - fy) + bot * fy + (1 << 15)) >> 16);
                        }
                    }
                uint8_t *o = bm + (y * D + x) * 4;
                for (int c = 0; c < 4; c++) o[c] = (uint8_t)((acc[c] + n * n / 2) / (n * n));
            }
    }
    scratch_free(src);
    if (!s->key) gcount++;
    int half = bm ? (bm >= arena[1] && bm < arena[1] + ARENA_HALF) : newer;
    int16_t side = bm ? (int16_t)D : 0;
    *s = (gslot_t){ key, bm, side, side, 0, (int16_t)emoji_top(q), (uint8_t)half };
    return s;
}

static uint8_t *emoji_row;            // one scaled row of an emoji (FIG_W × 4)

/// An emoji's glyph with its top-left at (x, y) panel px, scaled k (nearest: a layer while it moves).
static void emoji_draw_px(const gslot_t *g, float x, float y, float k, int al)
{
    if (g->w <= 0 || g->h <= 0 || al <= 0) return;
    if (fabsf(k - 1) < 1e-4f) {
        int gx = (int)floorf(x + 0.5f), gy = (int)floorf(y + 0.5f);
        gfx_touch(gx, gy, gx + g->w, gy + g->h);
        for (int j = 0; j < g->h; j++) gfx_rgba_row(gx, gy + j, g->bm + j * g->w * 4, g->w, al);
        return;
    }
    if (!emoji_row || !(k > 0.01f)) return;
    int x0 = (int)floorf(x), y0 = (int)floorf(y), x1 = (int)ceilf(x + g->w * k), y1 = (int)ceilf(y + g->h * k);
    if (x0 < 0) x0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (x0 >= x1) return;
    gfx_touch(x0, y0, x1, y1);
    for (int dy = y0; dy < y1; dy++) {
        int sy = (int)((dy + 0.5f - y) / k);
        if (sy < 0 || sy >= g->h) continue;
        for (int dx = x0; dx < x1; dx++) {
            int sx = (int)((dx + 0.5f - x) / k);
            const uint8_t *s = sx >= 0 && sx < g->w ? g->bm + (sy * g->w + sx) * 4 : NULL;
            uint8_t *o = emoji_row + (dx - x0) * 4;
            if (s) memcpy(o, s, 4); else memset(o, 0, 4);
        }
        gfx_rgba_row(x0, dy, emoji_row, x1 - x0, al);
    }
}

/// A layer's emoji, the layer's box top-left at (x, y) panel px, scaled k.
static void emoji_layer_px(const fig_text_layer_t *l, float x, float y, float k, int al)
{
    for (int i = 0; i < l->nemoji; i++) {
        const struct fig__text_emoji *e = &l->emoji[i];
        emoji_draw_px(emoji_glyph(e->cp, e->q), x + e->x * k, y + e->y * k, k, al);
    }
}

void text_emoji_source(const text_emoji_t *src)
{
    emo = src;
    text_flush();
}

// ----- runs: a line's glyphs, one after another -----

typedef struct {
    int fid, gi;
    float x;          // where the glyph's origin sits (tracking's first half included), px from the run's start
} placed_t;

typedef void (*place_fn)(void *ctx, const placed_t *g, int q);

/// Lays out s[0…n) (n < 0: to the NUL) and calls place for each glyph (if place isn't NULL). Returns the width.
static float run(const fig_text_style_t *st, const char *s, int n, place_fn place, void *ctx)
{
    init();
    font_t *f = font_of(st->font), *fb = font_of(TF_MONO);
    if (!f || !s) return 0;
    int q = size_q(st->size);
    float sc = em_scale(f, q), scb = fb ? em_scale(fb, q) : 0, pen = 0, tr = st->tracking;
    const char *e = end_of(s, n);
    int prev = -1;
    while (s < e) {
        uint32_t cp;
        s = utf8_next(s, e, &cp);
        if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || invisible(cp)) continue;   // control characters take no room
        int fid = st->font, gi = glyph_index(f, cp);
        font_t *gf = f;
        float gsc = sc;
        if (!gi && fb && f != fb) {
            int g2 = glyph_index(fb, cp);
            if (g2) { fid = TF_MONO; gi = g2; gf = fb; gsc = scb; }
        }
        if (!gi && emo && cp >= 0x80 && emo->has(cp)) {
            if (place) {
                placed_t g = { TF_EMOJI, (int)cp, pen + tr / 2 };
                place(ctx, &g, q);
            }
            pen += emoji_adv(q) + tr;
            prev = -1;
            continue;
        }
        if (prev >= 0 && gf == f && fid == st->font) pen += kern(f, prev, gi) * sc;
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&gf->info, gi, &adv, &lsb);
        if (place) {
            placed_t g = { fid, gi, pen + tr / 2 };
            place(ctx, &g, q);
        }
        pen += adv * gsc + tr;
        prev = fid == st->font ? gi : -1;
    }
    return pen;
}

float fig_text_width_n(const fig_text_style_t *st, const char *s, int n) { return run(st, s, n, NULL, NULL); }
float fig_text_width(const fig_text_style_t *st, const char *s) { return run(st, s, -1, NULL, NULL); }

static inline uint32_t rgb8(fig_color_t c)
{
    int r = (int)lroundf(fminf(fmaxf(c.r, 0), 1) * 255), g = (int)lroundf(fminf(fmaxf(c.g, 0), 1) * 255);
    int b = (int)lroundf(fminf(fmaxf(c.b, 0), 1) * 255);
    return (uint32_t)(r << 16 | g << 8 | b);
}
static inline int alpha256(float a) { return a <= 0 ? 0 : a >= 1 ? 256 : (int)(a * 256 + 0.5f); }

/// Splits a pen position into a whole pixel and a quarter-pixel phase.
static inline void snap(float x, int *ix, int *phase)
{
    int q = (int)floorf(x * 4 + 0.5f);
    *ix = q >> 2;            // (arithmetic shift: floor for negatives too)
    *phase = q & 3;
}

// drawing straight into the frame
typedef struct { float x; int y; uint32_t c; int a; } draw_ctx;

static void place_frame(void *vctx, const placed_t *p, int q)
{
    draw_ctx *d = vctx;
    int ix, ph;
    snap(d->x + p->x, &ix, &ph);
    if (p->fid == TF_EMOJI) {
        const gslot_t *g = emoji_glyph((uint32_t)p->gi, q);
        emoji_draw_px(g, (float)ix, (float)(d->y + g->oy), 1, d->a);
        return;
    }
    const gslot_t *g = glyph(p->fid, p->gi, q, ph);
    if (g->w <= 0 || g->h <= 0) return;
    int gx = ix + g->ox, gy = d->y + g->oy;
    gfx_touch(gx, gy, gx + g->w, gy + g->h);
    for (int j = 0; j < g->h; j++) gfx_cov_row(gx, gy + j, g->bm + j * g->w, g->w, d->c, d->a);
}

float fig_text_draw_n(const fig_text_style_t *st, float x, float y, const char *s, int n, fig_color_t c, float a)
{
    draw_ctx d = { x, (int)floorf(y + 0.5f), rgb8(c), alpha256(a) };
    if (d.a == 0) return run(st, s, n, NULL, NULL);
    {   // the frame's hash (gfx.h): the style, the string, where, the colour
        const float v[10] = { st->font, st->size, st->line, st->tracking, x, (float)d.y, c.r, c.g, c.b, a };
        const float w = run(st, s, n, NULL, NULL), em = st->size;
        gfx_op(gfx_px(x - em / 2), gfx_px(y - 1.5f * em), gfx_px(x + w + em / 2), gfx_px(y + em));
        gfx_hash_f(70, v, 10);
        gfx_hash_bytes(s, n < 0 ? strlen(s) : strnlen(s, (size_t)n));
        if (gfx_op_skip()) return w;
    }
#if GFX_SCALED
    {   // reference px → the panel: the style and the pen at its scale, rasterised there (the width given back in reference px)
        fig_text_style_t ps = fig_text_scaled(st, FIG_REF_K);
        d.x = gfx_px(x); d.y = (int)floorf(gfx_px(y) + 0.5f);
        return run(&ps, s, n, place_frame, &d) / FIG_REF_K;
    }
#endif
    return run(st, s, n, place_frame, &d);
}

float fig_text_draw(const fig_text_style_t *st, float x, float y, const char *s, fig_color_t c, float a)
{
    return fig_text_draw_n(st, x, y, s, -1, c, a);
}

// ----- metrics and styles -----

float fig_text_ascent(const fig_text_style_t *st)
{
    init();
    font_t *f = font_of(st->font);
    return f ? f->ascent * em_scale(f, size_q(st->size)) : 0;
}

float fig_text_descent(const fig_text_style_t *st)
{
    init();
    font_t *f = font_of(st->font);
    return f ? f->descent * em_scale(f, size_q(st->size)) : 0;
}

float fig_text_cap_height(const fig_text_style_t *st)
{
    init();
    font_t *f = font_of(st->font);
    return f ? f->cap * em_scale(f, size_q(st->size)) : 0;
}

float fig_text_baseline(const fig_text_style_t *st)
{
    // Compose's LineHeightStyle.Alignment.Proportional: the room the line height adds (or takes) is shared by ascent
    // and descent in proportion
    float a = fig_text_ascent(st), d = fig_text_descent(st);
    return a + d > 0 ? st->line * a / (a + d) : 0;
}

fig_text_style_t fig_text_scaled(const fig_text_style_t *st, float k)
{
    return (fig_text_style_t){ st->font, st->size * k, st->line * k, st->tracking * k };
}

fig_text_style_t fig_text_mono(const fig_text_style_t *st) { return (fig_text_style_t){ TF_MONO, st->size, st->line, 0 }; }

// ----- wrapping -----

static const char ELLIPSIS[] = "\xE2\x80\xA6";   // …

static inline bool is_space(char c) { return c == ' '; }

/// The longest prefix of s[0…n) (whole codepoints) no wider than w. At least one codepoint when must is set.
static int fit_chars(const fig_text_style_t *st, const char *s, int n, float w, bool must)
{
    const char *p = s, *e = s + n, *ok = s;
    while (p < e) {
        uint32_t cp;
        const char *q = utf8_next(p, e, &cp);
        if (run(st, s, (int)(q - s), NULL, NULL) > w) break;
        ok = p = q;
    }
    if (ok == s && must && n > 0) { uint32_t cp; ok = utf8_next(s, e, &cp); }
    return (int)(ok - s);
}

int fig_text_wrap(const fig_text_style_t *st, const char *s, float top, const fig_text_box_t *box, fig_text_line_t *lines, int cap)
{
    if (!s || cap <= 0) return 0;
    int max = box->max_lines > 0 && box->max_lines < cap ? box->max_lines : cap;
    // each line's span first: where the box stops having room, the text stops (and the line before ends in …)
    float x0s[16], x1s[16];
    if (max > 16) max = 16;
    for (int i = 0; i < max; i++) {
        float lt = top + i * st->line;
        x0s[i] = box->x0; x1s[i] = box->x1;
        if (box->span && !box->span(box->ctx, i, lt, lt + st->line, &x0s[i], &x1s[i])) { max = i; break; }
        if (x1s[i] < x0s[i]) x1s[i] = x0s[i];
    }
    const char *p = s, *end = s + strlen(s);
    float ew = fig_text_width(st, ELLIPSIS);
    int n = 0;
    while (n < max && p < end) {
        while (p < end && is_space(*p)) p++;
        if (p >= end) break;
        float w = x1s[n] - x0s[n];
        bool last = n == max - 1;
        // the longest run of whole words that fits
        const char *brk = NULL, *q = p;
        for (;;) {
            const char *e = q;
            while (e < end && !is_space(*e) && *e != '\n') e++;
            if (run(st, p, (int)(e - p), NULL, NULL) > w) {
                if (!brk) brk = p + fit_chars(st, p, (int)(e - p), w, true);   // one word longer than the line
                break;
            }
            brk = e;
            if (e >= end || *e == '\n') break;
            q = e + 1;
            while (q < end && is_space(*q)) q++;
            if (q >= end || *q == '\n') { brk = q; break; }
        }
        const char *le = brk;
        while (le > p && is_space(le[-1])) le--;
        const char *rest = brk;
        while (rest < end && is_space(*rest)) rest++;
        if (rest < end && *rest == '\n') rest++;
        fig_text_line_t *L = &lines[n];
        L->s = p; L->n = (int)(le - p); L->x0 = x0s[n]; L->x1 = x1s[n]; L->ellipsis = false;
        if (last && rest < end) {
            // more to say than room: the line that fits with … after it
            L->n = fit_chars(st, p, L->n, w - ew, false);
            while (L->n > 0 && is_space(p[L->n - 1])) L->n--;
            L->ellipsis = true;
        }
        L->width = run(st, L->s, L->n, NULL, NULL) + (L->ellipsis ? ew : 0);
        n++;
        p = rest;
    }
    return n;
}

static float align_x(const fig_text_line_t *L, fig_text_align_t al)
{
    return al == FIG_TEXT_LEFT ? L->x0 : al == FIG_TEXT_RIGHT ? L->x1 - L->width : (L->x0 + L->x1 - L->width) / 2;
}

int fig_text_draw_box(const fig_text_style_t *st, const char *s, float top, const fig_text_box_t *box, fig_text_align_t align, fig_color_t c,
                  float a)
{
    fig_text_line_t lines[8];
    int n = fig_text_wrap(st, s, top, box, lines, 8);
    float base = fig_text_baseline(st);
    for (int i = 0; i < n; i++) {
        float x = align_x(&lines[i], align), y = top + i * st->line + base;
        float w = fig_text_draw_n(st, x, y, lines[i].s, lines[i].n, c, a);
        if (lines[i].ellipsis) fig_text_draw(st, x + w, y, ELLIPSIS, c, a);
    }
    return n;
}

bool fig_text_span_circle(void *ctx, int line, float top, float bottom, float *x0, float *x1)
{
    (void)line;
    const fig_text_circle_t *c = ctx;
    float r = c->r - c->margin;
    // the narrowest chord over the box's height: at whichever edge is further from the centre (if the box straddles
    // the centre, the wider middle doesn't count)
    float dy = fmaxf(fabsf(top - c->cy), fabsf(bottom - c->cy));
    if (dy >= r) return false;
    float half = sqrtf(r * r - dy * dy);
    *x0 = c->cx - half; *x1 = c->cx + half;
    return true;
}

// ----- layers -----

typedef struct {
    bool used;
    uint32_t hash, tick;
    size_t bytes;
    uint8_t font;
    float size, line, tracking, wrap_w;
    float rk;                         // rasterised at this scale of its style (1; the panel's copy of a layer: FIG_REF_K)
    int16_t max_lines;
    uint8_t align;
    char *str;                        // the string, then the coverage, in one block
    fig_text_layer_t pub;
} layer_t;

#define LAYERS 128
static layer_t *layers;
static size_t layer_bytes;
static uint32_t layer_tick;
#if GFX_SCALED
// on a panel that isn't 466 px: each layer drawn has a copy rasterised at the panel's scale (laid out as the layer, so the
// lines break where they do in the reference space), kept in a pool of their own, so making one never drops a layer a
// caller holds (fig_text.h: a pointer is good until the next fig_text_layer call)
static layer_t *players;
static size_t player_bytes;
static uint32_t player_tick;
#endif
static uint8_t *row_buf;              // one scaled row
static int16_t *col_x0;               // a scaled draw's source column for each destination column, and its fraction
static uint8_t *col_fx;

static bool layers_init(void)
{
    layers = heap_caps_calloc(LAYERS, sizeof(layer_t), PSRAM);
#if GFX_SCALED
    players = heap_caps_calloc(LAYERS, sizeof(layer_t), PSRAM);
    if (!players) return false;
#endif
    row_buf = heap_caps_malloc(FIG_W, PSRAM);
    col_x0 = heap_caps_malloc(FIG_W * sizeof(int16_t), PSRAM);
    col_fx = heap_caps_malloc(FIG_W, PSRAM);
    emoji_row = heap_caps_malloc(FIG_W * 4, PSRAM);
    return layers && row_buf && col_x0 && col_fx;
}

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

static void layer_free_in(layer_t *l, size_t *bytes)
{
    if (!l->used) return;
    heap_caps_free(l->str);
    *bytes -= l->bytes;
    memset(l, 0, sizeof *l);
}
static void layer_free(layer_t *l) { layer_free_in(l, &layer_bytes); }

static layer_t *layer_oldest(layer_t *pool)
{
    layer_t *old = NULL;
    for (int i = 0; i < LAYERS; i++)
        if (pool[i].used && (!old || pool[i].tick < old->tick)) old = &pool[i];
    return old;
}

// rendering a layer: first the ink's bounds, then the glyphs into the bitmap
typedef struct { float x; int y; int x0, y0, x1, y1; uint8_t *bm; int w, h, bx, by; struct fig__text_emoji *emo; int nemo, emo_cap; } layer_ctx;

static void place_bounds(void *vctx, const placed_t *p, int q)
{
    layer_ctx *d = vctx;
    int ix, ph, a, b, c, e;
    snap(d->x + p->x, &ix, &ph);
    if (p->fid == TF_EMOJI) {
        d->nemo++;
        a = 0; b = emoji_top(q); c = emoji_side(q); e = b + c;
    } else {
        font_t *f = font_of(p->fid);
        stbtt_GetGlyphBitmapBoxSubpixel(&f->info, p->gi, em_scale(f, q), em_scale(f, q), ph / 4.0f, 0, &a, &b, &c, &e);
    }
    if (c <= a || e <= b) return;
    if (ix + a < d->x0) d->x0 = ix + a;
    if (d->y + b < d->y0) d->y0 = d->y + b;
    if (ix + c > d->x1) d->x1 = ix + c;
    if (d->y + e > d->y1) d->y1 = d->y + e;
}

static void place_layer(void *vctx, const placed_t *p, int q)
{
    layer_ctx *d = vctx;
    int ix, ph;
    snap(d->x + p->x, &ix, &ph);
    if (p->fid == TF_EMOJI) {                         // kept beside the coverage, drawn in colour over it
        if (d->nemo < d->emo_cap)
            d->emo[d->nemo++] = (struct fig__text_emoji){ (uint32_t)p->gi, (int16_t)ix, (int16_t)(d->y + emoji_top(q)), (uint16_t)q };
        return;
    }
    const gslot_t *g = glyph(p->fid, p->gi, q, ph);
    for (int j = 0; j < g->h; j++) {
        int y = d->y + g->oy + j - d->by;
        if (y < 0 || y >= d->h) continue;
        for (int i = 0; i < g->w; i++) {
            int x = ix + g->ox + i - d->bx;
            if (x < 0 || x >= d->w) continue;
            int v = g->bm[j * g->w + i];
            if (!v) continue;
            uint8_t *o = &d->bm[y * d->w + x];
            *o = (uint8_t)(*o + v - (*o * v + 127) / 255);   // two glyphs over one pixel: 1 − (1 − a)(1 − b)
        }
    }
}

/// A layer from its pool (the layers, or on a scaled panel the panel's copies): laid out with st, rasterised at st × rk.
static const fig_text_layer_t *layer_make(layer_t *pool, size_t *pool_bytes, uint32_t *tick, const fig_text_style_t *st,
                                          const char *s, float wrap_w, int max_lines, fig_text_align_t align, float rk)
{
    init();
    if (!pool || !s) return NULL;
    if (wrap_w <= 0) max_lines = 1;
    if (max_lines <= 0 || max_lines > 16) max_lines = 16;
    size_t slen = strlen(s);
    struct { uint8_t font, align; int16_t max_lines; float size, line, tracking, wrap_w; } k = {
        st->font, (uint8_t)align, (int16_t)max_lines, st->size, st->line, st->tracking, wrap_w };
    uint32_t h = fnv(fnv(2166136261u, &k, sizeof k), s, slen);
    if (rk != 1) h = fnv(h, &rk, sizeof rk);
    layer_t *free_slot = NULL;
    for (int i = 0; i < LAYERS; i++) {
        layer_t *l = &pool[i];
        if (!l->used) { if (!free_slot) free_slot = l; continue; }
        if (l->hash == h && l->font == k.font && l->align == k.align && l->max_lines == k.max_lines &&
            l->size == k.size && l->line == k.line && l->tracking == k.tracking && l->wrap_w == k.wrap_w &&
            l->rk == rk && strcmp(l->str, s) == 0) {
            l->tick = ++*tick;
            st_counts.layer_hits++;
            return &l->pub;
        }
    }
    st_counts.layer_misses++;

    // lay it out (in st's px), then rasterise at rk (rs: the style there; 1: st itself)
    fig_text_style_t rsv = fig_text_scaled(st, rk);
    const fig_text_style_t *rs = rk == 1 ? st : &rsv;
    fig_text_line_t lines[16];
    int n;
    float box_w;
    if (wrap_w > 0) {
        fig_text_box_t box = { 0, wrap_w, NULL, NULL, max_lines };
        n = fig_text_wrap(st, s, 0, &box, lines, 16);
        box_w = wrap_w;
    } else {
        lines[0] = (fig_text_line_t){ s, (int)slen, run(st, s, (int)slen, NULL, NULL), 0, 0, false };
        lines[0].x1 = lines[0].width;
        n = 1;
        box_w = lines[0].width;
    }
    float base = fig_text_baseline(st);
    layer_ctx d = { 0, 0, 1 << 30, 1 << 30, -(1 << 30), -(1 << 30), NULL, 0, 0, 0, 0, NULL, 0, 0 };
    for (int i = 0; i < n; i++) {
        d.x = align_x(&lines[i], align) * rk; d.y = (int)floorf((i * st->line + base) * rk + 0.5f);
        float w = run(rs, lines[i].s, lines[i].n, place_bounds, &d);
        if (lines[i].ellipsis) { float x = d.x; d.x += w; run(rs, ELLIPSIS, -1, place_bounds, &d); d.x = x; }
    }
    int w = d.x1 > d.x0 ? d.x1 - d.x0 : 0, hgt = d.y1 > d.y0 ? d.y1 - d.y0 : 0;
    int nemo = d.nemo;
    size_t ebytes = (size_t)nemo * sizeof(struct fig__text_emoji);
    size_t bytes = ((slen + 1 + 3) & ~(size_t)3) + ebytes + (size_t)w * hgt;
    if (bytes > TEXT_LAYER_BUDGET) return NULL;

    // room: the least recently used go
    while (*pool_bytes + bytes > TEXT_LAYER_BUDGET || !free_slot) {
        layer_t *old = layer_oldest(pool);
        if (!old) break;
        layer_free_in(old, pool_bytes);
        if (!free_slot) free_slot = old;
    }
    if (!free_slot) return NULL;
    // and when the heap has no block for it (the watch's is 2.9 MB, shared with the installed apps): a text that found
    // none wasn't drawn at all, and a list measured with it laid its row out too short
    char *blk;
    while (!(blk = heap_caps_malloc(bytes, PSRAM))) {
        layer_t *old = layer_oldest(pool);
        if (!old) return NULL;
        layer_free_in(old, pool_bytes);
    }
    memcpy(blk, s, slen + 1);
    struct fig__text_emoji *ev = (struct fig__text_emoji *)(blk + ((slen + 1 + 3) & ~(size_t)3));
    uint8_t *bm = (uint8_t *)ev + ebytes;
    memset(bm, 0, (size_t)w * hgt);
    d.bm = bm; d.w = w; d.h = hgt; d.bx = d.x0; d.by = d.y0;
    d.emo = ev; d.nemo = 0; d.emo_cap = nemo;
    for (int i = 0; i < n && w > 0 && hgt > 0; i++) {
        d.x = align_x(&lines[i], align) * rk; d.y = (int)floorf((i * st->line + base) * rk + 0.5f);
        float lw = run(rs, lines[i].s, lines[i].n, place_layer, &d);
        if (lines[i].ellipsis) { d.x += lw; run(rs, ELLIPSIS, -1, place_layer, &d); }
    }
    layer_t *l = free_slot;
    *l = (layer_t){ true, h, ++*tick, bytes, k.font, k.size, k.line, k.tracking, k.wrap_w, rk, k.max_lines, k.align,
                    blk, { (int16_t)w, (int16_t)hgt, (int16_t)(w ? d.x0 : 0), (int16_t)(hgt ? d.y0 : 0), box_w * rk,
                           n * st->line * rk, (int16_t)n, n > 0 && lines[n - 1].ellipsis, bm, ev, (int16_t)d.nemo } };
    *pool_bytes += bytes;
    return &l->pub;
}

const fig_text_layer_t *fig_text_layer(const fig_text_style_t *st, const char *s, float wrap_w, int max_lines, fig_text_align_t align)
{
    init();
    return layer_make(layers, &layer_bytes, &layer_tick, st, s, wrap_w, max_lines, align, 1);
}

/// The frame's hash (gfx.h): a layer by what it holds (a cached text layer by its key; any other, an icon, by its bytes),
/// where and how it's drawn. True in a probe (draw nothing).
static const fig_text_layer_t *known_l;
static uint32_t known_id;
void text__layer_known(const fig_text_layer_t *l, uint32_t id) { known_l = l; known_id = id; }

static bool probe_layer(int tag, const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, float a)
{
    const char *p = (const char *)l, *lo = (const char *)layers, *hi = lo + sizeof(layer_t) * LAYERS;
    uint32_t id;
    float x0 = l->ox, y0 = l->oy, x1 = x0 + l->w, y1 = y0 + l->h, g = tag == 2 ? 1 : gfx_px(1);   // (tag 2: panel px)
    for (int i = 0; i < l->nemoji; i++) {                       // (beside the coverage's box)
        const struct fig__text_emoji *e = &l->emoji[i];
        const float d = emoji_side(e->q) + 1;
        x0 = fminf(x0, e->x); y0 = fminf(y0, e->y); x1 = fmaxf(x1, e->x + d); y1 = fmaxf(y1, e->y + d);
    }
    gfx_op((x + (x0 - 1) * k) * g, (y + (y0 - 1) * k) * g, (x + (x1 + 1) * k) * g, (y + (y1 + 1) * k) * g);
    if (layers && p >= lo && p < hi) {
        const layer_t *L = (const layer_t *)(p - offsetof(layer_t, pub));
        id = L->hash;
        if (L->str) gfx_hash_bytes(L->str, strlen(L->str));
    }
    else if (l == known_l) id = known_id;                       // (an icon: hashing its bytes was 12 % of a list's scroll)
    else { gfx_hash_bytes(l->cov, (size_t)l->w * l->h); id = 0; }
    gfx_hash_bytes(&id, sizeof id);
    const float v[8] = { l->w, l->h, l->ox, l->oy, x, y, k, a };
    gfx_hash_f(60 + tag, v, 8);
    const float cv[3] = { c.r, c.g, c.b };
    gfx_hash_f(63, cv, 3);
    return gfx_op_skip();
}

/// A layer scaled by k about (x, y), in panel px: bilinear, 16.16 fixed point, any fraction of a pixel (no hashing).
static void layer_scaled_px(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, int al)
{
    if (!l || l->w <= 0 || l->h <= 0 || !(k > 0.01f) || !row_buf) return;
    // the bitmap's rectangle on the frame
    float fx0 = x + l->ox * k, fy0 = y + l->oy * k, fx1 = fx0 + l->w * k, fy1 = fy0 + l->h * k;
    int dx0 = (int)floorf(fx0), dy0 = (int)floorf(fy0), dx1 = (int)ceilf(fx1), dy1 = (int)ceilf(fy1);
    if (dx0 < 0) dx0 = 0;
    if (dy0 < 0) dy0 = 0;
    if (dx1 > FIG_W) dx1 = FIG_W;
    if (dy1 > FIG_H) dy1 = FIG_H;
    int cy0, cy1;                                    // only the rows gfx_cov_row would draw (text in a scrolling window)
    gfx__cov_clip_px(&cy0, &cy1);
    if (dy0 < cy0) dy0 = cy0;
    if (dy1 > cy1) dy1 = cy1;
    if (dx0 >= dx1 || dy0 >= dy1) return;
    int cx0 = dx0, ry0 = dy0, cx1 = dx1, ry1 = dy1;  // of them, the frame clip's (the steps still start at the bitmap's edge)
    { int a, b, p, q; if (gfx__frame_clip_px(&a, &b, &p, &q)) { if (a > cx0) cx0 = a; if (b > ry0) ry0 = b; if (p < cx1) cx1 = p; if (q < ry1) ry1 = q; } }
    if (cx0 >= cx1 || ry0 >= ry1) return;
    gfx_touch(cx0, ry0, cx1, ry1);
    uint32_t col = rgb8(c);
    // source position of a destination pixel's centre, 16.16: s = (d + ½ − origin) / k − ½
    int32_t step = (int32_t)lroundf(65536.0f / k);
    int32_t sx0 = (int32_t)lroundf(((dx0 + 0.5f - fx0) / k - 0.5f) * 65536.0f);
    int32_t sy = (int32_t)lroundf(((dy0 + 0.5f - fy0) / k - 0.5f) * 65536.0f);
    const int W = l->w, H = l->h, n = cx1 - dx0, n0 = cx0 - dx0;   // columns [n0, n) from dx0
    // the columns once for every row (the same source column and fraction down the bitmap); [ca, cb): the ones whose
    // two source columns are both inside it, which the inner loop reads without checks
    int ca = n, cb = 0;
    for (int i = 0, sx = sx0; i < n; i++, sx += step) {
        int x0 = sx >> 16;
        col_x0[i] = (int16_t)(x0 < -2 ? -2 : x0 > W ? W : x0);
        col_fx[i] = (uint8_t)((sx >> 8) & 0xFF);
        if (i >= n0 && x0 >= 0 && x0 + 1 < W) { if (i < ca) ca = i; cb = i + 1; }
    }
    if (ca > cb) ca = cb = 0;
    for (int dy = dy0; dy < ry1; dy++, sy += step) {
        if (dy < ry0) continue;
        int y0 = sy >> 16, fy = (sy >> 8) & 0xFF;   // floor, and the fraction in 1/256
        if (y0 < -1 || y0 >= H) continue;
        const uint8_t *r0 = y0 >= 0 ? l->cov + y0 * W : NULL, *r1 = y0 + 1 < H ? l->cov + (y0 + 1) * W : NULL;
        int any = 0;
        for (int i = n0; i < n; i++) {
            if (i == ca && r0 && r1) {
                // inside: both rows, both columns (most of an icon; empty corners are skipped)
                // the two rows side by side in one word: one multiply does both
                for (; i < cb; i++) {
                    uint16_t a, b;
                    memcpy(&a, r0 + col_x0[i], 2); memcpy(&b, r1 + col_x0[i], 2);
                    uint32_t q = a | (uint32_t)b << 16;
                    if (!q) { row_buf[i] = 0; continue; }
                    uint32_t v = 255;
                    if (q != 0xFFFFFFFFu) {
                        uint32_t fx = col_fx[i], m = (q & 0xFF00FF) * (256 - fx) + (q >> 8 & 0xFF00FF) * fx;
                        v = ((m & 0xFFFF) * (256 - fy) + (m >> 16) * fy + (1 << 15)) >> 16;
                    }
                    row_buf[i] = (uint8_t)v;
                    any |= v;
                }
                if (i >= n) break;
            }
            int x0 = col_x0[i], fx = col_fx[i];
            int a00 = 0, a01 = 0, a10 = 0, a11 = 0;
            if (x0 >= -1 && x0 < W) {
                bool in0 = x0 >= 0, in1 = x0 + 1 < W;
                if (r0) { a00 = in0 ? r0[x0] : 0; a01 = in1 ? r0[x0 + 1] : 0; }
                if (r1) { a10 = in0 ? r1[x0] : 0; a11 = in1 ? r1[x0 + 1] : 0; }
            }
            int top = a00 * (256 - fx) + a01 * fx, bot = a10 * (256 - fx) + a11 * fx;
            int v = (top * (256 - fy) + bot * fy + (1 << 15)) >> 16;
            row_buf[i] = (uint8_t)v;
            any |= v;
        }
        if (any) gfx_cov_row(cx0, dy, row_buf + n0, n - n0, col, al);
    }
    emoji_layer_px(l, x, y, k, al);
}

/// The steps [*i0, *i1) of s + i·d (16.16) that are on a bitmap n wide and a pixel each side of it.
static void turned_span(int32_t s, int32_t d, int n, int *i0, int *i1)
{
    const float lo = -65536.0f - s, hi = n * 65536.0f - s;
    if (d > -16 && d < 16) { if (lo > 0 || hi <= 0) *i1 = *i0; return; }
    const float a = lo / d, b = hi / d;
    const int from = (int)ceilf(fminf(fmaxf(fminf(a, b), 0), 1e4f)), to = (int)floorf(fminf(fmaxf(fmaxf(a, b), -1), 1e4f)) + 1;
    if (from > *i0) *i0 = from;
    if (to < *i1) *i1 = to;
}

/// A layer turned: its point (px, py), from the box's top-left, at (x, y) in panel px, its x axis along `phi` (radians, clockwise),
/// scaled k. Bilinear from the one upright bitmap, so any angle, place and size costs the same and nothing is rasterised
/// again (no hashing: the caller does, curved_text.c; no emoji).
void text__layer_turned(const fig_text_layer_t *l, float px, float py, float x, float y, float k, float phi, fig_color_t c, float a)
{
#if GFX_SCALED
    const char *b = (const char *)l, *lo = (const char *)layers, *hi = lo + sizeof(layer_t) * LAYERS;
    if (l && layers && b >= lo && b < hi) {              // the panel's own copy (layer_out_px)
        const layer_t *L = (const layer_t *)(b - offsetof(layer_t, pub));
        fig_text_style_t st = { L->font, L->size, L->line, L->tracking };
        l = layer_make(players, &player_bytes, &player_tick, &st, L->str, L->wrap_w, L->max_lines, (fig_text_align_t)L->align, FIG_REF_K);
        px *= FIG_REF_K; py *= FIG_REF_K; k /= FIG_REF_K;
    }
#endif
    if (!l || !(k > 0.01f) || !row_buf) return;
    const int al = alpha256(a), W = l->w, H = l->h;
    if (!al || W <= 0 || H <= 0) return;
    const float cs = cosf(phi), sn = sinf(phi);
    // the middle of the bitmap on the frame, and its turned box
    const float mx = (l->ox + W / 2.0f - px) * k, my = (l->oy + H / 2.0f - py) * k;
    const float cx = x + mx * cs - my * sn, cy = y + mx * sn + my * cs;
    const float hw = ((W + 1) * fabsf(cs) + (H + 1) * fabsf(sn)) * k / 2, hh = ((W + 1) * fabsf(sn) + (H + 1) * fabsf(cs)) * k / 2;
    int x0 = (int)floorf(cx - hw), y0 = (int)floorf(cy - hh), x1 = (int)ceilf(cx + hw), y1 = (int)ceilf(cy + hh);
    int ya, yb, fa, fb, fc, fd;
    gfx__cov_clip_px(&ya, &yb);
    if (x0 < 0) x0 = 0;
    if (y0 < ya) y0 = ya;
    if (x1 > FIG_W) x1 = FIG_W;
    if (y1 > yb) y1 = yb;
    if (gfx__frame_clip_px(&fa, &fb, &fc, &fd)) { if (x0 < fa) x0 = fa; if (y0 < fb) y0 = fb; if (x1 > fc) x1 = fc; if (y1 > fd) y1 = fd; }
    if (x0 >= x1 || y0 >= y1) return;
    gfx_touch(x0, y0, x1, y1);
    const uint32_t col = rgb8(c);
    const float q = 65536 / k;
    const int32_t ux = (int32_t)lroundf(cs * q), uy = (int32_t)lroundf(-sn * q);    // a step right on the frame, in the bitmap
    for (int j = y0; j < y1; j++) {
        const float dx = x0 + 0.5f - cx, dy = j + 0.5f - cy;
        int32_t u = (int32_t)lroundf((dx * cs + dy * sn) * q + (W - 1) * 32768.0f), v = (int32_t)lroundf((dy * cs - dx * sn) * q + (H - 1) * 32768.0f);
        int i = 0, n = x1 - x0;                      // of the row, what the bitmap (a pixel wider each side) crosses
        turned_span(u, ux, W, &i, &n); turned_span(v, uy, H, &i, &n);
        const int i0 = i;
        uint32_t any = 0;
        for (u += ux * i, v += uy * i; i < n; i++, u += ux, v += uy) {
            const int sx = u >> 16, sy = v >> 16;
            const uint32_t fx = u >> 8 & 255, fy = v >> 8 & 255;
            uint32_t q = 0;                          // the four pixels round it: two of a row, two of the next
            if ((unsigned)sx < (unsigned)(W - 1) && (unsigned)sy < (unsigned)(H - 1)) {
                uint16_t r0, r1;
                const uint8_t *r = l->cov + sy * W + sx;
                memcpy(&r0, r, 2); memcpy(&r1, r + W, 2);
                q = r0 | (uint32_t)r1 << 16;
            } else {
                for (int e = 0; e < 4; e++) {
                    const int ex = sx + (e & 1), ey = sy + (e >> 1);
                    if ((unsigned)ex < (unsigned)W && (unsigned)ey < (unsigned)H) q |= (uint32_t)l->cov[ey * W + ex] << (8 * e);
                }
            }
            if (q) {
                const uint32_t m = (q & 0xFF00FF) * (256 - fx) + (q >> 8 & 0xFF00FF) * fx;
                q = ((m & 0xFFFF) * (256 - fy) + (m >> 16) * fy + (1 << 15)) >> 16;
            }
            row_buf[i] = (uint8_t)q;
            any |= q;
        }
        if (any) gfx_cov_row(x0 + i0, j, row_buf + i0, n - i0, col, al);
    }
}

#if GFX_SCALED
/// A layer of the reference space on the panel, its top-left at (x, y) panel px, scaled k: a text layer by its copy
/// rasterised at the panel's scale (crisp at rest, scaled from it while it moves); any other (an icon from
/// elsewhere) resampled.
static void layer_out_px(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, int al)
{
    const char *p = (const char *)l, *lo = (const char *)layers, *hi = lo + sizeof(layer_t) * LAYERS;
    const fig_text_layer_t *pl = NULL;
    if (layers && p >= lo && p < hi) {
        const layer_t *L = (const layer_t *)(p - offsetof(layer_t, pub));
        fig_text_style_t st = { L->font, L->size, L->line, L->tracking };
        pl = layer_make(players, &player_bytes, &player_tick, &st, L->str, L->wrap_w, L->max_lines, (fig_text_align_t)L->align, FIG_REF_K);
    }
    if (!pl) { layer_scaled_px(l, x, y, k * FIG_REF_K, c, al); return; }
    if (fabsf(k - 1) < 1e-4f) {
        if (pl->w <= 0 || pl->h <= 0) return;
        int gx = (int)floorf(x + 0.5f) + pl->ox, gy = (int)floorf(y + 0.5f) + pl->oy;
        gfx_touch(gx, gy, gx + pl->w, gy + pl->h);
        uint32_t col = rgb8(c);
        gfx_cov_rect(gx, gy, pl->cov, pl->w, pl->h, col, al);
        emoji_layer_px(pl, gx - pl->ox, gy - pl->oy, 1, al);
        return;
    }
    layer_scaled_px(pl, x, y, k, c, al);
}
#endif

void fig_text_layer_draw(const fig_text_layer_t *l, float x, float y, fig_color_t c, float a)
{
    if (!l || l->w <= 0 || l->h <= 0) return;
    if (probe_layer(0, l, x, y, 1, c, a)) return;
    int al = alpha256(a);
    if (!al) return;
#if GFX_SCALED
    layer_out_px(l, gfx_px(x), gfx_px(y), 1, c, al);
    return;
#endif
    int gx = (int)floorf(x + 0.5f) + l->ox, gy = (int)floorf(y + 0.5f) + l->oy;
    gfx_touch(gx, gy, gx + l->w, gy + l->h);
    uint32_t col = rgb8(c);
    gfx_cov_rect(gx, gy, l->cov, l->w, l->h, col, al);
    emoji_layer_px(l, gx - l->ox, gy - l->oy, 1, al);
}

void fig_text_layer_draw_scaled(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, float a)
{
    if (!l || l->w <= 0 || l->h <= 0 || !(k > 0.01f) || !row_buf) return;
    if (fabsf(k - 1) < 1e-4f && fabsf(x - floorf(x)) < 1e-4f && fabsf(y - floorf(y)) < 1e-4f) {
        fig_text_layer_draw(l, x, y, c, a);
        return;
    }
    if (probe_layer(1, l, x, y, k, c, a)) return;
    int al = alpha256(a);
    if (!al) return;
#if GFX_SCALED
    layer_out_px(l, gfx_px(x), gfx_px(y), k, c, al);
#else
    layer_scaled_px(l, x, y, k, c, al);
#endif
}

void text__layer_draw_px(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, float a)
{
    if (!l || l->w <= 0 || l->h <= 0 || !(k > 0.01f)) return;
    if (probe_layer(2, l, x, y, k, c, a)) return;
    int al = alpha256(a);
    if (!al) return;
    if (fabsf(k - 1) < 1e-4f && fabsf(x - floorf(x)) < 1e-4f && fabsf(y - floorf(y)) < 1e-4f) {
        int gx = (int)x + l->ox, gy = (int)y + l->oy;
        gfx_touch(gx, gy, gx + l->w, gy + l->h);
        uint32_t col = rgb8(c);
        gfx_cov_rect(gx, gy, l->cov, l->w, l->h, col, al);
        emoji_layer_px(l, (float)(gx - l->ox), (float)(gy - l->oy), 1, al);
        return;
    }
    layer_scaled_px(l, x, y, k, c, al);
}

// ----- housekeeping -----

void text_stats(text_stats_t *out)
{
    *out = st_counts;
    out->glyphs = gcount;
    out->glyph_arena_used = arena_used;
    int n = 0;
    for (int i = 0; layers && i < LAYERS; i++) n += layers[i].used;
    out->layers = n;
    out->layer_bytes = layer_bytes;
}

void text_flush(void)
{
    if (!ready) return;
    if (gtab) memset(gtab, 0, GSLOTS * sizeof(gslot_t));
    gcount = 0; arena_used = 0;
    for (int i = 0; layers && i < LAYERS; i++) layer_free(&layers[i]);
#if GFX_SCALED
    for (int i = 0; players && i < LAYERS; i++) layer_free_in(&players[i], &player_bytes);
#endif
}

// ----- the old gfx_text calls, on Google Sans Flex -----
//
// Their px was stbtt_ScaleForPixelHeight's: the font's ascent-to-descent height, not the em. That's kept (so ui.c's
// layout is unchanged): the em is px × upem / (ascent + descent). FONT_SANS is Google Sans Flex at wght 500, FONT_SANS_BOLD
// at 550 (wdth 110, the Wear body width), each at the instance whose optical size is nearest; no tracking.

static int compat_font(gfx_font f, float em)
{
    static const struct { uint8_t id; uint8_t sp; } sans[] = {
        { TF_GSF_W500_WD110_OP13, 13 }, { TF_GSF_W500_WD110_OP15, 15 }, { TF_GSF_W500_WD110_OP18, 18 },
        { TF_GSF_W500_WD110_OP20, 20 }, { TF_GSF_W500_WD110_OP40, 40 } };
    static const struct { uint8_t id; uint8_t sp; } bold[] = {
        { TF_GSF_W550_WD110_OP14, 14 }, { TF_GSF_W550_WD110_OP16, 16 }, { TF_GSF_W550_WD110_OP24, 24 } };
    if (f == FONT_MONO) return TF_MONO;
    float sp = em / 2;
    int best = -1;
    float bd = 1e9f;
    int n = f == FONT_SANS_BOLD ? 3 : 5;
    for (int i = 0; i < n; i++) {
        int s = f == FONT_SANS_BOLD ? bold[i].sp : sans[i].sp;
        float dd = fabsf(logf(sp / s));
        if (dd < bd) { bd = dd; best = f == FONT_SANS_BOLD ? bold[i].id : sans[i].id; }
    }
    return best;
}

static fig_text_style_t compat(gfx_font f, float px)
{
    init();
    // the em of a font whose ascent + descent is px (near enough for picking the optical size from one instance,
    // then exactly from the one picked)
    font_t *ref = font_of(f == FONT_MONO ? TF_MONO : TF_GSF_W500_WD110_OP15);
    float em = ref ? px * ref->upem / (float)(ref->ascent + ref->descent) : px;
    int id = compat_font(f, em);
    font_t *ff = font_of(id);
    if (ff) em = px * ff->upem / (float)(ff->ascent + ff->descent);
    return (fig_text_style_t){ (uint8_t)id, em, px, 0 };
}

float gfx_text_width(gfx_font f, float px, const char *s)
{
    fig_text_style_t st = compat(f, px);
    return fig_text_width(&st, s);
}

void gfx_text(gfx_font f, float px, float x, float y, const char *s, fig_color_t c, float a)
{
    fig_text_style_t st = compat(f, px);
    fig_text_draw(&st, x, y, s, c, a);
}

int gfx_text_box(gfx_font f, float px, float cx, float y, float w, int maxLines, float lineH, const char *s, fig_color_t c,
                 float a)
{
    fig_text_style_t st = compat(f, px);
    st.line = lineH;
    fig_text_line_t lines[8];
    fig_text_box_t box = { cx - w / 2, cx + w / 2, NULL, NULL, maxLines };
    int n = fig_text_wrap(&st, s, y, &box, lines, 8);
    float base = y + fig_text_ascent(&st);
    for (int i = 0; i < n; i++) {
        float lx = align_x(&lines[i], FIG_TEXT_CENTER), ly = base + i * lineH;
        float lw = fig_text_draw_n(&st, lx, ly, lines[i].s, lines[i].n, c, a);
        if (lines[i].ellipsis) fig_text_draw(&st, lx + lw, ly, ELLIPSIS, c, a);
    }
    return n;
}
