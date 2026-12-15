// The completing ring (fig_circular.h): a thick ring, the filled part one flat piece
// with round ends lying on the unfilled ring, no outlines; the centre a button that switches the parameter.
#include "circ.h"

#define RI 104.0f
#define RO 176.0f
#define MID ((RI + RO) / 2)
#define WD (RO - RI)
#define NTICKS 8

static float pv(const fig_ring_t *r) { const fig_ring_param_t *p = &r->params[r->cur ? *r->cur : 0]; return p->value ? *p->value : 0; }
static const fig_ring_param_t *P_(const fig_ring_t *r) { return &r->params[r->cur ? *r->cur : 0]; }

void fig_ring_init(fig_ring_t *r)
{
    float v = pv(r);
    fig_spring_init(&r->st.v, v, S_DEF, 0.0005f);
    fig_spring_init(&r->st.pc, 1, S_FAST, 0.005f);
    fig_spring_init(&r->st.held, 0, S_FXFAST, 0.005f);
    fig_spring_init(&r->st.press, 0, S_FXFAST, 0.005f);
    r->st.lastK = (int)roundf(v * 20); r->st.full = v >= 0.999f; r->st.drag = false; r->st.tchg = 2; r->st.txt[0] = 0;
    r->st.wide = false; cpolar(v * 360, MID, CC, CC, &r->st.ex, &r->st.ey); r->st.f = FIG_XF_ID;
}

static void set_v(fig_ring_t *r, float v);

static void fmt(const fig_ring_t *r, float v, char *o, int n)
{
    const fig_ring_param_t *p = P_(r);
    if (p->format) p->format(v, o, n); else snprintf(o, n, "%d%%", (int)roundf(v * 100));
}

/// The knob: one detent, 1 % of the parameter shown (the ring has no stops), as a tap sets it.
static bool ring_turn(void *ctl, int d)
{
    fig_ring_t *r = ctl;
    if (r->st.drag || !d || !r->params || r->n < 1) return false;
    float cur = r->st.v.target, v = cclamp01((roundf(cur * 100) + d) / 100);
    circ_ring_turn(r);
    if (fabsf(v - cur) < 1e-5f) return false;
    cto(&r->st.v, S_DEF, v);
    set_v(r, v);
    r->st.lastK = (int)roundf(v * 20);
    circ_click();
    if (r->changed) r->changed(r->cur ? *r->cur : 0, v, true, r->ctx);
    return true;
}

void fig_ring_step(fig_ring_t *r, float dt)
{
    fig_rotary_offer(r, ring_turn);
    if (!r->st.drag && !fig_spring_moving(&r->st.v) && fabsf(r->st.v.target - pv(r)) > 1e-4f) cto(&r->st.v, S_DEF, pv(r));
    fig_spring_step(&r->st.v, dt);
    fig_spring_step(&r->st.pc, dt);
    fig_spring_step(&r->st.held, dt);
    fig_spring_step(&r->st.press, dt);
    {                                                 // the lights: the ring's fill from 12 o'clock, its end the brightest
        float e = cclamp01(r->st.v.value) * 360;
        circ_ring(r, e, 0, 0.85f, 0, e, circ_pal(r->field)->primary, r->st.drag || fig_spring_moving(&r->st.v));
    }
    bool full = r->st.v.value >= 0.999f;
    if (full && !r->st.full && r->complete_sound) fig_sfx(FIG_SFX_SUCCESS);
    r->st.full = full;
    char s[48], v[24];
    fmt(r, r->st.drag ? r->st.v.value : pv(r), v, sizeof v);
    snprintf(s, sizeof s, "%s%s", v, P_(r)->name);
    if (strcmp(s, r->st.txt)) { strcpy(r->st.txt, s); r->st.tchg = 2; } else if (r->st.tchg) r->st.tchg--;
    // the fill's end: where it is now, and whether it moved further than its box in one frame (then the whole ring)
    float x, y;
    cpolar(cclamp01(r->st.v.value) * 360, MID, CC, CC, &x, &y);
    r->st.wide = hypotf(x - r->st.ex, y - r->st.ey) > 40;
    r->st.ex = x; r->st.ey = y;
}

static void arc(const fig_xf_t *f, float a0, float a1, float rad, float w, fig_color_t c, float a)
{
    fig_gfx_arc(FIG_X(f, CC), FIG_Y(f, CC), rad * f->k, w * f->k, (a0 - 90) * D2R, (a1 - 90) * D2R, c, a);
}

// the filled part: an arc from 12 o'clock to the value, its ends round and centred on 0 and on the value (the completing ring design's light
// piece); full width always; at 0 its round end alone at 12
static void fill_shape(const fig_xf_t *f, float a, float v, fig_color_t c)
{
    float e = v * 360;
    if (v >= 0.9995f) { arc(f, 0, 360, MID, WD, c, a); return; }
    if (e < 1) { fig_circle(f, CC, CC - MID, WD / 2, c, a); return; }
    arc(f, 0, e, MID, WD, c, a);
}

void fig_ring_draw(const fig_xf_t *f, float a, fig_ring_t *r)
{
    r->st.f = *f;
    const fig_field_t *P = circ_pal(r->field);
    float v = cclamp01(r->st.v.value), e = v * 360, hw = WD / 2;
    if (r->field) fig_circle(f, CC, CC, RI - 8, P->disc, a);   // the completing ring design's centre, set in from the ring by a hairline of the field
    // the unfilled ring: one flat colour, no outline; only where the piece isn't (their round ends overlap under it)
    if (v >= 0.9995f) { } else if (e < 1) arc(f, 0, 360, MID, WD, P->pillRest, a); else arc(f, e, 360, MID, WD, P->pillRest, a);
    fill_shape(f, a, v, P->primary);
    // ticks across the band at the octants, as the completing ring design's: dark where the fill covers the tick's middle, light on the rest
    for (int k = 0; k < NTICKS; k++) {
        float an = k * 360.0f / NTICKS, dd = an <= e ? 0 : fminf(an - e, 360 - an) * D2R * MID;
        bool on = v >= 0.9995f || (hw >= 13 && dd <= hw - 6);
        if (v < 0.9995f && fabsf(dd - hw) < 9) continue;       // never a tick cut by the fill's round end
        float x0, y0, x1, y1;
        cpolar(an, MID - 11, CC, CC, &x0, &y0); cpolar(an, MID + 11, CC, CC, &x1, &y1);
        fig_gfx_line(FIG_X(f, x0), FIG_Y(f, y0), FIG_X(f, x1), FIG_Y(f, y1), 3 * f->k, on ? P->onPrimary : P->onPillRest, a * (on ? 0.9f : 0.7f));
    }
    // the centre: black, no outline; pressed, a dark disc lifts in it
    float pr = r->st.press.value;
    if (pr > 0.01f) fig_circle(f, CC, CC, RI - 6, P->surfaceContainerLow, a * pr);
    float t = r->st.pc.value;
    char s[24];
    fmt(r, r->st.drag ? v : pv(r), s, sizeof s);
    circ_text(R_NXS, s, f, CC, CC - 14, 1, 1, P->onSurface, a);
    circ_text(R_BS, P_(r)->name, f, CC, CC + 30 + 20 * (1 - t), 1, 1, P->onSurfaceVariant, a * cclamp01(t));
    if (r->n > 1) {
        float tri[6] = { FIG_X(f, CC - 8), FIG_Y(f, CC + 56), FIG_X(f, CC + 8), FIG_Y(f, CC + 56), FIG_X(f, CC), FIG_Y(f, CC + 65) };
        fig_gfx_fill_poly(tri, 3, P->onSurfaceVariant, a * cclamp01(t));
    }
}

bool fig_ring_claim(const fig_ring_t *r, float x, float y) { float d = cdist(x, y); return d >= RI - 16 && d <= 200; }

void fig_ring_press(fig_ring_t *r, float x, float y, bool down)
{
    if (down) { r->st.x0 = x; r->st.y0 = y; if (cdist(x, y) <= 200) fig_rotary_focus(r); }
    cto(&r->st.press, S_FXFAST, down && cdist(x, y) < RI ? 1 : 0);
}

static void set_v(fig_ring_t *r, float v)
{
    const fig_ring_param_t *p = P_(r);
    if (p->value) *p->value = v;
}

bool fig_ring_tap(fig_ring_t *r, float x, float y)
{
    float d = cdist(x, y);
    cto(&r->st.press, S_FXFAST, 0);
    if (d < RI) {
        if (r->n > 1 && r->cur) {
            *r->cur = (*r->cur + 1) % r->n;
            fig_spring_snap(&r->st.pc, 0); cto(&r->st.pc, S_FAST, 1);
            cto(&r->st.v, S_DEF, pv(r));
            circ_click();
            if (r->changed) r->changed(*r->cur, pv(r), true, r->ctx);
        }
        return true;
    }
    if (fig_ring_claim(r, x, y)) {
        float t = cang(x, y) / 360;
        circ_touch(r);
        cto(&r->st.v, S_DEF, t);
        set_v(r, t);
        circ_click();
        if (r->changed) r->changed(r->cur ? *r->cur : 0, t, true, r->ctx);
        return true;
    }
    return false;
}

bool fig_ring_drag(fig_ring_t *r, int phase, int axis, float dx, float dy, float v)
{
    float x = r->st.x0 + dx, y = r->st.y0 + dy;
    if (phase == FIG_DRAG_BEGIN) {
        if (!fig_ring_claim(r, r->st.x0, r->st.y0)) return false;
        r->st.drag = true; r->st.last = cang(r->st.x0, r->st.y0); r->st.acc = 0; r->st.v0 = r->st.v.value;
        circ_touch(r);
        cto(&r->st.held, S_FXFAST, 1); cto(&r->st.press, S_FXFAST, 0);
    }
    if (!r->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        float f = cang(x, y), d = cwrap180(f - r->st.last);
        r->st.last = f; r->st.acc += d;
        float nv = cclamp01(r->st.v0 + r->st.acc / 360);
        csnap(&r->st.v, S_FXFAST, nv);
        set_v(r, nv);
        int k = (int)roundf(nv * 20);
        if (k != r->st.lastK) { circ_click(); r->st.lastK = k; }
        if (r->changed) r->changed(r->cur ? *r->cur : 0, nv, false, r->ctx);
        return true;
    }
    r->st.drag = false;
    cto(&r->st.held, S_FXFAST, 0);
    set_v(r, r->st.v.value);
    if (r->changed) r->changed(r->cur ? *r->cur : 0, r->st.v.value, true, r->ctx);
    return true;
}

bool fig_ring_moving_box(const fig_ring_t *r, int box[4])
{
    const fig_xf_t *f = &r->st.f;
    bool on = false, mv = r->st.drag || fig_spring_moving(&r->st.v);
    float b = WD / 2 + 8;
    if (mv) {
        cbox_union(box, &on, FIG_X(f, r->st.ex - b), FIG_Y(f, r->st.ey - b), FIG_X(f, r->st.ex + b), FIG_Y(f, r->st.ey + b));
        // the start's round end changes only near 0 and 1 (the piece's end meets it): elsewhere its box would widen the
        // one box sent to most of the ring
        float v = r->st.v.value;
        if (v < 0.12f || v > 0.88f) cbox_union(box, &on, FIG_X(f, CC - b), FIG_Y(f, CC - MID - b), FIG_X(f, CC + b), FIG_Y(f, CC - MID + b));
    }
    if (r->st.tchg || fig_spring_moving(&r->st.pc) || fig_spring_moving(&r->st.press))
        cbox_union(box, &on, FIG_X(f, CC - RI), FIG_Y(f, CC - RI), FIG_X(f, CC + RI), FIG_Y(f, CC + RI));
    if (fig_spring_moving(&r->st.pc) || (mv && !r->st.drag) || (mv && r->st.wide) || r->st.full != (r->st.v.value >= 0.999f))
        cbox_union(box, &on, FIG_X(f, CC - RO - 4), FIG_Y(f, CC - RO - 4), FIG_X(f, CC + RO + 4), FIG_Y(f, CC + RO + 4));
    return on;
}
