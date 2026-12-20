// (the OS's own side of fig_perm.h)
#pragma once
#include "fig_perm.h"

// ----- the system's -----
bool fig__mic_speech_in(const int16_t *pcm, size_t n);   // the voice activity test itself (tests)
void fig__perm_kind(fig_perm_kind_t kind, const char **label, const char **allowed, int *icon);   // Settings › Apps' row
void fig__perm_set(const struct fig_app *app, fig_perm_kind_t kind, fig_perm_t v);   // Settings › Apps
void fig__mic_frame(void);                // stops a recording whose app isn't on top any more
bool fig__mic_draw(void);                 // the live-mic indicator, over everything; true when it drew
bool fig__mic_changed(void);              // the indicator came or went since the last frame (a whole frame is due)
