// Commands over the USB cable (console.c lists the OS's own); apps add theirs with fig_console_add.
#pragma once
#include <stdbool.h>

/// A command: its first word after the name, and the rest of the line (either may be NULL). Runs on the console's task.
typedef void (*fig_console_fn)(const char *a, const char *rest);
void fig_console_add(const char *name, fig_console_fn fn);

