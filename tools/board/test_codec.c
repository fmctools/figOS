// tools/board/test_tools.py's bridge to the firmware's encoder: raw RGB565 (466 x 466, native) on stdin, each row on
// stdout as y x0 x1 n (u16 little-endian each) and n bytes of shot_codec.h's tokens.
#include <math.h>
#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "../../components/figos/core/shot_codec.h"

#define W 466
static uint16_t img[W * W];
static uint8_t out[SHOT_ROW_MAX(W)];

static void span(int y, int *a, int *b)
{
    double dy = y + 0.5 - 233, c = dy * dy < 233.0 * 233 ? sqrt(233.0 * 233 - dy * dy) : 0;
    *a = ((int)(233 - c)) & ~1; *b = (((int)(233 + c)) + 2) & ~1;
    if (*b > W) *b = W & ~1;
}

int main(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);     // (Windows' text mode would turn bytes into line endings and stop at ^Z)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (fread(img, 2, W * W, stdin) != W * W) return 1;
    for (int y = 0; y < W; y++) {
        int a, b, ua = 0, ub = 0;
        span(y, &a, &b);
        if (y >= 4) span(y - 4, &ua, &ub);
        for (int x = 0; x < W; x++) if (x < a || x >= b) img[y * W + x] = 0;
        int n = shot_encode_row(img, W, y, a, b, ua, ub, out);
        uint16_t h[4] = { (uint16_t)y, (uint16_t)a, (uint16_t)b, (uint16_t)n };
        fwrite(h, 2, 4, stdout);
        fwrite(out, 1, n, stdout);
    }
    return 0;
}
