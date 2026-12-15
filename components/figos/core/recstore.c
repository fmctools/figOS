// See recstore.h.
#include "recstore.h"

#include <string.h>

#include "esp_heap_caps.h"

#define MAGIC 0x43455246u                 // "FREC"
#define HDR 16                            // magic, seq, len (+ pad), crc

static uint32_t crc32(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}
static uint32_t rec_crc(uint32_t seq, uint32_t len, const void *payload)
{
    uint32_t h[2] = { seq, len };
    return crc32(crc32(0, h, sizeof h), payload, len);
}
static uint32_t padded(uint32_t n) { return (n + 3) & ~3u; }

bool rec_open(recstore_t *r, const part_t *p)
{
    uint8_t *keep = r->scratch;
    memset(r, 0, sizeof *r);
    r->p = *p;
    r->sector = -1;
    r->scratch = keep ? keep : heap_caps_malloc(HDR + REC_MAX, MALLOC_CAP_SPIRAM);
    if (p->size < 2 * PART_SECTOR || !r->scratch) return false;
    uint8_t *buf = r->scratch;
    for (int s = 0; s < 2; s++) {
        uint32_t base = s * PART_SECTOR, off = 0;
        while (off + HDR <= PART_SECTOR) {
            uint32_t h[4];
            if (!p->read(p->ctx, base + off, h, HDR)) return false;
            if (h[0] == 0xFFFFFFFFu && h[1] == 0xFFFFFFFFu && h[2] == 0xFFFFFFFFu && h[3] == 0xFFFFFFFFu) break;   // the end
            uint32_t len = h[2];
            if (h[0] != MAGIC || len > REC_MAX || off + HDR + padded(len) > PART_SECTOR) { r->sealed[s] = true; break; }
            if (!p->read(p->ctx, base + off + HDR, buf, len)) return false;
            if (rec_crc(h[1], len, buf) != h[3]) { r->sealed[s] = true; break; }   // torn: nothing after it is trusted
            if (r->sector < 0 || h[1] > r->seq) { r->seq = h[1]; r->sector = s; }
            off += HDR + padded(len);
        }
        r->end[s] = off;
    }
    return true;
}

int rec_read(recstore_t *r, void *buf, size_t cap)
{
    if (r->sector < 0) return -1;
    uint32_t base = r->sector * PART_SECTOR, off = 0;
    while (off + HDR <= r->end[r->sector]) {          // the copy with the newest seq in its sector
        uint32_t h[4];
        if (!r->p.read(r->p.ctx, base + off, h, HDR)) return -1;
        if (h[1] == r->seq) {
            size_t n = h[2] < cap ? h[2] : cap;
            if (!r->p.read(r->p.ctx, base + off + HDR, buf, n)) return -1;
            return (int)h[2];
        }
        off += HDR + padded(h[2]);
    }
    return -1;
}

static bool append(recstore_t *r, int s, const void *buf, size_t n)
{
    uint32_t need = HDR + padded((uint32_t)n);
    uint32_t seq = r->seq + 1;
    uint32_t h[4] = { MAGIC, seq, (uint32_t)n, rec_crc(seq, (uint32_t)n, buf) };
    uint32_t at = s * PART_SECTOR + r->end[s];
    // the header first: a cut anywhere after it leaves a copy whose CRC fails (the sector is then sealed), a cut inside
    // it a header that isn't one; either way the copy before is still the newest
    bool ok = r->p.write(r->p.ctx, at, h, HDR) && r->p.write(r->p.ctx, at + HDR, buf, n);
    r->writes++;
    r->end[s] += need;
    if (ok) {                                          // read back: a copy is good only once it reads back whole
        uint8_t *back = r->scratch;
        uint32_t hb[4];
        ok = r->p.read(r->p.ctx, at, hb, HDR) && r->p.read(r->p.ctx, at + HDR, back, n) && !memcmp(hb, h, HDR) &&
             rec_crc(seq, (uint32_t)n, back) == h[3];
    }
    if (!ok) { r->sealed[s] = true; return false; }
    r->seq = seq; r->sector = s;
    return true;
}

bool rec_write(recstore_t *r, const void *buf, size_t n)
{
    if (n > REC_MAX) return false;
    uint32_t need = HDR + padded((uint32_t)n);
    for (int tries = 0; tries < 2; tries++) {
        int s = r->sector < 0 ? 0 : r->sector;
        if (r->sealed[s] || r->end[s] + need > PART_SECTOR) {
            s = 1 - s;                                 // the other sector: never the one holding the newest copy
            if (r->sealed[s] || r->end[s] + need > PART_SECTOR || tries) {
                if (!r->p.erase(r->p.ctx, s * PART_SECTOR)) return false;
                r->erases++;
                r->end[s] = 0; r->sealed[s] = false;
            }
        }
        if (append(r, s, buf, n)) return true;
    }
    return false;
}
