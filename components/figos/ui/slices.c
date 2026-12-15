// The slice chart (fig_circular.h): each slice a slider along its radius. The fill is the
// slice's own shape with its outer edge brought in: one function draws both, so every corner keeps the same radius at
// every value (no pinch).
#include "circ.h"

#include "esp_heap_caps.h"

#define RIN 40.0f
#define RMAX 200.0f
#define GAP 8.0f
#define CR 16.0f
#define RLO (RIN + 2 * CR + 4)          // the fill's least outer radius: room for both corners
#define SPAN(s) (360.0f / (s)->n)

static float rv(float v) { return clerp(RLO, RMAX, cclamp01(v)); }
static float vof(const fig_slices_t *s, int i) { return s->items[i].value ? *s->items[i].value : 0; }
static int idx(const fig_slices_t *s, float x, float y) { int i = (int)floorf(cmod(cang(x, y), 360) / SPAN(s)); return i < 0 ? 0 : i >= s->n ? s->n - 1 : i; }

void fig_slices_init(fig_slices_t *s)
{
    for (int i = 0; i < s->n && i < FIG_SLICES_MAX; i++) {
        fig_spring_init(&s->st.v[i], vof(s, i), S_DEF, 0.0005f);
        fig_spring_init(&s->st.h[i], 0, S_FX, 0.005f);
        s->st.lastK[i] = (int)roundf(vof(s, i) * 10); s->st.mv[i] = false;
    }
    s->st.held = -1; s->st.gi = -1; s->st.focus = 0; s->st.drag = false; s->st.f = FIG_XF_ID;
}

static void fmt(const fig_slices_t *s, float v, char *o, int n) { if (s->format) s->format(v, o, n); else snprintf(o, n, "%d", (int)roundf(v * 10)); }

static void set_v(fig_slices_t *s, int i, float v, bool snap);

/// The knob: the slice touched last (the first one before any) by one stop (a tenth: its label's unit).
static bool slices_turn(void *ctl, int d)
{
    fig_slices_t *s = ctl;
    if (s->st.drag || !d || s->n < 1) return false;
    int i = s->st.focus >= 0 && s->st.focus < s->n ? s->st.focus : 0;
    d = fig_rotary_for(d, 10);                           // (tenths: a click a tenth)
    float cur = s->st.v[i].target, v = cclamp01((roundf(cur * 10) + d) / 10);
    circ_ring_turn(s);
    if (fabsf(v - cur) < 1e-5f) return false;
    set_v(s, i, v, false);
    circ_click();
    if (s->changed) s->changed(s->ctx);
    return true;
}

void fig_slices_step(fig_slices_t *s, float dt)
{
    fig_rotary_offer(s, slices_turn);
    for (int i = 0; i < s->n; i++) {
        if (!(s->st.drag && s->st.gi == i) && !fig_spring_moving(&s->st.v[i]) && fabsf(s->st.v[i].target - vof(s, i)) > 1e-4f)
            cto(&s->st.v[i], S_FAST, vof(s, i));
        bool mv = fig_spring_step(&s->st.v[i], dt);
        bool hm = fig_spring_step(&s->st.h[i], dt);
        s->st.mv[i] = mv || hm || (s->st.drag && s->st.gi == i);
        int k = (int)roundf(s->st.v[i].value * 10);
        if (k != s->st.lastK[i]) { s->st.lastK[i] = k; if (s->st.drag && s->st.gi == i) circ_click(); }
    }
    {                                                    // the lights: the slice's own direction lit, as bright as its
        int i = s->st.drag ? s->st.gi : s->st.focus;     //  value
        if (i >= 0 && i < s->n)
            circ_ring(s, (i + 0.5f) * SPAN(s), SPAN(s) * 0.4f, 0.1f + 0.9f * cclamp01(s->st.v[i].value), 0, 0, fig_theme()->primary,
                      (s->st.drag && s->st.gi == i) || fig_spring_moving(&s->st.v[i]));
    }
}

// the slice i from r0 to r1, every corner rounded by CR: the wedge inset by CR (its outer and inner arcs CR in, its sides
// offset by GAP/2 + CR from the slice's radials), grown back by CR. The prototype fills the inset wedge and strokes it 2·CR
// wide with round joins; here the grown outline is solved directly (the arcs CR out, the sides CR out, a CR circle at
// each corner), one polygon: the same shape, so the rest and the fill can't differ, without a 32 px stroke a frame.
static int corner(float *xy, int n, const fig_xf_t *f, float cx, float cy, float p0, float p1)
{
    float d = p1 - p0;
    while (d <= 0) d += 2 * PI_F;
    while (d > 2 * PI_F) d -= 2 * PI_F;
    const int K = 6;
    for (int k = 0; k <= K; k++) { float p = p0 + d * k / K; xy[2 * n] = FIG_X(f, cx + CR * cosf(p)); xy[2 * n + 1] = FIG_Y(f, cy + CR * sinf(p)); n++; }
    return n;
}
static int wedge(float *xy, const fig_slices_t *s, const fig_xf_t *f, int i, float r0, float r1)
{
    float a0 = i * SPAN(s), a1 = a0 + SPAN(s), o = GAP / 2 + CR, ri = r0 + CR, ro = fmaxf(ri + 0.5f, r1 - CR);
    float io = asinf(cclamp01(o / ro)) / D2R, ii = asinf(cclamp01(o / ri)) / D2R;
    int n = 0;
    const int N = 20, M = 8;
    // screen angles (atan2, y down): a radial at prototype angle a points at a − 90°; the clockwise tangent at a
    float rad1 = (a1 - io - 90) * D2R, rad0 = (a0 + io - 90) * D2R, irad1 = (a1 - ii - 90) * D2R, irad0 = (a0 + ii - 90) * D2R;
    float t1 = a1 * D2R, t0 = (a0 + 180) * D2R;                       // the right side's outward normal, the left side's
    float x, y;
    for (int k = 0; k <= N; k++) { float an = clerp(a0 + io, a1 - io, (float)k / N); cpolar(an, ro + CR, CC, CC, &x, &y); xy[2 * n] = FIG_X(f, x); xy[2 * n + 1] = FIG_Y(f, y); n++; }
    cpolar(a1 - io, ro, CC, CC, &x, &y); n = corner(xy, n, f, x, y, rad1, t1);
    cpolar(a1 - ii, ri, CC, CC, &x, &y); n = corner(xy, n, f, x, y, t1, irad1 + PI_F);
    for (int k = 0; k <= M; k++) { float an = clerp(a1 - ii, a0 + ii, (float)k / M); cpolar(an, ri - CR, CC, CC, &x, &y); xy[2 * n] = FIG_X(f, x); xy[2 * n + 1] = FIG_Y(f, y); n++; }
    cpolar(a0 + ii, ri, CC, CC, &x, &y); n = corner(xy, n, f, x, y, irad0 + PI_F, t0);
    cpolar(a0 + io, ro, CC, CC, &x, &y); n = corner(xy, n, f, x, y, t0, rad0);
    return n;
}

static void fill_wedge(const fig_slices_t *s, const fig_xf_t *f, int i, float r0, float r1, fig_color_t c, float a)
{
    static float *xy;
    if (!xy) xy = heap_caps_malloc(2 * 64 * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!xy) return;
    int n = wedge(xy, s, f, i, r0, r1);
    fig_gfx_fill_poly(xy, n, c, a);
}

// a label's box (w wide, from t to b about its middle) is wholly inside the part from r0 to r1 of slice i
static bool inside(const fig_slices_t *s, int i, float x, float y, float r0, float r1)
{
    float a0 = i * SPAN(s), a1 = a0 + SPAN(s), am = a0 + SPAN(s) / 2, d = cdist(x, y), an = cang(x, y);
    float side = fminf(fabsf(cwrap180(an - a0)), fabsf(cwrap180(an - a1))) * D2R * d;
    return d >= r0 && d <= r1 && side >= GAP / 2 + 3 && fabsf(cwrap180(an - am)) < SPAN(s) / 2;
}
static bool fit_at(const fig_slices_t *s, int i, float rl, float w, float t, float b, float r0, float r1)
{
    float am = i * SPAN(s) + SPAN(s) / 2, x, y;
    cpolar(am, rl, CC, CC, &x, &y);
    return inside(s, i, x - w / 2, y + t, r0, r1) && inside(s, i, x + w / 2, y + t, r0, r1) &&
           inside(s, i, x - w / 2, y + b, r0, r1) && inside(s, i, x + w / 2, y + b, r0, r1);
}
// where a label fits: its radius and whether it's in the rest (true) or the fill; false: nowhere
static bool place(const fig_slices_t *s, int i, float r, float w, float t, float b, float *rl, bool *rest)
{
    const float R[2][2] = { { r + 3, RMAX - 4 }, { RIN + 10, r - 3 } };
    for (int q = 0; q < 2; q++) {
        float r0 = R[q][0], r1 = R[q][1], mid = (r0 + r1) / 2;
        for (int k = 0; k <= 40; k++) {
            float x = mid + (k % 2 ? 1 : -1) * ((k + 1) / 2) * 3;
            if (x > r0 && x < r1 && fit_at(s, i, x, w, t, b, r0, r1)) { *rl = x; *rest = q == 0; return true; }
        }
    }
    return false;
}

void fig_slices_draw(const fig_xf_t *f, float a, fig_slices_t *s)
{
    s->st.f = *f;
    const fig_theme_t *th = fig_theme();
    static fig_text_style_t ts85;
    static bool made;
    if (!made) { ts85 = fig_text_scaled(R_BXS, 0.85f); made = true; }
    for (int i = 0; i < s->n; i++) {
        float h = s->st.h[i].value, v = cclamp01(s->st.v[i].value), r = rv(v);
        fill_wedge(s, f, i, RIN, RMAX, cmix(th->surfaceContainer, th->surfaceContainerHigh, h), a);
        float fa = csmooth(0, 0.04f, v);
        if (fa > 0.004f) fill_wedge(s, f, i, RIN, r, th->primary, a * fa);
        // the label (number over name) sits wholly in the rest or wholly in the fill, never across the edge; else
        // smaller; else the number alone
        char num[12];
        fmt(s, v, num, sizeof num);
        const char *name = s->items[i].name;
        float am = i * SPAN(s) + SPAN(s) / 2, rl; bool rest, both = true; int size = 0;
        float W = fmaxf(fig_text_width(R_TM, num), fig_text_width(R_BXS, name)) + 2;
        if (!place(s, i, r, W, -24, 25, &rl, &rest)) {
            float Ws = fmaxf(fig_text_width(R_TS, num), fig_text_width(&ts85, name)) + 2;
            size = 1;
            if (!place(s, i, r, Ws, -20, 21, &rl, &rest)) {
                both = false;
                if (!place(s, i, r, fig_text_width(R_TM, num) + 4, -14, 14, &rl, &rest)) {
                    rest = RMAX - r > r - RIN;
                    rl = rest ? (r + RMAX) / 2 : (RIN + r) / 2;
                }
            }
        }
        float lx, ly;
        cpolar(am, rl, CC, CC, &lx, &ly);
        fig_color_t col = rest ? th->onSurface : th->onPrimary;
        if (both && size == 0) { circ_text(R_TM, num, f, lx, ly - 11, 1, 1, col, a); circ_text(R_BXS, name, f, lx, ly + 17, 1, 1, col, a * 0.9f); }
        else if (both) { circ_text(R_TS, num, f, lx, ly - 9, 1, 1, col, a); circ_text(&ts85, name, f, lx, ly + 14, 1, 1, col, a * 0.9f); }
        else circ_text(R_TM, num, f, lx, ly, 1, 1, col, a);
    }
}

bool fig_slices_claim(const fig_slices_t *s, float x, float y) { float d = cdist(x, y); return d > RIN - 4 && d < RMAX + 4; }

static void release(fig_slices_t *s) { if (s->st.held >= 0) cto(&s->st.h[s->st.held], S_FX, 0); s->st.held = -1; }

void fig_slices_press(fig_slices_t *s, float x, float y, bool down)
{
    if (down) { s->st.x0 = x; s->st.y0 = y; }
    if (down && fig_slices_claim(s, x, y)) { s->st.held = s->st.focus = idx(s, x, y); fig_rotary_focus(s); cto(&s->st.h[s->st.held], S_FX, 1); }
    else if (!down && !s->st.drag) release(s);
}

static void set_v(fig_slices_t *s, int i, float v, bool snap)
{
    if (snap) csnap(&s->st.v[i], S_FXFAST, v); else cto(&s->st.v[i], S_DEF, v);
    if (s->items[i].value) *s->items[i].value = v;
    if (s->total > 0) {                                  // the others give way, in proportion
        float others = 0;
        for (int j = 0; j < s->n; j++) if (j != i) others += vof(s, j);
        float rest = fmaxf(0, s->total - v);
        for (int j = 0; j < s->n; j++) {
            if (j == i || !s->items[j].value) continue;
            *s->items[j].value = others > 0 ? vof(s, j) * rest / others : rest / (s->n - 1);
            cto(&s->st.v[j], S_FAST, *s->items[j].value);
        }
    }
}

bool fig_slices_tap(fig_slices_t *s, float x, float y)
{
    if (!fig_slices_claim(s, x, y)) return false;
    int i = idx(s, x, y);
    s->st.focus = i;
    circ_touch(s);
    set_v(s, i, cclamp01((cdist(x, y) - RLO) / (RMAX - RLO)), false);
    circ_click();
    release(s);
    if (s->changed) s->changed(s->ctx);
    return true;
}

bool fig_slices_drag(fig_slices_t *s, int phase, int axis, float dx, float dy, float v)
{
    float x = s->st.x0 + dx, y = s->st.y0 + dy;
    if (phase == FIG_DRAG_BEGIN) {
        if (!fig_slices_claim(s, s->st.x0, s->st.y0)) return false;
        int i = idx(s, s->st.x0, s->st.y0);
        s->st.drag = true; s->st.gi = i; s->st.focus = i; s->st.r0 = cdist(s->st.x0, s->st.y0); s->st.v0 = s->st.v[i].value;
        circ_touch(s);
        if (s->st.held != i) { release(s); s->st.held = i; cto(&s->st.h[i], S_FX, 1); }
    }
    if (!s->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        set_v(s, s->st.gi, cclamp01(s->st.v0 + (cdist(x, y) - s->st.r0) / (RMAX - RLO)), true);
        return true;
    }
    s->st.drag = false; s->st.gi = -1;
    release(s);
    if (s->changed) s->changed(s->ctx);
    return true;
}

bool fig_slices_moving_box(const fig_slices_t *s, int box[4])
{
    const fig_xf_t *f = &s->st.f;
    bool on = false;
    for (int i = 0; i < s->n; i++) {
        if (!s->st.mv[i]) continue;
        float a0 = i * SPAN(s);
        for (int k = 0; k <= 8; k++)
            for (int q = 0; q < 2; q++) {
                float x, y;
                cpolar(a0 + SPAN(s) * k / 8, q ? RMAX + 2 : RIN, CC, CC, &x, &y);
                cbox_union(box, &on, FIG_X(f, x - 2), FIG_Y(f, y - 2), FIG_X(f, x + 2), FIG_Y(f, y + 2));
            }
    }
    return on;
}
