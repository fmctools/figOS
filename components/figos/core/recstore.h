// A small record that survives a power cut at any moment: the newest of a log of CRC'd copies over two flash sectors
// (the system record: sys/recovery.c; the update-state record, once over-the-air updates exist). A write appends a copy after the newest
// in its sector; when the sector is full, the other one is erased and takes it. A torn write leaves a copy whose CRC
// fails, so the one before it is still the newest; the sector holding the newest copy is never erased.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "part.h"

#define REC_MAX 1024                      // a record's payload, at most

typedef struct {
    part_t p;
    uint32_t seq;                         // the newest copy's (0: none)
    int sector;                           // where it is (0 or 1; −1: none)
    uint32_t end[2];                      // where each sector's copies end
    bool sealed[2];                       // a torn or foreign copy: the sector takes no more
    uint32_t writes, erases;
    uint8_t *scratch;                     // PSRAM: a copy read (HDR + REC_MAX)
} recstore_t;

/// Opens it on the first two sectors of p (p->size ≥ 8 KB). False when the flash can't be read.
bool rec_open(recstore_t *r, const part_t *p);
/// The newest copy: its length (≤ cap is copied), or −1 when there's none.
int rec_read(recstore_t *r, void *buf, size_t cap);
/// A new copy (n ≤ REC_MAX). True once it's on flash.
bool rec_write(recstore_t *r, const void *buf, size_t n);
