// Part of fig_list_t: not API (it may change in any release). Read it through fig_list.h.
// A vertical list for the round screen that behaves like Wear OS Material 3's TransformingLazyColumn with
// rememberTransformationSpec(): items shrink (to about 0.6) and fade (to 0.5) as they near the top or bottom edge,
// and take less room there, so more of them fit where the glass is narrow. Drag it, fling it (Android's fling curve),
// pull past either end and it springs back.
//
// Layout follows TransformingLazyColumn's measurement: from an anchor item, items below are measured downward from
// the one above, items above upward from the one below, each item's transformation worked out from where its
// untransformed box would be. The anchor moves to the item nearest the middle and keeps its direction, so nothing
// jumps when it does.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_spring.h"

typedef struct {
    float v0;             // px/s at the start
    float distance;       // px it travels in all (signed)
    float duration;       // s
    float t;              // s since it started
    float pos;            // px travelled so far
    bool on;
} fling_t;
/// density: px per dp (this panel at 466 px across ≈ 233 dp: 2.0). Friction is Android's ViewConfiguration default.
void fling_start(fling_t *f, float velocity, float density);
/// Advances; returns the px moved this step (0 when done).
float fling_step(fling_t *f, float dt);
/// Its velocity now, px/s.
float fling_velocity(const fling_t *f);
#define FIG_GLIDE_TAP 100.0f   // px/s: gliding slower than this looks still, and a tap on it is one
// t0 is the first sample's time (s); t[] counts from it. A float holds a gesture's seconds exactly, but not days of
// uptime, so the times are kept small.
typedef struct { double t0; float t[VT_SAMPLES], p[VT_SAMPLES]; int n, head; } vtrack_t;
void vtrack_reset(vtrack_t *v);
void vtrack_add(vtrack_t *v, double t, float pos);
/// px/s
float vtrack_velocity(const vtrack_t *v);

#define SL_MAX_VISIBLE 16

/// Where an item is drawn this frame, and how.
typedef struct {
    int index;
    float x, y, w, h;          // its box on screen, scaled (centred on the list's x middle, its top at its slot's top)
    float scale;               // 0.6…1
    float container_alpha;     // for its background, 0.5…1
    float content_alpha;       // for what's on it, 0.5…1
    float progress;            // 0 at the edge of the screen … 1 out of the transition area
    bool top;                  // in the top transition area (else the bottom, or none when progress is 1)
} sl_frame_t;

/// An item's untransformed height in px.
typedef int (*sl_height_fn)(void *ctx, int index);
typedef void (*sl_draw_fn)(void *ctx, const sl_frame_t *f);

typedef struct {
    // the spec, interpolated for the screen's size in dp (ResponsiveTransformationSpec small 192 dp / large 240 dp)
    float min_elem_h, max_elem_h, min_trans_h, max_trans_h, edge_scale, edge_container_alpha, edge_content_alpha;
} sl_spec_t;

typedef struct {
    int count;
    sl_height_fn height;
    void *ctx;
    float H, cx, item_w, spacing, pad_top, pad_bottom, density;
    bool pad_end;        // the last item rests exactly pad_bottom up (its own spacer, a blind's handle), not raised to full size
    sl_spec_t spec;

    // the anchor: an item and the edge it's measured from (its top, measured downward, or its bottom, upward)
    int anchor;
    float anchor_edge;
    bool anchor_up;

    // overscroll, in px (positive: pulled down past the top), drawn as an offset
    fig_spring_t over;
    fling_t fling;
    vtrack_t vt;
    bool dragging;
    float last_y, t;
    fig_spring_t nudge;            // a scroll by buttons, as an animated distance
    float nudged;

    sl_frame_t vis[SL_MAX_VISIBLE];
    int nvis;
    bool at_top, at_bottom;
} scaling_list_t;

/// The spec Wear picks for a screen this many dp tall (466 px at 2 px a dp: 233 dp).
sl_spec_t sl_spec_for(float screen_dp);

/// count items, heights from height(ctx, i); items item_w px wide centred on cx; spacing between them; the first item
/// rests pad_top from the top, the last pad_bottom from the bottom.
void sl_init(scaling_list_t *l, int count, sl_height_fn height, void *ctx, float item_w, float spacing, float pad_top,
             float pad_bottom);

// touch, in screen px; t in seconds
void sl_touch_down(scaling_list_t *l, float y, double t);
void sl_touch_move(scaling_list_t *l, float y, double t);
void sl_touch_up(scaling_list_t *l, double t);
extern float fig__drag_v;               // px/s, the finger's as a drag ends (nav.c, menu.c → fig_list_drag)
/// A side button: scroll by items (+1 down the list, -1 up), animated.
void sl_step_items(scaling_list_t *l, int items);
/// Moves the content by dy px (positive: content moves down). Returns what it took; the rest is past an end.
float sl_scroll_by(scaling_list_t *l, float dy);

/// Advances flings and springs; true while anything moves (draw another frame).
bool sl_step(scaling_list_t *l, float dt);
/// Lays out what's on screen (into l->vis).
void sl_layout(scaling_list_t *l);
/// Lays out and draws each visible item.
void sl_draw(scaling_list_t *l, sl_draw_fn draw, void *ctx);
/// The item under a point, -1 for none.
int sl_hit(const scaling_list_t *l, float x, float y);

/// The position (0…1) and size (0…1) of the visible part, for a scroll indicator.
void sl_indicator(const scaling_list_t *l, float *pos, float *size);
/// Wear's curved scroll indicator on the right edge (ScrollIndicator: 50 dp of arc, 5–6 dp thick, thumb 0.3–0.7 of
/// it, shrinking while overscrolled).
void sl_draw_indicator(const scaling_list_t *l, float alpha);

/// A card like Wear's default Card/Button inside the list: a filled rounded shape and a centred label, scaled.
void sl_draw_card(const sl_frame_t *f, const char *label, uint32_t fill, uint32_t ink);
