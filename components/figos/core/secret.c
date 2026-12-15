// See secret.h: the board's backend (NVS). The host harness has its own (tools/host/src/board_host.c).
#include "fig_os.h"
#include "secret.h"

#include "nvs.h"

#define NS "figsec"

int secret_get(const char *key, void *buf, size_t cap)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return -1;
    size_t n = cap;
    esp_err_t e = nvs_get_blob(h, key, buf, &n);
    nvs_close(h);
    return e == ESP_OK ? (int)n : -1;
}

bool secret_set(const char *key, const void *buf, size_t n)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, key, buf, n) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool secret_erase(const char *key)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_erase_key(h, key);
    bool ok = (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}
