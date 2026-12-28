// The app menu (menu.h): the blind a top bar's button brings down.
#include "fig_os.h"
#include "menu.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "figos.h"
#include "fig_list.h"
#include "top_bar.h"
#include "shapes.h"
#include "widgets.h"

#define C 233.0f


static const fig_menu_t *M;
static fig_menu_item_t *items;              // FIG_LIST_MAX, PSRAM: by list row
static char (*subs)[96];
static int8_t *rk;                          // what each list row is (below)
static int16_t *ri;                         // its item's index (rows RK_ITEM)
static int ver = -1;
enum { RK_HEADER, RK_ITEM, RK_SPACER, RK_BACK, RK_SUBSET };   // SUBSET: .settings_menu
#define APART 8                             // a spacer row: with the list's 8 px gap, 16 px more above a row set apart

static bool has_sub_settings(const fig_menu_t *m) { return m && m->settings_menu; }

static fig_button_t row_button(const fig_menu_item_t *it, int kind)
{
    fig_button_t b = { .icon = it->draw_avatar ? -1 : it->icon, .draw_avatar = it->draw_avatar, .ctx = it->ctx, .label = it->label,
                       .sub = it->sub && it->sub[0] ? it->sub : NULL, .sub_role = it->sub_role, .kind = FIG_BTN_CONTAINER };
    if (kind == RK_BACK) return b;
    if (kind == RK_SUBSET) return b;                                     // (no chevrons: 2026-10-19)
    if (it->kind == FIG_MENU_SWITCH) b.trailing = it->on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF;
    else if (it->kind == FIG_MENU_INFO) b.kind = FIG_BTN_PLAIN;          // a fact: no container, so it can't read as a button
    else if (it->kind == FIG_MENU_CHOICE) { b.trailing = it->checked ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF; if (it->checked) b.kind = FIG_BTN_TONAL; }
    return b;
}

static float header_top;                     // where the header's title sits in its row (the screen's: 32; the blind's: less)
static void item_draw(fig_list_t *l, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (rk[i] == RK_HEADER) { fig_list_header(f, a, M && M->title ? M->title : "", w / 2, header_top); return; }
    if (rk[i] == RK_SPACER) return;
    if (rk[i] == RK_BACK) {                                              // the header's look, a chevron before it
        const fig_theme_t *th = fig_theme();
        if (pressed) fig_rrect(f, 0, 0, w, h, h / 2, th->onSurface, a * FIG_STATE_PRESSED);
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_SMALL, "Back", 0, 1, FIG_TEXT_LEFT);
        float tw = t ? t->box_w : 60, x0 = w / 2 - (28 + FIG_SPACE_XXS + tw) / 2;
        fig_icon(f, FIG_ICON_CHEVRON_LEFT, x0 + 14, h / 2, 28, th->onSurfaceVariant, a);
        if (t) fig_layer(t, f, x0 + 28 + FIG_SPACE_XXS, h / 2 - t->box_h / 2, th->onSurfaceVariant, a);
        return;
    }
    fig_button_t b = row_button(&items[i], rk[i]);
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}

static void add_row(fig_list_t *L, int kind, const fig_menu_item_t *it, int index)
{
    if (L->n >= FIG_LIST_MAX) return;
    int k = L->n++;
    rk[k] = (int8_t)kind; ri[k] = (int16_t)index; L->w[k] = FIG_ROW_W;
    if (kind == RK_SPACER) { L->h[k] = APART; L->r0[k] = 0; return; }
    snprintf(subs[k], sizeof subs[0], "%s", it->sub ? it->sub : "");
    items[k] = *it; items[k].sub = subs[k];
    fig_button_t b = row_button(&items[k], kind);
    L->h[k] = (int16_t)fig_button_height(&b, FIG_ROW_W); L->r0[k] = FIG_RADIUS_L;
}

/// The menu's list: a "‹ Back" row first when it is a submenu (back: the level above), its header, its items (a spacer
/// before one set apart), and Settings as its last row, set apart (.settings_menu).
static void build_list(fig_list_t *L, bool back)
{
    if (!M || !L) return;
    if (!items) items = heap_caps_calloc(FIG_LIST_MAX, sizeof *items, MALLOC_CAP_SPIRAM);
    if (!subs) subs = heap_caps_calloc(FIG_LIST_MAX, sizeof *subs, MALLOC_CAP_SPIRAM);
    if (!rk) rk = heap_caps_calloc(FIG_LIST_MAX, sizeof *rk, MALLOC_CAP_SPIRAM);
    if (!ri) ri = heap_caps_calloc(FIG_LIST_MAX, sizeof *ri, MALLOC_CAP_SPIRAM);
    if (!items || !subs || !rk || !ri) return;
    int n = M->count ? M->count() : 0;
    header_top = 8;
    L->n = 0;
    if (back) {                                                 // "‹ Back": a header-sized row at the top (the glass
        int k = L->n++;                                                  // is narrow there: no container), the title under it
        rk[k] = RK_BACK; ri[k] = -1; L->h[k] = 52; L->w[k] = 320; L->r0[k] = 0;
        items[k] = (fig_menu_item_t){ .label = "Back", .icon = FIG_ICON_CHEVRON_LEFT };
    }
    int hk = L->n++;
    L->h[hk] = 52; L->w[hk] = 320; L->r0[hk] = 0; rk[hk] = RK_HEADER;
    for (int i = 0; i < n && L->n < FIG_LIST_MAX - 2; i++) {
        fig_menu_item_t it = { .icon = -1 };
        M->item(i, &it);
        if (it.apart && i > 0) add_row(L, RK_SPACER, NULL, -1);
        add_row(L, RK_ITEM, &it, i);
    }
    fig_list_footer_off(L);
    if (has_sub_settings(M) && L->n < FIG_LIST_MAX - 1) {
        add_row(L, RK_SPACER, NULL, -1);
        add_row(L, RK_SUBSET, &(fig_menu_item_t){ .label = "Settings", .icon = FIG_ICON_SETTINGS }, -1);
    }
    L->draw = item_draw;
    ver = M->version ? M->version() : 0;
}
// ----- the blind (API 1.6's sheet; 1.11: out of a top bar's slot, its height policy, row kinds; 1.13: the pattern,
// design/round-shell/top-bar-pattern.md) -----
// The menu as a blind that grows out of what opened it: one 64-point outline (its outer edge 20 points, its right or
// upper end 12, its inner edge 20, its left or lower end 12) moving from the button's shape to the blind's
// (the top bar's morph). Openness o, 0 … 1 (a spring; it overshoots a little):
//   - from a button off 12 o'clock, first (o 0 … run) the capsule runs along the rim to 12 o'clock, its content with it;
//   - the capsule becomes the sliver of glass behind it, a sheet whose bottom edge is at its inner edge (0.2 of o);
//   - that sheet comes down to its height: the glass across the top, a straight bottom edge, fillets up to 40 px.
// From a pill (or any box) the pill becomes a sheet down to its bottom edge, then comes down. Open, it is a part of a
// screen: the menu's own list (fig_list: the header, the rows, Settings), the same TransformingLazyColumn as every list
// (chord mode, Wear's curved scroll indicator). Its height (fig_slot_t.height): fit (as tall as its rows plus the 44 px
// handle strip; past y FIG_BLIND_FIT_CAP the whole screen), full (the whole screen), or a cap (as tall as its rows,
// never past it). At every height it keeps its handle in the strip at its bottom, and its list stops above it (1.13:
// a full blind used to drop the handle and make Settings its EdgeButton). A submenu (FIG_MENU_SUBMENU, .settings_menu)
// replaces the rows within the same blind, with "‹ Back" at the top; the blind's bottom edge follows its new height.

#define HANDLE_H 44.0f                              // the strip at the bottom of a partial blind that holds the handle
#define CLOSE_STRIP 60.0f                           // a swipe up from the bottom 60 px (the handle strip and above) closes it
#define FULL_YB 462.0f                              // a full blind's bottom edge (the glass all round, the fillets in the last pixels)
#define SHEET_R 234.0f                              // the fillets' glass: tangent to the panel's last pixel
#define SHEET_OVER 242.0f                           // the outline's edge along the glass: past it, so the glass itself is the
                                                    // blind's edge (at 234 the 20 points' chords cut 2 px inside it: a polygon)
#define FILLET 40.0f
#define NPT 64
#define RIM_THICK 44.0f
#define NO 20                                      // the outline's outer edge, its points
#define NI 20                                      // its inner (bottom) edge
#define RIM_OUT 229.0f
#define PI_F FIG_PI
#define LIST_TOP 24.0f                              // the header's top: its title at y ~50, the first row at y 84
#define LIST_BOTTOM 8.0f
#define SCROLL_BOTTOM 28.0f                         // a list that scrolls: its last row rests clear of the handle strip (chord mode shrinks it toward the edge)
#define FULL_TOP 24.0f
#define PULL_LEAD 1.3f                              // a pull leads the finger: a full blind needs no 400 px stroke
#define RUN 0.28f                                   // a side slot's run along the rim to 12 o'clock (share of o)
#define PICK_SHOW 0.25f                             // a picked radio shows its check this long before the blind folds (or goes up a level)
#define LEVELS 4                                    // submenus deep
#define SWAP_FADE 0.18f                             // a level's rows fade in over this long

static fig_list_t *SL;                              // the blind's list (PSRAM)
static fig_top_bar_t *Dbar;                         // a copy of the bar it came from (PSRAM)

static struct {
    const fig_menu_t *m;
    bool live, closing, full;
    fig_spring_t p;                                     // o: 0 the button … 1 open
    const fig_screen_t *over;                       // the screen it opened over (another on top: it goes at once)
    bool fromSlot; int slot; int16_t height;        // the bar (Dbar) and its blind slot
    float t0, t1;                                   // its tips (degrees)
    float slide;                                    // the share of o spent running along the rim (0: already at the top)
    float yb0, yb;                                  // the sliver's bottom edge; the open blind's
    float foldIn;                                   // > 0: a radio was picked; the blind folds when it runs out
    const fig_menu_t *stack[LEVELS]; int depth;     // the levels above the rows shown (D.m): submenus
    struct { int anchor; float edge; bool up; } at[LEVELS];   // where each level above was scrolled to
    fig_spring_t hb;                                    // the bottom edge as drawn: it follows yb when a level changes it
    float swap;                                     // seconds since the rows were replaced (they fade in)
    float upIn;                                     // > 0: a submenu's radio was picked; it goes up a level when it runs out
    bool backLevel;                                 // a back stroke inside a submenu: up a level on the lift
    // the finger
    bool down, moved, dragOwn, followClose, followBack, followOpen, onHandle;
    float x0, y0, lx, ly, vy, vx, py0;
    double lt;
    int pickAfter;
    bool toolOpen, toolPress;                       // a tool blind: its tool told it opened (closed is due); a finger on it
} D = { .pickAfter = -1, .slot = -1 };

/// The menu's tool when it is a tool blind (API 1.14), else NULL.
static const fig_blind_tool_t *tool_of(const fig_menu_t *m) { return m ? m->tool : NULL; }
static void tool_opened(void)
{
    const fig_blind_tool_t *t = tool_of(D.m);
    if (!t || D.toolOpen) return;
    D.toolOpen = true;
    if (t->opened) t->opened();
}
static void tool_closed(void)
{
    const fig_blind_tool_t *t = tool_of(D.m);
    if (!t || !D.toolOpen) return;
    D.toolOpen = false;
    if (D.toolPress && t->press) t->press(D.lx, D.ly, false);
    D.toolPress = false;
    if (t->closed) t->closed();
}

static float lerpf_(float a, float b, float t) { return a + (b - a) * t; }
static float c01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float smooth(float u) { u = c01(u); return u * u * (3 - 2 * u); }

static void capsule_outline(float t0, float t1, float *xy)
{
    const float th = RIM_THICK, mid = RIM_OUT - th / 2, r0 = RIM_OUT - th, cap = th / 2 / mid * 180 / PI_F;
    float a0 = (t0 + cap) * PI_F / 180, a1 = fmaxf(t0 + cap, t1 - cap) * PI_F / 180;
    int k = 0;
    for (int i = 0; i < NO; i++, k++) { float a = a0 + (a1 - a0) * i / (NO - 1); xy[2 * k] = C + RIM_OUT * cosf(a); xy[2 * k + 1] = C + RIM_OUT * sinf(a); }
    float ex = C + mid * cosf(a1), ey = C + mid * sinf(a1);
    for (int i = 0; i < 12; i++, k++) { float u = a1 + PI_F * i / 11; xy[2 * k] = ex + th / 2 * cosf(u); xy[2 * k + 1] = ey + th / 2 * sinf(u); }
    for (int i = 0; i < NI; i++, k++) { float a = a1 - (a1 - a0) * i / (NI - 1); xy[2 * k] = C + r0 * cosf(a); xy[2 * k + 1] = C + r0 * sinf(a); }
    ex = C + mid * cosf(a0); ey = C + mid * sinf(a0);
    for (int i = 0; i < 12; i++, k++) { float u = a0 + PI_F + PI_F * i / 11; xy[2 * k] = ex + th / 2 * cosf(u); xy[2 * k + 1] = ey + th / 2 * sinf(u); }
}

/// The blind: the glass above a straight bottom edge at yb, filleted where it meets the glass.
static void sheet_outline(float yb, float *xy)
{
    yb = fminf(yb, FULL_YB);
    float rf = fminf(FILLET, 0.45f * yb), fcy = yb - rf, dy = fcy - C, q = (SHEET_R - rf) * (SHEET_R - rf) - dy * dy;
    float dx = q > 0 ? sqrtf(q) : 0, flx = C - dx, frx = C + dx;
    float aR = atan2f(fcy - C, frx - C), aL = atan2f(fcy - C, flx - C);
    if (aL > aR) aL -= 2 * PI_F;
    int k = 0;
    for (int i = 0; i < NO; i++, k++) { float a = aL + (aR - aL) * i / (NO - 1); xy[2 * k] = C + SHEET_OVER * cosf(a); xy[2 * k + 1] = C + SHEET_OVER * sinf(a); }
    for (int i = 0; i < 12; i++, k++) { float a = aR + (PI_F / 2 - aR) * i / 11; xy[2 * k] = frx + rf * cosf(a); xy[2 * k + 1] = fcy + rf * sinf(a); }
    for (int i = 0; i < NI; i++, k++) { xy[2 * k] = frx + (flx - frx) * i / (NI - 1); xy[2 * k + 1] = yb; }
    for (int i = 0; i < 12; i++, k++) { float a = PI_F / 2 + (aL + 2 * PI_F - PI_F / 2) * i / 11; xy[2 * k] = flx + rf * cosf(a); xy[2 * k + 1] = fcy + rf * sinf(a); }
}

#define SLIVER 0.2f                                 // the share of o the capsule takes to become the sliver
/// The phases' boundaries for openness o: u along the rim, w capsule → sliver, v the drop.
static void phases(float o, float *u, float *w, float *v)
{
    float A = D.slide;
    *u = A > 0 ? smooth(o / A) : 1;
    *w = c01((o - A) / SLIVER);
    *v = (o - A - SLIVER) / (1 - A - SLIVER);                          // past 1 with the spring's overshoot
}
/// The button's tips as it runs to 12 o'clock.
static void tips_at(float u, float *t0, float *t1)
{
    float S = D.t1 - D.t0, m = lerpf_((D.t0 + D.t1) / 2, -90, u);
    *t0 = m - S / 2; *t1 = m + S / 2;
}

static void outline_at(float o, float *xy)
{
    float u, w, v;
    phases(fmaxf(o, 0), &u, &w, &v);
    if (v > 0) { sheet_outline(D.yb0 + (D.hb.value - D.yb0) * v, xy); return; }
    float a[2 * NPT], b[2 * NPT];
    float t0, t1; tips_at(u, &t0, &t1); capsule_outline(t0, t1, a);
    if (w <= 0) { memcpy(xy, a, sizeof a); return; }
    sheet_outline(D.yb0, b);
    float ws = smooth(w);
    for (int i = 0; i < 2 * NPT; i++) xy[i] = a[i] + (b[i] - a[i]) * ws;
}

/// The list and the blind's height from its rows (the level shown) and its policy.
static void sheet_build(bool keep)
{
    if (tool_of(D.m)) {                                                 // a tool blind: its height is the tool's
        M = D.m;
        D.full = false;
        D.yb = fminf(FULL_YB, fmaxf(LIST_TOP + HANDLE_H + 104, tool_of(D.m)->height));
        ver = D.m->version ? D.m->version() : 0;
        return;
    }
    if (!SL) SL = fig_list_alloc();
    if (!SL || !D.m) return;
    float edge = SL->sl.anchor_edge; int an = SL->sl.anchor; bool up = SL->sl.anchor_up;
    M = D.m;
    build_list(SL, D.depth > 0);
    float total = LIST_TOP + LIST_BOTTOM + HANDLE_H;
    for (int i = 0; i < SL->n; i++) total += SL->h[i] + (i ? 8 : 0);
    int h = D.height;
    D.full = h == FIG_BLIND_FULL || (h == FIG_BLIND_FIT && total > FIG_BLIND_FIT_CAP);
    D.yb = D.full ? FULL_YB : h > 0 ? fminf(total, (float)h) : total;
    if (D.yb - HANDLE_H < LIST_TOP + 52 + 104) {                         // a cap that leaves no room for a row and the handle
        static bool told;
        if (!told) { told = true; ESP_LOGE("menu", "blind \"%s\": its cap (%d) leaves no room for a row and its handle", M->title ? M->title : "?", h); }
    }
    SL->view_bottom = D.yb - HANDLE_H;                                  // the list stops above the handle, at every height
    SL->clip_top = 0;
    float top = D.full ? FULL_TOP : LIST_TOP;
    fig_list_reset(SL, top, total > D.yb + 0.5f ? SCROLL_BOTTOM : LIST_BOTTOM, false);   // (a list that scrolls ends clear of the handle)
    if (keep && an < SL->n) { SL->sl.anchor = an; SL->sl.anchor_edge = edge; SL->sl.anchor_up = up; return; }
    if (D.depth == 0) return;                                           // (the top level opens at its top: its title, its first rows)
    // a submenu of choices opens with the current one in view ("25 min" among 18 values)
    float y = top;
    for (int i = 0; i < SL->n; i++) {
        if (rk[i] == RK_ITEM && items[i].kind == FIG_MENU_CHOICE && items[i].checked) {
            float want = (top + SL->view_bottom) / 2 - SL->h[i] / 2.0f;
            if (y + SL->h[i] > SL->view_bottom - 8) { SL->sl.anchor = i; SL->sl.anchor_up = false; SL->sl.anchor_edge = want; sl_scroll_by(&SL->sl, 0); }
            break;
        }
        y += SL->h[i] + 8;
    }
}

/// Into a submenu (m) or back up a level (m NULL): the rows are replaced in place and the bottom edge follows.
static void level_to(const fig_menu_t *m)
{
    if (m) {
        if (D.depth >= LEVELS) return;
        if (SL) { D.at[D.depth].anchor = SL->sl.anchor; D.at[D.depth].edge = SL->sl.anchor_edge; D.at[D.depth].up = SL->sl.anchor_up; }
        D.stack[D.depth++] = D.m; D.m = m;
        sheet_build(false);
    } else {
        if (!D.depth) return;
        D.m = D.stack[--D.depth];
        sheet_build(false);
        if (SL && D.at[D.depth].anchor < SL->n) {                       // back where it was
            SL->sl.anchor = D.at[D.depth].anchor; SL->sl.anchor_edge = D.at[D.depth].edge; SL->sl.anchor_up = D.at[D.depth].up;
            sl_scroll_by(&SL->sl, 0);
        }
    }
    fig_spring_to(&D.hb, D.yb);
    D.swap = 0; D.upIn = 0; D.foldIn = 0;
    if (SL) SL->pressed = -1;
}

static void sheet_begin(const fig_menu_t *m, int16_t height)
{
    fig_menu_close_now();
    D.toolOpen = D.toolPress = false;
    D.m = m; M = m; D.height = height; D.depth = 0; D.swap = 1; D.upIn = 0; D.backLevel = false;
    D.fromSlot = false; D.slot = -1; D.foldIn = 0;
    sheet_build(false);
    fig_spring_init(&D.hb, D.yb, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);
    fig_spring_init(&D.p, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.002f);
    D.live = true; D.closing = false; D.down = false; D.pickAfter = -1;
    D.followOpen = false;
    D.over = fig_nav_top();
}

static bool slot_copy(const fig_top_bar_t *b, int slot)
{
    if (!Dbar) Dbar = heap_caps_calloc(1, sizeof *Dbar, MALLOC_CAP_SPIRAM);
    if (!Dbar) return false;
    *Dbar = *b;
    Dbar->hidden = 0;
    D.slot = slot;
    fig_top_bar_slot_span(Dbar, slot, &D.t0, &D.t1);
    return true;
}

static void slot_begin(const fig_menu_t *m, const fig_top_bar_t *b, int slot)
{
    sheet_begin(m, b->slot[slot].height);
    D.fromSlot = slot_copy(b, slot);
    D.slide = fabsf((D.t0 + D.t1) / 2 + 90) > 1 ? RUN : 0;            // a side slot runs to 12 o'clock first
    D.yb0 = C - (RIM_OUT - RIM_THICK) + 6;
}

void fig__menu_open_slot(const fig_menu_t *m, const fig_top_bar_t *b, int slot)
{
    if (!m || !b || slot < 0 || slot >= FIG_TOP_BAR_MAX || D.live) return;
    slot_begin(m, b, slot);
    fig_spring_to(&D.p, 1);
    fig_sfx(FIG_SFX_CLICK);
    tool_opened();                                                      // a tap: a tool blind's tool starts now
}

/// A pull: the blind follows the finger, leading it (PULL_LEAD), from where the finger went down.
static void pull_follow(float y)
{
    float y0 = fminf(D.py0, D.yb0), k = c01(PULL_LEAD * (y - y0) / fmaxf(1, D.yb - y0)), A = D.slide;
    D.p.value = A + (1 - A) * k;
}

static void pull_start(float x0, float y0, float x, float y, double t)
{
    D.down = true; D.moved = true; D.followOpen = true; D.dragOwn = D.followClose = D.followBack = false;
    D.x0 = x0; D.y0 = y0; D.py0 = y0; D.lx = x; D.ly = y; D.lt = t; D.vy = D.vx = 0;
    pull_follow(y);
    fig_sfx(FIG_SFX_CLICK);
}

void fig__menu_pull_slot(const fig_menu_t *m, const fig_top_bar_t *b, int slot, float x0, float y0, float x, float y, double t)
{
    if (!m || !b || slot < 0 || slot >= FIG_TOP_BAR_MAX || D.live) return;
    slot_begin(m, b, slot);
    pull_start(x0, y0, x, y, t);
}

void fig_menu_close(void)
{
    if (D.live && !D.closing) tool_closed();                           // a tool blind: every way up is its close
    if (D.live && !D.closing) { D.closing = true; D.foldIn = 0; fig_spring_init(&D.p, D.p.value, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.002f); fig_spring_to(&D.p, 0); }
}
void fig_menu_close_now(void) { if (D.live) tool_closed(); D.live = false; D.closing = false; D.down = false; D.foldIn = 0; D.upIn = 0; if (SL) SL->pressed = -1; }
bool fig_menu_up(void) { return D.live; }
bool fig__menu_covers_slot(int *slot, float *others)
{
    if (!D.live || !D.fromSlot || fig_nav_top() != D.over) return false;
    *slot = D.slot;
    *others = 1 - c01(D.p.value / 0.25f);                              // the other slots fade over the first quarter
    return true;
}
bool fig__menu_cover_y(float *y)
{
    if (!D.live || D.closing || D.followClose || D.followBack || D.followOpen || D.p.value < 0.999f ||
        fig_spring_moving(&D.p) || fig_spring_moving(&D.hb)) return false;
    float yb = fminf(D.hb.value, FULL_YB);
    *y = yb >= FULL_YB ? FIG_REF_H : yb - fminf(FILLET, 0.45f * yb);   // the fillets' tops (sheet_outline): the glass's
    return true;                                                        // whole width above them is the blind's; a full
}                                                                       // blind leaves only slivers of its corners
float fig__menu_time_alpha(void) { return D.live ? 1 - c01(D.p.value / 0.25f) : 1; }

bool fig__menu_moving_box(int box[4])
{
    const fig_blind_tool_t *t = tool_of(D.m);
    if (!D.live || !t || !D.toolOpen || D.closing || D.down || fig_spring_moving(&D.p) || fig_spring_moving(&D.hb) || !t->moving_box) return false;
    if (fig_nav_top() != D.over) return false;
    return t->moving_box(box);
}

/// The bar as the screen builds it now (the label is the pick as the blind folds back into it).
static void slot_refresh(void)
{
    if (!D.fromSlot || fig_nav_top() != D.over) return;
    const fig_top_bar_t *b = fig__nav_bar(D.over);
    if (b && D.slot < b->n && b->slot[D.slot].kind == FIG_SLOT_BLIND) slot_copy(b, D.slot);
}

void fig__menu_step(float dt)
{
    if (!D.live) return;
    if (fig_nav_top() != D.over) { fig_menu_close_now(); return; }       // home, the launcher, a jump: it goes with its screen
    if (D.m && D.m->version && D.m->version() != ver) { sheet_build(true); fig_spring_to(&D.hb, D.yb); }
    slot_refresh();
    if (D.foldIn > 0 && (D.foldIn -= dt) <= 0) fig_menu_close();      // a picked radio has shown its check
    if (D.upIn > 0 && (D.upIn -= dt) <= 0) level_to(NULL);            // (in a submenu: back up a level, the new value shown)
    fig_spring_step(&D.hb, dt);
    D.swap += dt;
    if (!D.down || !(D.followClose || D.followBack || D.followOpen)) fig_spring_step(&D.p, dt);
    if (SL) fig_list_step(SL, dt);
    if (D.closing && D.p.value < 0.01f && !fig_spring_moving(&D.p)) {
        const fig_menu_t *m = D.m;
        int pick = D.pickAfter;
        fig_menu_close_now();
        if (pick >= 0 && m && m->pick) m->pick(pick);
    }
}

bool fig__menu_settling(void) { return D.live && fig_spring_moving(&D.p); }
float fig__menu_parent_alpha(void) { return D.live ? 1 - 0.65f * c01(D.p.value) : 1; }

void fig__menu_draw(void)
{
    if (!D.live || !D.m) return;
    const fig_theme_t *th = nav_theme_of(fig_nav_top());
    fig__set_theme(th);
    float o = D.p.value, xy[2 * NPT], u, w, v;
    phases(fmaxf(o, 0), &u, &w, &v);
    outline_at(o, xy);
    float bottom = 0;
    for (int i = NO + 12; i < NO + 12 + NI; i++) bottom = fmaxf(bottom, xy[2 * i + 1]);
    fig_xf_t f = FIG_XF_ID;
    fig_color_t c0 = D.fromSlot ? th->surfaceContainerHigh : th->surfaceContainer, c1 = th->surfaceContainerLow;
    float k = c01(o * 2);
    fig_color_t bc = fig_rgb(lerpf_(c0.r, c1.r, k), lerpf_(c0.g, c1.g, k), lerpf_(c0.b, c1.b, k));
    // once it is the sheet (v > 0, sheet_outline) it spans the glass's whole width above the ends of its outer edge:
    // those rows are a plain fill, and only the band with the fillets is a polygon (the whole outline as one polygon,
    // every frame, was a third of the open blind's drawing)
    if (v > 0) {
        float band[2 * (NPT - NO + 2)], ye = xy[2 * (NO - 1) + 1];
        int nb = 0;
        band[nb++] = xy[2 * (NO - 1)]; band[nb++] = ye;                    // the outer edge's right end,
        for (int i = 2 * NO; i < 2 * NPT; i++) band[nb++] = xy[i];          // the fillets and the bottom edge,
        band[nb++] = xy[0]; band[nb++] = xy[1];                             // its left end (as high: mirrored)
        fig_gfx_fill_rect(0, 0, FIG_REF_W, (int)ceilf(ye), bc, 1);
        fig_gfx_fill_poly(band, nb / 2, bc, 1);
    } else fig_gfx_fill_poly(xy, NPT, bc, 1);
    // the button's content rides along the rim with it, then fades as the blind grows
    float ba = 1 - c01(w / 0.6f + c01(v / 0.3f));
    if (ba > 0.004f) {
        float t0, t1; tips_at(u, &t0, &t1);
        if (D.fromSlot) fig__top_bar_slot_content(&f, ba, Dbar, D.slot, (t0 + t1) / 2);
    }
    // the list, as on a screen: its rows shrink and fade toward its viewport's ends; cut only by the blind's own edge;
    // they come in over the last 40 % of the open
    float ca = c01((v - 0.6f) / 0.4f);
    const fig_blind_tool_t *tool = tool_of(D.m);
    if (ca > 0.004f && tool) {                                          // a tool blind: its tool, then its handle
        float edge = fminf(D.hb.value, bottom);
        if (tool->draw) tool->draw(&f, ca);
        if (tool->draw_moving && !fig__nav_still_only) tool->draw_moving(&f, ca);
        fig_rrect(&f, C - 24, edge - HANDLE_H / 2 - 3, 48, 6, 3, th->onSurfaceVariant, ca * 0.7f);
    } else if (ca > 0.004f && SL) {
        float edge = fminf(D.hb.value, bottom);
        SL->clip_bottom = edge - HANDLE_H + FIG_SPACE_XXS;               // the rows stop above the handle strip, at every height
        fig_list_draw(SL, &f, ca * smooth(D.swap / SWAP_FADE));
        fig_rrect(&f, C - 24, edge - HANDLE_H / 2 - 3, 48, 6, 3, th->onSurfaceVariant, ca * 0.7f);   // the handle: pull up to close
    }
    fig__set_theme(NULL);
}

static bool in_sheet(float x, float y) { return y <= D.hb.value; }
static int row_at(float x, float y)
{
    if (!SL || tool_of(D.m) || y >= D.hb.value - HANDLE_H) return -1;                  // the handle strip is no row's
    int i = fig_list_hit(SL, x, y);
    if (i < 0 || i >= SL->n) return -1;
    if (rk[i] == RK_ITEM) return items[i].kind == FIG_MENU_INFO ? -1 : i;   // a fact: no target
    return rk[i] == RK_SUBSET || rk[i] == RK_BACK ? i : -1;
}

static void tap_row(int i)
{
    const fig_menu_t *m = D.m;
    fig_sfx(FIG_SFX_CLICK);
    if (rk[i] == RK_BACK) { level_to(NULL); return; }                   // "‹ Back": the level above, in place
    if (rk[i] == RK_SUBSET) { level_to(m->settings_menu); return; }     // Settings: its rows come down in place
    fig_menu_item_t *it = &items[i];
    int pick = ri[i];
    if (it->kind == FIG_MENU_SUBMENU) { if (it->submenu) level_to(it->submenu); return; }
    if (it->kind == FIG_MENU_SWITCH) { it->on = !it->on; if (m->pick) m->pick(pick); return; }   // toggles in place: it stays open
    if (it->kind == FIG_MENU_ACTION) { D.pickAfter = pick; fig_menu_close(); return; }          // it folds, then runs
    for (int k = 0; k < SL->n; k++) if (rk[k] == RK_ITEM && items[k].kind == FIG_MENU_CHOICE) items[k].checked = k == i;
    if (m->pick) m->pick(pick);                                         // a choice: it shows its check, then folds (a
    if (D.depth > 0) D.upIn = PICK_SHOW; else D.foldIn = PICK_SHOW;     // submenu's: goes back up a level)
}

bool fig__menu_touch(bool on, float x, float y, double t)
{
    if (!D.live) return false;
    bool busy = D.closing || D.foldIn > 0 || D.upIn > 0;
    if (busy && !D.down) { if (on) { D.down = true; D.moved = true; } return true; }   // folding: it takes the finger
    if (D.closing || ((D.foldIn > 0 || D.upIn > 0) && !D.followOpen)) { if (!on) D.down = false; return true; }
    if (on && !D.down) {
        D.down = true; D.moved = false; D.dragOwn = D.followClose = D.followBack = D.followOpen = D.backLevel = false;
        D.x0 = D.lx = x; D.y0 = D.ly = y; D.lt = t; D.vy = D.vx = 0;
        float edge = D.hb.value;
        D.onHandle = y > edge - CLOSE_STRIP && y <= edge + (D.full ? FIG_REF_H : 0);   // its bottom 60 px: the handle strip and above
        if (SL) { int r = row_at(x, y); SL->pressed = r; }
        const fig_blind_tool_t *t = tool_of(D.m);
        D.toolPress = t && D.toolOpen && y < edge - HANDLE_H;
        if (D.toolPress && t->press) t->press(x, y, true);
        fig_spring_snap(&D.p, D.p.value);
        return true;
    }
    float h = D.yb - D.yb0;
    if (on && D.down) {
        float dx = x - D.x0, dy = y - D.y0, dt = (float)(t - D.lt);
        if (dt > 0) { D.vy = 0.6f * D.vy + 0.4f * (y - D.ly) / dt; D.vx = 0.6f * D.vx + 0.4f * (x - D.lx) / dt; }
        D.lx = x; D.ly = y; D.lt = t;
        if (D.followOpen) { pull_follow(y); return true; }
        // (a finger that landed on the rim reports skewed first samples: it decides at 32 px, as nav.c's recogniser)
        bool rim = 233 - hypotf(D.x0 - 233, D.y0 - 233) < 24;
        if (!D.moved && hypotf(dx, dy) > (rim ? 32 : 16)) {
            D.moved = true;
            if (SL) SL->pressed = -1;
            if (D.toolPress) { const fig_blind_tool_t *t = tool_of(D.m); D.toolPress = false; if (t && t->press) t->press(x, y, false); }
            bool end = !SL || SL->sl.at_bottom || tool_of(D.m);           // (a tool blind has nothing to scroll)                         // nothing more to scroll that way
            if (fabsf(dx) > 1.4f * fabsf(dy) && dx > 0) {                                   // back: it goes up, never sideways
                if (D.depth > 0) D.backLevel = true; else D.followBack = true;               // (in a submenu: a level up)
            } else if (fabsf(dy) >= fabsf(dx)) {
                // up from its handle strip, or from anywhere when its list has no further to go that way: it goes back up
                if (dy < 0 && (D.onHandle || end)) D.followClose = true;
                else if (!tool_of(D.m)) { D.dragOwn = true; if (SL) fig_list_drag(SL, FIG_DRAG_BEGIN, 1, 0); }   // the list scrolls
            }
            D.y0 = y; D.x0 = x;
            dx = dy = 0;
        }
        if (D.followClose) D.p.value = c01(1 + dy / h);
        else if (D.followBack) D.p.value = c01(1 - dx / 300);
        else if (D.dragOwn && SL) fig_list_drag(SL, FIG_DRAG_MOVE, 1, dy);
        return true;
    }
    // the finger lifts
    if (!D.down) return true;
    D.down = false;
    x = D.lx; y = D.ly;                                                 // (a lift carries no position: where it last was)
    int pr = SL ? SL->pressed : -1;
    if (SL) SL->pressed = -1;
    if (D.followOpen || D.followClose || D.followBack) {
        bool keep;
        if (D.followOpen) {
            float u, w, v; phases(D.p.value, &u, &w, &v);
            keep = D.vy > 600 || (D.vy > -600 && v > 0.3f);                  // past 30 % of its travel, or a fling down
        } else if (D.followClose) keep = !(D.p.value < 0.7f || D.vy < -600);
        else keep = !(D.p.value < 0.7f || D.vx > 600);
        bool opening = D.followOpen;
        D.followOpen = D.followClose = D.followBack = false;
        if (keep) { fig_spring_init(&D.p, D.p.value, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.002f); D.p.velocity = 0; fig_spring_to(&D.p, 1); if (opening) tool_opened(); }
        else fig_menu_close();
        return true;
    }
    if (D.backLevel) { D.backLevel = false; if (x - D.x0 > 60 || D.vx > 600) { fig_sfx(FIG_SFX_CLICK); level_to(NULL); } return true; }
    if (D.dragOwn) { if (SL) { fig__drag_v = D.vy; fig_list_drag(SL, FIG_DRAG_END, 1, y - D.y0); } return true; }   // the list flings on
    if (!in_sheet(x, y)) { fig_sfx(FIG_SFX_CLICK); fig_menu_close(); return true; }   // the strip below: closed
    if (tool_of(D.m)) {                                                 // a tool blind: a tap is its tool's (or the handle's)
        const fig_blind_tool_t *t = tool_of(D.m);
        bool on = D.toolPress;
        if (on) { D.toolPress = false; if (t->press) t->press(x, y, false); }
        if (on && t->tap) t->tap(x, y);
        else if (D.onHandle && y >= D.hb.value - HANDLE_H) { fig_sfx(FIG_SFX_CLICK); fig_menu_close(); }
        return true;
    }
    int i = row_at(x, y);
    if (pr != -1 && pr == i) tap_row(i);
    else if (i < 0 && D.onHandle && y >= D.hb.value - HANDLE_H) { fig_sfx(FIG_SFX_CLICK); fig_menu_close(); }   // a tap on the handle
    return true;
}

/// The knob while the blind is down (rotary.c): its rows scroll one a detent (a tool blind takes none).
bool fig__menu_rotary(int detents)
{
    if (!D.live || D.closing || !SL || tool_of(D.m) || SL->n <= 0) return false;
    scaling_list_t *l = &SL->sl;
    if ((detents < 0 && l->at_top) || (detents > 0 && l->at_bottom)) return false;
    sl_step_items(l, detents);
    SL->idle = 0;
    {                                                    // its place on the lights, as a list's (rotary.c)
        extern float fig__list_level(fig_list_t *L); extern void fig__rotary_place(float v);
        float lv = fig__list_level(SL);
        if (lv >= 0) fig__rotary_place(lv);
        extern void fig__touch_begin(void *ctl); fig__touch_begin(SL);   // (and follows it as it moves)
    }
    return true;
}
