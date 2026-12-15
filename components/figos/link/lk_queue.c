// figOS Link's durable delivery over the store (lk_queue.h says what and why; link/SPEC.md §5.8 is the protocol).
#include "lk_queue.h"

#include <stdlib.h>
#include <string.h>

#include "lk_proto.h"

#if __has_include("esp_heap_caps.h")
#include "esp_heap_caps.h"
#define ALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM)
#define FREE(p) heap_caps_free(p)
#else
#define ALLOC(n) calloc(1, (n))
#define FREE(p) free(p)
#endif

#define PCS 32                           // (app, host) pairs in memory
#define ACKS 16                          // ACKs waiting for their high mark to be on flash, per pair
#define DROPS 16                         // replaced LATEST messages waiting for their DROP record

typedef struct {
    bool used;
    char app[LKS_APP];
    uint8_t host[LKS_HOST];
    lks_peer_t p;                        // as it should be on flash
    bool on_flash, dirty, deleted;       // deleted: revoked, its tombstone not written yet
    uint32_t acked;                      // the highest ACK heard (≥ p.tx_acked, which follows it to flash)
    struct { uint32_t id, stream; uint16_t ref; } acks[ACKS];
    int nacks;
    struct { uint32_t seq, bytes; } fl[LKQ_WINDOW_MSGS];   // sent in this session, not yet acknowledged
    int nfl;
} pc_t;

typedef struct {
    bool used, started;
    lks_msg_t m;
    uint8_t *data, *meta;                // PSRAM copies
    uint32_t written;                    // a file: bytes on flash so far
} job_t;

typedef struct {
    bool used, up;
    uint8_t host[LKS_HOST];
    bool fsend;                          // a file going out: its app, stream, seq, next offset
    char app[LKS_APP];
    uint32_t stream, seq, off;
} hs_t;

struct lkq {
    lks_t *s;
    lkq_io_t io;
    uint32_t boot;
    bool may_write;
    pc_t pcs[PCS];
    job_t jobs[LKQ_JOBS];
    hs_t hs[LKQ_HOSTS];
    struct { bool used; char app[LKS_APP]; uint8_t host[LKS_HOST]; uint32_t stream, seq; } drops[DROPS];
    uint8_t frame[LK_PAYLOAD_MAX];
    uint8_t body[LKS_BODY_MAX];
};

static bool key_eq(const char *a1, const uint8_t *h1, const char *a2, const uint8_t *h2) { return !strncmp(a1, a2, LKS_APP) && !memcmp(h1, h2, LKS_HOST); }
static bool writable(lkq_t *q) { return q->io.can_write ? q->may_write && q->io.can_write(q->io.ctx) : q->may_write; }
static uint64_t mid(uint32_t stream, uint32_t seq) { return (uint64_t)stream << 32 | seq; }
static void put32be(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }
static uint32_t get32be(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }

int lkq_rx_decide(uint32_t S, uint32_t H, uint32_t stream, uint32_t seq, uint32_t left, uint32_t expires, uint32_t utc_now, uint32_t *S_out, uint32_t *H_base)
{
    if (stream != S) { S = stream; H = 0; }          // 1. a new stream: the sender started again
    *S_out = S; *H_base = H;
    if (seq <= H) return 0;                          // 2. a resend after a lost ACK
    if (left == 0 || (expires && utc_now && utc_now > expires)) return 1;   // 3. past its time
    return 2;                                        // 4. deliver
}

// ----- pairs -----

static pc_t *pc_find(lkq_t *q, const char *app, const uint8_t *host)
{
    for (int i = 0; i < PCS; i++) if (q->pcs[i].used && key_eq(q->pcs[i].app, q->pcs[i].host, app, host)) return &q->pcs[i];
    return NULL;
}

// a stream that nothing on flash for this pair uses (a reused one could bring old messages back to life)
static uint32_t new_stream(lkq_t *q, const char *app, const uint8_t *host, uint32_t old)
{
    for (;;) {
        uint32_t v = 0;
        q->io.random(q->io.ctx, &v, sizeof v);
        if (!v || v == old) continue;
        bool used = false;
        for (int i = 0; i < lks_msg_count(q->s) && !used; i++) {
            lks_msg_t *m = lks_msg_at(q->s, i);
            used = m->stream == v && key_eq(m->app, m->host, app, host);
        }
        if (!used) return v;
    }
}

static pc_t *pc_get(lkq_t *q, const char *app, const uint8_t *host)
{
    pc_t *c = pc_find(q, app, host);
    if (c && !c->deleted) return c;
    if (!c) for (int i = 0; i < PCS && !c; i++) if (!q->pcs[i].used) c = &q->pcs[i];
    if (!c)                              // all taken: one with nothing in flight or waiting goes (it's on flash)
        for (int i = 0; i < PCS && !c; i++) {
            pc_t *o = &q->pcs[i];
            if (o->dirty || o->deleted || o->nacks || o->nfl) continue;
            bool busy = false;
            for (int k = 0; k < lks_msg_count(q->s) && !busy; k++) { lks_msg_t *m = lks_msg_at(q->s, k); busy = m->live && key_eq(m->app, m->host, o->app, o->host); }
            for (int k = 0; k < LKQ_JOBS && !busy; k++) busy = q->jobs[k].used && key_eq(q->jobs[k].m.app, q->jobs[k].m.host, o->app, o->host);
            if (!busy) { o->used = false; c = o; }
        }
    if (!c) return NULL;
    bool was_deleted = c->used && c->deleted;
    uint32_t old = c->used ? c->p.tx_stream : 0;
    memset(c, 0, sizeof *c);
    c->used = true;
    strncpy(c->app, app, LKS_APP - 1);
    memcpy(c->host, host, LKS_HOST);
    if (!was_deleted && lks_peer_get(q->s, app, host, &c->p)) { c->on_flash = true; c->acked = c->p.tx_acked; return c; }
    // new (or started over after a revoke): a new stream, written before any message of it
    c->p = (lks_peer_t){ .tx_stream = new_stream(q, app, host, old), .tx_next = 1 };
    c->dirty = true;
    c->on_flash = was_deleted;          // (the tombstone, then this, are written in order)
    return c;
}

static void pc_send_acks(lkq_t *q, pc_t *c)
{
    for (int i = 0; i < c->nacks; i++) {
        uint8_t b[4];
        put32be(b, c->acks[i].stream);
        q->io.send(q->io.ctx, c->host, c->app, LK_ACK, 0, c->acks[i].id, c->acks[i].ref, b, 4);
    }
    c->nacks = 0;
}

// writes the pair's state when it changed; then the ACKs that waited for it
static bool pc_flush(lkq_t *q, pc_t *c)
{
    if (!writable(q)) return false;
    if (c->deleted) {
        if (!lks_peer_delete(q->s, c->app, c->host)) return false;
        c->used = false;
        return true;
    }
    if (c->dirty) {
        if (!lks_peer_put(q->s, c->app, c->host, &c->p)) return false;
        c->dirty = false; c->on_flash = true;
    }
    pc_send_acks(q, c);
    return true;
}

static int find_msg(lkq_t *q, const char *app, const uint8_t *host, uint32_t stream, uint32_t seq)
{
    for (int i = 0; i < lks_msg_count(q->s); i++) {
        lks_msg_t *m = lks_msg_at(q->s, i);
        if (m->stream == stream && m->seq == seq && key_eq(m->app, m->host, app, host)) return i;
    }
    return -1;
}

static bool replaced(lkq_t *q, const lks_msg_t *m)
{
    for (int i = 0; i < DROPS; i++) if (q->drops[i].used && q->drops[i].stream == m->stream && q->drops[i].seq == m->seq && key_eq(q->drops[i].app, q->drops[i].host, m->app, m->host)) return true;
    return false;
}

// a message given up locally (expired, replaced, cancelled): out of its pair's send window
static void unwindow(lkq_t *q, const char *app, const uint8_t *host, uint32_t seq)
{
    pc_t *c = pc_find(q, app, host);
    if (!c) return;
    int k = 0;
    for (int i = 0; i < c->nfl; i++) if (c->fl[i].seq != seq) c->fl[k++] = c->fl[i];
    c->nfl = k;
}

// a message on flash still to be acknowledged (and not replaced)
static bool pending_msg(lkq_t *q, const lks_msg_t *m)
{
    if (!m->live || replaced(q, m)) return false;
    pc_t *c = pc_find(q, m->app, m->host);
    return c && !c->deleted && m->stream == c->p.tx_stream && m->seq > c->acked;
}

// ----- the open -----

lkq_t *lkq_open(lks_t *store, const lkq_io_t *io, uint32_t boot)
{
    if (!store || !io) return NULL;
    lkq_t *q = ALLOC(sizeof *q);
    if (!q) return NULL;
    q->s = store; q->io = *io; q->boot = boot;
    // the pairs with something pending come into memory now (the rest when they're used)
    for (int i = 0; i < lks_msg_count(store); i++) {
        lks_msg_t *m = lks_msg_at(store, i);
        if (m->live) pc_get(q, m->app, m->host);
    }
    return q;
}

// ----- sending -----

static void job_free(job_t *j) { FREE(j->data); FREE(j->meta); memset(j, 0, sizeof *j); }

uint32_t lkq_used(lkq_t *q, const char *app)
{
    uint32_t n = lks_used(q->s, app);
    for (int i = 0; i < LKQ_JOBS; i++) if (q->jobs[i].used && !strncmp(q->jobs[i].m.app, app, LKS_APP)) n += q->jobs[i].m.len + q->jobs[i].m.meta_len + 128;
    return n;
}

static int enqueue(lkq_t *q, const char *app, const uint8_t *host, uint8_t kind, int ttl_s, const char *path, const void *meta, int mlen,
                   const void *data, int len, bool file, uint32_t quota, uint64_t *msg_id)
{
    if (!app || !*app || strlen(app) >= LKS_APP || !lk_path_ok(path) || len < 0 || (len && !data) || mlen < 0 || (mlen && !meta)) return LK_E_BAD_FRAME;
    if ((kind != LK_KIND_QUEUE && kind != LK_KIND_LATEST) || (ttl_s <= 0 && !(ttl_s == -1 && kind == LK_KIND_QUEUE))) return LK_E_BAD_FRAME;
    if (file ? (!len || (uint32_t)len > LKS_FILE_MAX || mlen > LKS_META_MAX) : len > LKS_BODY_MAX) return LK_E_TOO_BIG;
    uint32_t need = (uint32_t)len + (uint32_t)mlen + 256 + (file ? ((uint32_t)len / LKS_CHUNK_MAX + 1) * 64 : 0);
    if (lkq_used(q, app) + need > quota) return LK_E_FULL;
    uint32_t inram = 0;
    for (int i = 0; i < LKQ_JOBS; i++) if (q->jobs[i].used) inram += q->jobs[i].m.len + q->jobs[i].m.meta_len + 256;
    if (lks_room(q->s) < need + inram) return LK_E_FULL;
    job_t *j = NULL;
    for (int i = 0; i < LKQ_JOBS && !j; i++) if (!q->jobs[i].used) j = &q->jobs[i];
    if (!j) return LK_E_FULL;
    pc_t *c = pc_get(q, app, host);
    if (!c) return LK_E_FULL;
    if (c->p.tx_next >= 0xFFFFFFF0u) return LK_E_FULL;           // a stream's numbers are spent (never in practice)
    if (kind == LK_KIND_LATEST) {        // the replaced one's DROP must have a place to wait, or nothing is replaced
        int need = 0, have = 0;
        for (int i = 0; i < lks_msg_count(q->s); i++) {
            lks_msg_t *m = lks_msg_at(q->s, i);
            need += m->kind == LK_KIND_LATEST && !strcmp(m->path, path) && key_eq(m->app, m->host, app, host) && pending_msg(q, m);
        }
        for (int d = 0; d < DROPS; d++) have += !q->drops[d].used;
        if (need > have) return LK_E_FULL;
    }
    j->data = len ? ALLOC((size_t)len) : NULL;
    j->meta = mlen ? ALLOC((size_t)mlen) : NULL;
    if ((len && !j->data) || (mlen && !j->meta)) { job_free(j); return LK_E_FULL; }
    if (len) memcpy(j->data, data, (size_t)len);
    if (mlen) memcpy(j->meta, meta, (size_t)mlen);
    // a newer LATEST replaces a pending one for its path: never sent again (in memory at once; on flash a DROP)
    if (kind == LK_KIND_LATEST) {
        for (int i = 0; i < LKQ_JOBS; i++) {
            job_t *o = &q->jobs[i];
            if (o->used && o != j && o->m.kind == LK_KIND_LATEST && !strcmp(o->m.path, path) && key_eq(o->m.app, o->m.host, app, host) && !o->started) job_free(o);
        }
        for (int i = 0; i < lks_msg_count(q->s); i++) {
            lks_msg_t *m = lks_msg_at(q->s, i);
            if (m->kind != LK_KIND_LATEST || strcmp(m->path, path) || !key_eq(m->app, m->host, app, host) || !pending_msg(q, m)) continue;
            unwindow(q, app, host, m->seq);
            for (int d = 0; d < DROPS; d++) if (!q->drops[d].used) {
                q->drops[d].used = true; memcpy(q->drops[d].app, m->app, LKS_APP); memcpy(q->drops[d].host, m->host, LKS_HOST);
                q->drops[d].stream = m->stream; q->drops[d].seq = m->seq;
                break;
            }
        }
    }
    j->used = true;
    lks_msg_t *m = &j->m;
    memset(m, 0, sizeof *m);
    strncpy(m->app, app, LKS_APP - 1);
    memcpy(m->host, host, LKS_HOST);
    m->stream = c->p.tx_stream;
    m->seq = c->p.tx_next++;
    m->kind = kind;
    m->flags = (uint8_t)((file ? LKS_F_FILE : 0) | (ttl_s < 0 ? LKS_F_NOEXP : 0));
    m->boot = q->boot;
    if (ttl_s > 0) {
        uint32_t utc = q->io.utc(q->io.ctx);
        m->up_deadline = (uint32_t)(q->io.uptime(q->io.ctx) + ttl_s);
        m->utc_deadline = utc ? utc + (uint32_t)ttl_s : 0;
    }
    m->len = (uint32_t)len;
    m->meta_len = (uint16_t)mlen;
    strncpy(m->path, path, LKS_PATH - 1);
    if (msg_id) *msg_id = mid(m->stream, m->seq);
    return LK_E_OK;
}

int lkq_send(lkq_t *q, const char *app, const uint8_t host[LKS_HOST], uint8_t kind, int ttl_s, const char *path, const void *body, int len,
             uint32_t quota, uint64_t *msg_id)
{
    return enqueue(q, app, host, kind, ttl_s, path, NULL, 0, body, len, false, quota, msg_id);
}

int lkq_send_file(lkq_t *q, const char *app, const uint8_t host[LKS_HOST], int ttl_s, const char *path, const void *meta, int mlen,
                  const void *data, int len, uint32_t quota, uint64_t *msg_id)
{
    return enqueue(q, app, host, LK_KIND_QUEUE, ttl_s, path, meta, mlen, data, len, true, quota, msg_id);
}

bool lkq_pending(lkq_t *q, const char *app, uint64_t id)
{
    uint32_t stream = (uint32_t)(id >> 32), seq = (uint32_t)id;
    for (int i = 0; i < LKQ_JOBS; i++) if (q->jobs[i].used && q->jobs[i].m.stream == stream && q->jobs[i].m.seq == seq && !strncmp(q->jobs[i].m.app, app, LKS_APP)) return true;
    for (int i = 0; i < lks_msg_count(q->s); i++) {
        lks_msg_t *m = lks_msg_at(q->s, i);
        if (m->stream == stream && m->seq == seq && !strncmp(m->app, app, LKS_APP)) return pending_msg(q, m);
    }
    return false;
}

int lkq_list(lkq_t *q, const char *app, uint64_t *ids, int max)
{
    int n = 0;
    for (int i = 0; i < lks_msg_count(q->s); i++) {
        lks_msg_t *m = lks_msg_at(q->s, i);
        if (strncmp(m->app, app, LKS_APP) || !pending_msg(q, m)) continue;
        if (n < max) ids[n] = mid(m->stream, m->seq);
        n++;
    }
    for (int i = 0; i < LKQ_JOBS; i++) {
        if (!q->jobs[i].used || strncmp(q->jobs[i].m.app, app, LKS_APP)) continue;
        if (n < max) ids[n] = mid(q->jobs[i].m.stream, q->jobs[i].m.seq);
        n++;
    }
    return n;
}

bool lkq_cancel(lkq_t *q, const char *app, uint64_t id)
{
    uint32_t stream = (uint32_t)(id >> 32), seq = (uint32_t)id;
    for (int i = 0; i < LKQ_JOBS; i++) {
        job_t *j = &q->jobs[i];
        if (j->used && j->m.stream == stream && j->m.seq == seq && !strncmp(j->m.app, app, LKS_APP)) {
            if (j->started) lks_file_abort(q->s);
            job_free(j);
            return true;
        }
    }
    for (int i = 0; i < lks_msg_count(q->s); i++) {
        lks_msg_t *m = lks_msg_at(q->s, i);
        if (m->stream != stream || m->seq != seq || strncmp(m->app, app, LKS_APP) || !pending_msg(q, m)) continue;
        for (int d = 0; d < DROPS; d++) if (!q->drops[d].used) {
            unwindow(q, m->app, m->host, seq);
            q->drops[d].used = true; memcpy(q->drops[d].app, m->app, LKS_APP); memcpy(q->drops[d].host, m->host, LKS_HOST);
            q->drops[d].stream = stream; q->drops[d].seq = seq;
            return true;
        }
        return false;
    }
    return false;
}

// ----- time -----

// seconds left (> 0); 0: expired; −1: never; −2: from an earlier boot with a UTC deadline while the clock isn't valid
// yet (held: neither sent nor dropped)
static long left_of(lkq_t *q, const lks_msg_t *m, uint32_t *expires)
{
    *expires = 0;
    if (m->flags & LKS_F_NOEXP) return -1;
    uint32_t utc = q->io.utc(q->io.ctx);
    if (m->boot == q->boot && q->boot != LKQ_BOOT_UNKNOWN) {
        double l = (double)m->up_deadline - q->io.uptime(q->io.ctx);
        if (l < 1) return 0;
        *expires = m->utc_deadline ? m->utc_deadline : utc ? utc + (uint32_t)l : 0;
        return (long)l;
    }
    // an earlier boot: the time that went by is known only from a valid clock and a UTC deadline
    if (!m->utc_deadline) return 0;
    if (!utc) return -2;
    if (utc >= m->utc_deadline) return 0;
    *expires = m->utc_deadline;
    return (long)(m->utc_deadline - utc);
}

// ----- sessions -----

static hs_t *hs_of(lkq_t *q, const uint8_t *host, bool make)
{
    for (int i = 0; i < LKQ_HOSTS; i++) if (q->hs[i].used && !memcmp(q->hs[i].host, host, LKS_HOST)) return &q->hs[i];
    if (!make) return NULL;
    for (int i = 0; i < LKQ_HOSTS; i++) if (!q->hs[i].used) { memset(&q->hs[i], 0, sizeof q->hs[i]); q->hs[i].used = true; memcpy(q->hs[i].host, host, LKS_HOST); return &q->hs[i]; }
    return NULL;
}

static void session_reset(lkq_t *q, const uint8_t *host)
{
    for (int i = 0; i < PCS; i++) if (q->pcs[i].used && !memcmp(q->pcs[i].host, host, LKS_HOST)) { q->pcs[i].nfl = 0; }
    hs_t *h = hs_of(q, host, false);
    if (h) h->fsend = false;
}

void lkq_up(lkq_t *q, const uint8_t host[LKS_HOST]) { hs_t *h = hs_of(q, host, true); session_reset(q, host); if (h) h->up = true; }
void lkq_down(lkq_t *q, const uint8_t host[LKS_HOST]) { hs_t *h = hs_of(q, host, false); session_reset(q, host); if (h) h->up = false; }

// the oldest pending message of a pair not yet sent in this session (−1: none); *held: one is held (head of line)
static int next_to_send(lkq_t *q, pc_t *c, bool *held)
{
    int best = -1;
    uint32_t last = c->nfl ? c->fl[c->nfl - 1].seq : c->acked;
    *held = false;
    for (int i = 0; i < lks_msg_count(q->s); i++) {
        lks_msg_t *m = lks_msg_at(q->s, i);
        if (!key_eq(m->app, m->host, c->app, c->host) || !pending_msg(q, m) || m->seq <= last) continue;
        if (best < 0 || m->seq < lks_msg_at(q->s, best)->seq) best = i;
    }
    if (best >= 0) { uint32_t e; if (left_of(q, lks_msg_at(q->s, best), &e) == -2) { *held = true; return -1; } }
    return best;
}

bool lkq_wants(lkq_t *q, const uint8_t host[LKS_HOST])
{
    hs_t *h = hs_of(q, host, false);
    if (h && h->fsend) return true;
    for (int i = 0; i < PCS; i++) {
        pc_t *c = &q->pcs[i];
        if (!c->used || c->deleted || memcmp(c->host, host, LKS_HOST)) continue;
        if (c->nacks) return true;
        // the oldest pending decides (a held one holds the rest back)
        int best = -1;
        for (int k = 0; k < lks_msg_count(q->s); k++) {
            lks_msg_t *m = lks_msg_at(q->s, k);
            if (key_eq(m->app, m->host, c->app, c->host) && pending_msg(q, m) && (best < 0 || m->seq < lks_msg_at(q->s, best)->seq)) best = k;
        }
        uint32_t e;
        if (best >= 0 && left_of(q, lks_msg_at(q->s, best), &e) != -2) return true;
    }
    return false;
}

// the next chunk of the file going out to h; false when it can't go now
static bool send_chunk(lkq_t *q, hs_t *h)
{
    int i = find_msg(q, h->app, h->host, h->stream, h->seq);
    lks_msg_t *m = i >= 0 ? lks_msg_at(q->s, i) : NULL;
    if (!m || !pending_msg(q, m)) { h->fsend = false; return true; }   // acknowledged, replaced or dropped meanwhile
    uint32_t e;
    long left = left_of(q, m, &e);
    if (left == 0 || left == -2) left = 1;   // started, it goes to its end (the receiver judged it at its first chunk)
    uint8_t meta[LKS_META_MAX];
    size_t mlen = 0;
    if (h->off == 0 && m->meta_len) {
        mlen = m->meta_len;
        if (!lks_read_meta(q->s, i, meta, mlen)) return false;
    }
    uint32_t n = m->len - h->off;
    uint32_t cap = LKQ_CHUNK - (uint32_t)mlen;
    if (n > cap) n = cap;
    if (!lks_read(q->s, i, h->off, q->body, n)) return false;
    lk_durable_t d = { .stream = m->stream, .kind = m->kind, .expires = e, .left = left < 0 ? LK_NEVER : (uint32_t)left, .body = q->body, .blen = n,
                       .file = true, .total = m->len, .offset = h->off, .meta = meta, .mlen = mlen };
    strncpy(d.path, m->path, LK_PATH_MAX);
    int pl = lk_durable_encode(&d, q->frame, sizeof q->frame);
    if (pl < 0 || !q->io.send(q->io.ctx, h->host, h->app, LK_MSG, LK_FLAG_DURABLE | LK_FLAG_FILE, m->seq, 0, q->frame, pl)) return false;
    m->sent = true;
    h->off += n;
    if (h->off >= m->len) h->fsend = false;
    return true;
}

static void pump(lkq_t *q, hs_t *h)
{
    int budget = q->io.room ? q->io.room(q->io.ctx, h->host) : 4;
    if (budget > 4) budget = 4;
    if (h->fsend && budget > 1) budget = 1;   // a file: a chunk a frame (a burst fills the radio's buffers, internal RAM)
    while (budget > 0 && h->fsend) { if (!send_chunk(q, h)) return; budget--; }
    for (int i = 0; i < PCS && budget > 0 && !h->fsend; i++) {
        pc_t *c = &q->pcs[i];
        if (!c->used || c->deleted || memcmp(c->host, h->host, LKS_HOST)) continue;
        while (budget > 0 && !h->fsend) {
            uint32_t bytes = 0;
            for (int k = 0; k < c->nfl; k++) bytes += c->fl[k].bytes;
            if (c->nfl >= LKQ_WINDOW_MSGS || bytes >= LKQ_WINDOW_BYTES) break;
            bool held;
            int mi = next_to_send(q, c, &held);
            if (mi < 0) break;
            lks_msg_t *m = lks_msg_at(q->s, mi);
            uint32_t e;
            long left = left_of(q, m, &e);
            if (left == 0) break;                                      // the expiry pass gives it up first
            if (m->flags & LKS_F_FILE) {
                if (!q->io.room || q->io.room(q->io.ctx, h->host) <= 0) break;
                h->fsend = true; memcpy(h->app, c->app, LKS_APP); h->stream = m->stream; h->seq = m->seq; h->off = 0;
            } else {
                if (m->len && !lks_read(q->s, mi, 0, q->body, m->len)) return;
                lk_durable_t d = { .stream = m->stream, .kind = m->kind, .expires = e, .left = left < 0 ? LK_NEVER : (uint32_t)left, .body = q->body, .blen = m->len };
                strncpy(d.path, m->path, LK_PATH_MAX);
                int pl = lk_durable_encode(&d, q->frame, sizeof q->frame);
                if (pl < 0 || !q->io.send(q->io.ctx, h->host, c->app, LK_MSG, LK_FLAG_DURABLE, m->seq, 0, q->frame, pl)) break;   // (this pair: not now)
                m->sent = true;
                budget--;
            }
            c->fl[c->nfl].seq = m->seq; c->fl[c->nfl].bytes = m->len; c->nfl++;
            while (budget > 0 && h->fsend) { if (!send_chunk(q, h)) return; budget--; }
        }
    }
}

// ----- frames from a host -----

void lkq_on_ack(lkq_t *q, const uint8_t host[LKS_HOST], const char *app, uint32_t seq, uint16_t ref, const uint8_t *payload, int len)
{
    if (len < 4) return;
    pc_t *c = pc_find(q, app, host);
    if (!c || c->deleted || get32be(payload) != c->p.tx_stream) return;   // a stream this device isn't using
    if (seq <= c->acked || seq >= c->p.tx_next) return;                     // old, or a number never sent
    // an ACK covers only what went out in this session: a number past that (a resend's ACK of an older session's high
    // mark, or a host lying) must not delete what's still waiting. The rest are acknowledged as they go out again
    uint32_t top = 0;
    for (int i = 0; i < c->nfl; i++) if (c->fl[i].seq > top) top = c->fl[i].seq;
    if (seq > top) { if (top <= c->acked) return; seq = top; ref = LK_E_OK; }
    // what it acknowledges goes to its app first; then the mark follows to flash (a restart before it: sent again,
    // dropped by the host as a resend, acknowledged again)
    for (int i = 0; i < lks_msg_count(q->s); i++) {
        lks_msg_t *m = lks_msg_at(q->s, i);
        if (!key_eq(m->app, m->host, app, host) || m->stream != c->p.tx_stream || m->seq <= c->acked || m->seq > seq || !m->live) continue;
        char path[LKS_PATH];
        memcpy(path, m->path, LKS_PATH);
        bool rep = replaced(q, m);
        uint64_t id = mid(m->stream, m->seq);
        int code = m->seq == seq ? ref : LK_E_OK;
        if (!rep) q->io.done(q->io.ctx, app, host, id, path, code);
    }
    c->acked = seq;
    c->p.tx_acked = seq;
    c->dirty = true;
    int k = 0;
    for (int i = 0; i < c->nfl; i++) if (c->fl[i].seq > seq) c->fl[k++] = c->fl[i];
    c->nfl = k;
    hs_t *h = hs_of(q, host, false);
    if (h && h->fsend && key_eq(h->app, h->host, app, host) && h->seq <= seq) h->fsend = false;   // refused early (TOO_BIG)
    pc_flush(q, c);
}

bool lkq_on_msg(lkq_t *q, const uint8_t host[LKS_HOST], const char *app, uint8_t flags, uint32_t seq, const uint8_t *payload, int len)
{
    lk_durable_t d;
    if (lk_durable_decode(payload, (size_t)len, flags & LK_FLAG_FILE, &d)) return false;
    pc_t *c = pc_get(q, app, host);
    if (!c) return false;
    if (c->nacks >= ACKS) return false;                  // more than can wait for flash: close; it all comes again
    uint32_t S, H;
    int dec = lkq_rx_decide(c->p.rx_stream, c->p.rx_high, d.stream, seq, d.left, d.expires, q->io.utc(q->io.ctx), &S, &H);
    if (d.file && d.offset > 0) return dec == 0;         // a file's later chunk: ignored after its first was answered
    if (dec == 0) {
        c->acks[c->nacks].id = H; c->acks[c->nacks].stream = S; c->acks[c->nacks].ref = LK_E_OK; c->nacks++;
        if (!c->dirty) pc_send_acks(q, c);
        return true;
    }
    uint16_t ref = LK_E_OK;
    if (dec == 1) ref = LK_E_EXPIRED;
    else if (d.file) ref = LK_E_TOO_BIG;                 // this device takes no files (L2)
    else {
        int r = q->io.deliver(q->io.ctx, app, host, mid(d.stream, seq), d.kind, d.path, d.body, (int)d.blen,
                              d.left == LK_NEVER ? -1 : q->io.uptime(q->io.ctx) + d.left);
        if (r == LKQ_DEFER) return false;                // not recorded, not acknowledged: it comes again
        ref = (uint16_t)r;
    }
    c->p.rx_stream = S; c->p.rx_high = seq; c->dirty = true;
    c->acks[c->nacks].id = seq; c->acks[c->nacks].stream = S; c->acks[c->nacks].ref = ref; c->nacks++;
    pc_flush(q, c);                                      // the mark on flash, then the ACK (or both later, when it may write)
    return true;
}

// ----- grants -----

void lkq_revoke(lkq_t *q, const char *app, const uint8_t host[LKS_HOST])
{
    for (int i = 0; i < LKQ_JOBS; i++) {
        job_t *j = &q->jobs[i];
        if (!j->used || memcmp(j->m.host, host, LKS_HOST) || (app && strncmp(j->m.app, app, LKS_APP))) continue;
        char a[LKS_APP], path[LKS_PATH];
        memcpy(a, j->m.app, LKS_APP); memcpy(path, j->m.path, LKS_PATH);
        uint64_t id = mid(j->m.stream, j->m.seq);
        if (j->started) lks_file_abort(q->s);
        job_free(j);
        q->io.done(q->io.ctx, a, host, id, path, LK_E_DENIED);
    }
    for (int k = 0; k < PCS; k++) {
        pc_t *c = &q->pcs[k];
        if (!c->used || c->deleted || memcmp(c->host, host, LKS_HOST) || (app && strncmp(c->app, app, LKS_APP))) continue;
        for (int i = 0; i < lks_msg_count(q->s); i++) {
            lks_msg_t *m = lks_msg_at(q->s, i);
            if (!key_eq(m->app, m->host, c->app, c->host) || !pending_msg(q, m)) continue;
            q->io.done(q->io.ctx, c->app, host, mid(m->stream, m->seq), m->path, LK_E_DENIED);
        }
        c->deleted = true; c->nfl = 0; c->nacks = 0;
        if (!c->on_flash) c->used = false;               // never written: nothing to forget on flash
        else pc_flush(q, c);
    }
    // pairs only on flash (nothing pending: not in memory yet)
    if (!app) {
        lks_peer_t p;
        (void)p;
        if (writable(q)) lks_peer_delete(q->s, NULL, host);
    }
    hs_t *h = hs_of(q, host, false);
    if (h && h->fsend && (!app || !strncmp(h->app, app, LKS_APP))) h->fsend = false;
}

// ----- the step -----

void lkq_step(lkq_t *q, bool may_write)
{
    q->may_write = may_write;
    bool wrote = false;
    if (writable(q)) {
        for (int i = 0; i < PCS; i++) {
            pc_t *c = &q->pcs[i];
            if (c->used && (c->dirty || c->deleted || c->nacks)) wrote |= c->dirty || c->deleted, pc_flush(q, c);
        }
        // replaced or cancelled messages: their DROP records
        for (int d = 0; d < DROPS; d++) {
            if (!q->drops[d].used) continue;
            int i = find_msg(q, q->drops[d].app, q->drops[d].host, q->drops[d].stream, q->drops[d].seq);
            if (i < 0 || lks_msg_drop(q->s, i)) q->drops[d].used = false;
            wrote = true;
        }
        // what apps queued: in the order they did, a file a few chunks a frame
        for (int n = 0; n < LKQ_JOBS; n++) {
            job_t *j = NULL;
            for (int i = 0; i < LKQ_JOBS; i++) if (q->jobs[i].used && (!j || q->jobs[i].m.seq < j->m.seq || q->jobs[i].started)) { j = &q->jobs[i]; if (j->started) break; }
            if (!j) break;
            pc_t *c = pc_find(q, j->m.app, j->m.host);
            if (!c || c->dirty || c->deleted) break;             // its pair's state isn't on flash yet (written above; next frame)
            lks_msg_t m = j->m;
            if (!(m.flags & LKS_F_FILE)) {
                int r = lks_msg_add(q->s, &m, j->data);
                wrote = true;
                if (r < 0) { q->io.done(q->io.ctx, m.app, m.host, mid(m.stream, m.seq), m.path, LK_E_FULL); }
                else if (q->io.saved) q->io.saved(q->io.ctx, m.app, m.host, mid(m.stream, m.seq), m.path);
                job_free(j);
                continue;
            }
            if (!j->started) { if (!lks_file_begin(q->s, m.app, m.host, m.stream, m.seq)) break; j->started = true; }
            for (int k = 0; k < 1 && j->written < m.len; k++) {   // a chunk a frame: a short flash stall each
                uint32_t n = m.len - j->written;
                if (n > LKS_CHUNK_MAX) n = LKS_CHUNK_MAX;
                if (!lks_file_chunk(q->s, j->written, j->data + j->written, n)) {
                    lks_file_abort(q->s);
                    q->io.done(q->io.ctx, m.app, m.host, mid(m.stream, m.seq), m.path, LK_E_FULL);
                    job_free(j);
                    j = NULL;
                    break;
                }
                j->written += n;
                wrote = true;
            }
            if (!j) continue;
            if (j->written >= m.len) {
                if (lks_file_commit(q->s, &m, j->meta) < 0) { lks_file_abort(q->s); q->io.done(q->io.ctx, m.app, m.host, mid(m.stream, m.seq), m.path, LK_E_FULL); }
                else if (q->io.saved) q->io.saved(q->io.ctx, m.app, m.host, mid(m.stream, m.seq), m.path);
                job_free(j);
            }
            break;                                               // one file's worth a frame
        }
    }
    // expiries: in memory at once; on flash a DROP when it may write
    uint32_t e;
    for (int i = 0; i < LKQ_JOBS; i++) {
        job_t *j = &q->jobs[i];
        if (!j->used || left_of(q, &j->m, &e) != 0) continue;
        char a[LKS_APP], path[LKS_PATH]; uint8_t host[LKS_HOST];
        memcpy(a, j->m.app, LKS_APP); memcpy(path, j->m.path, LKS_PATH); memcpy(host, j->m.host, LKS_HOST);
        uint64_t id = mid(j->m.stream, j->m.seq);
        if (j->started) lks_file_abort(q->s);
        job_free(j);
        q->io.done(q->io.ctx, a, host, id, path, LK_E_EXPIRED);
    }
    if (writable(q))
        for (int i = 0; i < lks_msg_count(q->s); i++) {
            lks_msg_t *m = lks_msg_at(q->s, i);
            if (!pending_msg(q, m) || left_of(q, m, &e) != 0) continue;
            bool going = false;                                  // a file going out now finishes first
            for (int h = 0; h < LKQ_HOSTS; h++) going |= q->hs[h].used && q->hs[h].fsend && q->hs[h].stream == m->stream && q->hs[h].seq == m->seq && key_eq(q->hs[h].app, q->hs[h].host, m->app, m->host);
            if (going) continue;
            char a[LKS_APP], path[LKS_PATH]; uint8_t host[LKS_HOST];
            memcpy(a, m->app, LKS_APP); memcpy(path, m->path, LKS_PATH); memcpy(host, m->host, LKS_HOST);
            uint64_t id = mid(m->stream, m->seq);
            bool sent = m->sent || m->boot != q->boot;          // (from an earlier boot: it may have gone then)
            unwindow(q, a, host, m->seq);
            if (!lks_msg_drop(q->s, i)) break;
            wrote = true;
            q->io.done(q->io.ctx, a, host, id, path, sent ? LK_E_TIMEOUT : LK_E_EXPIRED);
            break;                                               // (indices move with writes: one a frame)
        }
    // sending
    for (int i = 0; i < LKQ_HOSTS; i++) if (q->hs[i].used && q->hs[i].up) pump(q, &q->hs[i]);
    if (writable(q) && !wrote) lks_gc_step(q->s);
}
