// (the OS's own side of fig_widgets.h)
#pragma once
#include "fig_widgets.h"

/// Clears what lies outside the round glass (after drawing past it: the panel shows nothing there).
void fig_clear_outside_glass(void);
/// (the OS's) Screens' EdgeButtons are neither drawn nor hit while another owns the bottom (the gesture tour's Skip).
extern bool fig__edge_hidden;
/// (the OS's) EdgeButtons drawn since it was last zeroed; inside a list's rows (no bottom-band check there); pills
/// reported in the bottom band so far (each one also logged as an error).
extern int fig__edge_drawn;
extern bool fig__in_list;
extern bool fig__in_screen;           // (nav draws a screen: the bottom-band check looks only there)
extern int fig__bottom_pills;
