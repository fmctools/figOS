// The carousel (fig_circular.h).
#include "circ.h"

#define CY(c) ((c)->cy > 0 ? (c)->cy : CC)       // on the glass's centre (2026-11-05: concentric with the screen)
#define R0(c) ((c)->r0 > 0 ? (c)->r0 : 110.0f)
#define R1(c) ((c)->r1 > 0 ? (c)->r1 : 62.0f)
#define PITCH(c) ((c)->pitch > 0 ? (c)->pitch : 194.0f)

void fig_carousel_init(fig_carousel_t *c)
{
    int v = c->value ? *c->value : 0;
    fig_spring_init(&c->st.p, (float)v, S_DEF, 0.0005f);
    fig_spring_init(&c->st.held, 0, S_FXFAST, 0.005f);
    fig_spring_init(&c->st.pr, 0, S_FXFAST, 0.005f);
    c->st.last = v; c->st.drag = false; c->st.f = FIG_XF_ID;
}

static int cur(const fig_carousel_t *c) { int k = (int)roundf(c->st.p.target); return k < 0 ? 0 : k >= c->n ? c->n - 1 : k; }

// an item d places from the middle (d continuous): its centre x, its radius, how lit, its alpha. Linear in d up to the
// first neighbour, so the middle item stays under the finger 1:1; size and light ease (smoothstep) on the same d.
static void geo(const fig_carousel_t *c, float d, float *x, float *r, float *lit, float *al)
{
    float a = fabsf(d), s = d < 0 ? -1.0f : 1.0f, t = fminf(a, 1), e = t * t * (3 - 2 * t);
    *x = CC + s * (PITCH(c) * t + 140 * fmaxf(0, a - 1));
    *r = a <= 1 ? clerp(R0(c), R1(c), e) : R1(c) * (1 - 0.22f * fminf(1, a - 1));
    *lit = 1 - e;
    *al = a <= 1 ? 1 : cclamp01(1 - (a - 1) * 1.4f);
}

static void detent(fig_carousel_t *c)
{
    int k = (int)roundf(c->st.p.value);
    if (k != c->st.last && k >= 0 && k < c->n) { circ_click(); c->st.last = k; }
}

/// The knob (design/os/multi-size.md 3.5): one detent, one item, springing there as a tap on a side brings it in.
static bool carousel_turn(void *ctl, int d)
{
    fig_carousel_t *c = ctl;
    if (c->st.drag || !d || c->n < 1) return false;
    d = fig_rotary_for(d, c->n);                         // (its items: a click an item)
    int k = cur(c), t = k + d;
    if (t < 0) t = 0;
    if (t >= c->n) t = c->n - 1;
    { extern void fig__rotary_place(float v); fig__rotary_place(c->n > 1 ? (float)t / (c->n - 1) : 0); }   // a place: a point on the gauge
    if (t == k) return false;
    cto(&c->st.p, S_DEF, (float)t);
    if (c->value) *c->value = t;
    if (c->changed) c->changed(t, c->ctx);
    return true;
}

void fig_carousel_step(fig_carousel_t *c, float dt)
{
    fig_rotary_offer(c, carousel_turn);
    if (!c->st.drag && c->value && *c->value != cur(c) && c->st.p.resting) cto(&c->st.p, S_DEF, (float)*c->value);
    fig_spring_step(&c->st.p, dt);
    fig_spring_step(&c->st.held, dt);
    fig_spring_step(&c->st.pr, dt);
    if (!c->st.drag && fig_spring_moving(&c->st.p)) detent(c);
    circ_lit(c, c->n > 1 ? cclamp01(c->st.p.value / (c->n - 1)) : 0, false, c->st.drag || fig_spring_moving(&c->st.p));
}

void fig_carousel_draw(const fig_xf_t *f, float a, fig_carousel_t *c)
{
    c->st.f = *f;
    float p = c->st.p.value;
    int order[8], n = 0;
    for (int i = (int)floorf(p) - 2; i <= (int)ceilf(p) + 2; i++) if (i >= 0 && i < c->n && n < 8) order[n++] = i;
    for (int i = 0; i < n; i++)                       // the middle one last, on top
        for (int j = i + 1; j < n; j++)
            if (fabsf(order[j] - p) > fabsf(order[i] - p)) { int t = order[i]; order[i] = order[j]; order[j] = t; }
    for (int k = 0; k < n; k++) {
        int i = order[k];
        float x, r, lit, al;
        geo(c, i - p, &x, &r, &lit, &al);
        if (al <= 0 || x - r > 470 || x + r < -4) continue;
        float pr = fabsf(i - p) < 0.5f ? 1 - 0.04f * c->st.pr.value : 1;
        if (c->draw_item) c->draw_item(f, a * al, i, x, CY(c), r * pr, lit, c->ctx);
    }
    // the name above changes in place: the current one fades out, then the next fades in at the same spot
    if (c->name) {
        const fig_theme_t *th = fig_theme();
        for (int k = 0; k < n; k++) {
            int i = order[k];
            float d = fabsf(i - p);
            if (d > 1) continue;
            float al = csmooth(0.5f, 0.9f, 1 - d);
            if (al > 0.004f) circ_text(R_TM, c->name(i, c->ctx), f, CC, 72, 1, 1, th->onSurface, a * al);
        }
    }
}

static bool on_centre(const fig_carousel_t *c, float x, float y) { return hypotf(x - CC, y - CY(c)) < R0(c) * (1 - 0.04f * c->st.pr.value); }
bool fig_carousel_claim(const fig_carousel_t *c, float x, float y) { return y > 70 && y < CY(c) + R0(c) + 24 && !cleft_band(x, y); }

void fig_carousel_press(fig_carousel_t *c, float x, float y, bool down)
{
    if (down) { c->st.x0 = x; c->st.y0 = y; if (fig_carousel_claim(c, x, y)) fig_rotary_focus(c); }
    cto(&c->st.pr, S_FXFAST, down && on_centre(c, x, y) ? 1 : 0);
}

bool fig_carousel_tap(fig_carousel_t *c, float x, float y)
{
    if (!fig_carousel_claim(c, x, y)) return false;
    cto(&c->st.pr, S_FXFAST, 0);
    int k = cur(c);
    if (on_centre(c, x, y)) { circ_click(); if (c->picked) c->picked(k, CC, CY(c), R0(c), c->ctx); return true; }
    int t = k + (x > CC ? 1 : -1);
    if (t < 0) t = 0;
    if (t >= c->n) t = c->n - 1;
    if (t != k) {
        circ_touch(c);
        cto(&c->st.p, S_DEF, (float)t);
        if (c->value) *c->value = t;
        if (c->changed) c->changed(t, c->ctx);
    }
    return true;
}

bool fig_carousel_drag(fig_carousel_t *c, int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN) {
        if (axis != 0 || !fig_carousel_claim(c, c->st.x0, c->st.y0)) return false;
        c->st.drag = true; c->st.p0 = c->st.p.value;
        circ_touch(c);
        cto(&c->st.held, S_FXFAST, 1); cto(&c->st.pr, S_FXFAST, 0);
    }
    if (!c->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        float p = c->st.p0 - dx / PITCH(c), hi = c->n - 1;
        if (p < 0) p = -sqrtf(-p) * 0.3f;
        if (p > hi) p = hi + sqrtf(p - hi) * 0.3f;
        csnap(&c->st.p, S_FXFAST, p);
        detent(c);
        return true;
    }
    c->st.drag = false;
    cto(&c->st.held, S_FXFAST, 0);
    float fl = fabsf(v) > 120 ? circ_fling(v) * (v < 0 ? -1 : 1) / PITCH(c) : 0;   // momentum: where the fling would coast
    float t = cclamp(roundf(c->st.p.value - fl), 0, c->n - 1);
    cto(&c->st.p, fabsf(t - c->st.p.value) > 1.5f ? S_SLOW : S_DEF, t);
    c->st.p.velocity = cclamp(-v / PITCH(c), -14, 14);          // the spring starts at the finger's speed
    c->st.p.resting = false;
    if (c->value) *c->value = (int)t;
    if (c->changed) c->changed((int)t, c->ctx);
    return true;
}

bool fig_carousel_moving_box(const fig_carousel_t *c, int box[4])
{
    if (!c->st.drag && !fig_spring_moving(&c->st.p) && !fig_spring_moving(&c->st.held) && !fig_spring_moving(&c->st.pr)) return false;
    const fig_xf_t *f = &c->st.f;
    bool on = false;
    cbox_union(box, &on, FIG_X(f, 0), FIG_Y(f, 50), FIG_X(f, FIG_REF_W), FIG_Y(f, CY(c) + R0(c) + 6));
    return on;
}

void fig_carousel_go(fig_carousel_t *c, int i) { cto(&c->st.p, S_DEF, cclamp((float)i, 0, c->n - 1)); if (c->value) *c->value = i; }
