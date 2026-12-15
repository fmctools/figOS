// The mode dial (fig_circular.h; no ticks).
#include "circ.h"

#define R 150.0f
#define PITCH 28.0f
#define WIN 62.0f

void fig_mode_dial_init(fig_mode_dial_t *m)
{
    int v = m->value ? *m->value : 0;
    fig_spring_init(&m->st.rot, (float)v, S_DEF, 0.001f);
    m->st.lastK = v; m->st.drag = false; m->st.tchg = 2; m->st.centre[0] = 0; m->st.f = FIG_XF_ID;
}

static float lw(const fig_mode_item_t *it) { return fig_text_width(R_LM, it->label) + 40; }
static int sel(const fig_mode_dial_t *m) { int k = (int)roundf(m->st.rot.value); return k < 0 ? 0 : k >= m->n ? m->n - 1 : k; }

// an item's angle: the chosen one opens into a capsule, so its neighbours make room for its width
static float item_ang(const fig_mode_dial_t *m, int i)
{
    float rv = m->st.rot.value, d = i - rv, k = cclamp01(1 - fabsf(roundf(rv) - rv) * 2.2f);
    float extra = fmaxf(0, lw(&m->items[sel(m)]) - 60) * k;
    float s = d < 0 ? -1.0f : d > 0 ? 1.0f : 0.0f;
    return d * PITCH + s * fminf(1, fabsf(d)) * (extra / 2) / R / D2R;
}

static void detent(fig_mode_dial_t *m) { int k = (int)roundf(m->st.rot.value); if (k != m->st.lastK) { circ_click(); m->st.lastK = k; } }

/// The knob: one detent, one mode (turning only chooses, as a turn of the dial by hand).
static bool mode_turn(void *ctl, int d)
{
    fig_mode_dial_t *m = ctl;
    if (m->st.drag || !d || m->n < 1) return false;
    d = fig_rotary_for(d, m->n);                         // (its modes: a click a mode)
    int k = (int)roundf(m->st.rot.target), t = k + d;
    if (t < 0) t = 0;
    if (t >= m->n) t = m->n - 1;
    { extern void fig__rotary_place(float v); fig__rotary_place(m->n > 1 ? (float)t / (m->n - 1) : 0); }   // a place: a point on the gauge
    if (t == k) return false;
    cto(&m->st.rot, S_DEF, (float)t);
    circ_click();
    if (m->value) *m->value = t;
    if (m->changed) m->changed(t, m->ctx);
    return true;
}

void fig_mode_dial_step(fig_mode_dial_t *m, float dt)
{
    fig_rotary_offer(m, mode_turn);
    if (!m->st.drag && m->value && *m->value != (int)roundf(m->st.rot.target) && !fig_spring_moving(&m->st.rot))
        cto(&m->st.rot, S_DEF, (float)*m->value);
    bool mv = fig_spring_step(&m->st.rot, dt);
    if (!m->st.drag && mv) detent(m);
    circ_lit(m, m->n > 1 ? cclamp01(m->st.rot.value / (m->n - 1)) : 0, false, m->st.drag || mv);
    char c[96];
    snprintf(c, sizeof c, "%d", (int)roundf(m->st.rot.value));
    if (strcmp(c, m->st.centre)) { strcpy(m->st.centre, c); m->st.tchg = 2; } else if (m->st.tchg) m->st.tchg--;
}

void fig_mode_dial_draw(const fig_xf_t *f, float a, fig_mode_dial_t *m)
{
    m->st.f = *f;
    const fig_theme_t *th = fig_theme();
    float rv = m->st.rot.value;
    for (int i = 0; i < m->n; i++) {
        float an = item_ang(m, i), d = fabsf(an);
        if (d > WIN) continue;
        const fig_mode_item_t *it = &m->items[i];
        float al = d < 36 ? 1 : 1 - (d - 36) / (WIN - 36), k = cclamp01(1 - fabsf(i - rv) * 2.2f), x, y;
        cpolar(an, R, CC, CC, &x, &y);
        float w = clerp(60, fmaxf(60, lw(it)), csmooth(0, 1, k));
        fig_rrect(f, x - w / 2, y - 30, w, 60, 30, cmix(th->toneKnobHi, th->primary, k), a * al);
        fig_color_t ink = cmix(th->onSurface, th->onPrimary, k);
        if (k < 0.5f) {
            if (it->icon > 0) fig_icon(f, it->icon, x, y, 30, ink, a * al * (1 - k * 2));
            else circ_text(R_LM, it->label, f, x, y, 1, 1, ink, a * al * (1 - k * 2));
        } else circ_text(R_LM, it->label, f, x, y, 1, 1, ink, a * (k - 0.5f) * 2);
    }
    const fig_mode_item_t *s = &m->items[sel(m)];
    circ_text(R_TM, s->label, f, CC, CC + 2, 1, 1, th->onSurface, a);
    if (s->desc) circ_text(R_BS, s->desc, f, CC, CC + 42, 1, 1, th->onSurfaceVariant, a);
}

bool fig_mode_dial_claim(const fig_mode_dial_t *m, float x, float y)
{
    float d = cdist(x, y);
    return d >= 104 && d <= 200 && !fig_edge_button_hit(FIG_EDGE_ACTION_H, x, y);
}

void fig_mode_dial_press(fig_mode_dial_t *m, float x, float y, bool down)
{
    if (!down) return;
    m->st.x0 = x; m->st.y0 = y;
    if (fig_mode_dial_claim(m, x, y)) fig_rotary_focus(m);
}

bool fig_mode_dial_tap(fig_mode_dial_t *m, float x, float y)
{
    for (int i = 0; i < m->n; i++) {
        float an = item_ang(m, i), ix, iy;
        if (fabsf(an) > WIN) continue;
        cpolar(an, R, CC, CC, &ix, &iy);
        if (hypotf(x - ix, y - iy) < 48) {
            if (i != (int)roundf(m->st.rot.target)) circ_touch(m);
            cto(&m->st.rot, S_DEF, (float)i);
            circ_click();
            if (m->value) *m->value = i;
            if (m->changed) m->changed(i, m->ctx);
            return true;
        }
    }
    return false;
}

bool fig_mode_dial_drag(fig_mode_dial_t *m, int phase, int axis, float dx, float dy, float v)
{
    float x = m->st.x0 + dx, y = m->st.y0 + dy;
    if (phase == FIG_DRAG_BEGIN) {
        if (!fig_mode_dial_claim(m, m->st.x0, m->st.y0)) return false;
        m->st.drag = true; m->st.last = cang(m->st.x0, m->st.y0); m->st.acc = 0; m->st.r0 = m->st.rot.value; m->st.vel = 0;
        circ_touch(m);
        m->st.t = fig_now();
    }
    if (!m->st.drag) return false;
    if (phase != FIG_DRAG_END) {
        double now = fig_now();
        float f = cang(x, y), d = cwrap180(f - m->st.last), dt = (float)(now - m->st.t);
        if (dt < 1 / 240.0f) dt = 1 / 240.0f;
        m->st.t = now; m->st.last = f; m->st.acc += d;
        m->st.vel = clerp(m->st.vel, d / dt, 0.4f);
        float r = m->st.r0 - m->st.acc / PITCH, hi = m->n - 1;
        if (r < 0) r = -sqrtf(-r) * 0.4f;
        if (r > hi) r = hi + sqrtf(r - hi) * 0.4f;
        csnap(&m->st.rot, S_FXFAST, r);
        detent(m);
        return true;
    }
    m->st.drag = false;
    float t = cclamp(roundf(m->st.rot.value - cclamp(m->st.vel * 0.12f, -120, 120) / PITCH), 0, m->n - 1);
    cto(&m->st.rot, S_DEF, t);
    if (m->value) *m->value = (int)t;
    if (m->changed) m->changed((int)t, m->ctx);
    return true;
}

bool fig_mode_dial_moving_box(const fig_mode_dial_t *m, int box[4])
{
    const fig_xf_t *f = &m->st.f;
    bool on = false;
    if (m->st.drag || fig_spring_moving(&m->st.rot)) {
        for (int i = 0; i < m->n; i++) {
            float an = item_ang(m, i), x, y;
            if (fabsf(an) > WIN + PITCH) continue;
            cpolar(cclamp(an, -WIN - 6, WIN + 6), R, CC, CC, &x, &y);
            float w = fabsf(i - m->st.rot.value) < 1.2f ? lw(&m->items[i]) / 2 + 2 : 32;
            cbox_union(box, &on, FIG_X(f, x - w), FIG_Y(f, y - 32), FIG_X(f, x + w), FIG_Y(f, y + 32));
        }
    }
    if (m->st.tchg) cbox_union(box, &on, FIG_X(f, CC - 190), FIG_Y(f, CC - 24), FIG_X(f, CC + 190), FIG_Y(f, CC + 66));
    return on;
}
