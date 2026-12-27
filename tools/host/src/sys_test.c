// `figos-host sys-test` (make test): the foundation's pure parts (design/os/foundation.md) — the recovery policy (streak,
// quarantine, safe mode), the system record's copies through torn writes, the store's transactions through a power cut
// at every byte, its quotas, full disk and garbage collection, and the log ring's redaction.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include "fig_err.h"
#include "gfx.h"
#include "logring.h"
#include "part.h"
#include "recovery.h"
#include "recstore.h"
#include "store.h"
#include "text.h"

static int fails, checks;
// the board's flash reads (flashbench's `read` rows, 2026-10-25), for the open-time estimate
#define STO_US_SMALL 20.0
#define STO_US_4K 160.0
#define STO_US_SCAN 120.0
#include "figos.h"
int fig__pill_shape_check(const fig_pill_t *p, float value);
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ----- a flash in memory that can lose power after N more bytes written (or N erases) -----

typedef struct { uint8_t *img; uint32_t size; long cut; bool dead; } mem_t;
static bool m_read(void *c, uint32_t a, void *b, size_t n) { mem_t *m = c; if (a + n > m->size) return false; memcpy(b, m->img + a, n); return true; }
static bool m_write(void *c, uint32_t a, const void *b, size_t n)
{
    mem_t *m = c;
    if (a + n > m->size || m->dead) return false;
    for (size_t k = 0; k < n; k++) {
        if (m->cut == 0) { m->dead = true; return false; }
        if (m->cut > 0) m->cut--;
        m->img[a + k] &= ((const uint8_t *)b)[k];
    }
    return true;
}
static bool m_erase(void *c, uint32_t a)
{
    mem_t *m = c;
    if (m->dead || a % PART_SECTOR) return false;
    if (m->cut == 0) {                     // a cut in the middle of an erase: half of it erased
        memset(m->img + a, 0xff, PART_SECTOR / 2);
        m->dead = true;
        return false;
    }
    if (m->cut > 0) m->cut--;
    memset(m->img + a, 0xff, PART_SECTOR);
    return true;
}
static part_t mem_part(mem_t *m) { return (part_t){ .read = m_read, .write = m_write, .erase = m_erase, .ctx = m, .size = m->size }; }
static mem_t mem_new(uint32_t size) { mem_t m = { malloc(size), size, -1, false }; memset(m.img, 0xff, size); return m; }

// ----- the recovery policy -----

static void test_policy(void)
{
    fig_sysrec_t r = { .version = 1 };
    const char *q;
    // a crash loop in one app: quarantined at its 2nd fault, never safe mode for it
    CHECK(!recovery_policy_boot(&r, true, "notes", &q) && !q[0], "1st crash");
    CHECK(!recovery_policy_boot(&r, true, "notes", &q) && !strcmp(q, "notes"), "2nd crash quarantines (got '%s')", q);
    CHECK(recovery_quarantined_in(&r, "notes"), "notes is in the record");
    // healthy uptime clears the streak, not quarantine
    CHECK(recovery_policy_healthy(&r) && r.streak == 0, "healthy clears");
    CHECK(recovery_quarantined_in(&r, "notes"), "quarantine survives healthy");
    // a crash loop with no app to blame: safe mode by the 5th boot (streak 4 after the 4th crash)
    fig_sysrec_t s = { .version = 1 };
    int boots = 0;
    bool safe = false;
    for (boots = 1; boots <= 6 && !safe; boots++) safe = recovery_policy_boot(&s, boots > 1, "", &q);   // boot 1 normal, then crashes
    CHECK(safe && boots - 1 <= 5, "a system crash loop is safe mode within 5 boots (boot %d)", boots - 1);
    // alternating apps: each quarantined at its own second fault, and safe mode still comes
    fig_sysrec_t t = { .version = 1 };
    recovery_policy_boot(&t, true, "a", &q); recovery_policy_boot(&t, true, "b", &q); CHECK(!q[0], "a then b: no quarantine yet");
    recovery_policy_boot(&t, true, "a", &q);
    CHECK(!strcmp(q, "a"), "a's second fault: quarantined");
    CHECK(recovery_policy_boot(&t, true, "b", &q) && !strcmp(q, "b"), "4 faults: safe mode, b quarantined");
    // an app's history is its own: a fault in the system between two of its own doesn't save it
    fig_sysrec_t u = { .version = 1 };
    recovery_policy_boot(&u, true, "x", &q); recovery_policy_boot(&u, true, "", &q); recovery_policy_boot(&u, true, "x", &q);
    CHECK(!strcmp(q, "x"), "x, system, x: quarantined (got '%s')", q);
    // an app that crashes after 60 s every boot (the streak cleared each time) is quarantined all the same
    fig_sysrec_t w = { .version = 1 };
    recovery_policy_boot(&w, true, "late", &q);
    CHECK(!q[0] && recovery_app_faults(&w, "late") == 1, "late: one fault");
    recovery_policy_healthy(&w);                          // 60 s up: the streak goes, its history stays
    CHECK(w.streak == 0 && recovery_app_faults(&w, "late") == 1, "60 s healthy keeps the app's history");
    recovery_policy_boot(&w, true, "late", &q);
    CHECK(!strcmp(q, "late") && recovery_quarantined_in(&w, "late"), "crashing after a minute, twice: quarantined (got '%s')", q);
    // an hour up clears the apps' history: a crash a day isn't a crash loop
    fig_sysrec_t y = { .version = 1 };
    recovery_policy_boot(&y, true, "rare", &q);
    recovery_policy_healthy(&y); recovery_policy_apps_healthy(&y);
    recovery_policy_boot(&y, true, "rare", &q);
    CHECK(!q[0] && recovery_app_faults(&y, "rare") == 1, "an hour between two faults: not quarantined");
    // more apps than history slots: the one with the fewest faults gives way, none overflows
    fig_sysrec_t z = { .version = 1 };
    char id[16];
    for (int i = 0; i < 20; i++) { snprintf(id, sizeof id, "app%d", i); recovery_policy_boot(&z, true, id, &q); }
    CHECK(recovery_app_faults(&z, "app19") == 1, "a full history takes a new app");
    // asked for by hand: once
    fig_sysrec_t v = { .version = 1, .safe_next = 1 };
    CHECK(recovery_policy_boot(&v, false, "", &q) && !recovery_policy_boot(&v, false, "", &q), "safe by hand: one boot");
    // the keys Reset app data keeps
    CHECK(recovery_system_key("ssid") && recovery_system_key("pass") && !recovery_system_key("nts.list") && !recovery_system_key("t48.best"), "system keys");
    CHECK(recovery_reset_steps(FIG_RESET_FACTORY) == 5 && recovery_reset_steps(FIG_RESET_NETWORK) == 1, "reset steps");
}

// ----- the system record -----

static void test_recstore(void)
{
    mem_t m = mem_new(2 * PART_SECTOR);
    part_t p = mem_part(&m);
    recstore_t r = { 0 };
    CHECK(rec_open(&r, &p) && rec_read(&r, NULL, 0) < 0, "empty");
    char buf[300];
    for (int i = 0; i < 100; i++) {                       // many writes: both sectors in turn
        snprintf(buf, sizeof buf, "copy %d", i);
        CHECK(rec_write(&r, buf, 200), "write %d", i);
    }
    recstore_t r2 = { 0 };
    rec_open(&r2, &p);
    char out[300] = "";
    CHECK(rec_read(&r2, out, sizeof out) == 200 && !strcmp(out, "copy 99"), "reopened: the newest (%s)", out);
    // a cut at every byte of the next write: the old copy or the new one, never neither
    uint8_t *saved = malloc(m.size);
    memcpy(saved, m.img, m.size);
    int bad = 0;
    for (long cut = 0; cut < 260; cut++) {
        memcpy(m.img, saved, m.size); m.cut = -1; m.dead = false;
        recstore_t a = { 0 };
        rec_open(&a, &p);
        m.cut = cut;
        rec_write(&a, "the new one", 200);
        m.cut = -1; m.dead = false;
        recstore_t b = { 0 };
        rec_open(&b, &p);
        char o[300] = "";
        int n = rec_read(&b, o, sizeof o);
        if (n != 200 || (strcmp(o, "copy 99") && strcmp(o, "the new one"))) bad++;
        // and it can still be written after
        if (!rec_write(&b, "after", 6)) bad++;
        recstore_t c = { 0 };
        rec_open(&c, &p);
        if (rec_read(&c, o, sizeof o) != 6 || strcmp(o, "after")) bad++;
    }
    CHECK(!bad, "torn writes: %d bad outcomes", bad);
    free(saved); free(m.img);
}

// ----- the store -----

static int get_int(fstore_t *s, const char *app, const char *key)
{
    int v = -1;
    return fstore_get(s, app, key, &v, sizeof v) == (int)sizeof v ? v : -1;
}

static int commit_ints(fstore_t *s, const char *app, const char *const *keys, const int *vals, int n)
{
    fstore_op_t ops[FSTORE_TXN_OPS];
    for (int i = 0; i < n; i++) ops[i] = (fstore_op_t){ FSTORE_PUT, keys[i], &vals[i], sizeof vals[i] };
    return fstore_commit(s, app, 0, ops, n);
}

static void test_store_basic(void)
{
    mem_t m = mem_new(32 * PART_SECTOR);
    part_t p = mem_part(&m);
    fstore_t *s = fstore_open(&p);
    CHECK(s, "open");
    const char *k[] = { "a", "b", "c" };
    int v1[] = { 1, 2, 3 };
    CHECK(commit_ints(s, "app", k, v1, 3) == FIG_OK, "commit");
    CHECK(get_int(s, "app", "b") == 2, "get");
    CHECK(fstore_get(s, "other", "b", NULL, 0) == FIG_ERR_NOT_FOUND, "apps don't see each other's keys");
    fstore_op_t del = { FSTORE_DEL, "a", NULL, 0 };
    CHECK(fstore_commit(s, "app", 0, &del, 1) == FIG_OK && fstore_get(s, "app", "a", NULL, 0) == FIG_ERR_NOT_FOUND, "delete");
    fstore_close(s);
    s = fstore_open(&p);
    CHECK(get_int(s, "app", "c") == 3 && fstore_get(s, "app", "a", NULL, 0) == FIG_ERR_NOT_FOUND, "reopen keeps it");
    // quota: refused before anything is written
    static uint8_t big[3000];
    fstore_op_t put = { FSTORE_PUT, "big", big, sizeof big };
    uint32_t before = fstore_used(s, "app");
    CHECK(fstore_commit(s, "app", 2000, &put, 1) == FIG_ERR_QUOTA && fstore_used(s, "app") == before, "quota");
    // clear
    fstore_op_t clr = { FSTORE_CLEAR, NULL, NULL, 0 };
    CHECK(fstore_commit(s, "app", 0, &clr, 1) == FIG_OK && fstore_keys(s, "app", NULL, NULL, NULL) == 0, "clear");
    // garbage collection: overwrite a key many times more than the store holds
    int writes = 0;
    for (int i = 0; i < 2000; i++) {
        int v = i;
        fstore_op_t o = { FSTORE_PUT, "counter", &v, sizeof v };
        if (fstore_commit(s, "gc", 0, &o, 1) == FIG_OK) writes++;
        static uint8_t pad[1500];
        fstore_op_t o2 = { FSTORE_PUT, "blob", pad, sizeof pad };
        fstore_commit(s, "gc", 0, &o2, 1);
    }
    CHECK(writes == 2000 && get_int(s, "gc", "counter") == 1999, "2000 overwrites with garbage collection (%d)", writes);
    fstore_close(s);
    s = fstore_open(&p);
    CHECK(get_int(s, "gc", "counter") == 1999 && get_int(s, "app", "c") == -1, "after collection and reopen");
    // full disk: refused, nothing written, earlier data intact
    int fulls = 0, i;
    for (i = 0; i < 200; i++) {
        char key[16]; snprintf(key, sizeof key, "k%d", i);
        static uint8_t v[3000];
        fstore_op_t o = { FSTORE_PUT, key, v, sizeof v };
        if (fstore_commit(s, "fill", 0, &o, 1) == FIG_ERR_FULL) { fulls++; break; }
    }
    CHECK(fulls == 1, "the disk fills up (after %d values)", i);
    uint32_t used = fstore_used(s, NULL);
    const char *k2[] = { "x", "y" };
    int v2[] = { 7, 8 };
    int e = commit_ints(s, "app", k2, v2, 2);
    CHECK(e == FIG_OK || (e == FIG_ERR_FULL && fstore_used(s, NULL) == used && get_int(s, "app", "x") == -1), "full: all or nothing (%d)", e);
    CHECK(get_int(s, "gc", "counter") == 1999, "full disk keeps committed data");
    fstore_close(s);
    s = fstore_open(&p);
    CHECK(get_int(s, "gc", "counter") == 1999, "and after reopening");
    fstore_close(s);
    free(m.img);
}

/// A cut at every byte (and every erase) of a transaction, with garbage collection forced along the way: after
/// reopening, the old state or the new one, whole.
static void test_store_cuts(void)
{
    mem_t m = mem_new(12 * PART_SECTOR);
    part_t p = mem_part(&m);
    fstore_t *s = fstore_open(&p);
    const char *k[] = { "a", "b", "c", "d" };
    int old[] = { 10, 20, 30, 40 }, nu[] = { 11, 21, 31, 41 };
    commit_ints(s, "app", k, old, 4);
    // full of garbage: values that fill a sector each (the head left with less room than the commit needs), until
    // only the reserve is free, so the commit collects the oldest sector (the old values, copied) first
    static uint8_t pad[FSTORE_VALUE_MAX];
    for (int fr = 99; fr > 2;) {
        fstore_op_t o = { FSTORE_PUT, "pad", pad, sizeof pad };
        fstore_commit(s, "other", 0, &o, 1);
        fstore_stats(s, NULL, &fr, NULL, NULL, NULL);
    }
    uint32_t e0; fstore_stats(s, NULL, NULL, NULL, NULL, &e0);
    fstore_close(s);
    uint8_t *saved = malloc(m.size);
    memcpy(saved, m.img, m.size);
    int bad = 0, mixed = 0, lostAck = 0, cuts = 0, gcSeen = 0;
    for (long cut = 0; cut < 40000; cut++) {
        memcpy(m.img, saved, m.size); m.cut = -1; m.dead = false;
        fstore_t *a = fstore_open(&p);
        if (!a) { bad++; continue; }
        m.cut = cut;
        uint32_t ea, eb; fstore_stats(a, NULL, NULL, NULL, NULL, &ea);
        int r = commit_ints(a, "app", k, nu, 4);
        fstore_stats(a, NULL, NULL, NULL, NULL, &eb);
        if (cut == 39999 || (r == FIG_OK && eb == ea)) gcSeen += 0; else if (eb > ea) gcSeen = 1;
        bool finished = m.cut != 0 && !m.dead;
        fstore_close(a);
        m.cut = -1; m.dead = false;
        fstore_t *b = fstore_open(&p);
        if (!b) { bad++; continue; }
        int n_old = 0, n_new = 0;
        for (int i = 0; i < 4; i++) { int v = get_int(b, "app", k[i]); n_old += v == old[i]; n_new += v == nu[i]; }
        if (get_int(b, "other", "pad") < 0 && fstore_get(b, "other", "pad", NULL, 0) != (int)sizeof pad) bad++;   // the bystander
        if (!(n_old == 4 || n_new == 4)) mixed++;
        if (r == FIG_OK && n_new != 4) lostAck++;               // acknowledged: must survive
        // still writable after the cut
        int one = 5;
        fstore_op_t o = { FSTORE_PUT, "after", &one, sizeof one };
        if (fstore_commit(b, "app", 0, &o, 1) != FIG_OK || get_int(b, "app", "after") != 5) bad++;
        fstore_close(b);
        cuts++;
        if (finished) break;                                    // past the last byte: every cut point tried
    }
    CHECK(!mixed && !lostAck && !bad, "%d cut points: %d mixed, %d acknowledged commits lost, %d other failures", cuts, mixed, lostAck, bad);
    printf("store: a cut at each of %d points of a 4-key commit (with garbage collection): old or new state every time\n", cuts);
    CHECK(gcSeen && cuts > 150, "the cuts reached garbage collection's erases and copies (%d)", cuts);
    free(saved); free(m.img);
}

/// Transactions cut short pile up in the log: later commits must still count (the case: 20 aborted
/// 16-change commits, then a 2-key commit and a reopen).
static void test_store_aborted(void)
{
    mem_t m = mem_new(64 * PART_SECTOR);
    part_t p = mem_part(&m);
    static const char *K16[16] = { "k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9", "ka", "kb", "kc", "kd", "ke", "kf" };
    int v16[16] = { 0 };
    for (int r = 0; r < 20; r++) {
        fstore_t *s = fstore_open(&p);
        m.cut = 300;                                   // part of the records, never the COMMIT
        commit_ints(s, "app", K16, v16, 16);
        m.cut = -1; m.dead = false;
        fstore_close(s);
    }
    fstore_t *s = fstore_open(&p);
    const char *k[] = { "x", "y" };
    int v[] = { 7, 8 };
    CHECK(commit_ints(s, "app", k, v, 2) == FIG_OK, "commit after aborted ones");
    fstore_close(s);
    s = fstore_open(&p);
    CHECK(get_int(s, "app", "x") == 7 && get_int(s, "app", "y") == 8, "a commit after 20 aborted ones survives a reopen");
    CHECK(fstore_get(s, "app", "k0", NULL, 0) == FIG_ERR_NOT_FOUND, "the aborted ones never count");
    // many keys (the index's hash): 1,000 keys, half deleted, reopened
    for (int i = 0; i < 1000; i += 10) {
        fstore_op_t ops[10]; char keys[10][16]; int vals[10];
        for (int j = 0; j < 10; j++) { snprintf(keys[j], 16, "n%d", i + j); vals[j] = i + j; ops[j] = (fstore_op_t){ FSTORE_PUT, keys[j], &vals[j], 4 }; }
        fstore_commit(s, "many", 0, ops, 10);
    }
    for (int i = 0; i < 1000; i += 2) { char key[16]; snprintf(key, 16, "n%d", i); fstore_op_t o = { FSTORE_DEL, key, NULL, 0 }; fstore_commit(s, "many", 0, &o, 1); }
    fstore_close(s);
    s = fstore_open(&p);
    int ok = 0;
    for (int i = 0; i < 1000; i++) { char key[16]; snprintf(key, 16, "n%d", i); int g = get_int(s, "many", key); ok += (i % 2) ? g == i : g == -1; }
    CHECK(ok == 1000 && fstore_keys(s, "many", NULL, NULL, NULL) == 500, "1,000 keys, half deleted, after a reopen (%d right)", ok);
    fstore_close(s);
    free(m.img);
}

/// A model of one app's keys: what the store must hold, value bytes from (key, version).
#define MK 48
typedef struct { int ver[MK]; int len[MK]; } model_t;
static void mval(uint8_t *b, int key, int ver, int len) { for (int i = 0; i < len; i++) b[i] = (uint8_t)(key * 31 + ver * 7 + i); }
static int model_check(fstore_t *s, const model_t *M, const char *app)
{
    static uint8_t got[FSTORE_VALUE_MAX], want[FSTORE_VALUE_MAX];
    int bad = 0;
    for (int k = 0; k < MK; k++) {
        char key[16]; snprintf(key, sizeof key, "k%d", k);
        int n = fstore_get(s, app, key, got, sizeof got);
        if (M->ver[k] < 0) { bad += n != FIG_ERR_NOT_FOUND; continue; }
        mval(want, k, M->ver[k], M->len[k]);
        bad += n != M->len[k] || memcmp(got, want, (size_t)M->len[k]);
    }
    return bad;
}
/// A transaction of `nops` puts of `len` bytes each, keys from k0 (a 16 × 1,000 B one spans four sectors and more).
static int big_txn(fstore_t *s, model_t *M, int first, int nops, int len, int ver, bool apply)
{
    static uint8_t vals[FSTORE_TXN_OPS][FSTORE_VALUE_MAX];
    static char keys[FSTORE_TXN_OPS][16];
    fstore_op_t ops[FSTORE_TXN_OPS];
    for (int i = 0; i < nops; i++) {
        int k = (first + i) % MK;
        snprintf(keys[i], 16, "k%d", k);
        mval(vals[i], k, ver, len);
        ops[i] = (fstore_op_t){ FSTORE_PUT, keys[i], vals[i], (uint32_t)len };
    }
    int r = fstore_commit(s, "t", 0, ops, nops);
    if (r == FIG_OK && apply) for (int i = 0; i < nops; i++) { int k = (first + i) % MK; M->ver[k] = ver; M->len[k] = len; }
    return r;
}

/// Committed transactions spanning sectors, then garbage collection of each sector in turn,
/// reopened after every step: nothing lost, nothing mixed.
static void test_store_txn_gc(void)
{
    mem_t m = mem_new(40 * PART_SECTOR);
    part_t p = mem_part(&m);
    fstore_t *s = fstore_open(&p);
    model_t M;
    for (int k = 0; k < MK; k++) M.ver[k] = -1;
    int bad = 0, steps = 0, reopen = 0, ver = 1;
    // five big transactions (16 × 1,000 B: five sectors each) and some singles between them
    for (int t = 0; t < 5; t++) {
        bad += big_txn(s, &M, t * 7, 16, 1000, ver++, true) != FIG_OK;
        bad += big_txn(s, &M, 40 + t, 1, 300, ver++, true) != FIG_OK;
    }
    bad += model_check(s, &M, "t");
    fstore_close(s); s = fstore_open(&p); reopen++;
    bad += model_check(s, &M, "t");
    // collect every sector in turn (oldest first), reopening after each step; then again after more big commits
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 40; i++) {
            if (!fstore_gc_idle(s, 1000)) break;
            steps++;
            fstore_close(s); s = fstore_open(&p); reopen++;
            int b = model_check(s, &M, "t");
            if (b) { printf("  after collection step %d (round %d): %d keys wrong\n", steps, round, b); bad += b; }
        }
        for (int t = 0; t < 3; t++) bad += big_txn(s, &M, round * 11 + t * 5, 16, 900 + t * 40, ver++, true) != FIG_OK;
        fstore_close(s); s = fstore_open(&p); reopen++;
        bad += model_check(s, &M, "t");
    }
    CHECK(!bad && steps > 30, "multi-sector transactions through %d collection steps, %d reopens: %d wrong", steps, reopen, bad);
    // 200 more big commits through the collection a commit does itself (the store holds ~4 of them): every one reads back
    int okc = 0;
    for (int i = 0; i < 200; i++) {
        int r = big_txn(s, &M, i * 3, 16, 800 + (i % 5) * 40, ver++, true);
        okc += r == FIG_OK;
        if (i % 20 == 19) { fstore_close(s); s = fstore_open(&p); }
        if (model_check(s, &M, "t")) { bad++; break; }
    }
    fstore_close(s); s = fstore_open(&p);
    CHECK(!bad && okc == 200 && !model_check(s, &M, "t"), "200 big commits through collection, reopened: %d ok, %d bad", okc, bad);
    fstore_close(s);
    free(m.img);
}

/// A cut at every write point (bytes and erases) of (a) a big commit that collects garbage first and (b) a collection
/// step on its own (idle): after reopening, the model before or after, whole; an acknowledged commit is there.
static void test_store_txn_cuts(void)
{
    mem_t m = mem_new(24 * PART_SECTOR);
    part_t p = mem_part(&m);
    fstore_t *s = fstore_open(&p);
    model_t M0 = { 0 };
    for (int k = 0; k < MK; k++) M0.ver[k] = -1;
    int ver = 1;
    // full of big transactions, so the next commit and the next idle step collect sectors holding transactions' heads
    for (int fr = 99; fr > 6;) { big_txn(s, &M0, ver * 5, 16, 1000, ver, true); ver++; fstore_stats(s, NULL, &fr, NULL, NULL, NULL); }
    fstore_close(s);
    uint8_t *saved = malloc(m.size);
    memcpy(saved, m.img, m.size);
    int bad = 0, mixed = 0, lost = 0, cuts = 0, gcCuts = 0, idleCuts = 0;
    for (int mode = 0; mode < 2; mode++) {
        for (long cut = 0; cut < 200000; cut++) {
            memcpy(m.img, saved, m.size); m.cut = -1; m.dead = false;
            fstore_t *a = fstore_open(&p);
            if (!a) { bad++; continue; }
            model_t M1 = M0;
            uint32_t e0, e1; fstore_stats(a, NULL, NULL, NULL, NULL, &e0);
            m.cut = cut;
            int r = FIG_OK;
            if (mode == 0) {
                r = big_txn(a, &M1, 3, 16, 1000, 9999, true);
                for (int i = 0; i < 16; i++) { M1.ver[3 + i] = 9999; M1.len[3 + i] = 1000; }   // the new state (a failed write may still have landed whole)
            }
            else { for (int i = 0; i < 3; i++) fstore_gc_idle(a, 1000); }
            bool finished = m.cut != 0 && !m.dead;
            fstore_stats(a, NULL, NULL, NULL, NULL, &e1);
            if (e1 > e0) { if (mode == 0) gcCuts++; else idleCuts++; }
            fstore_close(a);
            m.cut = -1; m.dead = false;
            fstore_t *b = fstore_open(&p);
            if (!b) { bad++; continue; }
            int b0 = model_check(b, &M0, "t"), b1 = model_check(b, &M1, "t");
            if (b0 && b1) { mixed++; printf("  mixed: mode %d cut %ld (b0 %d b1 %d) r %d\n", mode, cut, b0, b1, r); }

            if (mode == 0 && r == FIG_OK && b1) lost++;
            // still writable
            int one = 5;
            fstore_op_t o = { FSTORE_PUT, "after", &one, sizeof one };
            if (fstore_commit(b, "u", 0, &o, 1) != FIG_OK) bad++;
            fstore_close(b);
            cuts++;
            if (finished) break;
        }
    }
    CHECK(!mixed && !lost && !bad && gcCuts && idleCuts, "%d cut points (a 16-key multi-sector commit that collects first, and idle collection): %d mixed, %d acknowledged lost, %d other (cuts in collection: %d, %d)",
          cuts, mixed, lost, bad, gcCuts, idleCuts);
    printf("store: a cut at each of %d points of a multi-sector commit and of idle collection: before or after, whole\n", cuts);
    free(saved); free(m.img);
}

/// The key count after a transaction is its ordered effect: at 1,024 keys a delete and a put fit.
static void test_store_keys_accounting(void)
{
    mem_t m = mem_new(64 * PART_SECTOR);
    part_t p = mem_part(&m);
    fstore_t *s = fstore_open(&p);
    int v = 1, made = 0;
    for (int i = 0; i < FSTORE_MAX_KEYS; i += 16) {
        fstore_op_t ops[16]; char keys[16][16];
        for (int j = 0; j < 16; j++) { snprintf(keys[j], 16, "f%d", i + j); ops[j] = (fstore_op_t){ FSTORE_PUT, keys[j], &v, 4 }; }
        made += fstore_commit(s, i < 512 ? "a" : "b", 0, ops, 16) == FIG_OK ? 16 : 0;
    }
    int keys; fstore_stats(s, NULL, NULL, &keys, NULL, NULL);
    CHECK(made == FSTORE_MAX_KEYS && keys == FSTORE_MAX_KEYS, "1,024 keys (%d)", keys);
    fstore_op_t one = { FSTORE_PUT, "new", &v, 4 };
    CHECK(fstore_commit(s, "a", 0, &one, 1) == FIG_ERR_FULL, "the 1,025th key: FULL");
    fstore_op_t swap[2] = { { FSTORE_DEL, "f0", NULL, 0 }, { FSTORE_PUT, "new", &v, 4 } };
    CHECK(fstore_commit(s, "a", 0, swap, 2) == FIG_OK && get_int(s, "a", "new") == 1, "delete one, add one at the limit");
    fstore_op_t putFirst[2] = { { FSTORE_PUT, "new2", &v, 4 }, { FSTORE_DEL, "f2", NULL, 0 } };   // the put first
    CHECK(fstore_commit(s, "a", 0, putFirst, 2) == FIG_OK && get_int(s, "a", "new2") == 1, "add one, then delete one, at the limit");
    fstore_close(s); s = fstore_open(&p);
    CHECK(get_int(s, "a", "new2") == 1 && get_int(s, "a", "f2") == -1, "and after a reopen");
    fstore_op_t twice[3] = { { FSTORE_DEL, "f1", NULL, 0 }, { FSTORE_PUT, "x", &v, 4 }, { FSTORE_PUT, "x", &v, 4 } };
    CHECK(fstore_commit(s, "a", 0, twice, 3) == FIG_OK, "the same new key twice counts once");
    fstore_op_t clr[3] = { { FSTORE_CLEAR, NULL, NULL, 0 }, { FSTORE_PUT, "y", &v, 4 }, { FSTORE_PUT, "z", &v, 4 } };
    CHECK(fstore_commit(s, "a", 0, clr, 3) == FIG_OK && fstore_keys(s, "a", NULL, NULL, NULL) == 2, "a clear frees the app's keys first");
    fstore_op_t dpd[3] = { { FSTORE_PUT, "q1", &v, 4 }, { FSTORE_CLEAR, NULL, NULL, 0 }, { FSTORE_PUT, "q1", &v, 4 } };
    CHECK(fstore_commit(s, "a", 0, dpd, 3) == FIG_OK && fstore_keys(s, "a", NULL, NULL, NULL) == 1, "put, clear, put: one key");
    // quota by ordered effect: a delete makes room for a put in the same commit
    static uint8_t big[2000];
    fstore_op_t q1 = { FSTORE_PUT, "big", big, sizeof big };
    CHECK(fstore_commit(s, "c", 2100, &q1, 1) == FIG_OK, "under quota");
    fstore_op_t q2[2] = { { FSTORE_DEL, "big", NULL, 0 }, { FSTORE_PUT, "big2", big, sizeof big } };
    CHECK(fstore_commit(s, "c", 2100, q2, 2) == FIG_OK, "replace within quota");
    fstore_op_t q3 = { FSTORE_PUT, "big3", big, sizeof big };
    CHECK(fstore_commit(s, "c", 2100, &q3, 1) == FIG_ERR_QUOTA, "over quota");
    fstore_close(s);
    s = fstore_open(&p);
    fstore_stats(s, NULL, NULL, &keys, NULL, NULL);
    CHECK(keys == 512 + 1 + 1, "after reopen: %d keys", keys);
    fstore_close(s);
    free(m.img);
}

/// Opening a nearly full 9.6 MiB store (the board's `storage`): every sector read once, whole; the time here and the
/// board's estimate from its measured reads (flashbench: design/os/foundation.md).
static long rdCalls, rdBytes, rdSmall;
static bool count_read(void *c, uint32_t a, void *b, size_t n) { rdCalls++; rdBytes += (long)n; rdSmall += n < 4096; return m_read(c, a, b, n); }
static void test_store_open_time(void)
{
    mem_t m = mem_new(0x9a0000);
    part_t p = mem_part(&m);
    fstore_t *s = fstore_open(&p);
    // 900 keys × 3.9 KB live (3.5 MB), then overwrites until all but a few sectors hold records
    static uint8_t v[3900];
    int fr = 0, i = 0;
    for (; i < 900; i++) { char k[16]; snprintf(k, 16, "v%d", i); memset(v, i, sizeof v); fstore_op_t o = { FSTORE_PUT, k, v, sizeof v }; fstore_commit(s, "fill", 0, &o, 1); }
    for (int j = 0; ; j++) {
        char k[16]; snprintf(k, 16, "v%d", j % 900); memset(v, j, sizeof v);
        fstore_op_t o = { FSTORE_PUT, k, v, sizeof v };
        fstore_commit(s, "fill", 0, &o, 1);
        fstore_stats(s, NULL, &fr, NULL, NULL, NULL);
        if (fr <= 4) break;
    }
    int used, keys; fstore_stats(s, &used, &fr, &keys, NULL, NULL);
    fstore_close(s);
    part_t pc = p; pc.read = count_read;
    rdCalls = rdBytes = rdSmall = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    s = fstore_open(&pc);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
    int keys2; fstore_stats(s, NULL, NULL, &keys2, NULL, NULL);
    // the board (flashbench, 2026-10-25): a 16 B read STO_US_SMALL µs, a 4 KB read into PSRAM through the 4 KB internal
    // buffer STO_US_4K µs, CRC and scanning ~STO_US_SCAN µs a sector
    double board = rdSmall * STO_US_SMALL / 1e3 + (rdCalls - rdSmall) * STO_US_4K / 1e3 + used * STO_US_SCAN / 1e3;
    printf("store: open of a nearly full 9.6 MiB store (%d sectors used, %d free, %d keys): %ld reads (%ld whole sectors, %ld headers), %.1f MB; %.0f ms here, ~%.0f ms on the board\n",
           used, fr, keys, rdCalls, rdCalls - rdSmall, rdSmall, rdBytes / 1e6, ms, board);
    CHECK(keys2 == keys && rdCalls - rdSmall <= used + 2 && board < 1500, "one pass, whole sectors, under 1.5 s on the board (%ld sector reads for %d sectors, ~%.0f ms)",
          rdCalls - rdSmall, used, board);
    fstore_close(s);
    free(m.img);
}

// ----- the log ring -----

static void test_redact(void)
{
    struct { const char *in, *must_not; } T[] = {
        { "I (12) net: joining Home-5G pass=hunter2secret", "hunter2" },
        { "W (1) hub: token: abcdef0123456789 refused", "abcdef0123456789" },
        { "I (3) link: key 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08", "9f86d0818" },
        { "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.payload", "eyJhbGciOi" },
        { "{\"password\":\"p4ss\"}", "p4ss" },
        { "planted SECRET_TEST_99 as the token SECRET_TEST_99", "SECRET_TEST_99" },
        { "wifi: password=\"two words\" given", "words" },                      // a quoted value with a space
        { "{\"token\": \"abc def ghi\", \"n\": 1}", "def" },
        { "auth: 'single quoted secret'", "quoted" },
        { "psk=\"esc\\\"aped quote\" end", "aped" },
        { "joined with key=\"unterminated value till the end", "terminated" },
        { "hub: the new token is NEWTOKEN_77x", "NEWTOKEN_77x" },                // registered by settings_set (console_secret)
    };
    logring_secret_value("SECRET_TEST_99");             // (as settings_init registers the console_secret settings' values)
    extern void console_secret(const char *key);
    extern bool settings_set(const char *key, const char *value);
    console_secret("token");
    settings_set("token", "NEWTOKEN_77x");               // a secret's new value: redacted from the moment it's set
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        char b[512];
        snprintf(b, sizeof b, "%s", T[i].in);
        logring_redact(b);
        CHECK(!strstr(b, T[i].must_not), "redact: '%s' → '%s'", T[i].in, b);
    }
    char ok[512] = "I (5) figos: internal RAM free 35095 (lowest 33247), the console's pass (set)";
    logring_redact(ok);
    CHECK(strstr(ok, "35095") && strstr(ok, "(set)"), "ordinary lines stay readable: %s", ok);
    // the ring: lines in, read back from a cursor
    logring_init();
    logring_add("first line", 10);
    logring_add("second pass=xyz", 15);
    char out[256];
    uint32_t next, total;
    int n = logring_read(0, out, sizeof out - 1, &next, &total);
    out[n] = 0;
    CHECK(strstr(out, "first line\n") && strstr(out, "[redacted]") && !strstr(out, "xyz") && next == total, "ring read: %s", out);
    // a factory reset's end: the ring and the RTC tail are empty after it
    logring_wipe();
    n = logring_read(0, out, sizeof out - 1, &next, &total);
    CHECK(n == 0 && total == 0, "wiped: %d bytes left", n);
}

/// Every value of every vertical size: two clean segments (ui/pill.c): no lump, no stray row, both corners rounded.
static void test_pill_shapes(void)
{
    static fig_pill_t P[] = { { .size = FIG_PILL_DISC, .icon = 1 }, { .size = FIG_PILL_HALF_L, .icon = 1 }, { .size = FIG_PILL_HALF_R, .icon = 1 },
                              { .size = FIG_PILL_S, .icon = 1 }, { .size = FIG_PILL_M, .icon = 1 }, { .size = FIG_PILL_L, .icon = 1 },
                              { .size = FIG_PILL_DISC, .floor = 336, .no_fold = true, .nub = 92, .nub_hi = 54 } };
    for (size_t i = 0; i < sizeof P / sizeof P[0]; i++)
        for (int k = 0; k <= 200; k++) {
            int bad = fig__pill_shape_check(&P[i], k / 200.0f);
            CHECK(!bad, "pill %zu (size %d) at %.3f: rule %d", i, P[i].size, k / 200.0f, bad);
        }
}

// ----- the time zones built in (sys/clock.c): each POSIX rule gives the computer's tz database's offset, every hour
// from 2026-11 to 2028 (macOS and Linux: /usr/share/zoneinfo; Windows has none, skipped) -----

#include <unistd.h>
#include "fig_clock.h"
static void test_zones(void)
{
#ifdef _WIN32
    printf("sys-test: time zones skipped (no tz database on Windows)\n");
#else
    char was[64] = "";
    const char *w = getenv("TZ");
    if (w) snprintf(was, sizeof was, "%s", w);
    int checked = 0;
    for (int i = 0; i < fig__zone_count(); i++) {
        const fig_zone_t *z = fig__zone_at(i);
        char path[160];
        snprintf(path, sizeof path, "/usr/share/zoneinfo/%s", z->id);
        if (access(path, R_OK)) continue;
        enum { T0 = 1793491200, HOURS = (1861920000 - 1793491200) / 3600 };   // 2026-11-01 … 2029-01-01 UTC (Vancouver and Edmonton
                                                                               // kept summer time from 2026-03-08: one rule since)
        static long off[HOURS];
        int bad = 0;
        long badAt = 0, want = 0, got = 0;
        setenv("TZ", z->id, 1); tzset();
        for (int h = 0; h < HOURS; h++) { time_t tt = (time_t)T0 + (time_t)h * 3600; struct tm a; localtime_r(&tt, &a); off[h] = a.tm_gmtoff; }
        setenv("TZ", z->posix, 1); tzset();
        for (int h = 0; h < HOURS && !bad; h++) {
            time_t tt = (time_t)T0 + (time_t)h * 3600;
            struct tm b;
            localtime_r(&tt, &b);
            if (b.tm_gmtoff != off[h]) { bad++; badAt = (long)tt; want = off[h]; got = b.tm_gmtoff; }
        }
        // a warning: a computer's tz database older than a zone's latest rule (Vancouver and Edmonton changed theirs in
        // 2026) disagrees with a correct rule
        if (bad) printf("sys-test: warning: zone %s: the rule %s gives UTC%+ld s at %ld, this computer's tz database UTC%+ld s "
                        "(an older database, or a wrong rule)\n", z->id, z->posix, got, badAt, want);
        checked++;
    }
    CHECK(checked == 0 || checked == fig__zone_count(), "zones: %d of %d found in /usr/share/zoneinfo", checked, fig__zone_count());
    if (was[0]) setenv("TZ", was, 1); else unsetenv("TZ");
    tzset();
    char o[48];
    fig__zone_offset("IST-5:30", o, sizeof o);
    CHECK(!strcmp(o, "UTC+5:30"), "offset of IST-5:30: %s", o);
    fig__zone_offset("PST8PDT,M3.2.0,M11.1.0", o, sizeof o);
    CHECK(!strcmp(o, "UTC\xE2\x88\x92" "8 \xC2\xB7 daylight saving"), "offset of PST8PDT: %s", o);
    fig__zone_offset("NST3:30NDT,M3.2.0,M11.1.0", o, sizeof o);
    CHECK(!strcmp(o, "UTC\xE2\x88\x92" "3:30 \xC2\xB7 daylight saving"), "offset of NST3:30NDT: %s", o);
#endif
}

// ----- the lights round the ring (sys/leds.c, design/os/leds.md): points and arcs composed in physical light -----

static void test_leds(void)
{
    extern uint32_t host_caps; extern int host_led_n;
    extern int fig__leds_picture(float *rgb);
    host_caps |= 1u << 9 /* BOARD_CAP_LEDS */; host_led_n = 5;      // the CrowPanel's five (before the OS first counts them)
    static const fig_app_t A = { .id = "leds-unit", .name = "L" };
    const float PI = 3.14159265f;
    CHECK(fig_leds_count() == 5, "five lights (got %d)", fig_leds_count());
    float a0 = fig_leds_angle(0), a4 = fig_leds_angle(4);
    CHECK(fabsf(a0 - 108 * PI / 180) < 1e-4f && fabsf(a4 - PI) < 1e-4f, "light 0 at 108°, light 4 at 180° (%.3f %.3f)", a0, a4);
    float v[15];
    // a point on a light: that light alone, full; level 0.5 sends 0.5 (perceptual, as fig_leds_set)
    fig_leds_begin(&A); fig_leds_point(&A, a4, 0xFFFFFF, 1); fig__leds_picture(v);
    CHECK(fabsf(v[12] - 1) < 1e-4f && powf(v[0], 2.2f) + powf(v[3], 2.2f) + powf(v[6], 2.2f) + powf(v[9], 2.2f) < 1e-3f,
          "a point on light 4 lights it alone (%.3f)", v[12]);
    fig_leds_begin(&A); fig_leds_point(&A, a4, 0xFF0000, 0.5f); fig__leds_picture(v);
    CHECK(fabsf(v[12] - 0.5f) < 1e-3f && v[13] < 1e-4f, "level 0.5 in red sends red 0.5 (%.3f)", v[12]);
    // halfway between two: each 0.5 of the light, encoded once: 0.5^(1/2.2) = 0.730
    fig_leds_begin(&A); fig_leds_point(&A, (fig_leds_angle(3) + fig_leds_angle(4)) / 2, 0xFFFFFF, 1); fig__leds_picture(v);
    CHECK(fabsf(v[9] - 0.7297f) < 1e-3f && fabsf(v[12] - 0.7297f) < 1e-3f, "halfway: 0.730 each (%.3f %.3f)", v[9], v[12]);
    // a point and an arc moving round the ring: the total light (sum of v^2.2) stays 1, and its middle moves evenly
    for (int arc = 0; arc < 2; arc++) {
        float lo = 9, hi = -9, worst = 0;
        for (int k = 0; k < 360; k++) {
            float a = k * PI / 180;
            fig_leds_begin(&A);
            if (arc) fig_leds_arc(&A, a, 0.42f, 0xFFFFFF, 1); else fig_leds_point(&A, a, 0xFFFFFF, 1);
            fig__leds_picture(v);
            float tot = 0, cx = 0, cy = 0;
            for (int i = 0; i < 5; i++) {
                float w = powf(v[3 * i], 2.2f), t = fig_leds_angle(i);
                tot += w; cx += w * sinf(t); cy += w * cosf(t);
            }
            if (tot < lo) lo = tot;
            if (tot > hi) hi = tot;
            float c = atan2f(cx, cy), d = fabsf(remainderf(c - a, 2 * PI));   // the centroid's angle against the shape's
            if (d > worst) worst = d;
        }
        CHECK(lo > 0.999f && hi < 1.001f, "%s: the total light is constant (%.4f…%.4f)", arc ? "an arc" : "a point", lo, hi);
        CHECK(worst < 0.2f, "%s: its middle follows it (worst %.3f rad)", arc ? "an arc" : "a point", worst);
    }
    // two shapes add as light: two half-level points on one light give 2 × 0.5^2.2 of light
    fig_leds_begin(&A); fig_leds_point(&A, a0, 0xFFFFFF, 0.5f); fig_leds_point(&A, a0, 0xFFFFFF, 0.5f); fig__leds_picture(v);
    CHECK(fabsf(powf(v[0], 2.2f) - 2 * powf(0.5f, 2.2f)) < 1e-3f, "shapes add as light (%.3f)", v[0]);
    // fig_leds_set's values pass as they are
    uint32_t c[5] = { 0x808080, 0, 0, 0, 0xFFFFFF };
    fig_leds_set(&A, c, 5); fig__leds_picture(v);
    CHECK(fabsf(v[0] - 128 / 255.0f) < 1e-4f && fabsf(v[12] - 1) < 1e-4f, "fig_leds_set's values unchanged");
    fig_leds_set(&A, NULL, 0);
    // the glide: the short way round, most of the way in ~70 ms
    float g = fig_leds_glide(0.1f, 2 * PI - 0.1f, 0.07f);
    CHECK(g < 0.1f && g > -0.2f + 0.05f, "the glide goes the short way (%.3f)", g);
    CHECK(fabsf(fig_leds_glide(0, 1, 1) - 1) < 1e-4f, "the glide arrives");
}

// ----- the watch's services (core/watch.c): held per app, behind the user's answer, paused with the screen, played
// by `watch` -----
static void test_watch(void)
{
    extern void fig__watch_init(void), fig__watch_frame(double now), fig__watch_screen(bool on);
    extern void host_console(const char *cmd, const char *a);
    extern void fig__perm_set(const fig_app_t *app, fig_perm_kind_t kind, fig_perm_t v);
    static const fig_app_t A = { .id = "watch-unit", .name = "W" };
    static const fig_app_t B = { .id = "watch-builtin", .name = "B", .needs = FIG_HW_HEALTH };
    CHECK(fig_permission(&A, FIG_PERM_HEALTH) == FIG_PERM_ASK, "an app that doesn't declare health data asks");
    CHECK(fig_permission(&B, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED && fig_permission(&B, FIG_PERM_LOCATION) == FIG_PERM_ASK, "a built-in health app has health data, and nothing else");
    fig__perm_set(&B, FIG_PERM_HEALTH, FIG_PERM_DENIED);
    CHECK(fig_permission(&B, FIG_PERM_HEALTH) == FIG_PERM_DENIED, "until it's turned off");
    fig__perm_set(&B, FIG_PERM_HEALTH, FIG_PERM_ASK);
    fig__watch_init();
    fig_hr_t h;
    fig_gps_t g;
    CHECK(fig_hr_start(&A) == FIG_ERR_UNSUPPORTED && fig_gps_start(&A) == FIG_ERR_UNSUPPORTED, "no sensors on this board");
    host_console("watch", "hr 72");
    host_console("watch", "gps 52.52 13.405 34");
    fig__perm_set(&A, FIG_PERM_HEALTH, FIG_PERM_DENIED);
    CHECK(fig_hr_start(&A) == FIG_ERR_DENIED, "heart rate: not allowed");
    fig__perm_set(&A, FIG_PERM_HEALTH, FIG_PERM_ALLOWED);
    CHECK(fig_hr_start(&A) == FIG_OK && fig_hr_start(&A) == FIG_OK, "heart rate: held (twice is once)");
    CHECK(!fig_hr_get(&A, &h), "no reading before the first frame");
    fig__watch_frame(100);
    CHECK(fig_hr_get(&A, &h) && h.bpm == 72 && h.worn, "72 bpm on the wrist (%d)", h.bpm);
    host_console("watch", "hr off-wrist");
    fig__watch_frame(101.5);
    CHECK(fig_hr_get(&A, &h) && h.bpm == 0 && !h.worn, "off the wrist: no bpm (%d)", h.bpm);
    fig__watch_screen(false); fig__watch_frame(103);
    CHECK(!fig_hr_get(&A, &h), "paused with the screen off");
    fig__watch_screen(true); fig__watch_frame(104);
    CHECK(fig_hr_get(&A, &h), "back with the screen");
    fig_hr_stop(&A); fig__watch_frame(105);
    CHECK(!fig_hr_get(&A, &h), "stopped");
    fig__perm_set(&A, FIG_PERM_LOCATION, FIG_PERM_ALLOWED);
    CHECK(fig_gps_start(&A) == FIG_OK, "GPS: held");
    fig__watch_frame(106);
    CHECK(fig_gps_get(&A, &g) && g.fix && fabs(g.lat - 52.52) < 1e-9 && fabs(g.lon - 13.405) < 1e-9, "a fix (%f %f)", g.lat, g.lon);
    fig__perm_set(&A, FIG_PERM_LOCATION, FIG_PERM_DENIED); fig__watch_frame(107);
    CHECK(!fig_gps_get(&A, &g) && fig_gps_start(&A) == FIG_ERR_DENIED, "revoked in Settings: off, and the hold dropped");
    fig_health_day_t d;
    CHECK(fig_health_today(&A, &d) == FIG_ERR_UNSUPPORTED, "no records on this board");
    host_console("watch", "health 300 500 55 120 8000 10000 25 30 9 12");
    CHECK(fig_health_today(&A, &d) == FIG_OK && d.kcal == 300 && d.kcal_goal == 500 && d.hr_max == 120, "today's records");
    CHECK(d.hr_last == 72, "the last reading outlives the sensor and the wrist (%d)", d.hr_last);
    CHECK(d.steps == 8000 && d.steps_goal == 10000 && d.steps_h[8] == 1120 && d.kcal_h[8] == 42, "steps, by hour too");
    CHECK(d.active_min == 25 && d.active_goal == 30 && d.stand == 9 && d.stand_goal == 12 && d.stand_h[6] == 0 && d.stand_h[7] == 1 && d.stand_h[15] == 1 && d.stand_h[16] == 0, "exercise and stand, by hour too");
    int v = 0;
    const double t0 = fig_now();             // (a measurement counts from fig_now)
    host_console("watch", "measure 96");
    CHECK(fig_measure_start(&A, FIG_MEASURE_SPO2) == FIG_OK, "SpO2: measuring");
    fig__watch_frame(t0 + 1);
    CHECK(fig_measure_get(&A, &v) == FIG_MEASURE_RUNNING, "no answer after a second");
    fig__watch_frame(t0 + 4);
    CHECK(fig_measure_get(&A, &v) == FIG_MEASURE_DONE && v == 96, "96 %% (%d)", v);
    host_console("watch", "measure off");
    fig_measure_start(&A, FIG_MEASURE_STRESS);
    fig__watch_frame(t0 + 100);
    CHECK(fig_measure_get(&A, &v) == FIG_MEASURE_FAILED, "stress: gives up without an answer");
    fig_measure_start(&A, FIG_MEASURE_STRESS);
    fig__watch_screen(false); fig__watch_frame(t0 + 101); fig__watch_screen(true);
    CHECK(fig_measure_get(&A, &v) == FIG_MEASURE_IDLE, "the screen off stops it");
    fig_media_t m;
    CHECK(!fig_media_get(&m) || !m.available, "no media yet");
    host_console("watch", "media playing Song Two|The Artist");
    CHECK(fig_media_get(&m) && m.playing && !strcmp(m.title, "Song Two") && !strcmp(m.artist, "The Artist"), "media (%s / %s)", m.title, m.artist);
    CHECK(fig_media_cmd(FIG_MEDIA_PAUSE) == FIG_OK && fig_media_get(&m) && !m.playing, "paused from the watch");
    host_console("watch", "phone off");
    CHECK(fig_media_cmd(FIG_MEDIA_PLAY) == FIG_ERR_OFFLINE && !fig_phone_linked(), "no phone: offline");
    host_console("watch", "weather 21 3 Berlin");
    fig_weather_t w;
    CHECK(fig_weather_get(&w) && w.temp_c == 21 && !strcmp(w.city, "Berlin") && w.day[0].lo_c <= w.day[0].hi_c, "the forecast (%s)", w.city);
    // the motor under do not disturb: an app's buzz is dropped, an alarm's isn't
    extern int host_log_n;
    extern void fig_dnd_set(bool on), fig__vib_buzz(int times);
    host_console("watch", "vibrate on");
    int n0 = host_log_n;
    fig_vibrate(40, 0.5f);
    CHECK(host_log_n == n0 + 1, "an app buzzes");
    fig_dnd_set(true); n0 = host_log_n;
    fig_vibrate(40, 0.5f);
    CHECK(host_log_n == n0, "not under do not disturb");
    fig__vib_buzz(2);
    CHECK(host_log_n == n0 + 1, "an alarm still does");
    fig_dnd_set(false);
    host_console("watch", "vibrate off");
    for (int k = 0; k < FIG_PERM_KINDS; k++) fig__perm_set(&A, (fig_perm_kind_t)k, FIG_PERM_ASK);
    for (const char *off[] = { "hr off", "gps off", "health off", "media off", "weather off" }, **o = off; o < off + 5; o++) host_console("watch", *o);
}

// the watch's frame rate (os.c fig__frame_period): 60 only for small frames the display takes in time, else 30
static void test_frame_period(void)
{
    extern double fig__frame_period(int hz, double work, double send, int *fit);
    int fit = 0;
    double p1 = fig__frame_period(30, 0.003, 0.005, &fit), p2 = fig__frame_period(30, 0.003, 0.005, &fit);
    CHECK(p1 > 0.033 && p2 < 0.017, "two small frames double the rate (%.4f, %.4f)", p1, p2);
    CHECK(fig__frame_period(30, 0.020, 0.005, &fit) > 0.033 && !fit, "a frame that takes the CPU ends it");
    fit = 5;
    CHECK(fig__frame_period(30, 0.003, 0.030, &fit) > 0.033 && !fit, "a frame the display is slow with ends it");
    CHECK(fig__frame_period(30, 0.003, 0.005, &fit) > 0.033, "one small frame among big ones doesn't start it");
}

// the watch's dither (gfx.h, gfx_trunc), as its LCDC shows it: greys stay greys, their mean moves with every step of a
// fade, a second pass changes nothing
static void test_dither(void)
{
    static uint8_t f[4 * FIG_W * 3], once[sizeof f];
    const int y = FIG_H / 2 & ~3;                        // (the middle: whole rows inside the glass)
    uint8_t *frame = f - y * FIG_W * 3;
    float last = -1;
    int tint = 0, twice = 0, back = 0, far = 0;
    for (int v = 0; v < 256; v++) {
        memset(f, v, sizeof f);
        gfx__dither(frame, 0, y, FIG_W, y + 4);
        memcpy(once, f, sizeof f);
        gfx__dither(frame, 0, y, FIG_W, y + 4);
        twice += memcmp(once, f, sizeof f) != 0;
        float sum = 0;
        for (int i = 0; i < 4 * FIG_W; i++) {
            const uint8_t *p = f + i * 3;
            tint += p[0] >> 3 != p[2] >> 3 || abs((p[0] >> 3 << 3 | p[0] >> 5) - (p[1] >> 2 << 2 | p[1] >> 6)) > 4;
            sum += p[0] >> 3 << 3 | p[0] >> 5;
        }
        sum /= 4 * FIG_W;
        back += sum < last; far += fabsf(sum - v) > 1.5f;
        last = sum;
    }
    CHECK(!tint && !twice && !back && !far, "dither: %d px tinted, %d greys changed by a second pass, %d darker than the one before, %d off", tint, twice, back, far);
}

// ----- icons and curved text with a full heap (the watch's, shared with the installed apps): drawn all the same -----
static int lit(int x0, int y0, int x1, int y1)          // in reference px, on any panel
{
    int n = 0;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++)
        n += gfx_rgb()[(y * FIG_H / FIG_REF_H * FIG_W + x * FIG_W / FIG_REF_W) * 3 + 1] > 128;
    return n;
}
static void test_pictures_no_memory(void)
{
    extern void host_alloc_fail(int pool, int n);
    const fig_color_t white = { 1, 1, 1 };
    const fig_curved_style_t top = fig_curved_top(&FIG_TYPE_LABEL_MEDIUM);
    if (!gfx_rgb()) gfx_init();
    gfx_begin();
    fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, "x", 0, 1, FIG_TEXT_LEFT);     // (the caches are taken at the first text)
    text_flush();
    int bad = 0;
    host_alloc_fail(-1, 1 << 20);
    // every icon at two sizes, twice over: more than a half of the cache holds, so its older half goes meanwhile
    for (int k = 0; k < 2; k++)
        for (int size = 48; size <= 96; size += 48)
            for (int id = 1; id < FIG_ICON_COUNT; id++) {
                memset(gfx_rgb(), 0, FIG_W * FIG_H * 3);
                fig_icon(&FIG_XF_ID, id, 233, 233, size, white, 1);
                bad += lit(233 - size / 2, 233 - size / 2, 233 + size / 2, 233 + size / 2) < size;
            }
    memset(gfx_rgb(), 0, FIG_W * FIG_H * 3);
    fig_curved_draw(&top, "San Francisco", white, 1);
    int arc = lit(100, 0, 366, 60);
    host_alloc_fail(-1, 0);
    text_stats_t t;
    text_stats(&t);
    CHECK(!bad && arc > 200, "a full heap: %d icons missing, %d px of curved text (want 0, > 200)", bad, arc);
    CHECK(t.glyph_flips > 0, "a full heap: the glyph cache never dropped its older half (%d icons)", FIG_ICON_COUNT - 1);
    memset(gfx_rgb(), 0, FIG_W * FIG_H * 3);
}

// a motion set off by what woke a sleeping loop: its first step is a frame's, not the sleep's; the next ones are dt's
static void test_spring_first_step(void)
{
    fig_spring_t a, b;
    fig_spring_init(&a, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.0005f); b = a;
    fig_spring_to(&a, 1); fig_spring_to(&b, 1);
    fig_spring_step(&a, 1); fig_spring_step(&b, 1 / 30.0f);
    CHECK(a.value == b.value && a.value < 0.5f, "spring: first step of 1 s went to %.3f (want %.3f)", a.value, b.value);
    CHECK(!fig_spring_step(&a, 1) && a.value == 1, "spring: a later step of 1 s went to %.3f (want 1)", a.value);
}

// a list's frame takes the watch 40 to 60 ms, and there is a sample a frame: a flick keeps its speed, a stop has none
static void test_slow_flick(void)
{
    vtrack_t v;
    vtrack_reset(&v);
    for (int i = 0; i < 4; i++) vtrack_add(&v, 100 + i * 0.06, i * 60);
    CHECK(fabsf(vtrack_velocity(&v) - 1000) < 5, "flick at 60 ms a frame: %.0f px/s (want 1000)", vtrack_velocity(&v));
    for (int i = 4; i < 9; i++) vtrack_add(&v, 100 + i * 0.033, 180);
    CHECK(vtrack_velocity(&v) == 0, "flick that stopped: %.0f px/s (want 0)", vtrack_velocity(&v));
}

int sys_test(void)
{
    test_spring_first_step();
    test_slow_flick();
    test_pictures_no_memory();
    test_dither();
    test_frame_period();
    test_watch();
    test_leds();
    test_policy();
    test_recstore();
    test_store_basic();
    test_store_cuts();
    test_store_aborted();
    test_store_txn_gc();
    test_store_txn_cuts();
    test_store_keys_accounting();
    test_store_open_time();
    test_redact();
    test_pill_shapes();
    test_zones();
    printf("sys-test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
