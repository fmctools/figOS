// The pill slider, the rim slider and the split card (design/round-shell/slider.md): one shape family. A capsule, or the
// disc (a capsule with equal sides), is cut by a domed edge into two segments with a gap, the fill and the rest; neither is
// a clip of the other. A slider's drag axis is perpendicular to the way its surface leaves, so a page pushed from content
// has a vertical one, and swipe right is back; a horizontal one in a list row claims its drags (fig_screen_t.swipe_claim).
#pragma once
#include <stdbool.h>
#include "fig_nav.h"
#include "fig_spring.h"
#include "fig_text.h"

enum { FIG_PILL_V, FIG_PILL_H };
enum { FIG_PILL_S,        // 64 × 216 (H: 236 × 64): inline; its target is grown to 96 px
       FIG_PILL_M,        // 104 × 268 (H: 414 × 104): a list row
       FIG_PILL_L,        // 150 × 300, vertical only: beside content
       FIG_PILL_HALF_L,   // the left half of the disc, for two sliders on a page
       FIG_PILL_HALF_R,
       FIG_PILL_DISC };   // the whole screen, vertical; the fill is an EdgeButton grown
// Colour pairs for sliders side by side, each its own hue (the semantic roles, the same in every scheme): the fill is the
// role, the rest its container, the ink the matching on-colours. Two controls on one page must not read as one thing.
// Or one family in the app's own colours, so sound and brightness side by side don't clash in hue: NEUTRAL is the
// primary on a grey rest, QUIET a light grey on the same rest; side by side they differ in lightness, not in hue.
enum { FIG_PILL_TONE_DEFAULT, FIG_PILL_TONE_INFO /* blue */, FIG_PILL_TONE_WARNING /* amber */, FIG_PILL_TONE_SUCCESS /* green */,
       FIG_PILL_TONE_NEUTRAL /* primary on grey */, FIG_PILL_TONE_QUIET /* light grey on grey */ };
#define FIG_PILL_STOP_MIN 24.0f       // px between stops: one under the slop can't be aimed at (logged as an error)

typedef struct {                      // (the pill's own: fig_pill_init sets it)
    fig_spring_t v, ds, press, side;  // value, the edge's bend, held, the value's side
    fig_xf_t f;                       // where it was last drawn
    float age, v0, t0, tnow, tlast, vel, reach_lo, reach_hi;   // reach: how far the fillets run from the edge, each way
    int stop;
    bool dragging, down_in, told;
} fig_pill_state_t;

typedef struct {
    int axis, size;                   // FIG_PILL_V or _H; FIG_PILL_S…
    float x, y;                       // its box's top-left, for S, M, L; ignored by a half or the disc
    float *value;                     // 0…1, yours; changing it moves the pill
    const float *stops; int n;        // NULL: continuous; each stop in 0…1, FIG_PILL_STOP_MIN apart at least
    int icon, icon_off;               // at the fill's root (0: none); icon_off at 0
    void (*format)(float v, char *out, int n);    // the value's text, riding the edge; NULL: none
    void (*changed)(float v, bool done, void *ctx);   // each step, and with done on release
    void *ctx;
    float floor;                      // a disc over an EdgeButton: the y of the fill's root (0: the disc's bottom)
    int tone;                         // FIG_PILL_TONE_*: 0 the app's primary and pillRest
    bool tonal;                       // the fill in primaryContainer: something brighter beside it is the action
    bool center_value;                // the value centred in the fill (a number too big for the edge)
    bool no_fold;                     // the ends don't close: the fill and the rest keep their least at 0 and 1
    bool tap_sets;                    // a disc or half whose tap sets the value (others step toward the finger, 1/16 or a
                                      // stop: a slider that fills the screen must not jump on a stray touch)
    float nub, nub_hi;                // the fill's least and the rest's least, px (0: from the icon and the size)
    const fig_text_style_t *value_role;   // NULL: the size's
    fig_pill_state_t st;
} fig_pill_t;

/// After setting its fields (and on every enter): at *value, still.
void fig_pill_init(fig_pill_t *p);
/// In step: its springs, dt seconds.
void fig_pill_step(fig_pill_t *p, float dt);
/// In draw (or draw_moving, with fig_pill_moving_box): everything, through f.
void fig_pill_draw(const fig_xf_t *f, float a, fig_pill_t *p);
/// Over the slider, its target included (px on the screen, from where it was last drawn).
bool fig_pill_hit(const fig_pill_t *p, float x, float y);
/// In press: a finger down on it or up.
void fig_pill_press(fig_pill_t *p, float x, float y, bool down);
/// In tap: true when it took it.
bool fig_pill_tap(fig_pill_t *p, float x, float y);
/// In drag: true when it took it (on its axis, from a finger that went down on it).
bool fig_pill_drag(fig_pill_t *p, int phase, int axis, float dx, float dy, float v);
/// For .moving_box: the box that changes now (false: nothing moves). Put the pill in .draw_moving and nothing that
/// changes in .draw: above H 262 only the band is sent.
bool fig_pill_moving_box(const fig_pill_t *p, int box[4]);
/// For .swipe_claim: a horizontal pill keeps the drags that start on it.
bool fig_pill_swipe_claim(const fig_pill_t *p, float x, float y);
/// The level 0…1 as a tonal band behind an icon, inside a capsule w × h: the fill's colour from the bottom up, uncut
/// (quick settings' tiles).
void fig_pill_level(const fig_xf_t *f, float a, float x, float y, float w, float h, float r, float level, fig_color_t c);

// ----- the rim slider: the pill's split on a circle (fill, gap, dot, gap, rest) -----

typedef struct { fig_spring_t v, press; float x0, y0, grab_v, grab_a; bool dragging, down_in; fig_xf_t f; } fig_rim_state_t;
typedef struct {
    float r, width;                   // to the stroke's middle, px
    float a0, a1;                     // degrees clockwise from 12 o'clock; value 0 at a0
    float dot, gap;                   // the dot's radius, px; the gap each side of it, degrees
    float *value;                     // 0…1, yours
    void (*changed)(float v, bool done, void *ctx);
    void *ctx;
    int tone;                         // FIG_PILL_TONE_*
    fig_rim_state_t st;
} fig_rim_slider_t;
void fig_rim_slider_init(fig_rim_slider_t *s);
void fig_rim_slider_step(fig_rim_slider_t *s, float dt);
void fig_rim_slider_draw(const fig_xf_t *f, float a, fig_rim_slider_t *s);
/// On the ring, in to 60 px from the arc.
bool fig_rim_slider_hit(const fig_rim_slider_t *s, float x, float y);
void fig_rim_slider_press(fig_rim_slider_t *s, float x, float y, bool down);
bool fig_rim_slider_tap(fig_rim_slider_t *s, float x, float y);
/// Any axis: a drag round the ring is relative.
bool fig_rim_slider_drag(fig_rim_slider_t *s, int phase, int axis, float dx, float dy, float v);
bool fig_rim_slider_moving_box(const fig_rim_slider_t *s, int box[4]);

// ----- the split screen: a card in the fill's shape over black, content on black -----

enum { FIG_SPLIT_TOP, FIG_SPLIT_BOTTOM };
typedef struct {
    float edge;                       // the y its edge reaches in the middle (240…290 from the top)
    int from;                         // FIG_SPLIT_TOP or _BOTTOM: where the card is
    int tone;                         // FIG_PILL_TONE_*: the card in its container (0: surfaceContainer)
    void (*draw_card)(const fig_xf_t *f, float a);   // over its surfaceContainer, shapes clipped to it (NULL: none). Text
                                      // isn't clipped: keep it inside, and on art give it its own scrim
} fig_split_t;
/// The card, running to 6 px from the glass. Below it, inside the chord, nothing in the last 50 px but an EdgeButton or a
/// rim slider. The top bar sits on the card, unchanged.
void fig_split(const fig_xf_t *f, float a, const fig_split_t *s);
