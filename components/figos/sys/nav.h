// (the OS's own side of fig_nav.h)
#pragma once
#include "fig_nav.h"

void nav_init(const fig_screen_t *root);
/// (the OS's) The root becomes s (an app as the watch face, or the face again), under whatever is above it.
void nav_set_root(const fig_screen_t *s);
/// The gesture trace (the console's `trace on`): every touch sample with its time, the owner and the progress, as
/// "@T …" lines, to find what a finger did on the board.
extern bool nav_trace;
/// The touch panel, every frame (px; t s).
void nav_touch(bool on, float x, float y, double t);
/// Steps the motion (and the visible screens) by dt.
void nav_step(float dt);
/// (the OS's) The screen transition running now: "push", "pop", "sheet in", "sheet out", "rise in", "rise out", "open"
/// (an app out of its icon), "close" (back into it), "home"; "" when none. The host harness attributes frames by it.
const char *fig__nav_transition(void);
/// (the OS's) A screen's top bar now (NULL: none).
const struct fig_top_bar *fig__nav_bar(const fig_screen_t *s);
/// (the OS's) Quick settings may come down over s: the face (its notifications and tiles) and the launcher; an app's
/// screen only when the app opted in (fig_app_t.quick_settings) and the screen has no blind.
bool fig__nav_qs_allowed(const fig_screen_t *s);
/// (the OS's) Where TimeText goes for the screen it belongs to now (after nav_draw): its left end in degrees beside the
/// top bar's button (NaN: centred) and how far it has moved there (0 … 1, as the button fades in and out).
float nav_time_from(float *beside);
/// (the OS's) TimeText's transform and alpha from ScrollAway for the screen on top (identity and 1 during transitions,
/// where each screen's ScrollAway is in nav_draw's alpha).
float nav_time_xf(fig_xf_t *f);
/// (the OS's) The top screen's moving part now (nav.h fig_screen_t.draw_moving): true, with its box, when it has one
/// and nothing moves (no transition); fig__nav_still_only leaves the moving parts out of nav_draw (the still frame's hash).
bool fig__nav_moving_box(int box[4]);
extern bool fig__nav_still_only;
/// (the OS's) A screen as it stands, drawn alone at rest (the recent apps' previews; inside gfx_thumb_take).
void fig__nav_draw_screen(const fig_screen_t *s);
/// (the OS's) The transition running now as the board moves it (board.h board_move), `alone`: nothing is drawn over the
/// screens. 0: not so, draw it; 1: draw the frame it goes to (between fig__nav_rest(true) and (false), kept back by
/// gfx_move_next) and ask again; 2: it is on its way, nothing to draw.
int fig__nav_move(bool alone);
void fig__nav_rest(bool on);
/// Draws the stack through f (a dialog shrinks it) at alpha a; returns TimeText's alpha and the lead to show.
float nav_draw(const fig_xf_t *f, float a, const char **lead);
/// The theme screens draw with: the app's seed for an app's screen, the system's for the system's.
const fig_theme_t *nav_theme_of(const fig_screen_t *s);
/// (the OS's: the theme fig_theme gives while it draws something outside the stack; NULL: the system's)
void fig__set_theme(const fig_theme_t *t);
