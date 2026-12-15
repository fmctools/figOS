// See cdinfo.h. The layout (ESP-IDF 5.5, core dump in ELF, CRC-32): a 24-byte header (its first word the dump's length,
// the checksum included), then an ELF32 core file whose PT_NOTE segment holds the notes: type 677 (ESP_EXTRA_INFO: the
// crashed task's TCB first, the interrupt flag last) and type 8266 (ESP_CORE_DUMP_INFO: a version word, then the ELF's
// SHA-256 as a string); the last 4 bytes the CRC-32 (zlib's, esp_rom_crc32_le from 0) of everything before them.
#include "cdinfo.h"

#include <string.h>

#include "esp_rom_crc.h"

#define HDR 24
#define EHDR 52
#define PHDR 32
#define CK 4
#define NOTE_EXTRA 677
#define NOTE_INFO 8266

/// n bytes at `at`, inside [0, lim): bounds by subtraction (no sum can wrap).
static bool rd(const cdinfo_src_t *s, uint32_t lim, uint32_t at, void *b, uint32_t n)
{
    return lim <= s->size && at <= lim && n <= lim - at && s->read(s->ctx, at, b, n);
}

bool cdinfo_id(const cdinfo_src_t *s, uint32_t *size, uint32_t *crc)
{
    uint32_t len = 0;
    if (!s || !rd(s, s->size, 0, &len, 4)) return false;
    if (len == 0xFFFFFFFFu || len < HDR + EHDR + CK || len > s->size) return false;
    if (!rd(s, s->size, len - CK, crc, 4)) return false;
    *size = len;
    return true;
}

static bool hexs(const char *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return false; return true; }

cdinfo_status_t cdinfo_parse(const cdinfo_src_t *s, const char *fw_sha, cdinfo_t *o)
{
    memset(o, 0, sizeof *o);
    uint32_t len, stored;
    if (!cdinfo_id(s, &len, &stored)) {
        uint32_t w = 0xFFFFFFFFu;
        if (s && rd(s, s->size, 0, &w, 4) && w != 0xFFFFFFFFu) return CDINFO_BAD;   // something, not a dump
        return CDINFO_NONE;
    }
    o->size = len; o->crc = stored;
    // the checksum, over everything before it (1 KB at a time, on the stack: the boot's task has 16 KB)
    uint8_t buf[1024];
    uint32_t crc = 0;
    for (uint32_t at = 0; at < len - CK;) {
        uint32_t n = len - CK - at < sizeof buf ? len - CK - at : (uint32_t)sizeof buf;
        if (!rd(s, len - CK, at, buf, n)) return CDINFO_BAD;
        crc = esp_rom_crc32_le(crc, buf, n);
        at += n;
    }
    if (crc != stored) return CDINFO_BAD;
    // the ELF: its extent is [HDR, len − CK); every offset below is relative to it
    const uint32_t elen = len - CK - HDR;
    uint8_t eh[EHDR];
    if (!rd(s, len - CK, HDR, eh, EHDR)) return CDINFO_BAD;
    uint16_t etype, emach, ehsize, phentsize, phnum;
    uint32_t phoff, ever;
    memcpy(&etype, eh + 16, 2); memcpy(&emach, eh + 18, 2); memcpy(&ever, eh + 20, 4); memcpy(&phoff, eh + 28, 4);
    memcpy(&ehsize, eh + 40, 2); memcpy(&phentsize, eh + 42, 2); memcpy(&phnum, eh + 44, 2);
    if (memcmp(eh, "\x7f" "ELF", 4) || eh[4] != 1 /* 32-bit */ || eh[5] != 1 /* little-endian */ || eh[6] != 1 ||
        etype != 4 /* ET_CORE */ || emach != 94 /* EM_XTENSA */ || ever != 1 || ehsize != EHDR || phentsize != PHDR ||
        phnum == 0 || phnum > 256)
        return CDINFO_BAD;
    if (phoff > elen || (uint32_t)phnum * PHDR > elen - phoff) return CDINFO_BAD;
    bool extra = false, info = false;
    for (uint32_t i = 0; i < phnum; i++) {
        uint32_t ph[8];
        if (!rd(s, len - CK, HDR + phoff + i * PHDR, ph, PHDR)) return CDINFO_BAD;
        if (ph[0] != 4) continue;                                   // PT_NOTE
        uint32_t off = ph[1], fsz = ph[4];
        if (off > elen || fsz > elen - off) return CDINFO_BAD;
        uint32_t pos = off, end = off + fsz;                        // (≤ elen: no wrap)
        while (end - pos >= 12) {                                   // each note moves pos by ≥ 12: bounded
            uint32_t nh[3];                                         // namesz, descsz, type
            if (!rd(s, len - CK, HDR + pos, nh, 12)) return CDINFO_BAD;
            if (nh[0] > 64 || nh[1] > 4096) return CDINFO_BAD;
            uint32_t nal = (nh[0] + 3) & ~3u, dal = (nh[1] + 3) & ~3u;
            if (nal > end - pos - 12) return CDINFO_BAD;
            uint32_t name = pos + 12, desc = name + nal;
            if (nh[1] > end - desc) return CDINFO_BAD;
            char nm[65] = { 0 };
            if (nh[0] && !rd(s, len - CK, HDR + name, nm, nh[0])) return CDINFO_BAD;
            if (nh[2] == NOTE_EXTRA && !strcmp(nm, "ESP_EXTRA_INFO")) {
                if (nh[1] < 8) return CDINFO_BAD;
                uint32_t isr;
                if (!rd(s, len - CK, HDR + desc, &o->tcb, 4) || !rd(s, len - CK, HDR + desc + nh[1] - 4, &isr, 4)) return CDINFO_BAD;
                o->isr = isr != 0;
                extra = true;
            } else if (nh[2] == NOTE_INFO && !strcmp(nm, "ESP_CORE_DUMP_INFO")) {
                if (nh[1] < 4 + 8) return CDINFO_BAD;
                uint32_t n = nh[1] - 4 < 64 ? nh[1] - 4 : 64;
                if (!rd(s, len - CK, HDR + desc + 4, o->sha, n)) return CDINFO_BAD;
                o->sha[n] = 0;
                uint32_t k = 0;
                while (k < n && o->sha[k] && hexs(o->sha + k, 1)) k++;
                o->sha[k] = 0;
                if (k < 8) return CDINFO_BAD;                       // not a SHA-256 in hex
                info = true;
            }
            uint32_t adv = desc - pos + (dal <= end - desc ? dal : end - desc);
            pos += adv;
        }
    }
    if (!extra || !info) return CDINFO_BAD;
    size_t a = strlen(o->sha), b = fw_sha ? strlen(fw_sha) : 0, m = a < b ? a : b;
    if (m < 8 || strncmp(o->sha, fw_sha, m)) return CDINFO_OTHER_FW;
    return CDINFO_OK;
}

#ifndef HOST
#include "esp_app_desc.h"
#include "esp_partition.h"

static bool p_read(void *c, uint32_t at, void *b, uint32_t n) { return esp_partition_read(c, at, b, n) == ESP_OK; }

bool cdinfo_partition(cdinfo_src_t *out)
{
    const esp_partition_t *P = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!P) return false;
    *out = (cdinfo_src_t){ .read = p_read, .ctx = (void *)P, .size = (uint32_t)P->size };
    return true;
}

void cdinfo_fw_sha(char out[65])
{
    const esp_app_desc_t *d = esp_app_get_description();
    for (int i = 0; i < 32; i++) { static const char H[] = "0123456789abcdef"; out[2 * i] = H[d->app_elf_sha256[i] >> 4]; out[2 * i + 1] = H[d->app_elf_sha256[i] & 15]; }
    out[64] = 0;
}
#else
bool cdinfo_partition(cdinfo_src_t *out) { (void)out; return false; }
void cdinfo_fw_sha(char out[65]) { memset(out, 0, 65); }
#endif

cdinfo_status_t cdinfo_read(cdinfo_t *o)
{
    cdinfo_src_t s;
    char fw[65];
    memset(o, 0, sizeof *o);
    if (!cdinfo_partition(&s)) return CDINFO_NONE;
    cdinfo_fw_sha(fw);
    return cdinfo_parse(&s, fw, o);
}
