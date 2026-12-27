#include "fig_os.h"
#include "fig_list_detail.h"

#include <math.h>
#include <string.h>

#include "gfx.h"

#define PI 3.14159265f
#define DP 2.0f                          // px a dp: 466 px ≈ 233 dp, between Wear's small (192) and large (240) screens

static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float inv_lerp(float a, float b, float v) { return b == a ? 0 : clamp01((v - a) / (b - a)); }

/// CubicBezierEasing(0.3, 0, 0.7, 1), the transformation's easing: x(s) solved for s by Newton, then y(s).
static float ease(float x)
{
    const float x1 = 0.3f, y1 = 0, x2 = 0.7f, y2 = 1;
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    float s = x;
    for (int i = 0; i < 6; i++) {
        float u = 1 - s;
        float bx = 3 * u * u * s * x1 + 3 * u * s * s * x2 + s * s * s - x;
        float dx = 3 * u * u * x1 + 6 * u * s * (x2 - x1) + 3 * s * s * (1 - x2);
        if (fabsf(dx) < 1e-6f) break;
        s -= bx / dx;
        if (s < 0) s = 0;
        if (s > 1) s = 1;
    }
    float u = 1 - s;
    return 3 * u * u * s * y1 + 3 * u * s * s * y2 + s * s * s;
}

sl_spec_t sl_spec_for(float dp)
{
    // ResponsiveTransformationSpec.smallScreen() / largeScreen() (wear compose-material3, lazy/)
    float t = inv_lerp(192, 240, dp);
    return (sl_spec_t){
        .min_elem_h = lerpf(0.2f, 0.15f, t),
        .max_elem_h = lerpf(0.6f, 0.45f, t),
        .min_trans_h = lerpf(0.35f, 0.4f, t),
        .max_trans_h = lerpf(0.55f, 0.6f, t),
        .edge_scale = lerpf(0.7f, 0.6f, t),
        .edge_container_alpha = 0.5f,
        .edge_content_alpha = 0.5f,
    };
}

/// TransitionAreaProgress + compute(): from where the untransformed box would be.
static void transform(const scaling_list_t *l, float top, float bottom, sl_frame_t *f)
{
    const sl_spec_t *sp = &l->spec;
    float tf = top / l->H, bf = bottom / l->H, rel = bf - tf;
    float line = lerpf(sp->min_trans_h, sp->max_trans_h, inv_lerp(sp->min_elem_h, sp->max_elem_h, rel));
    if (line > (1 + rel) / 2) line = (1 + rel) / 2;
    float p;
    if (bf < 1 - tf) { p = bf / line; f->top = true; }
    else { p = (1 - tf) / line; f->top = false; }
    p = clamp01(p);
    float e = ease(p);
    f->progress = p;
    f->scale = lerpf(sp->edge_scale, 1, e);
    f->container_alpha = lerpf(sp->edge_container_alpha, 1, e);
    f->content_alpha = lerpf(sp->edge_content_alpha, 1, e);
}

typedef struct { sl_frame_t f; float slot_top, slot_bottom; bool up; } placed_t;
#define MAXPLACED 48

/// One item measured from an edge: downward from its top, or upward from its bottom.
static placed_t place(const scaling_list_t *l, int i, float edge, bool up)
{
    placed_t p;
    float h = (float)l->height(l->ctx, i);
    p.f.index = i;
    if (!up) transform(l, edge, edge + h, &p.f);
    else transform(l, edge - h, edge, &p.f);
    float th = ceilf(p.f.scale * h);                     // getTransformedHeight: ceil(scale × measured)
    p.slot_top = up ? edge - th : edge;
    p.slot_bottom = p.slot_top + th;
    p.up = up;
    float w = l->item_w * p.f.scale;
    p.f.w = w; p.f.h = th;
    p.f.x = l->cx - w / 2;
    p.f.y = p.slot_top;
    return p;
}

/// Everything from half a screen above to half below, in order; the anchor's place in it.
static int measure(const scaling_list_t *l, placed_t *out, int *anchor_at)
{
    placed_t above[MAXPLACED], below[MAXPLACED];
    int na = 0, nb = 0;
    if (l->count <= 0) { *anchor_at = -1; return 0; }
    placed_t a = place(l, l->anchor, l->anchor_edge, l->anchor_up);
    float y = a.slot_bottom + l->spacing;
    for (int i = l->anchor + 1; i < l->count && y < l->H * 1.5f && nb < MAXPLACED / 2 - 1; i++) {
        below[nb] = place(l, i, y, false);
        y = below[nb].slot_bottom + l->spacing;
        nb++;
    }
    y = a.slot_top - l->spacing;
    for (int i = l->anchor - 1; i >= 0 && y > -l->H * 0.5f && na < MAXPLACED / 2 - 1; i--) {
        above[na] = place(l, i, y, true);
        y = above[na].slot_top - l->spacing;
        na++;
    }
    int n = 0;
    for (int k = na - 1; k >= 0; k--) out[n++] = above[k];
    *anchor_at = n;
    out[n++] = a;
    for (int k = 0; k < nb; k++) out[n++] = below[k];
    return n;
}

/// The anchor moves to the item nearest the middle, keeping the direction it was measured in.
static void reanchor(scaling_list_t *l, const placed_t *p, int n)
{
    int best = -1;
    float bd = 1e9f;
    for (int k = 0; k < n; k++) {
        float d = fabsf((p[k].slot_top + p[k].slot_bottom) / 2 - l->H / 2);
        if (d < bd) { bd = d; best = k; }
    }
    if (best < 0) return;
    l->anchor = p[best].f.index;
    l->anchor_up = p[best].up;
    l->anchor_edge = p[best].up ? p[best].slot_bottom : p[best].slot_top;
}

static void pin_top(scaling_list_t *l) { l->anchor = 0; l->anchor_up = false; l->anchor_edge = l->pad_top; }
/// Where the last item's bottom rests: pad_bottom from the bottom, or higher, so it ends at full size (out of the
/// shrinking edge, clear of the round corners) instead of small and cut at the curve.
static float end_bottom(const scaling_list_t *l)
{
    const sl_spec_t *sp = &l->spec;
    float h = (float)l->height(l->ctx, l->count - 1), rel = h / l->H;
    float line = lerpf(sp->min_trans_h, sp->max_trans_h, inv_lerp(sp->min_elem_h, sp->max_elem_h, rel));
    if (line > (1 + rel) / 2) line = (1 + rel) / 2;
    float full = ceilf(l->H * (1 - line) + h), pad = l->H - l->pad_bottom;
    return !l->pad_end && full < pad ? full : pad;
}

static void pin_bottom(scaling_list_t *l) { l->anchor = l->count - 1; l->anchor_up = true; l->anchor_edge = end_bottom(l); }

float sl_scroll_by(scaling_list_t *l, float dy)
{
    if (l->count <= 0) return 0;
    placed_t p[MAXPLACED];
    int at, n;
    l->anchor_edge += dy;
    n = measure(l, p, &at);
    float excess = 0;
    bool first = n > 0 && p[0].f.index == 0, last = n > 0 && p[n - 1].f.index == l->count - 1;
    l->at_top = l->at_bottom = false;
    if (first && p[0].slot_top >= l->pad_top - 0.01f) {
        excess = p[0].slot_top - l->pad_top;
        pin_top(l);
        l->at_top = true;
        n = measure(l, p, &at);
    } else if (last && p[n - 1].slot_bottom <= end_bottom(l) + 0.01f) {
        excess = p[n - 1].slot_bottom - end_bottom(l);
        pin_bottom(l);
        l->at_bottom = true;
        n = measure(l, p, &at);
        // shorter than the screen: it rests at the top instead
        if (n > 0 && p[0].f.index == 0 && p[0].slot_top > l->pad_top) { pin_top(l); l->at_top = true; excess = dy; n = measure(l, p, &at); }
    }
    reanchor(l, p, n);
    return dy - excess;
}

void sl_init(scaling_list_t *l, int count, sl_height_fn height, void *ctx, float item_w, float spacing, float pad_top,
             float pad_bottom)
{
    memset(l, 0, sizeof *l);
    l->count = count; l->height = height; l->ctx = ctx;
    l->H = FIG_REF_H; l->cx = FIG_REF_C; l->item_w = item_w; l->spacing = spacing;
    l->pad_top = pad_top; l->pad_bottom = pad_bottom; l->density = DP;
    l->spec = sl_spec_for(FIG_REF_H / DP);
    pin_top(l);
    l->at_top = true;
    fig_spring_init(&l->over, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.5f);
    fig_spring_init(&l->nudge, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.5f);
    sl_scroll_by(l, 0);
}

// ----- input -----

void sl_touch_down(scaling_list_t *l, float y, double t)
{
    l->fling.on = false;
    l->nudge.resting = true; l->nudge.value = l->nudge.target = l->nudged = 0; l->nudge.velocity = 0;
    l->over.resting = true; l->over.velocity = 0;                // caught where it is
    l->dragging = true;
    l->last_y = y;
    vtrack_reset(&l->vt);
    vtrack_add(&l->vt, t, y);
}

void sl_touch_move(scaling_list_t *l, float y, double t)
{
    if (!l->dragging) return;
    float dy = y - l->last_y;
    l->last_y = y;
    vtrack_add(&l->vt, t, y);
    // pulled past an end: that first comes back
    float o = l->over.value;
    if (o != 0 && (o > 0) != (dy > 0)) {
        float back = fabsf(dy) < fabsf(o) ? dy : -o;
        l->over.value += back; dy -= back;
    }
    if (dy == 0) return;
    float rest = dy - sl_scroll_by(l, dy);
    if (rest != 0) {
        // past an end the finger moves it less the further it's gone
        float k = 0.5f * (1 - fminf(fabsf(l->over.value) / (l->H * 0.4f), 0.9f));
        l->over.value += rest * k;
    }
    l->over.target = 0;
}

void sl_touch_up(scaling_list_t *l, double t)
{
    if (!l->dragging) return;
    l->dragging = false;
#ifdef FIG_FRAME_HZ
    // a list's frame takes the watch 40 to 60 ms: too few samples here, the first of them short of the slop. nav.c's
    // ponytail: the other boards keep this one, a little slower at the lift: their scenarios' scrolls are tuned to it
    float v = fig__drag_v;
#else
    float v = vtrack_velocity(&l->vt);
#endif
    if (l->over.value != 0) { l->over.resting = false; l->over.target = 0; return; }
    fling_start(&l->fling, v, l->density);
}

void sl_step_items(scaling_list_t *l, int items)
{
    sl_layout(l);
    if (!l->nvis) return;
    // the item nearest the middle, and the one `items` away from it
    int best = 0;
    for (int k = 1; k < l->nvis; k++)
        if (fabsf(l->vis[k].y + l->vis[k].h / 2 - l->H / 2) < fabsf(l->vis[best].y + l->vis[best].h / 2 - l->H / 2)) best = k;
    int want = l->vis[best].index + items;
    if (want < 0) want = 0;
    if (want >= l->count) want = l->count - 1;
    float d = 0;
    bool found = false;
    for (int k = 0; k < l->nvis; k++)
        if (l->vis[k].index == want) { d = l->vis[k].y + l->vis[k].h / 2 - l->H / 2; found = true; }
    if (!found) d = (want - l->vis[best].index) * (l->height(l->ctx, want) + l->spacing);
    // the distance still to go plus this: the content moves up by d
    float left = l->nudge.target - l->nudge.value;
    l->nudge.value = 0; l->nudged = 0;
    l->nudge.target = left - d;
    l->nudge.resting = false;
    l->fling.on = false;
}

bool sl_step(scaling_list_t *l, float dt)
{
    l->t += dt;
    if (fig_spring_moving(&l->nudge)) {
        fig_spring_step(&l->nudge, dt);
        float d = l->nudge.value - l->nudged;
        l->nudged = l->nudge.value;
        float took = sl_scroll_by(l, d);
        if (fabsf(took - d) > 0.5f) { fig_spring_snap(&l->nudge, 0); l->nudged = 0; }   // reached an end
    }
    if (l->fling.on) {
        float d = fling_step(&l->fling, dt);
        float took = sl_scroll_by(l, d);
        if (fabsf(took - d) > 0.5f) {
            // hit an end moving: the rest of the speed goes into the overscroll spring, which bounces back
            float v = fling_velocity(&l->fling);
            if (v > 2000) v = 2000;
            if (v < -2000) v = -2000;
            l->fling.on = false;
            l->over.target = 0;
            fig_spring_kick(&l->over, v * 0.5f);
        }
    }
    if (!l->dragging) fig_spring_step(&l->over, dt);
    return l->dragging ? false : (l->fling.on || fig_spring_moving(&l->over) || fig_spring_moving(&l->nudge));
}

// ----- layout and drawing -----

void sl_layout(scaling_list_t *l)
{
    placed_t p[MAXPLACED];
    int at, n = measure(l, p, &at);
    l->nvis = 0;
    for (int k = 0; k < n && l->nvis < SL_MAX_VISIBLE; k++) {
        sl_frame_t f = p[k].f;
        f.y += l->over.value;
        if (f.y + f.h < 0 || f.y > l->H) continue;
        l->vis[l->nvis++] = f;
    }
}

void sl_draw(scaling_list_t *l, sl_draw_fn draw, void *ctx)
{
    sl_layout(l);
    for (int k = 0; k < l->nvis; k++) draw(ctx, &l->vis[k]);
}

int sl_hit(const scaling_list_t *l, float x, float y)
{
    for (int k = 0; k < l->nvis; k++) {
        const sl_frame_t *f = &l->vis[k];
        if (x >= f->x && x < f->x + f->w && y >= f->y && y < f->y + f->h) return f->index;
    }
    return -1;
}

void sl_indicator(const scaling_list_t *l, float *pos, float *size)
{
    // by untransformed heights: how far down the content the middle of the screen is
    float total = 0, before = 0;
    for (int i = 0; i < l->count; i++) total += l->height(l->ctx, i) + (i ? l->spacing : 0);
    total += l->pad_top + (l->count ? l->H - end_bottom(l) : l->pad_bottom);
    for (int i = 0; i < l->anchor; i++) before += l->height(l->ctx, i) + l->spacing;
    float scrolled = l->pad_top + before - (l->anchor_up ? l->anchor_edge - l->height(l->ctx, l->anchor) : l->anchor_edge);
    float range = total - l->H;
    *pos = range > 0 ? clamp01(scrolled / range) : 0;
    float s = total > 0 ? l->H / total : 1;
    s = s < 0.3f ? 0.3f : s > 0.7f ? 0.7f : s;               // ScrollIndicator: minSizeFraction 0.3, max 0.7
    // overscrolled: it shrinks, by up to 0.1 of its size
    s *= 1 - 0.1f * clamp01(fabsf(l->over.value) / (l->H * 0.15f));
    *size = s;
}

static void arc(float r, float a0, float a1, float w, fig_color_t c, float alpha)
{
    float xy[2 * 17];
    for (int i = 0; i <= 16; i++) {
        float a = a0 + (a1 - a0) * i / 16;
        xy[2 * i] = FIG_REF_C + r * cosf(a);
        xy[2 * i + 1] = FIG_REF_C + r * sinf(a);
    }
    fig_gfx_polyline(xy, 17, w, c, alpha);
}

void sl_draw_indicator(const scaling_list_t *l, float alpha)
{
    if (alpha <= 0) return;
    float pos, size;
    sl_indicator(l, &pos, &size);
    float w = 6 * DP, r = FIG_REF_C - 2 * DP - w / 2;     // 6 dp thick (large screens), 2 dp from the edge
    float sweep = 50 * DP / r;                               // 50 dp of arc, centred on the right (angle 0)
    float a0 = -sweep / 2, a1 = sweep / 2, tl = sweep * size;
    float t0 = a0 + (sweep - tl) * pos;
    float cap = w / 2 / r;                                   // round caps reach past the ends: keep them inside
    arc(r, a0 + cap, a1 - cap, w, fig_hex(0x3A3D41), alpha);
    arc(r, t0 + cap, t0 + tl - cap, w, fig_hex(0xE3E3E6), alpha);
}

void sl_draw_card(const sl_frame_t *f, const char *label, uint32_t fill, uint32_t ink)
{
    // Wear's CornerLarge (26 dp), scaled with the item
    float r = fminf(26 * DP * f->scale, f->h / 2);
    fig_gfx_fill_rrect(f->x, f->y, f->w, f->h, r, fig_hex(fill), f->container_alpha);
    if (!label || !label[0]) return;
    // label size in whole pixels: the glyph cache keeps each size, and a scale per frame would rasterise every frame
    float px = roundf(15 * DP * f->scale);                   // labelMedium, 15 sp
    float tw = gfx_text_width(FONT_SANS_BOLD, px, label);
    gfx_text(FONT_SANS_BOLD, px, f->x + (f->w - tw) / 2, f->y + f->h / 2 + px * 0.36f, label, fig_hex(ink), f->content_alpha);
}
