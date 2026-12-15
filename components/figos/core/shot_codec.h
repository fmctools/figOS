// A screenshot's rows, small enough for the USB serial (tools/board/capture.py decodes them). Pixels are 16 bits as the
// panel takes them, and the frame's ordered dither repeats every 4 rows and 4 columns, so a flat surface is rarely one
// value but nearly always what stood 4 rows up. Three tokens, after the tag byte t:
//   0x00…0x7F  t + 1 literal pixels, 2 bytes each
//   0x80…0xBF  t − 0x7F copies of the last pixel (0 at the row's start)
//   0xC0…0xFF  t − 0xBF pixels equal to the ones 4 rows up (0 above row 4, and outside that row's span)
// A row carries only its span [x0, x1); the rest of it is 0. Pure C: the firmware and tools/board/test_codec.c include it.
#pragma once
#include <stdint.h>

#define SHOT_ROW_MAX(w) (2 * (w) + (w) / 128 + 2)     // no row encodes longer than this

static inline uint16_t shot__above(const uint16_t *img, int w, int y, int x, int ax0, int ax1)
{
    return y >= 4 && x >= ax0 && x < ax1 ? img[(y - 4) * w + x] : 0;
}

/// Row y of the w-wide image into out; returns its length. [ax0, ax1) is the span the row 4 up was sent with.
static inline int shot_encode_row(const uint16_t *img, int w, int y, int x0, int x1, int ax0, int ax1, uint8_t *out)
{
    const uint16_t *row = img + y * w;
    uint16_t last = 0;
    int n = 0, x = x0;
    while (x < x1) {
        int up = 0, same = 0;
        while (x + up < x1 && up < 64 && row[x + up] == shot__above(img, w, y, x + up, ax0, ax1)) up++;
        while (x + same < x1 && same < 64 && row[x + same] == last) same++;
        if (up >= 2 && up >= same) { out[n++] = (uint8_t)(0xBF + up); x += up; last = row[x - 1]; continue; }
        if (same >= 1 && same >= up) { out[n++] = (uint8_t)(0x7F + same); x += same; continue; }
        int lit = 1;                                   // to the next place a run pays for itself
        while (x + lit < x1 && lit < 128 && !(row[x + lit] == row[x + lit - 1] && x + lit + 1 < x1 && row[x + lit + 1] == row[x + lit])
               && !(row[x + lit] == shot__above(img, w, y, x + lit, ax0, ax1) && x + lit + 1 < x1 && row[x + lit + 1] == shot__above(img, w, y, x + lit + 1, ax0, ax1))) lit++;
        out[n++] = (uint8_t)(lit - 1);
        for (int i = 0; i < lit; i++) { out[n++] = (uint8_t)row[x + i]; out[n++] = (uint8_t)(row[x + i] >> 8); }
        x += lit;
        last = row[x - 1];
    }
    return n;
}
