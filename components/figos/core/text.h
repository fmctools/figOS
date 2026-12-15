// (the OS's own side of fig_text.h)
#pragma once
#include "fig_text.h"
#include "text_fonts.h"

#define TEXT_LAYER_BUDGET (512 * 1024)   // bytes of PSRAM the layers may hold (least recently used go first)

typedef struct {
    int glyph_hits, glyph_misses, glyphs, glyph_flips;   // flips: times the arena's older half was dropped
    size_t glyph_arena_used;
    int layer_hits, layer_misses, layers;
    size_t layer_bytes;
} text_stats_t;
void text_stats(text_stats_t *out);
/// Drops every cached glyph and layer.
void text_flush(void);

/// A layer drawn in panel px (gfx.h), its top-left at (x, y), scaled k; hashed as fig_text_layer_draw_scaled hashes, so a
/// probe draws nothing. For the icons, which rasterise at the panel's size themselves.
void text__layer_draw_px(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, float a);
