// (the OS's own side of fig_http.h)
#pragma once
#include "fig_http.h"

// the OS's: every frame, before the apps' on_frame
void fig__http_frame(void);
