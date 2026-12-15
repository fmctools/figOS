// An app's data on flash keys and values, written
// in transactions that survive a power cut at any moment. Each app has its own keys (other apps can't see them), a quota
// (fig_app_t.store_quota, 256 KB if 0, and at most 256 keys) and a data version for its own migrations.
//
//   char buf[64]; int n;
//   if (fig_store_get(&APP, "best", buf, sizeof buf, &n) == FIG_OK) { … }       // n: the value's length
//   fig_store_put(&APP, "best", &score, sizeof score);                          // one change: a transaction of its own
//
//   fig_store_txn_t *t = fig_store_begin(&APP);                                 // several, all or none
//   fig_store_txn_put(t, "game", board, sizeof board);
//   fig_store_txn_put(t, "score", &score, sizeof score);
//   fig_err_t e = fig_store_commit(t);     // FIG_OK once it's on flash; else nothing of it was written:
//                                          // FIG_ERR_QUOTA (past the app's quota), FIG_ERR_FULL (the device's storage),
//                                          // FIG_ERR_ARG, FIG_ERR_IO (the flash; or no storage: safe mode, an old layout)
//
//   if (fig_store_version(&APP) < 2) {     // migrating the app's data: the change and the new version in one commit
//       fig_store_txn_t *m = fig_store_begin(&APP); …; fig_store_txn_version(m, 2); fig_store_commit(m);
//   }
//
// Keys: 1–31 bytes. A value: up to FIG_STORE_VALUE_MAX (3,968 bytes); keep bigger data in several keys. A transaction:
// up to 16 changes and 16 KB. Calls run on the frame loop (callbacks, on_start, on_frame): a commit writes flash there
// (≤ 1.5 ms a 256-byte page; when the store must collect garbage, ~14 ms a sector). Settings (settings_get/set) stay
// for small device preferences; the store is for an app's data. Settings › Apps › the app shows the space it uses;
// Settings › System › Reset app data clears every app's.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "fig_err.h"

struct fig_app;

#define FIG_STORE_VALUE_MAX 3968
#define FIG_STORE_QUOTA_DEFAULT (256u * 1024u)

typedef struct fig_store_txn fig_store_txn_t;

/// A value: FIG_OK and *len its length (len may be NULL). FIG_ERR_NOT_FOUND: no such key. FIG_ERR_TOO_BIG: it's longer
/// than cap (*len says how long; cap bytes were copied). buf NULL, cap 0: its length alone.
fig_err_t fig_store_get(const struct fig_app *app, const char *key, void *buf, int cap, int *len);
fig_err_t fig_store_put(const struct fig_app *app, const char *key, const void *value, int len);
fig_err_t fig_store_delete(const struct fig_app *app, const char *key);
/// Every key of the app, in one transaction.
fig_err_t fig_store_clear(const struct fig_app *app);

/// A transaction (NULL: no memory). Changes are kept in RAM until fig_store_commit, which frees it (as abort does).
fig_store_txn_t *fig_store_begin(const struct fig_app *app);
fig_err_t fig_store_txn_put(fig_store_txn_t *t, const char *key, const void *value, int len);
fig_err_t fig_store_txn_delete(fig_store_txn_t *t, const char *key);
/// The app's data version after this transaction.
fig_err_t fig_store_txn_version(fig_store_txn_t *t, uint32_t version);
fig_err_t fig_store_commit(fig_store_txn_t *t);
void fig_store_abort(fig_store_txn_t *t);

/// The app's data version (0 until it sets one).
uint32_t fig_store_version(const struct fig_app *app);
/// Bytes the app's data takes on flash, and its quota.
int fig_store_used(const struct fig_app *app);
int fig_store_quota(const struct fig_app *app);
/// The app's keys that start with prefix (NULL: all). The count.
int fig_store_keys(const struct fig_app *app, const char *prefix, void (*each)(const char *key, int len, void *ctx), void *ctx);

