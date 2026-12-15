// See lk_crypto.h. The one file that knows which library supplies each primitive: mbedtls and the hardware RNG on the
// board, CommonCrypto on the Mac, and on Windows and Linux (the host harness, tools/link) a portable SHA-256 here with
// the system's CSPRNG (BCrypt's through rand_s on Windows, getrandom on Linux).
#if defined(_WIN32)
#define _CRT_RAND_S                 // (before stdlib.h: rand_s, RtlGenRandom underneath)
#endif
#include "lk_crypto.h"

#include <string.h>

#include "monocypher.h"

#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <stdlib.h>
#elif defined(ESP_PLATFORM)
#include "esp_random.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"
#else
#define LK_PORTABLE_SHA256 1
#include <stdlib.h>
#if defined(__linux__)
#include <sys/random.h>
#endif
#endif

#if LK_PORTABLE_SHA256
// FIPS 180-4 SHA-256, for the hosts without CommonCrypto or mbedtls; checked by tools/link's Noise vectors.
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } sha256_t;
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(sha256_t *s, const uint8_t *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
    crypto_wipe(w, sizeof w);
}

static void sha256_init(sha256_t *s)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, iv, sizeof iv);
    s->len = 0; s->n = 0;
}

static void sha256_update(sha256_t *s, const uint8_t *p, size_t n)
{
    s->len += n;
    while (n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, p, k);
        s->n += k; p += k; n -= k;
        if (s->n == 64) { sha256_block(s, s->buf); s->n = 0; }
    }
}

static void sha256_final(sha256_t *s, uint8_t out[32])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, zero = 0, lenb[8];
    sha256_update(s, &pad, 1);
    while (s->n != 56) sha256_update(s, &zero, 1);
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, lenb, 8);
    for (int i = 0; i < 8; i++) { out[4 * i] = (uint8_t)(s->h[i] >> 24); out[4 * i + 1] = (uint8_t)(s->h[i] >> 16); out[4 * i + 2] = (uint8_t)(s->h[i] >> 8); out[4 * i + 3] = (uint8_t)s->h[i]; }
    crypto_wipe(s, sizeof *s);
}
#endif

void lk_sha256(const lk_part_t *parts, int nparts, uint8_t out[32])
{
#if LK_PORTABLE_SHA256
    sha256_t c;
    sha256_init(&c);
    for (int i = 0; i < nparts; i++) if (parts[i].n) sha256_update(&c, parts[i].p, parts[i].n);
    sha256_final(&c, out);
#elif defined(__APPLE__)
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    for (int i = 0; i < nparts; i++) if (parts[i].n) CC_SHA256_Update(&c, parts[i].p, (CC_LONG)parts[i].n);
    CC_SHA256_Final(out, &c);
    lk_wipe(&c, sizeof c);
#else
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    for (int i = 0; i < nparts; i++) if (parts[i].n) mbedtls_sha256_update(&c, parts[i].p, parts[i].n);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
#endif
}

void lk_hmac(const uint8_t *key, size_t keylen, const lk_part_t *parts, int nparts, uint8_t out[32])
{
#if LK_PORTABLE_SHA256
    // RFC 2104: H((K ^ opad) || H((K ^ ipad) || m)), a key longer than the block hashed first
    uint8_t k[64] = { 0 }, pad[64], inner[32];
    if (keylen > 64) lk_sha256((lk_part_t[]){ { key, keylen } }, 1, k);
    else memcpy(k, key, keylen);
    sha256_t c;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&c);
    sha256_update(&c, pad, 64);
    for (int i = 0; i < nparts; i++) if (parts[i].n) sha256_update(&c, parts[i].p, parts[i].n);
    sha256_final(&c, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&c);
    sha256_update(&c, pad, 64);
    sha256_update(&c, inner, 32);
    sha256_final(&c, out);
    lk_wipe(k, sizeof k); lk_wipe(pad, sizeof pad); lk_wipe(inner, sizeof inner);
#elif defined(__APPLE__)
    CCHmacContext c;
    CCHmacInit(&c, kCCHmacAlgSHA256, key, keylen);
    for (int i = 0; i < nparts; i++) if (parts[i].n) CCHmacUpdate(&c, parts[i].p, parts[i].n);
    CCHmacFinal(&c, out);
    lk_wipe(&c, sizeof c);
#else
    mbedtls_md_context_t c;
    mbedtls_md_init(&c);
    mbedtls_md_setup(&c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    mbedtls_md_hmac_starts(&c, key, keylen);
    for (int i = 0; i < nparts; i++) if (parts[i].n) mbedtls_md_hmac_update(&c, parts[i].p, parts[i].n);
    mbedtls_md_hmac_finish(&c, out);
    mbedtls_md_free(&c);
#endif
}

// Noise §4.3: temp = HMAC(ck, ikm); out1 = HMAC(temp, 0x01); out2 = HMAC(temp, out1 ‖ 0x02); out3 = HMAC(temp, out2 ‖ 0x03)
void lk_hkdf(const uint8_t ck[32], const uint8_t *ikm, size_t ikmlen, int n, uint8_t out1[32], uint8_t out2[32], uint8_t out3[32])
{
    uint8_t temp[32], o1[32], o2[32];
    const uint8_t b1 = 1, b2 = 2, b3 = 3;
    lk_hmac(ck, 32, (lk_part_t[]){ { ikm, ikmlen } }, 1, temp);
    lk_hmac(temp, 32, (lk_part_t[]){ { &b1, 1 } }, 1, o1);
    if (n >= 2) lk_hmac(temp, 32, (lk_part_t[]){ { o1, 32 }, { &b2, 1 } }, 2, o2);
    if (n >= 3 && out3) lk_hmac(temp, 32, (lk_part_t[]){ { o2, 32 }, { &b3, 1 } }, 2, out3);
    memcpy(out1, o1, 32);
    if (n >= 2 && out2) memcpy(out2, o2, 32);
    lk_wipe(temp, sizeof temp); lk_wipe(o1, sizeof o1); lk_wipe(o2, sizeof o2);
}

void lk_x25519_public(uint8_t pub[32], const uint8_t priv[32]) { crypto_x25519_public_key(pub, priv); }

bool lk_x25519(uint8_t out[32], const uint8_t priv[32], const uint8_t pub[32])
{
    static const uint8_t zero[32];
    crypto_x25519(out, priv, pub);
    if (crypto_verify32(out, zero) == 0) { lk_wipe(out, 32); return false; }
    return true;
}

static void noise_nonce(uint8_t nonce[12], uint64_t n)
{
    memset(nonce, 0, 4);
    for (int i = 0; i < 8; i++) nonce[4 + i] = (uint8_t)(n >> (8 * i));
}

// Monocypher's AEAD stream, started fresh for every message, is RFC 8439's ChaCha20-Poly1305 for its first message
// (its rekeying after a message never comes into play: the context is thrown away).
void lk_aead_seal(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t adlen, const uint8_t *pt, size_t len, uint8_t *out)
{
    uint8_t nonce[12];
    crypto_aead_ctx c;
    noise_nonce(nonce, n);
    crypto_aead_init_ietf(&c, key, nonce);
    crypto_aead_write(&c, out, out + len, ad, adlen, pt, len);
    crypto_wipe(&c, sizeof c);
}

bool lk_aead_open(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t adlen, const uint8_t *ct, size_t len, uint8_t *out)
{
    if (len < LK_TAGLEN) return false;
    uint8_t nonce[12];
    crypto_aead_ctx c;
    noise_nonce(nonce, n);
    crypto_aead_init_ietf(&c, key, nonce);
    int bad = crypto_aead_read(&c, out, ct + len - LK_TAGLEN, ad, adlen, ct, len - LK_TAGLEN);
    crypto_wipe(&c, sizeof c);
    return bad == 0;
}

void lk_random(void *buf, size_t n)
{
#if defined(__APPLE__)
    arc4random_buf(buf, n);
#elif defined(_WIN32)
    uint8_t *p = buf;
    while (n) {
        unsigned int r;
        if (rand_s(&r)) abort();                  // (no randomness: never a key from a guessable one)
        size_t k = n < sizeof r ? n : sizeof r;
        memcpy(p, &r, k);
        p += k; n -= k;
    }
#elif LK_PORTABLE_SHA256
    uint8_t *p = buf;
    while (n) {
        ssize_t k = getrandom(p, n, 0);
        if (k <= 0) abort();
        p += k; n -= (size_t)k;
    }
#else
    esp_fill_random(buf, n);
#endif
}

void lk_wipe(void *p, size_t n) { crypto_wipe(p, n); }

bool lk_equal(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= x[i] ^ y[i];
    return d == 0;
}
