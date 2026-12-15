// (the OS's own side of fig_textview.h)
#pragma once
#include "fig_textview.h"

/// The text view drawn last (the scenario words' target), NULL when none is on screen.
fig_textview_t *fig__textview_focus(void);
