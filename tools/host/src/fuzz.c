// `make fuzz` (in make test): the parsers that read flash at boot, fed malformed images under AddressSanitizer and
// UndefinedBehaviorSanitizer — the core-dump parser (core/cdinfo.c: torn, stale, truncated and hostile dumps, with and
// without a matching checksum) and the store's open (core/store.c: random sectors with valid headers and records,
// random cuts). Every read must stay inside the partition, every parse end in bounded steps, and a dump count as this
// firmware's only when it's whole. A failure prints the seed.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cdinfo.h"
#include "esp_rom_crc.h"
#include "fig_err.h"
#include "part.h"
#include "store.h"

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    static uint32_t T[256];
    if (!T[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); T[i] = c; }
    crc = ~crc;
    while (len--) crc = T[(crc ^ *buf++) & 0xff] ^ (crc >> 8);
    return ~crc;
}
void *heap_caps_malloc(size_t n, uint32_t caps) { (void)caps; return malloc(n ? n : 1); }
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) { (void)caps; return calloc(n ? n : 1, size ? size : 1); }
void heap_caps_free(void *p) { free(p); }
bool part_bulk(bool on) { (void)on; return true; }

static uint64_t rng = 1;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 11); }
static int fails;
#define FAIL(...) do { fails++; printf("FAIL "); printf(__VA_ARGS__); printf("\n"); } while (0)

// ----- the core dump -----

typedef struct { uint8_t *img; uint32_t size; long reads, outside; } img_t;
static bool i_read(void *c, uint32_t at, void *b, uint32_t n)
{
    img_t *m = c;
    m->reads++;
    if (at > m->size || n > m->size - at) { m->outside++; return false; }
    memcpy(b, m->img + at, n);
    return true;
}

static const char SHA[] = "a73fbda6f";              // a 9-character prefix, as CONFIG_APP_RETRIEVE_LEN_ELF_SHA=9 writes it
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static uint32_t note(uint8_t *p, const char *name, uint32_t type, const uint8_t *desc, uint32_t dlen)
{
    uint32_t nl = (uint32_t)strlen(name) + 1, nal = (nl + 3) & ~3u, dal = (dlen + 3) & ~3u;
    put32(p, nl); put32(p + 4, dlen); put32(p + 8, type);
    memset(p + 12, 0, nal + dal);
    memcpy(p + 12, name, nl); memcpy(p + 12 + nal, desc, dlen);
    return 12 + nal + dal;
}
/// A dump as ESP-IDF 5.5 writes one: header, ELF core (a PT_NOTE with both notes, a PT_LOAD of a stack), CRC-32.
static uint32_t make_dump(uint8_t *d, uint32_t cap, uint32_t tcb, bool isr, const char *sha)
{
    memset(d, 0xff, cap);
    uint32_t e = 24, ph = e + 52, notes = ph + 2 * 32;
    uint8_t info[4 + 66] = { 0 }, extra[4 + 8 * 2 + 8 * 8 + 4] = { 0 };
    put32(info, 0x00010203); memcpy(info + 4, sha, strlen(sha));
    put32(extra, tcb); put32(extra + sizeof extra - 4, isr);
    uint32_t n = notes;
    n += note(d + n, "ESP_CORE_DUMP_INFO", 8266, info, sizeof info);
    n += note(d + n, "ESP_EXTRA_INFO", 677, extra, sizeof extra);
    uint32_t load = n, lsz = 512;
    for (uint32_t i = 0; i < lsz; i++) d[load + i] = (uint8_t)i;
    uint32_t end = load + lsz, len = end + 4;
    // the header
    put32(d, len); put32(d + 4, 0x0102); put32(d + 8, 3); put32(d + 12, 0x158); put32(d + 16, 2); put32(d + 20, 2);
    // the ELF header
    memset(d + e, 0, 52);
    memcpy(d + e, "\x7f" "ELF", 4); d[e + 4] = 1; d[e + 5] = 1; d[e + 6] = 1;
    put16(d + e + 16, 4); put16(d + e + 18, 94); put32(d + e + 20, 1); put32(d + e + 28, ph - e);
    put16(d + e + 40, 52); put16(d + e + 42, 32); put16(d + e + 44, 2);
    // PT_NOTE, PT_LOAD
    uint32_t p0[8] = { 4, notes - e, 0, 0, load - notes, load - notes, 0, 4 };
    uint32_t p1[8] = { 1, load - e, 0x3fc00000, 0x3fc00000, lsz, lsz, 6, 4 };
    memcpy(d + ph, p0, 32); memcpy(d + ph + 32, p1, 32);
    put32(d + len - 4, esp_rom_crc32_le(0, d, len - 4));
    return len;
}
static void recrc(uint8_t *d, uint32_t size)
{
    uint32_t len; memcpy(&len, d, 4);
    if (len >= 8 && len <= size) put32(d + len - 4, esp_rom_crc32_le(0, d, len - 4));
}

static void fuzz_cdinfo(int iters)
{
    enum { SIZE = 0x8000 };
    static uint8_t base[SIZE], img[SIZE];
    img_t m = { img, SIZE };
    cdinfo_src_t src = { i_read, &m, SIZE };
    cdinfo_t o;
    uint32_t len = make_dump(base, SIZE, 0x3fcb1234, false, SHA);
    memcpy(img, base, SIZE);
    cdinfo_status_t st = cdinfo_parse(&src, "a73fbda6ff417062265a29aaa36c9334c7b8b6b5bd2f8cd827e20dac0c2daafc", &o);
    if (st != CDINFO_OK || o.tcb != 0x3fcb1234 || o.isr || strcmp(o.sha, SHA) || o.size != len) FAIL("a whole dump: status %d tcb %08x sha %s", st, o.tcb, o.sha);
    if (cdinfo_parse(&src, "0123456789abcdef", &o) != CDINFO_OTHER_FW) FAIL("another firmware's dump");
    make_dump(img, SIZE, 0x3fcb1234, true, SHA);
    if (cdinfo_parse(&src, SHA, &o) != CDINFO_OK || !o.isr) FAIL("an interrupt's dump");
    memset(img, 0xff, SIZE);
    if (cdinfo_parse(&src, SHA, &o) != CDINFO_NONE) FAIL("an erased partition is no dump");
    // a torn dump: the write stopped at every 64th byte (the rest erased)
    for (uint32_t cut = 0; cut < len; cut += 64) {
        memcpy(img, base, SIZE); memset(img + cut, 0xff, SIZE - cut);
        if (cut < len && cdinfo_parse(&src, SHA, &o) == CDINFO_OK) FAIL("a dump torn at %u read as whole", cut);
    }
    // wraps: offsets near 2^32
    static const uint32_t EVIL[] = { 0, 1, 3, 4, 12, 0x7fffffff, 0x80000000, 0xfffffff0, 0xfffffffc, 0xffffffff, SIZE, SIZE - 4 };
    static const uint32_t AT[] = { 24 + 28, 24 + 44, 24 + 52 + 4, 24 + 52 + 16, 24 + 52 + 32 + 4, 24 + 52 + 64, 24 + 52 + 64 + 4 };
    int evil = 0;
    for (size_t a = 0; a < sizeof AT / sizeof AT[0]; a++)
        for (size_t v = 0; v < sizeof EVIL / sizeof EVIL[0]; v++) {
            memcpy(img, base, SIZE); put32(img + AT[a], EVIL[v]); recrc(img, SIZE);
            m.reads = m.outside = 0;
            cdinfo_parse(&src, SHA, &o);
            if (m.outside || m.reads > 2000) FAIL("evil field at %u = %08x: %ld reads, %ld outside", AT[a], EVIL[v], m.reads, m.outside);
            evil++;
        }
    // random mutations: bytes, words, runs of 0x00/0xff, the length; half of them with the checksum made right again
    // (so the ELF and note parsing see the garbage)
    long ok = 0, bad = 0, other = 0, none = 0;
    for (int it = 0; it < iters; it++) {
        uint32_t seed = (uint32_t)rng;
        memcpy(img, base, SIZE);
        int k = 1 + (int)(rnd() % 8);
        for (int j = 0; j < k; j++) {
            uint32_t at = rnd() % (len + 64);
            switch (rnd() % 6) {
            case 0: img[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
            case 1: img[at] = (uint8_t)rnd(); break;
            case 2: if (at + 4 <= SIZE) put32(img + at, rnd() % 3 == 0 ? 0xffffffffu - rnd() % 64 : rnd()); break;
            case 3: memset(img + at, rnd() & 1 ? 0xff : 0, (SIZE - at) < 64 ? SIZE - at : 64); break;
            case 4: put32(img, rnd() % 3 ? len + (rnd() % 64) - 32 : rnd()); break;
            case 5: if (at + 2 <= SIZE) put16(img + at, (uint16_t)rnd()); break;
            }
        }
        bool fixed = rnd() & 1;
        if (fixed) recrc(img, SIZE);
        m.reads = m.outside = 0;
        st = cdinfo_parse(&src, SHA, &o);
        if (m.outside || m.reads > 4000) { FAIL("seed %u: %ld reads, %ld outside the partition", seed, m.reads, m.outside); break; }
        if (!fixed && st == CDINFO_OK && memcmp(img, base, len)) {
            uint32_t l2; memcpy(&l2, img, 4);
            uint32_t c2; if (l2 >= 8 && l2 <= SIZE) { memcpy(&c2, img + l2 - 4, 4); if (c2 != esp_rom_crc32_le(0, img, l2 - 4)) FAIL("seed %u: a dump whose checksum fails read as whole", seed); }
        }
        ok += st == CDINFO_OK; bad += st == CDINFO_BAD; other += st == CDINFO_OTHER_FW; none += st == CDINFO_NONE;
    }
    printf("fuzz: cdinfo %d images (%d hostile fields): %ld whole, %ld bad, %ld another firmware's, %ld none; no read outside, every parse bounded\n",
           iters + evil, evil, ok, bad, other, none);
}

// ----- the store's open -----

typedef struct { uint8_t *img; uint32_t size; } fl_t;
static bool f_read(void *c, uint32_t a, void *b, size_t n) { fl_t *f = c; if (a > f->size || n > f->size - a) { fails++; printf("FAIL store read outside: %u+%zu\n", a, n); return false; } memcpy(b, f->img + a, n); return true; }
static bool f_write(void *c, uint32_t a, const void *b, size_t n) { fl_t *f = c; if (a > f->size || n > f->size - a) { fails++; printf("FAIL store write outside\n"); return false; } for (size_t i = 0; i < n; i++) f->img[a + i] &= ((const uint8_t *)b)[i]; return true; }
static bool f_erase(void *c, uint32_t a) { fl_t *f = c; if (a % 4096 || a > f->size - 4096) return false; memset(f->img + a, 0xff, 4096); return true; }

static void fuzz_store(int iters)
{
    enum { NS = 24, SZ = NS * 4096 };
    static uint8_t img[SZ], base[SZ];
    fl_t F = { img, SZ };
    part_t p = { f_read, f_write, f_erase, &F, SZ };
    // a real store first: transactions, singles, deletes, a clear, collection
    memset(img, 0xff, SZ);
    fstore_t *s = fstore_open(&p);
    static uint8_t v[3000];
    for (int i = 0; i < 300; i++) {
        char k[16], k2[16]; snprintf(k, 16, "k%d", i % 37); snprintf(k2, 16, "j%d", i % 11);
        memset(v, i, sizeof v);
        fstore_op_t ops[3] = { { FSTORE_PUT, k, v, (uint32_t)(i * 37 % 3000) }, { FSTORE_PUT, k2, v, 100 }, { FSTORE_DEL, "k3", NULL, 0 } };
        fstore_commit(s, i % 3 ? "a" : "b", 0, ops, 1 + i % 3);
        if (i % 97 == 0) { fstore_op_t c = { FSTORE_CLEAR, NULL, NULL, 0 }; fstore_commit(s, "b", 0, &c, 1); }
        if (i % 13 == 0) fstore_gc_idle(s, 1000);
    }
    fstore_close(s);
    memcpy(base, img, SZ);
    long opened = 0;
    for (int it = 0; it < iters; it++) {
        uint32_t seed = (uint32_t)rng;
        memcpy(img, base, SZ);
        int k = 1 + (int)(rnd() % 6);
        for (int j = 0; j < k; j++) {
            uint32_t sec = rnd() % NS, at = sec * 4096 + rnd() % 4096;
            switch (rnd() % 5) {
            case 0: img[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
            case 1: if (at + 4 <= SZ) put32(img + at, rnd() % 2 ? 0xffffffffu : rnd()); break;
            case 2: memset(img + sec * 4096 + 2048 * (rnd() % 2), 0xff, 2048); break;          // a half-erased sector
            case 3: memcpy(img + sec * 4096, img + (rnd() % NS) * 4096, 16); break;             // a header from elsewhere
            case 4: {                                                                           // a record with a valid CRC, hostile fields
                uint32_t off = 16 + (rnd() % 64) * 4, len = rnd() % 5 ? rnd() % 64 : rnd() % 4096;
                if (sec * 4096 + off + 12 + ((len + 3) & ~3u) > SZ || off + 12 + ((len + 3) & ~3u) > 4096) break;
                uint8_t *h = img + sec * 4096 + off;
                h[0] = (uint8_t)len; h[1] = (uint8_t)(len >> 8); h[2] = (uint8_t)(1 + rnd() % 6); h[3] = (uint8_t)(rnd() % 2);
                put32(h + 4, rnd() % 4 ? rnd() % 1000 : rnd());
                for (uint32_t i = 0; i < len; i++) h[12 + i] = (uint8_t)(rnd() % 3 ? rnd() % 40 : rnd());
                uint32_t crc = esp_rom_crc32_le(esp_rom_crc32_le(0, h, 8), h + 12, len);
                put32(h + 8, crc);
            } break;
            }
        }
        s = fstore_open(&p);
        if (!s) continue;
        opened++;
        // what's there reads, and it still takes a commit and reopens
        for (int i = 0; i < 37; i++) { char kk[16]; snprintf(kk, 16, "k%d", i); fstore_get(s, "a", kk, v, sizeof v); }
        int one = 1;
        fstore_op_t o = { FSTORE_PUT, "after", &one, 4 };
        int r = fstore_commit(s, "z", 0, &o, 1);
        fstore_close(s);
        s = fstore_open(&p);
        if (s && r == FIG_OK) { int got = 0; if (fstore_get(s, "z", "after", &got, 4) != 4 || got != 1) FAIL("seed %u: a commit after a damaged open didn't survive a reopen", seed); }
        fstore_close(s);
    }
    printf("fuzz: store %d damaged images opened (%ld opened, then a commit and a reopen each)\n", iters, opened);
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 20000;
    rng = argc > 2 ? strtoull(argv[2], NULL, 0) : 0x9E3779B97F4A7C15ull;
    fuzz_cdinfo(n * 5);
    fuzz_store(n / 10);
    printf("fuzz: %s\n", fails ? "FAILED" : "PASS");
    return fails ? 1 : 0;
}
