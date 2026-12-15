// figOS Link's durable store: a log of CRC'd records on a ring of 4 KB flash sectors (lk_store.h says what and why).
#include "lk_store.h"

#include <stdlib.h>
#include <string.h>

#if __has_include("esp_heap_caps.h")
#include "esp_heap_caps.h"
#define ALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM)
#define FREE(p) heap_caps_free(p)
#else
#define ALLOC(n) calloc(1, (n))
#define FREE(p) free(p)
#endif

#define MAGIC 0x4C534746u                // "FGSL"
#define FORMAT 1u
#define SHDR 16                          // a sector's header
#define RHDR 8                           // a record's header
#define RESERVE 3                        // sectors kept free for garbage collection itself
#define GC_SOON 6                        // lks_gc_step works while fewer than this are free
#define MARKER 0xA5

enum { R_PEER = 1, R_MSG, R_CHUNK, R_DROP, R_ERASE };
enum { S_UNKNOWN = 0, S_FREE, S_USED, S_DIRTY };   // S_UNKNOWN: its header reads erased; checked before use

typedef struct {
    bool used, deleted;
    char app[LKS_APP];
    uint8_t host[LKS_HOST];
    uint32_t ver, addr;
    lks_peer_t p;
    uint32_t rec_next;                   // tx_next as its record on flash has it
} peer_t;

typedef struct {
    bool used;
    char app[LKS_APP];
    uint8_t host[LKS_HOST];
    uint32_t stream, seq, off, addr;
    uint16_t len;
} chunk_t;

typedef struct { lks_msg_t m; uint32_t id; bool dropped, whole; } msg_t;   // whole: a file's chunks are all there

struct lks {
    lks_flash_t f;
    uint32_t nsec;
    uint32_t *sseq;                      // per sector: its sequence number (S_USED)
    uint8_t *sst;
    uint16_t *sfill;                     // where its records end
    int head;                            // the sector records go to (−1: none yet)
    bool sealed;                         // the head takes no more (a write failed or was torn)
    uint32_t next_sseq;
    peer_t peers[LKS_MAX_PEERS];
    msg_t *msgs;
    int nmsgs;
    uint32_t next_id;
    chunk_t *chunks;
    struct { bool used; uint32_t sector, seq; } marks[LKS_MAX_MARKS];
    struct { bool on; char app[LKS_APP]; uint8_t host[LKS_HOST]; uint32_t stream, seq, have; } pend;   // a file being written
    uint32_t writes, erases;
    uint32_t max_ver;                    // the highest PEER version ever seen: a re-created peer goes on from it
    bool reserve_ok;                     // this write may take the reserved sectors (GC, a peer's state)
    uint8_t buf[LKS_SECTOR];
    uint8_t vbuf[LKS_SECTOR];            // a written record read back             // a record being written or read
};

// ----- small helpers -----

static const uint32_t crc_table[256] = {   // (IEEE 802.3, reflected: zlib's), const: in flash, not internal RAM
    0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u,
    0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
    0x1DB71064u, 0x6AB020F2u, 0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
    0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u,
    0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u, 0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu,
    0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
    0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u, 0xCFBA9599u, 0xB8BDA50Fu,
    0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du,
    0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
    0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u,
    0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u,
    0x65B0D9C6u, 0x12B7E950u, 0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
    0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu,
    0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u, 0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u,
    0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
    0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u, 0xB7BD5C3Bu, 0xC0BA6CADu,
    0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u,
    0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
    0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u,
    0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u,
    0xD6D6A3E8u, 0xA1D1937Eu, 0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
    0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u,
    0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u, 0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu,
    0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
    0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu, 0x72076785u, 0x05005713u,
    0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u,
    0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
    0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u,
    0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu,
    0xAED16A4Au, 0xD9D65ADCu, 0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
    0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu,
    0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u, 0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du,
};
uint32_t lks_crc32(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static void put32(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static void put16(uint8_t *b, uint16_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static uint16_t get16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }
static uint32_t pad4(uint32_t n) { return (n + 3u) & ~3u; }
static bool all_ff(const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) if (b[i] != 0xff) return false; return true; }
static bool key_eq(const char *a1, const uint8_t *h1, const char *a2, const uint8_t *h2) { return !strncmp(a1, a2, LKS_APP) && !memcmp(h1, h2, LKS_HOST); }
static void key_set(char *app, uint8_t *host, const char *a, const uint8_t *h) { memset(app, 0, LKS_APP); strncpy(app, a, LKS_APP - 1); memcpy(host, h, LKS_HOST); }
static uint32_t sector_of(uint32_t addr) { return addr / LKS_SECTOR; }

static peer_t *peer_find(lks_t *s, const char *app, const uint8_t *host)
{
    for (int i = 0; i < LKS_MAX_PEERS; i++) if (s->peers[i].used && key_eq(s->peers[i].app, s->peers[i].host, app, host)) return &s->peers[i];
    return NULL;
}
static peer_t *peer_new(lks_t *s, const char *app, const uint8_t *host)
{
    for (int i = 0; i < LKS_MAX_PEERS; i++)
        if (!s->peers[i].used) { memset(&s->peers[i], 0, sizeof s->peers[i]); s->peers[i].used = true; key_set(s->peers[i].app, s->peers[i].host, app, host); return &s->peers[i]; }
    // full: reuse a tombstone that nothing on flash refers to any more
    return NULL;
}
static msg_t *msg_find(lks_t *s, const char *app, const uint8_t *host, uint32_t stream, uint32_t seq)
{
    for (int i = 0; i < s->nmsgs; i++) {
        lks_msg_t *m = &s->msgs[i].m;
        if (m->stream == stream && m->seq == seq && key_eq(m->app, m->host, app, host)) return &s->msgs[i];
    }
    return NULL;
}
static msg_t *msg_by_id(lks_t *s, uint32_t id) { for (int i = 0; i < s->nmsgs; i++) if (s->msgs[i].id == id) return &s->msgs[i]; return NULL; }
static chunk_t *chunk_find(lks_t *s, const char *app, const uint8_t *host, uint32_t stream, uint32_t seq, uint32_t off)
{
    for (int i = 0; i < LKS_MAX_CHUNKS; i++) {
        chunk_t *c = &s->chunks[i];
        if (c->used && c->stream == stream && c->seq == seq && c->off == off && key_eq(c->app, c->host, app, host)) return c;
    }
    return NULL;
}
static chunk_t *chunk_new(lks_t *s) { for (int i = 0; i < LKS_MAX_CHUNKS; i++) if (!s->chunks[i].used) { memset(&s->chunks[i], 0, sizeof s->chunks[i]); s->chunks[i].used = true; return &s->chunks[i]; } return NULL; }
static bool chunk_of(const chunk_t *c, const lks_msg_t *m) { return c->used && c->stream == m->stream && c->seq == m->seq && key_eq(c->app, c->host, m->app, m->host); }
static bool chunk_pending(const lks_t *s, const chunk_t *c) { return s->pend.on && c->stream == s->pend.stream && c->seq == s->pend.seq && key_eq(c->app, c->host, s->pend.app, s->pend.host); }

// a file's chunks cover 0…len with nothing missing
static bool file_whole(lks_t *s, const lks_msg_t *m)
{
    uint32_t at = 0;
    for (bool moved = true; moved && at < m->len;) {
        moved = false;
        for (int i = 0; i < LKS_MAX_CHUNKS; i++) if (chunk_of(&s->chunks[i], m) && s->chunks[i].off == at) { at += s->chunks[i].len; moved = true; break; }
    }
    return at == m->len;
}

// what's live, from the records: a message while its peer's state hasn't acknowledged it, no DROP names it, and (a
// file) all its chunks are there
static void relive(lks_t *s)
{
    for (int i = 0; i < s->nmsgs; i++) {
        lks_msg_t *m = &s->msgs[i].m;
        peer_t *p = peer_find(s, m->app, m->host);
        m->live = p && !p->deleted && m->stream == p->p.tx_stream && m->seq > p->p.tx_acked && !s->msgs[i].dropped &&
                  (!(m->flags & LKS_F_FILE) || s->msgs[i].whole);
    }
}

static uint32_t rec_size(uint32_t payload) { return pad4(RHDR + payload); }

// ----- sectors -----

static int free_count(const lks_t *s) { int n = 0; for (uint32_t i = 0; i < s->nsec; i++) n += s->sst[i] == S_FREE || s->sst[i] == S_UNKNOWN; return n; }

static bool erase_sector(lks_t *s, uint32_t i)
{
    s->erases++;
    if (!s->f.erase(s->f.ctx, i * LKS_SECTOR)) { s->sst[i] = S_DIRTY; return false; }
    s->sst[i] = S_FREE; s->sseq[i] = 0; s->sfill[i] = 0;
    return true;
}

// a sector to write to: erased (checked), its header written
static bool new_head(lks_t *s)
{
    // the last few erased sectors are garbage collection's (and a peer's state's): new data never takes them
    if (!s->reserve_ok && free_count(s) <= RESERVE) return false;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < s->nsec; i++) {
            if (pass == 0 ? s->sst[i] != S_FREE : s->sst[i] != S_UNKNOWN && s->sst[i] != S_DIRTY) continue;
            // not erased by this store since it opened: erased now (a sector that reads blank may hold bits a cut
            // erase or program left weak, which read 1 today and 0 tomorrow)
            if (s->sst[i] != S_FREE && !erase_sector(s, i)) continue;
            uint8_t h[SHDR];
            put32(h, MAGIC); put32(h + 4, s->next_sseq); put32(h + 8, FORMAT); put32(h + 12, lks_crc32(0, h, 12));
            s->writes++;
            if (!s->f.write(s->f.ctx, i * LKS_SECTOR, h, SHDR)) { s->sst[i] = S_DIRTY; continue; }
            s->sst[i] = S_USED; s->sseq[i] = s->next_sseq++; s->sfill[i] = SHDR;
            s->head = (int)i; s->sealed = false;
            return true;
        }
    return false;
}

// appends one record (the payload in up to three parts); its address, or 0
static uint32_t append(lks_t *s, uint8_t type, const void *a, size_t an, const void *b, size_t bn, const void *c, size_t cn)
{
    size_t n = an + bn + cn;
    if (n > LKS_REC_MAX) return 0;
    uint32_t sz = rec_size((uint32_t)n);
    if (s->head < 0 || s->sealed || s->sfill[s->head] + sz > LKS_SECTOR) if (!new_head(s)) return 0;
    uint8_t *r = s->buf;
    put16(r, (uint16_t)n); r[2] = type; r[3] = MARKER;
    if (an) memcpy(r + RHDR, a, an);
    if (bn) memcpy(r + RHDR + an, b, bn);
    if (cn) memcpy(r + RHDR + an + bn, c, cn);
    uint32_t crc = lks_crc32(0, r, 4);
    put32(r + 4, lks_crc32(crc, r + RHDR, n));
    uint32_t addr = (uint32_t)s->head * LKS_SECTOR + s->sfill[s->head];
    s->writes++;
    if (!s->f.write(s->f.ctx, addr, r, RHDR + n)) { s->sealed = true; return 0; }
    s->sfill[s->head] = (uint16_t)(s->sfill[s->head] + sz);
    // read back: a record that doesn't read as written is sealed off with its sector (the next one is written again)
    if (!s->f.read(s->f.ctx, addr, s->vbuf, RHDR + n) || memcmp(s->vbuf, r, RHDR + n)) { s->sealed = true; return 0; }
    return addr;
}

// ----- reading records -----

typedef struct { uint32_t addr; uint8_t type; uint16_t len; const uint8_t *p; } rec_t;

// the records of sector i in order (into s->buf), until the end or a torn one. Returns how many; sets *end and *torn.
typedef void (*rec_fn)(lks_t *s, const rec_t *r, void *ctx);
static bool walk(lks_t *s, uint32_t i, rec_fn fn, void *ctx, uint16_t *end, bool *torn)
{
    // a copy of the sector: callbacks may write records (garbage collection), which reuses s->buf
    uint8_t *sec = ALLOC(LKS_SECTOR);
    if (!sec) return false;
    bool ok = s->f.read(s->f.ctx, i * LKS_SECTOR, sec, LKS_SECTOR);
    uint32_t at = SHDR;
    bool t = false;
    while (ok && at + RHDR <= LKS_SECTOR) {
        const uint8_t *h = sec + at;
        if (all_ff(h, RHDR)) {           // the end: the rest must be erased too, or a write was torn there
            if (!all_ff(h, LKS_SECTOR - at)) t = true;
            break;
        }
        uint16_t n = get16(h);
        if (h[3] != MARKER || n > LKS_REC_MAX || at + RHDR + n > LKS_SECTOR) { t = true; break; }
        uint32_t crc = lks_crc32(lks_crc32(0, h, 4), h + RHDR, n);
        if (crc != get32(h + 4)) { t = true; break; }
        if (fn) fn(s, &(rec_t){ .addr = i * LKS_SECTOR + at, .type = h[2], .len = n, .p = h + RHDR }, ctx);
        at += rec_size(n);
    }
    FREE(sec);
    if (end) *end = (uint16_t)(at > LKS_SECTOR ? LKS_SECTOR : at);
    if (torn) *torn = t;
    return ok;
}

// ----- applying records (at open) -----

static void apply_mark(lks_t *s, const rec_t *r, void *ctx)
{
    (void)ctx;
    if (r->type != R_ERASE || r->len < 8) return;
    uint32_t sec = get32(r->p), seq = get32(r->p + 4);
    if (sec >= s->nsec || s->sst[sec] != S_USED || s->sseq[sec] != seq) return;   // done long ago (the sector was reused)
    s->sst[sec] = S_DIRTY;               // its erase was cut short: what's left in it is never read
}

typedef struct { int ndrops; struct { char app[LKS_APP]; uint8_t host[LKS_HOST]; uint32_t stream, seq; } *drops; } open_ctx_t;

static void parse_msg(const rec_t *r, lks_msg_t *m)
{
    const uint8_t *p = r->p;
    memset(m, 0, sizeof *m);
    memcpy(m->app, p, LKS_APP); m->app[LKS_APP - 1] = 0;
    memcpy(m->host, p + LKS_APP, LKS_HOST);
    p += LKS_APP + LKS_HOST;
    m->stream = get32(p); m->seq = get32(p + 4);
    m->kind = p[8]; m->flags = p[9];
    uint8_t pl = p[10];
    m->boot = get32(p + 12); m->up_deadline = get32(p + 16); m->utc_deadline = get32(p + 20);
    m->len = get32(p + 24); m->meta_len = get16(p + 28);
    if (pl >= LKS_PATH) pl = LKS_PATH - 1;
    memcpy(m->path, r->p + LKS_MSG_HDR, pl); m->path[pl] = 0;
    m->addr = r->addr;
    m->body = r->addr + RHDR + LKS_MSG_HDR + pl;
}
static bool msg_rec_ok(const rec_t *r)
{
    if (r->len < LKS_MSG_HDR) return false;
    const uint8_t *p = r->p + LKS_APP + LKS_HOST;
    uint32_t pl = p[10], len = get32(p + 24), ml = get16(p + 28);
    bool file = p[9] & LKS_F_FILE;
    // the queue reads a body into LKS_BODY_MAX bytes and a file's meta into LKS_META_MAX bytes: a damaged record must not overrun them
    if (file ? (ml > LKS_META_MAX || len > LKS_FILE_MAX) : len > LKS_BODY_MAX) return false;
    return pl >= 1 && pl < LKS_PATH && r->len == LKS_MSG_HDR + pl + (file ? ml : len);
}

static void apply(lks_t *s, const rec_t *r, void *ctx)
{
    open_ctx_t *o = ctx;
    const uint8_t *p = r->p;
    switch (r->type) {
    case R_PEER: {
        if (r->len < LKS_APP + LKS_HOST + 28) return;
        char app[LKS_APP]; memcpy(app, p, LKS_APP); app[LKS_APP - 1] = 0;
        const uint8_t *q = p + LKS_APP + LKS_HOST;
        uint32_t ver = get32(q);
        peer_t *e = peer_find(s, app, p + LKS_APP);
        if (e && ver < e->ver) return;   // an older version (a later one was read before: a copy moved forward)
        if (!e && !(e = peer_new(s, app, p + LKS_APP))) return;
        e->ver = ver; e->addr = r->addr; e->deleted = get32(q + 4) != 0;
        if (ver > s->max_ver) s->max_ver = ver;
        e->p = (lks_peer_t){ get32(q + 8), get32(q + 12), get32(q + 16), get32(q + 20), get32(q + 24) };
        e->rec_next = e->p.tx_next;
        break;
    }
    case R_MSG: {
        if (!msg_rec_ok(r)) return;
        lks_msg_t m;
        parse_msg(r, &m);
        msg_t *e = msg_find(s, m.app, m.host, m.stream, m.seq);
        if (e) { e->m.addr = m.addr; e->m.body = m.body; return; }   // a copy: the later one
        if (s->nmsgs >= LKS_MAX_MSGS) return;
        e = &s->msgs[s->nmsgs++];
        e->m = m; e->id = ++s->next_id; e->dropped = false;
        break;
    }
    case R_CHUNK: {
        if (r->len <= LKS_CHUNK_HDR) return;
        char app[LKS_APP]; memcpy(app, p, LKS_APP); app[LKS_APP - 1] = 0;
        const uint8_t *q = p + LKS_APP + LKS_HOST;
        uint32_t stream = get32(q), seq = get32(q + 4), off = get32(q + 8);
        chunk_t *c = chunk_find(s, app, p + LKS_APP, stream, seq, off);
        if (!c && !(c = chunk_new(s))) return;
        key_set(c->app, c->host, app, p + LKS_APP);
        c->stream = stream; c->seq = seq; c->off = off; c->addr = r->addr; c->len = (uint16_t)(r->len - LKS_CHUNK_HDR);
        break;
    }
    case R_DROP: {
        if (r->len < LKS_APP + LKS_HOST + 8 || !o || o->ndrops >= 2 * LKS_MAX_MSGS) return;
        memcpy(o->drops[o->ndrops].app, p, LKS_APP); o->drops[o->ndrops].app[LKS_APP - 1] = 0;
        memcpy(o->drops[o->ndrops].host, p + LKS_APP, LKS_HOST);
        o->drops[o->ndrops].stream = get32(p + LKS_APP + LKS_HOST);
        o->drops[o->ndrops].seq = get32(p + LKS_APP + LKS_HOST + 4);
        o->ndrops++;
        break;
    }
    default: break;                      // R_ERASE (read in the first pass), or a type from a later format: skipped
    }
}

static int cmp_seq_ctx(const lks_t *s, uint32_t a, uint32_t b) { return s->sseq[a] < s->sseq[b] ? -1 : s->sseq[a] > s->sseq[b]; }

lks_t *lks_open(const lks_flash_t *f)
{
    if (!f || f->size < 8 * LKS_SECTOR || f->size % LKS_SECTOR) return NULL;
    lks_t *s = ALLOC(sizeof *s);
    if (!s) return NULL;
    s->f = *f;
    s->nsec = f->size / LKS_SECTOR;
    s->sseq = ALLOC(s->nsec * sizeof *s->sseq);
    s->sst = ALLOC(s->nsec);
    s->sfill = ALLOC(s->nsec * sizeof *s->sfill);
    s->msgs = ALLOC(LKS_MAX_MSGS * sizeof *s->msgs);
    s->chunks = ALLOC(LKS_MAX_CHUNKS * sizeof *s->chunks);
    uint32_t *order = ALLOC(s->nsec * sizeof *order);
    open_ctx_t oc = { .drops = ALLOC(2 * LKS_MAX_MSGS * sizeof *oc.drops) };
    if (!s->sseq || !s->sst || !s->sfill || !s->msgs || !s->chunks || !order || !oc.drops) { FREE(order); FREE(oc.drops); lks_close(s); return NULL; }
    s->head = -1;
    s->next_sseq = 1;
    // the sectors' headers
    uint32_t nused = 0;
    for (uint32_t i = 0; i < s->nsec; i++) {
        uint8_t h[SHDR];
        if (!f->read(f->ctx, i * LKS_SECTOR, h, SHDR)) { FREE(order); FREE(oc.drops); lks_close(s); return NULL; }
        if (all_ff(h, SHDR)) { s->sst[i] = S_UNKNOWN; continue; }
        if (get32(h) != MAGIC || get32(h + 12) != lks_crc32(0, h, 12) || get32(h + 8) != FORMAT) { s->sst[i] = S_DIRTY; continue; }
        s->sst[i] = S_USED; s->sseq[i] = get32(h + 4);
        if (s->sseq[i] >= s->next_sseq) s->next_sseq = s->sseq[i] + 1;
        order[nused++] = i;
    }
    // oldest first (insertion sort: a few hundred at most)
    for (uint32_t a = 1; a < nused; a++)
        for (uint32_t b = a; b > 0 && cmp_seq_ctx(s, order[b - 1], order[b]) > 0; b--) { uint32_t t = order[b]; order[b] = order[b - 1]; order[b - 1] = t; }
    // first pass: erases that were cut short; second: everything else, in the order it was written
    for (uint32_t k = 0; k < nused; k++) walk(s, order[k], apply_mark, NULL, NULL, NULL);
    for (uint32_t k = 0; k < nused; k++) {
        uint32_t i = order[k];
        if (s->sst[i] != S_USED) continue;
        walk(s, i, apply, &oc, &s->sfill[i], NULL);   // (no sector takes more records after an open: a new head starts)
    }
    for (int d = 0; d < oc.ndrops; d++) {
        msg_t *m = msg_find(s, oc.drops[d].app, oc.drops[d].host, oc.drops[d].stream, oc.drops[d].seq);
        if (m) m->dropped = true;
    }
    FREE(order); FREE(oc.drops);
    for (int i = 0; i < s->nmsgs; i++) s->msgs[i].whole = (s->msgs[i].m.flags & LKS_F_FILE) && file_whole(s, &s->msgs[i].m);
    // a peer's next number never goes back: past every message of its stream that is on flash
    for (int i = 0; i < s->nmsgs; i++) {
        peer_t *p = peer_find(s, s->msgs[i].m.app, s->msgs[i].m.host);
        if (p && s->msgs[i].m.stream == p->p.tx_stream && s->msgs[i].m.seq >= p->p.tx_next) p->p.tx_next = s->msgs[i].m.seq + 1;
    }
    relive(s);
    for (uint32_t i = 0; i < s->nsec; i++) if (s->sst[i] == S_DIRTY) erase_sector(s, i);
    return s;
}

void lks_close(lks_t *s)
{
    if (!s) return;
    FREE(s->sseq); FREE(s->sst); FREE(s->sfill); FREE(s->msgs); FREE(s->chunks);
    FREE(s);
}

// ----- garbage collection -----

static bool rec_live(lks_t *s, const rec_t *r)
{
    const uint8_t *p = r->p;
    switch (r->type) {
    case R_PEER: {
        char app[LKS_APP]; memcpy(app, p, LKS_APP); app[LKS_APP - 1] = 0;
        peer_t *e = peer_find(s, app, p + LKS_APP);
        if (!e || e->addr != r->addr) return false;
        if (!e->deleted) return true;
        // a tombstone matters while anything of its peer is still on flash
        for (int i = 0; i < s->nmsgs; i++) if (key_eq(s->msgs[i].m.app, s->msgs[i].m.host, e->app, e->host) && sector_of(s->msgs[i].m.addr) != sector_of(r->addr)) return true;
        for (int i = 0; i < LKS_MAX_CHUNKS; i++) if (s->chunks[i].used && key_eq(s->chunks[i].app, s->chunks[i].host, e->app, e->host) && sector_of(s->chunks[i].addr) != sector_of(r->addr)) return true;
        return false;                    // nothing left: the tombstone goes with this sector (its slot when it's erased)
    }
    case R_MSG:
        for (int i = 0; i < s->nmsgs; i++) if (s->msgs[i].m.addr == r->addr) return s->msgs[i].m.live;
        return false;
    case R_CHUNK:
        for (int i = 0; i < LKS_MAX_CHUNKS; i++) {
            chunk_t *c = &s->chunks[i];
            if (!c->used || c->addr != r->addr) continue;
            if (chunk_pending(s, c)) return true;
            for (int k = 0; k < s->nmsgs; k++) if (s->msgs[k].m.live && chunk_of(c, &s->msgs[k].m)) return true;
            return false;
        }
        return false;
    case R_DROP: {
        char app[LKS_APP]; memcpy(app, p, LKS_APP); app[LKS_APP - 1] = 0;
        msg_t *m = msg_find(s, app, p + LKS_APP, get32(p + LKS_APP + LKS_HOST), get32(p + LKS_APP + LKS_HOST + 4));
        return m && sector_of(m->m.addr) != sector_of(r->addr);   // its message is still on flash elsewhere
    }
    case R_ERASE: {
        uint32_t sec = get32(p), seq = get32(p + 4);
        for (int i = 0; i < LKS_MAX_MARKS; i++) if (s->marks[i].used && s->marks[i].sector == sec && s->marks[i].seq == seq) return true;
        return false;
    }
    }
    return false;
}

static void gc_copy(lks_t *s, const rec_t *r, void *ctx)
{
    bool *failed = ctx;
    if (*failed || !rec_live(s, r)) return;
    uint32_t a = append(s, r->type, r->p, r->len, NULL, 0, NULL, 0);
    if (!a) { *failed = true; return; }
    // the index follows the record to its new place
    switch (r->type) {
    case R_PEER: for (int i = 0; i < LKS_MAX_PEERS; i++) if (s->peers[i].used && s->peers[i].addr == r->addr) s->peers[i].addr = a; break;
    case R_MSG: for (int i = 0; i < s->nmsgs; i++) if (s->msgs[i].m.addr == r->addr) { s->msgs[i].m.body += a - r->addr; s->msgs[i].m.addr = a; } break;
    case R_CHUNK: for (int i = 0; i < LKS_MAX_CHUNKS; i++) if (s->chunks[i].used && s->chunks[i].addr == r->addr) s->chunks[i].addr = a; break;
    default: break;
    }
}

// what was in sector i is gone from the index (dead messages, chunks, marks)
static void forget_sector(lks_t *s, uint32_t i)
{
    int k = 0;
    for (int j = 0; j < s->nmsgs; j++) {
        if (sector_of(s->msgs[j].m.addr) == i) continue;     // dead (a live one was moved)
        s->msgs[k++] = s->msgs[j];
    }
    s->nmsgs = k;
    for (int j = 0; j < LKS_MAX_CHUNKS; j++) if (s->chunks[j].used && sector_of(s->chunks[j].addr) == i) s->chunks[j].used = false;
    for (int j = 0; j < LKS_MAX_MARKS; j++) if (s->marks[j].used && s->marks[j].sector == i) s->marks[j].used = false;
    // tombstones whose record was in it and that nothing refers to any more (versions go on from max_ver)
    for (int j = 0; j < LKS_MAX_PEERS; j++) if (s->peers[j].used && s->peers[j].deleted && sector_of(s->peers[j].addr) == i) s->peers[j].used = false;
}

// one sector, the oldest: what's live in it copied to the head, an ERASE record, the erase
static bool gc_one_(lks_t *s);
static bool gc_one(lks_t *s) { bool was = s->reserve_ok; s->reserve_ok = true; bool r = gc_one_(s); s->reserve_ok = was; return r; }
static bool gc_one_(lks_t *s)
{
    int victim = -1;
    for (uint32_t i = 0; i < s->nsec; i++)
        if (s->sst[i] == S_USED && (int)i != s->head && (victim < 0 || s->sseq[i] < s->sseq[victim])) victim = (int)i;
    if (victim < 0) return false;
    bool failed = false;
    if (!walk(s, (uint32_t)victim, gc_copy, &failed, NULL, NULL) || failed) return false;
    int m = -1;
    for (int j = 0; j < LKS_MAX_MARKS; j++) if (!s->marks[j].used) { m = j; break; }
    if (m < 0) return false;
    s->marks[m].used = true; s->marks[m].sector = (uint32_t)victim; s->marks[m].seq = s->sseq[victim];
    uint8_t e[8];
    put32(e, (uint32_t)victim); put32(e + 4, s->sseq[victim]);
    if (!append(s, R_ERASE, e, 8, NULL, 0, NULL, 0)) { s->marks[m].used = false; return false; }
    forget_sector(s, (uint32_t)victim);
    erase_sector(s, (uint32_t)victim);   // if this fails the mark stays and the sector is dirty: erased at the next open
    if (s->sst[victim] == S_FREE) s->marks[m].used = false;
    return true;
}

// before a write that may need a new sector: free some when few are left. At most a few sectors (an erase is ~45 ms
// on the board): if that isn't enough the write fails (FULL), and lks_gc_step goes on between frames.
static void make_room(lks_t *s)
{
    for (int n = 0; n < 3 && free_count(s) <= RESERVE; n++) if (!gc_one(s)) break;
}

// entries for what's dead but still on flash (acknowledged, dropped): the index's room, freed by collecting
static int zombies(const lks_t *s) { int n = 0; for (int i = 0; i < s->nmsgs; i++) n += !s->msgs[i].m.live; return n; }
static int chunks_used(const lks_t *s) { int n = 0; for (int i = 0; i < LKS_MAX_CHUNKS; i++) n += s->chunks[i].used; return n; }

bool lks_gc_step(lks_t *s)
{
    if (!s) return false;
    // flash running low, or the index filling with what's dead (acknowledged, dropped) but still on flash
    if (free_count(s) < GC_SOON || (s->nmsgs > LKS_MAX_MSGS / 4 && zombies(s) > LKS_MAX_MSGS / 8) || chunks_used(s) > LKS_MAX_CHUNKS / 2)
        return gc_one(s);
    return false;
}
int lks_free_sectors(const lks_t *s) { return s ? free_count(s) : 0; }

// ----- what callers use -----

uint32_t lks_used(const lks_t *s, const char *app)
{
    uint32_t n = 0;
    for (int i = 0; s && i < s->nmsgs; i++) {
        const lks_msg_t *m = &s->msgs[i].m;
        if (!m->live || (app && strncmp(m->app, app, LKS_APP))) continue;
        n += rec_size(LKS_MSG_HDR + (uint32_t)strlen(m->path) + (m->flags & LKS_F_FILE ? m->meta_len : m->len));
        if (m->flags & LKS_F_FILE) n += m->len + (m->len / LKS_CHUNK_MAX + 1) * rec_size(LKS_CHUNK_HDR);
    }
    return n;
}

uint32_t lks_room(const lks_t *s)
{
    if (!s) return 0;
    // what fits without the reserve: the free sectors past it, less one for a record's waste at a sector's end; what
    // dead records hold comes back as garbage collection frees sectors (between frames), not counted here
    int f = free_count(s) - RESERVE - 1;
    uint32_t r = f > 0 ? (uint32_t)f * (LKS_SECTOR - SHDR) / 2 : 0;   // (halved: records don't fill sectors whole)
    if (s->head >= 0 && !s->sealed) r += LKS_SECTOR - s->sfill[s->head];
    return r;
}

bool lks_peer_get(lks_t *s, const char *app, const uint8_t host[LKS_HOST], lks_peer_t *out)
{
    peer_t *e = s ? peer_find(s, app, host) : NULL;
    if (!e || e->deleted) return false;
    *out = e->p;
    return true;
}

static bool peer_write(lks_t *s, const char *app, const uint8_t *host, const lks_peer_t *p, bool deleted)
{
    peer_t *e = peer_find(s, app, host);
    if (!e && deleted) return true;      // nothing to forget
    if (!e && !(e = peer_new(s, app, host))) return false;
    make_room(s);
    uint8_t b[LKS_APP + LKS_HOST + 28];
    key_set((char *)b, b + LKS_APP, app, host);
    uint8_t *q = b + LKS_APP + LKS_HOST;
    lks_peer_t z = { 0 };
    if (!p) p = &z;
    uint32_t ver = (e->ver > s->max_ver ? e->ver : s->max_ver) + 1;
    put32(q, ver); put32(q + 4, deleted); put32(q + 8, p->tx_stream); put32(q + 12, p->tx_next); put32(q + 16, p->tx_acked);
    put32(q + 20, p->rx_stream); put32(q + 24, p->rx_high);
    s->reserve_ok = true;                // a peer's state (an ACK's high mark) may take the reserve
    uint32_t a = append(s, R_PEER, b, sizeof b, NULL, 0, NULL, 0);
    s->reserve_ok = false;
    if (!a) { if (!e->ver) e->used = false; return false; }
    e->ver = ver; s->max_ver = ver; e->addr = a; e->deleted = deleted; e->p = *p; e->rec_next = p->tx_next;
    relive(s);
    return true;
}

bool lks_peer_put(lks_t *s, const char *app, const uint8_t host[LKS_HOST], const lks_peer_t *p) { return s && app && p && peer_write(s, app, host, p, false); }

bool lks_peer_delete(lks_t *s, const char *app, const uint8_t host[LKS_HOST])
{
    if (!s) return false;
    if (app) return peer_write(s, app, host, NULL, true);
    bool ok = true;
    for (int i = 0; i < LKS_MAX_PEERS; i++) {
        peer_t *e = &s->peers[i];
        if (!e->used || e->deleted || memcmp(e->host, host, LKS_HOST)) continue;
        char app2[LKS_APP];
        memcpy(app2, e->app, LKS_APP);
        ok &= peer_write(s, app2, host, NULL, true);
    }
    return ok;
}

static void msg_head(uint8_t *b, const lks_msg_t *m, uint8_t pl)
{
    memset(b, 0, LKS_MSG_HDR);
    key_set((char *)b, b + LKS_APP, m->app, m->host);
    uint8_t *p = b + LKS_APP + LKS_HOST;
    put32(p, m->stream); put32(p + 4, m->seq);
    p[8] = m->kind; p[9] = m->flags; p[10] = pl; p[11] = 0;
    put32(p + 12, m->boot); put32(p + 16, m->up_deadline); put32(p + 20, m->utc_deadline);
    put32(p + 24, m->len); put16(p + 28, m->meta_len);
}

static int msg_write(lks_t *s, const lks_msg_t *m, const void *tail, size_t tn)
{
    size_t pl = strnlen(m->path, LKS_PATH);
    peer_t *p = peer_find(s, m->app, m->host);
    for (int n = 0; n < 3 && s->nmsgs >= LKS_MAX_MSGS && zombies(s); n++) gc_one(s);   // room in the index
    if (!p || p->deleted || m->stream != p->p.tx_stream || pl < 1 || pl >= LKS_PATH || s->nmsgs >= LKS_MAX_MSGS) return -1;
    if (LKS_MSG_HDR + pl + tn > LKS_REC_MAX) return -1;
    if (msg_find(s, m->app, m->host, m->stream, m->seq)) return -1;   // a number is never used twice
    make_room(s);
    uint8_t h[LKS_MSG_HDR];
    msg_head(h, m, (uint8_t)pl);
    uint32_t a = append(s, R_MSG, h, sizeof h, m->path, pl, tail, tn);
    if (!a) return -1;
    msg_t *e = &s->msgs[s->nmsgs++];
    e->m = *m;
    e->m.path[pl] = 0;
    e->m.addr = a; e->m.body = a + RHDR + LKS_MSG_HDR + (uint32_t)pl;
    e->m.sent = false;
    e->id = ++s->next_id; e->dropped = false;
    e->whole = (m->flags & LKS_F_FILE) && file_whole(s, &e->m);
    if (m->seq >= p->p.tx_next) p->p.tx_next = m->seq + 1;      // (in memory; the record's seq keeps it after a restart)
    relive(s);
    return s->nmsgs - 1;
}

int lks_msg_add(lks_t *s, const lks_msg_t *m, const void *body)
{
    if (!s || !m || (m->flags & LKS_F_FILE) || m->len > LKS_BODY_MAX || (m->len && !body)) return -1;
    return msg_write(s, m, body, m->len);
}

bool lks_file_begin(lks_t *s, const char *app, const uint8_t host[LKS_HOST], uint32_t stream, uint32_t seq)
{
    if (!s || s->pend.on) return false;
    s->pend.on = true;
    key_set(s->pend.app, s->pend.host, app, host);
    s->pend.stream = stream; s->pend.seq = seq; s->pend.have = 0;
    return true;
}

bool lks_file_chunk(lks_t *s, uint32_t offset, const void *data, size_t n)
{
    if (!s || !s->pend.on || offset != s->pend.have || !n || n > LKS_CHUNK_MAX || offset + n > LKS_FILE_MAX) return false;
    int slots = 0;
    for (int i = 0; i < LKS_MAX_CHUNKS; i++) slots += !s->chunks[i].used;
    if (!slots) return false;
    make_room(s);
    uint8_t h[LKS_CHUNK_HDR];
    key_set((char *)h, h + LKS_APP, s->pend.app, s->pend.host);
    put32(h + LKS_APP + LKS_HOST, s->pend.stream); put32(h + LKS_APP + LKS_HOST + 4, s->pend.seq); put32(h + LKS_APP + LKS_HOST + 8, offset);
    uint32_t a = append(s, R_CHUNK, h, sizeof h, data, n, NULL, 0);
    if (!a) return false;
    chunk_t *c = chunk_new(s);
    if (!c) return false;
    key_set(c->app, c->host, s->pend.app, s->pend.host);
    c->stream = s->pend.stream; c->seq = s->pend.seq; c->off = offset; c->len = (uint16_t)n; c->addr = a;
    s->pend.have += (uint32_t)n;
    return true;
}

int lks_file_commit(lks_t *s, const lks_msg_t *m, const void *meta)
{
    if (!s || !s->pend.on || !m || !(m->flags & LKS_F_FILE) || m->len != s->pend.have || !m->len || m->meta_len > LKS_META_MAX ||
        m->stream != s->pend.stream || m->seq != s->pend.seq || !key_eq(m->app, m->host, s->pend.app, s->pend.host)) return -1;
    int i = msg_write(s, m, meta, m->meta_len);
    if (i >= 0) s->pend.on = false;
    return i;
}

void lks_file_abort(lks_t *s)
{
    if (!s || !s->pend.on) return;
    s->pend.on = false;                  // its chunks are garbage now (no MSG names them)
}

bool lks_msg_drop(lks_t *s, int i)
{
    if (!s || i < 0 || i >= s->nmsgs) return false;
    msg_t *e = &s->msgs[i];
    if (e->dropped) return true;
    uint8_t b[LKS_APP + LKS_HOST + 8];
    char app[LKS_APP]; uint8_t host[LKS_HOST];
    uint32_t stream = e->m.stream, seq = e->m.seq;
    memcpy(app, e->m.app, LKS_APP); memcpy(host, e->m.host, LKS_HOST);
    // its number must outlive it: once the DROP and the message are collected, only the peer's record keeps it
    peer_t *p = peer_find(s, app, host);
    if (p && !p->deleted && stream == p->p.tx_stream && seq >= p->rec_next) {
        lks_peer_t q = p->p;
        if (q.tx_next <= seq) q.tx_next = seq + 1;
        if (!peer_write(s, app, host, &q, false)) return false;
    }
    make_room(s);                        // (may move records: find it again after)
    key_set((char *)b, b + LKS_APP, app, host);
    put32(b + LKS_APP + LKS_HOST, stream); put32(b + LKS_APP + LKS_HOST + 4, seq);
    if (!append(s, R_DROP, b, sizeof b, NULL, 0, NULL, 0)) return false;
    msg_t *m = msg_find(s, app, host, stream, seq);
    if (m) { m->dropped = true; m->m.live = false; }
    return true;
}

int lks_msg_count(const lks_t *s) { return s ? s->nmsgs : 0; }
lks_msg_t *lks_msg_at(lks_t *s, int i) { return s && i >= 0 && i < s->nmsgs ? &s->msgs[i].m : NULL; }

bool lks_read(lks_t *s, int i, uint32_t off, void *buf, size_t n)
{
    lks_msg_t *m = lks_msg_at(s, i);
    if (!m || off + n > m->len) return false;
    if (!(m->flags & LKS_F_FILE)) return s->f.read(s->f.ctx, m->body + off, buf, n);
    uint8_t *out = buf;
    while (n) {
        const chunk_t *c = NULL;
        for (int k = 0; k < LKS_MAX_CHUNKS; k++) if (chunk_of(&s->chunks[k], m) && s->chunks[k].off <= off && off < s->chunks[k].off + s->chunks[k].len) { c = &s->chunks[k]; break; }
        if (!c) return false;
        uint32_t in = off - c->off, take = c->len - in;
        if (take > n) take = (uint32_t)n;
        if (!s->f.read(s->f.ctx, c->addr + RHDR + LKS_CHUNK_HDR + in, out, take)) return false;
        out += take; off += take; n -= take;
    }
    return true;
}

bool lks_read_meta(lks_t *s, int i, void *buf, size_t n)
{
    lks_msg_t *m = lks_msg_at(s, i);
    return m && (m->flags & LKS_F_FILE) && n <= m->meta_len && s->f.read(s->f.ctx, m->body, buf, n);
}

void lks_stats(const lks_t *s, int *used, int *free, uint32_t *writes, uint32_t *erases)
{
    int u = 0;
    for (uint32_t i = 0; s && i < s->nsec; i++) u += s->sst[i] == S_USED;
    if (used) *used = u;
    if (free) *free = s ? free_count(s) : 0;
    if (writes) *writes = s ? s->writes : 0;
    if (erases) *erases = s ? s->erases : 0;
}
