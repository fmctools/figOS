// See part.h: a partition by label, on the board (esp_partition) or on the Mac (memory, or files in FIGOS_FLASH_DIR).
#include "fig_os.h"
#include "part.h"

#include <string.h>

#ifndef HOST
#include "esp_partition.h"

#include "esp_heap_caps.h"
#include "esp_memory_utils.h"

#define PIECE 256
#define BULK 4096
static uint8_t *bulk;                     // part_bulk: a 4 KB internal buffer while a long read runs (the store's open)
/// Reads into internal RAM go straight to the flash (one call: esp_flash takes the bus once per 16 KB); into PSRAM
/// through an internal buffer: part_bulk's 4 KB one when it's set, else a 256 B one on the stack.
static bool p_read(void *c, uint32_t a, void *b, size_t n)
{
    const esp_partition_t *p = c;
    if (esp_ptr_internal(b)) return esp_partition_read(p, a, b, n) == ESP_OK;
    uint8_t piece[PIECE];
    uint8_t *buf = bulk ? bulk : piece;
    size_t step = bulk ? BULK : PIECE;
    for (size_t at = 0; at < n; at += step) {
        size_t k = n - at < step ? n - at : step;
        if (esp_partition_read(p, a + at, buf, k) != ESP_OK) return false;
        memcpy((uint8_t *)b + at, buf, k);
    }
    return true;
}
bool part_bulk(bool on)
{
    if (on && !bulk) bulk = heap_caps_malloc(BULK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!on && bulk) { heap_caps_free(bulk); bulk = NULL; }
    return !on || bulk;
}
static bool p_write(void *c, uint32_t a, const void *b, size_t n)
{
    const esp_partition_t *p = c;
    uint8_t buf[PIECE];
    for (size_t at = 0; at < n; at += PIECE) {
        size_t k = n - at < PIECE ? n - at : PIECE;
        memcpy(buf, (const uint8_t *)b + at, k);
        if (esp_partition_write(p, a + at, buf, k) != ESP_OK) return false;
    }
    return true;
}
static bool p_erase(void *c, uint32_t a) { return esp_partition_erase_range(c, a, PART_SECTOR) == ESP_OK; }

static const esp_partition_t *find(const char *label)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, label);
}

bool part_open(const char *label, part_t *out)
{
    const esp_partition_t *p = find(label);
    if (!p) return false;
    *out = (part_t){ .read = p_read, .write = p_write, .erase = p_erase, .ctx = (void *)p,
                     .size = (uint32_t)(p->size / PART_SECTOR * PART_SECTOR) };
    return true;
}

static bool erase_piece(void *ctx, uint32_t a, uint32_t n) { return esp_partition_erase_range(ctx, a, n) == ESP_OK; }
static void *erase_ctx(const char *label, uint32_t *size)
{
    const esp_partition_t *p = find(label);
    if (p) *size = (uint32_t)p->size;
    return (void *)p;
}
#else
#include <stdio.h>
#include <stdlib.h>

#include "esp_heap_caps.h"

static const struct { const char *label; uint32_t size; } SIZES[] = {   // partitions.csv's (layout 2)
    { "sysrec", 0x2000 }, { "updmeta", 0x2000 }, { "coredump", 0x40000 }, { "storage", 0x9a0000 },
    { "assets_0", 0x400000 }, { "assets_1", 0x400000 }, { "nvs_keys", 0x1000 }, { "nvs", 0x6000 }, { "figstore", 0x200000 },
};
typedef struct { char label[16]; uint8_t *img; uint32_t size; FILE *file; } hpart_t;
static hpart_t *parts_;                   // (heap: the harness's, kept off the static RAM count)
static hpart_t *parts_get(void) { if (!parts_) parts_ = calloc(12, sizeof(hpart_t)); return parts_; }
#define parts (parts_get())
static long cutLeft = -1;

static int slot(const char *label, bool make)
{
    for (int i = 0; i < 12; i++) if (parts[i].img && !strcmp(parts[i].label, label)) return i;
    if (!make) return -1;
    uint32_t size = 0;
    for (size_t k = 0; k < sizeof SIZES / sizeof SIZES[0]; k++) if (!strcmp(SIZES[k].label, label)) size = SIZES[k].size;
    if (!size) return -1;
    for (int i = 0; i < 12; i++) {
        if (parts[i].img) continue;
        parts[i].img = malloc(size);
        if (!parts[i].img) return -1;
        memset(parts[i].img, 0xff, size);
        parts[i].size = size;
        snprintf(parts[i].label, sizeof parts[i].label, "%s", label);
        const char *dir = getenv("FIGOS_FLASH_DIR");     // the interactive simulator: kept across runs
        if (dir && *dir) {
            char path[512];
            snprintf(path, sizeof path, "%s/%s.bin", dir, label);
            parts[i].file = fopen(path, "r+b");
            if (parts[i].file) { if (fread(parts[i].img, 1, size, parts[i].file) != size) memset(parts[i].img, 0xff, size); }
            else if ((parts[i].file = fopen(path, "w+b"))) { fwrite(parts[i].img, 1, size, parts[i].file); fflush(parts[i].file); }
        }
        return i;
    }
    return -1;
}
static void sync(int i, uint32_t a, size_t n)
{
    if (!parts[i].file) return;
    fseek(parts[i].file, (long)a, SEEK_SET); fwrite(parts[i].img + a, 1, n, parts[i].file); fflush(parts[i].file);
}
static bool m_read(void *c, uint32_t a, void *b, size_t n)
{
    int i = (int)(intptr_t)c;
    if (a + n > parts[i].size) return false;
    memcpy(b, parts[i].img + a, n);
    return true;
}
static bool m_write(void *c, uint32_t a, const void *b, size_t n)
{
    int i = (int)(intptr_t)c;
    if (a + n > parts[i].size) return false;
    for (size_t k = 0; k < n; k++) {
        if (cutLeft == 0) { sync(i, a, k); return false; }
        if (cutLeft > 0) cutLeft--;
        parts[i].img[a + k] &= ((const uint8_t *)b)[k];          // as NOR flash: bits only clear
    }
    sync(i, a, n);
    return true;
}
static bool m_erase(void *c, uint32_t a)
{
    int i = (int)(intptr_t)c;
    if (a % PART_SECTOR || a + PART_SECTOR > parts[i].size) return false;
    if (cutLeft == 0) return false;
    memset(parts[i].img + a, 0xff, PART_SECTOR);
    sync(i, a, PART_SECTOR);
    return true;
}

bool part_open(const char *label, part_t *out)
{
    int i = slot(label, true);
    if (i < 0) return false;
    *out = (part_t){ .read = m_read, .write = m_write, .erase = m_erase, .ctx = (void *)(intptr_t)i, .size = parts[i].size };
    return true;
}

uint8_t *part_host_image(const char *label, uint32_t *size)
{
    int i = slot(label, true);
    if (i < 0) return NULL;
    if (size) *size = parts[i].size;
    return parts[i].img;
}
void part_host_cut_after(long n) { cutLeft = n; }
bool part_bulk(bool on) { (void)on; return true; }

static bool erase_piece(void *ctx, uint32_t a, uint32_t n)
{
    for (uint32_t k = 0; k < n; k += PART_SECTOR) if (!m_erase(ctx, a + k)) return false;
    return true;
}
static void *erase_ctx(const char *label, uint32_t *size)
{
    int i = slot(label, true);
    if (i < 0) return NULL;
    *size = parts[i].size;
    return (void *)(intptr_t)i;
}
#endif

bool part_erase_range(const char *label, uint32_t from, uint32_t to, void (*step)(uint32_t done, uint32_t total))
{
    uint32_t size = 0;
    void *ctx = erase_ctx(label, &size);
    if (!ctx && size == 0) return false;
    if (to > size) to = size;
    from = from / PART_SECTOR * PART_SECTOR;
    for (uint32_t a = from; a < to;) {
        uint32_t n = (a % 0x10000 == 0 && to - a >= 0x10000) ? 0x10000 : PART_SECTOR;
        if (!erase_piece(ctx, a, n)) return false;
        a += n;
        if (step) step(a - from, to - from);
    }
    return true;
}
