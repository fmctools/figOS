// IMA ADPCM encoder (the IMA/DVI algorithm, Microsoft's WAV block layout) for voice notes (adpcm.h).
#include "adpcm.h"

#include <string.h>

#define BLOCK 256
#define PER_BLOCK 505                    // the header's sample, then 252 bytes of two 4-bit codes

static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
    1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
    8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static const int8_t INDEX[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static void put16(uint8_t *b, uint16_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, (uint16_t)v); put16(b + 2, (uint16_t)(v >> 16)); }

size_t adpcm_wav_size(size_t n) { return 60 + (n + PER_BLOCK - 1) / PER_BLOCK * BLOCK; }

static uint8_t encode(int16_t s, int *pred, int *idx)
{
    int step = STEP[*idx], diff = s - *pred, code = 0;
    if (diff < 0) { code = 8; diff = -diff; }
    int delta = step >> 3;
    if (diff >= step) { code |= 4; diff -= step; delta += step; }
    step >>= 1;
    if (diff >= step) { code |= 2; diff -= step; delta += step; }
    step >>= 1;
    if (diff >= step) { code |= 1; delta += step; }
    *pred += code & 8 ? -delta : delta;
    if (*pred > 32767) *pred = 32767;
    if (*pred < -32768) *pred = -32768;
    *idx += INDEX[code];
    if (*idx < 0) *idx = 0;
    if (*idx > 88) *idx = 88;
    return (uint8_t)code;
}

size_t adpcm_wav(const int16_t *pcm, size_t n, int rate, uint8_t *out)
{
    size_t blocks = (n + PER_BLOCK - 1) / PER_BLOCK, data = blocks * BLOCK, total = 60 + data;
    memcpy(out, "RIFF", 4); put32(out + 4, (uint32_t)(total - 8)); memcpy(out + 8, "WAVE", 4);
    memcpy(out + 12, "fmt ", 4); put32(out + 16, 20);
    put16(out + 20, 0x11); put16(out + 22, 1); put32(out + 24, (uint32_t)rate);
    put32(out + 28, (uint32_t)((uint64_t)rate * BLOCK / PER_BLOCK)); put16(out + 32, BLOCK); put16(out + 34, 4);
    put16(out + 36, 2); put16(out + 38, PER_BLOCK);
    memcpy(out + 40, "fact", 4); put32(out + 44, 4); put32(out + 48, (uint32_t)n);
    memcpy(out + 52, "data", 4); put32(out + 56, (uint32_t)data);
    uint8_t *b = out + 60;
    int idx = 0;
    for (size_t at = 0; at < blocks * PER_BLOCK; at += PER_BLOCK, b += BLOCK) {
        int pred = at < n ? pcm[at] : 0;
        put16(b, (uint16_t)(int16_t)pred); b[2] = (uint8_t)idx; b[3] = 0;
        for (int k = 0; k < (PER_BLOCK - 1) / 2; k++) {
            size_t i = at + 1 + 2 * (size_t)k;
            uint8_t lo = encode(i < n ? pcm[i] : 0, &pred, &idx), hi = encode(i + 1 < n ? pcm[i + 1] : 0, &pred, &idx);
            b[4 + k] = (uint8_t)(lo | hi << 4);
        }
    }
    return total;
}
