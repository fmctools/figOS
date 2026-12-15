// figOS Link's durable store (link/SPEC.md §5.8): what the device
// keeps on flash for durable delivery, in its own partition ("figstore"), as a log of records that survives a power cut
// at any moment.
//
//   - The partition is a ring of 4 KB sectors. Each used sector starts with a header (a magic, its sequence number, a
//     CRC); records are appended after it, each with its length, type and a CRC over all of it. Nothing is ever
//     rewritten in place: a newer record supersedes an older one, and garbage is collected sector by sector, oldest
//     first, by copying what is still live to the head and erasing the sector.
//   - A power cut while a record is written leaves a record whose CRC fails: it and everything after it in that sector
//     are ignored and the sector takes no more records (a fresh one is started), so a torn write loses only the record
//     being written. Before a sector is erased, an ERASE record naming it (and its sequence number) is written: if the
//     erase is cut short, the half-erased sector is recognised and erased again, never read.
//   - What's live is computed from records, not from their absence: a message is live while its peer's state says it
//     hasn't been acknowledged and no DROP names it, so a record that reappears from a half-erased sector can't come
//     back to life.
//
// Records: PEER (per app and host: the stream this device sends in, its next number, the highest acknowledged; the
// stream it reads and the highest it handled; a version), MSG (a durable message, or a file's header, written after
// its chunks), CHUNK (a part of a file), DROP (a message given up: expired, replaced, cancelled), ERASE.
//
// No I/O of its own: the caller gives read/write/erase functions (esp_partition on the board, a file or memory on the
// Mac). Not thread-safe; on the board every call runs on the frame loop (flash writes stall the cache: never from a
// task whose stack is in PSRAM).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LKS_SECTOR 4096u
#define LKS_APP 24                       // an app id, NUL-padded (≤ 23 bytes)
#define LKS_HOST 8                       // a host app: the first 8 bytes of SHA-256 of its key
#define LKS_PATH 48
#define LKS_REC_MAX (LKS_SECTOR - 16 - 8)            // a record's payload, at most
#define LKS_MSG_HDR (LKS_APP + LKS_HOST + 32)        // a MSG record's fixed part
#define LKS_BODY_MAX 3800                            // a durable message's body, at most (with its path, one record)
#define LKS_CHUNK_HDR (LKS_APP + LKS_HOST + 12)
#define LKS_CHUNK_MAX 3968                           // a file chunk's data, at most
#define LKS_META_MAX 512
#define LKS_FILE_MAX (512u * 1024u)

#define LKS_MAX_PEERS 64
#define LKS_MAX_MSGS 512
#define LKS_MAX_CHUNKS 1024
#define LKS_MAX_MARKS 8

typedef struct {
    bool (*read)(void *ctx, uint32_t addr, void *buf, size_t n);
    bool (*write)(void *ctx, uint32_t addr, const void *buf, size_t n);   // flash: bits only go from 1 to 0
    bool (*erase)(void *ctx, uint32_t addr);                              // the sector at addr, to all 0xFF
    void *ctx;
    uint32_t size;                                                         // bytes, a multiple of LKS_SECTOR, ≥ 8 sectors
} lks_flash_t;

typedef struct {                         // per app and host app
    uint32_t tx_stream, tx_next, tx_acked;
    uint32_t rx_stream, rx_high;
} lks_peer_t;

enum { LKS_F_FILE = 1, LKS_F_NOEXP = 2 };

typedef struct {
    char app[LKS_APP];
    uint8_t host[LKS_HOST];
    uint32_t stream, seq;
    uint8_t kind, flags;                 // kind: 1 QUEUE, 2 LATEST; flags: LKS_F_*
    uint32_t boot;                       // the boot it was made in
    uint32_t up_deadline;                // seconds since that boot past which it expires (with a TTL)
    uint32_t utc_deadline;               // its deadline in UTC seconds, when the clock was valid then (0: none)
    uint32_t len;                        // the body's length, or the file's
    uint16_t meta_len;                   // a file's meta (the body of its MSG record)
    char path[LKS_PATH];
    // the store's
    uint32_t addr;                       // its MSG record
    uint32_t body;                       // where its body (or meta) starts
    bool live;                           // false: given up or acknowledged (the record is still on flash)
    bool sent;                           // (the caller's) sent at least once since boot
} lks_msg_t;

typedef struct lks lks_t;

/// Opens the store on that flash: reads it, recovers from a power cut, indexes it. NULL: no memory, or the flash can't
/// be read. A store that holds nothing valid is formatted (every sector erased as it's first used).
lks_t *lks_open(const lks_flash_t *f);
void lks_close(lks_t *s);

/// The state for (app, host); false when there's none.
bool lks_peer_get(lks_t *s, const char *app, const uint8_t host[LKS_HOST], lks_peer_t *out);
/// Writes it (a new version). Messages of its tx_stream up to tx_acked, and of any other stream, stop being live.
bool lks_peer_put(lks_t *s, const char *app, const uint8_t host[LKS_HOST], const lks_peer_t *p);
/// Forgets (app, host) — or, app NULL, every app of that host: its state and every message for it.
bool lks_peer_delete(lks_t *s, const char *app, const uint8_t host[LKS_HOST]);

/// Adds a durable message (m: everything but the store's fields; body: its body, len m->len). Its peer must exist and
/// m->stream be its tx_stream. The index of the new message, or −1 (flash full, a write failed, too long).
int lks_msg_add(lks_t *s, const lks_msg_t *m, const void *body);
/// A file: its chunks first (in order, from offset 0), then lks_file_commit with its meta, which writes the MSG record
/// (the commit point: chunks without one are garbage after a restart). lks_file_abort gives one up.
bool lks_file_begin(lks_t *s, const char *app, const uint8_t host[LKS_HOST], uint32_t stream, uint32_t seq);
bool lks_file_chunk(lks_t *s, uint32_t offset, const void *data, size_t n);
int  lks_file_commit(lks_t *s, const lks_msg_t *m, const void *meta);
void lks_file_abort(lks_t *s);
/// Gives a message up for good (a DROP record).
bool lks_msg_drop(lks_t *s, int i);

/// The messages: 0…count−1 (live or not: check .live). Indices are stable until the next write that moves records
/// (GC); look them up again after a write.
int lks_msg_count(const lks_t *s);
lks_msg_t *lks_msg_at(lks_t *s, int i);
/// Reads n bytes of message i's body (a file: its data) from off. False when it can't.
bool lks_read(lks_t *s, int i, uint32_t off, void *buf, size_t n);

/// Reads a file's meta (n ≤ its meta_len).
bool lks_read_meta(lks_t *s, int i, void *buf, size_t n);

/// Bytes the live messages of app take on flash (NULL: all).
uint32_t lks_used(const lks_t *s, const char *app);
/// Bytes that can still be stored, roughly (what the free and reclaimable sectors hold, less the reserve).
uint32_t lks_room(const lks_t *s);
/// One step of garbage collection when free sectors run low (one sector copied and erased at most). True when it did
/// something. Call it when a pause doesn't matter (not while recording audio: flash writes stall the cache).
bool lks_gc_step(lks_t *s);
/// Sectors erased and ready.
int lks_free_sectors(const lks_t *s);
/// For tests and the console: sectors in use, records, how many writes and erases since open.
void lks_stats(const lks_t *s, int *used, int *free, uint32_t *writes, uint32_t *erases);

/// CRC-32 (IEEE, as zlib's crc32).
uint32_t lks_crc32(uint32_t crc, const void *buf, size_t n);
