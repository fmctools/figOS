// App icon artwork an app's icon as a full-bleed disc in one flat colour with a flat
// picture on it, made at build time by tools/gen-app-icons.py from an SVG (design/round-shell/icons/NAME.svg).
//
// The flat form (1.7, what the tool makes): the disc's colour and the picture as two coverage masks (A8: "glyph", then
// "accent" over it), each tinted with its colour, at five disc sizes (128, 92, 66, 48, 36 px), cropped to the picture.
// The OS draws the disc with its analytic antialiased circle at the exact fractional size and centre, then each mask
// from the smallest made size at or above the target, resampled bilinearly (fixed point) at a fractional offset: no
// rounding of the size or the position, so nothing steps or aliases while an icon scales or moves.
// The colour form (1.8, what the tool makes from an SVG without a "glyph" group): full-colour art (layers, gradients,
// translucency, a bitmap) flattened over the disc's colour, as indices into one palette of up to 256 colours (index 0 is
// the disc itself), at the same five sizes, cropped to the art. Drawn like the masks: the analytic disc, then the
// indices of the smallest made size at or above the target, bilinear in fixed point at the exact fractional offset;
// pixels where all four samples are the disc are skipped. The art is clipped inside the disc by the tool, so the
// disc's antialiased edge stays the OS's.
// The RGBA form (1.6): premultiplied RGBA bitmaps (size[], n > 0), still drawn for icons made by the 1.6 tool.
//
//   tools/gen-app-icons.py NAME [--svg design/round-shell/icons/NAME.svg] [--out apps/NAME/NAME_icon.c]
//   → const fig_app_icon_t NAME_ICON;      in the app: .icon_image = &NAME_ICON  (keep .icon as the fallback glyph)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_nav.h"

typedef struct { uint16_t w, h; const uint32_t *px; } fig_bitmap_t;   // premultiplied RGBA, bytes R G B A (0xAABBGGRR)
/// A coverage mask (0…255 a pixel, w × h, row after row) at (x, y) in its size's d × d box; px NULL: none.
/// The tool leaves a transparent pixel round it, so sampling at its edges fades to nothing.
typedef struct { uint8_t x, y, w, h; const uint8_t *px; } fig_mask_t;
/// One made size: the disc's diameter d and the two masks.
typedef struct { uint8_t d; fig_mask_t glyph, accent; } fig_icon_masks_t;

/// One made size of the colour form: the disc's diameter d and the art's palette indices (0: the disc).
typedef struct { uint8_t d; fig_mask_t m; } fig_icon_image_t;

typedef struct fig_app_icon {
    uint8_t n;                                     // RGBA sizes, largest first (0: the flat form)
    fig_bitmap_t size[4];
    // ----- appended the flat form -----
    uint32_t disc, glyph, accent;                  // 0xRRGGBB
    uint8_t nm;                                    // mask sizes, largest first
    fig_icon_masks_t mask[6];
    // ----- appended the colour form -----
    const uint32_t *pal;                           // 0xRRGGBB; pal[0] is the disc
    uint16_t npal;
    uint8_t nc;                                    // colour sizes, largest first
    fig_icon_image_t img[6];
} fig_app_icon_t;

struct fig_app;
/// The app's icon centred on (cx, cy), d px across, through f at alpha a: its artwork (icon_image), else its draw_icon,
/// else its glyph on a disc of its primary colour (the old look).
void fig_app_icon(const fig_xf_t *f, float a, const struct fig_app *app, float cx, float cy, float d);
/// The same, multiplied toward black by dim (1: as it is; the launcher's sphere dims its rims).
void fig_app_icon_dim(const fig_xf_t *f, float a, const struct fig_app *app, float cx, float cy, float d, float dim);
/// The artwork alone (false: the app has none).
bool fig_app_icon_art(const fig_xf_t *f, float a, const fig_app_icon_t *ic, float cx, float cy, float d, float dim);
