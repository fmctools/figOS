#include "fig_os.h"
#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "logring.h"
#include "nvs.h"
#include "nvs_flash.h"

static char ns[16] = "figos";   // the NVS namespace (settings_namespace)
static bool closed;             // settings_close, or NVS couldn't be opened (settings_init)
static char failWhy[64];

void settings_namespace(const char *name) { if (name && *name) { strncpy(ns, name, sizeof ns - 1); ns[sizeof ns - 1] = 0; } }

bool settings_init(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_OK) { closed = false; logring_secret_settings(); return true; }
    // never erased here: full pages or a newer firmware's format would lose Wi-Fi, pairings and
    // Link's identity before anyone chose to. The partition is kept as it is; recovery starts safe mode with defaults and
    // only a factory reset (journaled, asked for) erases it.
    snprintf(failWhy, sizeof failWhy, "%s", e == ESP_ERR_NVS_NO_FREE_PAGES ? "The settings are full and can't be read"
             : e == ESP_ERR_NVS_NEW_VERSION_FOUND ? "The settings are from a newer firmware" : "The settings can't be read");
    ESP_LOGE("settings", "nvs_flash_init: %s (0x%x): kept as they are, not erased", esp_err_to_name(e), (unsigned)e);
    closed = true;
    return false;
}
const char *settings_failure(void) { return failWhy; }

bool settings_get_in(const char *space, const char *key, char *out, size_t n)
{
    nvs_handle_t h;
    if (n) out[0] = 0;
    if (closed) return false;
    if (nvs_open(space, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = n;
    bool ok = nvs_get_str(h, key, out, &len) == ESP_OK && out[0];
    nvs_close(h);
    return ok;
}
bool settings_get(const char *key, char *out, size_t n) { return settings_get_in(ns, key, out, n); }

bool settings_set_in(const char *space, const char *key, const char *value)
{
    nvs_handle_t h;
    if (closed || nvs_open(space, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e;
    if (value && *value) { logring_secret_setting(key, value); e = nvs_set_str(h, key, value); }   // (registered before it's anywhere)
    else { e = nvs_erase_key(h, key); if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK; }
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}
bool settings_set(const char *key, const char *value) { return settings_set_in(ns, key, value); }

bool settings_erase_apps(void)
{
    if (closed) return false;
    for (int round = 0; round < 64; round++) {            // (an erase ends the iteration: one namespace a round)
        char found[16] = "";
        nvs_iterator_t it = NULL;
        for (esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY, &it); e == ESP_OK; e = nvs_entry_next(&it)) {
            nvs_entry_info_t info;
            nvs_entry_info(it, &info);
            if (!strncmp(info.namespace_name, "a.", 2)) { snprintf(found, sizeof found, "%s", info.namespace_name); break; }
        }
        nvs_release_iterator(it);
        if (!found[0]) return true;
        if (!settings_erase_namespace(found)) return false;
    }
    return false;
}

int settings_keys(void (*each)(const char *key, void *ctx), void *ctx)
{
    if (closed) return 0;
    nvs_iterator_t it = NULL;
    int n = 0;
    for (esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_ANY, &it); e == ESP_OK; e = nvs_entry_next(&it)) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (each) each(info.key, ctx);
        n++;
    }
    nvs_release_iterator(it);
    return n;
}

bool settings_erase_namespace(const char *name)
{
    nvs_handle_t h;
    if (closed) return false;
    esp_err_t e = nvs_open(name, NVS_READWRITE, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) return true;          // (nothing there)
    if (e != ESP_OK) return false;
    e = nvs_erase_all(h);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

int settings_count_namespace(const char *name)
{
    if (closed) return -1;
    nvs_iterator_t it = NULL;
    int n = 0;
    for (esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, name, NVS_TYPE_ANY, &it); e == ESP_OK; e = nvs_entry_next(&it)) n++;
    nvs_release_iterator(it);
    return n;
}

void settings_close(void) { if (!closed) { closed = true; nvs_flash_deinit(); } }
