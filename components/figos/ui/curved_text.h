// (the OS's own side of fig_curved_text.h)
#pragma once
#include "fig_curved_text.h"

/// Each glyph's rotation and quarter-pixel position as a cache key: hits, misses, glyphs kept.
void ct_stats(int *hits, int *misses, int *kept);
/// Drops every kept glyph (after a theme's font size changes).
void ct_flush(void);
