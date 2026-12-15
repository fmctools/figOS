// figOS Link's cryptographic primitives (link/SPEC.md §2): X25519, ChaCha20-Poly1305 (RFC 8439), SHA-256, HMAC-SHA-256
// and Noise's HKDF, behind one small interface. Nothing here is hand-rolled: X25519 and ChaCha20-Poly1305 are
// Monocypher's (third_party/monocypher, CC0/BSD-2), SHA-256 and HMAC are mbedTLS's on the device (the S3's SHA
// accelerator) and CommonCrypto's on the Mac. Everything else in Link (noise.c) composes these.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LK_DHLEN 32
#define LK_HASHLEN 32
#define LK_KEYLEN 32
#define LK_TAGLEN 16

typedef struct { const void *p; size_t n; } lk_part_t;   // a piece of a message to hash (concatenated in order)

/// SHA-256 over the concatenation of parts.
void lk_sha256(const lk_part_t *parts, int nparts, uint8_t out[32]);
/// HMAC-SHA-256 (RFC 2104) with key over the concatenation of parts.
void lk_hmac(const uint8_t *key, size_t keylen, const lk_part_t *parts, int nparts, uint8_t out[32]);
/// Noise's HKDF(chaining_key, ikm, n): n outputs of 32 bytes (out2, out3 may be NULL when n is smaller).
void lk_hkdf(const uint8_t ck[32], const uint8_t *ikm, size_t ikmlen, int n, uint8_t out1[32], uint8_t out2[32], uint8_t out3[32]);

/// Public key for a private key (clamped by X25519 itself).
void lk_x25519_public(uint8_t pub[32], const uint8_t priv[32]);
/// DH(priv, pub). Returns false (and zeroes out) when the result is all zero (a low-order point): a fatal error.
bool lk_x25519(uint8_t out[32], const uint8_t priv[32], const uint8_t pub[32]);

/// ChaCha20-Poly1305 with Noise's nonce (32 zero bits, then n as 64 bits little-endian): out = ciphertext ‖ 16-byte tag.
void lk_aead_seal(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t adlen, const uint8_t *pt, size_t len, uint8_t *out);
/// Opens ct (len bytes, the tag included); false when it doesn't authenticate (nothing written to out then).
bool lk_aead_open(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t adlen, const uint8_t *ct, size_t len, uint8_t *out);

/// Random bytes from the platform's CSPRNG (the S3's hardware RNG with the radio on; arc4random on the Mac).
void lk_random(void *buf, size_t n);
/// Zeroes secrets so the compiler can't drop it.
void lk_wipe(void *p, size_t n);
/// Constant-time comparison: true when equal.
bool lk_equal(const void *a, const void *b, size_t n);
