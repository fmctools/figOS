// The dot dial (fig_circular.h).
#include "circ.h"

#define R(d) ((d)->r > 0 ? (d)->r : 160.0f)
#define DOT(d) ((d)->dot > 0 ? (d)->dot : 20.0f)
#define A1(d) ((d)->a1 > 0 ? (d)->a1 : 330.0f)

void fig_dot_dial_init(fig_dot_dial_t *d)
{
    float v = d->value ? *d->value : 0;
    fig_spring_init(&d->st.a, v, S_DEF, 0.01f);
    fig_spring_init(&d->st.held, 0, S_FXFAST, 0.005f);
    fig_spring_init(&d->st.sq, 0, S_FAST, 0.005f);
    d->st.lastK = -99999; d->st.drag = false; d->st.hl = false; d->st.tchg = 2; d->st.hlchg = 0; d->st.txt[0] = 0;
    d->st.f = FIG_XF_ID;
}

static void texts(const fig_dot_dial_t *d, char *v, int nv, char *s, int ns)
{
    v[0] = s[0] = 0;
    if (d->text) d->text(d->st.a.value, d->st.drag, v, nv, s, ns, d->ctx);
    else snprintf(v, nv, "%d", (int)roundf(d->st.a.value / 3.3f));
}

static void detent(fig_dot_dial_t *d)
{
    int k = (int)roundf(d->st.a.value / (d->steps > 0 ? d->steps : 6));
    if (d->st.lastK != -99999 && k != d->st.lastK) circ_click();
    d->st.lastK = k;
}

/// The knob: one detent, one dot (.steps degrees; 10 when continuous, as a tap), on that grid.
static bool dot_turn(void *ctl, int n)
{
    fig_dot_dial_t *d = ctl;
    if (d->st.drag || !n) return false;
    float st = d->steps > 0 ? d->steps : 10, cur = d->st.a.target;
    float k = roundf(cur / st) + n;                  // from the nearest dot
    float t = cclamp(k * st, d->a0, A1(d));
    circ_ring_turn(d);
    if (fabsf(t - cur) < 1e-4f) return false;
    cto(&d->st.a, S_DEF, t);
    circ_click();
    if (d->value) *d->value = t;
    if (d->changed) d->changed(t, true, d->ctx);
    return true;
}

void fig_dot_dial_step(fig_dot_dial_t *d, float dt)
{
    fig_rotary_offer(d, dot_turn);
    fig_spring_step(&d->st.a, dt);
    fig_spring_step(&d->st.held, dt);
    fig_spring_step(&d->st.sq, dt);
    if (!d->st.drag && fig_spring_moving(&d->st.a)) detent(d);
    // the lights: a point where the dot is, in its colour (a place on the ring, not a gauge: 2026-11-11)
    circ_ring(d, d->st.a.value, 0, 0.85f, 0, 0, circ_pal(d->field)->primary, d->st.drag || fig_spring_moving(&d->st.a));
    char v[24], s[24], both[48];
    texts(d, v, sizeof v, s, sizeof s);
    snprintf(both, sizeof both, "%s|%s", v, s);
    if (strcmp(both, d->st.txt)) { strcpy(d->st.txt, both); d->st.tchg = 2; } else if (d->st.tchg) d->st.tchg--;
    if (d->st.drag != d->st.hl) { d->st.hl = d->st.drag; d->st.hlchg = 2; } else if (d->st.hlchg) d->st.hlchg--;
}

void fig_dot_dial_draw(const fig_xf_t *f, float a, fig_dot_dial_t *d)
{
    d->st.f = *f;
    const fig_field_t *P = circ_pal(d->field);
    float k = f->k;
    if (d->disc_r > 0) fig_circle(f, CC, CC, d->disc_r, P->disc, a);        // dot dial: the big disc inside the coloured field
    if (d->st.drag) fig_gfx_arc(FIG_X(f, CC), FIG_Y(f, CC), R(d) * k, 2 * k, 0, 2 * PI_F, P->outlineVariant, a * 0.5f);
    // the dot, squashed at an end along the track and stretched across it
    float x, y, h = d->st.held.value, s = d->st.sq.value, rr = DOT(d) * (1 + 0.2f * h), rx = rr * (1 - 0.15f * s), ry = rr * (1 + 0.08f * s);
    cpolar(d->st.a.value, R(d), CC, CC, &x, &y);
    float th = d->st.a.value * D2R, cs = cosf(th), sn = sinf(th), pts[2 * 48];
    for (int i = 0; i < 48; i++) {
        float t = i * 2 * PI_F / 48, ex = rx * cosf(t), ey = ry * sinf(t);
        pts[2 * i] = FIG_X(f, x + ex * cs - ey * sn); pts[2 * i + 1] = FIG_Y(f, y + ex * sn + ey * cs);
    }
    if (s < 0.002f && h < 0.002f) fig_circle(f, x, y, DOT(d), P->primary, a);
    else fig_gfx_fill_poly(pts, 48, P->primary, a);
    char v[24], sub[24];
    texts(d, v, sizeof v, sub, sizeof sub);
    circ_text(strlen(v) > 3 ? R_NM : R_NL, v, f, CC, CC - 8, 1, 1, P->onSurface, a);
    if (sub[0]) circ_text(R_BS, sub, f, CC, CC + 58, 1, 1, P->onSurfaceVariant, a);
}

bool fig_dot_dial_claim(const fig_dot_dial_t *d, float x, float y) { float r = cdist(x, y); return r >= 104 && r <= 200; }

void fig_dot_dial_press(fig_dot_dial_t *d, float x, float y, bool down)
{
    if (down) { d->st.x0 = x; d->st.y0 = y; if (fig_dot_dial_claim(d, x, y)) fig_rotary_focus(d); }
    if (!d->st.drag) cto(&d->st.held, S_FXFAST, down && fig_dot_dial_claim(d, x, y) ? 1 : 0);
}

bool fig_dot_dial_tap(fig_dot_dial_t *d, float x, float y)
{
    if (!fig_dot_dial_claim(d, x, y)) return false;
    float st = d->steps > 0 ? d->steps : 10, f = cang(x, y), cur = cmod(d->st.a.target, 360), dd = cwrap180(f - cur);
    if (fabsf(dd) < 4) return true;
    float t = cclamp(d->st.a.target + (dd < 0 ? -st : st), d->a0, A1(d));
    circ_touch(d);
    cto(&d->st.a, S_DEF, t);
    circ_click();
    if (d->value) *d->value = t;
    if (d->changed) d->changed(t, true, d->ctx);
    return true;
}

bool fig_dot_dial_drag(fig_dot_dial_t *d, int phase, int axis, float dx, float dy, float v)
{
    float x = d->st.x0 + dx, y = d->st.y0 + dy;
    if (phase == FIG_DRAG_BEGIN) {
        if (!fig_dot_dial_claim(d, d->st.x0, d->st.y0)) return false;
        d->st.drag = true; d->st.last = cang(d->st.x0, d->st.y0); d->st.acc = 0; d->st.g0 = d->st.a.value;
        circ_touch(d);
        cto(&d->st.held, S_FXFAST, 1);
        if (d->grabbed) d->grabbed(d->ctx);
    }
    if (!d->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        float f = cang(x, y), dd = cwrap180(f - d->st.last);
        d->st.last = f; d->st.acc += dd;
        float t = d->st.g0 + d->st.acc;
        if (t < d->a0) { cto(&d->st.sq, S_FAST, cclamp01((d->a0 - t) / 40)); t = d->a0; }
        else if (t > A1(d)) { cto(&d->st.sq, S_FAST, cclamp01((t - A1(d)) / 40)); t = A1(d); }
        else cto(&d->st.sq, S_FAST, 0);
        csnap(&d->st.a, S_FXFAST, t);
        detent(d);
        if (d->value) *d->value = t;
        if (d->changed) d->changed(t, false, d->ctx);
        return true;
    }
    d->st.drag = false;
    cto(&d->st.held, S_FXFAST, 0); cto(&d->st.sq, S_FAST, 0);
    float t = d->st.a.value;
    if (d->steps > 0) t = roundf(t / d->steps) * d->steps;
    t = cclamp(t, d->a0, A1(d));
    cto(&d->st.a, S_DEF, t);
    if (d->value) *d->value = t;
    if (d->changed) d->changed(t, true, d->ctx);
    return true;
}

bool fig_dot_dial_moving_box(const fig_dot_dial_t *d, int box[4])
{
    const fig_xf_t *f = &d->st.f;
    bool on = false;
    bool moving = d->st.tchg || d->st.drag || fig_spring_moving(&d->st.a) || fig_spring_moving(&d->st.held) || fig_spring_moving(&d->st.sq);
    if (moving) {
        float x, y, r = DOT(d) * 1.3f + 3;
        cpolar(d->st.a.value, R(d), CC, CC, &x, &y);
        cbox_union(box, &on, FIG_X(f, x - r), FIG_Y(f, y - r), FIG_X(f, x + r), FIG_Y(f, y + r));
    }
    if (d->st.tchg) cbox_union(box, &on, FIG_X(f, CC - 130), FIG_Y(f, CC - 70), FIG_X(f, CC + 130), FIG_Y(f, CC + 82));
    if (d->st.hlchg) { float r = R(d) + 3; cbox_union(box, &on, FIG_X(f, CC - r), FIG_Y(f, CC - r), FIG_X(f, CC + r), FIG_Y(f, CC + r)); }
    return on;
}

void fig_dot_dial_set(fig_dot_dial_t *d, float deg)
{
    if (d->st.drag || d->st.a.value == deg) return;
    fig_spring_snap(&d->st.a, deg);
    d->st.tchg = 2;
}
bool fig_dot_dial_held(const fig_dot_dial_t *d) { return d->st.drag; }
