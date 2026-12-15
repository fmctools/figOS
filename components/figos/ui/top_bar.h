// (the OS's own side of fig_top_bar.h)
#pragma once
#include "fig_top_bar.h"

// ----- the OS's -----
/// The slot whose span (grown to its target; statuses to their band) holds (x, y): any kind, else −1.
int fig__top_bar_at(const fig_top_bar_t *b, float x, float y);
/// Where TimeText goes in the bar: its left end (degrees), or NaN when the bar has no FIG_SLOT_TIME.
float fig__top_bar_time_from(const fig_top_bar_t *b);
/// Slot i's content alone (lead, label, badge) centred at deg along the rim, for the blind that grows out of it.
void fig__top_bar_slot_content(const fig_xf_t *f, float a, const fig_top_bar_t *b, int slot, float deg);
/// Draws it with slot `skip` left out and the others at alpha `others` (a blind coming down from `skip`).
void fig__top_bar_draw(const fig_xf_t *f, float a, const fig_top_bar_t *b, int pressed_slot, int skip, float others);
/// The checks the pattern makes when a bar is built (one-row blinds, statuses with icons or targets, pushes, limits,
/// a11y): logged as errors, once per change.
void fig__top_bar_check(const char *screen, const fig_top_bar_t *b);
/// The rows a blind would show (its menu's items, plus Settings).
int fig__top_bar_rows(const fig_slot_t *s);
