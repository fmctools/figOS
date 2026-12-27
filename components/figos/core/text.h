// (the OS's own side of fig_text.h)
#pragma once
#include "fig_text.h"
#include "text_fonts.h"

#ifndef TEXT_LAYER_BUDGET              // (a board with less memory sets its own: boards/wp2/Makefile)
#define TEXT_LAYER_BUDGET (512 * 1024)   // bytes of PSRAM the layers may hold (least recently used go first)
#endif

typedef struct {
    int glyph_hits, glyph_misses, glyphs, glyph_flips;   // flips: times the arena's older half was dropped
    size_t glyph_arena_used;
    int layer_hits, layer_misses, layers;
    size_t layer_bytes;
} text_stats_t;
void text_stats(text_stats_t *out);
/// Drops every cached glyph and layer.
void text_flush(void);
/// A font of text_fonts.h, open: its stbtt_fontinfo.
void *text__font(int id);
/// The rasteriser's scratch, emptied: before each glyph rasterised outside text.c (curved_text.c, icons.c).
void text__scratch_reset(void);
/// Memory from it until the next reset (never freed); NULL: more than it has left.
void *text__scratch(size_t n);

/// The glyph cache's memory, taken once at the start, for the other pictures drawn from coverage (curved_text.c, icons.c):
/// with blocks of their own from the heap they went missing when it was short (the watch's is shared with the apps).
typedef struct { uint64_t key; uint8_t *bm; int16_t w, h, ox, oy; uint8_t half; } text__pic_t;
#define TEXT_PIC_CURVED (1ULL << 61)   // a key: one of these and up to 60 bits of the caller's
#define TEXT_PIC_ICON (1ULL << 60)
/// The picture kept under key, or NULL. Good until the next call of anything here or of text.
const text__pic_t *text__pic(uint64_t key);
/// Room for one that isn't kept: the caller fills bm (w × h bytes, not cleared). NULL: bigger than the cache holds.
const text__pic_t *text__pic_new(uint64_t key, int w, int h, int ox, int oy);
/// A layer that isn't a cached text layer, known by a number for the frame's hash in place of all its bytes: the caller
/// says so before each draw of it, and the number must change whenever its pixels do (an icon: its id and size).
void text__layer_known(const fig_text_layer_t *l, uint32_t id);

/// A layer drawn in panel px (gfx.h), its top-left at (x, y), scaled k; hashed as fig_text_layer_draw_scaled hashes, so a
/// probe draws nothing. For the icons, which rasterise at the panel's size themselves.
void text__layer_turned(const fig_text_layer_t *l, float px, float py, float x, float y, float k, float phi, fig_color_t c, float a);   // turned about a point of it, panel px (text.c)
void text__layer_draw_px(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, float a);

/// Colour glyphs (emoji) a board supplies for what no font has: has() says whether it has cp; pixels() writes its
/// side × side pixels, 0xAARRGGBB (not premultiplied). Laid out a little larger than the text's em, resampled to it.
/// Set it before text is laid out (widths depend on it); setting it drops what was cached.
typedef struct {
    int side;
    bool (*has)(uint32_t cp);
    bool (*pixels)(uint32_t cp, uint32_t *argb);
} text_emoji_t;
void text_emoji_source(const text_emoji_t *src);
