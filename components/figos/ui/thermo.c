// The thermostat (fig_circular.h): the value with the previous
// one ghosted behind it at the same size, a tick ruler on a big arc under one indicator, and a flat kidney knob.
#include "circ.h"

#include "esp_heap_caps.h"
#include "gfx.h"

#define MIN(t) ((t)->max > (t)->min ? (t)->min : 10.0f)
#define MAX(t) ((t)->max > (t)->min ? (t)->max : 30.0f)
#define INC(t) ((t)->inc > 0 ? (t)->inc : 0.5f)
#define TICK(t) ((t)->tick > 0 ? (t)->tick : 0.1f)
#define PX 7.0f                      // px a tick
#define GHOST_Y 126.0f
#define FRONT_Y 208.0f
#define NUM_K 0.8f                   // numeralExtraLarge × 0.8
#define CREST 262.0f                 // the ruler's crest
#define RR 640.0f                    // its arc's radius
#define BAND 30.0f
#define BEAN_Y 366.0f
#define BEAN_W 252.0f
#define BEAN_H 124.0f
#define DENT 0.16f

static float val(const fig_thermo_t *t)
{
    float v = roundf(t->st.s.value / PX * TICK(t) / INC(t)) * INC(t);
    return cclamp(v, MIN(t), MAX(t));
}

void fig_thermo_init(fig_thermo_t *t)
{
    float v = t->value ? *t->value : 21;
    fig_spring_init(&t->st.s, v / TICK(t) * PX, S_DEF, 0.05f);
    fig_spring_init(&t->st.knob, 0, S_DEF, 0.05f);
    fig_spring_init(&t->st.held, 0, S_FXFAST, 0.005f);
    t->st.lastK = v; t->st.drag = false; t->st.tchg = 2; t->st.txt[0] = 0; t->st.f = FIG_XF_ID;
}

static void sync(fig_thermo_t *t) { float v = val(t); if (v != t->st.lastK) { circ_click(); t->st.lastK = v; } }

static void commit(fig_thermo_t *t, float v, float from);

/// The knob: one detent, one step of its scale (.inc), as a tap on a half of the knob.
static bool thermo_turn(void *ctl, int d)
{
    fig_thermo_t *t = ctl;
    if (t->st.drag || !d) return false;
    float sg = d < 0 ? -1.0f : 1.0f, was = t->value ? *t->value : val(t);
    float cur = roundf(t->st.s.target / PX * TICK(t) / INC(t)) * INC(t);
    float v = cclamp(cur + d * INC(t), MIN(t), MAX(t));
    circ_ring_turn(t);
    if (fabsf(v - cur) < 1e-4f) return false;
    cto(&t->st.s, S_DEF, v / TICK(t) * PX);
    fig_spring_snap(&t->st.knob, sg * 10); cto(&t->st.knob, S_DEF, 0);
    circ_click();
    commit(t, v, was);
    return true;
}

void fig_thermo_step(fig_thermo_t *t, float dt)
{
    fig_rotary_offer(t, thermo_turn);
    fig_spring_step(&t->st.s, dt);
    fig_spring_step(&t->st.knob, dt);
    fig_spring_step(&t->st.held, dt);
    if (!t->st.drag) sync(t);
    {                                                 // the lights: the ring fills clockwise from 6 o'clock as it warms, in
        float k = cclamp01((t->st.s.value / PX * TICK(t) - MIN(t)) / (MAX(t) - MIN(t)));   //  the temperature's colour
        const fig_color_t cold = fig_hex(0x2E7DFF), warm = fig_hex(0xFF9A1F), hot = fig_hex(0xFF2A14);
        fig_color_t c = k < 0.5f ? cmix(cold, warm, k * 2) : cmix(warm, hot, k * 2 - 1);
        circ_ring(t, 180 + k * 360, 0, 0.85f, 180, k * 360, c, t->st.drag || fig_spring_moving(&t->st.s));
    }
    char s[32];
    float g = t->st.drag ? t->st.from : (t->previous ? *t->previous : val(t));
    snprintf(s, sizeof s, "%.1f|%.1f", val(t), g);
    if (strcmp(s, t->st.txt)) { strcpy(t->st.txt, s); t->st.tchg = 2; } else if (t->st.tchg) t->st.tchg--;
}

// the whole degrees large, the tenths small at their cap height (21 .5), centred on the whole number so it never shifts
static void num(const fig_xf_t *f, float a, float v, float y, fig_color_t col)
{
    static fig_text_style_t big, small;
    static bool made;
    if (!made) { big = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 120 * NUM_K / 96); small = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 120 * NUM_K * 0.4f / 96); made = true; }
    int w = (int)floorf(v + 1e-4f), fr = (int)roundf((v - w) * 10);
    char ws[8], fs[8];
    snprintf(ws, sizeof ws, "%d", w); snprintf(fs, sizeof fs, ".%d", fr);
    float ww = fig_text_width(&big, ws), fw = fig_text_width(&small, ".0"), x0 = CC - (ww + 4 + fw) / 2;
    circ_text(&big, ws, f, x0, y, 1, 0, col, a);
    circ_text(&small, fs, f, x0 + ww + 4, y - 120 * NUM_K * 0.26f, 1, 0, col, a);
}

// the thermostat design's knob, a kidney: two round lobes, the top a gentle dome, the bottom edge pushed up in the middle by dent × h
// (m 2.2). Drawn as rows: its shape doesn't change (only where it is), so each
// quarter-pixel line's span is solved once (the right half: from the notch, or the middle, out to the edge) and the frame
// shifts and scales them; the two halves meet on a whole pixel, so the seam never shows.
#define BEAN_M 2.2f
#define BEAN_NB ((int)(BEAN_H * 4) + 1)
static float *beanTab;                    // BEAN_NB × (inner, outer), local px from the middle, y from −h/2 by ¼ px
static float bean_half(float x) { const float A = BEAN_W / 2, B = BEAN_H / 2; return B * powf(fmaxf(0, 1 - powf(fabsf(x / A), BEAN_M)), 1 / BEAN_M); }
static float bean_bottom(float x)
{
    const float A = BEAN_W / 2;
    float n = fabsf(x) < 0.55f * A ? powf(cosf(x / (0.55f * A) * PI_F / 2), 2) : 0;
    return bean_half(x) - DENT * BEAN_H * n;
}
static void bean_table(void)
{
    if (beanTab) return;
    beanTab = heap_caps_malloc(2 * BEAN_NB * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!beanTab) return;
    const float A = BEAN_W / 2, B = BEAN_H / 2;
    float xm = 0, ym = -1e9f;                 // where the bottom edge is lowest (its lobe)
    for (int i = 0; i <= 256; i++) { float x = A * i / 256, y = bean_bottom(x); if (y > ym) { ym = y; xm = x; } }
    for (int i = 0; i < BEAN_NB; i++) {
        float y = -B + i * 0.25f, in = 0, out;
        if (y < 0) out = A * powf(fmaxf(0, 1 - powf(-y / B, BEAN_M)), 1 / BEAN_M);
        else if (y >= ym) { beanTab[2 * i] = beanTab[2 * i + 1] = 0; continue; }
        else {
            float lo = xm, hi = A;            // the outer edge: bottom(x) = y past the lobe
            for (int k = 0; k < 24; k++) { float m = (lo + hi) / 2; if (bean_bottom(m) > y) lo = m; else hi = m; }
            out = lo;
            if (y > bean_bottom(0)) {         // under the notch: the inner edge, before the lobe
                lo = 0; hi = xm;
                for (int k = 0; k < 24; k++) { float m = (lo + hi) / 2; if (bean_bottom(m) < y) lo = m; else hi = m; }
                in = hi;
            }
        }
        beanTab[2 * i] = in; beanTab[2 * i + 1] = out;
    }
}
typedef struct { float cx, cy, k, oy, seam; int side; } bean_rows_t;
static bool bean_rows(void *ctx, float sy, float *x0, float *x1)
{
    const bean_rows_t *b = ctx;
    float y = (sy - b->oy) / b->k, t = (y + BEAN_H / 2) * 4;
    if (t < 0 || t > BEAN_NB - 1) return false;
    int i = (int)t; float u = t - i;
    if (i >= BEAN_NB - 1) { i = BEAN_NB - 2; u = 1; }
    float in = clerp(beanTab[2 * i], beanTab[2 * i + 2], u), out = clerp(beanTab[2 * i + 1], beanTab[2 * i + 3], u);
    if (out <= in) return false;
    if (b->side) { *x0 = in > 0 ? b->cx + in * b->k : b->seam; *x1 = b->cx + out * b->k; }
    else { *x0 = b->cx - out * b->k; *x1 = in > 0 ? b->cx - in * b->k : b->seam; }
    return *x1 > *x0;
}
static void bean(const fig_xf_t *f, float cx, float cy, fig_color_t c, float a)
{
    bean_table();
    bean_rows_t b = { FIG_X(f, cx), 0, f->k, FIG_Y(f, cy), 0, 0 };
    b.seam = gfx_ref(roundf(gfx_px(b.cx)));   // (a whole panel pixel: gfx.h)
    const float g[] = { b.cx, b.oy, b.k, BEAN_W, BEAN_H, DENT, c.r, c.g, c.b, a };
    gfx_op(gfx_px(b.cx - BEAN_W / 2 * b.k), gfx_px(b.oy - BEAN_H / 2 * b.k), gfx_px(b.cx + BEAN_W / 2 * b.k), gfx_px(b.oy + BEAN_H / 2 * b.k));
    gfx_hash_f(151, g, sizeof g / sizeof g[0]);
    if (gfx_op_skip() || !beanTab) return;
    float y0 = b.oy - BEAN_H / 2 * b.k - 1, y1 = b.oy + BEAN_H / 2 * b.k + 1;
    b.side = 0; shape_fill_rows(y0, y1, bean_rows, &b, c, a);
    b.side = 1; shape_fill_rows(y0, y1, bean_rows, &b, c, a);
}

static void quad(const fig_xf_t *f, float x0, float y0, float x1, float y1, float w, fig_color_t c, float a)
{
    float dx = x1 - x0, dy = y1 - y0, l = hypotf(dx, dy), nx = -dy / l * w / 2, ny = dx / l * w / 2;
    float p[8] = { FIG_X(f, x0 + nx), FIG_Y(f, y0 + ny), FIG_X(f, x1 + nx), FIG_Y(f, y1 + ny), FIG_X(f, x1 - nx), FIG_Y(f, y1 - ny), FIG_X(f, x0 - nx), FIG_Y(f, y0 - ny) };
    fig_gfx_fill_poly(p, 4, c, a);
}

void fig_thermo_draw(const fig_xf_t *f, float a, fig_thermo_t *t)
{
    t->st.f = *f;
    const fig_field_t *P = circ_pal(t->field);
    float v = val(t), ghost = t->st.drag ? t->st.from : (t->previous ? *t->previous : v);
    // the content: the previous value behind, the value in front, the same size
    if (fabsf(ghost - v) > 1e-3f) num(f, a, ghost, GHOST_Y, P->ghost);
    num(f, a, v, FRONT_Y, P->onSurface);
    // the ruler: a band on a big arc, edge to edge (the glass cuts it); below it the
    // brighter field
    float cy = CREST + RR;
    // (the band as an arc over the field, not a disc under the lower field: one layer of pixels fewer each frame)
    fig_gfx_arc(FIG_X(f, CC), FIG_Y(f, cy), (RR - BAND / 2) * f->k, BAND * f->k, (-90 - 40) * D2R, (-90 + 40) * D2R, P->band, a);
    fig_circle(f, CC, cy, RR - BAND, P->lower, a);
    float span = 250, s = t->st.s.value;
    for (int i = (int)floorf((s - span) / PX); i <= (int)ceilf((s + span) / PX); i++) {
        float vv = i * TICK(t);
        if (vv < MIN(t) - 1e-4f || vv > MAX(t) + 1e-4f) continue;
        float phi = (i * PX - s) / RR;
        bool whole = fabsf(vv - roundf(vv)) < 1e-4f, half = !whole && fabsf(vv * 2 - roundf(vv * 2)) < 1e-4f;
        float len = whole ? 17 : half ? 12 : 7, sx = sinf(phi), cx_ = cosf(phi), X = CC + (RR - 4) * sx, fa = 1 - csmooth(150, 215, fabsf(X - CC));
        if (fa <= 0) continue;
        quad(f, X, cy - (RR - 4) * cx_, CC + (RR - 4 - len) * sx, cy - (RR - 4 - len) * cx_, whole ? 2.4f : 1.6f, P->tick,
             a * fa * (whole ? 1 : half ? 0.8f : 0.5f));
    }
    // the one indicator: a short vivid mark above the band's crest, at 12 o'clock
    fig_rrect(f, CC - 2.5f, CREST - 16, 5, 18, 2.5f, P->vivid, a);
    // the knob: flat, wide; its own mark moves with the finger and springs back
    bean(f, CC + t->st.knob.value * 0.35f, BEAN_Y, cmix(P->knob, P->knobHi, t->st.held.value), a);
    fig_rrect(f, CC + t->st.knob.value - 2.5f, BEAN_Y - 26, 5, 52, 2.5f, P->vivid, a);
}

bool fig_thermo_claim(const fig_thermo_t *t, float x, float y) { return y > 236 && y < 430 && !cleft_band(x, y); }

void fig_thermo_press(fig_thermo_t *t, float x, float y, bool down)
{
    if (down) { t->st.x0 = x; t->st.y0 = y; if (fig_thermo_claim(t, x, y)) fig_rotary_focus(t); }
    if (!t->st.drag) cto(&t->st.held, S_FXFAST, down && fig_thermo_claim(t, x, y) ? 1 : 0);
}

static void commit(fig_thermo_t *t, float v, float from)
{
    if (t->value) {
        if (v != from && t->previous) *t->previous = from;
        *t->value = v;
    }
    if (t->changed) t->changed(v, t->ctx);
}

bool fig_thermo_tap(fig_thermo_t *t, float x, float y)
{
    if (!fig_thermo_claim(t, x, y)) return false;
    cto(&t->st.held, S_FXFAST, 0);
    float sg = x < CC ? -1.0f : 1.0f, was = t->value ? *t->value : val(t);
    float v = cclamp(roundf(t->st.s.target / PX * TICK(t) / INC(t)) * INC(t) + sg * INC(t), MIN(t), MAX(t));
    circ_touch(t);
    cto(&t->st.s, S_DEF, v / TICK(t) * PX);
    fig_spring_snap(&t->st.knob, sg * 10); cto(&t->st.knob, S_DEF, 0);
    circ_click();
    commit(t, v, was);
    return true;
}

bool fig_thermo_drag(fig_thermo_t *t, int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN) {
        if (axis != 0 || !fig_thermo_claim(t, t->st.x0, t->st.y0)) return false;
        t->st.drag = true; t->st.s0 = t->st.s.value; t->st.from = val(t);
        circ_touch(t);
        cto(&t->st.held, S_FXFAST, 1);
    }
    if (!t->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        float lo = MIN(t) / TICK(t) * PX, hi = MAX(t) / TICK(t) * PX, s = t->st.s0 - dx;
        if (s < lo) s = lo - sqrtf(lo - s) * 3;
        if (s > hi) s = hi + sqrtf(s - hi) * 3;
        csnap(&t->st.s, S_FXFAST, s);
        csnap(&t->st.knob, S_FXFAST, 14 * tanhf(dx / 60));
        sync(t);
        return true;
    }
    t->st.drag = false;
    cto(&t->st.held, S_FXFAST, 0); cto(&t->st.knob, S_DEF, 0);
    float d = fabsf(v) > 150 ? -circ_fling(v) * (v < 0 ? -1 : 1) : 0, stepPx = INC(t) / TICK(t) * PX;
    float tv = cclamp(roundf((t->st.s.value + cclamp(d, -500, 500)) / stepPx) * INC(t), MIN(t), MAX(t));
    cto(&t->st.s, fabsf(d) > 100 ? S_SLOW : S_DEF, tv / TICK(t) * PX);
    commit(t, tv, t->st.from);
    return true;
}

bool fig_thermo_moving_box(const fig_thermo_t *t, int box[4])
{
    const fig_xf_t *f = &t->st.f;
    bool on = false;
    if (t->st.drag || fig_spring_moving(&t->st.s) || fig_spring_moving(&t->st.knob) || fig_spring_moving(&t->st.held))
        cbox_union(box, &on, FIG_X(f, 0), FIG_Y(f, CREST - 18), FIG_X(f, FIG_REF_W), FIG_Y(f, BEAN_Y + BEAN_H / 2 + 4));
    if (t->st.tchg) cbox_union(box, &on, FIG_X(f, CC - 200), FIG_Y(f, GHOST_Y - 48), FIG_X(f, CC + 220), FIG_Y(f, FRONT_Y + 46));
    return on;
}

void fig_thermo_set(fig_thermo_t *t, float v, float previous)
{
    if (t->value) *t->value = v;
    if (t->previous) *t->previous = previous;
    t->st.lastK = v;
    cto(&t->st.s, S_DEF, v / TICK(t) * PX);
}
