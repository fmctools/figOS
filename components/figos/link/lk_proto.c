// See lk_proto.h and link/SPEC.md.
#include "lk_proto.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "lk_crypto.h"

#define REKEY_EVERY 10000                // §5.4: each direction rekeys before its message number 10000, 20000, …

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = (uint8_t)v; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

// ----- frames -----

int lk_frame_encode(const lk_frame_t *f, uint8_t *out, size_t cap)
{
    if (f->len > LK_PAYLOAD_MAX || f->type > 15 || cap < (size_t)LK_FRAME_HDR + f->len) return -1;
    out[0] = (uint8_t)(1 << 4 | f->type);
    out[1] = f->flags;
    out[2] = f->app;
    out[3] = 0;
    put32(out + 4, f->id);
    put16(out + 8, f->ref);
    put16(out + 10, f->len);
    if (f->len) memcpy(out + LK_FRAME_HDR, f->payload, f->len);
    return LK_FRAME_HDR + f->len;
}

int lk_frame_decode(const uint8_t *in, size_t n, lk_frame_t *f)
{
    if (n < LK_FRAME_HDR || n > LK_FRAME_HDR + LK_PAYLOAD_MAX) return -1;
    if (in[0] >> 4 != 1) return -1;      // the frame format of Link 1.x
    f->type = in[0] & 15;
    f->flags = in[1];
    f->app = in[2];
    f->id = get32(in + 4);
    f->ref = get16(in + 8);
    f->len = get16(in + 10);
    if ((size_t)f->len != n - LK_FRAME_HDR) return -1;
    f->payload = in + LK_FRAME_HDR;
    return 0;
}

bool lk_path_ok(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    if (n < 1 || n > LK_PATH_MAX) return false;
    size_t seg = 0;                      // the current segment's start
    for (size_t i = 0; i <= n; i++) {
        char c = path[i];
        if (c == '/' || c == 0) {
            size_t l = i - seg;
            if (l == 0 || (l == 1 && path[seg] == '.') || (l == 2 && path[seg] == '.' && path[seg + 1] == '.')) return false;
            seg = i + 1;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

static int path_body(uint8_t *out, size_t cap, size_t at, const char *path, const void *body, size_t blen)
{
    if (!lk_path_ok(path)) return -1;
    size_t pl = strlen(path);
    if (at + 1 + pl + blen > cap || at + 1 + pl + blen > LK_PAYLOAD_MAX) return -1;
    out[at] = (uint8_t)pl;
    memcpy(out + at + 1, path, pl);
    if (blen) memcpy(out + at + 1 + pl, body, blen);
    return (int)(at + 1 + pl + blen);
}

static int parse_path_body(const uint8_t *p, size_t n, size_t at, char path[LK_PATH_MAX + 1], const uint8_t **body, size_t *blen)
{
    if (n < at + 1) return -1;
    size_t pl = p[at];
    if (pl < 1 || pl > LK_PATH_MAX || n < at + 1 + pl) return -1;
    memcpy(path, p + at + 1, pl);
    path[pl] = 0;
    if (strlen(path) != pl || !lk_path_ok(path)) return -1;
    *body = p + at + 1 + pl;
    *blen = n - at - 1 - pl;
    return 0;
}

int lk_msg_encode(uint32_t id_hi, const char *path, const void *body, size_t blen, uint8_t *out, size_t cap)
{
    if (cap < 4) return -1;
    put32(out, id_hi);
    return path_body(out, cap, 4, path, body, blen);
}
int lk_msg_decode(const uint8_t *p, size_t n, uint32_t *id_hi, char path[LK_PATH_MAX + 1], const uint8_t **body, size_t *blen)
{
    if (n < 4) return -1;
    *id_hi = get32(p);
    return parse_path_body(p, n, 4, path, body, blen);
}
int lk_req_encode(uint32_t timeout_ms, uint64_t op, const char *path, const void *body, size_t blen, uint8_t *out, size_t cap)
{
    if (cap < 12) return -1;
    put32(out, timeout_ms);
    put32(out + 4, (uint32_t)(op >> 32)); put32(out + 8, (uint32_t)op);
    return path_body(out, cap, 12, path, body, blen);
}
int lk_req_decode(const uint8_t *p, size_t n, uint32_t *timeout_ms, uint64_t *op, char path[LK_PATH_MAX + 1], const uint8_t **body, size_t *blen)
{
    if (n < 12) return -1;
    *timeout_ms = get32(p);
    *op = (uint64_t)get32(p + 4) << 32 | get32(p + 8);
    return parse_path_body(p, n, 12, path, body, blen);
}

int lk_durable_encode(const lk_durable_t *d, uint8_t *out, size_t cap)
{
    size_t pl = strlen(d->path);
    if (!d->stream || (d->kind != LK_KIND_QUEUE && d->kind != LK_KIND_LATEST) || (d->left == LK_NEVER && d->kind != LK_KIND_QUEUE) ||
        !lk_path_ok(d->path)) return -1;
    size_t n = LK_DURABLE_HDR + pl + (d->file ? LK_FILE_HDR + d->mlen : 0) + d->blen;
    if (n > cap || n > LK_PAYLOAD_MAX) return -1;
    if (d->file && (!d->total || d->total > LK_FILE_TOTAL_MAX || d->mlen > LK_META_MAX || (d->mlen && d->offset) || !d->blen ||
                    d->offset + d->blen > d->total)) return -1;
    put32(out, d->stream); out[4] = d->kind; put32(out + 5, d->expires); put32(out + 9, d->left); out[13] = (uint8_t)pl;
    memcpy(out + LK_DURABLE_HDR, d->path, pl);
    uint8_t *q = out + LK_DURABLE_HDR + pl;
    if (d->file) {
        put32(q, d->total); put32(q + 4, d->offset); q[8] = (uint8_t)(d->mlen >> 8); q[9] = (uint8_t)d->mlen;
        if (d->mlen) memcpy(q + LK_FILE_HDR, d->meta, d->mlen);
        q += LK_FILE_HDR + d->mlen;
    }
    if (d->blen) memcpy(q, d->body, d->blen);
    return (int)n;
}

int lk_durable_decode(const uint8_t *p, size_t n, bool file, lk_durable_t *d)
{
    memset(d, 0, sizeof *d);
    if (n < LK_DURABLE_HDR) return -1;
    d->stream = get32(p); d->kind = p[4]; d->expires = get32(p + 5); d->left = get32(p + 9);
    if (!d->stream || (d->kind != LK_KIND_QUEUE && d->kind != LK_KIND_LATEST) || (d->left == LK_NEVER && d->kind != LK_KIND_QUEUE)) return -1;
    const uint8_t *body;
    size_t bl;
    if (parse_path_body(p, n, 13, d->path, &body, &bl)) return -1;
    d->file = file;
    if (!file) { d->body = body; d->blen = bl; return 0; }
    if (bl < LK_FILE_HDR) return -1;
    d->total = get32(body); d->offset = get32(body + 4);
    d->mlen = (size_t)body[8] << 8 | body[9];
    if (!d->total || d->total > LK_FILE_TOTAL_MAX || d->mlen > LK_META_MAX || (d->mlen && d->offset) || bl < LK_FILE_HDR + d->mlen + 1) return -1;
    d->meta = body + LK_FILE_HDR;
    d->body = body + LK_FILE_HDR + d->mlen; d->blen = bl - LK_FILE_HDR - d->mlen;
    if ((uint64_t)d->offset + d->blen > d->total) return -1;
    return 0;
}

void lk_fingerprint(const uint8_t pub[32], char out[17])
{
    uint8_t d[32];
    lk_sha256((lk_part_t[]){ { pub, 32 } }, 1, d);
    for (int i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02X", d[i]);
}

// ----- records under a transport cipher -----

// encrypts pt into a record and sends it (rekeying first when the count says so)
static bool seal_send(lk_cipher_t *c, const uint8_t *pt, size_t n, uint8_t *work, size_t cap, lk_send_fn send, void *ctx)
{
    size_t out;
    if (c->n && c->n % REKEY_EVERY == 0) lk_cipher_rekey(c);
    if (lk_cipher_encrypt(c, pt, n, work, cap, &out) != LK_OK) return false;
    return send(ctx, work, out);
}
static bool open_rec(lk_cipher_t *c, const uint8_t *rec, size_t n, uint8_t *out, size_t cap, size_t *outn)
{
    if (c->n && c->n % REKEY_EVERY == 0) lk_cipher_rekey(c);
    return lk_cipher_decrypt(c, rec, n, out, cap, outn) == LK_OK;
}

// ----- pairing -----

#define PAIR_PREAMBLE_LEN 13

void lk_pair_commit(const uint8_t h[32], const uint8_t nw[16], uint8_t out[32])
{
    lk_sha256((lk_part_t[]){ { "figlink-commit", 14 }, { h, 32 }, { nw, 16 } }, 3, out);
}
void lk_pair_code(const uint8_t h[32], const uint8_t nm[16], const uint8_t nw[16], char out[7])
{
    uint8_t v[32];
    lk_sha256((lk_part_t[]){ { "figlink-sas", 11 }, { h, 32 }, { nm, 16 }, { nw, 16 } }, 4, v);
    uint32_t x = (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3];
    snprintf(out, 7, "%06u", (unsigned)(x % 1000000u));
}
void lk_pair_mac(const uint8_t kc[32], char role, const uint8_t h[32], const char code[7], uint8_t out[32])
{
    uint8_t r = (uint8_t)role;
    lk_hmac(kc, 32, (lk_part_t[]){ { "figlink-confirm", 15 }, { &r, 1 }, { h, 32 }, { code, 6 } }, 4, out);
}

static bool pair_send(lk_pair_t *p, uint8_t kind, const void *body, size_t n)
{
    uint8_t pt[512];
    if (1 + n > sizeof pt) return false;
    pt[0] = kind;
    if (n) memcpy(pt + 1, body, n);
    bool ok = seal_send(&p->tx, pt, 1 + n, p->work, sizeof p->work, p->send, p->ctx);
    lk_wipe(pt, sizeof pt);
    if (!ok) { p->state = LK_PAIR_FAILED; p->fail = LK_AB_BAD; }
    return ok;
}

static void pair_secrets_wipe(lk_pair_t *p)
{
    lk_wipe(p->kc, 32); lk_wipe(p->nw, 16);
    lk_wipe(&p->tx, sizeof p->tx); lk_wipe(&p->rx, sizeof p->rx);
    lk_hs_wipe(&p->hs);
    lk_wipe(p->pt, sizeof p->pt);
}

static lk_pair_state_t pair_fail(lk_pair_t *p, int reason, bool tell)
{
    if (p->state == LK_PAIR_FAILED) return p->state;
    if (tell && p->tx.has_k) { uint8_t r = (uint8_t)reason; pair_send(p, LK_PK_ABORT, &r, 1); }
    p->fail = reason;
    p->state = LK_PAIR_FAILED;
    pair_secrets_wipe(p);
    return p->state;
}

void lk_pair_init(lk_pair_t *p, const uint8_t device_priv[32], const char *device_info, lk_send_fn send, void *ctx)
{
    memset(p, 0, sizeof *p);
    p->send = send; p->ctx = ctx;
    snprintf(p->device_info, sizeof p->device_info, "%s", device_info ? device_info : "{}");
    p->state = LK_PAIR_PREAMBLE;
    // the handshake starts when the preamble (the prologue) arrives; keep the key until then
    memcpy(p->hs.s, device_priv, 32);
}

#ifdef LK_TESTING
void lk_pair_test_fix(lk_pair_t *p, const uint8_t e[32], const uint8_t nw[16])
{
    p->fixed = true;
    memcpy(p->fixed_e, e, 32);
    memcpy(p->fixed_nw, nw, 16);
}
#endif

// a name to show next to the code: no control characters (C0, DEL, C1), no bidi overrides or isolates, cut whole
static void copy_str(char *dst, size_t cap, const cJSON *j)
{
    dst[0] = 0;
    if (!cJSON_IsString(j) || !j->valuestring) return;
    const unsigned char *s = (const unsigned char *)j->valuestring;
    size_t o = 0;
    while (*s) {
        int n = *s < 0x80 ? 1 : (*s & 0xE0) == 0xC0 ? 2 : (*s & 0xF0) == 0xE0 ? 3 : (*s & 0xF8) == 0xF0 ? 4 : 0;
        bool ok = n > 0;
        for (int k = 1; ok && k < n; k++) ok = (s[k] & 0xC0) == 0x80;
        if (!ok) { s++; continue; }                       // not UTF-8: dropped
        uint32_t cp = n == 1 ? s[0] : n == 2 ? (uint32_t)(s[0] & 0x1F) << 6 | (s[1] & 0x3F)
                    : n == 3 ? (uint32_t)(s[0] & 0x0F) << 12 | (uint32_t)(s[1] & 0x3F) << 6 | (s[2] & 0x3F)
                             : (uint32_t)(s[0] & 0x07) << 18 | (uint32_t)(s[1] & 0x3F) << 12 | (uint32_t)(s[2] & 0x3F) << 6 | (s[3] & 0x3F);
        bool drop = cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069)
                    || cp == 0x200E || cp == 0x200F || cp == 0x061C;
        if (!drop) {
            if (o + (size_t)n + 1 > cap) break;           // whole characters only
            memcpy(dst + o, s, (size_t)n);
            o += (size_t)n;
        }
        s += n;
    }
    dst[o] = 0;
}

static bool parse_req(lk_pair_t *p, const uint8_t *b, size_t n)
{
    cJSON *j = cJSON_ParseWithLength((const char *)b, n);
    if (!j || !cJSON_IsObject(j)) { cJSON_Delete(j); return false; }
    copy_str(p->host_name, sizeof p->host_name, cJSON_GetObjectItem(j, "name"));
    copy_str(p->computer, sizeof p->computer, cJSON_GetObjectItem(j, "computer"));
    copy_str(p->platform, sizeof p->platform, cJSON_GetObjectItem(j, "platform"));
    const cJSON *port = cJSON_GetObjectItem(j, "port");
    p->host_port = cJSON_IsNumber(port) && port->valuedouble >= 1 && port->valuedouble <= 65535 ? (uint16_t)port->valuedouble : 0;
    const cJSON *apps = cJSON_GetObjectItem(j, "apps"), *a;
    p->napps = 0;
    cJSON_ArrayForEach(a, apps) {
        if (p->napps >= LK_MAX_REQ_APPS) break;
        const cJSON *id = cJSON_GetObjectItem(a, "id"), *caps = cJSON_GetObjectItem(a, "caps"), *c;
        if (!cJSON_IsString(id) || strlen(id->valuestring) > LK_APPID_MAX || !lk_path_ok(id->valuestring) || strchr(id->valuestring, '/')) continue;
        lk_app_req_t *r = &p->apps[p->napps++];
        snprintf(r->id, sizeof r->id, "%s", id->valuestring);
        r->caps[0] = 0;
        cJSON_ArrayForEach(c, caps) {
            if (!cJSON_IsString(c) || !lk_path_ok(c->valuestring)) continue;
            size_t l = strlen(r->caps);
            if (l + strlen(c->valuestring) + 2 < sizeof r->caps) snprintf(r->caps + l, sizeof r->caps - l, "%s%s", l ? "," : "", c->valuestring);
        }
    }
    cJSON_Delete(j);
    return p->host_name[0] != 0;
}

lk_pair_state_t lk_pair_input(lk_pair_t *p, const uint8_t *rec, size_t n)
{
    uint8_t *pt = p->pt;
    size_t pn = 0;
    // once the host said DONE, nothing it sends changes anything: the device stores, then says STORED (§4.6)
    if (p->state == LK_PAIR_FAILED || p->state == LK_PAIR_PAIRED || p->state == LK_PAIR_STORE) return p->state;
    if (n > LK_RECORD_MAX) return pair_fail(p, LK_AB_BAD, true);
    switch (p->state) {
    case LK_PAIR_PREAMBLE: {
        static const uint8_t want[PAIR_PREAMBLE_LEN] = { 'f','i','g','l','i','n','k','-','p','a','i','r', 1 };
        if (n != PAIR_PREAMBLE_LEN || memcmp(rec, want, n)) return pair_fail(p, LK_AB_BAD, false);
        uint8_t s[32];
        memcpy(s, p->hs.s, 32);
        lk_hs_init(&p->hs, LK_XX, false, rec, n, s, NULL, NULL);
        lk_wipe(s, 32);
#ifdef LK_TESTING
        if (p->fixed) lk_hs_fixed_ephemeral(&p->hs, p->fixed_e);
#endif
        p->state = LK_PAIR_MSG1;
        return p->state;
    }
    case LK_PAIR_MSG1: {
        if (lk_hs_read(&p->hs, rec, n, pt, sizeof p->pt, &pn) || pn) return pair_fail(p, LK_AB_BAD, false);
        size_t on;
        if (lk_hs_write(&p->hs, NULL, 0, p->work, sizeof p->work, &on) || !p->send(p->ctx, p->work, on)) return pair_fail(p, LK_AB_BAD, false);
        p->state = LK_PAIR_MSG3;
        return p->state;
    }
    case LK_PAIR_MSG3: {
        if (lk_hs_read(&p->hs, rec, n, pt, sizeof p->pt, &pn) || pn) return pair_fail(p, LK_AB_BAD, false);
        memcpy(p->host_pub, lk_hs_remote_static(&p->hs), 32);
        memcpy(p->h, lk_hs_hash(&p->hs), 32);
        // the host is the initiator: it sends with c1, the device with c2
        lk_hs_split(&p->hs, &p->rx, &p->tx, p->kc);
        lk_hs_wipe(&p->hs);
        p->state = LK_PAIR_REQ;
        return p->state;
    }
    default: break;
    }
    // transport messages: kind ‖ body
    if (!open_rec(&p->rx, rec, n, pt, sizeof p->pt, &pn) || pn < 1) return pair_fail(p, LK_AB_BAD, false);
    uint8_t kind = pt[0];
    const uint8_t *b = pt + 1;
    size_t bn = pn - 1;
    if (kind == LK_PK_ABORT) { p->peer_aborted = true; p->state = LK_PAIR_FAILED; p->fail = bn ? b[0] : LK_AB_DECLINED; pair_secrets_wipe(p); return p->state; }
    switch (p->state) {
    case LK_PAIR_REQ: {
        if (kind != LK_PK_REQ || !parse_req(p, b, bn)) return pair_fail(p, LK_AB_BAD, true);
#ifdef LK_TESTING
        if (p->fixed) memcpy(p->nw, p->fixed_nw, 16); else
#endif
        lk_random(p->nw, 16);
        lk_pair_commit(p->h, p->nw, p->cw);
        uint8_t m[32 + sizeof p->device_info];
        size_t il = strlen(p->device_info);
        memcpy(m, p->cw, 32);
        memcpy(m + 32, p->device_info, il);
        if (!pair_send(p, LK_PK_COMMIT, m, 32 + il)) return p->state;
        p->state = LK_PAIR_NONCE;
        break;
    }
    case LK_PAIR_NONCE:
        if (kind != LK_PK_NONCE || bn != 16) return pair_fail(p, LK_AB_BAD, true);
        memcpy(p->nm, b, 16);
        if (!pair_send(p, LK_PK_REVEAL, p->nw, 16)) return p->state;
        lk_pair_code(p->h, p->nm, p->nw, p->code);
        p->state = LK_PAIR_DECIDE;
        break;
    case LK_PAIR_DECIDE:
    case LK_PAIR_DONE_WAIT:
        if (kind == LK_PK_CONFIRM && bn == 32 && !p->host_confirmed) {
            uint8_t want[32];
            lk_pair_mac(p->kc, 'H', p->h, p->code, want);
            bool ok = lk_equal(want, b, 32);
            lk_wipe(want, 32);
            if (!ok) return pair_fail(p, LK_AB_MAC, true);
            p->host_confirmed = true;
        } else if (kind == LK_PK_DONE && bn == 0 && p->allowed && p->host_confirmed) {
            p->state = LK_PAIR_STORE;    // the service stores the host, then calls lk_pair_stored
        } else return pair_fail(p, LK_AB_BAD, true);
        break;
    default:
        return pair_fail(p, LK_AB_BAD, true);
    }
    lk_wipe(pt, sizeof p->pt);
    return p->state;
}

void lk_pair_allow(lk_pair_t *p, const char *const *granted, int n)
{
    if (p->state != LK_PAIR_DECIDE || p->allowed) return;
    uint8_t m[32 + 440];
    lk_pair_mac(p->kc, 'W', p->h, p->code, m);
    // the apps the user switched on, so the host can say which of its apps the device let in
    cJSON *j = cJSON_CreateObject(), *g = cJSON_AddArrayToObject(j, "granted");
    for (int i = 0; i < n && granted[i]; i++) cJSON_AddItemToArray(g, cJSON_CreateString(granted[i]));
    char *s = cJSON_PrintUnformatted(j);
    size_t sl = s ? strlen(s) : 0;
    if (sl > 440) { cJSON_free(s); cJSON_Delete(j); lk_pair_abort(p, LK_AB_BAD); return; }
    if (sl) memcpy(m + 32, s, sl);
    cJSON_free(s);
    cJSON_Delete(j);
    p->allowed = true;
    bool ok = pair_send(p, LK_PK_CONFIRM, m, 32 + sl);
    lk_wipe(m, 32);
    if (ok) p->state = LK_PAIR_DONE_WAIT;
}

void lk_pair_abort(lk_pair_t *p, int reason) { pair_fail(p, reason, true); }

void lk_pair_stored(lk_pair_t *p)
{
    if (p->state != LK_PAIR_STORE) return;
    if (!pair_send(p, LK_PK_STORED, NULL, 0)) return;   // FAILED (the host keeps its pending record a minute)
    p->state = LK_PAIR_PAIRED;
    pair_secrets_wipe(p);
}

void lk_pair_wipe(lk_pair_t *p) { lk_wipe(p, sizeof *p); }

// ----- sessions -----

size_t lk_sess_preamble(uint8_t out[16], uint8_t kind)
{
    memcpy(out, "figlink", 7);
    out[7] = kind;
    out[8] = 1;                          // one version offered: 1.0 (newest first when there are more)
    out[9] = LK_VERSION_MAJOR;
    out[10] = LK_VERSION_MINOR;
    return 11;
}

static bool sess_start(lk_sess_t *s, const uint8_t device_priv[32], const uint8_t host_pub[32], lk_send_fn send, void *ctx,
                       const uint8_t *fixed_e)
{
    memset(s, 0, sizeof *s);
    s->send = send; s->ctx = ctx;
    uint8_t pre[16];
    size_t pl = lk_sess_preamble(pre, 1);
    if (lk_hs_init(&s->hs, LK_IK, true, pre, pl, device_priv, host_pub, NULL)) { s->state = LK_SESS_CLOSED; return false; }
#ifdef LK_TESTING
    if (fixed_e) lk_hs_fixed_ephemeral(&s->hs, fixed_e);
#else
    (void)fixed_e;
#endif
    size_t n;
    if (lk_hs_write(&s->hs, NULL, 0, s->buf, sizeof s->buf, &n)) { s->state = LK_SESS_CLOSED; return false; }
    if (!send(ctx, pre, pl) || !send(ctx, s->buf, n)) { s->state = LK_SESS_CLOSED; return false; }
    s->state = LK_SESS_HANDSHAKE;
    return true;
}

bool lk_sess_start(lk_sess_t *s, const uint8_t device_priv[32], const uint8_t host_pub[32], lk_send_fn send, void *ctx)
{
    return sess_start(s, device_priv, host_pub, send, ctx, NULL);
}
#ifdef LK_TESTING
bool lk_sess_start_fixed(lk_sess_t *s, const uint8_t device_priv[32], const uint8_t host_pub[32], lk_send_fn send, void *ctx, const uint8_t e[32])
{
    return sess_start(s, device_priv, host_pub, send, ctx, e);
}
#endif

static bool sess_fail(lk_sess_t *s, int err) { s->state = LK_SESS_CLOSED; s->error = err; lk_hs_wipe(&s->hs); lk_wipe(&s->tx, sizeof s->tx); lk_wipe(&s->rx, sizeof s->rx); return false; }

bool lk_sess_input(lk_sess_t *s, const uint8_t *rec, size_t n, void (*on_frame)(void *ctx, const lk_frame_t *f), void *fctx)
{
    if (s->state == LK_SESS_CLOSED) return false;
    if (n > LK_RECORD_MAX) return sess_fail(s, LK_ERR_SHORT);
    if (s->state == LK_SESS_HANDSHAKE) {
        uint8_t v[8];
        size_t vn;
        int r = lk_hs_read(&s->hs, rec, n, v, sizeof v, &vn);
        if (r) return sess_fail(s, r);
        if (vn != 2 || v[0] != LK_VERSION_MAJOR) return sess_fail(s, -100 - LK_E_VERSION);   // 0.x: the host refused
        s->ver_major = v[0];
        s->ver_minor = v[1] > LK_VERSION_MINOR ? LK_VERSION_MINOR : v[1];
        lk_hs_split(&s->hs, &s->tx, &s->rx, NULL);          // the device initiates: c1 is its sending key
        lk_hs_wipe(&s->hs);
        s->state = LK_SESS_HELLO;
        return true;
    }
    size_t pn;
    if (!open_rec(&s->rx, rec, n, s->rx_buf, sizeof s->rx_buf, &pn)) return sess_fail(s, LK_ERR_AUTH);
    lk_frame_t f;
    if (lk_frame_decode(s->rx_buf, pn, &f)) return sess_fail(s, LK_ERR_SHORT);
    if (s->state == LK_SESS_HELLO) {
        if (f.type != LK_HELLO) return sess_fail(s, LK_ERR_STATE);   // nothing before the host's HELLO
        s->state = LK_SESS_OPEN;
    } else if (f.type == LK_HELLO) return sess_fail(s, LK_ERR_STATE);
    on_frame(fctx, &f);
    return s->state != LK_SESS_CLOSED;
}

bool lk_sess_send(lk_sess_t *s, const lk_frame_t *f)
{
    if (s->state != LK_SESS_OPEN && !(s->state == LK_SESS_HELLO && f->type == LK_HELLO)) return false;
    int n = lk_frame_encode(f, s->pt, sizeof s->pt);
    if (n < 0) return false;
    if (!seal_send(&s->tx, s->pt, (size_t)n, s->buf, sizeof s->buf, s->send, s->ctx)) return sess_fail(s, LK_ERR_NONCE);
    return true;
}

void lk_sess_close(lk_sess_t *s) { sess_fail(s, 0); }
