// figOS Link's durable delivery, the device's side (link/SPEC.md §5.8), over the store (lk_store.h): what apps queue
// for host apps (QUEUE, LATEST, files), sent in order at every session, kept until acknowledged, given up when they
// expire or the grant goes; and what host apps queue for the device's apps, delivered once by sequence number, the high
// mark recorded before the ACK. Sans I/O: the caller sends frames and hears frames (link.c on the device; figlink, the
// fake device, on the Mac). Hosts are named by the first 8 bytes of SHA-256 of their key; apps by their id.
//
// Flash writes happen in lkq_step (and lkq_send) only when the caller says it may write (never while the mic records:
// a flash write stalls the cache, and the audio task's stack is in PSRAM); until then what has to be written waits in
// memory, and what depends on it (an ACK to a host) waits with it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "lk_store.h"

#define LKQ_JOBS 16                      // sends waiting to be written to flash
#define LKQ_WINDOW_MSGS 8
#define LKQ_WINDOW_BYTES 65536
#define LKQ_CHUNK 3584                   // a file chunk's data on the wire (the first: less its meta)
#define LKQ_HOSTS 8

typedef struct {
    /// A frame to host for app (type, flags, id, ref, payload). False when it can't go now.
    bool (*send)(void *ctx, const uint8_t host[LKS_HOST], const char *app, uint8_t type, uint8_t flags, uint32_t id, uint16_t ref,
                 const uint8_t *payload, int len);
    /// Frames the transport takes now for host (0: none).
    int (*room)(void *ctx, const uint8_t host[LKS_HOST]);
    /// What became of a message the device queued: code LK_E_OK (acknowledged), the host's refusal (LK_E_*), LK_E_EXPIRED
    /// (never sent; ran out of time), LK_E_TIMEOUT (sent, then ran out of time: the host may have it), LK_E_DENIED
    /// (dropped: the grant went, the host was forgotten).
    void (*done)(void *ctx, const char *app, const uint8_t host[LKS_HOST], uint64_t msg_id, const char *path, int code);
    /// A durable message from host for app (body valid during the call); deadline: seconds of uptime, or < 0 for never.
    /// Returns the outcome the host is told (LK_E_OK, or a refusal for good: LK_E_*), or LKQ_DEFER: it can't be taken now
    /// (storage full): nothing is recorded, nothing acknowledged, the session closes and the host sends it again later.
    int (*deliver)(void *ctx, const char *app, const uint8_t host[LKS_HOST], uint64_t msg_id, uint8_t kind, const char *path,
                   const uint8_t *body, int len, double deadline);
    uint32_t (*utc)(void *ctx);          // the time in UTC seconds; 0 while the clock isn't valid
    double (*uptime)(void *ctx);         // seconds since boot
    void (*random)(void *ctx, void *buf, int n);
    void *ctx;
    /// May the flash be written right now (asked at every write; NULL: what lkq_step was last told). The device says no
    /// while the mic records.
    bool (*can_write)(void *ctx);
    /// A message the device queued is on flash now: it survives a restart (NULL: nobody asks).
    void (*saved)(void *ctx, const char *app, const uint8_t host[LKS_HOST], uint64_t msg_id, const char *path);
} lkq_io_t;

#define LKQ_DEFER (-1)                   // deliver's "not now"

#define LKQ_BOOT_UNKNOWN 0xFFFFFFFFu     // lkq_open's boot when the boot count couldn't be kept: TTLs go by UTC alone

typedef struct lkq lkq_t;

/// boot: this boot's number (it only grows; LKQ_BOOT_UNKNOWN when it couldn't be kept). NULL: no memory.
lkq_t *lkq_open(lks_t *store, const lkq_io_t *io, uint32_t boot);

// ----- sending (the device's apps) -----
/// A durable message (body copied). kind LK_KIND_QUEUE or LK_KIND_LATEST; ttl_s > 0, or −1 (QUEUE only): never
/// expires. 0, or a LK_E_* code: FULL (quota, store, jobs), TOO_BIG, BAD_FRAME (bad path or arguments).
int lkq_send(lkq_t *q, const char *app, const uint8_t host[LKS_HOST], uint8_t kind, int ttl_s, const char *path, const void *body, int len,
             uint32_t quota, uint64_t *msg_id);
/// A file (data and meta copied; written to flash over the next steps). The same codes.
int lkq_send_file(lkq_t *q, const char *app, const uint8_t host[LKS_HOST], int ttl_s, const char *path, const void *meta, int mlen,
                  const void *data, int len, uint32_t quota, uint64_t *msg_id);
/// Still to be acknowledged (in memory or on flash).
bool lkq_pending(lkq_t *q, const char *app, uint64_t msg_id);
/// Its pending messages' ids (oldest first): how many there are (up to max written).
int lkq_list(lkq_t *q, const char *app, uint64_t *ids, int max);
/// Gives a pending message up (no `done`). False when it isn't pending.
bool lkq_cancel(lkq_t *q, const char *app, uint64_t msg_id);
/// Bytes its pending messages take.
uint32_t lkq_used(lkq_t *q, const char *app);

// ----- sessions -----
/// A session with host is up and both named "durable" (or it went down): sending starts again from the oldest.
void lkq_up(lkq_t *q, const uint8_t host[LKS_HOST]);
void lkq_down(lkq_t *q, const uint8_t host[LKS_HOST]);
/// Something is waiting to go to host (the caller holds a session for it).
bool lkq_wants(lkq_t *q, const uint8_t host[LKS_HOST]);

// ----- frames from a host -----
void lkq_on_ack(lkq_t *q, const uint8_t host[LKS_HOST], const char *app, uint32_t seq, uint16_t ref, const uint8_t *payload, int len);
/// A durable MSG (flags as in the frame). False: malformed, more than can wait, or deferred: close the session.
bool lkq_on_msg(lkq_t *q, const uint8_t host[LKS_HOST], const char *app, uint8_t flags, uint32_t seq, const uint8_t *payload, int len);

// ----- grants -----
/// The grant of app (NULL: every app) to host went, or host was forgotten or paired again: its messages are dropped
/// (`done` with LK_E_DENIED), and its streams start over.
void lkq_revoke(lkq_t *q, const char *app, const uint8_t host[LKS_HOST]);

/// Work: writes what waits (if may_write), file chunks, expiries, sending, garbage collection. Every frame.
void lkq_step(lkq_t *q, bool may_write);

/// The receiver's rules (§5.8) as a pure function, for the vectors: given S and H and a frame's stream, seq, left and
/// expires, 0 a resend (ack H), 1 expired, 2 deliver; *S_out, *H_base: the state to go on from (a new stream: H 0).
int lkq_rx_decide(uint32_t S, uint32_t H, uint32_t stream, uint32_t seq, uint32_t left, uint32_t expires, uint32_t utc_now, uint32_t *S_out, uint32_t *H_base);
