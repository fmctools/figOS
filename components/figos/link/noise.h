// The Noise Protocol Framework (revision 34), as far as figOS Link needs it (link/SPEC.md §3): the handshake patterns
// XX (pairing), IK (sessions) and XXpsk3 (QR pairing, later), with 25519, ChaChaPoly and SHA256. A state machine of
// our own over lk_crypto's primitives, checked against the published vectors (link/vectors/noise) and fuzzed.
// Sans I/O: callers move the bytes.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { LK_XX, LK_IK, LK_XXPSK3 } lk_pattern_t;

enum {                                   // results (0: ok)
    LK_OK = 0,
    LK_ERR_STATE = -1,                   // not this side's turn, or the handshake is over / not over
    LK_ERR_SPACE = -2,                   // the output buffer is too small
    LK_ERR_SHORT = -3,                   // a malformed (short / long) message
    LK_ERR_AUTH = -4,                    // a ciphertext didn't authenticate
    LK_ERR_DH = -5,                      // a DH result was all zero
    LK_ERR_NONCE = -6,                   // the nonce ran out (2^64 − 1 is reserved)
};

#define LK_MAX_NOISE_MSG 65535

typedef struct {
    uint8_t k[32];
    uint64_t n;
    bool has_k;
} lk_cipher_t;

typedef struct {
    lk_cipher_t cs;
    uint8_t ck[32], h[32];
    // the handshake's keys
    uint8_t s[32], spub[32], e[32], epub[32], rs[32], re[32], psk[32];
    bool has_s, has_e, has_rs, has_re, has_psk, fixed_e;
    bool initiator;
    lk_pattern_t pattern;
    int msg;                             // the next message's index in the pattern
    bool failed;
} lk_handshake_t;

/// Starts a handshake. s: this side's static private key (both sides have one in XX/IK/XXpsk3); rs: the responder's
/// static public key, known in advance by an IK initiator (else NULL); psk: XXpsk3's 32-byte key (else NULL).
int lk_hs_init(lk_handshake_t *hs, lk_pattern_t p, bool initiator, const uint8_t *prologue, size_t plen,
               const uint8_t s[32], const uint8_t *rs, const uint8_t *psk);
#ifdef LK_TESTING
/// Tests only (compiled with LK_TESTING, never in firmware): the ephemeral private key instead of a fresh one.
void lk_hs_fixed_ephemeral(lk_handshake_t *hs, const uint8_t e[32]);
#endif
/// Writes the next message (with payload) into out; *outlen is its length.
int lk_hs_write(lk_handshake_t *hs, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap, size_t *outlen);
/// Reads the next message; its payload goes to payload (cap bytes at most), *plen its length.
int lk_hs_read(lk_handshake_t *hs, const uint8_t *msg, size_t len, uint8_t *payload, size_t cap, size_t *plen);
/// Every message of the pattern has been written or read.
bool lk_hs_done(const lk_handshake_t *hs);
/// After the last message: the two transport ciphers (c1 for initiator → responder, c2 the other way) and, if asked,
/// HKDF's third output (link/SPEC.md: the pairing confirmation key). The handshake's secrets are wiped.
int lk_hs_split(lk_handshake_t *hs, lk_cipher_t *c1, lk_cipher_t *c2, uint8_t extra[32]);
/// The handshake hash (channel binding), valid once the handshake is done (before or after split).
const uint8_t *lk_hs_hash(const lk_handshake_t *hs);
/// The remote static public key, once received (NULL before).
const uint8_t *lk_hs_remote_static(const lk_handshake_t *hs);
void lk_hs_wipe(lk_handshake_t *hs);

/// Transport messages: out = ciphertext ‖ tag (len + 16 bytes), with empty associated data.
int lk_cipher_encrypt(lk_cipher_t *c, const uint8_t *pt, size_t len, uint8_t *out, size_t cap, size_t *outlen);
int lk_cipher_decrypt(lk_cipher_t *c, const uint8_t *ct, size_t len, uint8_t *out, size_t cap, size_t *outlen);
/// Noise's Rekey(): k = the first 32 bytes of ENCRYPT(k, 2^64 − 1, empty, zeros); n is kept.
void lk_cipher_rekey(lk_cipher_t *c);
