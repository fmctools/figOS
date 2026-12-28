// The app launcher (design/round-shell/nav-model.md §7: the Wear OS 6 app grid), raised from the
// face with a swipe up (or the bottom button's press, from anywhere), put away with a pull down at its top.
//
// A · Grid (default): round icons, no names, three a row (the last row's remainder centred), on a sphere with the
// screen's radius: a row at distance d along it from the centre sits at θ = d / 233, y = 233 + 233·sin θ, its icons'
// size and spacing × cos θ; rows dim toward the rims (a multiply toward black, 58 % at the rim row). At the centre an icon
// is 118 px on a 130 px column pitch, rows 128 px apart. Drag 1:1, Android's fling, rubber-band overscroll (120 px)
// springing back (300, 0.82). Start: the first row one step above the centre; end: the last row at the centre with the
// "List view" EdgeButton under it. A tap grows the app out of its icon (fig_nav_open_from); the swipe back shrinks it into
// it. A running app has a progress ring, an app with unread items a count badge (fig_app_t.progress, .badge).
// B · List: an icon and the name a row (A–Z), no container, a "Grid view" button at the end. The choice is kept
// (setting "launcher": "grid" | "list").
//
// Icons are the apps' artwork (ui/app_icon.h): an analytic disc at the exact size and the glyph's masks resampled from
// the nearest made size above, every frame, so nothing is rasterised or cached while the sphere scales them.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fig_os.h"
#include "figos.h"
#include "fig_list.h"
#include "shapes.h"
#include "fig_sheet.h"
#include "widgets.h"

#define C 233.0f
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// the grid's metrics (reference 3, measured; nav-model §3)
#define ISZ 118.0f
#define PX 130.0f
#define V 128.0f
#define RS 233.0f
#define T0 0.549f
#define EDGE_H FIG_EDGE_M          // the EdgeButton, Medium (70 dp)

static bool listMode;

// ----- the entries: every app that opens (an installed watch face that's nothing else has no on_open), then Settings -----

#define MAXE 56                           // every app (48: built-in and installed), Settings, the placeholders
static int nE;
// Debug only, for measuring the grid's scroll (design/os/performance.md): the setting "dbg.grid" N adds N placeholder
// entries after Settings (bin/figos-board set dbg.grid 20; 0 or unset: none, as shipped). Read when the launcher opens.
static int nPh;
static const fig_app_t *ent_app(int i)     // NULL: Settings (or a placeholder)
{
    for (int k = 0; k < fig_app_count(); k++) if (fig_app_at(k)->on_open && i-- == 0) return fig_app_at(k);
    return NULL;
}
static int ent_apps(void) { int n = 0; while (ent_app(n)) n++; return n; }
static int ent_count(void) { int n = ent_apps() + 1 + nPh; return n > MAXE ? MAXE : n; }
static bool ent_ph(int i) { return i > ent_apps(); }
static const char *ent_name(int i)
{
    static char ph[2][16];                 // two: the A–Z sort compares two names
    static int w;
    if (ent_ph(i)) { w ^= 1; snprintf(ph[w], sizeof ph[w], "Entry %02d", i - ent_apps()); return ph[w]; }
    const fig_app_t *a = ent_app(i);
    return a ? a->name : "Settings";
}
static const fig_theme_t *ent_theme(int i) { const fig_app_t *a = ent_app(i); return fig_theme_for_seed(a ? fig_app_seed(a) : fig_system_seed()); }

static void ent_open(int i, float cx, float cy, float r)
{
    if (ent_ph(i)) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(cx, cy, r);
    const fig_app_t *a = ent_app(i);
    if (a) a->on_open();
    else fig_nav_push(&FIG_SCREEN_SETTINGS, FIG_ENTER_PUSH);
    fig_nav_open_from(0, 0, 0);
}

/// Its artwork (ui/app_icon.h), else its own drawing or its glyph on a disc; the Settings entry: the OS's artwork.
static void draw_art(int i, const fig_xf_t *f, float a, float cx, float cy, float size, float dim)
{
    const fig_app_t *app = ent_app(i);
    const fig_theme_t *th = ent_theme(i);
    const float r = size / 2;
    fig__set_theme(th);
    if (app) fig_app_icon_dim(f, a, app, cx, cy, size, dim);
    else if (ent_ph(i) || !fig_app_icon_art(f, a, &FIG_SETTINGS_ICON, cx, cy, size, dim)) {
        fig_color_t bg = th->primary, on = th->onPrimary;
        fig_circle(f, cx, cy, r, fig_rgb(bg.r * dim, bg.g * dim, bg.b * dim), a);
        fig_icon(f, ent_ph(i) ? FIG_ICON_ADD : FIG_ICON_SETTINGS, cx, cy, size * 0.6f, fig_rgb(on.r * dim, on.g * dim, on.b * dim), a);
    }
    fig__set_theme(NULL);
}
static void art_draw(void *ctx, int x, int y) { const fig_xf_t f = { 1, x, y }; draw_art(*(int *)ctx, &f, 1, ISZ / 2, ISZ / 2, ISZ, 1); }
/// An entry's icon: a circle of size px round (cx, cy) through f, at alpha a, dimmed to dim (a multiply toward black);
/// its glyph from the size cache; its state (ring, badge); pressed: the 10 % state layer.
static void draw_icon(int i, const fig_xf_t *f, float a, float cx, float cy, float size, float dim, bool pressed)
{
    const fig_app_t *app = ent_app(i);
    const fig_theme_t *sys = fig_theme();
    float r = size / 2;
    // while the grid moves, its picture (they don't overlap: a row's step is more than an icon's size)
    if (!listMode && gfx_sprite(&nE, (uint32_t)i, (int)ISZ, (int)ISZ, art_draw, &i, FIG_X(f, cx - r), FIG_Y(f, cy - r), size * f->k, size * f->k, 0, FIG_H, a * dim)) shape_clip_round(true);
    else draw_art(i, f, a, cx, cy, size, dim);
    if (pressed) fig_circle(f, cx, cy, r, sys->onSurface, a * FIG_STATE_PRESSED);
    float p = app && app->progress ? app->progress() : -1;
    if (p >= 0) {
        fig_color_t rc = sys->onSurface;
        fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), (r + 6) * f->k, 4 * f->k, -PI_F / 2, -PI_F / 2 + 2 * PI_F * clamp01(p),
                fig_rgb(rc.r * dim, rc.g * dim, rc.b * dim), a);
    }
    int b = app && app->badge ? app->badge() : 0;
    if (b > 0) {
        float bx = cx + r * 0.72f, by = cy - r * 0.72f, br = 15 * (size / ISZ < 0.6f ? 0.6f : size / ISZ);
        fig_color_t tc = sys->tertiary, ink = sys->surfaceContainerLow;
        fig_circle(f, bx, by, br + 3, fig_rgb(0, 0, 0), a);
        fig_circle(f, bx, by, br, fig_rgb(tc.r * dim, tc.g * dim, tc.b * dim), a);
        char s[4];
        snprintf(s, sizeof s, "%d", b > 9 ? 9 : b);
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, s, 0, 1, FIG_TEXT_LEFT);
        if (l) {
            float k = br / 15;
            fig_xf_t g2 = fig_xf_in(f, (fig_xf_t){ k, (bx - 233) * (1 - k), (by - 233) * (1 - k) });   // the label scaled about the badge
            fig_layer(l, &g2, bx - l->box_w / 2, by - l->box_h / 2, ink, a);
        }
    }
}

// ----- A · the grid -----

static struct {
    float v, s0, idle, edgeH;    // scroll px along the sphere; where a drag began; s since it moved; the EdgeButton's height
    bool drag;
    fling_t fl;
    fig_spring_t back;                // overscroll springing back
    bool backOn;
    fig_spring_t ind;                 // the scroll indicator's alpha
    int pressed;
    bool edgePressed;
} G;
static int rows;
// The knob (fig_hw.h): a turn moves a focus ring from app to app in reading order, the grid gliding to keep its row at
// the centre and its name shown under it; the knob's press opens the app in focus (as a tap on it would). A touch
// puts the focus away.
static struct { int at; fig_spring_t v, ring; bool gliding; } K = { -1 };
static float vmax(void) { float m = (rows - 1) * V - T0 * RS; return m > 0 ? m : 0; }
static float rubber(float d) { return 120 * (1 - expf(-d / 260)); }

typedef struct { float x, y, r, dim; bool vis; } geo_t;

static geo_t geo(int i)
{
    int row = i / 3, n = nE - row * 3 < 3 ? nE - row * 3 : 3, c = i % 3;
    float top = G.v < -140 ? -140 : G.v > vmax() + 140 ? vmax() + 140 : G.v;
    float th = (row * V - top) / RS - T0;
    geo_t g = { 0 };
    g.vis = fabsf(th) < PI_F / 2 - 0.02f;
    if (!g.vis) return g;
    float k = cosf(th), xn = (c - (n - 1) / 2.0f) * PX;
    g.x = C + xn * k; g.y = C + RS * sinf(th); g.r = ISZ * k / 2;
    g.dim = 0.58f + 0.42f * (k - 0.45f) / 0.41f;
    g.dim = g.dim < 0 ? 0 : g.dim > 1 ? 1 : g.dim;
    return g;
}

static float edge_target(void)
{
    float lastBottom = 0;
    bool on = false;
    for (int i = (rows - 1) * 3; i < nE; i++) { geo_t g = geo(i); if (g.vis) { on = true; if (g.y + g.r > lastBottom) lastBottom = g.y + g.r; } }
    if (!on) return 0;
    float t = FIG_REF_H - lastBottom - 26;
    return t < 0 ? 0 : t > EDGE_H ? EDGE_H : t;
}

static void grid_reset(bool atEnd)
{
    rows = (nE + 2) / 3;
    G.v = atEnd ? vmax() : 0; G.drag = false; G.fl.on = false; G.backOn = false; G.idle = 9; G.pressed = -1; G.edgePressed = false;
    G.edgeH = edge_target();
    fig_spring_init(&G.ind, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.002f);
    K.at = -1; K.gliding = false;
    fig_spring_init(&K.ring, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.002f);
}

static bool grid_step(float dt)
{
    bool moving = G.drag;
    fig_spring_to(&K.ring, K.at >= 0 ? 1 : 0);
    fig_spring_step(&K.ring, dt);
    if (K.gliding && !G.drag) {
        K.gliding = fig_spring_step(&K.v, dt);
        G.v = K.v.value;
        moving = true;
    } else if (!G.drag) {
        if (G.fl.on) {
            G.v += fling_step(&G.fl, dt);
            moving = true;
            if (G.v < 0 || G.v > vmax()) {
                float vel = fling_velocity(&G.fl);
                G.fl.on = false;
                fig_spring_init(&G.back, G.v, (fig_spring_spec_t){ 300, 0.82f }, 0.3f);
                fig_spring_kick(&G.back, vel * 0.35f);
                G.backOn = true;
            }
        } else if (G.v < 0 || G.v > vmax() || G.backOn) {
            float t = G.v < vmax() / 2 ? 0 : vmax();
            if (!G.backOn) { fig_spring_init(&G.back, G.v, (fig_spring_spec_t){ 300, 0.82f }, 0.3f); G.backOn = true; }
            fig_spring_to(&G.back, t);
            G.backOn = fig_spring_step(&G.back, dt);
            G.v = G.backOn ? G.back.value : t;
            moving = true;
        }
    }
    G.idle = moving ? 0 : G.idle + dt;
    {                                                       // a finger's scroll: a place on the lights, as the knob's (rotary.c)
        extern void fig__touch_lit(void *ctl, float level, bool value, bool changing);
        float m = vmax();
        fig__touch_lit(&G, m > 0 ? (G.v < 0 ? 0 : G.v > m ? 1 : G.v / m) : -1, false, moving && !K.gliding);
    }
    // the EdgeButton follows exactly while scrolling, springs there when still
    float tgt = edge_target();
    if (moving) G.edgeH = tgt;
    else { G.edgeH += (tgt - G.edgeH) * (1 - expf(-dt * 18)); if (fabsf(tgt - G.edgeH) < 0.3f) G.edgeH = tgt; }
    fig_spring_to(&G.ind, vmax() > 0 && G.idle < 2 ? 1 : 0);
    fig_spring_step(&G.ind, dt);
    return moving;
}

static void grid_draw(const fig_xf_t *f, float a)
{
    // the rim rows' circles reach past the glass: what's outside it is never sent, so it isn't filled either
    shape_clip_round(true);
    for (int i = 0; i < nE; i++) {
        geo_t g = geo(i);
        if (!g.vis || g.r < 2) continue;
        float grow = i == K.at ? 1 + 0.08f * K.ring.value : 1;
        draw_icon(i, f, a, g.x, g.y, 2 * g.r * grow, g.dim, G.pressed == i);
        if (i == K.at && K.ring.value > 0.01f) {             // the focus ring, just outside the icon
            fig_color_t rc = fig_theme()->onSurface;
            fig_gfx_arc(FIG_X(f, g.x), FIG_Y(f, g.y), (g.r * grow + 9) * f->k, 5 * f->k, 0, 2 * PI_F, rc, a * K.ring.value);
        }
    }
    shape_clip_round(false);
    if (K.at >= 0 && K.ring.value > 0.01f) {                // its name, under it, at the glass's bottom
        geo_t g = geo(K.at);
        if (g.vis) {
            const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, ent_name(K.at), 300, 1, FIG_TEXT_CENTER);
            if (nl) {
                float w = nl->box_w + 2 * FIG_PAD_BUTTON, h = nl->box_h + FIG_SPACE_M, y = FIG_REF_H - 64 - h;
                fig_rrect(f, C - w / 2, y, w, h, h / 2, fig_theme()->surfaceContainerHigh, a * K.ring.value);
                fig_layer(nl, f, C - nl->box_w / 2, y + (h - nl->box_h) / 2, fig_theme()->onSurface, a * K.ring.value);
            }
        }
    }
    // "List view": the EdgeButton, its label above a three-bar icon (reference 3)
    fig_edge_button_stacked(f, a, G.edgeH * (1 - K.ring.value), FIG_ICON_LIST, "List view", false, G.edgePressed);
    float m = vmax();
    if (m > 0) {
        float pos = clamp01(G.v / m), size = FIG_REF_H / (m + FIG_REF_H);
        fig_scroll_indicator(f, a * clamp01(G.ind.value), pos, size < 0.15f ? 0.15f : size);
    }
}

static int grid_hit(float x, float y)
{
    for (int i = 0; i < nE; i++) { geo_t g = geo(i); if (g.vis && hypotf(x - g.x, y - g.y) <= g.r + 4) return i; }
    return -1;
}

static bool on_edge(float x, float y) { return G.edgeH > 40 && fig_edge_button_hit(G.edgeH, x, y); }

// ----- B · the list -----

static fig_list_t *L;                     // PSRAM
static int order[MAXE];                   // list row → entry (A–Z); the last row is an empty spacer the EdgeButton takes
static float listEdgeH;                   // "Grid view": the EdgeButton revealed under the last row
static bool listEdgePressed;

static float list_edge_target(void)
{
    // the space under the last app's row, minus 26 px (as ScreenScaffold reveals an EdgeButton), up to Medium
    for (int k = 0; k < L->sl.nvis; k++)
        if (L->sl.vis[k].index == L->n - 2) {
            float t = FIG_REF_H - (L->sl.vis[k].y + L->sl.vis[k].h) - 26;
            return t < 0 ? 0 : t > FIG_EDGE_M ? FIG_EDGE_M : t;
        }
    for (int k = 0; k < L->sl.nvis; k++) if (L->sl.vis[k].index == L->n - 1) return FIG_EDGE_M;
    return 0;
}

static int listFocus = -1;                                       // the row the knob brought to the middle (−1: none)
static float listFocusT;                                         // s since the knob last turned it
static void list_item(fig_list_t *l, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    if (i == l->n - 1) return;                                   // the spacer under the EdgeButton
    int e = order[i];
    if (i == listFocus && listFocusT < 4) fig_rrect(f, 0, 0, w, h, h / 2, th->surfaceContainerHigh, a);   // the knob's row
    if (pressed) fig_rrect(f, 0, 0, w, h, h / 2, th->onSurface, a * FIG_STATE_PRESSED);
    draw_icon(e, f, a, 34 + 40, h / 2, 80, 1, false);
    const fig_app_t *app = ent_app(e);
    int b = app && app->badge ? app->badge() : 0;
    float p = app && app->progress ? app->progress() : -1;
    char st[32] = "";
    if (b > 0) snprintf(st, sizeof st, b == 1 ? "1 needs you" : "%d need you", b);
    else if (p >= 0) snprintf(st, sizeof st, "Running");
    const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, ent_name(e), w - 140, 1, FIG_TEXT_LEFT);
    float nh = nl ? nl->box_h : 30;
    const fig_text_layer_t *sl = st[0] ? fig_text_layer(&FIG_TYPE_BODY_SMALL, st, w - 140, 1, FIG_TEXT_LEFT) : NULL;
    float total = nh + (sl ? sl->box_h + 2 : 0), top = h / 2 - total / 2;
    if (nl) fig_layer(nl, f, 34 + 80 + 18, top, th->onSurface, a);
    if (sl) fig_layer(sl, f, 34 + 80 + 18, top + nh + 2, b > 0 ? th->tertiary : th->onSurfaceVariant, a);
}

static void list_reset(bool atEnd)
{
    if (!L) L = fig_list_alloc();
    if (!L) return;
    int n = 0;
    for (int i = 0; i < nE; i++) order[n++] = i;
    for (int i = 1; i < n; i++)                                  // A–Z (a few entries: insertion sort)
        for (int j = i; j > 0 && strcasecmp(ent_name(order[j - 1]), ent_name(order[j])) > 0; j--) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    // r0: no container is drawn, but the chord fit (list.c) keeps the row, its icon first, inside the glass at the edges
    for (int i = 0; i < n; i++) { L->h[i] = 96; L->w[i] = FIG_ROW_W; L->r0[i] = 48; }
    L->h[n] = (int16_t)(FIG_EDGE_M + 36); L->w[n] = FIG_ROW_W; L->r0[n] = 0;   // the room the "Grid view" EdgeButton takes (+ 26 + the gap)
    L->n = n + 1;
    L->draw = list_item;
    fig_list_reset(L, 72, 0, atEnd);
    sl_layout(&L->sl);
    listEdgeH = list_edge_target();
    listEdgePressed = false;
}

// ----- the screen -----

static void set_mode(bool list, bool atEnd)
{
    listMode = list;
    settings_set("launcher", list ? "list" : "grid");
    if (list) list_reset(atEnd); else grid_reset(atEnd);
}

static void l_enter(void)
{
    char v[8] = "";
    nPh = settings_get("dbg.grid", v, sizeof v) ? atoi(v) : 0;
    nPh = nPh < 0 ? 0 : nPh;
    nE = ent_count();
    listMode = settings_get("launcher", v, sizeof v) && !strcmp(v, "list");
    if (listMode) list_reset(false); else grid_reset(false);
}

static void l_step(float dt)
{
    if (!listMode) { extern void fig__list_moves(bool on); fig__list_moves(grid_step(dt)); fig_nav_scroll_away(G.v); return; }   // TimeText scrolls away with the first row
    if (!L) return;
    listFocusT += dt;
    bool moving = L->sl.dragging || L->sl.fling.on;
    fig_list_step(L, dt);
    sl_layout(&L->sl);
    float t = list_edge_target();
    if (moving) listEdgeH = t;
    else { listEdgeH += (t - listEdgeH) * (1 - expf(-dt * 18)); if (fabsf(t - listEdgeH) < 0.3f) listEdgeH = t; }
}
static void l_draw(const fig_xf_t *f, float a)
{
    if (!listMode) { grid_draw(f, a); return; }
    if (!L) return;
    fig_list_draw(L, f, a);
    fig_edge_button_stacked(f, a, listEdgeH, FIG_ICON_APPS, "Grid view", false, listEdgePressed);
}

static void l_press(float x, float y, bool down)
{
    if (listMode) {
        if (!L) return;
        if (down) listFocus = -1;
        listEdgePressed = down && listEdgeH > 40 && fig_edge_button_hit(listEdgeH, x, y);
        fig_list_press(L, x, y, down && !listEdgePressed);
        if (L->pressed == L->n - 1) L->pressed = -1;
        return;
    }
    if (down) K.at = -1;
    G.edgePressed = down && on_edge(x, y);
    if (down && G.fl.on && !G.edgePressed) {       // a finger stops the glide; a fast one's lift is no tap (fig_list_press)
        extern void fig__nav_tap_off(void);
        float v = fling_velocity(&G.fl);
        G.fl.on = false;
        if (fabsf(v) > FIG_GLIDE_TAP) { G.pressed = -1; fig__nav_tap_off(); return; }
    }
    G.pressed = down && !G.edgePressed ? grid_hit(x, y) : -1;
}

int fig__launcher_focus(void) { return listMode ? -1 : K.at; }

/// The list's row nearest the middle of the glass (−1: none).
static int list_middle(void)
{
    if (!L) return -1;
    sl_layout(&L->sl);
    int best = -1; float bd = 1e9f;
    for (int k = 0; k < L->sl.nvis; k++) {
        int i = L->sl.vis[k].index;
        if (i >= L->n - 1) continue;                            // (the spacer)
        float dy = fabsf(L->sl.vis[k].y + L->sl.vis[k].h / 2 - FIG_REF_H / 2);
        if (dy < bd) { bd = dy; best = i; }
    }
    return best;
}

static bool l_rotary(int d)
{
    if (listMode) {                                         // the list: one row a detent, the row reaching the middle lit
        if (!L) return false;
        scaling_list_t *l = &L->sl;
        d = fig_rotary_for(d, L->n - 1);
        int at = listFocus >= 0 && listFocusT < 4 ? listFocus : list_middle();
        int to = at < 0 ? 0 : at + d;
        if (to < 0) to = 0;
        if (to > L->n - 2) to = L->n - 2;
        if (at >= 0 && to == at) return false;              // an end: a bump
        sl_step_items(l, to - (at < 0 ? 0 : at));
        L->idle = 0;
        listFocus = to; listFocusT = 0;
        extern void fig__rotary_place(float v);
        extern void fig__leds_tint(uint32_t rgb);
        extern uint32_t fig__leds_app_rgb(const fig_app_t *app);
        fig__rotary_place(L->n > 2 ? to / (float)(L->n - 2) : 0);
        const fig_app_t *fa = ent_app(order[to]);
        fig__leds_tint(fa ? fig__leds_app_rgb(fa) : 0xFFEBD1);
        fig_sfx(FIG_SFX_CLICK);
        return true;
    }
    d = fig_rotary_for(d, nE);                           // (a few apps: a click an app)
    int at = K.at < 0 ? (d > 0 ? 0 : nE - 1) : K.at + d;
    if (K.at < 0 && G.v > 1) {                              // the first turn starts from the row at the centre
        int row = (int)roundf((G.v + T0 * RS) / V);
        at = row * 3 + (d > 0 ? 0 : 2);
    }
    if (at < 0 || at >= nE) { if (K.at < 0) return false; at = at < 0 ? 0 : nE - 1; if (at == K.at) return false; }
    K.at = at;
    float tv = (at / 3) * V - T0 * RS;                      // its row at the centre (the ends clamp as a drag's do)
    tv = tv < 0 ? 0 : tv > vmax() ? vmax() : tv;
    if (!K.gliding) fig_spring_init(&K.v, G.v, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);
    fig_spring_to(&K.v, tv);
    K.gliding = true; G.fl.on = false; G.backOn = false;
    fig_sfx(FIG_SFX_CLICK);
    extern void fig__rotary_place(float v);
    extern void fig__leds_tint(uint32_t rgb);
    fig__rotary_place(nE > 1 ? at / (float)(nE - 1) : 0);
    const fig_app_t *fa = ent_app(at);                     // the lights take the colour of the app in focus
    extern uint32_t fig__leds_app_rgb(const fig_app_t *app);
    fig__leds_tint(fa ? fig__leds_app_rgb(fa) : 0xFFEBD1);   // (Settings: the system's warm white)
    return true;
}

/// The knob's press (the top button) with an app in focus: it opens, grown out of its icon.
static bool l_top_press(void)
{
    if (listMode) {                                          // the list: the knob's row opens
        if (listFocus < 0 || listFocusT >= 4 || listFocus >= L->n - 1) return false;
        int e = order[listFocus];
        listFocus = -1;
        ent_open(e, 34 + 40 + 26, FIG_REF_H / 2, 40);
        return true;
    }
    if (K.at < 0) return false;
    geo_t g = geo(K.at);
    int i = K.at;
    K.at = -1;
    ent_open(i, g.x, g.y, g.r);
    return true;
}

static void l_tap(float x, float y)
{
    if (listMode) {
        if (!L) return;
        if (listEdgeH > 40 && fig_edge_button_hit(listEdgeH, x, y)) { fig_sfx(FIG_SFX_CLICK); set_mode(false, true); return; }
        int i = fig_list_hit(L, x, y);
        if (i < 0 || i == L->n - 1) return;
        ent_open(order[i], 34 + 40 + 26, y, 40);                // (about where its icon is)
        return;
    }
    if (on_edge(x, y)) { fig_sfx(FIG_SFX_CLICK); set_mode(true, true); return; }
    int i = grid_hit(x, y);
    if (i < 0) return;
    geo_t g = geo(i);
    ent_open(i, g.x, g.y, g.r);
}

static bool l_drag(int phase, int axis, float dx, float dy, float v)
{
    if (listMode) return L ? fig_sheet_drag(&FIG_SCREEN_LAUNCHER, L, phase, axis, dy) : false;
    if (phase == FIG_DRAG_BEGIN) {
        if (axis != 1) return false;
        if (dy > 0 && G.v <= 0.5f) { fig_nav_grab(FIG_GRAB_RISE, &FIG_SCREEN_LAUNCHER, C, 0); return false; }   // at the top: put away
        G.drag = true; G.s0 = G.v; G.fl.on = false; G.backOn = false; G.pressed = -1; G.edgePressed = false; K.gliding = false;
        { extern void fig__touch_begin(void *ctl); fig__touch_begin(&G); }
        return true;
    }
    float x = G.s0 - dy, m = vmax();
    G.v = x < 0 ? -rubber(-x) : x > m ? m + rubber(x - m) : x;
    if (phase == FIG_DRAG_END) {
        G.drag = false;
        if (fabsf(v) >= 50 && G.v >= 0 && G.v <= m) fling_start(&G.fl, -v, 2.0f);
    }
    return true;
}

const fig_screen_t FIG_SCREEN_LAUNCHER = { .name = "apps", .time = true, .enter = l_enter, .step = l_step, .draw = l_draw,
                                         .press = l_press, .tap = l_tap, .drag = l_drag, .rotary = l_rotary, .top_press = l_top_press };
