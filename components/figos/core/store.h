// The apps' data store (design/os/foundation.md "Storage"): keys and values per app, written in
// transactions that survive a power cut at any moment, on the `storage` partition. The app API over it is
// sys/fig_store.h (fig_store_*); this is the engine, on any flash (part_t), so the tests can cut the power anywhere.
//
//   - A log of CRC'd records on a ring of 4 KB sectors, as figOS Link's store (lk_store.h): nothing is rewritten in
//     place; garbage is collected oldest sector first, by copying what's live to the head and erasing the sector, with
//     an ERASE record written first so a half-erased sector is erased again at the next open, never read.
//   - A transaction's records carry its number and become real only with its COMMIT record, written last: after a cut
//     a transaction is all there or not at all. A transaction of one change is a single self-committing record.
//     A commit returns once its last byte is written: an acknowledged commit survives a cut. A transaction spanning
//     sectors survives its first sectors being collected: collection copies every live value of a sector to the head
//     before it erases it, and the COMMIT names the sector its first record went to, so the open knows the part that's
//     gone was carried forward and applies what's left of the transaction (store.c, replay).
//   - Garbage collection inside a commit is bounded (16 steps; FULL past them, nothing written): the frame loop's task
//     watchdog is 3 s. Opening reads each sector once, whole.
//   - Room is checked before anything is written: a commit that can't fit (after collecting garbage) or would take an
//     app past its quota writes nothing and says FIG_ERR_FULL or FIG_ERR_QUOTA.
//
// Not thread-safe: every call on one task, whose stack is in internal RAM (flash writes turn the caches off).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "part.h"

#define FSTORE_APP 24                     // an app id, ≤ 23 bytes
#define FSTORE_KEY 32                     // a key, ≤ 31 bytes
#define FSTORE_VALUE_MAX 3968             // a value, at most (one record fits a sector)
#define FSTORE_TXN_OPS 16                 // changes in one transaction, at most
#define FSTORE_TXN_BYTES (16 * 1024)      // and their values, together
#define FSTORE_MAX_KEYS 1024              // keys on the device, every app's
#define FSTORE_APP_KEYS 256               // keys of one app with a quota, so one app can't take every key

enum { FSTORE_PUT = 1, FSTORE_DEL, FSTORE_CLEAR };
typedef struct {
    uint8_t kind;                         // FSTORE_PUT, _DEL, _CLEAR (every key of the app)
    const char *key;
    const void *value;
    uint32_t len;
} fstore_op_t;

typedef struct fstore fstore_t;

/// Reads the store, recovers from a cut, indexes it. NULL: no memory or the flash can't be read.
fstore_t *fstore_open(const part_t *p);
void fstore_close(fstore_t *s);
/// A value: its length (bytes copied: up to cap), or FIG_ERR_NOT_FOUND.
int fstore_get(fstore_t *s, const char *app, const char *key, void *buf, int cap);
/// Applies the ops as one transaction for app, within quota bytes (record sizes on flash). FIG_OK, or an error with
/// nothing changed: FIG_ERR_QUOTA, FIG_ERR_FULL, FIG_ERR_ARG (too many ops, a key or value too long), FIG_ERR_IO.
int fstore_commit(fstore_t *s, const char *app, uint32_t quota, const fstore_op_t *ops, int n);
/// Bytes app's live records take on flash.
uint32_t fstore_used(const fstore_t *s, const char *app);
/// Bytes a new record could still take, roughly (free and reclaimable sectors, less the reserve).
uint32_t fstore_room(const fstore_t *s);
/// app's keys starting with prefix (NULL: all), in no order. The count.
int fstore_keys(fstore_t *s, const char *app, const char *prefix, void (*each)(const char *key, uint32_t len, void *ctx), void *ctx);
/// For tests and the console: sectors in use and free, live keys, writes and erases since open.
void fstore_stats(const fstore_t *s, int *used, int *free, int *keys, uint32_t *writes, uint32_t *erases);
/// One step of garbage collection while fewer than want_free sectors are free (a sector erase, ~14 ms, and a copy of
/// what's live in it): call it when a pause doesn't matter. True when it did something.
bool fstore_gc_idle(fstore_t *s, int want_free);
/// Called now and then while a long open runs (every few dozen sectors): the board feeds the task watchdog there.
void fstore_set_tick(void (*fn)(void));
