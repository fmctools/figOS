// The shell's icons (Material Symbols, flattened into icon_paths.h by the maintainers' icon generator): each
// rasterised once per size into a 1-byte coverage bitmap in the glyph cache (text.h) (non-zero winding, 4 × 4 samples a pixel) and drawn
// like a text layer, so a transition that scales a screen scales its icons smoothly without re-rasterising them.
#pragma once
#include "gfx.h"
#include "fig_icons.h"

/// The icon id centred on (cx, cy), size px square (the 24-unit grid), scaled by k about its centre.
void icon_draw(int id, float cx, float cy, float size, float k, fig_color_t c, float a);
