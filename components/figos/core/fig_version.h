// figOS's firmware version: this line is the one place it's written (README.md, "Versioning"). The root CMakeLists.txt
// reads it into PROJECT_VER, with the commit after a +. A release tag must match it.
#pragma once

#define FIG_OS_VERSION "0.1.0"

#ifndef HOST
#include <string.h>
#include "esp_app_desc.h"
// the commit this firmware was built from (8 hex digits, -dirty with uncommitted changes), or "unknown"
static inline const char *fig_os_commit(void)
{
    const char *p = strchr(esp_app_get_description()->version, '+');
    return p ? p + 1 : "unknown";
}
#else
static inline const char *fig_os_commit(void) { return "simulator"; }
#endif
