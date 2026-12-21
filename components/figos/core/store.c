// The apps' data store: a log of CRC'd records on a ring of 4 KB sectors, with transactions (store.h says what and why).
#include "store.h"

#include <stdlib.h>
#include <string.h>

#include "esp_rom_crc.h"
#include "fig_err.h"

#if __has_include("esp_heap_caps.h")
#include "esp_heap_caps.h"
#define ALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM)
#define FREE(p) heap_caps_free(p)
#else
#define ALLOC(n) calloc(1, (n))
#define FREE(p) free(p)
#endif

#define SEC PART_SECTOR
#define MAGIC 0x52545346u                // "FSTR"
#define FORMAT 1u
#define SHDR 16                          // a sector's header: magic, seq, format, crc
#define RHDR 12                          // a record's: len (u16), type, flags, txn, crc
#define RESERVE 2                        // sectors only garbage collection may take
#define MAX_APPS 64                      // owners: 48 apps (fig_wasm.h FIG_APPS_MAX), the OS's own, removed apps' until a reopen
#define MAX_PEND (FSTORE_TXN_OPS + 1)    // the records of the one transaction not yet committed, while opening
#define GC_MAX_STEPS 16                  // garbage collection inside one commit, at most (~50 ms a step: the frame loop's
                                         // 3 s watchdog); past it FIG_ERR_FULL, and the idle collection catches up
#define CARRY_MAX 8                      // ERASE marks a collected sector can carry over (more: that sector isn't collected)

enum { R_PUT = 1, R_DEL, R_CLEAR, R_COMMIT, R_ERASE };
enum { F_AUTO = 1 };                     // a record that commits itself
enum { S_BLANK = 0, S_USED, S_BAD };     // S_BLANK: its header reads erased (checked whole before use); S_BAD: erase first

typedef struct {
    uint8_t app, klen;
    uint16_t vlen;
    uint16_t rsize;                      // the record on flash, header and padding included
    char key[FSTORE_KEY];
    uint32_t addr;                       // the record
} ent_t;

struct fstore {
    part_t f;
    uint32_t nsec;
    uint8_t *st;                         // per sector: S_*
    uint32_t *sseq;
    uint16_t *fill;                      // where its records end
    int head;                            // the sector records go to (−1: none yet)
    bool sealed;                         // the head takes no more (a torn or failed write)
    uint32_t next_seq, next_txn;
    char apps[MAX_APPS][FSTORE_APP];
    int napps;
    ent_t *ents;
    int nents;
    int16_t *hix;                        // HSIZE slots: an ent's index, −1 empty, −2 deleted (open addressing)
    int htomb;
    uint32_t writes, erases;
    uint8_t buf[SEC];                    // a sector being read, or a record being written
    uint8_t rb[SEC];                     // a record read again (replay, garbage collection, commit)
};

// ----- helpers -----

// CRC-32 (zlib's): the ROM's table-driven one on the board (opening a full store reads megabytes)
static uint32_t crc32(uint32_t crc, const void *buf, size_t n) { return esp_rom_crc32_le(crc, buf, (uint32_t)n); }
static uint32_t pad4(uint32_t n) { return (n + 3) & ~3u; }
static uint32_t rec_size(uint32_t payload) { return RHDR + pad4(payload); }
static bool rd(fstore_t *s, uint32_t a, void *b, size_t n) { return s->f.read(s->f.ctx, a, b, n); }
static bool wr(fstore_t *s, uint32_t a, const void *b, size_t n) { s->writes++; return s->f.write(s->f.ctx, a, b, n); }
static bool er(fstore_t *s, uint32_t sec) { s->erases++; return s->f.erase(s->f.ctx, sec * SEC); }

static int app_ix(fstore_t *s, const char *app, bool make)
{
    for (int i = 0; i < s->napps; i++) if (!strncmp(s->apps[i], app, FSTORE_APP)) return i;
    if (!make || s->napps >= MAX_APPS) return -1;
    strncpy(s->apps[s->napps], app, FSTORE_APP - 1);
    return s->napps++;
}
#define HSIZE (2 * FSTORE_MAX_KEYS)
// the index's room: a commit is checked against FSTORE_MAX_KEYS by its final count, but its ops apply in order, so a
// put before a delete ([PUT new, DEL old] at the limit) passes through one key more for a moment (at most one per op)
#define ENTS_CAP (FSTORE_MAX_KEYS + FSTORE_TXN_OPS)
static uint32_t hkey(int app, const char *key, size_t klen)
{
    uint32_t h = 2166136261u ^ (uint32_t)app;
    for (size_t i = 0; i < klen; i++) h = (h ^ (uint8_t)key[i]) * 16777619u;
    return h;
}
/// The slot holding (app, key), or −1; *free: the first slot it could go in.
static int hfind(fstore_t *s, int app, const char *key, size_t klen, int *free)
{
    uint32_t h = hkey(app, key, klen);
    if (free) *free = -1;
    for (int n = 0; n < HSIZE; n++) {
        int k = (int)((h + (uint32_t)n) & (HSIZE - 1)), e = s->hix[k];
        if (e == -1) { if (free && *free < 0) *free = k; return -1; }
        if (e == -2) { if (free && *free < 0) *free = k; continue; }
        if (s->ents[e].app == app && s->ents[e].klen == klen && !memcmp(s->ents[e].key, key, klen)) return k;
    }
    return -1;
}
static int find(fstore_t *s, int app, const char *key, size_t klen)
{
    int k = hfind(s, app, key, klen, NULL);
    return k < 0 ? -1 : s->hix[k];
}
static void hrebuild(fstore_t *s)
{
    for (int k = 0; k < HSIZE; k++) s->hix[k] = -1;
    s->htomb = 0;
    for (int e = 0; e < s->nents; e++) {
        int fr;
        hfind(s, s->ents[e].app, s->ents[e].key, s->ents[e].klen, &fr);
        s->hix[fr] = (int16_t)e;
    }
}
/// Removes ent e (the last one moves into its place).
static void ent_remove(fstore_t *s, int e)
{
    int k = hfind(s, s->ents[e].app, s->ents[e].key, s->ents[e].klen, NULL);
    if (k >= 0) { s->hix[k] = -2; s->htomb++; }
    int last = --s->nents;
    if (e != last) {
        s->ents[e] = s->ents[last];
        int kl = hfind(s, s->ents[e].app, s->ents[e].key, s->ents[e].klen, NULL);
        if (kl >= 0) s->hix[kl] = (int16_t)e;
    }
    if (s->htomb > FSTORE_MAX_KEYS / 2) hrebuild(s);
}

// a record's payload: PUT/DEL [alen][klen][app][key][value…], CLEAR [alen][0][app], COMMIT [count u16],
// ERASE [sector u32][seq u32]
static void apply(fstore_t *s, uint8_t type, const uint8_t *p, uint32_t len, uint32_t addr)
{
    if (type == R_PUT || type == R_DEL || type == R_CLEAR) {
        if (len < 2 || 2u + p[0] + p[1] > len || p[0] >= FSTORE_APP || p[1] >= FSTORE_KEY) return;
        char app[FSTORE_APP] = { 0 };
        memcpy(app, p + 2, p[0]);
        int a = app_ix(s, app, true);
        if (a < 0) return;
        if (type == R_CLEAR) {
            for (int i = 0; i < s->nents;) { if (s->ents[i].app == a) ent_remove(s, i); else i++; }
            return;
        }
        const char *key = (const char *)p + 2 + p[0];
        int fr, k = hfind(s, a, key, p[1], &fr), e = k < 0 ? -1 : s->hix[k];
        if (type == R_DEL) { if (e >= 0) ent_remove(s, e); return; }
        if (e < 0) {
            if (s->nents >= ENTS_CAP || fr < 0) return;
            e = s->nents++;
            if (s->hix[fr] == -2) s->htomb--;
            s->hix[fr] = (int16_t)e;
        }
        ent_t *n = &s->ents[e];
        n->app = (uint8_t)a; n->klen = p[1]; memcpy(n->key, key, p[1]); n->key[p[1]] = 0;
        n->vlen = (uint16_t)(len - 2 - p[0] - p[1]);
        n->rsize = (uint16_t)rec_size(len);
        n->addr = addr;
    }
}

// ----- opening -----

typedef struct { uint32_t txn, addr; uint8_t type; } pend_t;

/// The records of one sector (in s->buf): calls fn on each valid one; returns where they end, and *torn when a record
/// that isn't valid (a cut) ended them.
static uint32_t scan(fstore_t *s, uint32_t sec, void (*fn)(fstore_t *, uint32_t addr, uint8_t type, uint8_t flags, uint32_t txn,
                     const uint8_t *p, uint32_t len, void *ctx), void *ctx, bool *torn)
{
    uint32_t off = SHDR;
    *torn = false;
    while (off + RHDR <= SEC) {
        const uint8_t *h = s->buf + off;
        static const uint8_t FF[RHDR] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        if (!memcmp(h, FF, RHDR)) break;
        uint32_t len = h[0] | h[1] << 8, txn, crc;
        memcpy(&txn, h + 4, 4); memcpy(&crc, h + 8, 4);
        if (off + rec_size(len) > SEC || crc32(crc32(0, h, 8), h + RHDR, len) != crc) { *torn = true; break; }
        if (fn) fn(s, sec * SEC + off, h[2], h[3], txn, h + RHDR, len, ctx);
        off += rec_size(len);
    }
    return off;
}

// A transaction's records are written together (one writer; garbage collection runs before a commit's records, never
// between them), so at most one transaction is pending at any point of the log: a record of another transaction (or a
// self-committing one) means the pending one was cut short and is dropped. Its COMMIT applies it when the count matches,
// or when the transaction's first sectors were collected: the COMMIT names the sequence of the sector its first record
// went to; collection is oldest sector first and copies every live value of a sector to the head before erasing it, so
// a committed transaction whose first sector is gone has had what's still live of the gone part carried forward, and
// what's left of it starts the oldest sector there is. (A COMMIT of the first format, its count alone: exact only.)
typedef struct {
    pend_t *p; int n; uint32_t txn; bool bad;
    uint32_t first_seq; bool first_at_start;    // the sector the first pending record is in; it starts that sector
    uint32_t cur_seq, oldest_seq;               // the sector being replayed; the oldest one replayed
    uint32_t cur_first;                         // the address of the current sector's first record
    uint8_t *doomed;                            // sectors with a pending ERASE mark (single pass: noticed late → *redo)
    bool redo;
} pends_t;
static void replay(fstore_t *s, uint32_t addr, uint8_t type, uint8_t flags, uint32_t txn, const uint8_t *p, uint32_t len, void *ctx)
{
    pends_t *P = ctx;
    if (txn >= s->next_txn) s->next_txn = txn + 1;
    if (type == R_ERASE) {
        uint32_t sec, seq;
        if (len != 8) return;
        memcpy(&sec, p, 4); memcpy(&seq, p + 4, 4);
        if (sec < s->nsec && s->st[sec] == S_USED && s->sseq[sec] == seq && !P->doomed[sec]) {
            P->doomed[sec] = 1;
            if (seq <= P->cur_seq) P->redo = true;                  // already replayed: replay again without it
        }
        return;
    }
    if (flags & F_AUTO) { P->n = 0; P->bad = false; apply(s, type, p, len, addr); return; }
    if (P->n && P->txn != txn) { P->n = 0; P->bad = false; }        // the one before never committed: garbage
    if (type == R_COMMIT) {
        uint32_t count = len >= 2 ? (uint32_t)(p[0] | p[1] << 8) : 0, first = 0;
        if (len >= 6) memcpy(&first, p + 2, 4);
        bool whole = P->n && (uint32_t)P->n == count;
        bool collected = len >= 6 && P->n && (uint32_t)P->n < count && first < P->first_seq &&
                         P->first_seq == P->oldest_seq && P->first_at_start;
        if (!P->bad && (whole || collected))
            for (int i = 0; i < P->n; i++) {                        // in order (they may be in older sectors: read again)
                uint8_t h[RHDR];
                if (!rd(s, P->p[i].addr, h, RHDR)) continue;
                uint32_t l = h[0] | h[1] << 8;
                if (l <= SEC - SHDR - RHDR && rd(s, P->p[i].addr + RHDR, s->rb, l)) apply(s, h[2], s->rb, l, P->p[i].addr);
            }
        P->n = 0; P->bad = false;
        return;
    }
    if (!P->n) { P->txn = txn; P->bad = false; P->first_seq = P->cur_seq; P->first_at_start = addr == P->cur_first; }
    if (P->n < MAX_PEND) P->p[P->n++] = (pend_t){ txn, addr, type };
    else P->bad = true;
}

static bool sector_blank(fstore_t *s, uint32_t sec)
{
    if (!rd(s, sec * SEC, s->buf, SEC)) return false;
    for (uint32_t i = 0; i < SEC; i++) if (s->buf[i] != 0xff) return false;
    return true;
}

static void (*tick)(void);
void fstore_set_tick(void (*fn)(void)) { tick = fn; }

static void index_reset(fstore_t *s)
{
    s->nents = 0; s->napps = 0;
    for (int k = 0; k < HSIZE; k++) s->hix[k] = -1;
    s->htomb = 0;
}

/// Replays the used sectors oldest first, each read once, noting ERASE marks on the way. A mark still pending (its
/// sector's erase was cut, or failed) names an older sector, which has been replayed by then: that sets *redo, and the
/// caller replays again without the marked sectors (rare: only after a cut or a failed erase; every normal open is one
/// pass). Returns false on a read error.
static bool replay_all(fstore_t *s, const uint32_t *order, int nused, pends_t *P)
{
    P->n = 0; P->bad = false; P->redo = false; P->oldest_seq = 0;
    bool first = true, torn = false;
    s->head = -1; s->sealed = false;
    for (int i = 0; i < nused; i++) {
        uint32_t sec = order[i];
        if (s->st[sec] != S_USED || P->doomed[sec]) continue;
        if (tick && !(i & 63)) tick();
        if (!rd(s, sec * SEC, s->buf, SEC)) return false;
        P->cur_seq = s->sseq[sec];
        P->cur_first = sec * SEC + SHDR;
        if (first) { P->oldest_seq = P->cur_seq; first = false; }
        s->fill[sec] = (uint16_t)scan(s, sec, replay, P, &torn);
        s->head = (int)sec;
        s->sealed = torn;
    }
    return true;
}

fstore_t *fstore_open(const part_t *p)
{
    if (p->size < 8 * SEC) return NULL;
    fstore_t *s = ALLOC(sizeof *s);
    if (!s) return NULL;
    s->f = *p;
    s->nsec = p->size / SEC;
    s->st = ALLOC(s->nsec); s->sseq = ALLOC(s->nsec * 4); s->fill = ALLOC(s->nsec * 2);
    s->ents = ALLOC(sizeof(ent_t) * ENTS_CAP);
    s->hix = ALLOC(sizeof(int16_t) * HSIZE);
    pends_t P = { .p = ALLOC(sizeof(pend_t) * MAX_PEND), .doomed = ALLOC(s->nsec) };
    uint32_t *order = ALLOC(s->nsec * 4);
    if (!s->st || !s->sseq || !s->fill || !s->ents || !s->hix || !P.p || !P.doomed || !order) goto fail;
    index_reset(s);
    s->head = -1; s->next_seq = 1; s->next_txn = 1;
    bool bulk = part_bulk(true);             // (whole sectors into PSRAM: 4 KB a read, not 256 B pieces)

    // the sectors' headers
    int nused = 0;
    for (uint32_t i = 0; i < s->nsec; i++) {
        uint32_t h[4];
        if (tick && !(i & 255)) tick();
        if (!rd(s, i * SEC, h, SHDR)) goto fail;
        if (h[0] == 0xFFFFFFFFu && h[1] == 0xFFFFFFFFu && h[2] == 0xFFFFFFFFu && h[3] == 0xFFFFFFFFu) { s->st[i] = S_BLANK; continue; }
        if (h[0] != MAGIC || h[2] != FORMAT || crc32(0, h, 12) != h[3]) { s->st[i] = S_BAD; continue; }
        s->st[i] = S_USED; s->sseq[i] = h[1];
        if (h[1] >= s->next_seq) s->next_seq = h[1] + 1;
        order[nused++] = i;
    }
    // oldest first
    for (int i = 1; i < nused; i++) {
        uint32_t v = order[i]; int j = i - 1;
        while (j >= 0 && s->sseq[order[j]] > s->sseq[v]) { order[j + 1] = order[j]; j--; }
        order[j + 1] = v;
    }
    // one pass: every used sector read once, replayed and its ERASE marks noted. A pending mark (a sector being erased
    // when the power went) means a second pass without that sector, which is then erased again, never trusted.
    if (!replay_all(s, order, nused, &P)) goto fail;
    for (int pass = 0; P.redo && pass < 4; pass++) {
        index_reset(s);
        if (!replay_all(s, order, nused, &P)) goto fail;
    }
    // (erased now: once its mark is collected, a stale header there would be read again)
    for (uint32_t sec = 0; sec < s->nsec; sec++)
        if (P.doomed[sec] && s->st[sec] == S_USED) s->st[sec] = er(s, sec) ? S_BLANK : S_BAD;
    if (s->head >= 0 && s->st[s->head] != S_USED) s->head = -1;
    if (bulk) part_bulk(false);
    // a sector that isn't ours (another layout's data, a torn header) is erased when it's next taken (new_head): at the
    // first boot after a plain reflash that's most of the partition, ~14 ms a sector
    FREE(P.p); FREE(P.doomed); FREE(order);
    return s;
fail:
    part_bulk(false);
    FREE(P.p); FREE(P.doomed); FREE(order);
    fstore_close(s);
    return NULL;
}

void fstore_close(fstore_t *s)
{
    if (!s) return;
    FREE(s->st); FREE(s->sseq); FREE(s->fill); FREE(s->ents); FREE(s->hix);
    FREE(s);
}

// ----- space -----

static int free_count(const fstore_t *s)
{
    int n = 0;
    for (uint32_t i = 0; i < s->nsec; i++) n += s->st[i] != S_USED;
    return n;
}
static uint32_t head_room(const fstore_t *s) { return s->head < 0 || s->sealed ? 0 : SEC - s->fill[s->head]; }

/// Whether records of these sizes fit: in the head's room, then in fresh sectors, leaving `keep` free sectors.
static bool fits(const fstore_t *s, const uint32_t *sizes, int n, int keep)
{
    uint32_t room = head_room(s);
    int fresh = free_count(s) - keep;
    for (int i = 0; i < n; i++) {
        if (sizes[i] > room) { if (fresh-- <= 0) return false; room = SEC - SHDR; }
        room -= sizes[i];
    }
    return true;
}

/// A fresh head: a free sector, checked blank (erased if not), its header written.
static bool new_head(fstore_t *s)
{
    for (int tries = 0; tries < 4; tries++) {
        int pick = -1;
        uint32_t start = s->head < 0 ? 0 : (uint32_t)s->head + 1;
        for (uint32_t k = 0; k < s->nsec; k++) { uint32_t i = (start + k) % s->nsec; if (s->st[i] != S_USED) { pick = (int)i; break; } }
        if (pick < 0) return false;
        if (!sector_blank(s, (uint32_t)pick) && !er(s, (uint32_t)pick)) { s->st[pick] = S_BAD; continue; }
        uint32_t h[4] = { MAGIC, s->next_seq, FORMAT, 0 };
        h[3] = crc32(0, h, 12);
        s->st[pick] = S_USED; s->sseq[pick] = s->next_seq++; s->fill[pick] = SHDR;
        s->head = pick; s->sealed = false;
        if (wr(s, (uint32_t)pick * SEC, h, SHDR)) return true;
        s->sealed = true;                   // a header that didn't go down: the sector is garbage now
    }
    return false;
}

/// Appends one record (payload in two parts: a prefix and the value) to the head; its address, or 0 on failure.
static uint32_t append(fstore_t *s, uint8_t type, uint8_t flags, uint32_t txn, const uint8_t *pre, uint32_t plen,
                       const void *val, uint32_t vlen)
{
    uint32_t len = plen + vlen, size = rec_size(len);
    if (size > SEC - SHDR) return 0;
    if (head_room(s) < size && !new_head(s)) return 0;
    uint32_t at = (uint32_t)s->head * SEC + s->fill[s->head];
    uint8_t *h = s->buf;
    h[0] = (uint8_t)len; h[1] = (uint8_t)(len >> 8); h[2] = type; h[3] = flags;
    memcpy(h + 4, &txn, 4);
    memcpy(h + RHDR, pre, plen);
    if (vlen) memcpy(h + RHDR + plen, val, vlen);
    uint32_t crc = crc32(crc32(0, h, 8), h + RHDR, len);
    memcpy(h + 8, &crc, 4);
    memset(h + RHDR + len, 0xff, pad4(len) - len);
    s->fill[s->head] += (uint16_t)size;      // taken whatever happens: a failed write is never written over
    // the header first (a cut leaves a record whose CRC fails), then the rest
    if (!wr(s, at, h, RHDR) || !wr(s, at + RHDR, h + RHDR, pad4(len))) { s->sealed = true; return 0; }
    return at;
}

typedef struct { uint32_t m[CARRY_MAX][2]; int n; bool over; } carry_t;
static void carry_marks(fstore_t *s, uint32_t addr, uint8_t type, uint8_t flags, uint32_t txn, const uint8_t *p, uint32_t len, void *ctx)
{
    carry_t *K = ctx;
    if (type != R_ERASE || len != 8) return;
    uint32_t sec, seq;
    memcpy(&sec, p, 4); memcpy(&seq, p + 4, 4);
    // still pending: its sector not erased since (an erase that failed: S_BAD, its sequence kept); a sector taken again
    // has a new sequence
    if (sec >= s->nsec || s->st[sec] == S_BLANK || s->sseq[sec] != seq) return;
    if (K->n >= CARRY_MAX) { K->over = true; return; }
    K->m[K->n][0] = sec; K->m[K->n][1] = seq; K->n++;
}

/// One step of garbage collection: the oldest sector's live records copied to the head, an ERASE mark, the erase.
/// True when a sector was freed.
static bool gc_step(fstore_t *s)
{
    int victim = -1;
    for (uint32_t i = 0; i < s->nsec; i++)
        if (s->st[i] == S_USED && (int)i != s->head && (victim < 0 || s->sseq[i] < s->sseq[victim])) victim = (int)i;
    if (victim < 0) {
        // only the head is used: if it's sealed or full, let it go once nothing in it is live
        return false;
    }
    uint32_t lo = (uint32_t)victim * SEC, hi = lo + SEC;
    uint8_t *rb = s->rb;
    for (int i = 0; i < s->nents; i++) {
        ent_t *e = &s->ents[i];
        if (e->addr < lo || e->addr >= hi) continue;
        uint8_t h[RHDR];
        if (!rd(s, e->addr, h, RHDR)) return false;
        uint32_t len = h[0] | h[1] << 8;
        if (len > SEC - SHDR - RHDR || !rd(s, e->addr + RHDR, rb, len)) return false;
        uint32_t at = append(s, R_PUT, F_AUTO, 0, rb, len, NULL, 0);
        if (!at) return false;
        e->addr = at;
    }
    // ERASE marks in the victim for sectors whose erase never finished (still used under that sequence): carried over,
    // so a stale sector is never read once its mark is collected
    carry_t K = { .n = 0 };
    bool torn;
    if (!rd(s, (uint32_t)victim * SEC, s->buf, SEC)) return false;
    scan(s, (uint32_t)victim, carry_marks, &K, &torn);
    if (K.over) return false;              // more pending marks than it can carry: the sector stays (never one dropped)
    for (int k = 0; k < K.n; k++) {
        uint8_t m2[8];
        memcpy(m2, &K.m[k][0], 4); memcpy(m2 + 4, &K.m[k][1], 4);
        if (!append(s, R_ERASE, F_AUTO, 0, m2, 8, NULL, 0)) return false;
    }
    uint8_t mark[8];
    uint32_t sq = s->sseq[victim];
    memcpy(mark, &victim, 4); memcpy(mark + 4, &sq, 4);
    if (!append(s, R_ERASE, F_AUTO, 0, mark, 8, NULL, 0)) return false;
    for (int tries = 0; tries < 3; tries++) if (er(s, (uint32_t)victim)) { s->st[victim] = S_BLANK; return true; }
    s->st[victim] = S_BAD;                 // its mark stays in the log: the next open erases it again
    return false;
}

// ----- the API -----

static bool name_ok(const char *k, size_t max) { size_t n = k ? strlen(k) : 0; return n > 0 && n < max; }

int fstore_get(fstore_t *s, const char *app, const char *key, void *buf, int cap)
{
    if (!s || !name_ok(app, FSTORE_APP) || !name_ok(key, FSTORE_KEY)) return FIG_ERR_ARG;
    int a = app_ix(s, app, false);
    int e = a < 0 ? -1 : find(s, a, key, strlen(key));
    if (e < 0) return FIG_ERR_NOT_FOUND;
    ent_t *n = &s->ents[e];
    uint32_t vat = n->addr + RHDR + 2 + strlen(s->apps[a]) + n->klen;
    int k = cap < n->vlen ? cap : n->vlen;
    if (k > 0 && !rd(s, vat, buf, (size_t)k)) return FIG_ERR_IO;
    return n->vlen;
}

uint32_t fstore_used(const fstore_t *s, const char *app)
{
    if (!s) return 0;
    uint32_t n = 0;
    for (int a = 0; a < s->napps; a++) {
        if (app && strncmp(s->apps[a], app, FSTORE_APP)) continue;
        for (int i = 0; i < s->nents; i++) if (s->ents[i].app == a) n += s->ents[i].rsize;
    }
    return n;
}

uint32_t fstore_room(const fstore_t *s)
{
    if (!s) return 0;
    int fr = free_count(s) - RESERVE;
    uint32_t live = 0, usedSecs = 0;
    for (uint32_t i = 0; i < s->nsec; i++) if (s->st[i] == S_USED) usedSecs++;
    for (int i = 0; i < s->nents; i++) live += s->ents[i].rsize;
    uint32_t total = (fr > 0 ? (uint32_t)fr : 0) * (SEC - SHDR) + usedSecs * (SEC - SHDR);
    return total > live ? total - live : 0;
}

/// Applies one op of a commit to the index, from the op itself (its records are on flash at addr).
static void apply_op(fstore_t *s, int a, const fstore_op_t *o, uint32_t addr, uint32_t size)
{
    if (o->kind == FSTORE_CLEAR) {
        for (int i = 0; i < s->nents;) { if (s->ents[i].app == a) ent_remove(s, i); else i++; }
        return;
    }
    size_t klen = strlen(o->key);
    int fr, k = hfind(s, a, o->key, klen, &fr), e = k < 0 ? -1 : s->hix[k];
    if (o->kind == FSTORE_DEL) { if (e >= 0) ent_remove(s, e); return; }
    if (e < 0) {
        if (s->nents >= ENTS_CAP || fr < 0) return;              // (counted before: can't happen)
        e = s->nents++;
        if (s->hix[fr] == -2) s->htomb--;
        s->hix[fr] = (int16_t)e;
    }
    ent_t *n = &s->ents[e];
    n->app = (uint8_t)a; n->klen = (uint8_t)klen; memcpy(n->key, o->key, klen); n->key[klen] = 0;
    n->vlen = (uint16_t)o->len;
    n->rsize = (uint16_t)size;
    n->addr = addr;
}

/// What the app holds after the ops, in order: its bytes on flash (records) and its keys. A key's last op decides it;
/// a CLEAR drops everything before it.
static void after_ops(fstore_t *s, int a, size_t alen, const fstore_op_t *ops, int n, int64_t *bytes, int *keys)
{
    int lastClear = -1;
    for (int i = 0; i < n; i++) if (ops[i].kind == FSTORE_CLEAR) lastClear = i;
    int64_t b = 0; int k = 0;
    if (lastClear < 0 && a >= 0)
        for (int i = 0; i < s->nents; i++) if (s->ents[i].app == a) { b += s->ents[i].rsize; k++; }
    for (int i = lastClear + 1; i < n; i++) {
        bool later = false;                                  // a later op on the same key decides it
        for (int j = i + 1; j < n && !later; j++) later = !strcmp(ops[j].key, ops[i].key);
        if (later) continue;
        int e = lastClear < 0 && a >= 0 ? find(s, a, ops[i].key, strlen(ops[i].key)) : -1;
        if (e >= 0) { b -= s->ents[e].rsize; k--; }          // what it held before
        if (ops[i].kind == FSTORE_PUT) { b += rec_size(2 + alen + strlen(ops[i].key) + ops[i].len); k++; }
    }
    *bytes = b; *keys = k;
}

int fstore_commit(fstore_t *s, const char *app, uint32_t quota, const fstore_op_t *ops, int n)
{
    if (!s) return FIG_ERR_IO;
    if (!name_ok(app, FSTORE_APP) || n < 1 || n > FSTORE_TXN_OPS) return FIG_ERR_ARG;
    size_t alen = strlen(app);
    uint32_t sizes[FSTORE_TXN_OPS + 1], bytes = 0;
    for (int i = 0; i < n; i++) {
        const fstore_op_t *o = &ops[i];
        if (o->kind == FSTORE_CLEAR) { sizes[i] = rec_size(2 + alen); continue; }
        if (!name_ok(o->key, FSTORE_KEY) || (o->kind != FSTORE_PUT && o->kind != FSTORE_DEL)) return FIG_ERR_ARG;
        if (o->kind == FSTORE_PUT && (o->len > FSTORE_VALUE_MAX || (o->len && !o->value))) return FIG_ERR_ARG;
        sizes[i] = rec_size(2 + alen + strlen(o->key) + (o->kind == FSTORE_PUT ? o->len : 0));
        bytes += o->kind == FSTORE_PUT ? o->len : 0;
    }
    if (bytes > FSTORE_TXN_BYTES) return FIG_ERR_ARG;
    int a = app_ix(s, app, false);
    // the app's bytes and keys after the transaction (old values replaced or deleted, a clear)
    int64_t used; int keys;
    after_ops(s, a, alen, ops, n, &used, &keys);
    int before = 0;
    if (a >= 0) for (int i = 0; i < s->nents; i++) before += s->ents[i].app == a;
    if (quota && (used > (int64_t)quota || keys > FSTORE_APP_KEYS)) return FIG_ERR_QUOTA;
    if (s->nents - before + keys > FSTORE_MAX_KEYS || (a < 0 && s->napps >= MAX_APPS)) return FIG_ERR_FULL;
    int nrec = n;
    if (n > 1) sizes[nrec++] = rec_size(6);           // its COMMIT
    // room, before anything is written: collect garbage until it fits (the reserve kept for collecting), a bounded
    // number of steps (the watchdog); past them FULL, nothing written
    uint32_t need = 0;
    for (int i = 0; i < nrec; i++) need += sizes[i];
    if (need > fstore_room(s)) return FIG_ERR_FULL;
    for (int steps = 0; !fits(s, sizes, nrec, RESERVE); steps++)
        if (steps >= GC_MAX_STEPS || !gc_step(s)) return FIG_ERR_FULL;

    if (a < 0 && (a = app_ix(s, app, true)) < 0) return FIG_ERR_FULL;
    uint32_t txn = s->next_txn++;
    uint8_t flags = n == 1 ? F_AUTO : 0;
    uint32_t addrs[FSTORE_TXN_OPS];
    for (int i = 0; i < n; i++) {
        const fstore_op_t *o = &ops[i];
        uint8_t pre[2 + FSTORE_APP + FSTORE_KEY];
        size_t klen = o->kind == FSTORE_CLEAR ? 0 : strlen(o->key);
        pre[0] = (uint8_t)alen; pre[1] = (uint8_t)klen;
        memcpy(pre + 2, app, alen); memcpy(pre + 2 + alen, o->key ? o->key : "", klen);
        uint8_t type = o->kind == FSTORE_PUT ? R_PUT : o->kind == FSTORE_DEL ? R_DEL : R_CLEAR;
        addrs[i] = append(s, type, flags, txn, pre, 2 + alen + klen, o->kind == FSTORE_PUT ? o->value : NULL,
                          o->kind == FSTORE_PUT ? o->len : 0);
        if (!addrs[i]) return FIG_ERR_IO;               // nothing applied: without its COMMIT the rest is garbage
    }
    if (n > 1) {
        // the count, and the sequence of the sector its first record is in (see replay: a collected first part)
        uint32_t first = s->sseq[addrs[0] / SEC];
        uint8_t c[6] = { (uint8_t)n, 0 };
        memcpy(c + 2, &first, 4);
        if (!append(s, R_COMMIT, 0, txn, c, 6, NULL, 0)) return FIG_ERR_IO;
    }
    // durable now: the index follows, from the ops themselves
    for (int i = 0; i < n; i++) apply_op(s, a, &ops[i], addrs[i], sizes[i]);
    return FIG_OK;
}

int fstore_keys(fstore_t *s, const char *app, const char *prefix, void (*each)(const char *key, uint32_t len, void *ctx), void *ctx)
{
    if (!s || !app) return 0;
    int a = app_ix(s, app, false), n = 0;
    if (a < 0) return 0;
    size_t pl = prefix ? strlen(prefix) : 0;
    for (int i = 0; i < s->nents; i++) {
        if (s->ents[i].app != a || (pl && strncmp(s->ents[i].key, prefix, pl))) continue;
        if (each) each(s->ents[i].key, s->ents[i].vlen, ctx);
        n++;
    }
    return n;
}

void fstore_stats(const fstore_t *s, int *used, int *fr, int *keys, uint32_t *writes, uint32_t *erases)
{
    int u = 0;
    for (uint32_t i = 0; i < s->nsec; i++) u += s->st[i] == S_USED;
    if (used) *used = u;
    if (fr) *fr = (int)s->nsec - u;
    if (keys) *keys = s->nents;
    if (writes) *writes = s->writes;
    if (erases) *erases = s->erases;
}

bool fstore_gc_idle(fstore_t *s, int want_free)
{
    if (!s || free_count(s) >= want_free) return false;
    return gc_step(s);
}
