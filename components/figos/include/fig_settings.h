// An app's small preferences: strings by key, kept in flash, its own. No other app sees them, and an app can't reach the
// system's settings (the Wi-Fi network and password, Link's keys). For data, use the store (fig_store.h).
//
//   char u[4];
//   if (fig_settings_get(&APP, "unit", u, sizeof u)) { … }
//   fig_settings_set(&APP, "unit", "c");            // NULL or "": erased
#pragma once
#include <stdbool.h>
#include <stddef.h>

struct fig_app;

#define FIG_SETTINGS_KEY_MAX 15                      // bytes in a key
/// The value of key in out (at most n bytes, NUL included). False: no such key, or a bad argument (out is then "").
bool fig_settings_get(const struct fig_app *app, const char *key, char *out, size_t n);
/// Sets it (NULL or "": erases it). False: a bad key, or the flash didn't take it.
bool fig_settings_set(const struct fig_app *app, const char *key, const char *value);
