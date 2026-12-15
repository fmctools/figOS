// (the OS's own side of fig_menu.h)
#pragma once
#include "fig_menu.h"

// (the OS's frame loop)
void fig__menu_step(float dt);
float fig__menu_parent_alpha(void);
void fig__menu_draw(void);
bool fig__menu_touch(bool on, float x, float y, double t);
/// The blind out of a top bar's blind slot (top_bar.h: fig_top_bar_open); pulled: it follows the finger from (x0, y0).
void fig__menu_open_slot(const fig_menu_t *m, const struct fig_top_bar *b, int slot);
void fig__menu_pull_slot(const fig_menu_t *m, const struct fig_top_bar *b, int slot, float x0, float y0, float x, float y, double t);
/// The blind came from slot *slot of the top screen's bar (true): that slot isn't drawn under it, and the others at *others.
bool fig__menu_covers_slot(int *slot, float *others);
/// The blind open and at rest: the screen under it shows only from *y down (the rows above are the blind's, opaque);
/// FIG_REF_H for a full blind (its fillets' corners are left black).
bool fig__menu_cover_y(float *y);
/// TimeText's alpha under the blind.
float fig__menu_time_alpha(void);
/// A tool blind open and still with a moving part: its box (os.c sends only it).
bool fig__menu_moving_box(int box[4]);
/// (the OS's) A blind is growing out of its capsule or folding back (its spring moving).
bool fig__menu_settling(void);
