#include "fig_os.h"
#include "widgets.h"
#include "fig_clock.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "curved_text.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "icons.h"
#include "shapes.h"
#include "fig_theme.h"
#include "sem.h"

#define C 233.0f
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

void fig_layer(const fig_text_layer_t *l, const fig_xf_t *f, float x, float y, fig_color_t c, float a)
{
    if (!l || a <= 0.004f) return;
    FIG_SEM(host_sem_text_layer(l, fabsf(f->k - 1) < 1e-4f ? roundf(FIG_X(f, x)) : FIG_X(f, x), fabsf(f->k - 1) < 1e-4f ? roundf(FIG_Y(f, y)) : FIG_Y(f, y), f->k, a));
    if (fabsf(f->k - 1) < 1e-4f) fig_text_layer_draw(l, FIG_X(f, x), FIG_Y(f, y), c, a);
    else fig_text_layer_draw_scaled(l, FIG_X(f, x), FIG_Y(f, y), f->k, c, a);
}

float fig_text(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float top, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, 0, 1, FIG_TEXT_LEFT);
    if (!l) return 0;
    float w = l->box_w;
    fig_layer(l, f, x, top, c, a);
    return w;
}

float fig_text_c(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float top, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, 0, 1, FIG_TEXT_LEFT);
    if (!l) return 0;
    float w = l->box_w;
    fig_layer(l, f, cx - w / 2, top, c, a);
    return w;
}

const fig_text_style_t *fig_text_fit(const fig_text_style_t *const *roles, int n, const char *s, float w, float h, float pad_x,
                                 float pad_y)
{
    for (int i = 0; i < n; i++)
        if (fig_text_width(roles[i], s) <= w - 2 * pad_x && fig_text_cap_height(roles[i]) <= h - 2 * pad_y) return roles[i];
    return roles[n - 1];
}

void fig_text_mid(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float cy, fig_color_t c, float a)
{
    fig_text_c(st, s, f, cx, cy + fig_text_cap_height(st) / 2 - fig_text_baseline(st), c, a);
}

// ----- the bottom band: a button there is an EdgeButton (AGENTS.md). A pill as wide as a button whose bottom reaches
// the last 50 px of a screen at rest, drawn outside a list's rows, is reported once per screen as an error (so `figos
// check` and the host tests fail on it, and the board's log says which screen; up to 8 screens remembered). Only what a
// screen draws (not dialogs or the notification card) is looked at. -----
bool fig__in_list, fig__in_screen;
int fig__bottom_pills;
static void bottom_band_check(const fig_xf_t *f, float y, float w, float h, float r)
{
    if (!fig__in_screen || fig__in_list || fig_nav_moving() || !fig_nav_depth()) return;
    float sw = w * f->k, sh = h * f->k, bottom = FIG_Y(f, y + h);
    if (sw < 200 || sh < 40 || r < 0.45f * h || bottom < FIG_REF_H - 50 || bottom > FIG_REF_H + 40) return;
    static const fig_screen_t *told[8];
    const fig_screen_t *s = fig_nav_current();
    for (int i = 0; i < 8; i++) if (told[i] == s) return;
    told[fig__bottom_pills % 8] = s; fig__bottom_pills++;
    ESP_LOGE("figos", "a pill-style button in the bottom band on \"%s\" (%.0f px wide, bottom at %.0f): a button at the "
             "bottom edge is an EdgeButton (fig_edge_button, a list's footer, or the screen's .edge_action)", s ? s->name : "?", sw, bottom);
}

void fig_rrect(const fig_xf_t *f, float x, float y, float w, float h, float r, fig_color_t c, float a)
{
    bottom_band_check(f, y, w, h, r);
    FIG_SEM(host_sem_ink(FIG_X(f, x), FIG_Y(f, y), FIG_X(f, x + w), FIG_Y(f, y + h), a));
    if (a > 0.004f) fig_gfx_fill_rrect(FIG_X(f, x), FIG_Y(f, y), w * f->k, h * f->k, r * f->k, c, a);
}
void fig_circle(const fig_xf_t *f, float cx, float cy, float r, fig_color_t c, float a)
{
    FIG_SEM(host_sem_ink(FIG_X(f, cx) - r * f->k, FIG_Y(f, cy) - r * f->k, FIG_X(f, cx) + r * f->k, FIG_Y(f, cy) + r * f->k, a));
    if (a > 0.004f) fig_gfx_fill_circle(FIG_X(f, cx), FIG_Y(f, cy), r * f->k, c, a);
}
void fig_icon(const fig_xf_t *f, int id, float cx, float cy, float size, fig_color_t c, float a)
{
    FIG_SEM(host_sem_ink(FIG_X(f, cx) - size * f->k / 2, FIG_Y(f, cy) - size * f->k / 2, FIG_X(f, cx) + size * f->k / 2, FIG_Y(f, cy) + size * f->k / 2, a));
    icon_draw(id, FIG_X(f, cx), FIG_Y(f, cy), size, f->k, c, a);
}
void fig_divider(const fig_xf_t *f, float a, float x, float y, float w)
{
    fig_rrect(f, x, y, w, FIG_STROKE_HAIRLINE, FIG_RADIUS_FULL(FIG_STROKE_HAIRLINE), fig_theme()->outlineVariant, a * 0.6f);
}

void fig_scrim(const fig_xf_t *f, float a, float y_black, float y_clear)
{
    if (a <= 0.004f || y_black == y_clear) return;
    bool top = y_clear > y_black;
    float yb = gfx_px(FIG_Y(f, y_black)), yc = gfx_px(FIG_Y(f, y_clear));   // (panel rows)
    int y0 = top ? 0 : (int)floorf(yc), y1 = top ? (int)ceilf(yc) : FIG_H;
    if (a > 1) a = 1;
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < FIG_H; y++) {
        float t = (y + 0.5f - yb) / (yc - yb);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        int x0, x1;
        shape_round_inset(y, &x0, &x1);
        gfx_scale_row(y, x0, x1, (int)((1 - a * (1 - t * t * (3 - 2 * t))) * 256));
    }
}

void fig_clear_outside_glass(void)
{
    for (int y = 0; y < FIG_H; y++) {
        int x0, x1;
        shape_round_inset(y, &x0, &x1);
        gfx_scale_row(y, 0, x0, 0);
        gfx_scale_row(y, x1, FIG_W, 0);
    }
}

// ----- TimeText -----

static double tt_clock(void) { return esp_timer_get_time() / 1e6; }

void fig_time_text(const fig_xf_t *f, float alpha, const char *leads) { fig_time_text_at(f, alpha, leads, NAN, 0); }

void fig_time_text_at(const fig_xf_t *f, float alpha, const char *leads, float from, float beside)
{
    static char had[48];
    static double leadT0 = -10;
    const fig_theme_t *th = fig_theme();
    if (alpha <= 0.004f) return;
    struct tm tm;
    // no time (no RTC: a power loss, no Wi-Fi since): a state, not a blank (design/os/time-setting.md); beside a top
    // bar's button, where the room is short, the dashes
    bool known = fig__clock_now(&tm), side0 = !isnan(from) && beside > 0.004f;
    char clock_[16];
    if (known) fig__clock_hm(&tm, clock_, sizeof clock_, false);
    else snprintf(clock_, sizeof clock_, "%s", side0 ? "--:--" : "Time not set");
    fig_curved_style_t st = fig_curved_top(&FIG_TYPE_ARC_MEDIUM);
    st.cx = FIG_X(f, C); st.cy = FIG_Y(f, C); st.radius *= f->k; st.px *= f->k;   // (ScrollAway scales it in 0.05 steps)
    float wt = fig_curved_sweep(&st, clock_), wd = fig_curved_sweep(&st, " · ");
    bool side = !isnan(from) && beside > 0.004f;
    if (side) st.max_sweep = fmaxf(wt, -12 - from);               // beside a top button: from there to 12° above 3 o'clock
    // the first alternative that fits 70° (beside a top button: the room it leaves) with the time
    char lead[48] = "";
    for (const char *p = leads; p && *p;) {
        const char *e = strchr(p, '\n');
        int n = e ? (int)(e - p) : (int)strlen(p);
        snprintf(lead, sizeof lead, "%.*s", n, p);
        if (fig_curved_sweep(&st, lead) + wd + wt <= st.max_sweep) break;
        lead[0] = 0;
        p = e ? e + 1 : p + n;
    }
    if (strcmp(lead, had)) { if (lead[0] && !had[0]) leadT0 = tt_clock(); snprintf(had, sizeof had, "%s", lead); }
    float la = (float)clamp01((float)(tt_clock() - leadT0) / 0.25f);
    la = 1 - (1 - la) * (1 - la) * (1 - la);           // (EasingStandard, near enough for a 250 ms fade)
    float wl = lead[0] ? fig_curved_sweep(&st, lead) + wd : 0, total = wl + wt;
    // its left end: centred on 12 o'clock, or (beside a top button) the button's right tip + 12 px; between, as the
    // button fades (beside: 1 … 0)
    float a0 = -90 - total / 2;
    if (side) a0 += (from - a0) * clamp01(beside);
    FIG_SEM(int leadPart = host_sem_part(SEM_PART_CHROME));
    if (lead[0]) {
        float wn = wl - wd;
        fig_curved_style_t sl = st; sl.angle = a0 + wn / 2; sl.max_sweep = 0;
        fig_curved_draw(&sl, lead, th->primary, alpha * la);
        fig_curved_style_t sd = st; sd.angle = a0 + wn + wd / 2; sd.max_sweep = 0;
        fig_curved_draw(&sd, " · ", th->timeText, alpha * la);
    }
    FIG_SEM(host_sem_part(leadPart));
    fig_curved_style_t sc = st; sc.angle = a0 + wl + wt / 2; sc.max_sweep = 0;
    FIG_SEM(host_sem_arc(SEM_BAR, "TimeText", st.cx, st.cy, st.radius - st.px * 1.1f, st.radius + st.px * 0.3f, a0, a0 + total, alpha));
    FIG_SEM(int wasPart = host_sem_part(SEM_PART_CHROME));
    fig_curved_draw(&sc, clock_, known ? th->timeText : th->onSurfaceVariant, alpha);
    FIG_SEM(host_sem_part(wasPart));
}

// ----- Button -----

static float text_w(const fig_button_t *b, float w)
{
    float tw = w - 2 * 28 - (b->draw_avatar ? 72 + 12 : b->icon > 0 ? 52 + 12 : 0);
    if (b->trailing == FIG_TRAIL_CHECK || b->trailing == FIG_TRAIL_RADIO_OFF || b->trailing == FIG_TRAIL_RADIO_ON || b->trailing == FIG_TRAIL_EXPAND) tw -= 40 + 12;
    else if (b->trailing == FIG_TRAIL_SWITCH_OFF || b->trailing == FIG_TRAIL_SWITCH_ON) tw -= 64 + 12;
    return tw;
}

float fig_button_height(const fig_button_t *b, float w)
{
    float tw = text_w(b, w), h = 0;
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, b->label ? b->label : "", tw, 3, FIG_TEXT_LEFT);
    h += l ? l->box_h : 36;
    if (b->sub && b->sub[0]) { const fig_text_layer_t *s = fig_text_layer(&FIG_TYPE_LABEL_SMALL, b->sub, tw, 2, FIG_TEXT_LEFT); h += 2 + (s ? s->box_h : 32); }
    float pad = b->trailing == FIG_TRAIL_SWITCH_OFF || b->trailing == FIG_TRAIL_SWITCH_ON ? 16 : 12;
    return fmaxf(104, h + 2 * pad);
}

void fig_button_draw(const fig_xf_t *f, float a, const fig_button_t *b, float x, float y, float w, float h, float r, float k, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    fig_color_t bg = b->kind == FIG_BTN_FILLED ? th->primary : b->kind == FIG_BTN_TONAL ? th->primaryContainer : th->surfaceContainer;
    fig_color_t on = b->kind == FIG_BTN_FILLED ? th->onPrimary : b->kind == FIG_BTN_TONAL ? th->onPrimaryContainer : th->onSurface;
    FIG_SEM(if (a > 0.5f) host_sem_target(b->label ? b->label : "button", FIG_X(f, x), FIG_Y(f, y), FIG_X(f, x + w * k), FIG_Y(f, y + h * k)));
    if (b->kind != FIG_BTN_PLAIN) fig_rrect(f, x, y, w * k, h * k, r, bg, a);
    if (pressed && b->kind != FIG_BTN_PLAIN) fig_rrect(f, x, y, w * k, h * k, r, on, a * FIG_STATE_PRESSED);
    // the content in the button's own coordinates (w × h), scaled by k from (x, y)
    fig_xf_t ci = { f->k * k, 0, 0 };
    ci.tx = FIG_X(f, x) - C + C * ci.k;          // so that FIG_X(&ci, 0) = FIG_X(f, x)
    ci.ty = FIG_Y(f, y) - C + C * ci.k;
    float cx = 28;
    if (b->draw_avatar) { b->draw_avatar(&ci, a, cx + 36, h / 2, 72, b->ctx); cx += 72 + 12; }
    else if (b->icon > 0) { fig_icon(&ci, b->icon, cx + 26, h / 2, 52, on, a); cx += 52 + 12; }
    float tw = text_w(b, w);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, b->label ? b->label : "", tw, 3, FIG_TEXT_LEFT);
    float lh = l ? l->box_h : 36, sh = 0;
    const fig_text_layer_t *s = NULL;
    if (b->sub && b->sub[0]) { s = fig_text_layer(&FIG_TYPE_LABEL_SMALL, b->sub, tw, 2, FIG_TEXT_LEFT); sh = 2 + (s ? s->box_h : 32); }
    float ty = (h - lh - sh) / 2;
    l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, b->label ? b->label : "", tw, 3, FIG_TEXT_LEFT);
    fig_layer(l, &ci, cx, ty, on, a);
    if (s) {
        s = fig_text_layer(&FIG_TYPE_LABEL_SMALL, b->sub, tw, 2, FIG_TEXT_LEFT);
        bool neutral = b->kind == FIG_BTN_CONTAINER || b->kind == FIG_BTN_PLAIN;
        fig_color_t sc = b->sub_role == 1 ? th->tertiary : b->sub_role == 2 ? th->error : neutral ? th->onSurfaceVariant : on;
        fig_layer(s, &ci, cx, ty + lh + 2, sc, a * (!neutral && !b->sub_role ? 0.8f : 1));
    }
    if (b->trailing == FIG_TRAIL_CHECK) fig_icon(&ci, FIG_ICON_CHECK, w - 28 - 20, h / 2, 40, on, a);
    else if (b->trailing == FIG_TRAIL_EXPAND) fig_icon(&ci, FIG_ICON_EXPAND_MORE, w - 28 - 20, h / 2, 40, b->kind == FIG_BTN_CONTAINER ? th->onSurfaceVariant : on, a);
    else if (b->trailing == FIG_TRAIL_SWITCH_OFF || b->trailing == FIG_TRAIL_SWITCH_ON) fig_switch(&ci, a, w - 28 - 64, h / 2 - 24, b->trailing == FIG_TRAIL_SWITCH_ON);
    else if (b->trailing == FIG_TRAIL_RADIO_OFF || b->trailing == FIG_TRAIL_RADIO_ON) {   // Wear's RadioButton: ring and dot
        bool sel = b->trailing == FIG_TRAIL_RADIO_ON;
        fig_color_t rc = sel ? th->primary : th->onSurfaceVariant;
        float rx = w - 28 - 20, k = ci.k;
        fig_gfx_arc(FIG_X(&ci, rx), FIG_Y(&ci, h / 2), 13 * k, 3.5f * k, 0, 6.2831853f, rc, a);
        if (sel) fig_circle(&ci, rx, h / 2, 7, th->primary, a);
    }
}

// ----- headers -----

void fig_list_header(const fig_xf_t *f, float a, const char *s, float cx, float top)
{
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, s, f, cx, top, fig_theme()->onBackground, a);
}
void fig_list_subheader(const fig_xf_t *f, float a, const char *s, float x, float top)
{
    fig_text(&FIG_TYPE_TITLE_SMALL, s, f, x, top, fig_theme()->onSurface, a);
}

// ----- indicators -----

void fig_scroll_indicator(const fig_xf_t *f, float a, float pos, float size)
{
    if (a <= 0.004f) return;
    const fig_theme_t *th = fig_theme();
    const float r = (C - 4 - 6) * f->k, span = 100.0f / (C - 10), gap = 18.0f / (C - 10), len = span * size;
    float a0 = -span / 2 + (span - len) * pos, cx = FIG_X(f, C), cy = FIG_Y(f, C), w = 12 * f->k;
    if (a0 - gap > -span / 2) fig_gfx_arc(cx, cy, r, w, -span / 2, a0 - gap, th->track, a);
    if (a0 + len + gap < span / 2) fig_gfx_arc(cx, cy, r, w, a0 + len + gap, span / 2, th->track, a);
    fig_gfx_arc(cx, cy, r, w, a0, a0 + len, th->timeText, a);
}

static void page_indicator(const fig_xf_t *f, float a, int n, float pos, bool top);
void fig_page_indicator(const fig_xf_t *f, float a, int n, float pos) { page_indicator(f, a, n, pos, false); }
void fig_page_indicator_top(const fig_xf_t *f, float a, int n, float pos) { page_indicator(f, a, n, pos, true); }
/// Along the bottom of the glass, or along its top (the first page stays on the left).
static void page_indicator(const fig_xf_t *f, float a, int n, float pos, bool top)
{
    if (a <= 0.004f || n < 2) return;
    const float r = (C - 10) * f->k, step = (top ? -20.0f : 20.0f) / (C - 10), mid = top ? -PI_F / 2 : PI_F / 2, cx = FIG_X(f, C), cy = FIG_Y(f, C);
    float bgA = (n - 1) * fabsf(step) / 2 + 3.0f / (C - 10);
    fig_gfx_arc(cx, cy, r, 24 * f->k, mid - bgA, mid + bgA, fig_rgb(0, 0, 0), a * 0.85f);
    for (int i = 0; i < n; i++) {
        float an = mid + ((n - 1) / 2.0f - i) * step;
        fig_gfx_fill_circle(cx + r * cosf(an), cy + r * sinf(an), 6 * f->k, fig_rgb(1, 1, 1), a * 0.3f);
    }
    float an = mid + ((n - 1) / 2.0f - pos) * step, fr = pos - floorf(pos), st = sinf(fr * PI_F) * fabsf(step) * 0.6f;
    fig_gfx_arc(cx, cy, r, 12 * f->k, an - st / 2 - 0.0001f, an + st / 2 + 0.0001f, fig_rgb(1, 1, 1), a);
    // a finger moving the pages: the place on the lights, as the knob paging gives it (rotary.c; design/os/leds.md)
    static float lastAt = -1;                      // (where it was, 0…1 of its pages)
    float at = pos / (n - 1);
    if (lastAt >= 0 && fabsf(at - lastAt) > 1e-5f) { extern void fig__touch_place(float v); fig__touch_place(at); }
    lastAt = at;
}

void fig_level_indicator(const fig_xf_t *f, float a, float frac)
{
    const fig_theme_t *th = fig_theme();
    const float r = (C - 10) * f->k, span = 72 * PI_F / 180;
    float lv = clamp01(frac);
    fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), r, 12 * f->k, PI_F - span / 2, PI_F + span / 2, th->surfaceContainer, a);
    if (lv > 0.001f) fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), r, 12 * f->k, PI_F - span / 2 + span * (1 - lv), PI_F + span / 2, th->secondaryDim, a);
}

// ----- controls -----

void fig_switch(const fig_xf_t *f, float a, float x, float y, float on)
{
    const fig_theme_t *th = fig_theme();
    on = clamp01(on);
    fig_color_t tr = on > 0.5f ? th->primary : th->outline;
    fig_rrect(f, x, y + 2, 64, 44, 22, tr, a);
    if (on <= 0.5f) fig_rrect(f, x + 4, y + 6, 56, 36, 18, th->surfaceContainer, a);
    float d = 24 + 12 * on, tx = x + 10 + (24 - 10) * on + d / 2 - (on > 0.5f ? 0 : 0), ty = y + 24;
    fig_circle(f, tx + (on > 0.5f ? 6 : 2), ty, d / 2, on > 0.5f ? th->primaryContainer : th->outline, a);
    if (on > 0.5f) fig_icon(f, FIG_ICON_CHECK, tx + 6, ty, 24, th->primary, a);
}

void fig_slider(const fig_xf_t *f, float a, float top, int value, int n, int pressed)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 26, top, FIG_ROW_W, 104, FIG_RADIUS_L, th->surfaceContainer, a);
    float cy = top + 52;
    if (pressed < 0) fig_circle(f, 82, cy, 48, th->onSurface, a * FIG_STATE_PRESSED);
    if (pressed > 0) fig_circle(f, 384, cy, 48, th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, FIG_ICON_REMOVE, 82, cy, 48, th->onSurface, a);
    fig_icon(f, FIG_ICON_ADD, 384, cy, 48, th->onSurface, a);
    // the segments between the buttons: filled ones 24 px tall in primary, the rest 8 px of black at 30 %
    const float x0 = 30 + 96 + 8, x1 = 436 - 96 - 8, gap = 8, sw = (x1 - x0 - (n - 1) * gap) / n;
    for (int i = 0; i < n; i++) {
        bool fl = i < value;
        float sx = x0 + i * (sw + gap), hh = fl ? 24 : 8;
        fig_rrect(f, sx, cy - hh / 2, sw, hh, 4, fl ? th->primary : fig_rgb(0, 0, 0), fl ? a : a * 0.3f);
    }
}

int fig_slider_hit(float top, float x, float y)
{
    if (y < top || y > top + 104) return 0;
    return x < 130 ? -1 : x > 336 ? 1 : 0;
}

void fig_stepper(const fig_xf_t *f, float a, const char *value, const char *label, int icon, int pressed)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 173, 52, 120, 96, 48, th->surfaceContainer, a);
    fig_rrect(f, 173, 318, 120, 96, 48, th->surfaceContainer, a);
    if (pressed > 0) fig_rrect(f, 173, 52, 120, 96, 48, th->onSurface, a * FIG_STATE_PRESSED);
    if (pressed < 0) fig_rrect(f, 173, 318, 120, 96, 48, th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, FIG_ICON_ADD, C, 100, 48, th->onSurface, a);
    fig_icon(f, FIG_ICON_REMOVE, C, 366, 48, th->onSurface, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_SMALL, label, 0, 1, FIG_TEXT_LEFT);
    float w = (icon > 0 ? 36 + 8 : 0) + (l ? l->box_w : 100), x = C - w / 2;
    if (icon > 0) { fig_icon(f, icon, x + 18, 180, 36, th->onSurfaceVariant, a); x += 44; }
    l = fig_text_layer(&FIG_TYPE_TITLE_SMALL, label, 0, 1, FIG_TEXT_LEFT);
    fig_layer(l, f, x, 164, th->onSurfaceVariant, a);
    fig_text_c(&FIG_TYPE_NUMERAL_LARGE, value, f, C, 204, th->onSurface, a);
}

int fig_stepper_hit(float x, float y)
{
    if (x < 173 || x >= 293) return 0;
    return y >= 52 && y < 148 ? 1 : y >= 318 && y < 414 ? -1 : 0;
}

bool fig__edge_hidden;
int fig__edge_drawn;                 // EdgeButtons drawn this frame (the bottom-band check: widgets.h)

/// The bowl and its pressed layer, through the screen's transform, whatever it is (a push's scale, a sheet's slide, a
/// page's offset, a dialog's shrink): one geometry, concentric with the transformed screen. There is no other shape.
static void edge_bowl(const fig_xf_t *f, float a, float h, fig_color_t bg, fig_color_t on, bool pressed)
{
    fig__edge_drawn++;
    float tx = f->tx, ty = f->ty;
    if (fabsf(f->k - 1) < 1e-4f && fabsf(ty) < 1e-3f) tx = gfx_ref(roundf(gfx_px(tx)));   // a page sliding: whole (panel) pixels, as before
    shape_fill_edge_xf(h, 6, f->k, tx, ty, shape_col_of(bg, a));
    if (pressed) shape_fill_edge_xf(h, 6, f->k, tx, ty, shape_col_of(on, a * FIG_STATE_PRESSED));
}

// ----- the EdgeButton's content (EdgeButton.kt): an icon alone, or a label alone, or both only when they fit -----
// Compose's content window: the bowl's side padding + 20 dp, inset by its corner radius (the prototype's
// edgeContentWidth): 189 px for Small (112), 204 for Medium (140). Measured at the button's full size (at least Small),
// so the content doesn't change while the bowl is revealed.
float fig_edge_content_width(float h)
{
    if (h < FIG_EDGE_ACTION_H) h = FIG_EDGE_ACTION_H;
    const float W = FIG_REF_W, bp = 6, xsH = 92;
    float fade = fmaxf(0, 1 - h / xsH), eh = (116 + (h - xsH) * 1.42f) * (1 - fade) + h * fade;
    float d = W / 2 - bp - eh / 2, half = sqrtf(fmaxf(0, (W / 2) * (W / 2) - d * d));
    float side = W / 2 - half + 40, r = h - eh / 2;
    return fmaxf(0, W - 2 * side - 2 * r);
}

void fig_edge_layout(float h, int icon, const char *label, fig_edge_content_t *out)
{
    float win = fig_edge_content_width(h);
    *out = (fig_edge_content_t){ .icon = icon, .window = win };
    if (!label || !label[0]) { out->icon_size = icon > 0 ? FIG_EDGE_ICON_ALONE : 0; return; }
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, label, 0, 1, FIG_TEXT_LEFT);
    float lw = l ? l->box_w : 0;
    out->label_w = lw;
    out->fits = lw <= win;
    // the pair: the icon, FIG_SPACE_S, the label, inside the window; else the label alone
    if (icon > 0 && FIG_EDGE_ICON + FIG_SPACE_S + lw <= win) { out->icon_size = FIG_EDGE_ICON; out->w = FIG_EDGE_ICON + FIG_SPACE_S + lw; }
    else { out->icon = -1; out->icon_size = 0; out->w = lw < win ? lw : win; }
}

void fig_edge_button(const fig_xf_t *f, float a, float h, int icon, const char *label, bool tonal, bool pressed)
{
    if (h <= 1 || fig__edge_hidden) return;
    const fig_theme_t *th = fig_theme();
    const float ca = a * clamp01((h - 50) / 50);                    // revealed (h growing): the content fades in
    fig_color_t bg = tonal ? th->surfaceContainer : th->primary, on = tonal ? th->onSurface : th->onPrimary;
    float top = FIG_REF_H - 6 - h;
    // its target: the bowl's top chord to the glass's bottom, grown 12 px as fig_edge_button_hit is (the reference space)
    FIG_SEM({ float dy = top - C, half = sqrtf(fmaxf(0, C * C - dy * dy)); if (a > 0.5f && h >= FIG_EDGE_ACTION_H - 1) host_sem_target(label && label[0] ? label : "EdgeButton", FIG_X(f, C - half - 12), FIG_Y(f, top - 12), FIG_X(f, C + half + 12), FIG_Y(f, FIG_REF_H)); });
    edge_bowl(f, a, h, bg, on, pressed);
    float cy = top + h / 2 - 4;
    fig_edge_content_t L;
    fig_edge_layout(h, icon, label, &L);
    if (label && label[0] && !L.fits && !gfx_probing()) {          // too long for one line in the window: an error
        static char said[48];
        if (strncmp(said, label, sizeof said - 1)) {
            snprintf(said, sizeof said, "%s", label);
            ESP_LOGE("edge", "EdgeButton label \"%s\" is %.0f px; the content window is %.0f px (a shorter label, or the icon alone)",
                     label, L.label_w, L.window);
        }
    }
    if (ca <= 0.004f) return;
    if (!label || !label[0]) { if (icon > 0) fig_icon(f, icon, C, cy, FIG_EDGE_ICON_ALONE, on, ca); return; }
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, label, L.fits ? 0 : L.window, 1, FIG_TEXT_LEFT);
    float x = C - L.w / 2;
    if (L.icon > 0) { fig_icon(f, L.icon, x + FIG_EDGE_ICON / 2, cy, FIG_EDGE_ICON, on, ca); x += FIG_EDGE_ICON + FIG_SPACE_S; }
    if (l) fig_layer(l, f, x, cy - l->box_h / 2, on, ca);
}

void fig_edge_button_stacked(const fig_xf_t *f, float a, float h, int icon, const char *label, bool tonal, bool pressed)
{
    if (h <= 1 || fig__edge_hidden) return;
    const fig_theme_t *th = fig_theme();
    fig_color_t bg = tonal ? th->surfaceContainer : th->primary, on = tonal ? th->onSurface : th->onPrimary;
    float top = FIG_REF_H - 6 - h;
    edge_bowl(f, a, h, bg, on, pressed);
    float ca = a * (h < 60 ? 0 : h > 120 ? 1 : (h - 60) / 60);
    if (ca <= 0.004f) return;
    const fig_text_layer_t *l = label ? fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, label, 0, 1, FIG_TEXT_LEFT) : NULL;
    if (l) fig_layer(l, f, C - l->box_w / 2, top + 26, on, ca);
    if (icon > 0) fig_icon(f, icon, C, top + 26 + 40 + 22, 40, on, ca);
}

// from the same outline as the drawing, grown by 12 px (6 dp) for the finger
bool fig_edge_button_hit(float h, float x, float y) { return !fig__edge_hidden && shape_edge_contains(h, 6, 12, x, y); }

float fig_compact_button(const fig_xf_t *f, float a, float x, float y, int icon, const char *label, bool outlined, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_LABEL_SMALL, label, 0, 1, FIG_TEXT_LEFT);
    float tw = t ? t->box_w : 90, bw = 24 + (icon > 0 ? 40 + 8 : 0) + tw + 24;
    // its target: Wear's CompactButton is 32 dp tall and its touch target 48 dp (the box grown to 96 px about its middle)
    FIG_SEM(if (a > 0.5f) host_sem_target(label ? label : "compact button", FIG_X(f, x), FIG_Y(f, y + 32) - fmaxf(96, 64) * f->k / 2, FIG_X(f, x + bw), FIG_Y(f, y + 32) + 96 * f->k / 2));
    if (outlined) {
        fig_rrect(f, x, y, bw, 64, FIG_RADIUS_FULL(64), th->outline, a);
        fig_rrect(f, x + 2, y + 2, bw - 4, 60, 30, th->surfaceContainer, a);   // (on a card: its colour inside the outline)
    } else fig_rrect(f, x, y, bw, 64, FIG_RADIUS_FULL(64), th->surfaceContainerHigh, a);
    if (pressed) fig_rrect(f, x, y, bw, 64, FIG_RADIUS_FULL(64), th->onSurface, a * FIG_STATE_PRESSED);
    float cx = x + 24;
    if (icon > 0) { fig_icon(f, icon, cx + 20, y + 32, 40, outlined ? th->primary : th->onSurface, a); cx += 48; }
    t = fig_text_layer(&FIG_TYPE_LABEL_SMALL, label, 0, 1, FIG_TEXT_LEFT);
    if (t) fig_layer(t, f, cx, y + 32 - t->box_h / 2, th->onSurface, a);
    return bw;
}
