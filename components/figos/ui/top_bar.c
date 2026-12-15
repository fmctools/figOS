// The top bar (top_bar.h). Its rules: design/round-shell/top-bar-pattern.md.
#include "sem.h"
#include "fig_os.h"
#include "top_bar.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "curved_text.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "figos.h"
#include "menu.h"
#include "widgets.h"

#define C 233.0f
#define PI_F FIG_PI
#define THICK 44.0f
#define OUTER 229.0f                                  // 4 px in from the glass
#define MID (OUTER - THICK / 2)                       // 207: the band's middle radius
#define AV 32.0f                                      // an avatar
#define ICO 28.0f                                     // an icon
#define BADGE 26.0f                                   // the count's disc
#define BUDGET 56.0f                                  // a button's tips within ±56° of 12 o'clock
#define TIME_BUDGET 62.0f                             // TimeText's within ±62°
#define LABEL_MAX 62.0f                               // a label's sweep at most (then an ellipsis)
#define TARGET FIG_TARGET_MIN                               // touch targets: 96 px along the rim, 96 px in from the glass

typedef struct {
    float t0, t1, m, S;                               // tips, middle, sweep (degrees)
    float content, la, g, lw, bw;                     // the content's parts (degrees): lead, gap, label, badge
    float h0, h1;                                     // the target's span (degrees)
    fig_curved_style_t st;                                      // the label's style
} geo_t;

static const char *TAG = "top-bar";
static float deg_of(float px) { return px / MID * 180 / PI_F; }
static float hidden_of(const fig_top_bar_t *b) { return b->hidden; }
static int count_of(const fig_top_bar_t *b) { return b->n > FIG_TOP_BAR_MAX ? FIG_TOP_BAR_MAX : b->n; }
static bool is_button(const fig_slot_t *s) { return s->kind == FIG_SLOT_BLIND; }

static fig_curved_style_t time_style(void) { return fig_curved_top(&FIG_TYPE_ARC_MEDIUM); }

static void parts(const fig_slot_t *s, geo_t *g)
{
    memset(g, 0, sizeof *g);
    if (s->kind == FIG_SLOT_TIME) {
        fig_curved_style_t st = time_style();
        g->S = g->content = fig_curved_sweep(&st, "10:09");                    // a fixed reference: the slots don't move with the minute
        return;
    }
    bool status = s->kind == FIG_SLOT_STATUS;
    float lead = status ? 0 : s->draw_avatar ? AV : s->icon > 0 ? ICO : 0;   // a status is text alone
    bool label = s->label && s->label[0];
    g->la = deg_of(lead);
    if (label) {
        g->st = fig_curved_top(&FIG_TYPE_ARC_SMALL);
        float cap = fig_text_cap_height(&FIG_TYPE_ARC_SMALL);
        g->st.radius = MID - cap / 2 + fig_curved_ascent(&g->st);              // the caps centred on the band's middle
        g->st.max_sweep = LABEL_MAX;
        g->lw = fminf(fig_curved_sweep(&g->st, s->label), LABEL_MAX);
    }
    g->g = label && lead > 0 ? deg_of(FIG_SPACE_XS) : 0;
    g->bw = is_button(s) && s->count > 0 ? deg_of(BADGE) + (lead > 0 || label ? deg_of(FIG_SPACE_XS) : 0) : 0;
    g->content = g->la + g->g + g->lw + g->bw;                        // no chevron (2026-10-19): the capsule is the affordance
    float pad = deg_of(FIG_SPACE_S);                                 // (a status too: its text never runs into a neighbour)
    g->S = status ? g->content + 2 * pad : fmaxf(deg_of(THICK), g->content + 2 * pad);
}

/// Packed left to right, FIG_SPACE_L apart; with TimeText the first other slot is centred on 12 o'clock, without it the
/// group is. Targets: ≥ 96 px along the band's middle, split at the middle of a gap with a neighbour.
static int layout(const fig_top_bar_t *b, geo_t *g)
{
    int n = count_of(b);
    float gap = deg_of(FIG_SPACE_L), x = 0;
    for (int i = 0; i < n; i++) parts(&b->slot[i], &g[i]);
    // a bar without the clock that runs past ±56°: its longest label gives way (an ellipsis), so "⋯" always fits
    bool timed = false;
    for (int i = 0; i < n; i++) timed |= b->slot[i].kind == FIG_SLOT_TIME;
    if (!timed) {
        float tot = (n - 1) * gap;
        for (int i = 0; i < n; i++) tot += g[i].S;
        float over = tot - 2 * BUDGET;
        if (over > 0) {
            int w = -1;
            for (int i = 0; i < n; i++) if (g[i].lw > 0 && (w < 0 || g[i].lw > g[w].lw)) w = i;
            if (w >= 0) {
                float cut = fminf(over, g[w].lw - 8);
                g[w].lw -= cut; g[w].st.max_sweep = g[w].lw; g[w].content -= cut; g[w].S -= cut;
            }
        }
    }
    for (int i = 0; i < n; i++) { g[i].t0 = x; g[i].t1 = x + g[i].S; g[i].m = x + g[i].S / 2; x = g[i].t1 + gap; }
    int ti = -1, fi = -1;
    for (int i = 0; i < n; i++) {
        if (b->slot[i].kind == FIG_SLOT_TIME && ti < 0) ti = i;
        else if (b->slot[i].kind != FIG_SLOT_TIME && fi < 0) fi = i;
    }
    float shift = ti >= 0 && fi >= 0 ? -90 - g[fi].m : -90 - (x - gap) / 2;
    for (int i = 0; i < n; i++) { g[i].t0 += shift; g[i].t1 += shift; g[i].m += shift; }
    // with the clock beside the centred slot: when the clock would run past ±62° ("San Francisco" and the time), the
    // group first slides left (the button leaves 12 o'clock by what it must, its left tip within ±56°); only past that
    // does the slot's label give way (an ellipsis)
    if (ti >= 0 && fi >= 0) {
        for (int pass = 0; pass < 2; pass++) {
            float right = -1e9f, left = 1e9f;
            for (int i = 0; i < n; i++) {
                float lim = b->slot[i].kind == FIG_SLOT_TIME ? TIME_BUDGET : BUDGET;
                right = fmaxf(right, g[i].t1 - (-90 + lim));
                left = fminf(left, g[i].t0 - (-90 - lim));
            }
            if (right <= 0) break;
            float slide = fminf(right, fmaxf(0, left));
            for (int i = 0; i < n; i++) { g[i].t0 -= slide; g[i].t1 -= slide; g[i].m -= slide; }
            float rest = right - slide;
            if (rest <= 0.01f || pass || g[fi].lw <= 0) break;
            float cut = fminf(rest + 0.5f, g[fi].lw - 8), x2 = 0;
            g[fi].lw -= cut; g[fi].st.max_sweep = g[fi].lw; g[fi].content -= cut; g[fi].S -= cut;
            for (int i = 0; i < n; i++) { g[i].t0 = x2; g[i].t1 = x2 + g[i].S; g[i].m = x2 + g[i].S / 2; x2 = g[i].t1 + gap; }
            float sh = -90 - g[fi].m;
            for (int i = 0; i < n; i++) { g[i].t0 += sh; g[i].t1 += sh; g[i].m += sh; }
        }
    }
    float need = deg_of(TARGET);
    for (int i = 0; i < n; i++) {                                      // (packed in order: already sorted by angle)
        float lo = i ? (g[i - 1].t1 + g[i].t0) / 2 : -180, hi = i < n - 1 ? (g[i].t1 + g[i + 1].t0) / 2 : 0;
        float a0 = fminf(g[i].t0, g[i].m - need / 2), a1 = fmaxf(g[i].t1, g[i].m + need / 2);
        if (a0 < lo) { a1 = fminf(hi, a1 + (lo - a0)); a0 = lo; }
        if (a1 > hi) { a0 = fmaxf(lo, a0 - (a1 - hi)); a1 = hi; }
        g[i].h0 = a0; g[i].h1 = a1;
    }
    return n;
}

static void at(float deg, float r, float *x, float *y) { float t = deg * PI_F / 180; *x = C + r * cosf(t); *y = C + r * sinf(t); }

static void content(const fig_xf_t *f, float a, const fig_slot_t *s, const geo_t *g, float m)
{
    if (a <= 0.004f || s->kind == FIG_SLOT_TIME) return;
    const fig_theme_t *th = fig_theme();
    bool ind = s->kind == FIG_SLOT_STATUS;
    fig_color_t ink = !ind ? th->onSurface : s->tone == FIG_TONE_ERROR ? th->error : s->tone == FIG_TONE_NEEDS_YOU ? th->tertiary : th->onSurfaceVariant;
    float c0 = m - g->content / 2, lx, ly;
    at(c0 + g->la / 2, MID, &lx, &ly);
    if (s->draw_avatar) s->draw_avatar(f, a, lx, ly, AV, s->ctx);
    else if (s->icon > 0 && !ind) fig_icon(f, s->icon, lx, ly, ICO, th->primary, a);
    if (g->lw > 0 && g->st.px > 0) {
        fig_curved_style_t st = g->st;
        st.angle = c0 + g->la + g->g + g->lw / 2; st.cx = FIG_X(f, C); st.cy = FIG_Y(f, C); st.radius *= f->k; st.px *= f->k;
        fig_curved_draw(&st, s->label, ink, a);
    }
    if (g->bw > 0) {
        float bx, by; at(c0 + g->la + g->g + g->lw + g->bw - deg_of(BADGE) / 2, MID, &bx, &by);
        fig_circle(f, bx, by, BADGE / 2, th->tertiary, a);
        char n[4]; snprintf(n, sizeof n, s->count > 9 ? "9+" : "%d", s->count);
        fig_text_mid(&FIG_TYPE_LABEL_SMALL, n, f, bx, by, th->onTertiary, a);
    }
}

static void capsule(const fig_xf_t *f, float a, const geo_t *g, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    float k = f->k, cx = FIG_X(f, C), cy = FIG_Y(f, C), cap = deg_of(THICK / 2), a0 = g->t0 + cap, a1 = g->t1 - cap;
    if (a1 - a0 < 0.05f) {
        float x, y; at(g->m, MID, &x, &y);
        fig_circle(f, x, y, THICK / 2, th->surfaceContainerHigh, a);
        if (pressed) fig_circle(f, x, y, THICK / 2, th->onSurface, a * FIG_STATE_PRESSED);
    } else {
        float t0 = a0 * PI_F / 180, t1 = a1 * PI_F / 180;
        fig_gfx_arc(cx, cy, MID * k, THICK * k, t0, t1, th->surfaceContainerHigh, a);
        if (pressed) fig_gfx_arc(cx, cy, MID * k, THICK * k, t0, t1, th->onSurface, a * FIG_STATE_PRESSED);
    }
}

void fig__top_bar_draw(const fig_xf_t *f, float a, const fig_top_bar_t *b, int pressed, int skip, float others)
{
    if (!b) return;
    a *= 1 - hidden_of(b);
    if (a <= 0.004f) return;
    geo_t g[FIG_TOP_BAR_MAX];
    int n = layout(b, g);
    for (int i = 0; i < n; i++) {
        const fig_slot_t *s = &b->slot[i];
        if (i == skip || s->kind == FIG_SLOT_TIME || s->kind == FIG_SLOT_NONE) continue;
        float sa = skip >= 0 ? a * others : a;
        if (sa <= 0.004f) continue;
        if (is_button(s)) capsule(f, sa, &g[i], i == pressed);
        FIG_SEM({ const char *lb = s->label && s->label[0] ? s->label : s->a11y ? s->a11y : "a slot";
                  host_sem_arc(SEM_BAR, lb, FIG_X(f, C), FIG_Y(f, C), (OUTER - THICK) * f->k, OUTER * f->k, g[i].t0, g[i].t1, sa);
                  if (is_button(s) && sa > 0.5f) host_sem_arc(SEM_TARGET, lb, FIG_X(f, C), FIG_Y(f, C), (C - TARGET) * f->k, C * f->k, g[i].h0, g[i].h1, 1); });
        content(f, sa, s, &g[i], g[i].m);
    }
}
void fig_top_bar(const fig_xf_t *f, float a, const fig_top_bar_t *b, int pressed) { fig__top_bar_draw(f, a, b, pressed, -1, 1); }

void fig__top_bar_slot_content(const fig_xf_t *f, float a, const fig_top_bar_t *b, int slot, float deg)
{
    if (!b || slot < 0 || slot >= count_of(b)) return;
    geo_t g[FIG_TOP_BAR_MAX];
    layout(b, g);
    content(f, a, &b->slot[slot], &g[slot], deg);
}

static bool in_band(float x, float y, float *d)
{
    float dx = x - C, dy = y - C, r = sqrtf(dx * dx + dy * dy);
    if (r < C - TARGET || r > C + 8 || y > C) return false;
    *d = atan2f(dy, dx) * 180 / PI_F;
    return true;
}

int fig__top_bar_at(const fig_top_bar_t *b, float x, float y)
{
    if (!b || hidden_of(b) > 0.5f) return -1;
    float d;
    if (!in_band(x, y, &d)) return -1;
    geo_t g[FIG_TOP_BAR_MAX];
    int n = layout(b, g);
    for (int i = 0; i < n; i++) if (b->slot[i].kind != FIG_SLOT_NONE && d >= g[i].h0 && d <= g[i].h1) return i;
    return -1;
}

int fig_top_bar_hit(const fig_top_bar_t *b, float x, float y)
{
    int i = fig__top_bar_at(b, x, y);
    return i >= 0 && is_button(&b->slot[i]) ? i : -1;
}

void fig_top_bar_slot_span(const fig_top_bar_t *b, int slot, float *t0, float *t1)
{
    geo_t g[FIG_TOP_BAR_MAX];
    int n = layout(b, g);
    if (slot < 0 || slot >= n) { *t0 = *t1 = -90; return; }
    *t0 = g[slot].t0; *t1 = g[slot].t1;
}

int fig_top_bar_blinds(const fig_top_bar_t *b)
{
    int k = 0;
    if (b) for (int i = 0; i < count_of(b); i++) k += b->slot[i].kind == FIG_SLOT_BLIND;
    return k;
}

float fig__top_bar_time_from(const fig_top_bar_t *b)
{
    if (!b) return NAN;
    geo_t g[FIG_TOP_BAR_MAX];
    int n = layout(b, g);
    for (int i = 0; i < n; i++) if (b->slot[i].kind == FIG_SLOT_TIME) return g[i].t0;
    return NAN;
}

void fig_top_bar_open(const fig_top_bar_t *b, int slot)
{
    if (!b || slot < 0 || slot >= count_of(b) || fig_nav_moving()) return;
    const fig_slot_t *s = &b->slot[slot];
    geo_t g[FIG_TOP_BAR_MAX];
    layout(b, g);
    float cx, cy;
    at(g[slot].m, MID, &cx, &cy);
    (void)cx; (void)cy;
    if (s->kind == FIG_SLOT_BLIND && s->menu) fig__menu_open_slot(s->menu, b, slot);
}

int fig__top_bar_rows(const fig_slot_t *s)
{
    if (!s || !s->menu) return 0;
    const fig_menu_t *m = s->menu;
    return (m->count ? m->count() : 0) + (m->settings_menu ? 1 : 0);
}

// ----- the checks (design/round-shell/top-bar-pattern.md) -----

static uint32_t told[16];
static int ntold;
static void tell(const char *msg)
{
    uint32_t h = 2166136261u;
    for (const char *p = msg; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (int i = 0; i < 16; i++) if (told[i] == h) return;
    told[ntold++ % 16] = h;
    ESP_LOGE(TAG, "%s", msg);
}

void fig__top_bar_check(const char *screen, const fig_top_bar_t *b)
{
    if (!b) return;
    char msg[160];
    int n = count_of(b), times = 0;
    if (b->n < 1 || b->n > FIG_TOP_BAR_MAX) { snprintf(msg, sizeof msg, "\"%s\": a bar has 1 to 3 slots (%d)", screen, b->n); tell(msg); }
    geo_t g[FIG_TOP_BAR_MAX];
    layout(b, g);
    for (int i = 0; i < n; i++) {
        const fig_slot_t *s = &b->slot[i];
        const char *name = s->label && s->label[0] ? s->label : s->a11y ? s->a11y : "?";
        if (s->kind == FIG_SLOT_TIME) times++;
        float lim = s->kind == FIG_SLOT_TIME ? TIME_BUDGET : BUDGET;
        if (s->kind != FIG_SLOT_NONE && (g[i].t0 < -90 - lim - 0.5f || g[i].t1 > -90 + lim + 0.5f)) {
            snprintf(msg, sizeof msg, "\"%s\": slot %d (%s) runs past ±%.0f° of 12 o'clock", screen, i, s->kind == FIG_SLOT_TIME ? "TimeText" : name, lim);
            tell(msg);
        }
        if (s->kind == FIG_SLOT_BLIND) {
            int rows = fig__top_bar_rows(s);
            bool tool = s->menu && s->menu->tool;   // a tool blind holds its tool
            if (rows < 2 && !tool) {
                snprintf(msg, sizeof msg, "blind \"%s\" has %d row%s: a blind holds the choices and Settings (two rows or more)", name, rows, rows == 1 ? "" : "s");
                tell(msg);
            }
        }
        if ((s->kind == FIG_SLOT_STATUS || is_button(s)) && !(s->label && s->label[0]) && !(s->a11y && s->a11y[0])) {
            snprintf(msg, sizeof msg, "\"%s\": slot %d has no label and no .a11y (what it is or does)", screen, i);
            tell(msg);
        }
        if (s->kind == FIG_SLOT_STATUS && (s->menu)) {
            snprintf(msg, sizeof msg, "\"%s\": status \"%s\" is not a target: a blind button does something", screen, name);
            tell(msg);
        }
        if (s->kind == FIG_SLOT_STATUS && (s->icon > 0 || s->draw_avatar)) {
            snprintf(msg, sizeof msg, "\"%s\": status \"%s\" has an icon: a status is plain text, never a capsule or an icon (that is the blind button)", screen, name);
            tell(msg);
        }
        if (s->kind == FIG_SLOT_STATUS && !(s->label && s->label[0])) {
            snprintf(msg, sizeof msg, "\"%s\": status slot %d has no text: a status is plain text", screen, i);
            tell(msg);
        }
    }
    if (fig_top_bar_blinds(b) > 1) { snprintf(msg, sizeof msg, "\"%s\": %d blind buttons: an app has one, its blind holds every choice and Settings", screen, fig_top_bar_blinds(b)); tell(msg); }
    if (times > 1) { snprintf(msg, sizeof msg, "\"%s\": a bar has at most one TimeText", screen); tell(msg); }
}

