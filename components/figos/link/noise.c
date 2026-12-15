// See noise.h. Follows the Noise specification's §5 objects (CipherState, SymmetricState, HandshakeState) line by
// line; the pattern tables are §7.5 (XX, IK) and §9.4's psk3 modifier.
#include "noise.h"

#include <string.h>

#include "lk_crypto.h"

typedef enum { T_E, T_S, T_EE, T_ES, T_SE, T_SS, T_PSK, T_END } tok_t;

// each message: the tokens in order, ended by T_END
static const tok_t XX[3][4] = { { T_E, T_END }, { T_E, T_EE, T_S, T_ES }, { T_S, T_SE, T_END } };
static const tok_t IK[2][5] = { { T_E, T_ES, T_S, T_SS, T_END }, { T_E, T_EE, T_SE, T_END } };
static const tok_t XXPSK3[3][4] = { { T_E, T_END }, { T_E, T_EE, T_S, T_ES }, { T_S, T_SE, T_PSK, T_END } };

static int nmsgs(lk_pattern_t p) { return p == LK_IK ? 2 : 3; }
static tok_t token(lk_pattern_t p, int m, int i)
{
    switch (p) {
    case LK_XX: return i < 4 ? XX[m][i] : T_END;
    case LK_IK: return i < 5 ? IK[m][i] : T_END;
    default: return i < 4 ? XXPSK3[m][i] : T_END;
    }
}
static const char *pname(lk_pattern_t p)
{
    return p == LK_XX ? "Noise_XX_25519_ChaChaPoly_SHA256" : p == LK_IK ? "Noise_IK_25519_ChaChaPoly_SHA256"
                                                                      : "Noise_XXpsk3_25519_ChaChaPoly_SHA256";
}

// ----- CipherState -----

static int cs_encrypt_ad(lk_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *pt, size_t len, uint8_t *out, size_t cap, size_t *outlen)
{
    if (!c->has_k) {
        if (cap < len) return LK_ERR_SPACE;
        if (len) memmove(out, pt, len);
        *outlen = len;
        return LK_OK;
    }
    if (c->n == UINT64_MAX) return LK_ERR_NONCE;
    if (cap < len + LK_TAGLEN) return LK_ERR_SPACE;
    lk_aead_seal(c->k, c->n, ad, adlen, pt, len, out);
    c->n++;
    *outlen = len + LK_TAGLEN;
    return LK_OK;
}

static int cs_decrypt_ad(lk_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *ct, size_t len, uint8_t *out, size_t cap, size_t *outlen)
{
    if (!c->has_k) {
        if (cap < len) return LK_ERR_SPACE;
        if (len) memmove(out, ct, len);
        *outlen = len;
        return LK_OK;
    }
    if (c->n == UINT64_MAX) return LK_ERR_NONCE;
    if (len < LK_TAGLEN) return LK_ERR_SHORT;
    if (cap < len - LK_TAGLEN) return LK_ERR_SPACE;
    if (!lk_aead_open(c->k, c->n, ad, adlen, ct, len, out)) return LK_ERR_AUTH;
    c->n++;
    *outlen = len - LK_TAGLEN;
    return LK_OK;
}

int lk_cipher_encrypt(lk_cipher_t *c, const uint8_t *pt, size_t len, uint8_t *out, size_t cap, size_t *outlen)
{
    if (!c->has_k) return LK_ERR_STATE;  // transport ciphers always have a key
    return cs_encrypt_ad(c, NULL, 0, pt, len, out, cap, outlen);
}
int lk_cipher_decrypt(lk_cipher_t *c, const uint8_t *ct, size_t len, uint8_t *out, size_t cap, size_t *outlen)
{
    if (!c->has_k) return LK_ERR_STATE;
    return cs_decrypt_ad(c, NULL, 0, ct, len, out, cap, outlen);
}

void lk_cipher_rekey(lk_cipher_t *c)
{
    static const uint8_t zeros[32];
    uint8_t out[32 + LK_TAGLEN];
    lk_aead_seal(c->k, UINT64_MAX, NULL, 0, zeros, 32, out);
    memcpy(c->k, out, 32);
    lk_wipe(out, sizeof out);
}

// ----- SymmetricState -----

static void mix_hash(lk_handshake_t *hs, const uint8_t *d, size_t n)
{
    lk_sha256((lk_part_t[]){ { hs->h, 32 }, { d, n } }, 2, hs->h);
}

static void mix_key(lk_handshake_t *hs, const uint8_t *ikm, size_t n)
{
    uint8_t k[32];
    lk_hkdf(hs->ck, ikm, n, 2, hs->ck, k, NULL);
    memcpy(hs->cs.k, k, 32);
    hs->cs.n = 0;
    hs->cs.has_k = true;
    lk_wipe(k, sizeof k);
}

static void mix_key_and_hash(lk_handshake_t *hs, const uint8_t *ikm, size_t n)
{
    uint8_t th[32], k[32];
    lk_hkdf(hs->ck, ikm, n, 3, hs->ck, th, k);
    mix_hash(hs, th, 32);
    memcpy(hs->cs.k, k, 32);
    hs->cs.n = 0;
    hs->cs.has_k = true;
    lk_wipe(th, sizeof th); lk_wipe(k, sizeof k);
}

static int encrypt_and_hash(lk_handshake_t *hs, const uint8_t *pt, size_t len, uint8_t *out, size_t cap, size_t *outlen)
{
    int r = cs_encrypt_ad(&hs->cs, hs->h, 32, pt, len, out, cap, outlen);
    if (r == LK_OK) mix_hash(hs, out, *outlen);
    return r;
}

static int decrypt_and_hash(lk_handshake_t *hs, const uint8_t *ct, size_t len, uint8_t *out, size_t cap, size_t *outlen)
{
    uint8_t h[32];
    memcpy(h, hs->h, 32);
    mix_hash(hs, ct, len);               // the hash takes the ciphertext; decrypt with the hash from before it
    return cs_decrypt_ad(&hs->cs, h, 32, ct, len, out, cap, outlen);
}

// ----- HandshakeState -----

int lk_hs_init(lk_handshake_t *hs, lk_pattern_t p, bool initiator, const uint8_t *prologue, size_t plen,
               const uint8_t s[32], const uint8_t *rs, const uint8_t *psk)
{
    memset(hs, 0, sizeof *hs);
    hs->pattern = p;
    hs->initiator = initiator;
    const char *name = pname(p);
    size_t nl = strlen(name);
    if (nl <= 32) memcpy(hs->h, name, nl);              // zero-padded (memset above)
    else lk_sha256((lk_part_t[]){ { name, nl } }, 1, hs->h);
    memcpy(hs->ck, hs->h, 32);
    mix_hash(hs, prologue, plen);
    if (s) { memcpy(hs->s, s, 32); lk_x25519_public(hs->spub, s); hs->has_s = true; }
    if (p == LK_IK) {                    // pre-message: <- s
        if (initiator) {
            if (!rs) return LK_ERR_STATE;
            memcpy(hs->rs, rs, 32); hs->has_rs = true;
            mix_hash(hs, hs->rs, 32);
        } else {
            if (!s) return LK_ERR_STATE;
            mix_hash(hs, hs->spub, 32);
        }
    }
    if (p == LK_XXPSK3) {
        if (!psk) return LK_ERR_STATE;
        memcpy(hs->psk, psk, 32); hs->has_psk = true;
    }
    if (!s) return LK_ERR_STATE;         // every pattern here has both statics
    return LK_OK;
}

#ifdef LK_TESTING
void lk_hs_fixed_ephemeral(lk_handshake_t *hs, const uint8_t e[32]) { memcpy(hs->e, e, 32); hs->fixed_e = true; }
#endif

static bool my_turn(const lk_handshake_t *hs) { return (hs->msg % 2 == 0) == hs->initiator; }
bool lk_hs_done(const lk_handshake_t *hs) { return hs->msg >= nmsgs(hs->pattern) && !hs->failed; }
const uint8_t *lk_hs_hash(const lk_handshake_t *hs) { return hs->h; }
const uint8_t *lk_hs_remote_static(const lk_handshake_t *hs) { return hs->has_rs ? hs->rs : NULL; }

// es / se / ee / ss for this side: which local private key and which remote public key
static int dh_token(lk_handshake_t *hs, tok_t t)
{
    const uint8_t *priv, *pub;
    bool ok_keys;
    switch (t) {
    case T_EE: priv = hs->e; pub = hs->re; ok_keys = hs->has_e && hs->has_re; break;
    case T_SS: priv = hs->s; pub = hs->rs; ok_keys = hs->has_s && hs->has_rs; break;
    case T_ES:   // initiator's e with responder's s
        if (hs->initiator) { priv = hs->e; pub = hs->rs; ok_keys = hs->has_e && hs->has_rs; }
        else { priv = hs->s; pub = hs->re; ok_keys = hs->has_s && hs->has_re; }
        break;
    default:     // T_SE: initiator's s with responder's e
        if (hs->initiator) { priv = hs->s; pub = hs->re; ok_keys = hs->has_s && hs->has_re; }
        else { priv = hs->e; pub = hs->rs; ok_keys = hs->has_e && hs->has_rs; }
        break;
    }
    if (!ok_keys) return LK_ERR_STATE;
    uint8_t dh[32];
    if (!lk_x25519(dh, priv, pub)) return LK_ERR_DH;
    mix_key(hs, dh, 32);
    lk_wipe(dh, sizeof dh);
    return LK_OK;
}

static int fail(lk_handshake_t *hs, int r) { if (r != LK_OK) { hs->failed = true; } return r; }

int lk_hs_write(lk_handshake_t *hs, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap, size_t *outlen)
{
    if (hs->failed || hs->msg >= nmsgs(hs->pattern) || !my_turn(hs)) return LK_ERR_STATE;
    size_t at = 0, n;
    int r;
    for (int i = 0;; i++) {
        tok_t t = token(hs->pattern, hs->msg, i);
        if (t == T_END) break;
        switch (t) {
        case T_E:
#ifdef LK_TESTING
            if (!hs->fixed_e)
#endif
                lk_random(hs->e, 32);
            lk_x25519_public(hs->epub, hs->e);
            hs->has_e = true;
            if (cap - at < 32) return fail(hs, LK_ERR_SPACE);
            memcpy(out + at, hs->epub, 32); at += 32;
            mix_hash(hs, hs->epub, 32);
            if (hs->has_psk) mix_key(hs, hs->epub, 32);
            break;
        case T_S:
            r = encrypt_and_hash(hs, hs->spub, 32, out + at, cap - at, &n);
            if (r) return fail(hs, r);
            at += n;
            break;
        case T_PSK: mix_key_and_hash(hs, hs->psk, 32); break;
        default: if ((r = dh_token(hs, t))) return fail(hs, r); break;
        }
    }
    r = encrypt_and_hash(hs, payload, plen, out + at, cap - at, &n);
    if (r) return fail(hs, r);
    *outlen = at + n;
    hs->msg++;
    return LK_OK;
}

int lk_hs_read(lk_handshake_t *hs, const uint8_t *msg, size_t len, uint8_t *payload, size_t cap, size_t *plen)
{
    if (hs->failed || hs->msg >= nmsgs(hs->pattern) || my_turn(hs)) return LK_ERR_STATE;
    if (len > LK_MAX_NOISE_MSG) return fail(hs, LK_ERR_SHORT);
    size_t at = 0, n;
    int r;
    for (int i = 0;; i++) {
        tok_t t = token(hs->pattern, hs->msg, i);
        if (t == T_END) break;
        switch (t) {
        case T_E:
            if (hs->has_re) return fail(hs, LK_ERR_STATE);
            if (len - at < 32) return fail(hs, LK_ERR_SHORT);
            memcpy(hs->re, msg + at, 32); at += 32;
            hs->has_re = true;
            mix_hash(hs, hs->re, 32);
            if (hs->has_psk) mix_key(hs, hs->re, 32);
            break;
        case T_S: {
            if (hs->has_rs) return fail(hs, LK_ERR_STATE);
            size_t need = hs->cs.has_k ? 32 + LK_TAGLEN : 32;
            uint8_t rs[32];
            if (len - at < need) return fail(hs, LK_ERR_SHORT);
            r = decrypt_and_hash(hs, msg + at, need, rs, sizeof rs, &n);
            if (r) return fail(hs, r);
            memcpy(hs->rs, rs, 32); hs->has_rs = true;
            at += need;
            break;
        }
        case T_PSK: mix_key_and_hash(hs, hs->psk, 32); break;
        default: if ((r = dh_token(hs, t))) return fail(hs, r); break;
        }
    }
    if (hs->cs.has_k && len - at < LK_TAGLEN) return fail(hs, LK_ERR_SHORT);
    r = decrypt_and_hash(hs, msg + at, len - at, payload, cap, plen);
    if (r) return fail(hs, r);
    hs->msg++;
    return LK_OK;
}

int lk_hs_split(lk_handshake_t *hs, lk_cipher_t *c1, lk_cipher_t *c2, uint8_t extra[32])
{
    if (!lk_hs_done(hs)) return LK_ERR_STATE;
    uint8_t k1[32], k2[32];
    lk_hkdf(hs->ck, NULL, 0, extra ? 3 : 2, k1, k2, extra);
    memset(c1, 0, sizeof *c1); memset(c2, 0, sizeof *c2);
    memcpy(c1->k, k1, 32); c1->has_k = true;
    memcpy(c2->k, k2, 32); c2->has_k = true;
    lk_wipe(k1, sizeof k1); lk_wipe(k2, sizeof k2);
    // the handshake's secrets go; h (channel binding) and rs stay
    lk_wipe(hs->ck, 32); lk_wipe(&hs->cs, sizeof hs->cs);
    lk_wipe(hs->s, 32); lk_wipe(hs->e, 32); lk_wipe(hs->psk, 32);
    hs->has_s = hs->has_e = hs->has_psk = false;
    return LK_OK;
}

void lk_hs_wipe(lk_handshake_t *hs) { lk_wipe(hs, sizeof *hs); }
