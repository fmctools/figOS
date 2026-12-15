// (the OS's own side of fig_link.h)
#pragma once
#include "fig_link.h"

// ----- the system's (the OS calls these; apps don't) -----
void fig__link_init(void);
void fig__link_frame(void);
/// (os.c) With the screen off the frame loop sleeps until something is due: when link.c sets this, it says when Link
/// needs the loop next (fig_now seconds; INFINITY: only on an event, which link_net.c's pm_kick brings); unset, the
/// loop runs once a second while a session is up or being made.
extern double (*fig__link_due)(void);
