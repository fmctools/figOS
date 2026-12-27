#include "sem.h"
#include "fig_os.h"
#include "fig_list.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "widgets.h"
#include "shapes.h"

#define C 233.0f
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static int height_of(void *ctx, int i) { return ((fig_list_t *)ctx)->h[i]; }
static double now(void) { return esp_timer_get_time() / 1e6; }

fig_list_t *fig_list_alloc(void) { return heap_caps_calloc(1, sizeof(fig_list_t), MALLOC_CAP_SPIRAM); }

#define FOOT_H 112.0f                // EdgeButton Small (56 dp)
#define FOOT_ROOM (8 + FOOT_H + 36)  // under the last item: the spacing, the button, its margin

static void footer_set(fig_list_t *L, int icon, const char *label, bool tonal, bool stacked)
{
    L->footer.on = true; L->footer.icon = icon; L->footer.tonal = tonal; L->footer.stacked = stacked;
    snprintf(L->footer.label, sizeof L->footer.label, "%s", label ? label : "");
}
void fig_list_footer(fig_list_t *L, int icon, const char *label, bool tonal) { footer_set(L, icon, label, tonal, false); }
void fig_list_footer_stacked(fig_list_t *L, int icon, const char *label, bool tonal) { footer_set(L, icon, label, tonal, true); }
void fig_list_footer_off(fig_list_t *L) { L->footer.on = false; L->footer.h = 0; }

/// The footer's height for where the list is: the room under the last item, less 26 px (as ScreenScaffold reveals an
/// EdgeButton), up to Small; 0 while the last item is off the bottom.
static float footer_target(fig_list_t *L)
{
    if (!L->footer.on || L->n <= 0) return 0;
    for (int k = 0; k < L->sl.nvis; k++)
        if (L->sl.vis[k].index == L->n - 1) {
            float t = FIG_REF_H - (L->sl.vis[k].y + L->sl.vis[k].h) - 26;
            return t < 0 ? 0 : t > FOOT_H ? FOOT_H : t;
        }
    return 0;
}
static bool footer_hit(fig_list_t *L, float x, float y) { return L->footer.on && L->footer.h > 40 && fig_edge_button_hit(L->footer.h, x, y); }

void fig_list_reset(fig_list_t *L, float pad_top, float pad_bottom, bool atEnd)
{
    gfx_sprites_drop();                            // (its rows' pictures)
    if (L->footer.on) pad_bottom += FOOT_ROOM;
    if (L->n > FIG_LIST_MAX) { ESP_LOGE("list", "%d items: a list holds %d, the rest are left out", L->n, FIG_LIST_MAX); L->n = FIG_LIST_MAX; }
    if (L->n < 0) L->n = 0;
    sl_init(&L->sl, L->n, height_of, L, 414, 8, pad_top, pad_bottom);
    if (L->view_bottom > 0) L->sl.H = L->view_bottom;
    L->sl.pad_end = pad_bottom <= 0 || L->view_bottom > 0;   // (pad 0: the caller's last row is its own spacer)
    sl_scroll_by(&L->sl, 0);
    if (atEnd) sl_scroll_by(&L->sl, -1e6f);
    L->idle = 0;
    L->pressed = -1;
    fig_spring_init(&L->indA, 1, (fig_spring_spec_t){ 400, 1 }, 0.002f);
    sl_layout(&L->sl);
    L->footer.h = footer_target(L);
}

typedef struct { float x, y, w, h, s, r, a; } geo_t;

static geo_t geo(const fig_list_t *L, const sl_frame_t *fr)
{
    int i = fr->index;
    float h0 = L->h[i], w0 = L->w[i], r0 = L->r0[i], s0 = fr->scale, ht = h0 * s0, s2 = s0;
    if (r0 > 0) {
        const float edge = L->sl.spec.edge_scale, Rin = C - 26;
        float t = clamp01((1 - s0) / (1 - edge)), c = 1;
        for (int k = 0; k < 3; k++) {
            float sc = fminf(s0, c), hv = h0 * sc, top2 = fr->y + (ht - hv) / 2, rc = fminf(r0, hv / 2);
            float yc = top2 + hv / 2 < C ? top2 + hv - rc : top2 + rc;
            float q = (Rin - rc) * (Rin - rc) - (yc - C) * (yc - C);
            float half = rc + sqrtf(q > 0 ? q : 0);
            c = fminf(1, 2 * half / w0);
        }
        s2 = s0 + t * (fminf(s0, fmaxf(0.85f * s0, c)) - s0);
        if (L->view_bottom > 0) {                  // a blind's list: never cut by the glass (its top rows, under a short
            float cb = 1;                          // header, the transform leaves wide): each fits the chord at its y,
            for (int k = 0; k < 4; k++) {          // measured at the corner nearer the glass (the top one above the
                float sc = fminf(s2, cb), hv = h0 * sc, top2 = fr->y + (ht - hv) / 2, rc = fminf(r0, hv / 2);   // middle)
                float yc = top2 + hv / 2 < C ? top2 + rc : top2 + hv - rc;
                float q = (Rin - rc) * (Rin - rc) - (yc - C) * (yc - C);
                cb = fminf(1, 2 * (rc + sqrtf(q > 0 ? q : 0)) / w0);
            }
            s2 = fminf(s2, cb);
        }
    }
    geo_t g;
    g.s = s2; g.h = h0 * s2; g.w = w0 * s2; g.y = fr->y + (ht - g.h) / 2; g.x = C - g.w / 2;
    g.r = fminf(r0, g.h / 2); g.a = fr->container_alpha;
    return g;
}

void fig_list_step(fig_list_t *L, float dt)
{
    { extern void fig__rotary_list(fig_list_t *L); fig__rotary_list(L); }   // the knob scrolls it (rotary.c)
    L->t += dt;
    bool moving = sl_step(&L->sl, dt) || L->sl.dragging;
    { extern void fig__touch_list(fig_list_t *L, bool changing); fig__touch_list(L, moving); }   // a finger's scroll: the knob's light (rotary.c)
    L->idle = moving ? 0 : L->idle + dt;
    fig_spring_to(&L->indA, L->idle < 2 ? 1 : 0);
    fig_spring_step(&L->indA, dt);
    { extern void fig__list_moves(bool on); fig__list_moves(moving); }
    if (L->view_bottom <= 0) fig_nav_scroll_away(fig_list_first_offset(L));   // TimeText scrolls away with the first item (nav.h)
    if (L->footer.on) {                            // the footer follows the end while it moves, eases in after
        float t = footer_target(L);
        if (moving) L->footer.h = t;
        else { L->footer.h += (t - L->footer.h) * (1 - expf(-dt * 18)); if (fabsf(t - L->footer.h) < 0.3f) L->footer.h = t; }
    }
}

float fig_list_first_offset(fig_list_t *L)
{
    if (L->n <= 0) return 0;
    sl_layout(&L->sl);
    for (int k = 0; k < L->sl.nvis; k++)
        if (L->sl.vis[k].index == 0) return L->sl.pad_top - L->sl.vis[k].y;   // (y includes the overscroll)
    return NAN;
}

#if defined(HOST) && !defined(FIG_FRAME_HZ)   // (the simulator: the watch is built with HOST too)
#define END_REPORT
#include <stdlib.h>
/// The semantics tree's list end (tools/host): the list scrolled to its end on a copy, its last row's scale and box, and
/// whether a tap on the row's middle hits it there (not the footer)
static void end_report(fig_list_t *L, const fig_xf_t *f, float a)
{
    if (L->n <= 0 || a < 0.5f || gfx_probing()) return;
    fig_list_t *c = malloc(sizeof *c);
    if (!c) return;
    host_sem_time(true);                           // (the harness's time, not the firmware's: out of the cost model)
    memcpy(c, L, sizeof *c);
    sl_scroll_by(&c->sl, -1e6f);
    sl_layout(&c->sl);
    c->footer.h = footer_target(c);
    for (int k = 0; k < c->sl.nvis; k++) {
        if (c->sl.vis[k].index != c->n - 1) continue;
        geo_t g = geo(c, &c->sl.vis[k]);
        bool hits = fig_list_hit(c, g.x + g.w / 2, g.y + g.h / 2) == c->n - 1;
        char nm[40];
        snprintf(nm, sizeof nm, "%slist of %d rows", c->view_bottom > 0 ? "blind's " : "", c->n);
        host_sem_listend(nm, g.s, FIG_X(f, g.x), FIG_Y(f, g.y), FIG_X(f, g.x + g.w), FIG_Y(f, g.y + g.h), hits, c->r0[c->n - 1] * g.s);
    }
    free(c);
    host_sem_time(false);
}
#endif

// A moving list's rows as pictures (gfx.h gfx_sprite), as the watch's own firmware moves its lists: a row's look doesn't
// change on the way but for its size and its fade. At rest they are drawn as ever.
// ponytail: what a row shows stands still while the list moves (a running time in it, a spinner): a picture that keeps up
// would need the row's hash a frame
typedef struct { fig_list_t *L; int i, m; } row_t;   // m: px beside it, for a header's title wider than its row
static void row_draw(void *ctx, int x, int y)
{
    const row_t *r = ctx; fig_list_t *L = r->L;
    const fig_xf_t f = { 1, x + r->m, y };
    fig__in_list = true;                           // (rows scroll through the bottom band: not the pill check's)
    L->draw(L, r->i, &f, 1, L->w[r->i], L->h[r->i], fminf(L->r0[r->i], L->h[r->i] / 2.0f), L->pressed == r->i);
    fig__in_list = false;
}

void fig_list_draw(fig_list_t *L, const fig_xf_t *f, float a)
{
    const bool blank = gfx_blank();                // (on a blind's colour, an app's drawing: its rows' pictures are opaque)
    sl_layout(&L->sl);
    // clip_top: the rows are cut (hard, no fade) above it, through f (a sheet's top band)
    // clip_bottom: below it (a layer's own edge)
    int cy0 = 0, cy1 = FIG_REF_H;
    bool clip = L->clip_top > 0 || L->clip_bottom > 0;
    int ct = 0, cb = FIG_REF_H;
    if (clip) {
        gfx_cov_clip_get(&cy0, &cy1);
        if (L->clip_top > 0) ct = (int)ceilf(FIG_Y(f, L->clip_top));
        if (L->clip_bottom > 0) cb = (int)floorf(FIG_Y(f, L->clip_bottom));
        if (ct < cy0) ct = cy0;
        if (cb > cy1) cb = cy1;
        gfx_cov_clip(ct, cb);
    }
    for (int k = 0; k < L->sl.nvis; k++) {
        geo_t g = geo(L, &L->sl.vis[k]);
        if (L->clip_top > 0 && g.y + g.h < L->clip_top) continue;
        if (L->clip_bottom > 0 && g.y > L->clip_bottom) continue;
        if (clip) shape_clip(0, ct, FIG_REF_W, cb);    // (each item: one that clips itself, an avatar, resets it)
        // the item's own coordinates: (0, 0) at its top-left, scaled by g.s
        fig_xf_t ci = { f->k * g.s, 0, 0 };
        ci.tx = FIG_X(f, g.x) - C + C * ci.k;
        ci.ty = FIG_Y(f, g.y) - C + C * ci.k;
        int i = L->sl.vis[k].index;
        FIG_SEM({ char nm[24]; snprintf(nm, sizeof nm, "row %d", i);
                  if (a * g.a > 0.5f) host_sem_target(nm, FIG_X(f, g.x), FIG_Y(f, g.y), FIG_X(f, g.x + g.w), FIG_Y(f, g.y + g.h));
                  host_sem_box_push(nm, FIG_X(f, g.x), FIG_Y(f, g.y), FIG_X(f, g.x + g.w), FIG_Y(f, g.y + g.h)); });
        const row_t r = { L, i, L->r0[i] > 0 || L->w[i] > FIG_ROW_W ? 0 : (int)(FIG_ROW_W - L->w[i]) / 2 };
        if (blank && gfx_sprite(L, (uint32_t)i << 1 | (L->pressed == i), (int)L->w[i] + 2 * r.m, (int)L->h[i], row_draw, (void *)&r, FIG_X(f, g.x - r.m * g.s), FIG_Y(f, g.y), (g.w + 2 * r.m * g.s) * f->k, g.h * f->k, ct, cb, a * g.a)) { FIG_SEM(host_sem_box_pop()); continue; }
        fig__in_list = true;                       // (rows scroll through the bottom band: not the pill check's)
        L->draw(L, i, &ci, a * g.a, L->w[i], L->h[i], g.s > 0 ? g.r / g.s : 0, L->pressed == i);
        fig__in_list = false;
        FIG_SEM(host_sem_box_pop());
    }
    if (clip) { shape_clip_reset(); gfx_cov_clip(cy0, cy1); }
#ifdef END_REPORT
    end_report(L, f, a);
#endif
    float pos, size;
    sl_indicator(&L->sl, &pos, &size);
    float total = L->sl.pad_top + L->sl.pad_bottom;
    for (int i = 0; i < L->n; i++) total += L->h[i] + (i ? L->sl.spacing : 0);
    if (total > L->sl.H) fig_scroll_indicator(f, a * clamp01(L->indA.value), pos, size);
    if (L->footer.on) {
        const char *lb = L->footer.label[0] ? L->footer.label : NULL;
        if (L->footer.stacked) fig_edge_button_stacked(f, a, L->footer.h, L->footer.icon, lb, L->footer.tonal, L->pressed == FIG_LIST_FOOTER);
        else fig_edge_button(f, a, L->footer.h, L->footer.icon, lb, L->footer.tonal, L->pressed == FIG_LIST_FOOTER);
    }
}

int fig_list_hit(fig_list_t *L, float x, float y)
{
    if (footer_hit(L, x, y)) return FIG_LIST_FOOTER;
    for (int k = 0; k < L->sl.nvis; k++) {
        geo_t g = geo(L, &L->sl.vis[k]);
        if (L->clip_top > 0 && y < L->clip_top) continue;
        if (L->clip_bottom > 0 && y > L->clip_bottom) continue;
        if (x >= g.x && x < g.x + g.w && y >= g.y && y < g.y + g.h) return L->sl.vis[k].index;
    }
    return -1;
}

bool fig_list_drag(fig_list_t *L, int phase, int axis, float dy)
{
    if (axis != 1) return false;
    double t = now();
    if (phase == FIG_DRAG_BEGIN) { extern void fig__touch_begin(void *ctl); fig__touch_begin(L); L->pressed = -1; sl_touch_down(&L->sl, 0, t); return true; }
    sl_touch_move(&L->sl, dy, t);
    if (phase == FIG_DRAG_END) sl_touch_up(&L->sl, t);
    return true;
}

void fig_list_press(fig_list_t *L, float x, float y, bool down)
{
    if (down && L->sl.fling.on) {                  // a finger stops the glide; a fast one's lift is no tap
        extern void fig__nav_tap_off(void);
        float v = fling_velocity(&L->sl.fling);
        L->sl.fling.on = false;
        if (fabsf(v) > FIG_GLIDE_TAP) { L->pressed = -1; fig__nav_tap_off(); return; }
    }
    L->pressed = down ? fig_list_hit(L, x, y) : -1;
}

bool fig_list_at_top(const fig_list_t *L) { return L->sl.at_top && L->sl.over.value <= 0.5f; }
