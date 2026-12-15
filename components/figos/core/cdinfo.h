// What the last core dump says, read straight from the coredump partition (esp_partition_read, every offset and length
// checked by subtraction against the dump's own extent). ESP-IDF's esp_core_dump_get_summary maps the partition and
// crashed on this firmware (its mapped view read garbage), so figOS never calls it: a crash inside it at boot would be
// a boot loop. A dump is trusted only whole: its checksum (CRC-32, as ESP-IDF writes it), an ELF core file for Xtensa,
// both of ESP-IDF's notes, and the firmware's own ELF SHA-256 in it. Anything less is "unknown" (recovery.c then blames
// no app). The parser runs on the Mac too: `figos-host sys-test` fuzzes it with malformed images.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t size;                        // the dump's bytes (its header's first word)
    uint32_t crc;                         // its stored checksum: with size, the dump's identity (recovery.c's toxic/seen)
    uint32_t tcb;                         // the crashed task's TCB address
    bool isr;                             // it crashed in an interrupt
    char sha[65];                         // the ELF's SHA-256 (hex), as much as the dump holds (9 characters here)
} cdinfo_t;

typedef enum {
    CDINFO_NONE = 0,                      // no dump (erased, or nothing that starts like one)
    CDINFO_BAD,                           // something there, but not a whole, valid dump (torn, stale format, garbage)
    CDINFO_OTHER_FW,                      // a valid dump of another firmware
    CDINFO_OK,                            // valid, and this firmware's
} cdinfo_status_t;

/// The flash the dump is read from: the coredump partition on the board, memory in the tests.
typedef struct {
    bool (*read)(void *ctx, uint32_t at, void *buf, uint32_t n);
    void *ctx;
    uint32_t size;
} cdinfo_src_t;

/// The dump's identity only (its length and stored checksum: two small reads). False: no dump that could be one.
bool cdinfo_id(const cdinfo_src_t *src, uint32_t *size, uint32_t *crc);
/// Parses and checks the dump. fw_sha: this firmware's ELF SHA-256 in hex (a prefix of 8+ characters is enough).
cdinfo_status_t cdinfo_parse(const cdinfo_src_t *src, const char *fw_sha, cdinfo_t *out);

/// The board's coredump partition as a source (false: none). And this firmware's ELF SHA-256 in hex.
bool cdinfo_partition(cdinfo_src_t *out);
void cdinfo_fw_sha(char out[65]);
/// The board's dump, parsed against this firmware (the console's `coredump`).
cdinfo_status_t cdinfo_read(cdinfo_t *out);
