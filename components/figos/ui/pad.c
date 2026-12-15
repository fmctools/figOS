// The cross pad (fig_circular.h): two clean lines and one solid dot on a field.
#include "circ.h"

#define RAD(p) ((p)->r > 0 ? (p)->r : 182.0f)
#define DOT 19.0f
#define INSET 16.0f
#define LW 2.0f
#define MAXR(p) (RAD(p) - DOT - 12)

void fig_pad_init(fig_pad_t *p)
{
    fig_spring_init(&p->st.px, p->x ? *p->x : 0, S_DEF, 0.0005f);
    fig_spring_init(&p->st.py, p->y ? *p->y : 0, S_DEF, 0.0005f);
    fig_spring_init(&p->st.held, 0, S_FXFAST, 0.005f);
    fig_spring_init(&p->st.la, 0, S_DEF, 0.01f);
    fig_spring_init(&p->st.lv, 1, S_FX, 0.005f);
    p->st.snap = 0; p->st.drag = false; p->st.f = FIG_XF_ID;
}

void fig_pad_step(fig_pad_t *p, float dt)
{
    fig_spring_step(&p->st.px, dt); fig_spring_step(&p->st.py, dt); fig_spring_step(&p->st.held, dt);
    fig_spring_step(&p->st.la, dt); fig_spring_step(&p->st.lv, dt);
}

static void pos(const fig_pad_t *p, float *x, float *y) { *x = CC + p->st.px.value * MAXR(p); *y = CC + p->st.py.value * MAXR(p); }

void fig_pad_draw(const fig_xf_t *f, float a, fig_pad_t *p)
{
    p->st.f = *f;
    const fig_field_t *P = circ_pal(p->field);
    float R = RAD(p), L = R - INSET, k = f->k;
    fig_circle(f, CC, CC, R, P->disc, a);
    float la = p->st.la.value * D2R, cs = cosf(la), sn = sinf(la);
    // two 2 px lines that stop short of its edge (a stroke with butt ends: a thin quad)
    float h[8] = { FIG_X(f, CC - L * cs + sn), FIG_Y(f, CC - L * sn - cs), FIG_X(f, CC + L * cs + sn), FIG_Y(f, CC + L * sn - cs),
                   FIG_X(f, CC + L * cs - sn), FIG_Y(f, CC + L * sn + cs), FIG_X(f, CC - L * cs - sn), FIG_Y(f, CC - L * sn + cs) };
    fig_gfx_fill_poly(h, 4, P->vivid, a);
    float lv = p->st.lv.value;
    if (lv > 0.004f) fig_rrect(f, CC - LW / 2, CC - L, LW, 2 * L, 0, P->vivid, a * lv);
    float x, y;
    pos(p, &x, &y);
    fig_circle(f, x, y, DOT * (1 + 0.18f * p->st.held.value), P->vivid, a);
    (void)k;
    // as cross pad: the top and bottom words level, the side words turned along the sides
    float r = R + 22;
    if (p->labels[0]) circ_text(R_BS, p->labels[0], f, CC, CC - r, 1, 1, P->onSurfaceVariant, a);
    if (p->labels[2]) circ_text(R_BS, p->labels[2], f, CC, CC + r, 1, 1, P->onSurfaceVariant, a);
    for (int q = 0; q < 2; q++) {
        const char *s = p->labels[q ? 3 : 1];
        if (!s) continue;
        fig_curved_style_t st = { .font = R_BS->font, .px = R_BS->size * f->k, .side = FIG_CURVED_TOP, .cx = FIG_X(f, CC), .cy = FIG_Y(f, CC),
                                  .angle = q ? 180 : 0, .spacing = R_BS->tracking };
        float cap = fig_text_cap_height(R_BS);
        // fig_curved_draw puts the glyphs' tops at radius: the caps centred on r
        st.radius = (r - cap / 2) * f->k + fig_curved_ascent(&st);
        fig_curved_draw(&st, s, P->onSurfaceVariant, a);
    }
}

bool fig_pad_claim(const fig_pad_t *p, float x, float y) { return p->mode != FIG_XYPAD_DRIVEN && cdist(x, y) < RAD(p) + 8; }

void fig_pad_press(fig_pad_t *p, float x, float y, bool down)
{
    if (down) { p->st.x0 = x; p->st.y0 = y; }
    if (p->mode != FIG_XYPAD_DRIVEN && !p->st.drag) cto(&p->st.held, S_FXFAST, down && fig_pad_claim(p, x, y) ? 1 : 0);
}

static void unit(float *a, float *b) { float l = hypotf(*a, *b); if (l > 1) { *a /= l; *b /= l; } }

static void out(fig_pad_t *p, float a, float b) { if (p->x) *p->x = a; if (p->y) *p->y = b; if (p->changed) p->changed(a, b, p->ctx); }

bool fig_pad_tap(fig_pad_t *p, float x, float y)
{
    if (!fig_pad_claim(p, x, y)) return false;
    float a = (x - CC) / MAXR(p), b = (y - CC) / MAXR(p);
    unit(&a, &b);
    cto(&p->st.px, S_DEF, a); cto(&p->st.py, S_DEF, b);
    circ_click();
    cto(&p->st.held, S_FXFAST, 0);
    out(p, a, b);
    return true;
}

bool fig_pad_drag(fig_pad_t *p, int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN) {
        if (!fig_pad_claim(p, p->st.x0, p->st.y0)) return false;
        p->st.drag = true; p->st.gx = p->st.px.value; p->st.gy = p->st.py.value;
        cto(&p->st.held, S_FXFAST, 1);
    }
    if (!p->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        float a = p->st.gx + dx / MAXR(p), b = p->st.gy + dy / MAXR(p);
        unit(&a, &b);
        if (p->magnet) {                                 // near an axis it snaps, with a click
            float m = 9 / MAXR(p);
            int k = (fabsf(a) < m ? 1 : 0) | (fabsf(b) < m ? 2 : 0);
            if (fabsf(a) < m) a = 0;
            if (fabsf(b) < m) b = 0;
            if (k != p->st.snap) { if (k) circ_click(); p->st.snap = k; }
        }
        csnap(&p->st.px, S_FXFAST, a); csnap(&p->st.py, S_FXFAST, b);
        out(p, a, b);
        return true;
    }
    p->st.drag = false;
    cto(&p->st.held, S_FXFAST, 0);
    if (p->mode == FIG_XYPAD_RETURNS) { cto(&p->st.px, S_FAST, 0); cto(&p->st.py, S_FAST, 0); out(p, 0, 0); }
    return true;
}

bool fig_pad_moving_box(const fig_pad_t *p, int box[4])
{
    const fig_xf_t *f = &p->st.f;
    bool on = false;
    if (p->st.drag || fig_spring_moving(&p->st.px) || fig_spring_moving(&p->st.py) || fig_spring_moving(&p->st.held)) {
        float x, y, r = DOT * 1.2f + 6;
        pos(p, &x, &y);
        cbox_union(box, &on, FIG_X(f, x - r), FIG_Y(f, y - r), FIG_X(f, x + r), FIG_Y(f, y + r));
    }
    if (fig_spring_moving(&p->st.la) || fig_spring_moving(&p->st.lv)) {
        float R = RAD(p);
        cbox_union(box, &on, FIG_X(f, CC - R), FIG_Y(f, CC - R), FIG_X(f, CC + R), FIG_Y(f, CC + R));
    }
    return on;
}

void fig_pad_drive(fig_pad_t *p, float x, float y, float ang, float vline)
{
    if (fabsf(p->st.px.target - x) > 1e-5f) cto(&p->st.px, S_DEF, x);
    if (fabsf(p->st.py.target - y) > 1e-5f) cto(&p->st.py, S_DEF, y);
    if (fabsf(p->st.la.target - ang) > 1e-4f) cto(&p->st.la, S_DEF, ang);
    if (fabsf(p->st.lv.target - vline) > 1e-4f) cto(&p->st.lv, S_FX, vline);
}
