// PNGs in and out (8-bit RGB, filter 0 written; filters 0–4 read), with the system zlib.
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "gfx.h"
#include "host.h"

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static void chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n)
{
    uint8_t h[8];
    be32(h, n); memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(d, 1, n, f);
    uint32_t c = crc32(0, (const Bytef *)type, 4);
    if (n) c = crc32(c, d, n);
    be32(h, c);
    fwrite(h, 1, 4, f);
}

bool png_write_rgb(const char *path, const uint8_t *rgb, int w, int h)
{
    size_t raw_n = (size_t)(w * 3 + 1) * h;
    uint8_t *raw = malloc(raw_n);
    for (int y = 0; y < h; y++) { raw[y * (w * 3 + 1)] = 0; memcpy(raw + y * (w * 3 + 1) + 1, rgb + (size_t)y * w * 3, w * 3); }
    uLongf zn = compressBound(raw_n);
    uint8_t *z = malloc(zn);
    compress2(z, &zn, raw, raw_n, 6);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); free(raw); free(z); return false; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13];
    be32(ihdr, w); be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zn);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw); free(z);
    return true;
}

static int paeth(int a, int b, int c) { int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c); return pa <= pb && pa <= pc ? a : pb <= pc ? b : c; }

uint8_t *png_read_rgb(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n);
    if (fread(d, 1, n, f) != (size_t)n) { fclose(f); free(d); return NULL; }
    fclose(f);
    if (n < 8 || memcmp(d, "\x89PNG\r\n\x1a\n", 8)) { free(d); return NULL; }
    uint8_t *z = NULL; size_t zn = 0;
    int ch = 0;
    for (long p = 8; p + 12 <= n;) {
        uint32_t len = rd32(d + p);
        const uint8_t *t = d + p + 4, *body = d + p + 8;
        if (!memcmp(t, "IHDR", 4)) {
            *w = rd32(body); *h = rd32(body + 4);
            if (body[8] != 8 || body[12] != 0) { free(d); return NULL; }
            ch = body[9] == 2 ? 3 : body[9] == 6 ? 4 : body[9] == 0 ? 1 : 0;
            if (!ch) { free(d); return NULL; }
        } else if (!memcmp(t, "IDAT", 4)) { z = realloc(z, zn + len); memcpy(z + zn, body, len); zn += len; }
        p += 12 + len;
    }
    free(d);
    size_t stride = (size_t)*w * ch, rn = (stride + 1) * *h;
    uint8_t *raw = malloc(rn);
    uLongf got = rn;
    if (!z || uncompress(raw, &got, z, zn) != Z_OK || got != rn) { free(z); free(raw); return NULL; }
    free(z);
    uint8_t *img = malloc(stride * *h), *out = malloc((size_t)*w * *h * 3);
    for (int y = 0; y < *h; y++) {
        int ft = raw[y * (stride + 1)];
        uint8_t *src = raw + y * (stride + 1) + 1, *row = img + y * stride, *up = y ? img + (y - 1) * stride : NULL;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= (size_t)ch ? row[i - ch] : 0, b = up ? up[i] : 0, c = up && i >= (size_t)ch ? up[i - ch] : 0, v = src[i];
            switch (ft) { case 1: v += a; break; case 2: v += b; break; case 3: v += (a + b) / 2; break; case 4: v += paeth(a, b, c); break; }
            row[i] = (uint8_t)v;
        }
    }
    for (size_t i = 0; i < (size_t)*w * *h; i++)
        for (int k = 0; k < 3; k++) out[i * 3 + k] = img[i * ch + (ch == 1 ? 0 : k)];
    free(raw); free(img);
    return out;
}

// The panel as a person sees it: its pixels through the round glass, antialiased (the disc of radius FIG_W / 2: 233 at 466). The panel's
// memory is square and the OS sends each 8-row band only as wide as the band's widest chord (gfx.c), so past the glass
// it holds 8-row steps of whatever was drawn there; nobody sees those, and neither should a screenshot.
void host_panel_rgb(uint8_t *out)
{
    static uint8_t mask[FIG_W * FIG_H];
    static bool ready;
    if (!ready) {
        for (int y = 0; y < FIG_H; y++)
            for (int x = 0; x < FIG_W; x++) {
                float c = (FIG_W / 2.0f + 0.5f) - hypotf(x + 0.5f - FIG_W / 2.0f, y + 0.5f - FIG_H / 2.0f);   // (233.5, 233 at 466)
                mask[y * FIG_W + x] = c <= 0 ? 0 : c >= 1 ? 255 : (uint8_t)(c * 255 + 0.5f);
            }
        ready = true;
    }
    for (int i = 0; i < FIG_W * FIG_H; i++) {
        uint16_t v = host_panel[i];
        int r = v >> 11, g = (v >> 5) & 63, b = v & 31, m = mask[i];
        out[i * 3] = (uint8_t)((r << 3 | r >> 2) * m / 255);
        out[i * 3 + 1] = (uint8_t)((g << 2 | g >> 4) * m / 255);
        out[i * 3 + 2] = (uint8_t)((b << 3 | b >> 2) * m / 255);
    }
}
