// Settings kept in flash (NVS), strings by key: the OS's (ssid, pass, vol, bright, …). Apps have their own namespaces,
// through fig_settings_* (include/fig_settings.h); this header isn't theirs.
#pragma once
#include <stdbool.h>
#include <stddef.h>

/// The NVS namespace to keep them in (before settings_init; "figos" by default). A product keeps its own so a
/// device that ran an earlier firmware keeps its Wi-Fi and its apps' keys.
void settings_namespace(const char *name);
/// Opens NVS. False when it can't be read (full pages, a newer firmware's format, damage): nothing is erased, every
/// get finds nothing and every set fails, and fig_run starts safe mode (settings_failure says why, in words).
bool settings_init(void);
const char *settings_failure(void);
bool settings_get(const char *key, char *out, size_t n);
/// A value (NULL or "": the key erased). False when NVS didn't take it.
bool settings_set(const char *key, const char *value);
/// The same in a namespace of its own (an app's: fig_settings_*).
bool settings_get_in(const char *ns, const char *key, char *out, size_t n);
bool settings_set_in(const char *ns, const char *key, const char *value);
/// Every app's namespace ("a." + a hash of its id) erased (Reset app data). False when NVS failed.
bool settings_erase_apps(void);
/// Every key in this device's namespace (the resets: Reset app data keeps only the system's keys). The count.
int settings_keys(void (*each)(const char *key, void *ctx), void *ctx);
/// Every key of another NVS namespace erased (the network reset: ESP-IDF's Wi-Fi keeps its own copy in "nvs.net80211").
/// False when NVS failed. And how many keys a namespace has (−1: NVS closed).
bool settings_erase_namespace(const char *ns);
int settings_count_namespace(const char *ns);
/// NVS closed (a reset is about to erase its partition): settings_get finds nothing and settings_set does nothing.
void settings_close(void);
