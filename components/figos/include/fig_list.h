// A list for the round screen: Wear's TransformingLazyColumn (scaling_list.c: items shrink to 0.6 and fade to 0.5 at
// the top and bottom, drag, Android's fling, overscroll) in chord mode: toward the edges an item may shrink further, to 0.85 × the androidx scale, so the corner circle
// on its inner edge stays inside a circle 207 px round the centre; its corners are re-outlined at the new size. With
// Wear's curved scroll indicator (shown while it moves and 2 s after).
//
// Items are the caller's: it sets each one's natural height, width and corner radius, and draws them in their own
// coordinates (0, 0)…(w, h) through the transform fig_list_draw hands it.
#pragma once
#include <stdbool.h>
#include "fig_nav.h"
#include "fig_list_detail.h"
#include "fig_spring.h"

#define FIG_LIST_MAX 48

// List geometry (px): Wear's margins on the 466 glass. A button row is FIG_ROW_W wide with r0 FIG_RADIUS_L; the
// ListHeader item is FIG_LIST_HEADER_W × FIG_LIST_HEADER_H with r0 0.
#define FIG_ROW_W            414      // a row's width: list buttons, cards, notifications (fig_button_height(&b, FIG_ROW_W))
#define FIG_LIST_HEADER_W    320      // the ListHeader item's width
#define FIG_LIST_HEADER_H     92      // the ListHeader item's height
#define FIG_LIST_PAD_TOP    62.0f     // fig_list_reset's pad_top: the first item starts below TimeText
#define FIG_LIST_PAD_BOTTOM 48.0f     // fig_list_reset's pad_bottom: the last item ends clear of the glass's bottom

typedef struct fig_list fig_list_t;
/// Item i drawn in its own coordinates through f (its natural size w × h; f carries the item's scale), at alpha a; r is
/// its corner radius in those coordinates (re-outlined as it shrinks); pressed: a finger is on it.
typedef void (*fig_item_fn)(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed);

struct fig_list {
    scaling_list_t sl;
    int n;
    int16_t h[FIG_LIST_MAX], w[FIG_LIST_MAX], r0[FIG_LIST_MAX];   // natural height, width, corner radius (0: no shape)
    fig_item_fn draw;
    void *ctx;
    float idle;
    fig_spring_t indA;
    int pressed;
    double t;
    struct { bool on, tonal, stacked; int icon; char label[40]; float h; } footer;
    float clip_top;               // > 0: rows are cut above this y (a sheet's top band: FIG_SHEET_CLIP); taps there miss
    float view_bottom;            // > 0: the list's viewport ends here (y px; its top is the glass's): items shrink and
                                  //   fade toward it as toward the screen's bottom; no ScrollAway (it isn't the screen's)
    float clip_bottom;            // > 0: rows are cut below this y (the layer's own edge, as it moves)
};

/// fig_list_hit / L->pressed for the footer action.
#define FIG_LIST_FOOTER (-2)

/// A list in PSRAM (zeroed): lists are a few KB each, and internal RAM is the network's.
fig_list_t *fig_list_alloc(void);
/// The list's footer action (Wear's TransformingLazyColumn + EdgeButton): the action at the end of the list, drawn as an
/// EdgeButton (Small) that the list reveals as it reaches its end, with the room for it under the last item. Taps on it
/// come back from fig_list_hit as FIG_LIST_FOOTER; L->pressed is FIG_LIST_FOOTER while a finger is on it. icon −1: a
/// label alone; label NULL: an icon alone. stacked: the label above the icon (the launcher's). Call before
/// fig_list_reset; fig_list_footer_off removes it. Don't draw an action as a last row: a list's action is its footer.
void fig_list_footer(fig_list_t *L, int icon, const char *label, bool tonal);
void fig_list_footer_stacked(fig_list_t *L, int icon, const char *label, bool tonal);
void fig_list_footer_off(fig_list_t *L);
/// After setting n, h[], w[], r0[]: lays it out from the top (or scrolled to the end).
void fig_list_reset(fig_list_t *L, float pad_top, float pad_bottom, bool atEnd);
/// Steps the list, and reports its first item's offset to ScrollAway (fig_nav_scroll_away): TimeText scrolls away with it.
void fig_list_step(fig_list_t *L, float dt);
/// How far the first item has moved up from where it rests, px (NaN: off the screen), for ScrollAway.
float fig_list_first_offset(fig_list_t *L);
void fig_list_draw(fig_list_t *L, const fig_xf_t *f, float a);
/// The item under a point (screen px, the list untransformed), −1 for none.
int fig_list_hit(fig_list_t *L, float x, float y);
/// A drag handed over by its screen (screen_t.drag); true when it took it (vertical ones).
bool fig_list_drag(fig_list_t *L, int phase, int axis, float dy);
/// The finger on an item (state layer).
void fig_list_press(fig_list_t *L, float x, float y, bool down);
/// At its very top (a pull down there may close a riser).
bool fig_list_at_top(const fig_list_t *L);
