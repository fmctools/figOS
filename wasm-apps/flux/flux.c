// Flux: an installable watch face in the manner of the Apple Watch's. The time in block numerals that fill the glass, and
// a second colour that rises from the bottom through the minute, a step a second; the next minute begins on it.
// Nothing here can be clipped, so the rising edge is cut by hand: a numeral is rectangles with rounded holes, every
// height a multiple of 8 px from the edge's first step, and the edge rises 8 px a second: it never crosses a rounded corner.
// No always-on version: with the screen off the OS's own time shows (a filled glass is the dearest picture an AMOLED has).
// Build: tools/wasm/build.sh wasm-apps/flux/flux.c   Install: bin/figos install wasm-apps/flux/flux.wasm
#include "figos_app.h"

FIG_APP("flux", "Flux", "9BC2E5", "timelapse");
FIG_ICON("flux.icon");

#define CW 160                            // a numeral's cell
#define CH 168
#define X0 65                             // the four cells: two columns and two rows, 16 px between them
#define X1 241
#define Y0 57
#define Y1 241
#define STEP 8                            // the edge's rise a second, and the holes' corner radius
#define EDGE0 473                         // where it starts: under the glass (Y0, Y1 and every hole are STEP apart from it)

// its palettes: the colour a minute begins on and the one that rises through it, each with its numerals' ink
#define NPAL 6
#define INK FIG_C_BACKGROUND
#define PALE FIG_RGB(0xE8E8E8)
static const int FIELD_A[NPAL] = { FIG_RGB(0xCFF22E), FIG_RGB(0xFF7A2F), FIG_RGB(0xFF6FA8), FIG_RGB(0xFFD23F), FIG_RGB(0x7FD3FF), FIG_RGB(0xDADADA) };
static const int FIELD_B[NPAL] = { FIG_RGB(0x6E8BFF), FIG_RGB(0xF3E9D2), FIG_RGB(0x1FB8A6), FIG_RGB(0x8E5BFF), FIG_RGB(0xF0443A), FIG_RGB(0x2C2C2C) };
static const int INK_B[NPAL] = { PALE, INK, INK, PALE, PALE, PALE };

typedef struct { short x, y, w, h; } box_t;
typedef struct { unsigned char ns, nh; box_t s[2], h[2]; } glyph_t;     // what is ink, then what is cut out of it
#define BLOCK { 0, 0, CW, CH }
// a hole that leaves the cell (by STEP) is open on that side
static const glyph_t G[10] = {
    { 1, 1, { BLOCK }, { { 48, 40, 64, 88 } } },
    { 2, 0, { { 72, 0, 56, CH }, { 32, 0, 40, 40 } }, { { 0 } } },
    { 1, 2, { BLOCK }, { { -8, 40, 120, 24 }, { 48, 104, 120, 24 } } },
    { 1, 2, { BLOCK }, { { -8, 40, 120, 24 }, { -8, 104, 120, 24 } } },
    { 1, 2, { BLOCK }, { { 48, -8, 64, 72 }, { -8, 104, 120, 72 } } },
    { 1, 2, { BLOCK }, { { 48, 40, 120, 24 }, { -8, 104, 120, 24 } } },
    { 1, 2, { BLOCK }, { { 48, 40, 120, 24 }, { 48, 104, 64, 24 } } },
    { 1, 1, { BLOCK }, { { -8, 40, 120, 136 } } },
    { 1, 2, { BLOCK }, { { 48, 40, 64, 24 }, { 48, 104, 64, 24 } } },
    { 1, 2, { BLOCK }, { { 48, 40, 64, 24 }, { -8, 104, 120, 24 } } },
};

/// A numeral from `cut` down: its ink, then its holes in the field's colour; `above` is the field over the cut.
static void glyph(int d, float ox, float oy, float cut, int ink, int field, int above)
{
    const glyph_t *g = &G[d];
    for (int i = 0; i < g->ns; i++) {
        float y0 = oy + g->s[i].y, y1 = y0 + g->s[i].h;
        if (y0 < cut) y0 = cut;
        if (y0 < y1) fig_fill_rrect(ox + g->s[i].x, y0, g->s[i].w, y1 - y0, 0, ink, 1);
    }
    for (int i = 0; i < g->nh; i++) {
        float x = ox + g->h[i].x, w = g->h[i].w, y0 = oy + g->h[i].y, y1 = y0 + g->h[i].h, cap = y1 - 2 * STEP;
        if (cut >= y1) continue;
        if (cut <= y0) { fig_fill_rrect(x, y0, w, y1 - y0, STEP, field, 1); continue; }
        fig_fill_rrect(x, cap, w, 2 * STEP, STEP, field, 1);                      // its rounded end, whole
        if (cut > cap) fig_fill_rrect(x, cap, w, cut - cap, 0, above, 1);        // … and what of that is over the cut, back
        else fig_fill_rrect(x, cut, w, y1 - STEP - cut, 0, field, 1);            // the straight part between
    }
}
static void numerals(const int *d, float cut, int ink, int field, int above)
{
    for (int i = 0; i < 4; i++) glyph(d[i], i & 1 ? X1 : X0, i < 2 ? Y0 : Y1, cut, ink, field, above);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    int t = fig_clock();                  // seconds since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    const int p = fig_face_palette(FIELD_A, sizeof FIELD_A);
    int h = t / 3600, m = t / 60 % 60;
    if (!fig_clock_24h()) h = (h + 11) % 12 + 1;
    const int d[4] = { h / 10, h % 10, m / 10, m % 10 };
    const int odd = m & 1;                // the colour that rose through the last minute is this one's field
    const int top = odd ? FIELD_B[p] : FIELD_A[p], inkTop = odd ? INK_B[p] : INK;
    const int low = odd ? FIELD_A[p] : FIELD_B[p], inkLow = odd ? INK : INK_B[p];
    float cut = EDGE0 - STEP * (t % 60);
    fig_fill_rrect(0, 0, 466, cut < 466 ? cut : 466, 0, top, 1);
    numerals(d, -STEP * 2, inkTop, top, top);
    if (cut < 466) {
        fig_fill_rrect(0, cut, 466, 466 - cut, 0, low, 1);
        numerals(d, cut, inkLow, low, top);
    }
    fig_arc(233, 233, 283, 100, 0, 360, FIG_C_BACKGROUND, 1);   // black past the glass's circle: drawn small (the picker), it is round
}
