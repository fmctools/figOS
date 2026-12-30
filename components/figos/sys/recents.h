// (the OS's own) the recent apps screen (sys/recents.c). Frame loop only.
#pragma once
#include <stdbool.h>

/// Each frame, after the screens stepped: notes the app in front, and pictures the screen of one just left.
void fig__recents_frame(void);
/// Shows the screen, over the face.
void fig__recents_open(void);
/// The oldest picture dropped, for an app's memory (it is taken again when that app is next left). false: none left.
bool fig__recents_let_go(void);
