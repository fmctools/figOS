// Text for the round shell: Google Sans Flex in Wear's type roles (wear-m3-spec.md §3, 2 px per sp), drawn into gfx's
// frame.
//
// - Fonts: static instances made at build time (tools/fonts/build-fonts.py), one per role, every axis pinned; the
//   registry and the role constants are generated into text_fonts.{h,c}. Monaspace Neon for code; it's also the
//   fallback for characters Google Sans Flex doesn't have (✓).
// - Sizes are em sizes (stbtt_ScaleForMappingEmToPixels), as Android sizes sp; line heights are Wear's, with the
//   baseline placed as Compose does (LineHeightStyle.Alignment.Proportional). Tracking is Android's letterSpacing: each
//   character gets it, half before and half after.
// - Kerning from the fonts' class table (the build measures GPOS pairs; stb_truetype can't read Google Sans Flex's).
// - Glyphs: rasterised once per (font, size in ¼ px, glyph, ¼ px horizontal position) with a coverage gamma (see
//   TEXT_GAMMA in text.c), kept in a PSRAM arena (two halves, the older dropped when the newer fills: no malloc per
//   glyph).
// - Layers: a whole string (or a wrapped block) rendered once into a 1-byte coverage bitmap in PSRAM and drawn with a
//   colour, an alpha and optionally a smooth scale; a byte-budgeted LRU (TEXT_LAYER_BUDGET). Lists use these.
//
// Everything here runs on the frame task (nothing is locked). Coordinates are frame pixels.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fig_gfx.h"

typedef struct {
    uint8_t font;       // a text_font_id
    float size;         // em size, px
    float line;         // line height, px
    float tracking;     // letter spacing, px
} fig_text_style_t;

// The Wear type roles (generated from build-fonts.py's ROLES, which copies wear-m3-spec.md §3.1). Arc roles track
// differently at the top and the bottom of the screen: FIG_TYPE_ARC_* is the top one, FIG_TYPE_ARC_*_BOTTOM the bottom.
extern const fig_text_style_t FIG_TYPE_ARC_LARGE, FIG_TYPE_ARC_LARGE_BOTTOM, FIG_TYPE_ARC_MEDIUM, FIG_TYPE_ARC_MEDIUM_BOTTOM,
    FIG_TYPE_ARC_SMALL, FIG_TYPE_ARC_SMALL_BOTTOM;
extern const fig_text_style_t FIG_TYPE_DISPLAY_LARGE, FIG_TYPE_DISPLAY_MEDIUM, FIG_TYPE_DISPLAY_SMALL;
extern const fig_text_style_t FIG_TYPE_TITLE_LARGE, FIG_TYPE_TITLE_MEDIUM, FIG_TYPE_TITLE_SMALL;
extern const fig_text_style_t FIG_TYPE_LABEL_LARGE, FIG_TYPE_LABEL_MEDIUM, FIG_TYPE_LABEL_SMALL;
extern const fig_text_style_t FIG_TYPE_BODY_LARGE, FIG_TYPE_BODY_LARGE_PROMINENT, FIG_TYPE_BODY_MEDIUM, FIG_TYPE_BODY_MEDIUM_PROMINENT,
    FIG_TYPE_BODY_SMALL, FIG_TYPE_BODY_SMALL_PROMINENT, FIG_TYPE_BODY_EXTRA_SMALL, FIG_TYPE_BODY_EXTRA_SMALL_PROMINENT;
extern const fig_text_style_t FIG_TYPE_NUMERAL_EXTRA_LARGE, FIG_TYPE_NUMERAL_EXTRA_LARGE_PROMINENT, FIG_TYPE_NUMERAL_LARGE,
    FIG_TYPE_NUMERAL_LARGE_PROMINENT, FIG_TYPE_NUMERAL_MEDIUM, FIG_TYPE_NUMERAL_MEDIUM_PROMINENT, FIG_TYPE_NUMERAL_SMALL,
    FIG_TYPE_NUMERAL_SMALL_PROMINENT, FIG_TYPE_NUMERAL_EXTRA_SMALL, FIG_TYPE_NUMERAL_EXTRA_SMALL_PROMINENT;
// The circular controls' large numerals (fig_circular.h): 96 px, proportional figures at the normal width and the optical
// size of 96 px, so a value sets tight ("21", not "2 1"); scale it with fig_text_scaled.
extern const fig_text_style_t FIG_TYPE_NUMERAL_DISPLAY;
// The watch faces' times (face.c; digits, the colon and the hyphen only): Modular 134 px, Bold 172, Companion 118, Card 104.
extern const fig_text_style_t FIG_TYPE_FACE_MODULAR, FIG_TYPE_FACE_BOLD, FIG_TYPE_FACE_COMPANION, FIG_TYPE_FACE_CARD;

/// The same style k times as large (size, line height and tracking; the font stays: its optical size doesn't change).
fig_text_style_t fig_text_scaled(const fig_text_style_t *st, float k);
/// Code at a role's size: Monaspace Neon in place of the role's font.
fig_text_style_t fig_text_mono(const fig_text_style_t *st);

/// The font's ascent and descent at this size (px, both positive).
float fig_text_ascent(const fig_text_style_t *st);
float fig_text_descent(const fig_text_style_t *st);
/// The cap height at this size (px): how tall capitals and lining digits stand above the baseline. Centre a label in a
/// container by this, not by the line box.
float fig_text_cap_height(const fig_text_style_t *st);
/// Where the baseline sits below the top of a line box (st->line high).
float fig_text_baseline(const fig_text_style_t *st);

/// A string's advance width (with kerning and tracking).
float fig_text_width(const fig_text_style_t *st, const char *s);
/// The same for its first n bytes.
float fig_text_width_n(const fig_text_style_t *st, const char *s, int n);
/// One line with its left end at x and its baseline at y (rounded to a pixel). Returns its width.
float fig_text_draw(const fig_text_style_t *st, float x, float y, const char *s, fig_color_t c, float a);
float fig_text_draw_n(const fig_text_style_t *st, float x, float y, const char *s, int n, fig_color_t c, float a);

// ----- wrapping -----

typedef enum { FIG_TEXT_LEFT, FIG_TEXT_CENTER, FIG_TEXT_RIGHT } fig_text_align_t;

/// A line's span: where a line whose box runs from top to bottom may sit (x0…x1). False: no room (the text stops).
typedef bool (*fig_text_span_fn)(void *ctx, int line, float top, float bottom, float *x0, float *x1);

typedef struct {
    float x0, x1;           // the span every line gets, when span is NULL
    fig_text_span_fn span;      // or each line's own (lines shorten near the bottom of the round screen)
    void *ctx;
    int max_lines;          // the last line ends in … when the text doesn't fit; 0: as many as fit
} fig_text_box_t;

typedef struct {
    const char *s;          // the line's text (in the string given; not NUL-terminated)
    int n;                  // its length in bytes
    float width;            // its width, the ellipsis included
    float x0, x1;           // its span
    bool ellipsis;          // draw … after it
} fig_text_line_t;

/// The string broken into lines (at spaces and newlines; a word longer than a line is broken between characters,
/// never inside one), the first line's box at top. Returns the number of lines (at most cap).
int fig_text_wrap(const fig_text_style_t *st, const char *s, float top, const fig_text_box_t *box, fig_text_line_t *lines, int cap);
/// The same, drawn: each line aligned in its span. Returns the number of lines drawn (at most 8).
int fig_text_draw_box(const fig_text_style_t *st, const char *s, float top, const fig_text_box_t *box, fig_text_align_t align, fig_color_t c,
                  float a);

/// A circle for fig_text_span_circle: lines keep inside it, margin px from its edge, over the whole height of their box.
typedef struct { float cx, cy, r, margin; } fig_text_circle_t;
bool fig_text_span_circle(void *ctx, int line, float top, float bottom, float *x0, float *x1);

// ----- layers: text rendered once, drawn many times -----

typedef struct {
    int16_t w, h;           // the coverage bitmap
    int16_t ox, oy;         // its top-left, from the box's top-left (glyphs can reach out of the box)
    float box_w, box_h;     // the box: the wrap width (or the text's width), lines × line height
    int16_t lines;
    bool ellipsis;
    const uint8_t *cov;     // w × h bytes, row after row
    const struct fig__text_emoji *emoji;   // its colour glyphs (the OS's), drawn over the coverage
    int16_t nemoji;
} fig_text_layer_t;

/// A string as a layer: one line (wrap_w 0), or wrapped to wrap_w px in at most max_lines lines (the last ending in …
/// when it doesn't fit), each aligned in the box. Cached; the pointer is good until the next fig_text_layer call. NULL if
/// it can't be held (bigger than the budget, or out of memory).
const fig_text_layer_t *fig_text_layer(const fig_text_style_t *st, const char *s, float wrap_w, int max_lines, fig_text_align_t align);
/// Drawn with the box's top-left at (x, y) (rounded to a pixel).
void fig_text_layer_draw(const fig_text_layer_t *l, float x, float y, fig_color_t c, float a);
/// Drawn scaled by k about the box's top-left at (x, y), smoothly (bilinear, 16.16 fixed point, any fraction of a
/// pixel).
void fig_text_layer_draw_scaled(const fig_text_layer_t *l, float x, float y, float k, fig_color_t c, float a);

// ----- housekeeping -----

