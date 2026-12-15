// fig_store_* (sys/fig_store.h) over the store engine (core/store.h) on the `storage` partition; the console's `store`.
#include "fig_os.h"
#include "fig_store.h"
#include "fig_store_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "esp_heap_caps.h"
#ifndef HOST
#include "esp_memory_utils.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#include "figos.h"
#include "part.h"
#include "recovery.h"
#include "store.h"

static const char *TAG = "store";
static fstore_t *S;
static bool tried;

#define VERSION_KEY "\x01version"         // the app's data version (not a key an app can name: it starts with 0x01)

static void cmd_store(const char *a, const char *b);

/// Flash writes turn the caches off: a task whose stack is in PSRAM must never reach them (it would crash).
static bool stack_ok(void)
{
#ifndef HOST
    volatile char here = 0;
    if (esp_ptr_external_ram((const void *)&here)) { ESP_LOGE(TAG, "called from a task whose stack is in PSRAM: refused (use the frame loop)"); return false; }
#endif
    return true;
}

fstore_t *fig__store(void)
{
    if (!stack_ok()) return NULL;
    if (S || tried) return S;
    tried = true;
    if (fig_safe_mode() || fig_resetting()) return NULL;
    part_t p;
    if (!part_open("storage", &p)) { ESP_LOGW(TAG, "no storage partition (the old layout): apps' data can't be kept (figos-board migrate)"); return NULL; }
    int64_t t0 = esp_timer_get_time();
    S = fstore_open(&p);
    if (!S) { ESP_LOGE(TAG, "the store couldn't be opened"); return NULL; }
    int used, fr, keys;
    fstore_stats(S, &used, &fr, &keys, NULL, NULL);
    ESP_LOGI(TAG, "open: %d keys, %d sectors in use, %d free, in %.0f ms", keys, used, fr, (esp_timer_get_time() - t0) / 1000.0);
    fig_console_add("store", cmd_store);
    return S;
}

void fig__store_idle(void) { if (S) fstore_gc_idle(S, 8); }

static uint32_t quota(const fig_app_t *app) { return app->store_quota ? app->store_quota : FIG_STORE_QUOTA_DEFAULT; }
static bool user_key(const char *k) { return k && k[0] && k[0] != 0x01; }

fig_err_t fig_store_get(const fig_app_t *app, const char *key, void *buf, int cap, int *len)
{
    if (!app || !user_key(key) || cap < 0 || (!buf && cap)) return FIG_ERR_ARG;
    if (!fig__store()) return FIG_ERR_IO;
    int n = fstore_get(S, app->id, key, buf, cap);
    if (n < 0) return n;
    if (len) *len = n;
    return n > cap && buf ? FIG_ERR_TOO_BIG : FIG_OK;
}

fig_err_t fig_store_put(const fig_app_t *app, const char *key, const void *value, int len)
{
    if (!app || !user_key(key) || len < 0 || (!value && len)) return FIG_ERR_ARG;
    if (!fig__store()) return FIG_ERR_IO;
    fstore_op_t op = { FSTORE_PUT, key, value, (uint32_t)len };
    return fstore_commit(S, app->id, quota(app), &op, 1);
}

fig_err_t fig_store_delete(const fig_app_t *app, const char *key)
{
    if (!app || !user_key(key)) return FIG_ERR_ARG;
    if (!fig__store()) return FIG_ERR_IO;
    fstore_op_t op = { FSTORE_DEL, key, NULL, 0 };
    return fstore_commit(S, app->id, quota(app), &op, 1);
}

fig_err_t fig_store_clear(const fig_app_t *app)
{
    if (!app) return FIG_ERR_ARG;
    if (!fig__store()) return FIG_ERR_IO;
    fstore_op_t op = { FSTORE_CLEAR, NULL, NULL, 0 };
    return fstore_commit(S, app->id, quota(app), &op, 1);
}

// ----- transactions: the changes in PSRAM until the commit -----

struct fig_store_txn {
    const fig_app_t *app;
    int n;
    bool bad;                             // an argument was refused: the commit fails
    char keys[FSTORE_TXN_OPS][FSTORE_KEY];
    fstore_op_t ops[FSTORE_TXN_OPS];
    uint8_t *vals[FSTORE_TXN_OPS];
};

fig_store_txn_t *fig_store_begin(const fig_app_t *app)
{
    if (!app) return NULL;
    fig_store_txn_t *t = heap_caps_calloc(1, sizeof *t, MALLOC_CAP_SPIRAM);
    if (t) t->app = app;
    return t;
}

static fig_err_t add(fig_store_txn_t *t, uint8_t kind, const char *key, const void *v, int len)
{
    if (!t) return FIG_ERR_ARG;
    if (t->n >= FSTORE_TXN_OPS || !key || strlen(key) >= FSTORE_KEY || len < 0 || len > FIG_STORE_VALUE_MAX || (!v && len)) { t->bad = true; return FIG_ERR_ARG; }
    int i = t->n;
    snprintf(t->keys[i], FSTORE_KEY, "%s", key);
    if (kind == FSTORE_PUT && len) {
        t->vals[i] = heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM);
        if (!t->vals[i]) { t->bad = true; return FIG_ERR_FULL; }
        memcpy(t->vals[i], v, (size_t)len);
    }
    t->ops[i] = (fstore_op_t){ kind, t->keys[i], t->vals[i], (uint32_t)len };
    t->n++;
    return FIG_OK;
}

fig_err_t fig_store_txn_put(fig_store_txn_t *t, const char *key, const void *value, int len)
{
    if (!user_key(key)) { if (t) t->bad = true; return FIG_ERR_ARG; }
    return add(t, FSTORE_PUT, key, value, len);
}
fig_err_t fig_store_txn_delete(fig_store_txn_t *t, const char *key)
{
    if (!user_key(key)) { if (t) t->bad = true; return FIG_ERR_ARG; }
    return add(t, FSTORE_DEL, key, NULL, 0);
}
fig_err_t fig_store_txn_version(fig_store_txn_t *t, uint32_t version)
{
    return add(t, FSTORE_PUT, VERSION_KEY, &version, sizeof version);
}

void fig_store_abort(fig_store_txn_t *t)
{
    if (!t) return;
    for (int i = 0; i < t->n; i++) heap_caps_free(t->vals[i]);
    heap_caps_free(t);
}

fig_err_t fig_store_commit(fig_store_txn_t *t)
{
    if (!t) return FIG_ERR_ARG;
    fig_err_t e = t->bad ? FIG_ERR_ARG : !t->n ? FIG_OK : !fig__store() ? FIG_ERR_IO
                : fstore_commit(S, t->app->id, quota(t->app), t->ops, t->n);
    if (e != FIG_OK && e != FIG_ERR_ARG) ESP_LOGW(TAG, "%s: a commit of %d changes failed (%d)", t->app->id, t->n, e);
    fig_store_abort(t);
    return e;
}

uint32_t fig_store_version(const fig_app_t *app)
{
    uint32_t v = 0;
    if (!app || !fig__store()) return 0;
    return fstore_get(S, app->id, VERSION_KEY, &v, sizeof v) == (int)sizeof v ? v : 0;
}

int fig_store_used(const fig_app_t *app) { return app && fig__store() ? (int)fstore_used(S, app->id) : 0; }
int fig_store_quota(const fig_app_t *app) { return app ? (int)quota(app) : 0; }

typedef struct { void (*each)(const char *, int, void *); void *ctx; int n; } keys_ctx_t;
static void each_key(const char *k, uint32_t len, void *c)
{
    keys_ctx_t *K = c;
    if (!user_key(k)) return;
    K->n++;
    if (K->each) K->each(k, (int)len, K->ctx);
}
int fig_store_keys(const fig_app_t *app, const char *prefix, void (*each)(const char *key, int len, void *ctx), void *ctx)
{
    if (!app || !fig__store()) return 0;
    keys_ctx_t K = { each, ctx, 0 };
    fstore_keys(S, app->id, prefix, each_key, &K);
    return K.n;
}

// ----- the console: `store` (its numbers; read on the console's task, so approximate), `store test` (a two-key
// commit by "figos.test", done on the frame loop, read back: the board's check that the store works) -----

static volatile bool testReq;
void fig__store_console(void)
{
    if (!testReq || !S) return;
    testReq = false;
    static uint32_t n;
    n++;
    fstore_op_t ops[2] = { { FSTORE_PUT, "a", &n, sizeof n }, { FSTORE_PUT, "b", &n, sizeof n } };
    int e = fstore_commit(S, "figos.test", FIG_STORE_QUOTA_DEFAULT, ops, 2);
    uint32_t a = 0, b = 0;
    fstore_get(S, "figos.test", "a", &a, sizeof a); fstore_get(S, "figos.test", "b", &b, sizeof b);
    printf("@STORE test commit %d, read a=%lu b=%lu (wrote %lu)\n", e, (unsigned long)a, (unsigned long)b, (unsigned long)n);
}

static void cmd_store(const char *a, const char *b)
{
    if (!S) { printf("@ERR store: not open\n"); return; }
    if (a && !strcmp(a, "test")) { testReq = true; printf("@OK store test\n"); return; }
    int used, fr, keys;
    uint32_t w, e;
    fstore_stats(S, &used, &fr, &keys, &w, &e);
    printf("@STORE %d keys, %d sectors in use, %d free, room %lu KB, %lu writes and %lu erases since boot\n", keys, used, fr,
           (unsigned long)(fstore_room(S) / 1024), (unsigned long)w, (unsigned long)e);
}

// ----- an app's settings (fig_settings.h): an NVS namespace of its own -----

void fig__settings_ns(const char *app_id, char out[16])
{
    uint32_t h = 2166136261u;
    for (const char *p = app_id; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    snprintf(out, 16, "a.%08x", (unsigned)h);
}
static bool key_ok(const char *key)
{
    if (!key || !key[0] || strlen(key) > FIG_SETTINGS_KEY_MAX) return false;
    for (const char *p = key; *p; p++) if (*p <= ' ' || *p == '/' || *p == 127) return false;
    return true;
}
bool fig_settings_get(const fig_app_t *app, const char *key, char *out, size_t n)
{
    if (out && n) out[0] = 0;
    if (!app || !app->id || !key_ok(key) || !out || !n) return false;
    char ns[16];
    fig__settings_ns(app->id, ns);
    return settings_get_in(ns, key, out, n);
}
bool fig_settings_set(const fig_app_t *app, const char *key, const char *value)
{
    if (!app || !app->id || !key_ok(key)) return false;
    char ns[16];
    fig__settings_ns(app->id, ns);
    return settings_set_in(ns, key, value);
}
