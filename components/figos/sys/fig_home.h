// (the OS's own: the home pager in home.c and the gesture tour in tour.c)
#pragma once
#include <stdbool.h>

/// The home pager: page 0 the notifications, 1 the watch face, 2… the tiles.
enum { FIG_PAGE_NOTES = 0, FIG_PAGE_FACE = 1 };
/// Going home with screens above the face: the pager is put on the face at once (the home motion shows it).
void fig__home_reset(void);
/// A home press with nothing above the face: from another page the face zooms in; on the face, a nudge.
void fig__home_press(void);
/// The page showing (its nearest while paging); fig__home_paging: the pager moves or a finger drags it.
int fig__home_page(void);
bool fig__home_paging(void);
/// How many tiles there are (pages 2…).
int fig__home_tiles(void);

// ----- the gesture tour (tour.c; nav-model §4.8) -----
/// Starts it from the face (the home motion first when screens are above it).
void fig_tour_start(void);
bool fig_tour_on(void);
void fig_tour_step(float dt);
void fig_tour_draw(void);
/// A touch: true when the tour took it (its Skip button); everything else goes on to the screens.
bool fig_tour_touch(bool on, float x, float y);
/// A gesture that began on Skip and moved: true once, with where it began (the screens get the finger from there, so
/// a swipe keeps its whole length).
bool fig_tour_handover(float *x, float *y);
