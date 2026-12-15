// Colour checks on what the panel shows (host_colour.h): greys that carry a tint, the dither's cast, a golden
// comparison that a colour cast can't pass, and the glass view (an uncalibrated panel transform with a hook for measured
// data). All work on 8 × 8 blocks in the glass's circle, the panel's RGB565 dither averaged out by the block's mean.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_colour.h"

#define B 8

typedef struct { float m[3], spread; bool in; } blk_t;

static bool in_circle(int x, int y, int w, int h)
{
    float dx = x + 0.5f - w / 2.0f, dy = y + 0.5f - h / 2.0f, r = w / 2.0f - 2;
    return dx * dx + dy * dy <= r * r;
}

/// Each block's mean colour and its spread (the largest max − min of a channel), from img; inside the glass or not.
static blk_t *blocks(const uint8_t *img, int w, int h, int *bw, int *bh)
{
    *bw = w / B; *bh = h / B;
    blk_t *b = calloc((size_t)*bw * *bh, sizeof *b);
    for (int by = 0; by < *bh; by++)
        for (int bx = 0; bx < *bw; bx++) {
            blk_t *k = &b[by * *bw + bx];
            int lo[3] = { 255, 255, 255 }, hi[3] = { 0 }, s[3] = { 0 };
            k->in = true;
            for (int y = by * B; y < by * B + B; y++)
                for (int x = bx * B; x < bx * B + B; x++) {
                    if (!in_circle(x, y, w, h)) k->in = false;
                    for (int c = 0; c < 3; c++) {
                        int v = img[(y * w + x) * 3 + c];
                        s[c] += v;
                        if (v < lo[c]) lo[c] = v;
                        if (v > hi[c]) hi[c] = v;
                    }
                }
            for (int c = 0; c < 3; c++) { k->m[c] = s[c] / (float)(B * B); if (hi[c] - lo[c] > k->spread) k->spread = (float)(hi[c] - lo[c]); }
        }
    return b;
}

static float chroma(const float m[3]) { return fmaxf(m[0], fmaxf(m[1], m[2])) - fminf(m[0], fminf(m[1], m[2])); }
static float luma(const float m[3]) { return 0.299f * m[0] + 0.587f * m[1] + 0.114f * m[2]; }

/// Groups the marked blocks into regions (4-connected); returns the largest's size, its box and its mean colour.
static int largest_region(const bool *mark, const blk_t *b, int bw, int bh, int box[4], float mean[3])
{
    int *lab = calloc((size_t)bw * bh, sizeof *lab), *stack = malloc(sizeof(int) * (size_t)bw * bh), best = 0, nl = 0;
    for (int i = 0; i < bw * bh; i++) {
        if (!mark[i] || lab[i]) continue;
        int n = 0, sp = 0, bx0 = bw, by0 = bh, bx1 = -1, by1 = -1;
        float s[3] = { 0 };
        stack[sp++] = i; lab[i] = ++nl;
        while (sp) {
            int k = stack[--sp], x = k % bw, y = k / bw;
            n++;
            for (int c = 0; c < 3; c++) s[c] += b[k].m[c];
            if (x < bx0) bx0 = x;
            if (x > bx1) bx1 = x;
            if (y < by0) by0 = y;
            if (y > by1) by1 = y;
            const int nb[4] = { k - 1, k + 1, k - bw, k + bw };
            for (int j = 0; j < 4; j++) {
                int q = nb[j];
                if (q < 0 || q >= bw * bh || (j < 2 && q / bw != y) || !mark[q] || lab[q]) continue;
                lab[q] = nl; stack[sp++] = q;
            }
        }
        if (n > best) {
            best = n;
            box[0] = bx0 * B; box[1] = by0 * B; box[2] = (bx1 + 1) * B; box[3] = (by1 + 1) * B;
            for (int c = 0; c < 3; c++) mean[c] = s[c] / n;
        }
    }
    free(lab); free(stack);
    return best;
}

int colour_check(const uint8_t *panel, const uint8_t *frame, int w, int h, colour_problem_t *out, int cap)
{
    int n = 0, bw, bh;
    blk_t *P = blocks(panel, w, h, &bw, &bh), *Fb = frame ? blocks(frame, w, h, &bw, &bh) : NULL;
    bool *mark = calloc((size_t)bw * bh, 1);
    int box[4]; float mean[3];
    // neutral-tint: a flat area (the frame drawn flat; the panel's dither within its ±4) whose shown colour is a warm grey:
    // chroma 6-22 levels at a luminance of 16-120 with red over blue (a muddy warm grey, (49, 44, 33): chroma 16). More
    // chroma than that is a colour, chosen; less is grey. Cool tints (the system scheme's violet greys) are Material's
    // neutral-variant surfaces and read as grey; warm ones read brown at those tones.
    for (int i = 0; i < bw * bh; i++) {
        bool flat = Fb ? Fb[i].spread <= 2 : P[i].spread <= 10;
        float C = chroma(P[i].m), Y = luma(P[i].m);
        const float *m = P[i].m;                   // warm: red over blue and green at least near blue (red, orange, yellow, olive):
        bool warm = m[0] >= m[1] && m[0] > m[2];       // red the largest: the hues that read brown at dark tones (AGENTS.md, Colour)
        mark[i] = P[i].in && flat && warm && Y >= 16 && Y <= COLOUR_TINT_LUMA && C >= COLOUR_TINT_MIN && C <= COLOUR_TINT_MAX;
    }
    int k = largest_region(mark, P, bw, bh, box, mean);
    if (k >= COLOUR_REGION_BLOCKS && n < cap) {
        colour_problem_t *p = &out[n++];
        p->check = "neutral-tint";
        memcpy(p->box, box, sizeof box);
        snprintf(p->msg, sizeof p->msg, "a grey that carries a tint: (%.0f, %.0f, %.0f) over %d px (chroma %.0f; a neutral grey is under %d)",
                 mean[0], mean[1], mean[2], k * B * B, chroma(mean), COLOUR_TINT_MIN);
    }
    // dither-cast: on flat areas, what the dither did to the frame's colour, per channel (the shown mean − the drawn
    // mean); a cast is the channels moving apart (R or B against G) by 2 levels or more over a region
    if (Fb) {
        float cast[3] = { 0 };
        for (int i = 0; i < bw * bh; i++) {
            mark[i] = false;
            if (!P[i].in || Fb[i].spread > 2 || luma(Fb[i].m) < 1 || luma(P[i].m) < 1 || luma(Fb[i].m) > COLOUR_CAST_LUMA) continue;   // (dark and mid levels: where a cast shows; a dark panel is off, not cast)
            // each channel's shift (the shown mean − the drawn mean). gfx.c's dither takes every colour's 5-bit red and blue
            // down ~4 levels and its 6-bit green ~2 at dark levels (a 2-level green cast: found, README "Colour"); a cast
            // of COLOUR_CAST_MIN or more is past that
            float d[3]; for (int c = 0; c < 3; c++) d[c] = P[i].m[c] - Fb[i].m[c];
            // a channel within 8 levels of 0 or 255 can only be moved one way by the dither (clamped): not a cast
            bool ok[3]; for (int c = 0; c < 3; c++) ok[c] = Fb[i].m[c] >= 8 && Fb[i].m[c] <= 247;
            mark[i] = ok[1] && ((ok[0] && fabsf(d[0] - d[1]) >= COLOUR_CAST_MIN) || (ok[2] && fabsf(d[2] - d[1]) >= COLOUR_CAST_MIN));
        }
        k = largest_region(mark, P, bw, bh, box, mean);
        if (k >= COLOUR_REGION_BLOCKS && n < cap) {
            int cnt = 0;
            for (int by = box[1] / B; by < box[3] / B; by++)
                for (int bx = box[0] / B; bx < box[2] / B; bx++) {
                    int i = by * bw + bx;
                    if (!mark[i]) continue;
                    for (int c = 0; c < 3; c++) cast[c] += P[i].m[c] - Fb[i].m[c];
                    cnt++;
                }
            for (int c = 0; c < 3; c++) cast[c] /= cnt ? cnt : 1;
            colour_problem_t *p = &out[n++];
            p->check = "dither-cast";
            memcpy(p->box, box, sizeof box);
            snprintf(p->msg, sizeof p->msg, "the dither shifts a flat area's colour: R %+.1f, G %+.1f, B %+.1f levels over %d px (shown (%.0f, %.0f, %.0f))",
                     cast[0], cast[1], cast[2], k * B * B, mean[0], mean[1], mean[2]);
        }
    }
    free(P); free(Fb); free(mark);
    return n;
}

int colour_compare(const uint8_t *a, const uint8_t *g, int w, int h, int box[4], float shift[3])
{
    int bw, bh;
    blk_t *A = blocks(a, w, h, &bw, &bh), *G = blocks(g, w, h, &bw, &bh);
    bool *mark = calloc((size_t)bw * bh, 1);
    // a region of flat blocks (flat in the golden) whose mean colour moved by more than COLOUR_SHIFT_MAX in a channel:
    // each pixel may be inside the per-pixel tolerance (±8 is the dither's amplitude), the area's colour isn't
    for (int i = 0; i < bw * bh; i++) {
        if (G[i].spread > 10) continue;
        for (int c = 0; c < 3; c++) if (fabsf(A[i].m[c] - G[i].m[c]) > COLOUR_SHIFT_MAX) mark[i] = true;
    }
    float mean[3];
    int k = largest_region(mark, A, bw, bh, box, mean);
    shift[0] = shift[1] = shift[2] = 0;
    if (k) {
        int cnt = 0;
        for (int by = box[1] / B; by < box[3] / B; by++)
            for (int bx = box[0] / B; bx < box[2] / B; bx++) {
                int i = by * bw + bx;
                if (!mark[i]) continue;
                for (int c = 0; c < 3; c++) shift[c] += A[i].m[c] - G[i].m[c];
                cnt++;
            }
        for (int c = 0; c < 3; c++) shift[c] /= cnt ? cnt : 1;
    }
    free(A); free(G); free(mark);
    return k;
}

// ----- the glass view -----
//
// The panel's look on the Mac's display: each RGB565 level through the panel's transfer (its gamma, a black level, a
// 3 × 3 matrix to the display's primaries), then encoded for an sRGB display. UNCALIBRATED until measured: the defaults
// are an AMOLED's typical gamma 2.4 (darker low levels than sRGB's 2.2), black 0 and no primaries matrix. The profile's
// "glass" object holds the numbers ("measured": false until a colorimeter or photographed ramps give them;
// "gamma", "black", "matrix" [9]); a measured transfer per channel can go in "curve_r", "curve_g", "curve_b" (33 points,
// 0…1, at codes 0, 8, …, 256), which replace gamma when present.
colour_glass_t colour_glass = { false, 2.4f, 0, { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, false };

static float curve(const colour_glass_t *g, int c, float v)
{
    if (g->has_curve) {
        float t = v * 32, f = floorf(t);
        int i = (int)f;
        if (i >= 32) return g->curve[c][32];
        return g->curve[c][i] + (g->curve[c][i + 1] - g->curve[c][i]) * (t - f);
    }
    return powf(v, g->gamma);
}
static float srgb_encode(float l) { l = l < 0 ? 0 : l > 1 ? 1 : l; return l <= 0.0031308f ? 12.92f * l : 1.055f * powf(l, 1 / 2.4f) - 0.055f; }

void colour_glass_apply(uint8_t *rgb, int npx)
{
    static uint8_t lut[3][256];
    static bool ready;
    if (!ready) {
        // per channel first (the matrix needs the three: done per pixel below when it isn't the identity)
        for (int c = 0; c < 3; c++)
            for (int v = 0; v < 256; v++) {
                float l = colour_glass.black + (1 - colour_glass.black) * curve(&colour_glass, c, v / 255.0f);
                lut[c][v] = (uint8_t)(srgb_encode(l) * 255 + 0.5f);
            }
        ready = true;
    }
    const float *M = colour_glass.matrix;
    bool ident = M[0] == 1 && M[4] == 1 && M[8] == 1 && !M[1] && !M[2] && !M[3] && !M[5] && !M[6] && !M[7];
    for (int i = 0; i < npx; i++) {
        uint8_t *p = rgb + i * 3;
        if (ident) { for (int c = 0; c < 3; c++) p[c] = lut[c][p[c]]; continue; }
        float l[3];
        for (int c = 0; c < 3; c++) l[c] = colour_glass.black + (1 - colour_glass.black) * curve(&colour_glass, c, p[c] / 255.0f);
        for (int c = 0; c < 3; c++) p[c] = (uint8_t)(srgb_encode(M[c * 3] * l[0] + M[c * 3 + 1] * l[1] + M[c * 3 + 2] * l[2]) * 255 + 0.5f);
    }
}
