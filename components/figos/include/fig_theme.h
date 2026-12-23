// Colour roles for the shell, per seed colour (an app's accent): the neutral scheme of the round shell's build spec:
// material-color-utilities 0.4.0, DynamicScheme(TONAL_SPOT, dark,
// contrast 0, platform 'watch', spec 2025) with primary (the seed's hue, chroma 12), secondary/neutral/neutral variant
// (hue, 4), tertiary (hue of #FFB020, 36), error (25, 84); errorDim = errorContainer's hue and chroma at tone 68. Only
// the app's own art carries strong colour. Background is black; TimeText uses onBackground at tone 80 (timeText).
#pragma once
#include "fig_gfx.h"

// Spacing tokens (px; 2 px a dp): Material 3's 4 dp scale. Space between and inside elements comes from these, never
// from literals: a container's inner padding is FIG_PAD_* (the content keeps at least that far from every edge).
#define FIG_SPACE_XXS   4.0f      //  2 dp
#define FIG_SPACE_XS    8.0f      //  4 dp
#define FIG_SPACE_S    12.0f      //  6 dp
#define FIG_SPACE_M    16.0f      //  8 dp
#define FIG_SPACE_L    24.0f      // 12 dp
#define FIG_SPACE_XL   32.0f      // 16 dp
#define FIG_SPACE_XXL  48.0f      // 24 dp
#define FIG_PAD_CHIP    FIG_SPACE_XS   // small containers (a badge, a 2048 tile, a chip): label to edge
#define FIG_PAD_BUTTON  FIG_SPACE_M    // buttons and cards
#define FIG_PAD_SCREEN  FIG_SPACE_L    // content to the screen's safe edge

// Corner radius tokens (px): Wear's corner scale (design/round-shell/wear-m3-spec.md §5.1) at the sizes the toolkit draws.
// A shape's radius comes from these, never from literals.
#define FIG_RADIUS_FULL(h) ((h) * 0.5f) // a stadium or a circle: half the shape's height (a 64 px CompactButton: 32)
#define FIG_RADIUS_S   16.0f          // Small (8 dp): a pressed quick-settings tile
#define FIG_RADIUS_M   36.0f          // Medium (18 dp): a card, a dialog's square button, a Link card
#define FIG_RADIUS_L   52.0f          // Large (26 dp): a button row (a list item's r0), a slider

// Stroke widths (px) for arcs, rings and lines (fig_gfx_arc, fig_gfx_line). Multiply by f->k when drawing through f.
#define FIG_STROKE_HAIRLINE   2.0f    // a divider, a guide shown while dragging (fig_divider draws one)
#define FIG_STROKE_MARK       4.0f    // ticks, the small progress ring round a launcher icon or a complication
#define FIG_STROKE_TRACK      8.0f    // a thin ring at the rim (a complication's range, a countdown round the glass)
#define FIG_STROKE_INDICATOR 12.0f    // the scroll and level indicators (6 dp)
#define FIG_STROKE_RING      16.0f    // a progress ring (Wear's small CircularProgressIndicator, 8 dp)
#define FIG_STROKE_RING_L    24.0f    // a large progress ring (12 dp: Settings › Battery)

// Icon sizes (px) for fig_icon: the sizes the toolkit draws its own icons at.
#define FIG_ICON_SIZE_S  24.0f             // inside a small control (the switch's check), a chip, a complication
#define FIG_ICON_SIZE_M  36.0f             // a round button's glyph, a status line's icon
#define FIG_ICON_SIZE_L  48.0f             // a dialog's icon, the slider's − and +, the EdgeButton's icon beside a label
#define FIG_ICON_SIZE_XL 64.0f             // an icon alone in an EdgeButton or a big circle

// State layers: the content colour drawn over a container at this alpha (Material's state layers).
#define FIG_STATE_PRESSED  0.10f      // a finger down: fig_rrect(…, th->onSurface, a * FIG_STATE_PRESSED) over the container
#define FIG_STATE_DISABLED 0.38f      // content that can't be used now (the text view's Undo with nothing to undo)

/// The smallest touch target (px across, 48 dp): a control's hit area is at least this wide and tall.
#define FIG_TARGET_MIN 96.0f

typedef struct {
    fig_color_t primary, primaryDim, onPrimary, primaryContainer, tertiary;
    fig_color_t surfaceContainerLow, surfaceContainer, surfaceContainerHigh, onSurface, onSurfaceVariant, outline, error;
    fig_color_t onError, errorContainer, onErrorContainer, errorDim, onBackground;
    fig_color_t onPrimaryContainer, outlineVariant, secondaryDim;
    fig_color_t seed;                 // the seed itself (an avatar's fill), not a role
    fig_color_t timeText, track;
    // its seed's scheme when the colour carries a meaning: success (level, done, connected), warning (low, soon), info
    // (a neutral notice). Material tones on dark from HCT (success hue 145, chroma 40; warning 80, 52; info 250, 36): the
    // colour at tone 80, content on it at 20, its container at 30, content on the container at 90. -----
    fig_color_t success, onSuccess, successContainer, onSuccessContainer;
    fig_color_t warning, onWarning, warningContainer, onWarningContainer;
    fig_color_t info, onInfo, infoContainer, onInfoContainer;
    fig_color_t onTertiary;
    // the pill slider's rest (design/round-shell/slider.md): in the neutral schemes the scheme's grey
    // (surfaceContainerHigh, content onSurface, because the opposite hue at tone 22 read olive or brown); in the
    // vivid schemes a dark tone of the hue opposite the seed's: HCT (hue + 180, chroma 14, tone 22), content (10, 82)
    fig_color_t pillRest, onPillRest;
    // the seed's own flat tones (HCT of its hue at a fixed chroma and tone, the same in both schemes), for controls drawn
    // as flat shapes on black rather than as containers (the circular controls, design/round-shell/circular/circular.md):
    // toneField (tone 11), toneBand (14), toneKnob (22), toneKnobHi (28: the mode dial's items), toneGhost (23), toneTick
    // (62), and vivid (tone 64, chroma 72: the seed at full strength, a mark or an indicator)
    fig_color_t toneField, toneBand, toneKnob, toneKnobHi, toneGhost, toneTick, vivid;
    // the day's activity, the same in every scheme and at full strength: calories (red), exercise (green), stand (cyan).
    // A ring's track is its own colour dimmed: fig_color_dim(th->ringStand, FIG_RING_TRACK)
    fig_color_t ringMove, ringExercise, ringStand;
} fig_theme_t;
#define FIG_RING_TRACK 0.22f

/// A seed with this bit set (`.seed = 0xFA674F | FIG_SEED_VIVID`) gets the seed's vivid scheme: Material's TonalSpot (dark,
/// watch) instead of the round shell's neutral one, so its containers carry the seed's hue. No
/// app in apps/ uses it, because its containers read brown. The same shipped seeds; the OS's chrome over its screens (the
/// EdgeButton, the top bar, its blind, dialogs) takes it too.
#define FIG_SEED_VIVID 0x1000000u

/// The scheme for a seed colour (0xRRGGBB, | FIG_SEED_VIVID for its vivid scheme): one shipped for it, else the shipped one nearest in hue (a grey seed: the
/// greyest). Never NULL.
const fig_theme_t *fig_theme_for_seed(uint32_t seed);

// ----- colour fields: one flat colour under a screen (design/round-shell/circular/circular.md) -----
// The glass is filled edge to edge with the field, and the controls on it take tones of the same hue (figOS defines
// them in circ.c for the dot dial, twin wheels, thermostat, completing ring and cross pad). A screen asks for one with fig_screen_t.field: the OS fills the glass under its .draw
// (through the screen's transform) and draws its top bar's capsule in the field's bar and barInk. A light field costs
// AMOLED power that black doesn't: keep it to the screens whose look depends on it.
enum {
    FIG_FIELD_NONE,                   // black (the default); fig_field(FIG_FIELD_NONE) is the theme and its seed's tones
    FIG_FIELD_HEAT,                   // yellow: the thermostat
    FIG_FIELD_DOT,                    // orange round a black disc: the dot dial
    FIG_FIELD_RING,                   // warm grey: the completing ring
    FIG_FIELD_PAD,                    // cream: the cross pad (Level)
    FIG_FIELD_LIGHT,                  // a light page: the twin wheels' light look
    FIG_FIELD_COUNT
};
typedef struct {
    fig_color_t field;                // the glass (FIG_FIELD_NONE: black)
    fig_color_t band, lower;          // a band across the field and the field below it (the thermostat's ruler)
    fig_color_t knob, knobHi, ghost, tick, vivid;   // flat parts, held, a value ghosted behind, fine marks, the one accent
    fig_color_t disc, boxFill;        // a disc set in the field (the dot dial's black, the pad's deeper cream); a box cut
                                      // through the page (the wheels')
    // the theme's roles as they read on this field
    fig_color_t primary, onPrimary, onSurface, onSurfaceVariant, outlineVariant, surfaceContainerLow, pillRest, onPillRest;
    fig_color_t bar, barInk, status;  // the top bar's capsule and its ink on it; a line of status under a control
} fig_field_t;
/// The field's colours, resolved: its own tones over the theme of the screen being drawn (call it inside a draw
/// callback; outside one, the system's). Valid until the next call.
const fig_field_t *fig_field(int id);
