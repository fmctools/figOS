// The durable store's flash (lk_store.h): on the board the partition "figstore" (partitions.csv: data, subtype 0x40),
// read, written and erased with esp_partition; in the Mac's harness memory (a 2 MB image), or a file when the
// environment says FIGOS_STORE_FILE (the interactive simulator, so its outbox outlives a run).
#include "fig_os.h"
#include "link_int.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#ifndef HOST
#include "esp_partition.h"

static const esp_partition_t *part;
// The store's buffers are in PSRAM; given those, esp_flash allocates an internal bounce buffer as big as the transfer
// (4 KB for a record: internal RAM is the scarce kind). So the data goes through a small buffer on the frame loop's
// stack (internal), 256 bytes at a time: no allocation. (A torn write is the store's business either way.)
#define PIECE 256
static bool p_read(void *c, uint32_t a, void *b, size_t n)
{
    (void)c;
    uint8_t buf[PIECE];
    for (size_t at = 0; at < n; at += PIECE) {
        size_t k = n - at < PIECE ? n - at : PIECE;
        if (esp_partition_read(part, a + at, buf, k) != ESP_OK) return false;
        memcpy((uint8_t *)b + at, buf, k);
    }
    return true;
}
static bool p_write(void *c, uint32_t a, const void *b, size_t n)
{
    (void)c;
    uint8_t buf[PIECE];
    for (size_t at = 0; at < n; at += PIECE) {
        size_t k = n - at < PIECE ? n - at : PIECE;
        memcpy(buf, (const uint8_t *)b + at, k);
        if (esp_partition_write(part, a + at, buf, k) != ESP_OK) return false;
    }
    return true;
}
static bool p_erase(void *c, uint32_t a) { (void)c; return esp_partition_erase_range(part, a, LKS_SECTOR) == ESP_OK; }

bool lk_flash_open(lks_flash_t *f)
{
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "figstore");
    if (!part) { ESP_LOGW("link", "no figstore partition: durable messages are off (flash the new partition table)"); return false; }
    *f = (lks_flash_t){ .read = p_read, .write = p_write, .erase = p_erase, .size = (uint32_t)(part->size / LKS_SECTOR * LKS_SECTOR) };
    return true;
}
#else
#include <stdio.h>
#include <stdlib.h>

#define HOST_SIZE (2u * 1024 * 1024)
static uint8_t *img;
static FILE *file;
static bool m_read(void *c, uint32_t a, void *b, size_t n) { (void)c; if (a + n > HOST_SIZE) return false; memcpy(b, img + a, n); return true; }
static void m_sync(uint32_t a, size_t n) { if (file) { fseek(file, (long)a, SEEK_SET); fwrite(img + a, 1, n, file); fflush(file); } }
static bool m_write(void *c, uint32_t a, const void *b, size_t n)
{
    (void)c;
    if (a + n > HOST_SIZE) return false;
    for (size_t i = 0; i < n; i++) img[a + i] &= ((const uint8_t *)b)[i];   // as NOR flash: bits only clear
    m_sync(a, n);
    return true;
}
static bool m_erase(void *c, uint32_t a) { (void)c; if (a + LKS_SECTOR > HOST_SIZE) return false; memset(img + a, 0xff, LKS_SECTOR); m_sync(a, LKS_SECTOR); return true; }

bool lk_flash_open(lks_flash_t *f)
{
    if (!img) {
        img = heap_caps_malloc(HOST_SIZE, MALLOC_CAP_SPIRAM);
        if (!img) return false;
        memset(img, 0xff, HOST_SIZE);
        const char *path = getenv("FIGOS_STORE_FILE");
        if (path && *path) {
            file = fopen(path, "r+b");
            if (file) { if (fread(img, 1, HOST_SIZE, file) != HOST_SIZE) memset(img, 0xff, HOST_SIZE); }
            else if ((file = fopen(path, "w+b"))) fwrite(img, 1, HOST_SIZE, file);
        }
    }
    *f = (lks_flash_t){ .read = m_read, .write = m_write, .erase = m_erase, .size = HOST_SIZE };
    return true;
}
#endif
