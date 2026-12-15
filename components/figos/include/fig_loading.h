// The loading indicator: Material 3 Expressive's, as Wear OS 6 draws it. One shape that turns and morphs through seven
// (soft burst, 9-sided cookie, pentagon, pill, sunny, 4-sided cookie, oval), for a wait whose length isn't known: a
// network being joined, a page being made, an answer on its way. Use it for every wait of more than about half a
// second; a wait whose progress is known shows that progress instead (a ring, a bar).
//
//   draw (as the screen's moving part, so only its box is sent):  fig_loading(f, a, FIG_REF_C, 200, FIG_LOADING_M, false);
//   box:                                                           fig_loading_box(FIG_REF_C, 200, FIG_LOADING_M, b);
//
// It is drawn from fig_now(), so it needs no state and no step. Draw it only in .draw_moving, never in .draw: the OS
// hashes the still frame without the moving part, and a shape that changes every frame there makes every frame full. On its own it is `primary`; contained, a
// `primaryContainer` disc with the shape in `onPrimaryContainer` (on a busy background, or as the content of a button).
// A word under it says what is being waited for ("Joining Home"), never "Loading".
#pragma once
#include <stdbool.h>

#include "fig_gfx.h"
#include "fig_nav.h"

#define FIG_LOADING_S 48.0f          // its box, px: inline, beside a line of text
#define FIG_LOADING_M 96.0f          // a screen's one wait (Wear's 48 dp)
#define FIG_LOADING_L 144.0f         // a whole screen given to one wait

/// Draws it centred at (cx, cy) in a size × size box, through f at alpha a.
void fig_loading(const fig_xf_t *f, float a, float cx, float cy, float size, bool contained);
/// Its box at rest in screen px, for the screen's .moving_box: always true.
bool fig_loading_box(float cx, float cy, float size, int box[4]);
