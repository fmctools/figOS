// The home: the root of the stack, a horizontal pager (design/round-shell/nav-model.md §3 and §6): [notifications | watch face | tile | tile …]. On the face a swipe right shows the notifications (left
// of it), a swipe left the tiles (Timer, Weather: one per app with a fig_tile_t, in the order apps register); swipe up,
// on the face or any tile: the app list; swipe down on the face: quick settings. The pager follows the finger with rubber-banding past its ends and settles
// on spring (1, 400); a fling over 600 px/s goes one page. The page indicator shows at 6 o'clock while paging and for
// 0.6 s after (the face's bottom arc fades out under it). Home from another page zooms the face in (1.08 → 1, the home
// motion's zoom); home on the face nudges it (0.94 → 1).
//
// The notifications list (Wear's notification cards: the app's icon and name, the time, the title, the text) is a
// TransformingLazyColumn with "Clear all" as its EdgeButton at the end; a tap opens the app (Wear OS push), or the whole
// text of a phone's; a swipe right on a card dismisses it (left is the face); empty: a bell and "No notifications". A notification arriving
// while the list shows keeps the card you're looking at where it is (the new one goes above it). The face shows a
// tertiary dot at 9 o'clock while some are unread.
#include "sem.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fig_os.h"
#include "curved_text.h"
#include "esp_heap_caps.h"
#include "fig_home.h"
#include "fig_notify.h"
#include "figos.h"
#include "fig_list.h"
#include "net.h"
#include "shapes.h"
#include "widgets.h"

#define C 233.0f
#define W ((float)FIG_REF_W)   // (the 466 reference space: fig_gfx.h)
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

extern const fig_screen_t FIG_SCREEN_FACE;

// ----- the pager's state -----

#define EDGE_S 112.0f                 // EdgeButton Small (56 dp): "Clear all", the tiles' buttons

static struct {
    fig_spring_t pos;                     // the page, fractional while it moves
    int page;                         // where it goes
    bool dragging;
    float d0;                         // the page where a drag began
    float pindT;                      // s since the pager last moved (the indicator stays 0.6 s)
    fig_spring_t pindA;                   // the page indicator's alpha
    fig_spring_t zoom, bounce;            // home from another page (0 → 1), home on the face (0.94 → 1)
    float downX, downY;               // where the finger went down (a card's swipe)
    int pressed;                      // 1: the page's EdgeButton
    // a notification card swiped right
    int swipe;                        // its list item (−1: none)
    uint32_t swipeId;
    float swipeDx;
    bool swipeDrag, swipeGo;
    fig_spring_t swipeX;
    double backAt;                    // after Clear all: back to the face then (s, fig_now)
} P = { .page = FIG_PAGE_FACE, .swipe = -1 };
static bool inited;

#define HOME_MAX_TILES 48
static uint32_t tile_order_hash(const fig_app_t *app)
{
    uint32_t h = 2166136261u;
    if (app && app->id) for (const unsigned char *p = (const unsigned char *)app->id; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}
static void tile_order_key(const fig_app_t *app, char key[16])
{
    snprintf(key, 16, "tp%08lx", (unsigned long)tile_order_hash(app));
}
static int tile_order_value(const fig_app_t *app)
{
    char key[16], value[12];
    tile_order_key(app, key);
    if (settings_get(key, value, sizeof value) && atoi(value) > 0) return atoi(value);
    int fallback = 0;
    for (int i = 0; i < fig_app_count(); i++) if (fig_app_at(i) == app) { fallback = i; break; }
    return 10000 + fallback;
}
bool fig__home_can_page(const fig_app_t *app) { return app && app->tile && app->tile->draw; }
static int tile_collect(const fig_app_t **out)
{
    int n = 0;
    for (int i = 0; i < fig_app_count() && n < HOME_MAX_TILES; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (fig__home_can_page(a)) out[n++] = a;
    }
    // Stable insertion sort: saved positions first; unconfigured tiles retain registration order.
    for (int i = 1; i < n; i++) {
        const fig_app_t *a = out[i];
        int av = tile_order_value(a);
        int j = i;
        while (j > 0 && tile_order_value(out[j - 1]) > av) { out[j] = out[j - 1]; j--; }
        out[j] = a;
    }
    return n;
}
// The pages the user keeps, in order: the apps' ids, comma separated, in the setting "pages". Never changed: every
// app with a tile, as before. "-": none. An app that's gone (uninstalled) is skipped.
static int page_collect(const fig_app_t **out)
{
    const fig_app_t *all[HOME_MAX_TILES];
    int na = tile_collect(all), n = 0;
    static char saved[HOME_MAX_TILES * 34];
    if (!settings_get("pages", saved, sizeof saved)) {
        for (int i = 0; i < na; i++) out[n++] = all[i];
        return n;
    }
    for (const char *id = saved; *id && n < HOME_MAX_TILES; ) {
        size_t len = strcspn(id, ",");
        for (int i = 0; i < na; i++)
            if (strlen(all[i]->id) == len && !memcmp(all[i]->id, id, len)) { out[n++] = all[i]; break; }
        id += len;
        if (*id == ',') id++;
    }
    return n;
}
static bool page_save(const fig_app_t **list, int n)
{
    static char s[HOME_MAX_TILES * 34];
    strcpy(s, "-");
    size_t at = 0;
    for (int i = 0; i < n && at < sizeof s; i++) at += snprintf(s + at, sizeof s - at, "%s%s", i ? "," : "", list[i]->id);
    return settings_set("pages", s);
}
static int ntiles(void)
{
    const fig_app_t *list[HOME_MAX_TILES];
    return page_collect(list);
}
static const fig_app_t *tile_app(int k)
{
    const fig_app_t *list[HOME_MAX_TILES];
    int n = page_collect(list);
    return k >= 0 && k < n ? list[k] : NULL;
}
const fig_app_t *fig__home_page_app(int page) { return tile_app(page - 1); }
int fig__home_tile_position(const fig_app_t *app)
{
    const fig_app_t *list[HOME_MAX_TILES];
    int n = page_collect(list);
    for (int i = 0; i < n; i++) if (list[i] == app) return i + 1;
    return 0;
}
bool fig__home_tile_position_set(const fig_app_t *app, int page)
{
    if (!fig__home_can_page(app)) return false;
    const fig_app_t *list[HOME_MAX_TILES];
    int n = page_collect(list), from = fig__home_tile_position(app) - 1, to = page - 1;
    if (to < 0 || to > n || to >= HOME_MAX_TILES) return false;
    if (to == n) {                                   // add (an app has one page at most)
        if (from >= 0) return false;
        n++;
    } else if (from >= 0) list[from] = list[to];     // already on a page: the two change places
    list[to] = app;
    return page_save(list, n);
}
bool fig__home_tile_replace(const fig_app_t *app, int page)
{
    if (!fig__home_can_page(app)) return false;
    const fig_app_t *list[HOME_MAX_TILES];
    int n = page_collect(list), from = fig__home_tile_position(app) - 1, to = page - 1;
    if (to < 0 || to >= n || to == from) return false;
    list[to] = app;                                  // the one that was there loses its page
    if (from >= 0) { memmove(&list[from], &list[from + 1], (size_t)(n - 1 - from) * sizeof list[0]); n--; }
    return page_save(list, n);
}
bool fig__home_tile_remove(const fig_app_t *app)
{
    const fig_app_t *list[HOME_MAX_TILES];
    int n = page_collect(list), from = fig__home_tile_position(app) - 1;
    if (from < 0) return false;
    memmove(&list[from], &list[from + 1], (size_t)(n - 1 - from) * sizeof list[0]);
    return page_save(list, n - 1);
}
static int npages(void) { return 3 + ntiles(); }        // notifications, face, the tiles, "Add a widget"
static int add_page(void) { return npages() - 1; }
int fig__home_tiles(void) { return ntiles(); }

static void init(void)
{
    if (inited) return;
    inited = true;
    fig_spring_init(&P.pos, FIG_PAGE_FACE, (fig_spring_spec_t){ 400, 1 }, 0.0005f);    // the face pager: spring (1, 400)
    fig_spring_init(&P.pindA, 0, (fig_spring_spec_t){ 400, 1 }, 0.002f);
    fig_spring_init(&P.zoom, 1, FIG_SPRING_WEAR_STANDARD_SLOW_SPATIAL, 0.0005f);     // the home motion's zoom (1, 260)
    fig_spring_init(&P.bounce, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.0005f);
    fig_spring_init(&P.swipeX, 0, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.3f);
    P.pindT = 9;
}

int fig__home_page(void) { init(); return (int)roundf(P.pos.value); }
bool fig__home_paging(void) { init(); return P.dragging || fig_spring_moving(&P.pos); }

static void go_page(int i, bool now)
{
    if (i < 0) i = 0;
    if (i > npages() - 1) i = npages() - 1;
    if (!now && i != P.page) P.pindT = 0;
    P.page = i;
    fig_spring_to(&P.pos, i);
    if (now) fig_spring_snap(&P.pos, i);
    if (i == FIG_PAGE_NOTES) fig_notes_seen();
}

void fig__home_reset(void)
{
    init();
    fig__face_leave();
    P.dragging = false; P.swipe = -1; P.swipeDrag = false;
    go_page(FIG_PAGE_FACE, true);
    fig_spring_snap(&P.zoom, 1); fig_spring_snap(&P.bounce, 1);
    P.pindT = 9; fig_spring_snap(&P.pindA, 0);
}

void fig__home_press(void)
{
    init();
    if (fig__home_page() != FIG_PAGE_FACE || P.dragging) {
        fig__home_reset();
        fig_spring_snap(&P.zoom, 0); fig_spring_to(&P.zoom, 1);
        return;
    }
    fig_spring_snap(&P.bounce, 0.94f); fig_spring_to(&P.bounce, 1);
}

// ----- the watch face: face.c (the faces, their complications, the picker and the editor) -----

// ----- the notifications list -----

static fig_list_t *NL;                // PSRAM
static uint32_t *nid;                 // FIG_LIST_MAX: each item's notification id (0: the header or the spacer)
static uint32_t notesVer = (uint32_t)-1;

#define CARD_IN 28.0f                 // the card's side padding (14 dp)
#define CARD_TW (FIG_ROW_W - 2 * CARD_IN)   // its text's width

static float card_height(const fig_note_t *n)
{
    const fig_text_layer_t *ti = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, n->title, CARD_TW, 2, FIG_TEXT_LEFT);
    const fig_text_layer_t *tx = n->text[0] ? fig_text_layer(&FIG_TYPE_BODY_MEDIUM, n->text, CARD_TW, 2, FIG_TEXT_LEFT) : NULL;
    return 24 + 36 + 8 + (ti ? ti->box_h : 34) + (tx ? 4 + tx->box_h : 0) + 24;
}

static void app_icon(const fig_app_t *app, const fig_xf_t *f, float a, float cx, float cy, float size)
{
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    fig_app_icon(f, a, app, cx, cy, size);
    fig__set_theme(NULL);
}

static void note_item(fig_list_t *L, int i, const fig_xf_t *f0, float a, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f0, a, "Notifications", w / 2, 32); return; }
    int k = fig_note_find(nid[i]);
    const fig_note_t *n = fig_note_at(k);
    if (!n) return;
    fig_xf_t g = *f0;
    if (i == P.swipe) {                                          // swiped right: it follows the finger and fades
        float dx = P.swipeDrag ? P.swipeDx : P.swipeX.value;
        g = fig_xf_in(f0, (fig_xf_t){ 1, dx, 0 });
        a *= clamp01(1 - fabsf(dx) / W);
    }
    const fig_xf_t *f = &g;
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    // the header row: the app's icon and name, the time on the right
    app_icon(n->app, f, a, CARD_IN + 18, 24 + 18, 36);
    char when[16];
    fig_note_when(n, when, sizeof when);
    const fig_text_layer_t *wl = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, when, 0, 1, FIG_TEXT_LEFT);
    float ww = wl ? wl->box_w : 0;
    if (wl) fig_layer(wl, f, w - CARD_IN - ww, 24 + 18 - wl->box_h / 2, th->onSurfaceVariant, a);
    const fig_text_layer_t *an = fig_text_layer(&FIG_TYPE_TITLE_SMALL, n->app ? n->app->name : "System", w - 2 * CARD_IN - 46 - ww - 12, 1, FIG_TEXT_LEFT);
    if (an) fig_layer(an, f, CARD_IN + 46, 24 + 18 - an->box_h / 2, th->onSurface, a);
    // the title and the text
    float y = 24 + 36 + 8;
    const fig_text_layer_t *ti = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, n->title, CARD_TW, 2, FIG_TEXT_LEFT);
    if (ti) { fig_layer(ti, f, CARD_IN, y, th->onSurface, a); y += ti->box_h + 4; }
    if (n->text[0]) fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, n->text, CARD_TW, 2, FIG_TEXT_LEFT), f, CARD_IN, y, th->onSurfaceVariant, a);
}

/// Lays the list out again from the kept notifications. keep: the card at the anchor stays where it is (a new one
/// above it doesn't push it down), else from the top.
static void notes_build(bool keep)
{
    if (!NL) NL = fig_list_alloc();
    if (!nid) nid = heap_caps_calloc(FIG_LIST_MAX, sizeof *nid, MALLOC_CAP_SPIRAM);
    if (!NL || !nid) return;
    // what to keep: the card at the anchor (or, with the header there, the first card under it) and its slot's edge
    uint32_t keepId = 0; float edge = 0; bool up = false;
    if (keep && NL->n > 1) {
        int an = NL->sl.anchor;
        edge = NL->sl.anchor_edge; up = NL->sl.anchor_up;
        if (an == 0 && !up) { an = 1; edge += NL->h[0] + NL->sl.spacing; }
        if (an >= 1 && an < NL->n) keepId = nid[an];
    }
    int n = fig_notes_count();
    NL->n = 0;
    nid[0] = 0; NL->h[0] = FIG_LIST_HEADER_H; NL->w[0] = FIG_LIST_HEADER_W; NL->r0[0] = 0; NL->n = 1;
    for (int i = 0; i < n && NL->n < FIG_LIST_MAX - 1; i++) {
        const fig_note_t *no = fig_note_at(i);
        int it = NL->n++;
        nid[it] = no->id; NL->h[it] = (int16_t)card_height(no); NL->w[it] = FIG_ROW_W; NL->r0[it] = FIG_RADIUS_L;
    }
    fig_list_footer(NL, -1, "Clear all", true);                 // the list's action: its footer (EdgeButton)
    NL->draw = note_item;
    fig_list_reset(NL, FIG_LIST_PAD_TOP, 0, false);
    if (keepId) {
        int at = -1;
        for (int i = 1; i < NL->n; i++) if (nid[i] == keepId) at = i;
        if (at > 0) { NL->sl.anchor = at; NL->sl.anchor_edge = edge; NL->sl.anchor_up = up; sl_scroll_by(&NL->sl, 0); }
    }
    sl_layout(&NL->sl);
    notesVer = fig_notes_version();
    P.swipe = -1;
}

static void notes_step(float dt, bool showing)
{
    if (fig_notes_version() != notesVer) notes_build(showing && fig__home_page() == FIG_PAGE_NOTES);
    if (!NL) return;
    // a swiped card: off to the right, then it's dismissed (the list closes up)
    if (P.swipe >= 0 && !P.swipeDrag) {
        fig_spring_step(&P.swipeX, dt);
        if (!fig_spring_moving(&P.swipeX)) {
            if (P.swipeGo) { int k = fig_note_find(P.swipeId); P.swipe = -1; fig_note_dismiss(k); notes_build(true); }
            else P.swipe = -1;
        }
    }
    fig_list_step(NL, dt);
}

static void notes_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!fig_notes_count() || !NL) {
        fig_icon(f, FIG_ICON_NOTIFICATIONS, C, 198, 56, th->onSurfaceVariant, a);
        fig_text_c(&FIG_TYPE_BODY_LARGE, "No notifications", f, C, 242, th->onSurfaceVariant, a);
        return;
    }
    fig_list_draw(NL, f, a);
}

static void notes_tap(float x, float y)
{
    if (!fig_notes_count() || !NL) return;
    int i = fig_list_hit(NL, x, y);
    if (i == FIG_LIST_FOOTER) {
        fig_sfx(FIG_SFX_CLICK);
        fig_notes_clear();
        P.backAt = fig_now() + 0.4;                              // the empty state shows, then the face by itself
        return;
    }
    if (i < 1 || i >= NL->n) return;
    int k = fig_note_find(nid[i]);
    if (k < 0) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_note_open(k);                                            // its app (pushed over the home), and it's gone; or its whole text
}

// ----- tiles: the Wear tile's primary layout (title slot, main slot, EdgeButton) -----

static const char *tile_button(const fig_app_t *app, int *icon)
{
    *icon = -1;
    return app->tile->button ? app->tile->button(icon) : NULL;
}

static void tile_draw(int k, const fig_xf_t *f, float a)
{
    const fig_app_t *app = tile_app(k);
    if (!app) return;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    FIG_SEM({ char nm[40]; snprintf(nm, sizeof nm, "the tile of %s", app->id); host_sem_box_push(nm, FIG_X(f, 0), FIG_Y(f, 110), FIG_X(f, FIG_REF_W), FIG_Y(f, 340)); });
    app->tile->draw(f, a);
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    FIG_SEM(host_sem_box_pop());
    // the title slot: the app's icon (40 px) and the title, centred under TimeText
    const char *title = app->tile->title ? app->tile->title : app->name;
    const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, title, 0, 1, FIG_TEXT_LEFT);
    float tw = tl ? tl->box_w : 0, x0 = C - (40 + 10 + tw) / 2;
    app_icon(app, f, a, x0 + 20, 78, 40);
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    if (tl) fig_layer(tl, f, x0 + 50, 78 - tl->box_h / 2, th->onSurface, a);
    int icon;
    const char *label = tile_button(app, &icon);
    if (label) fig_edge_button(f, a, EDGE_S, icon, label, false, P.pressed == 1);
    fig__set_theme(NULL);
}

static void tile_tap(int k, float x, float y)
{
    const fig_app_t *app = tile_app(k);
    if (!app) return;
    int icon;
    const char *label = tile_button(app, &icon);
    // the app's handlers make their own click; the OS's defaults (its on_open) make one here
    if (label && fig_edge_button_hit(EDGE_S, x, y)) {
        if (app->tile->on_button) app->tile->on_button();
        else if (app->on_open) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, FIG_REF_H - EDGE_S / 2, 56); app->on_open(); }
        return;
    }
    if (app->tile->tap) app->tile->tap(x, y);
    else if (app->on_open) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, C, 120); app->on_open(); }
}

// ----- the screen -----

static bool page_has_time(int i) { return i != FIG_PAGE_FACE; }

static float home_time_alpha(void)
{
    float p = P.pos.value;
    int r = (int)roundf(p);
    float d = fabsf(p - r);
    return page_has_time(r) ? clamp01(1 - d * 4) : 0;
}

static void home_enter(void) { init(); }

static void home_step(float dt)
{
    init();
    bool moving = fig_spring_step(&P.pos, dt) || P.dragging;
    if (moving) P.pindT = 0; else P.pindT += dt;
    fig_spring_to(&P.pindA, P.dragging || moving || P.pindT < 0.6f ? 1 : 0);
    fig_spring_step(&P.pindA, dt);
    fig_spring_step(&P.zoom, dt);
    fig_spring_step(&P.bounce, dt);
    int pg = fig__home_page();
    if (pg > npages() - 1) go_page(npages() - 1, true);
    fig__face_step(dt, fig_nav_top() == &FIG_SCREEN_FACE && !fig_nav_moving() && pg == FIG_PAGE_FACE && !moving);
    bool notesVisible = fabsf(P.pos.value - FIG_PAGE_NOTES) < 1;
    notes_step(dt, notesVisible);
    if (pg == FIG_PAGE_NOTES && !moving) fig_notes_seen();
    if (pg != FIG_PAGE_NOTES || !fig_notes_count()) fig_nav_scroll_away(0);   // only the list scrolls TimeText away
    if (P.backAt > 0 && fig_now() >= P.backAt) {
        P.backAt = 0;
        if (fig_nav_depth() == 1 && fig__home_page() == FIG_PAGE_NOTES && !fig_notes_count()) go_page(FIG_PAGE_FACE, false);
    }
}

#define ADD_Y 205
#define ADD_R 70
static void add_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, C, ADD_Y, ADD_R, th->primaryContainer, a);
    fig_circle(f, C, ADD_Y, 7, th->onPrimaryContainer, a);              // the plus: two round-ended bars
    for (int k = -30; k <= 30; k += 3) {
        fig_circle(f, C + k, ADD_Y, 7, th->onPrimaryContainer, a);
        fig_circle(f, C, ADD_Y + k, 7, th->onPrimaryContainer, a);
    }
    const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, "Add a widget", 0, 1, FIG_TEXT_LEFT);
    if (tl) fig_layer(tl, f, C - tl->box_w / 2, 310, th->onSurface, a);
}

static void draw_page(int i, const fig_xf_t *f, float a, float arcA)
{
    (void)arcA;
    if (i == FIG_PAGE_NOTES) notes_draw(f, a);
    else if (i == FIG_PAGE_FACE) fig__face_draw(f, a);
    else if (i == add_page()) add_draw(f, a);
    else tile_draw(i - 2, f, a);
}

static void home_draw(const fig_xf_t *f, float a)
{
    float p = P.pos.value, ind = clamp01(P.pindA.value);
    int n = npages();
    for (int i = 0; i < n; i++) {
        float d = i - p;
        if (fabsf(d) >= 1) continue;
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, d * W, 0 });
        float pa = a;
        if (i == FIG_PAGE_FACE && (fig_spring_moving(&P.zoom) || fig_spring_moving(&P.bounce) || P.zoom.value < 1)) {
            // home: the face zooms in from 1.08 and comes up from black; on the face, the nudge
            float z = clamp01(P.zoom.value);
            g = fig_xf_in(&g, (fig_xf_t){ P.bounce.value * (1.08f - 0.08f * z), 0, 0 });
            pa *= clamp01(z * 1.4f);
        }
        draw_page(i, &g, pa, 1 - ind);
    }
    if (ind > 0.004f) fig_page_indicator(f, a * ind, n, p);
}

static void home_press(float x, float y, bool down)
{
    if (down) { P.downX = x; P.downY = y; }
    int pg = fig__home_page();
    P.pressed = 0;
    if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) {
        fig_list_press(NL, x, y, down);
        if (NL->pressed == 0) NL->pressed = -1;
    } else if (pg == FIG_PAGE_FACE && !fig__home_paging()) {
        fig__face_press(x, y, down);
    } else if (pg >= 2 && down) {
        const fig_app_t *app = tile_app(pg - 2);
        int icon;
        if (app && tile_button(app, &icon) && fig_edge_button_hit(EDGE_S, x, y)) P.pressed = 1;
    }
}

static void home_tap(float x, float y)
{
    if (fig__home_paging()) return;
    int pg = fig__home_page();
    if (pg == FIG_PAGE_NOTES) notes_tap(x, y);
    else if (pg == FIG_PAGE_FACE) fig__face_tap(x, y);
    else if (pg == add_page()) {                                        // the circle and its label
        if (fabsf(x - C) < 130 && y > ADD_Y - ADD_R - 20 && y < 360) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_ADD_WIDGET, FIG_ENTER_PUSH); }
    } else tile_tap(pg - 2, x, y);
}

static float rubber(float over) { return 0.12f * (1 - expf(-over / 0.12f)); }

static bool home_drag(int phase, int axis, float dx, float dy, float v)
{
    int pg = fig__home_page();
    if (pg == FIG_PAGE_FACE && fig__face_editing()) return fig__face_drag(phase, axis, dx, dy, v);   // the picker, the editor
    if (phase == FIG_DRAG_BEGIN) {
        if (pg == FIG_PAGE_FACE) fig__face_press(0, 0, false);  // a drag is no long press
        P.pressed = 0;
        if (axis == 0) {
            // on the notifications, a swipe right on a card dismisses it (there is no page left of them)
            if (pg == FIG_PAGE_NOTES && dx > 0 && !P.dragging && NL && fig_notes_count() && P.swipe < 0) {
                int i = fig_list_hit(NL, P.downX, P.downY);
                if (i >= 1 && i < NL->n) {
                    P.swipe = i; P.swipeId = nid[i]; P.swipeDrag = true; P.swipeDx = dx; P.swipeGo = false;
                    return true;
                }
            }
            P.dragging = true; P.d0 = P.pos.value; P.backAt = 0;
            fig_spring_snap(&P.pos, P.pos.value);
            return true;
        }
        if (pg == FIG_PAGE_FACE) {
            if (dy > 0) fig_nav_grab(FIG_GRAB_SHEET, &FIG_SCREEN_QS, C, 0);
            else fig_nav_grab(FIG_GRAB_RISE, &FIG_SCREEN_LAUNCHER, C, FIG_REF_H);
            return false;
        }
        if (pg >= 2 && dy < 0) {   // on a tile too: up is the app list from every page but the notifications
            fig_nav_grab(FIG_GRAB_RISE, &FIG_SCREEN_LAUNCHER, C, FIG_REF_H);
            return false;
        }
        if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) return fig_list_drag(NL, phase, axis, dy);
        return false;
    }
    if (P.swipeDrag) {
        P.swipeDx = dx > 0 ? dx : 0;
        if (phase == FIG_DRAG_END) {
            P.swipeDrag = false;
            P.swipeGo = P.swipeDx > 140 || v > 800;
            fig_spring_init(&P.swipeX, P.swipeDx, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.3f);
            P.swipeX.velocity = v;
            fig_spring_to(&P.swipeX, P.swipeGo ? W : 0);
            if (P.swipeGo) fig_sfx(FIG_SFX_CLICK);
        }
        return true;
    }
    if (P.dragging) {
        float last = npages() - 1, q = P.d0 - dx / W;
        if (q < 0) q = -rubber(-q);
        if (q > last) q = last + rubber(q - last);
        if (phase == FIG_DRAG_MOVE) { fig_spring_snap(&P.pos, q); return true; }
        P.dragging = false;
        int from = (int)roundf(P.d0), target = (int)roundf(q);
        if (fabsf(v) > 600) target = v < 0 ? (int)floorf(q) + 1 : (int)ceilf(q) - 1;
        if (target < from - 1) target = from - 1;
        if (target > from + 1) target = from + 1;
        P.pos.velocity = -v / W;
        go_page(target, false);
        P.pos.resting = false;
        return true;
    }
    if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) return fig_list_drag(NL, phase, axis, dy);
    return false;
}

/// The knob on the home (as a Galaxy Watch's bezel): clockwise pages right, face → tiles one a detent; anticlockwise
/// pages left, to the notifications. On the notifications it moves through the cards, the newest at the top: clockwise
/// up toward them and, from the top, back to the face; anticlockwise down to older ones. The picker and the editor:
/// their own lists.
static bool home_rotary(int d)
{
    extern void fig__rotary_pass(void);
    if (fig__face_editing()) { fig__rotary_pass(); return false; }   // the picker's or the editor's list
    if (P.dragging) return true;
    int page = P.page;
    if (page == FIG_PAGE_NOTES && NL && NL->n > 0) {
        scaling_list_t *l = &NL->sl;
        if (d < 0 && !l->at_bottom) { sl_step_items(l, -d); NL->idle = 0; return true; }
        if (d > 0 && !l->at_top) { sl_step_items(l, -d); NL->idle = 0; return true; }
        if (d < 0) return false;                             // the oldest: a bump
    }
    int to = page + (d > 0 ? 1 : -1);
    if (to < 0 || to > npages() - 1) return false;
    go_page(to, false);
    fig_sfx(FIG_SFX_CLICK);
    { extern void fig__rotary_place(float v); fig__rotary_place(npages() > 1 ? to / (float)(npages() - 1) : 0); }
    return true;
}

/// The top button over the picker or the editor: puts it away (the face stays).
static bool home_top_press(void)
{
    if (!fig__face_editing()) return false;
    fig_sfx(FIG_SFX_CLICK);
    fig__face_leave();
    return true;
}

const fig_screen_t FIG_SCREEN_FACE = { .name = "face", .time = true, .time_alpha = home_time_alpha, .enter = home_enter,
                                       .step = home_step, .draw = home_draw, .press = home_press, .tap = home_tap,
                                       .drag = home_drag, .swipe = FIG_SWIPE_CONTENT, .top_press = home_top_press, .rotary = home_rotary,
                                       .edge_action = fig__face_edge, .edge_tap = fig__face_edge_tap };
