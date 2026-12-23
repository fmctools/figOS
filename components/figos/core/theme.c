#include "fig_os.h"
#include "fig_theme.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NROLES 21
typedef struct { uint32_t c[NROLES]; } row_t;   // the last value is the seed it was made from
#define NSCH (sizeof ROWS / sizeof ROWS[0])

// The schemes shipped (the round shell's neutral scheme: a seed's hue at chroma 12 for primary, 4 for the neutrals,
// tertiary from #FFB020, error (25, 84); generated with material-color-utilities, not on the device).
// primary, primaryDim, onPrimary, primaryContainer, tertiary, surfaceContainerLow, surfaceContainer,
// surfaceContainerHigh, onSurface, onSurfaceVariant, outline, error, onError, errorContainer, onErrorContainer, errorDim,
// onBackground, onPrimaryContainer, outlineVariant, secondaryDim, and the seed (neutral scheme, generated with the prototype's material-color-utilities; see theme.h)
static const row_t ROWS[] = {
    { { 0xe7dff2, 0xd9d1e3, 0x423d4b, 0x494453, 0xfbc575, 0x272529, 0x323033, 0x3d3b3e, 0xece6eb, 0xd1cdd1, 0xa8a4a9, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xe5ddef, 0x888489, 0xd8d3d8, 0x8858f8 } },
    { { 0xfddbd2, 0xeecdc4, 0x503a34, 0x58423b, 0xfbc575, 0x2b2422, 0x362f2d, 0x413a38, 0xf2e5e2, 0xd8cbc8, 0xafa3a0, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xfad9cf, 0x8e8381, 0xded2ce, 0xd97757 } },
    { { 0xd7e4ef, 0xc9d6e0, 0x354149, 0x3c4851, 0xfbc575, 0x242628, 0x2e3133, 0x393c3e, 0xe7e8ea, 0xcdced0, 0xa4a6a8, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xd5e2ec, 0x848688, 0xd3d4d7, 0xf4f4f6 } },
    { { 0xf3e0c5, 0xe4d2b8, 0x493e2b, 0x514531, 0xfbc575, 0x292520, 0x34302a, 0x3f3b35, 0xefe7de, 0xd5cdc4, 0xaca59d, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xf0ddc3, 0x8b857d, 0xdbd3cb, 0xf3ae07 } },
    { { 0xd9e4f0, 0xcbd6e2, 0x36404a, 0x3e4852, 0xfbc575, 0x242628, 0x2f3133, 0x3a3c3e, 0xe8e8eb, 0xcdced1, 0xa5a6a9, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xd7e1ee, 0x848688, 0xd4d4d7, 0x9bc2e5 } },
    { { 0xeee1c5, 0xe0d3b8, 0x463f2b, 0x4e4631, 0xfbc575, 0x282520, 0x33302a, 0x3e3b35, 0xeee7de, 0xd3cdc4, 0xaaa59d, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xecdfc3, 0x8a857d, 0xdad3cb, 0xfacd35 } },
    { { 0xf3d2d1, 0xe5c5c3, 0x4a3534, 0x584140, 0xfbc575, 0x2b2424, 0x362f2e, 0x413a39, 0xf2e5e4, 0xd8cbca, 0xaea3a2, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xfad8d7, 0x8e8383, 0xded2d1, 0xe52b3f } },
    { { 0xd4e6e9, 0xc6d8db, 0x324245, 0x39494c, 0xfbc575, 0x232627, 0x2e3132, 0x393c3d, 0xe6e8e9, 0xcccecf, 0xa3a6a7, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xd2e3e7, 0x838687, 0xd2d5d5, 0xffffff } },
    { { 0xfddbd5, 0xeecdc7, 0x503a36, 0x58413d, 0xfbc575, 0x2b2423, 0x362f2d, 0x413a38, 0xf2e5e3, 0xd8cbc9, 0xafa3a1, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xfad9d3, 0x8e8381, 0xded2cf, 0xfa674f } },
    { { 0xd7e7d9, 0xc9d8cb, 0x354339, 0x3c4a40, 0xfbc575, 0x232724, 0x2e312e, 0x393c39, 0xe7e9e4, 0xcdcfca, 0xa4a6a2, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xd4e4d6, 0x848682, 0xd3d5d0, 0x8ad7a7 } },
    { { 0xf8dbe4, 0xe9cdd6, 0x4d3a41, 0x554148, 0xfbc575, 0x2a2426, 0x352f31, 0x403a3b, 0xf1e5e7, 0xd6cbcd, 0xada3a5, 0xffbeb7, 0x400002, 0x93000a, 0xffd7d2, 0xff8073, 0xffffff, 0xf5d9e2, 0x8c8385, 0xddd2d4, 0xffb0cf } },
};

// The same seeds' vivid schemes (FIG_SEED_VIVID: material-color-utilities' SchemeTonalSpot, dark, watch, spec 2025, the
// circular prototype's scheme(seed, 'seed'): more of the seed's hue in the containers), and the rest of the pill as that
// prototype makes it (HCT hue + 180, chroma 14, tone 22; content chroma 10, tone 82). Generated, not made on the device.
static const row_t VIVID[] = {
    { { 0xd6c5ff, 0xc8b8f0, 0x372a58, 0x4c3f6f, 0xffc2ec, 0x27242f, 0x322f3a, 0x3d3a45, 0xede5f4, 0xd2cbda, 0xa9a3b1, 0xffbdc3, 0x3f000f, 0x7d2938, 0xffd6d9, 0xf38593, 0xffffff, 0xe7daff, 0x898391, 0xdad0ea, 0x8858f8 } },
    { { 0xffbfac, 0xfcad95, 0x542313, 0x6e3725, 0xf6cf83, 0x32221d, 0x3d2c27, 0x493732, 0xffe2da, 0xe4c8c0, 0xb9a099, 0xffbeb9, 0x3f0004, 0x7e2a29, 0xffd7d4, 0xf58680, 0xffffff, 0xffd8cc, 0x98817a, 0xf0c6b9, 0xd97757 } },
    { { 0xa9deff, 0x9cd0f1, 0x003d54, 0x0b4c67, 0xc1ccff, 0x1e272d, 0x283238, 0x333d43, 0xdfe9f2, 0xc5cfd7, 0x9da7af, 0xffbeb9, 0x3f0004, 0x7e2a29, 0xffd7d4, 0xf58680, 0xffffff, 0xbfe5ff, 0x7d878e, 0xc3d7e6, 0xf4f4f6 } },
    { { 0xfdd186, 0xeec37a, 0x4c3400, 0x5e4202, 0xffc19e, 0x2d2416, 0x382f20, 0x443a2a, 0xf6e6d0, 0xdcccb6, 0xb2a490, 0xffbfb0, 0x3b0600, 0x7d2c19, 0xffd7ce, 0xf4886d, 0xffffff, 0xffdba1, 0x918471, 0xe9d1ae, 0xf3ae07 } },
    { { 0xaad6fe, 0x9dc9ef, 0x003756, 0x194a6b, 0xc9c9ff, 0x1f272e, 0x293139, 0x343c44, 0xe1e9f3, 0xc7cfd9, 0x9ea7b0, 0xffbeb9, 0x3f0004, 0x7e2a29, 0xffd7d4, 0xf58680, 0xffffff, 0xc7e3ff, 0x7e868f, 0xc6d6e8, 0x9bc2e5 } },
    { { 0xf4d889, 0xe5ca7c, 0x483800, 0x574502, 0xffc28e, 0x2b2516, 0x363020, 0x413b2b, 0xf2e7d0, 0xd8cdb7, 0xaea590, 0xffbfb0, 0x3b0600, 0x7d2c19, 0xffd7ce, 0xf4886d, 0xffffff, 0xfade8e, 0x8e8571, 0xe3d3ae, 0xfacd35 } },
    { { 0xffbebc, 0xf9a9a8, 0x532021, 0x6f3636, 0xffc2ec, 0x322221, 0x3d2c2c, 0x493736, 0xfee2e0, 0xe3c8c6, 0xb9a09f, 0xffbfb0, 0x3b0600, 0x7d2c19, 0xffd7ce, 0xf4886d, 0xffffff, 0xffd7d5, 0x97807f, 0xe6bdbb, 0xe52b3f } },
    { { 0xa9eef9, 0x9bdfeb, 0x00474f, 0x004f58, 0xabd3fd, 0x1c282a, 0x263235, 0x313e40, 0xddebed, 0xc3d0d3, 0x9ba8ab, 0xffbeb9, 0x3f0004, 0x7e2a29, 0xffd7d4, 0xf58680, 0xffffff, 0xa7ebf7, 0x7b888a, 0xbfd9de, 0xffffff } },
    { { 0xffbfb3, 0xfaaa9c, 0x532118, 0x6f362d, 0xfaca82, 0x32221f, 0x3d2c29, 0x493734, 0xffe2dd, 0xe4c8c3, 0xb9a09b, 0xffbdc3, 0x3f000f, 0x7d2938, 0xffd6d9, 0xf38593, 0xffffff, 0xffd7d0, 0x98807c, 0xf0c5bd, 0xfa674f } },
    { { 0xb6f0c9, 0xa8e1bb, 0x0f492d, 0x195034, 0xd5eba7, 0x1e2821, 0x28332b, 0x333e36, 0xdfebe0, 0xc5d1c6, 0x9da99e, 0xffbeb9, 0x3f0004, 0x7e2a29, 0xffd7d4, 0xf58680, 0xffffff, 0xb4edc6, 0x7d897f, 0xc3dac8, 0x8ad7a7 } },
    { { 0xffbbd5, 0xf3acc7, 0x512137, 0x6a364d, 0xf2c6fa, 0x302227, 0x3b2c32, 0x47373d, 0xfae2e9, 0xe0c8cf, 0xb6a0a7, 0xffbdc3, 0x3f000f, 0x7d2938, 0xffd6d9, 0xf38593, 0xffffff, 0xffd5e3, 0x948087, 0xeac5d1, 0xffb0cf } },
};
static const uint32_t VIVID_REST[][2] = {
    { 0x333721, 0xcdcdb9 }, { 0x25383d, 0xc1ced2 }, { 0x453021, 0xe0c7b8 }, { 0x2d3543, 0xc8ccd8 }, { 0x43311f, 0xdec8b6 }, { 0x303444, 0xcacbd8 }, { 0x243839, 0xc1cfcf }, { 0x472f2a, 0xe1c6c1 }, { 0x24383b, 0xc1ced1 }, { 0x412f3b, 0xdac7d1 },
    { 0x253932, 0xc1cfc8 },
};
// the seed's flat tones (HCT of its hue): field (11, 4), band (14, 10), knob (22, 14), knobHi (28, 16), ghost (23, 14), tick (62, 10), vivid (64, 72)
static const uint32_t TONES[][7] = {
    { 0x1e1d20, 0x25222d, 0x373243, 0x453f53, 0x393445, 0x9993a1, 0xa887ff },
    { 0x231c1a, 0x30201b, 0x472f28, 0x583b32, 0x49312a, 0xa9918a, 0xff6e3d },
    { 0x1b1e20, 0x1b252b, 0x273740, 0x324550, 0x2a3942, 0x8d979f, 0x00a6e0 },
    { 0x211d18, 0x2b2214, 0x40331d, 0x4f4026, 0x42351f, 0xa29480, 0xcb9000 },
    { 0x1c1e20, 0x1d252c, 0x293642, 0x344452, 0x2c3844, 0x8f97a0, 0x00a4f2 },
    { 0x201d18, 0x292314, 0x3c341d, 0x4b4126, 0x3e361f, 0x9e9581, 0xbc9700 },
    { 0x221c1c, 0x30201f, 0x472e2e, 0x583b3a, 0x493130, 0xa9908f, 0xff6b6e },
    { 0x1b1e1f, 0x192628, 0x24383b, 0x2e464a, 0x263a3d, 0x8b989b, 0x00abbd },
    { 0x231c1b, 0x30201d, 0x472f2a, 0x583b36, 0x49312c, 0xa9908c, 0xff6d55 },
    { 0x1b1e1c, 0x1c261f, 0x28382d, 0x334739, 0x2a3b2f, 0x8d998f, 0x00b26e },
    { 0x221c1e, 0x2e2025, 0x442f37, 0x553b45, 0x463139, 0xa59197, 0xfb64ad },
};

#include "esp_heap_caps.h"

// The panel takes 16 bits: the frame is dithered to RGB565 on the way out (gfx.c, an ordered dither whose offsets don't
// average to zero, so a flat colour lands a few levels off, red and blue more than green: a light grey turns pink, a
// dark brown olive). The vivid schemes and the colour fields (FIG_SEED_VIVID, fig_field) are sent as the input whose
// dithered mean is closest to their value, channel by channel, so the glass shows the prototype's colours; a value within
// 3 of a level the panel shows without dither is sent as that level, so a flat field has no grain. (The neutral
// schemes are as they were: their goldens are the OS's.)
static int expand5(int l) { return (l << 3) | (l >> 2); }
static int expand6(int l) { return (l << 2) | (l >> 4); }
static float sent_mean(int u, bool six)
{
    int s = 0;
    for (int off = six ? -2 : -4; off <= (six ? 1 : 3); off++) {
        int v = u + off; v = v < 0 ? 0 : v > 255 ? 255 : v;
        s += six ? expand6(v >> 2) : expand5(v >> 3);
    }
    return s / (six ? 4.0f : 8.0f);
}
static int sent_as(int v, bool six)
{
    if (v == 0 || v == 255) return v;
    // a level the panel shows flat (every dither offset lands in the same bucket) when one is within 3 of the value: a
    // flat field with no dither grain (a grey's grain read green on the glass)
    int flat = -1, fd = 4;
    for (int l = 0; l < (six ? 64 : 32); l++) {
        int shown = six ? expand6(l) : expand5(l), u = six ? 4 * l + 2 : 8 * l + 4;
        if (u <= 255 && abs(shown - v) < fd) { fd = abs(shown - v); flat = u; }
    }
    if (flat >= 0) return flat;
    int best = v; float bd = 1e9f;
    for (int u = v - 12; u <= v + 12; u++) {
        if (u < 0 || u > 255) continue;
        float d = fabsf(sent_mean(u, six) - v) + 0.01f * (u > v ? u - v : v - u);
        if (d < bd) { bd = d; best = u; }
    }
    return best;
}
// gfx_trunc: the nearest colour with no dither in it (gfx__dither), a near-grey as a grey
static fig_color_t flat5(fig_color_t c)
{
    float v[3] = { c.r, c.g, c.b }, mx = fmaxf(c.r, fmaxf(c.g, c.b)), mn = fminf(c.r, fminf(c.g, c.b));
    if (mx - mn <= 12.5f / 255) v[0] = v[1] = v[2] = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
    for (int i = 0; i < 3; i++) v[i] = expand5((int)lroundf(v[i] * 31)) / 255.0f;
    return (fig_color_t){ v[0], v[1], v[2] };
}
fig_color_t fig__panel_true(uint32_t h)
{
    if (gfx_trunc) return flat5(fig_hex(h));
    int r = (h >> 16) & 255, g = (h >> 8) & 255, b = h & 255;
    return (fig_color_t){ sent_as(r, false) / 255.0f, sent_as(g, true) / 255.0f, sent_as(b, false) / 255.0f };
}

static fig_theme_t *themes;                  // PSRAM (internal RAM stays flat): the neutral rows, then the vivid ones

// In the neutral schemes the seed's flat tones that fill shapes (field, band, knob, knobHi, ghost) keep a third of their
// chroma, as the neutral containers do: at chroma 10–16 a warm seed's dark tones read brown (2026-11-03: the
// mode dial's items and the thermostat's knob in the Clock's yellow). The tick and the vivid mark keep theirs.
static fig_color_t calm(uint32_t h)
{
    float r = ((h >> 16) & 255) / 255.0f, g = ((h >> 8) & 255) / 255.0f, b = (h & 255) / 255.0f;
    float l = 0.299f * r + 0.587f * g + 0.114f * b, k = 1 / 3.0f;
    return (fig_color_t){ l + (r - l) * k, l + (g - l) * k, l + (b - l) * k };
}
static fig_theme_t fallback;
static bool ready;

// A warm seed's neutral scheme (red, orange, yellow: Timer's and Sample UI's) has its surfaces,
// outlines and text at chroma 4 of the seed's hue, and its primary container at chroma 12: on black, at those dark
// tones, that reads as brown and muddy warm grey (an app's Settings in an orange seed's colours: a warm
// grey, and the checked row going red as it shrank and faded at the top of the list). Those roles are grey
// there (the luminance kept, sent as the grey the panel shows without a tint: fig__panel_true); the hue stays in
// primary, the text on containers and the tertiary. Cool seeds' greys keep their faint tint (it reads clean).
static bool warm_seed(uint32_t seed);
static fig_color_t grey_of(uint32_t h)
{
    // the panel's nearest grey with no dither and no cast: red and blue on the 5-bit level nearest the luminance, green on
    // the 6-bit level nearest that (within 1), each sent as the input every dither offset keeps on its level (snapping
    // each channel on its own put red and blue 4 above green: a magenta grey on the glass)
    float l = 0.299f * ((h >> 16) & 255) + 0.587f * ((h >> 8) & 255) + 0.114f * (h & 255);
    int l5 = (int)lroundf(l / 255 * 31), l6 = 0, d6 = 999;
    if (l5 > 30) l5 = 30;                           // (8 × 31 + 4 is past 255: the top level isn't flat)
    int v5 = expand5(l5);
    for (int k = 0; k < 63; k++) if (abs(expand6(k) - v5) < d6) { d6 = abs(expand6(k) - v5); l6 = k; }
    return (fig_color_t){ (8 * l5 + 4) / 255.0f, (4 * l6 + 2) / 255.0f, (8 * l5 + 4) / 255.0f };
}
// the roles made grey (theme.h's order, as ROWS lists them): primaryContainer, surfaceContainerLow, surfaceContainer,
// surfaceContainerHigh, onSurface, onSurfaceVariant, outline, outlineVariant, secondaryDim
static const int GREY_ROLES[] = { 3, 5, 6, 7, 8, 9, 10, 18, 19 };

static float hue_of(uint32_t c, float *sat)
{
    float r = ((c >> 16) & 255) / 255.0f, g = ((c >> 8) & 255) / 255.0f, b = (c & 255) / 255.0f;
    float mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b), d = mx - mn;
    *sat = mx > 0 ? d / mx : 0;
    if (d <= 0) return 0;
    float h = mx == r ? (g - b) / d : mx == g ? 2 + (b - r) / d : 4 + (r - g) / d;
    h *= 60;
    return h < 0 ? h + 360 : h;
}

static bool warm_seed(uint32_t seed)
{
    float sat, h = hue_of(seed, &sat);
    return sat >= 0.1f && (h < 75 || h > 300);
}

const fig_theme_t *fig_theme_for_seed(uint32_t seed)
{
    if (!ready) {
        themes = heap_caps_calloc(2 * NSCH, sizeof(fig_theme_t), MALLOC_CAP_SPIRAM);
        if (!themes) { fallback.primary = fallback.onSurface = fallback.timeText = fig_hex(0xffffff); return &fallback; }
        for (size_t j = 0; j < 2 * NSCH; j++) {
            size_t i = j % NSCH;
            bool viv = j >= NSCH;
            fig_color_t *t = (fig_color_t *)&themes[j];
            for (int k = 0; k < NROLES; k++) t[k] = viv ? fig__panel_true(VIVID[i].c[k]) : fig_hex(ROWS[i].c[k]);
            fig_theme_t *th = &themes[j];
            th->toneField = fig__panel_true(TONES[i][0]); th->toneBand = fig__panel_true(TONES[i][1]); th->toneKnob = fig__panel_true(TONES[i][2]);
            th->toneKnobHi = fig__panel_true(TONES[i][3]); th->toneGhost = fig__panel_true(TONES[i][4]); th->toneTick = fig__panel_true(TONES[i][5]);
            if (!viv && warm_seed(ROWS[i].c[NROLES - 1])) {
                for (size_t r = 0; r < sizeof GREY_ROLES / sizeof GREY_ROLES[0]; r++) t[GREY_ROLES[r]] = grey_of(ROWS[i].c[GREY_ROLES[r]]);
            }
            if (!viv && warm_seed(ROWS[i].c[NROLES - 1])) {      // (a third of a warm hue still read olive: the
                th->toneField = grey_of(TONES[i][0]); th->toneBand = grey_of(TONES[i][1]);   // thermostat's knob)
                th->toneKnob = grey_of(TONES[i][2]); th->toneKnobHi = grey_of(TONES[i][3]); th->toneGhost = grey_of(TONES[i][4]);
            } else if (!viv) {
                th->toneField = calm(TONES[i][0]); th->toneBand = calm(TONES[i][1]); th->toneKnob = calm(TONES[i][2]);
                th->toneKnobHi = calm(TONES[i][3]); th->toneGhost = calm(TONES[i][4]);
            }
            th->vivid = fig__panel_true(TONES[i][6]);
            themes[j].timeText = fig_hex(0xc6c6c6);
            themes[j].track = fig_hex(0x303030);
            themes[j].success = fig_hex(0x9cd593); themes[j].onSuccess = fig_hex(0x023909);
            themes[j].successContainer = fig_hex(0x2d4f2a); themes[j].onSuccessContainer = fig_hex(0xb8f1ad);
            themes[j].warning = fig_hex(0xfdbb3b); themes[j].onWarning = fig_hex(0x422c00);
            themes[j].warningContainer = fig_hex(0x5d4209); themes[j].onWarningContainer = fig_hex(0xffdeab);
            themes[j].info = fig_hex(0x9dcbfb); themes[j].onInfo = fig_hex(0x003355);
            themes[j].infoContainer = fig_hex(0x25496a); themes[j].onInfoContainer = fig_hex(0xcfe5ff);
            themes[j].onTertiary = fig_hex(0x412d00);
            th->ringMove = fig_hex(0xff1254); th->ringExercise = fig__panel_true(0x92e82a); th->ringStand = fig__panel_true(0x1eeaef);   // (the red: levels the dither keeps flat)
            // the pill's rest: in the neutral schemes the scheme's own grey with its text (as FIG_PILL_TONE_NEUTRAL), not
            // the seed's opposite hue at tone 22, which was olive under a lavender fill and brown under a blue one (the
            // volume and brightness discs in Settings; 2026-11-06); the vivid schemes keep theirs
            themes[j].pillRest = viv ? fig__panel_true(VIVID_REST[i][0]) : themes[j].surfaceContainerHigh;
            themes[j].onPillRest = viv ? fig__panel_true(VIVID_REST[i][1]) : themes[j].onSurface;
            if (gfx_trunc) for (size_t k = 0; k < sizeof *th / sizeof *t; k++) t[k] = flat5(t[k]);
        }
        ready = true;
    }
    fig_theme_t *set = seed & FIG_SEED_VIVID ? themes + NSCH : themes;
    seed &= 0xffffff;
    static uint32_t last; static int lastBest = -1;       // (a face an app draws has a colour of its own: asked for all frame long)
    if (lastBest >= 0 && seed == last) return &set[lastBest];
    int best = 0;
    float bd = 1e9f, ss, hs = hue_of(seed, &ss);
    for (size_t i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        uint32_t rs = ROWS[i].c[NROLES - 1];
        if (rs == seed) return &set[i];
        float sr, hr = hue_of(rs, &sr), dh = hs - hr;
        if (dh < 0) dh = -dh;
        if (dh > 180) dh = 360 - dh;
        // grey seeds go to the greyest scheme; others to the nearest hue among the coloured ones
        float d = ss < 0.1f ? (sr < 0.1f ? sr : 1e6f) : (sr < 0.1f ? 1e6f : dh);
        if (d < bd) { bd = d; best = (int)i; }
    }
    last = seed; lastBest = best;
    return &set[best];
}
