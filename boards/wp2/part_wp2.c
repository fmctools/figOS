// part.h on the watch (in place of core/part.c): figOS's flash partitions are files on the NAND's writable FAT,
// /NAND:/wp2apps/<file>, made at their full size all 0xFF (an erased NOR) and then read and written in place through
// the stock's fs (wp2_file_io, which closes the file after each call: what it answered is on the NAND). The store and
// the system record only ever write into erased space, so a plain write is the NOR write they expect.
// Labels the watch has nothing for (Wi-Fi's NVS, Link's figstore, the core dump) open as empty: size 0, so a reset's
// erase of them passes with nothing to do.
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "part.h"
#include "wp2.h"

static const char *TAG = "part";
#define CHUNK 4096u

// 8.3 names: the stock FAT may have no long names
static const struct { const char *label, *path; uint32_t size; } PARTS[] = {
    { "sysrec", "/NAND:/wp2apps/FREC.bin", 0x2000 },        // recovery's record (sys/recovery.c)
    { "storage", "/NAND:/wp2apps/FSTORE.bin", 0x200000 },   // the apps' store: their data, installed apps' modules
    // ponytail: 2 MB of the 10 MB FAT; grow it only by a new file (the store's layout is per size)
};
#define NPARTS (sizeof PARTS / sizeof PARTS[0])

static int find(const char *label)
{
    for (size_t i = 0; i < NPARTS; i++) if (!strcmp(PARTS[i].label, label)) return (int)i;
    return -1;
}

static bool p_read(void *c, uint32_t a, void *b, size_t n)
{
    int i = (int)(intptr_t)c - 1;
    return a + n <= PARTS[i].size && wp2_file_io(PARTS[i].path, a, b, (uint32_t)n, false) == (int)n;
}
static bool p_write(void *c, uint32_t a, const void *b, size_t n)
{
    int i = (int)(intptr_t)c - 1;
    return a + n <= PARTS[i].size && wp2_file_io(PARTS[i].path, a, (void *)b, (uint32_t)n, true) == (int)n;
}
// 0xFF over [a, a + n): erase, and how a new file gets its size
static bool fill(int i, uint32_t a, uint32_t n)
{
    uint8_t *ff = malloc(CHUNK);
    if (!ff) return false;
    memset(ff, 0xff, CHUNK);
    bool ok = true;
    for (uint32_t at = a; ok && at < a + n; at += CHUNK) {
        uint32_t k = a + n - at < CHUNK ? a + n - at : CHUNK;
        ok = wp2_file_io(PARTS[i].path, at, ff, k, true) == (int)k;
    }
    free(ff);
    return ok;
}
static bool p_erase(void *c, uint32_t a)
{
    int i = (int)(intptr_t)c - 1;
    return a % PART_SECTOR == 0 && a + PART_SECTOR <= PARTS[i].size && fill(i, a, PART_SECTOR);
}

static bool empty_read(void *c, uint32_t a, void *b, size_t n) { (void)c; (void)a; (void)b; return n == 0; }
static bool empty_write(void *c, uint32_t a, const void *b, size_t n) { (void)c; (void)a; (void)b; return n == 0; }
static bool empty_erase(void *c, uint32_t a) { (void)c; (void)a; return false; }

bool part_open(const char *label, part_t *out)
{
    int i = find(label);
    if (i < 0) {
        *out = (part_t){ .read = empty_read, .write = empty_write, .erase = empty_erase, .size = 0 };
        return true;
    }
    // its last byte there: made whole (a cut while making it leaves it short: only 0xFF in it, so made again)
    uint8_t last;
    if (wp2_file_io(PARTS[i].path, PARTS[i].size - 1, &last, 1, false) != 1) {
        ESP_LOGI(TAG, "making %s (%lu KB)", PARTS[i].path, (unsigned long)(PARTS[i].size / 1024));
        if (!fill(i, 0, PARTS[i].size)) { ESP_LOGW(TAG, "%s couldn't be made", PARTS[i].path); return false; }
    }
    *out = (part_t){ .read = p_read, .write = p_write, .erase = p_erase, .ctx = (void *)(intptr_t)(i + 1),
                     .size = PARTS[i].size };
    return true;
}

bool part_erase_range(const char *label, uint32_t from, uint32_t to, void (*step)(uint32_t done, uint32_t total))
{
    int i = find(label);
    if (i < 0) return true;                          // nothing of it on the watch
    if (to > PARTS[i].size) to = PARTS[i].size;
    from = from / PART_SECTOR * PART_SECTOR;
    for (uint32_t a = from; a < to;) {
        uint32_t n = to - a < 0x10000 ? to - a : 0x10000;
        if (!fill(i, a, n)) return false;
        a += n;
        if (step) step(a - from, to - from);
    }
    return true;
}

bool part_bulk(bool on) { (void)on; return true; }
