// (the OS's own side of fig_store.h)
#pragma once
#include "fig_store.h"

/// An app's settings namespace, from its id ("a." + a hash).
void fig__settings_ns(const char *app_id, char out[16]);

/// (The OS's) the store on the storage partition, opened on first use; NULL in safe mode or on an old layout.
struct fstore *fig__store(void);
/// (The OS's) a step of garbage collection when the screen is off and nothing is busy.
void fig__store_idle(void);
/// (The OS's) the console's `store test`, on the frame loop.
void fig__store_console(void);
