// A flash partition by its label, as read/write/erase functions (the shape lk_store.h's lks_flash_t has): the system
// record (sysrec), the apps' store (storage), and the resets that erase them. On the board esp_partition, through a small
// internal buffer (a PSRAM source makes esp_flash allocate an internal bounce buffer as big as the transfer); on the Mac
// (the host harness, the tests) memory, or a file per partition in FIGOS_FLASH_DIR.
//
// Flash writes and erases turn the caches off: call these only from a task whose stack is in internal RAM (the frame
// loop, the boot), never from one whose stack is in PSRAM. Measured on the board (design/os/foundation.md): a 256 B page
// 0.6 ms (≤ 1.5), a 4 KB sector erase 13–16 ms, a 64 KB block erase 18–31 ms.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PART_SECTOR 4096u

typedef struct {
    bool (*read)(void *ctx, uint32_t addr, void *buf, size_t n);
    bool (*write)(void *ctx, uint32_t addr, const void *buf, size_t n);   // NOR flash: bits only go from 1 to 0
    bool (*erase)(void *ctx, uint32_t addr);                              // the 4 KB sector at addr, to all 0xFF
    void *ctx;
    uint32_t size;                                                         // bytes, a multiple of PART_SECTOR
} part_t;

/// The partition with this label; false when the table has none (an old layout: design/os/foundation.md).
bool part_open(const char *label, part_t *out);
/// Erases [from, to) of it in 64 KB blocks where aligned (sectors elsewhere); each block calls step (may be NULL) with the
/// bytes done so far: the resets' progress and their "cut here" test (sys/recovery.c). False on an error.
bool part_erase_range(const char *label, uint32_t from, uint32_t to, void (*step)(uint32_t done, uint32_t total));

/// A long run of reads coming (the store's open at boot, a reset's verify): reads into PSRAM go through a 4 KB internal
/// buffer (taken now, internal RAM) instead of 256 B pieces. Off frees it. False when there was no memory for it (the
/// reads still work, in pieces).
bool part_bulk(bool on);

#ifdef HOST
/// The harness: a partition's image in memory (made on first use, erased), for the tests' power cuts; size 0 drops it.
uint8_t *part_host_image(const char *label, uint32_t *size);
/// Tests: the next n bytes written succeed, then every write fails having written nothing more (a power cut); −1 off.
void part_host_cut_after(long n);
#endif
