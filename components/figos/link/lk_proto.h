// figOS Link's wire protocol, the device's side, sans I/O (link/SPEC.md): records, frames, pairing (Noise XX with
// commit/reveal and a 6-digit code) and sessions (Noise IK, HELLO, then frames). The caller moves records (the bytes
// between TCP's 2-byte length prefixes) in and out; nothing here touches a socket, a clock or storage.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "noise.h"

#define LK_VERSION_MAJOR 1
#define LK_VERSION_MINOR 0
#define LK_PAYLOAD_MAX 4096                         // a frame's payload, at most
#define LK_FRAME_HDR 12
#define LK_RECORD_MAX (LK_FRAME_HDR + LK_PAYLOAD_MAX + 16)   // the largest record either side may send or accept
#define LK_PATH_MAX 47
#define LK_NAME_MAX 47                              // host and computer names, bytes (UTF-8)
#define LK_APPID_MAX 23
#define LK_MAX_REQ_APPS 8                           // apps a host may ask for at pairing
#define LK_MAX_CAPS 160                             // its capabilities for one app, comma-separated

// frame types (§5)
enum { LK_HELLO = 0, LK_MSG, LK_ACK, LK_REQ, LK_RSP, LK_ITEMS, LK_CURSOR, LK_CHAN_OPEN, LK_CHAN_ACCEPT, LK_CHAN_DATA,
       LK_CHAN_CREDIT, LK_CHAN_CLOSE, LK_ERR, LK_PING };
#define LK_FLAG_PONG 0x01                           // PING: this is the answer
// error codes (RSP's and ERR's ref, §5.6)
enum { LK_E_OK = 0, LK_E_DENIED, LK_E_OFFLINE, LK_E_NO_HOST, LK_E_TIMEOUT, LK_E_FULL, LK_E_TOO_BIG, LK_E_BUSY,
       LK_E_EXPIRED, LK_E_REMOTE, LK_E_UNKNOWN_APP, LK_E_UNKNOWN_PATH, LK_E_BAD_FRAME, LK_E_VERSION };

typedef struct {
    uint8_t type, flags, app;
    uint32_t id;
    uint16_t ref;
    const uint8_t *payload;
    uint16_t len;
} lk_frame_t;

/// Header + payload into out; the length, or −1 when it doesn't fit or the payload is too long.
int lk_frame_encode(const lk_frame_t *f, uint8_t *out, size_t cap);
/// A frame from a decrypted record; −1 when malformed (a fatal error: close the session). Payload points into in.
int lk_frame_decode(const uint8_t *in, size_t n, lk_frame_t *f);
/// MSG payload: id_hi ‖ path ‖ body. −1: bad path or too long.
int lk_msg_encode(uint32_t id_hi, const char *path, const void *body, size_t blen, uint8_t *out, size_t cap);
int lk_msg_decode(const uint8_t *p, size_t n, uint32_t *id_hi, char path[LK_PATH_MAX + 1], const uint8_t **body, size_t *blen);
/// REQ payload: timeout_ms ‖ path ‖ body.
int lk_req_encode(uint32_t timeout_ms, uint64_t op, const char *path, const void *body, size_t blen, uint8_t *out, size_t cap);
int lk_req_decode(const uint8_t *p, size_t n, uint32_t *timeout_ms, uint64_t *op, char path[LK_PATH_MAX + 1], const uint8_t **body, size_t *blen);
// durable messages and files (§5.8): MSG flags, the payload's fields, ACK
#define LK_FLAG_DURABLE 0x02
#define LK_FLAG_FILE 0x04
enum { LK_KIND_QUEUE = 1, LK_KIND_LATEST = 2 };
#define LK_NEVER 0xFFFFFFFFu                        // `left` of a message that never expires
#define LK_DURABLE_HDR 14                           // stream, kind, expires, left, path length
#define LK_FILE_HDR 10                              // total, offset, meta length
#define LK_META_MAX 512
#define LK_FILE_TOTAL_MAX (1024u * 1024u)
typedef struct {
    uint32_t stream;
    uint8_t kind;
    uint32_t expires, left;
    char path[LK_PATH_MAX + 1];
    const uint8_t *body; size_t blen;               // a file chunk: its data
    bool file;
    uint32_t total, offset;                         // a file chunk's
    const uint8_t *meta; size_t mlen;               // (offset 0 only)
} lk_durable_t;
/// A durable MSG's payload (d->file: a chunk). Its length, or −1 (bad path, too long, bad fields).
int lk_durable_encode(const lk_durable_t *d, uint8_t *out, size_t cap);
/// Parses one (file: the FILE flag was set); pointers into p. −1 when malformed (close the session).
int lk_durable_decode(const uint8_t *p, size_t n, bool file, lk_durable_t *d);

/// A path: 1…47 bytes of [a-z0-9._/-]: segments separated by single '/', none empty, none "." or "..".
bool lk_path_ok(const char *path);

/// The fingerprint of a static public key: the first 8 bytes of its SHA-256, as 16 upper-case hex digits.
void lk_fingerprint(const uint8_t pub[32], char out[17]);

/// Sends one record; false when it didn't all go out (the caller then fails the pairing or session).
typedef bool (*lk_send_fn)(void *ctx, const uint8_t *rec, size_t n);

// ----- pairing, the device's side (§4) -----

enum { LK_PK_REQ = 1, LK_PK_COMMIT, LK_PK_NONCE, LK_PK_REVEAL, LK_PK_CONFIRM, LK_PK_DONE, LK_PK_STORED, LK_PK_ABORT = 15 };
enum { LK_AB_DECLINED = 1, LK_AB_TIMEOUT, LK_AB_COMMIT, LK_AB_BAD, LK_AB_BUSY, LK_AB_MAC };

typedef enum {
    LK_PAIR_PREAMBLE, LK_PAIR_MSG1, LK_PAIR_MSG3, LK_PAIR_REQ, LK_PAIR_NONCE,
    LK_PAIR_DECIDE,                      // the code is shown; the user's Allow and the host's confirmation are awaited
    LK_PAIR_DONE_WAIT,                   // allowed and confirmed: waiting for the host's DONE
    LK_PAIR_STORE,                       // the host stored the device: the service stores the host, then lk_pair_stored
    LK_PAIR_PAIRED, LK_PAIR_FAILED,
} lk_pair_state_t;

typedef struct {
    char id[LK_APPID_MAX + 1];
    char caps[LK_MAX_CAPS];              // comma-separated
} lk_app_req_t;

typedef struct {
    lk_pair_state_t state;
    int fail;                            // LK_AB_* when failed (or the peer's reason)
    bool peer_aborted;
    lk_handshake_t hs;
    lk_cipher_t tx, rx;
    uint8_t kc[32], h[32], nw[16], nm[16], cw[32];
    char code[7];                        // "123456"
    bool allowed, host_confirmed;
    // what the host said
    uint8_t host_pub[32];
    char host_name[LK_NAME_MAX + 1], computer[LK_NAME_MAX + 1], platform[16];
    uint16_t host_port;                  // where the host takes sessions (0: not said; DNS-SD finds it)
    lk_app_req_t apps[LK_MAX_REQ_APPS];
    int napps;
    char device_info[160];                // the JSON the device sends with its commitment
#ifdef LK_TESTING
    bool fixed;                          // tests only: a fixed ephemeral and nonce (lk_pair_test_fix)
    uint8_t fixed_e[32], fixed_nw[16];
#endif
    lk_send_fn send;
    void *ctx;
    uint8_t work[1600];                  // the record being sent (the struct lives in PSRAM: no statics)
    uint8_t pt[1400];                    // a decrypted pairing message
} lk_pair_t;

/// Starts the device's side of a pairing (the device listens; the host connects). device_info: {"name":…,"os":…}.
void lk_pair_init(lk_pair_t *p, const uint8_t device_priv[32], const char *device_info, lk_send_fn send, void *ctx);
#ifdef LK_TESTING
/// Tests only: after lk_pair_init, a fixed ephemeral and Nw (the vectors).
void lk_pair_test_fix(lk_pair_t *p, const uint8_t e[32], const uint8_t nw[16]);
#endif
/// A record from the host. Returns the state after it.
lk_pair_state_t lk_pair_input(lk_pair_t *p, const uint8_t *rec, size_t n);
/// The user tapped Allow with these apps switched on (ids, NULL-terminated or n): sends the device's confirmation.
void lk_pair_allow(lk_pair_t *p, const char *const *granted, int n);
/// The user said no (or the window closed): sends ABORT with the reason.
void lk_pair_abort(lk_pair_t *p, int reason);
/// The service stored the host (in LK_PAIR_STORE): sends STORED.
void lk_pair_stored(lk_pair_t *p);
void lk_pair_wipe(lk_pair_t *p);

/// The values both sides derive (exposed for the vectors): Cw, the code, a confirmation MAC (role 'W' or 'H').
void lk_pair_commit(const uint8_t h[32], const uint8_t nw[16], uint8_t out[32]);
void lk_pair_code(const uint8_t h[32], const uint8_t nm[16], const uint8_t nw[16], char out[7]);
void lk_pair_mac(const uint8_t kc[32], char role, const uint8_t h[32], const char code[7], uint8_t out[32]);

// ----- sessions, the device's side (§5) -----

typedef enum { LK_SESS_HANDSHAKE, LK_SESS_HELLO, LK_SESS_OPEN, LK_SESS_CLOSED } lk_sess_state_t;

typedef struct {
    lk_sess_state_t state;
    int error;                           // why it closed (LK_ERR_* or −100 − LK_E_VERSION…)
    lk_handshake_t hs;
    lk_cipher_t tx, rx;
    uint8_t ver_major, ver_minor;
    lk_send_fn send;
    void *ctx;
    uint8_t buf[LK_RECORD_MAX];          // a record being sealed
    uint8_t rx_buf[LK_RECORD_MAX];       // a record opened (a frame's payload points here while on_frame runs)
    uint8_t pt[LK_FRAME_HDR + LK_PAYLOAD_MAX];   // a frame before it's sealed (allocate the struct in PSRAM)
} lk_sess_t;

/// The session's preamble (the prologue) for TCP: "figlink" ‖ kind ‖ n ‖ versions. Returns its length.
size_t lk_sess_preamble(uint8_t out[16], uint8_t kind);
/// Starts a session to a paired host: sends the preamble and IK's first message. False when it can't (a bad key).
bool lk_sess_start(lk_sess_t *s, const uint8_t device_priv[32], const uint8_t host_pub[32], lk_send_fn send, void *ctx);
#ifdef LK_TESTING
bool lk_sess_start_fixed(lk_sess_t *s, const uint8_t device_priv[32], const uint8_t host_pub[32], lk_send_fn send, void *ctx, const uint8_t e[32]);
#endif
/// A record from the host: the handshake's reply, then frames. on_frame gets each decrypted frame (payload valid
/// during the call). Returns false when the session is over (fatal error: close the connection).
bool lk_sess_input(lk_sess_t *s, const uint8_t *rec, size_t n, void (*on_frame)(void *ctx, const lk_frame_t *f), void *fctx);
/// Sends one frame (HELLO first). False: the session can't send (closed, too long, nonce exhausted).
bool lk_sess_send(lk_sess_t *s, const lk_frame_t *f);
void lk_sess_close(lk_sess_t *s);
