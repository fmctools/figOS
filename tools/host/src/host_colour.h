// Colour checks and the glass view (colour.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define COLOUR_TINT_MIN 6          // a flat area's chroma (max − min of its mean, levels) from which a grey carries a tint
#define COLOUR_TINT_MAX 22         // ... up to which it is a grey with a tint, not a chosen colour
#define COLOUR_TINT_LUMA 120       // ... at a luminance up to this (a warm hue reads brown at dark tones)
#define COLOUR_CAST_LUMA 160       // the dither-cast check: flat areas up to this luminance (near white a cast is the clamp's)
#define COLOUR_CAST_MIN 4.0f       // the dither moving R or B against G by this many levels on average: a cast (the
                                   // dither's own 2-level green cast at dark levels is under it: found, README "Colour")
#define COLOUR_SHIFT_MAX 2.5f      // a golden comparison: a flat area's mean moved by more than this in a channel
#define COLOUR_REGION_BLOCKS 4     // 8 × 8 blocks a problem covers at least (256 px)

typedef struct {
    const char *check;             // neutral-tint, dither-cast
    char msg[200];
    int box[4];                    // x0 y0 x1 y1, the panel's pixels
} colour_problem_t;

/// The colour checks on a panel image (RGB888, the RGB565 expanded) and, when given, the frame before the dither
/// (dither-cast needs it). Returns the problems found (each check's largest region).
int colour_check(const uint8_t *panel, const uint8_t *frame, int w, int h, colour_problem_t *out, int cap);
/// A picture against its golden by colour regions: the largest region of flat blocks whose mean moved by more than
/// COLOUR_SHIFT_MAX, in 8 × 8 blocks (0: none), its box and its mean shift per channel.
int colour_compare(const uint8_t *a, const uint8_t *golden, int w, int h, int box[4], float shift[3]);

/// The glass view's transform (the profile's "glass"; uncalibrated until "measured" is true).
typedef struct {
    bool measured;
    float gamma, black, matrix[9];
    bool has_curve;
    float curve[3][33];
} colour_glass_t;
extern colour_glass_t colour_glass;
void colour_glass_apply(uint8_t *rgb, int npx);
