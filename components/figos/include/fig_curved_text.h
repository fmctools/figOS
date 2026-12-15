// Text along the round edge of the screen, as Wear OS draws TimeText and curved labels: each glyph sits on an arc,
// turned to the arc's tangent at its middle. At the top the text runs clockwise with its tops toward the edge; at the
// bottom it runs counter-clockwise with its feet toward the edge, so both read left to right, upright.
//
// The glyphs are rasterised turned, from their outlines (stb_truetype, the fonts text.c embeds: Google Sans Flex), not turned
// bitmaps, so they stay as sharp as straight text. Each one is kept in PSRAM by font, size, angle (1024 steps a turn,
// 0.35°) and quarter-pixel position; a TimeText that changes once a minute costs a few glyph rasterisations a minute
// and a blit each frame.
#pragma once
#include <stdbool.h>
#include "fig_gfx.h"
#include "fig_text.h"

typedef enum { FIG_CURVED_TOP, FIG_CURVED_BOTTOM } fig_curved_side_t;

typedef struct {
    uint8_t font;         // a text_font_id (a type role's font)
    float px;             // em size, px
    fig_curved_side_t side;
    float cx, cy;         // the circle's centre (233, 233 for the screen)
    float radius;         // the outer edge the text keeps inside: the glyphs' tops (FIG_CURVED_TOP) or feet (FIG_CURVED_BOTTOM)
    float angle;          // where its middle sits, in degrees, 0 to the right, 90 down (-90 the top, 90 the bottom)
    float max_sweep;      // degrees it may span; longer text is cut and ends in … (0: no limit)
    float spacing;        // tracking: extra px between letters
} fig_curved_style_t;

/// The top of the screen, like Wear's TimeText: 2 dp from the edge, 70° at most.
fig_curved_style_t fig_curved_top(const fig_text_style_t *t);
/// The bottom, the same way (use a FIG_TYPE_ARC_*_BOTTOM role).
fig_curved_style_t fig_curved_bottom(const fig_text_style_t *t);

/// The font's ascent at st's size, px: fig_curved_draw puts the glyphs' tops (FIG_CURVED_TOP) at radius, so the baseline sits at
/// radius − fig_curved_ascent. For text whose caps are centred on a radius r: radius = r − capHeight / 2 + fig_curved_ascent(st).
float fig_curved_ascent(const fig_curved_style_t *st);
/// Degrees the text spans along its baseline.
float fig_curved_sweep(const fig_curved_style_t *st, const char *s);
/// Draws it (only the pixels under the glyphs are touched, and marked with gfx_touch).
void fig_curved_draw(const fig_curved_style_t *st, const char *s, fig_color_t c, float a);

