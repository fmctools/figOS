// The durable store (components/figos/link/lk_store.c) on simulated NOR flash (a write only clears bits; an erase sets
// a 4 KB sector to 0xFF), with power cut at random points: a write torn after a random number of bytes (the last one
// half-programmed), an erase cut short. After every cut the store is opened again and checked against a model of what
// the calls that returned true had made durable:
//   - every message added and not acknowledged or dropped is there, live, with its body (a file: all its data);
//   - nothing acknowledged or dropped is live again;
//   - a peer's state is the last one written (or the one being written, when the cut came during it);
//   - numbers are never reused: after a restart a peer's next number is past every message it ever stored;
//   - what was being written when the power went is there whole or not at all.
//   test_store [runs]    (default 3000; each run a random workload with one power cut)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lk_store.h"

#define NSEC 48
#define SIZE (NSEC * LKS_SECTOR)

static uint8_t flash[SIZE];
static long ops, cut_at = -1;            // the operation (write or erase) the power goes at; −1: never
static bool dead;
static unsigned rnd_state = 1;
static unsigned rnd(void) { rnd_state = rnd_state * 1103515245u + 12345u; return rnd_state >> 8; }

static bool f_read(void *c, uint32_t a, void *b, size_t n) { (void)c; if (dead || a + n > SIZE) return false; memcpy(b, flash + a, n); return true; }
static bool f_write(void *c, uint32_t a, const void *b, size_t n)
{
    (void)c;
    if (dead || a + n > SIZE || (a / LKS_SECTOR) != ((a + n - 1) / LKS_SECTOR)) return false;
    const uint8_t *p = b;
    if (++ops == cut_at) {               // torn: a prefix, the next byte half-programmed, then nothing
        size_t k = n ? rnd() % n : 0;
        for (size_t i = 0; i < k; i++) flash[a + i] &= p[i];
        if (k < n) flash[a + k] &= (uint8_t)(p[k] | (rnd() & 0xff));
        dead = true;
        return false;
    }
    for (size_t i = 0; i < n; i++) flash[a + i] &= p[i];    // NOR: 1 → 0 only
    return true;
}
static bool f_erase(void *c, uint32_t a)
{
    (void)c;
    if (dead || a % LKS_SECTOR) return false;
    if (++ops == cut_at) {               // cut short: some of it erased, the rest as it was
        size_t k = rnd() % LKS_SECTOR;
        memset(flash + a + (rnd() & 1 ? 0 : LKS_SECTOR - k), 0xff, k);
        dead = true;
        return false;
    }
    memset(flash + a, 0xff, LKS_SECTOR);
    return true;
}
static const lks_flash_t F = { .read = f_read, .write = f_write, .erase = f_erase, .size = SIZE };

// ----- the model -----
#define MAXM 600
typedef struct { bool used; char app[LKS_APP]; uint8_t host[8]; uint32_t stream, seq, len; bool file, gone; uint8_t fill, why; } mm_t;   // why: 1 acked, 2 dropped, 3 forgotten, 4 not stored
static mm_t M[MAXM];
static int nm;
typedef struct { char app[LKS_APP]; uint8_t host[8]; bool exists; lks_peer_t p; uint32_t max_seq; } mp_t;
static mp_t P[3];
static const char *APPS[3] = { "notes", "controller", "notes" };
static const uint8_t HOSTS[3][8] = { { 1, 2, 3, 4, 5, 6, 7, 8 }, { 1, 2, 3, 4, 5, 6, 7, 8 }, { 9, 9, 9, 9, 9, 9, 9, 9 } };
// the operation in progress when the power went (its effect may or may not have happened)
static struct { int kind; int msg; int peer; lks_peer_t before, after; } inflight;
enum { OP_NONE, OP_ADD, OP_PEER, OP_DROP, OP_DELETE, OP_GC };

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL run %ld: ", run); printf(__VA_ARGS__); printf("\n"); failures++; return; } } while (0)
static long run;

static void body_of(const mm_t *m, uint8_t *b) { for (uint32_t i = 0; i < m->len; i++) b[i] = (uint8_t)(m->fill + i * 7 + (i >> 8)); }

static int find(lks_t *s, const mm_t *m)
{
    for (int i = 0; i < lks_msg_count(s); i++) {
        lks_msg_t *x = lks_msg_at(s, i);
        if (x->stream == m->stream && x->seq == m->seq && !strcmp(x->app, m->app) && !memcmp(x->host, m->host, 8)) return i;
    }
    return -1;
}

// the same state, but for tx_next, which a restart works out again from the messages on flash (never lower)
static bool same(const lks_peer_t *a, const lks_peer_t *want)
{
    return a->tx_stream == want->tx_stream && a->tx_acked == want->tx_acked && a->rx_stream == want->rx_stream && a->rx_high == want->rx_high &&
           a->tx_next >= want->tx_next;
}

static void verify(lks_t *s)
{
    static uint8_t want[LKS_FILE_MAX], got[LKS_FILE_MAX];
    for (int k = 0; k < 3; k++) {
        lks_peer_t p;
        bool has = lks_peer_get(s, P[k].app, P[k].host, &p);
        bool mid = inflight.kind == OP_PEER && inflight.peer == k;
        bool middel = inflight.kind == OP_DELETE && inflight.peer == k;
        if (P[k].exists) {
            CHECK(has || middel, "peer %d lost", k);
            if (has && !mid) CHECK(same(&p, &P[k].p), "peer %d state changed (acked %u next %u rx %u, want acked %u next %u rx %u)", k, p.tx_acked, p.tx_next, p.rx_high, P[k].p.tx_acked, P[k].p.tx_next, P[k].p.rx_high);
            if (has && mid) CHECK(same(&p, &inflight.before) || same(&p, &inflight.after), "peer %d neither before nor after (acked %u next %u rx %u; before %u %u %u, after %u %u %u)", k,
                                  p.tx_acked, p.tx_next, p.rx_high, inflight.before.tx_acked, inflight.before.tx_next, inflight.before.rx_high, inflight.after.tx_acked, inflight.after.tx_next, inflight.after.rx_high);
            if (has) CHECK(p.tx_next > P[k].max_seq, "peer %d's next number %u would reuse %u", k, p.tx_next, P[k].max_seq);
        } else CHECK(!has || (mid && same(&p, &inflight.after)), "a forgotten peer %d is back", k);
    }
    for (int i = 0; i < nm; i++) {
        mm_t *m = &M[i];
        int j = find(s, m);
        bool in = (inflight.kind == OP_ADD || inflight.kind == OP_DROP) && inflight.msg == i;
        if (m->gone && j >= 0 && lks_msg_at(s, j)->live && !in) {
            lks_peer_t pp; bool h = lks_peer_get(s, m->app, m->host, &pp);
            for (int k = 0; k < 3; k++) if (!strcmp(P[k].app, m->app) && !memcmp(P[k].host, m->host, 8)) printf("model peer %d: stream %u acked %u next %u exists %d\n", k, P[k].p.tx_stream, P[k].p.tx_acked, P[k].p.tx_next, P[k].exists);
            printf("store peer: %d stream %u acked %u next %u\n", h, pp.tx_stream, pp.tx_acked, pp.tx_next);
        }
        if (m->gone) { CHECK(j < 0 || !lks_msg_at(s, j)->live || in, "message %u:%u is live again (gone: %d; in flight: op %d msg %d peer %d; file %d)", m->stream, m->seq, m->why, inflight.kind, inflight.msg, inflight.peer, m->file); continue; }
        if (in && inflight.kind == OP_ADD && j < 0) continue;     // the add didn't make it: fine
        if (in && inflight.kind == OP_DROP) continue;             // dropped or not
        CHECK(j >= 0 && lks_msg_at(s, j)->live, "message %u:%u (%s, %u bytes) is gone", m->stream, m->seq, m->file ? "file" : "msg", m->len);
        CHECK(lks_msg_at(s, j)->len == m->len, "message %u:%u's length", m->stream, m->seq);
        body_of(m, want);
        CHECK(lks_read(s, j, 0, got, m->len) && !memcmp(want, got, m->len), "message %u:%u's body", m->stream, m->seq);
    }
    // nothing live that the model doesn't know (an unacknowledged message from nowhere)
    for (int j = 0; j < lks_msg_count(s); j++) {
        lks_msg_t *x = lks_msg_at(s, j);
        if (!x->live) continue;
        bool known = false;
        for (int i = 0; i < nm; i++) if (M[i].stream == x->stream && M[i].seq == x->seq && !strcmp(M[i].app, x->app) && !memcmp(M[i].host, x->host, 8) && (!M[i].gone || (inflight.msg == i && inflight.kind == OP_DROP))) known = true;
        CHECK(known, "a live message %u:%u nobody stored", x->stream, x->seq);
    }
}

// a new stream, never one used before for that peer (the queue picks one not on flash: lk_queue.c)
static uint32_t streams;
static lks_peer_t fresh(void) { return (lks_peer_t){ .tx_stream = 0x1000 + ++streams * 7, .tx_next = 1 }; }

// one random operation; false when the power went during it
static bool step(lks_t *s)
{
    int k = (int)(rnd() % 3);
    mp_t *pp = &P[k];
    unsigned r = rnd() % 100;
    memset(&inflight, 0, sizeof inflight);
    inflight.msg = -1;
    if (!pp->exists || r < 2) {          // a peer (again: a forget then a new stream)
        if (pp->exists) {
            inflight.kind = OP_DELETE; inflight.peer = k;
            bool ok = lks_peer_delete(s, pp->app, pp->host);
            if (!ok) return !dead;
            pp->exists = false;
            for (int i = 0; i < nm; i++) if (!strcmp(M[i].app, pp->app) && !memcmp(M[i].host, pp->host, 8) && !M[i].gone) { M[i].gone = true; M[i].why = 3; }
        }
        lks_peer_t n = fresh();
        n.tx_next = pp->max_seq + 1;     // (a new stream could start at 1; the model just keeps one rule)
        inflight.kind = OP_PEER; inflight.peer = k; inflight.before = pp->p; inflight.after = n;
        if (!lks_peer_put(s, pp->app, pp->host, &n)) return !dead;
        pp->exists = true; pp->p = n;
        return true;
    }
    if (r < 55 && nm < MAXM - 1) {       // a message or a file
        lks_peer_t cur;
        lks_peer_get(s, pp->app, pp->host, &cur);
        mm_t *m = &M[nm];
        memset(m, 0, sizeof *m);
        strncpy(m->app, pp->app, LKS_APP - 1); memcpy(m->host, pp->host, 8);
        m->stream = cur.tx_stream; m->seq = cur.tx_next; m->fill = (uint8_t)rnd();
        m->file = rnd() % 6 == 0;
        m->len = m->file ? 1 + rnd() % (3 * LKS_CHUNK_MAX) : rnd() % 600;
        if (lks_room(s) < m->len + 1024) return true;
        inflight.kind = OP_ADD; inflight.msg = nm; inflight.peer = k;
        nm++;
        static uint8_t b[LKS_FILE_MAX];
        body_of(m, b);
        lks_msg_t x = { .stream = m->stream, .seq = m->seq, .kind = 1, .flags = m->file ? LKS_F_FILE : 0, .len = m->len };
        strcpy(x.app, m->app); memcpy(x.host, m->host, 8);
        snprintf(x.path, sizeof x.path, m->file ? "note/voice" : "note/add");
        int i;
        if (m->file) {
            bool ok = lks_file_begin(s, x.app, x.host, x.stream, x.seq);
            for (uint32_t off = 0; ok && off < m->len; off += LKS_CHUNK_MAX) ok = lks_file_chunk(s, off, b + off, m->len - off < LKS_CHUNK_MAX ? m->len - off : LKS_CHUNK_MAX);
            x.meta_len = 5;
            i = ok ? lks_file_commit(s, &x, "{\"a\"}") : -1;
            if (i < 0) lks_file_abort(s);
        } else i = lks_msg_add(s, &x, b);
        if (i < 0) { if (dead) return false; nm--; return true; }
        if (pp->max_seq < m->seq) pp->max_seq = m->seq;   // stored: the number must never come back
        return true;
    }
    if (r < 80) {                        // an acknowledgement: up to some live message of this peer
        int last = -1;
        for (int i = 0; i < nm; i++) if (!M[i].gone && !strcmp(M[i].app, pp->app) && !memcmp(M[i].host, pp->host, 8) && M[i].stream == pp->p.tx_stream && rnd() % 2) last = i;
        if (last < 0) return true;
        lks_peer_t n = pp->p;
        lks_peer_t cur;
        lks_peer_get(s, pp->app, pp->host, &cur);
        n.tx_next = cur.tx_next;
        n.tx_acked = M[last].seq;
        n.rx_high += rnd() % 3;
        inflight.kind = OP_PEER; inflight.peer = k; inflight.before = pp->p; inflight.after = n;
        if (!lks_peer_put(s, pp->app, pp->host, &n)) return !dead;
        pp->p = n;
        for (int i = 0; i < nm; i++) if (!strcmp(M[i].app, pp->app) && !memcmp(M[i].host, pp->host, 8) && M[i].stream == n.tx_stream && M[i].seq <= n.tx_acked && !M[i].gone) { M[i].gone = true; M[i].why = 1; }
        return true;
    }
    if (r < 90) {                        // a drop
        int pick = -1;
        for (int i = 0; i < nm; i++) if (!M[i].gone && rnd() % 3 == 0) pick = i;
        if (pick < 0) return true;
        int j = find(s, &M[pick]);
        if (j < 0) return true;
        inflight.kind = OP_DROP; inflight.msg = pick;
        if (!lks_msg_drop(s, j)) return !dead;
        M[pick].gone = true; M[pick].why = 2;
        return true;
    }
    inflight.kind = OP_GC;
    lks_gc_step(s);
    return !dead;
}

int main(int argc, char **argv)
{
    long runs = argc > 1 ? atol(argv[1]) : 3000;
    long cuts = 0, gcs = 0;
    for (run = 0; run < runs && !failures; run++) {
        rnd_state = (unsigned)run * 2654435761u + 7;
        memset(flash, 0xff, sizeof flash);
        memset(M, 0, sizeof M); nm = 0;
        memset(P, 0, sizeof P);
        for (int k = 0; k < 3; k++) { strcpy(P[k].app, APPS[k]); memcpy(P[k].host, HOSTS[k], 8); }
        ops = 0; dead = false; streams = 0;
        cut_at = run % 10 == 9 ? -1 : 1 + (long)(rnd() % 4000);       // one run in ten never loses power
        lks_t *s = lks_open(&F);
        if (!s) { printf("FAIL run %ld: can't open\n", run); return 1; }
        int nsteps = 200 + (int)(rnd() % 1200);
        for (int i = 0; i < nsteps; i++) if (!step(s)) break;
        uint32_t w, e;
        lks_stats(s, NULL, NULL, &w, &e);
        gcs += e;
        lks_close(s);
        if (!dead) memset(&inflight, 0, sizeof inflight);
        cuts += dead;
        dead = false; cut_at = -1;
        // power comes back, and in some runs goes again while the store recovers (it erases half-erased sectors then)
        if (rnd() % 10 < 3) {
            cut_at = ops + 1 + (long)(rnd() % 3);
            lks_t *r = lks_open(&F);
            if (r) lks_close(r);
            dead = false; cut_at = -1;
        }
        // power comes back: open, check; then work on (and open again), to see it carries on from where it was
        s = lks_open(&F);
        if (!s) { printf("FAIL run %ld: can't open after the cut\n", run); return 1; }
        verify(s);
        if (failures) break;
        // after a restart: the in-flight message is decided now (there or not), the model follows
        for (int i = 0; i < nm; i++) if (inflight.kind == OP_ADD && inflight.msg == i) {
            if (find(s, &M[i]) < 0) M[i].gone = true;
            else if (P[inflight.peer].max_seq < M[i].seq) P[inflight.peer].max_seq = M[i].seq;
        }
        if (inflight.kind == OP_DROP && inflight.msg >= 0) { int j = find(s, &M[inflight.msg]); if (j < 0 || !lks_msg_at(s, j)->live) M[inflight.msg].gone = true; }
        if (inflight.kind == OP_PEER) { lks_peer_t p; if (lks_peer_get(s, P[inflight.peer].app, P[inflight.peer].host, &p)) { P[inflight.peer].p = p; P[inflight.peer].exists = true; } else P[inflight.peer].exists = false; }
        if (inflight.kind == OP_DELETE) { lks_peer_t p; if (!lks_peer_get(s, P[inflight.peer].app, P[inflight.peer].host, &p)) { P[inflight.peer].exists = false; for (int i = 0; i < nm; i++) if (!strcmp(M[i].app, P[inflight.peer].app) && !memcmp(M[i].host, P[inflight.peer].host, 8)) M[i].gone = true; } }
        for (int k = 0; k < 3; k++) { lks_peer_t p; if (lks_peer_get(s, P[k].app, P[k].host, &p)) P[k].p = p; }
        memset(&inflight, 0, sizeof inflight);
        for (int i = 0; i < 300; i++) step(s);
        lks_close(s);
        s = lks_open(&F);
        verify(s);
        lks_close(s);
    }
    if (failures) return 1;
    printf("ok   the store: %ld runs, %ld power cuts, %ld erases; nothing lost, nothing back from the dead\n", runs, cuts, gcs);
    return 0;
}
