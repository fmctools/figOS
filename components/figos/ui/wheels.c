// The twin wheels (fig_circular.h).
#include "circ.h"
#include "gfx.h"
#include "esp_heap_caps.h"

#define RHO 272.0f                  // each wheel's rows on this circle
#define DX 340.0f                   // its centre this far off the middle (x −107 and 573: off the glass)
#define PITCH 15.0f                 // degrees between rows (70 px at the middle)
#define ROW 70.0f
#define NK 0.95f                    // numeralMedium × 0.95 inside the box
#define FW 256.0f                   // the box: tight round the pair, short
#define FH 80.0f
#define FR 20.0f
#define FIT_W 100.0f                // a row's widest inside the box (its half, with room to the middle and the outline)
#define TOPF(w) ((w)->top_fade > 0 ? (w)->top_fade : 70.0f)
#define BOTF(w) ((w)->bottom_fade > 0 ? (w)->bottom_fade : 366.0f)

static void row_xy(int side, float th, float *x, float *y)
{
    float sg = side ? 1.0f : -1.0f, cx = CC + sg * DX;
    *x = cx - sg * RHO * cosf(th * D2R);
    *y = CC + RHO * sinf(th * D2R);                 // the next value below the current one (values increase downward)
}

void fig_wheels_init(fig_wheels_t *w)
{
    for (int s = 0; s < 2; s++) {
        fig_wheel_t *h = &w->w[s];
        float v = h->value ? (float)*h->value : 0;
        fig_spring_init(&h->st.i, v, S_DEF, 0.001f);
        fig_spring_init(&h->st.held, 0, S_FXFAST, 0.005f);
        h->st.last = (int)v; h->st.mv = false;
    }
    w->st.drag = false; w->st.side = -1; w->st.focus = 0; w->st.hl = false; w->st.hlchg = 0; w->st.f = FIG_XF_ID;
}

static int idx_of(const fig_wheel_t *h, float i)
{
    int k = (int)roundf(i);
    if (h->cyclic) { k %= h->n; if (k < 0) k += h->n; return k; }
    return k < 0 ? 0 : k >= h->n ? h->n - 1 : k;
}

static void follow(fig_wheels_t *w, int side, bool settle)
{
    if (!w->link) return;
    fig_wheel_t *src = &w->w[side], *dst = &w->w[1 - side];
    float t = w->link(side, settle ? src->st.i.target : src->st.i.value, w->ctx);
    if (settle) t = roundf(t);                      // at rest each wheel sits on a row (the exact value is the app's to say)
    if (!dst->cyclic) t = cclamp(t, 0, dst->n - 1);
    if (!isnan(t)) cto(&dst->st.i, S_FAST, t);
}

/// The knob: one detent, one value on the wheel touched last (the left one first); a linked wheel follows.
static bool wheels_turn(void *ctl, int d)
{
    fig_wheels_t *w = ctl;
    if (w->st.drag || !d) return false;
    int side = w->st.focus == 1 ? 1 : 0;
    fig_wheel_t *h = &w->w[side];
    if (h->n < 1) return false;
    float cur = roundf(h->st.i.target), k = cur + d;
    if (!h->cyclic) k = cclamp(k, 0, h->n - 1);
    circ_ring_turn(w);
    if (k == cur) return false;
    cto(&h->st.i, S_DEF, k);
    if (h->value) *h->value = idx_of(h, k);
    follow(w, side, true);
    circ_click();
    if (w->changed) w->changed(w->ctx);
    return true;
}

void fig_wheels_step(fig_wheels_t *w, float dt)
{
    fig_rotary_offer(w, wheels_turn);
    if (w->link && w->st.drag) follow(w, w->st.side, false);
    for (int s = 0; s < 2; s++) {
        fig_wheel_t *h = &w->w[s];
        if (!(w->st.drag && w->st.side == s) && h->value && fig_spring_moving(&h->st.i) == false && idx_of(h, h->st.i.target) != *h->value)
            cto(&h->st.i, S_DEF, (float)*h->value);
        fig_spring_step(&h->st.i, dt);
        fig_spring_step(&h->st.held, dt);
        int k = (int)roundf(h->st.i.value);
        if (k != h->st.last) { circ_click(); h->st.last = k; }
        h->st.mv = fig_spring_moving(&h->st.i) || (w->st.drag && w->st.side == s);
        if (h->value && !h->st.mv) *h->value = idx_of(h, h->st.i.target);
    }
    if (w->st.drag != w->st.hl) { w->st.hl = w->st.drag; w->st.hlchg = 2; } else if (w->st.hlchg) w->st.hlchg--;
    {                                                // the lights: a point on the turning wheel's own side, moving down
        int s = w->st.drag ? w->st.side : w->st.focus == 1 ? 1 : 0;   //  it as the values rise (11 to 7 o'clock on the
        fig_wheel_t *h = &w->w[s];                                     //  left, 1 to 5 on the right)
        float i = h->cyclic ? cmod(h->st.i.value, (float)h->n) : h->st.i.value;
        float f = h->cyclic ? i / h->n : h->n > 1 ? cclamp01(i / (h->n - 1)) : 0;
        circ_ring(w, s ? 30 + f * 120 : 330 - f * 120, 0, 0.85f, 0, 0, circ_pal(w->field)->primary, h->st.mv);
    }
}

// the rows' styles, by size in % of numeralMedium's (crisp glyphs at that size; the glyph cache keeps them)
static const fig_text_style_t *row_style(int q)
{
    static fig_text_style_t *st;            // 0…120 %
    static bool *made;
    if (q < 1 || q > 120) return NULL;
    if (!st) { st = heap_caps_calloc(121, sizeof *st, MALLOC_CAP_SPIRAM); made = heap_caps_calloc(121, sizeof *made, MALLOC_CAP_SPIRAM); }
    if (!st || !made) return NULL;
    if (!made[q]) { st[q] = fig_text_scaled(R_NM, q / 100.0f); made[q] = true; }
    return &st[q];
}

static void rrect_outline(const fig_xf_t *f, float x, float y, float W, float H, float r, float lw, fig_color_t c, float a)
{
    float pts[2 * 41]; int n = 0;
    const float cx[4] = { x + W - r, x + W - r, x + r, x + r }, cy[4] = { y + r, y + H - r, y + H - r, y + r };
    for (int q = 0; q < 4; q++)
        for (int i = 0; i <= 9; i++) {
            float t = (-90 + q * 90 + i * 10) * D2R;
            pts[2 * n] = FIG_X(f, cx[q] + r * cosf(t)); pts[2 * n + 1] = FIG_Y(f, cy[q] + r * sinf(t)); n++;
        }
    pts[2 * n] = pts[0]; pts[2 * n + 1] = pts[1]; n++;
    fig_gfx_polyline(pts, n, lw * f->k, c, a);
}

// A wheel as the glass shows it: its disc (r RHO + 44, centred off the glass) cut by the glass's own circle, so the
// wheel ends where the page ends. Drawn as that lens, not as the whole disc: a page sliding in (the Clock's Alarm) moves as
// one piece, its wheels never reaching over the page beside it.
typedef struct { float gx, gy, gr, wx, wr; } lens_t;
static bool lens_rows(void *ctx, float y, float *x0, float *x1)
{
    const lens_t *l = ctx;
    float dy = y - l->gy, g2 = l->gr * l->gr - dy * dy, w2 = l->wr * l->wr - dy * dy;
    if (g2 <= 0 || w2 <= 0) return false;
    float g = sqrtf(g2), w = sqrtf(w2);
    *x0 = fmaxf(l->gx - g, l->wx - w); *x1 = fminf(l->gx + g, l->wx + w);
    return *x1 > *x0;
}
// Filled by rows (each the two circles' spans intersected: exact, and plain fills inside), not as a polygon: the polygon
// fill cost 85 ms a frame for the two on the CMF Watch Pro 2 (2026-12-21)
static void wheel_shape(const fig_xf_t *f, int side, fig_color_t c, float a)
{
    const float R = RHO + 44, G = CC - 1, sg = side ? 1.0f : -1.0f;
    lens_t l = { FIG_X(f, CC), FIG_Y(f, CC), G * f->k, FIG_X(f, CC + sg * DX), R * f->k };
    const float h[] = { l.gx, l.gy, l.gr, l.wx, l.wr, c.r, c.g, c.b, a };
    gfx_op(gfx_px(fmaxf(l.gx - l.gr, l.wx - l.wr)), gfx_px(l.gy - l.gr), gfx_px(fminf(l.gx + l.gr, l.wx + l.wr)), gfx_px(l.gy + l.gr));
    gfx_hash_f(152, h, sizeof h / sizeof h[0]);
    if (gfx_op_skip()) return;
    shape_fill_rows(l.gy - l.gr - 1, l.gy + l.gr + 1, lens_rows, &l, c, a);
}

// pass: 0 inside the box, 1 above it, 2 below it (each clipped to its window: a row wholly in another is skipped)
static void rows(const fig_xf_t *f, float a, fig_wheels_t *w, const fig_field_t *P, int pass)
{
    char s[16];
    bool inside = pass == 0;
    int cx0, cy0, cx1, cy1;
    bool clip = gfx_frame_clip_get(&cx0, &cy0, &cx1, &cy1);
    for (int side = 0; side < 2; side++) {
        fig_wheel_t *h = &w->w[side];
        // a wheel wholly outside what this frame redraws (the other one turns): nothing of it to draw
        if (clip && (side ? FIG_X(f, CC + 10) >= cx1 : FIG_X(f, CC - 10) <= cx0)) continue;
        float iv = h->st.i.value;
        for (int k = (int)floorf(iv) - 6; k <= (int)ceilf(iv) + 6; k++) {
            if (!h->cyclic && (k < 0 || k >= h->n)) continue;
            float th = (k - iv) * PITCH;
            if (fabsf(th) > 80) continue;
            float x, y;
            row_xy(side, th, &x, &y);
            if (inside && fabsf(y - CC) > FH / 2 + 50) continue;
            if (pass == 1 && y > CC - FH / 2 + 40) continue;
            if (pass == 2 && y < CC + FH / 2 - 40) continue;
            float g = expf(-(th / 10) * (th / 10));
            float sc = inside ? 1 : fminf(0.58f, 0.42f + 0.58f * g);
            float al = inside ? 1 : cclamp01(1.15f - fabsf(th) / 56) * csmooth(TOPF(w), TOPF(w) + 30, y) * (1 - csmooth(BOTF(w), BOTF(w) + 30, y));
            if (al <= 0.01f) continue;
            fig_color_t col = inside ? P->onSurface : cmix(P->onSurfaceVariant, P->onSurface, expf(-(th / 6) * (th / 6)));
            int kk = h->cyclic ? ((k % h->n) + h->n) % h->n : k;
            if (w->label) w->label(side, kk, s, sizeof s, w->ctx); else snprintf(s, sizeof s, "%02d", kk);
            float w = fig_text_width(R_NM, s) * NK, fit = w > FIT_W ? FIT_W / w : 1;   // a long row (3 digits) fits its half
            // set crisp from a style at the row's size, in 1 % steps (cached), not scaled bilinearly every frame: the
            // wheels' rows are most of what a turn redraws
            float k = sc * NK * fit * f->k;
            int q = (int)roundf(k * 100);
            const fig_text_style_t *st = row_style(q);
            if (st) { fig_xf_t g = { 1, f->tx, f->ty }; circ_text(st, s, &g, CC + (x - CC) * f->k, CC + (y - CC) * f->k, 1, 1, col, a * al); }
            else circ_text(R_NM, s, f, x, y, sc * NK * fit, 1, col, a * al);
        }
    }
}

void fig_wheels_draw(const fig_xf_t *f, float a, fig_wheels_t *w)
{
    w->st.f = *f;
    const fig_field_t *P = circ_pal(w->field);
    for (int s = 0; s < 2; s++) wheel_shape(f, s, P->surfaceContainerLow, a);
    // the box: as the twin wheels design's, the page's own colour cut through both wheels. It is a lens: inside it the rows are drawn at
    // the chosen size, outside at the wheel's, each cut by its edge, so a digit crossing it is cut, never doubled
    fig_rrect(f, CC - FW / 2, CC - FH / 2, FW, FH, FR, P->boxFill, a);
    // the three windows on the panel's rows (gfx.h), so they meet exactly at the box's edges
    int y0, y1;
    gfx__cov_clip_px(&y0, &y1);
    int bt = (int)roundf(gfx_px(FIG_Y(f, CC - FH / 2))), bb = (int)roundf(gfx_px(FIG_Y(f, CC + FH / 2)));
    if (y0 < bt) { gfx__cov_clip_set_px(y0, bt < y1 ? bt : y1); rows(f, a, w, P, 1); }
    if (y1 > bb) { gfx__cov_clip_set_px(bb > y0 ? bb : y0, y1); rows(f, a, w, P, 2); }
    int i0 = bt > y0 ? bt : y0, i1 = bb < y1 ? bb : y1;
    if (i1 > i0) { gfx__cov_clip_set_px(i0, i1); rows(f, a, w, P, 0); }
    gfx__cov_clip_set_px(y0, y1);
    rrect_outline(f, CC - FW / 2, CC - FH / 2, FW, FH, FR, 2, P->outlineVariant, a * (w->st.drag ? 0.5f : 1));
}

static bool hit(float x, float y) { return cdist(x, y) < 214 && y > 70; }

void fig_wheels_press(fig_wheels_t *w, float x, float y, bool down)
{
    if (!down) return;
    w->st.x0 = x; w->st.py0 = y;
    if (hit(x, y) && !w->st.drag) { w->st.focus = x < CC ? 0 : 1; fig_rotary_focus(w); }
}

bool fig_wheels_tap(fig_wheels_t *w, float x, float y)
{
    if (!hit(x, y)) return false;
    int side = x < CC ? 0 : 1;
    fig_wheel_t *h = &w->w[side];
    w->st.focus = side;
    circ_touch(w);
    float th = asinf(cclamp((y - CC) / RHO, -1, 1)) / D2R;    // a row below is a larger value
    float k = roundf(h->st.i.target + th / PITCH);
    if (!h->cyclic) k = cclamp(k, 0, h->n - 1);
    cto(&h->st.i, S_DEF, k);
    if (h->value) *h->value = idx_of(h, k);
    follow(w, side, true);
    circ_click();
    if (w->changed) w->changed(w->ctx);
    return true;
}

bool fig_wheels_drag(fig_wheels_t *w, int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN) {
        if (axis != 1 || !hit(w->st.x0, w->st.py0)) return false;
        w->st.side = w->st.x0 < CC ? 0 : 1; w->st.drag = true; w->st.focus = w->st.side;
        circ_touch(w);
        w->st.i0 = w->w[w->st.side].st.i.value;
        cto(&w->w[w->st.side].st.held, S_FXFAST, 1);
    }
    if (!w->st.drag) return false;
    fig_wheel_t *h = &w->w[w->st.side];
    if (phase != FIG_DRAG_END) {
        float i = w->st.i0 - dy / ROW;              // the rows follow the finger: up brings the larger values in from below
        if (!h->cyclic) i = cclamp(i, -0.4f, h->n - 0.6f);
        csnap(&h->st.i, S_FXFAST, i);
        follow(w, w->st.side, false);
        return true;
    }
    int side = w->st.side;
    w->st.drag = false;
    cto(&h->st.held, S_FXFAST, 0);
    float d = fabsf(v) > 150 ? circ_fling(v) * (v < 0 ? 1 : -1) / ROW : 0;   // a flick up: larger values
    float t = roundf(h->st.i.value + cclamp(d, -40, 40));
    if (!h->cyclic) t = cclamp(t, 0, h->n - 1);
    cto(&h->st.i, fabsf(d) > 3 ? S_SLOW : S_DEF, t);
    h->st.i.velocity = cclamp(-v / ROW, -30, 30); h->st.i.resting = false;
    if (h->value) *h->value = idx_of(h, t);
    follow(w, side, true);
    if (w->changed) w->changed(w->ctx);
    return true;
}

bool fig_wheels_moving_box(const fig_wheels_t *w, int box[4])
{
    const fig_xf_t *f = &w->st.f;
    bool on = false;
    // (the rows reach past the fades: the faint row above the top fade starts near y 50 of the 466 layout)
    if (w->w[0].st.mv) cbox_union(box, &on, FIG_X(f, 30), FIG_Y(f, 30), FIG_X(f, CC - 10), FIG_Y(f, 436));
    if (w->w[1].st.mv) cbox_union(box, &on, FIG_X(f, CC + 10), FIG_Y(f, 30), FIG_X(f, 436), FIG_Y(f, 436));
    if (w->st.hlchg) cbox_union(box, &on, FIG_X(f, CC - FW / 2 - 2), FIG_Y(f, CC - FH / 2 - 2), FIG_X(f, CC + FW / 2 + 2), FIG_Y(f, CC + FH / 2 + 2));
    return on;
}

float fig_wheels_pos(const fig_wheels_t *w, int side) { return w->w[side].st.i.value; }
int fig_wheels_dragging(const fig_wheels_t *w) { return w->st.drag ? w->st.side : -1; }
