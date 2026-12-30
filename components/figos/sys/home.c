// The home: the root of the stack, a horizontal pager (design/round-shell/nav-model.md §3 and §6): [notifications | watch face | tile | tile …]. On the face a swipe right shows the notifications (left
// of it), a swipe left the tiles (Timer, Weather: one per app with a fig_tile_t, in the order apps register; the page
// after the last adds one, and a tile held 0.5 s shows them all, each with a minus that takes it off); swipe up,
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
#include "fig_circular.h"
#include "net.h"
#include "settings.h"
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
    double holdT;                     // a finger went down on a tile then (0: none, or it moved): the long press
    bool held;                        // the long press fired: its lift is no tap
} P = { .page = FIG_PAGE_FACE, .swipe = -1 };
static bool inited;

static bool own_tile(const fig_app_t *a) { return a->tile && a->tile->draw; }
/// It can take a page: its own tile, or the value it gives the faces (fig__comp_tile).
static bool can_tile(const fig_app_t *a) { return own_tile(a) || (a->on_open && a->complications && a->complications[0]); }
#define TILE_MAX 8                    // tiles one can add (more registered than that still show until the list is edited)
#define TILE_CAP 16
// The tiles, left to right. Until the user adds or removes one they are the apps with a tile, in the order apps register
// (an older "tile.N" choice still takes page N). After that the list is kept: settings "tile.n" and "tile.0"…
static struct { bool saved; int n; char id[TILE_CAP][FIG_APP_ID_MAX + 1]; } *TS;   // PSRAM
static void tiles_load(void)
{
    if (!TS) TS = heap_caps_calloc(1, sizeof *TS, MALLOC_CAP_SPIRAM);
    if (!TS) return;
    char v[8];
    TS->saved = settings_get("tile.n", v, sizeof v) && v[0];
    TS->n = TS->saved ? atoi(v) : 0;
    if (TS->n < 0) TS->n = 0;
    if (TS->n > TILE_CAP) TS->n = TILE_CAP;
    for (int k = 0; k < TILE_CAP; k++) {
        char key[16];
        snprintf(key, sizeof key, "tile.%d", k);
        if (!settings_get(key, TS->id[k], sizeof TS->id[k])) TS->id[k][0] = 0;
    }
}
static const fig_app_t *app_by_id(const char *id)
{
    for (int i = 0; id[0] && i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return fig_app_at(i);
    return NULL;
}
/// The tiles now, into out (NULL: only counted). An app that has gone is left out.
static int tile_list(const fig_app_t **out)
{
    int n = 0;
    if (TS && TS->saved) {
        for (int k = 0; k < TS->n; k++) {
            const fig_app_t *a = app_by_id(TS->id[k]);
            if (a) { if (out) out[n] = a; n++; }
        }
        return n;
    }
    for (int i = 0; i < fig_app_count() && n < TILE_CAP; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a->tile || !a->tile->draw) continue;
        const fig_app_t *mine = TS ? app_by_id(TS->id[n]) : NULL;
        if (out) out[n] = mine ? mine : a;
        n++;
    }
    return n;
}
static int ntiles(void) { return tile_list(NULL); }
static const fig_app_t *tile_app(int k)
{
    const fig_app_t *list[TILE_CAP];
    int n = tile_list(list);
    return k >= 0 && k < n ? list[k] : NULL;
}
static void tiles_save(const fig_app_t *const *list, int n)
{
    if (!TS) return;
    char key[16], v[8];
    for (int k = 0; k < n && k < TILE_CAP; k++) {
        snprintf(key, sizeof key, "tile.%d", k);
        settings_set(key, list[k]->id);
    }
    snprintf(v, sizeof v, "%d", n);
    settings_set("tile.n", v);
    tiles_load();
}
static bool can_add(void) { return ntiles() < TILE_MAX; }
static int npages(void) { return 2 + ntiles() + (can_add() ? 1 : 0); }     // the last: "Add tiles"
int fig__home_tiles(void) { return ntiles(); }

static void init(void)
{
    if (inited) return;
    inited = true;
    tiles_load();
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
    P.dragging = false; P.swipe = -1; P.swipeDrag = false; P.holdT = 0;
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
    return app->tile && app->tile->button ? app->tile->button(icon) : NULL;
}

static void tile_draw(int k, const fig_xf_t *f, float a)
{
    const fig_app_t *app = tile_app(k);
    if (!app) return;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    FIG_SEM({ char nm[40]; snprintf(nm, sizeof nm, "the tile of %s", app->id); host_sem_box_push(nm, FIG_X(f, 0), FIG_Y(f, 110), FIG_X(f, FIG_REF_W), FIG_Y(f, 340)); });
    if (own_tile(app)) app->tile->draw(f, a); else fig__comp_tile(app, f, a);
    FIG_SEM(host_sem_box_pop());
    // the title slot: the app's icon (40 px) and the title, centred under TimeText
    const char *title = app->tile && app->tile->title ? app->tile->title : app->name;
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
    if (app->tile && app->tile->tap) app->tile->tap(x, y);
    else if (app->on_open) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, C, 120); app->on_open(); }
}

// ----- the last page: add a tile. It lists the apps the launcher lists that aren't a tile yet; a new one goes last -----

static void add_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, C - 40, 200 - 5, 80, 10, FIG_RADIUS_FULL(10), th->onSurface, a);
    fig_rrect(f, C - 5, 200 - 40, 10, 80, FIG_RADIUS_FULL(10), th->onSurface, a);
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, "Add tiles", f, C, 290, th->onSurfaceVariant, a);
}

static fig_list_t *TL;                // PSRAM
static int editSel;                   // the editor's middle tile (below)

static bool is_tile(const fig_app_t *app)
{
    const fig_app_t *list[TILE_CAP];
    int n = tile_list(list);
    for (int k = 0; k < n; k++) if (list[k] == app) return true;
    return false;
}
static const fig_app_t *pick_app(int row)
{
    for (int i = 0; i < fig_app_count(); i++) if (can_tile(fig_app_at(i)) && !is_tile(fig_app_at(i)) && --row == 0) return fig_app_at(i);
    return NULL;
}
static void pick_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx) { app_icon(ctx, f, a, cx, cy, size); }
static fig_button_t pick_row(const fig_app_t *app)
{
    return (fig_button_t){ .icon = -1, .draw_avatar = pick_avatar, .ctx = (void *)app, .label = app ? app->name : "Timer",
                           .kind = FIG_BTN_CONTAINER, .trailing = FIG_TRAIL_NONE };
}
static void pick_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "Add tile", w / 2, 32); return; }
    const fig_app_t *app = pick_app(i);
    if (!app) return;
    fig_button_t b = pick_row(app);
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void pick_enter(void)
{
    if (!TL) TL = fig_list_alloc();
    if (!TL) return;
    fig_button_t b = pick_row(NULL);
    TL->n = 1; TL->h[0] = FIG_LIST_HEADER_H; TL->w[0] = FIG_LIST_HEADER_W; TL->r0[0] = 0;
    for (int row = 1; TL->n < FIG_LIST_MAX && pick_app(row); row++) {
        TL->h[TL->n] = (int16_t)fig_button_height(&b, FIG_ROW_W); TL->w[TL->n] = FIG_ROW_W; TL->r0[TL->n] = FIG_RADIUS_L; TL->n++;
    }
    TL->draw = pick_item;
    fig_list_reset(TL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void pick_step(float dt) { if (TL) fig_list_step(TL, dt); }
static void pick_draw(const fig_xf_t *f, float a) { if (TL) fig_list_draw(TL, f, a); }
static void pick_press(float x, float y, bool down) { if (TL) { fig_list_press(TL, x, y, down); if (TL->pressed == 0) TL->pressed = -1; } }
static void pick_tap(float x, float y)
{
    int i = TL ? fig_list_hit(TL, x, y) : -1;
    const fig_app_t *app = i >= 1 ? pick_app(i) : NULL;
    if (!app) return;
    const fig_app_t *list[TILE_CAP];
    int n = tile_list(list);
    if (n >= TILE_CAP) return;
    list[n] = app;
    fig_sfx(FIG_SFX_CLICK);
    tiles_save(list, n + 1);
    editSel = n;                                            // (from the editor: back to it, on the new one)
    go_page(2 + n, true);                                   // back on the new tile
    fig_nav_back();
}
static bool pick_drag(int phase, int axis, float dx, float dy, float v) { return TL ? fig_list_drag(TL, phase, axis, dy) : false; }
static const fig_screen_t TILE_APP = { .name = "tile app", .time = true, .enter = pick_enter, .step = pick_step, .draw = pick_draw,
                                       .press = pick_press, .tap = pick_tap, .drag = pick_drag };

// ----- a tile held: the tiles as round previews on the carousel, each with a minus that takes it off -----

#define EDIT_R 130.0f
#define EDIT_CY 248.0f
#define BADGE_R 30.0f

static fig_carousel_t car;
// a tile held in the middle lifts and follows the finger; dragged to a side it changes places with its neighbour
static struct {
    int i;                            // the tile lifted (−1: none)
    double downT;                     // the finger went down on the middle tile then (0: none, or it moved)
    float x, y;                       // the finger
    int side;                         // which side it is on: −1, 0, 1
    double next;                      // held there, the next move (s)
    int moved;                        // the neighbour sliding across (−1: none), and which way
    int way;
    fig_spring_t slide;               // 1 where it was → 0 where it goes
    bool eat;                         // the lift of a hold is no tap
} E = { .i = -1, .moved = -1 };

#define EDIT_PITCH 228.0f
#define EDIT_R1 74.0f
#define EDIT_SIDE 90.0f               // the finger this far off the middle: the tile moves over
#define EDIT_AGAIN 0.7                // held there: and again after this

static int edit_count(void) { return ntiles() + (can_add() ? 1 : 0); }     // the last: "Add tiles"
static const char *edit_name(int i, void *ctx)
{
    const fig_app_t *app = tile_app(i);
    if (!app) return "Add tiles";
    return app->tile && app->tile->title ? app->tile->title : app->name;
}
// where a preview's minus is: on its rim, up and to the right
static void badge_at(float x, float y, float r, float *bx, float *by) { *bx = x + r * 0.72f; *by = y - r * 0.72f; }

// a tile as a round preview, whole, inside its circle
static void edit_preview(const fig_xf_t *f, float a, int i, float x, float y, float r)
{
    fig_circle(f, x, y, r, fig_theme()->surfaceContainer, a);
    fig_xf_t g = fig_xf_in(f, (fig_xf_t){ r / C, x - C, y - C });
    FIG_SEM(host_sem_mute_targets(true));                            // a picture: its button can't be tapped
    tile_draw(i, &g, a);
    FIG_SEM(host_sem_mute_targets(false));
}

static void edit_item(const fig_xf_t *f, float a, int i, float x, float y, float r, float lit, void *ctx)
{
    const fig_theme_t *th = fig_theme();
    if (!tile_app(i)) {                                              // the end: add one
        fig_circle(f, x, y, r, th->surfaceContainer, a);
        float k = r / EDIT_R, l = 80 * k, w = 10 * k;
        fig_rrect(f, x - l / 2, y - w / 2, l, w, FIG_RADIUS_FULL(w), th->onSurface, a);
        fig_rrect(f, x - w / 2, y - l / 2, w, l, FIG_RADIUS_FULL(w), th->onSurface, a);
        return;
    }
    if (i == E.i) { fig_circle(f, x, y, r, th->surfaceContainer, a * 0.4f); return; }   // its place, while it's lifted
    if (i == E.moved) {                              // its neighbour, on its way across behind the lifted one
        x += E.way * EDIT_PITCH * clamp01(E.slide.value);
        r = EDIT_R1;
    }
    edit_preview(f, a, i, x, y, r);
    if (E.i >= 0) return;                            // (no minus while one is carried)
    th = fig_theme();
    float bx, by, br = BADGE_R * r / EDIT_R;
    badge_at(x, y, r, &bx, &by);
    fig_circle(f, bx, by, br, th->onSurface, a);
    fig_rrect(f, bx - br * 0.55f, by - br * 0.12f, br * 1.1f, br * 0.24f, FIG_RADIUS_FULL(br * 0.24f), th->errorDim, a);
}
static void edit_changed(int i, void *ctx) { editSel = i; }
static void edit_picked(int i, float x, float y, float r, void *ctx)
{
    if (i >= ntiles()) { fig_nav_push(&TILE_APP, FIG_ENTER_PUSH); return; }
    go_page(2 + i, true); fig_nav_back();
}

static void edit_show(int at)
{
    int n = edit_count();
    editSel = at >= n ? n - 1 : at < 0 ? 0 : at;
    car = (fig_carousel_t){ .n = n, .value = &editSel, .cy = EDIT_CY, .r0 = EDIT_R, .r1 = EDIT_R1, .pitch = EDIT_PITCH,
                            .draw_item = edit_item, .name = edit_name, .picked = edit_picked, .changed = edit_changed };
    fig_carousel_init(&car);
}
static void edit_enter(void) { E.i = E.moved = -1; E.downT = 0; E.eat = false; edit_show(editSel); }

// the lifted tile changes places with its neighbour on that side
static void edit_move(int way)
{
    const fig_app_t *list[TILE_CAP];
    int n = tile_list(list), to = E.i + way;
    if (!TS || E.i < 0 || E.i >= n || to < 0 || to >= n) return;
    const fig_app_t *t = list[E.i]; list[E.i] = list[to]; list[to] = t;
    TS->saved = true; TS->n = n;                     // kept when it's put down
    for (int k = 0; k < n; k++) snprintf(TS->id[k], sizeof TS->id[k], "%s", list[k]->id);
    E.moved = E.i; E.way = way; E.i = to;
    fig_spring_init(&E.slide, 1, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.0005f);
    fig_spring_to(&E.slide, 0);
    fig_carousel_go(&car, to);
    fig_sfx(FIG_SFX_CLICK);
}
static void edit_drop(void)
{
    const fig_app_t *list[TILE_CAP];
    int n = tile_list(list), at = E.i;
    E.i = E.moved = -1;
    tiles_save(list, n);
    go_page(2 + at, true);
    fig_sfx(FIG_SFX_CLICK);
}

static void edit_step(float dt)
{
    extern bool fig__nav_finger(float *x, float *y);
    float x, y;
    bool down = fig__nav_finger(&x, &y);
    if (E.i >= 0) {
        if (!down) edit_drop();
        else {
            E.x = x; E.y = y;
            int side = x < C - EDIT_SIDE ? -1 : x > C + EDIT_SIDE ? 1 : 0;
            if (side && (side != E.side || fig_now() >= E.next)) { edit_move(side); E.next = fig_now() + EDIT_AGAIN; }
            E.side = side;
        }
    } else if (E.downT > 0 && !down) E.downT = 0;
    else if (E.downT > 0 && fig_now() - E.downT >= 0.45 && editSel < ntiles() && !fig_spring_moving(&car.st.p)) {
        E.downT = 0; E.eat = true;
        E.i = editSel; E.side = 0; E.x = x; E.y = y;
        fig_carousel_press(&car, x, y, false);
        fig_sfx(FIG_SFX_CLICK);
    }
    if (E.moved >= 0 && !fig_spring_step(&E.slide, dt)) E.moved = -1;
    if (E.i < 0 && car.n != edit_count()) edit_show(editSel);           // one was added from here
    fig_carousel_step(&car, dt);
}
static void edit_draw(const fig_xf_t *f, float a)
{
    if (!car.n) return;
    fig_carousel_draw(f, a, &car);
    fig_page_indicator(f, a, car.n, fminf(fmaxf(car.st.p.value, 0), (float)(car.n - 1)));
    if (E.i >= 0) edit_preview(f, a, E.i, E.x, E.y, EDIT_R * 0.85f);     // carried, under the finger
}
static void edit_press(float x, float y, bool down)
{
    if (down) {
        float bx, by;
        badge_at(C, EDIT_CY, EDIT_R, &bx, &by);
        E.eat = false;
        E.downT = hypotf(x - C, y - EDIT_CY) < EDIT_R && hypotf(x - bx, y - by) >= FIG_TARGET_MIN / 2.0f ? fig_now() : 0;
    }
    fig_carousel_press(&car, x, y, down);
}

static void edit_remove(void)
{
    const fig_app_t *list[TILE_CAP];
    int n = tile_list(list), at = editSel;
    if (at < 0 || at >= n) return;
    memmove(list + at, list + at + 1, (size_t)(n - at - 1) * sizeof *list);
    fig_sfx(FIG_SFX_CLICK);
    tiles_save(list, --n);
    if (!n) { go_page(2, true); fig_nav_back(); return; }            // none left: the Add page
    go_page(2 + (at < n ? at : n - 1), true);
    edit_show(at);
    fig_spring_init(&car.st.p, (float)editSel + 0.6f, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.0005f);   // the next slides in
    fig_spring_to(&car.st.p, (float)editSel);
}
static void edit_tap(float x, float y)
{
    if (E.eat) { E.eat = false; return; }
    E.downT = 0;
    float bx, by;
    badge_at(C, EDIT_CY, EDIT_R, &bx, &by);
    if (editSel < ntiles() && !fig_spring_moving(&car.st.p) && hypotf(x - bx, y - by) < FIG_TARGET_MIN / 2.0f) { edit_remove(); return; }
    fig_carousel_tap(&car, x, y);
}
static bool edit_claim(float x, float y) { return E.i >= 0 || fig_carousel_claim(&car, x, y); }
static bool edit_drag(int phase, int axis, float dx, float dy, float v)
{
    if (E.i >= 0) return true;                        // carried: edit_step follows the finger
    if (phase == FIG_DRAG_BEGIN) E.downT = 0;
    if (E.eat) return true;                           // (the drag that carried one, ending)
    return fig_carousel_drag(&car, phase, axis, dx, dy, v);
}
static const fig_screen_t TILE_EDIT = { .name = "tiles", .enter = edit_enter, .step = edit_step, .draw = edit_draw,
                                        .press = edit_press, .tap = edit_tap, .drag = edit_drag, .swipe_claim = edit_claim };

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
    if (P.holdT > 0 && fig_now() - P.holdT >= 0.5) {            // a tile held: the tiles, to take one off
        P.holdT = 0; P.held = true;
            editSel = pg - 2;
        fig_sfx(FIG_SFX_CLICK);
        const fig_screen_t *old = fig_nav_top();
        fig_nav_push(&TILE_EDIT, FIG_ENTER_RISE);
        { extern void fig__nav_fade_from(const fig_screen_t *old); fig__nav_fade_from(old); }
    }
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

static void draw_page(int i, const fig_xf_t *f, float a, float arcA)
{
    (void)arcA;
    if (i == FIG_PAGE_NOTES) notes_draw(f, a);
    else if (i == FIG_PAGE_FACE) fig__face_draw(f, a);
    else if (i - 2 < ntiles()) tile_draw(i - 2, f, a);
    else add_draw(f, a);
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
    if (down) { P.downX = x; P.downY = y; P.held = false; }
    int pg = fig__home_page();
    P.pressed = 0; P.holdT = 0;
    if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) {
        fig_list_press(NL, x, y, down);
        if (NL->pressed == 0) NL->pressed = -1;
    } else if (pg == FIG_PAGE_FACE && !fig__home_paging()) {
        fig__face_press(x, y, down);
    } else if (pg >= 2 && pg - 2 < ntiles() && down) {
        const fig_app_t *app = tile_app(pg - 2);
        int icon;
        if (app && tile_button(app, &icon) && fig_edge_button_hit(EDGE_S, x, y)) P.pressed = 1;
        else if (!fig__home_paging()) P.holdT = fig_now();   // (not on its button: that's a press)
    }
}

static void home_tap(float x, float y)
{
    if (P.held) { P.held = false; return; }                     // the long press's own lift
    if (fig__home_paging()) return;
    int pg = fig__home_page();
    if (pg == FIG_PAGE_NOTES) notes_tap(x, y);
    else if (pg == FIG_PAGE_FACE) fig__face_tap(x, y);
    else if (pg - 2 < ntiles()) tile_tap(pg - 2, x, y);
    else if (hypotf(x - C, y - C) < 170) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&TILE_APP, FIG_ENTER_PUSH); }
}

static float rubber(float over) { return 0.12f * (1 - expf(-over / 0.12f)); }

static bool home_drag(int phase, int axis, float dx, float dy, float v)
{
    int pg = fig__home_page();
    if (pg == FIG_PAGE_FACE && fig__face_editing()) return fig__face_drag(phase, axis, dx, dy, v);   // the picker, the editor
    if (phase == FIG_DRAG_BEGIN) {
        if (pg == FIG_PAGE_FACE) fig__face_press(0, 0, false);  // a drag is no long press
        P.pressed = 0; P.holdT = 0;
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
    if (fig__face_editing()) {
        int took = fig__face_rotary(d);                              // the editor's palettes
        if (took < 0) fig__rotary_pass();                            // the picker's or the editor's list
        return took > 0;
    }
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

/// The face's ring (fig_face_ring) as the screen's moving part: the whole glass, so that os.c looks whether the rest is
/// still. The face draws it itself (face.c app_draws).
static void home_moving(const fig_xf_t *f, float a) { (void)f; (void)a; }
static bool home_moving_box(int b[4])
{
    int r;
    if (P.pos.value != FIG_PAGE_FACE || fig__home_paging() || fig_spring_moving(&P.zoom) || fig_spring_moving(&P.bounce) || P.zoom.value < 1 ||
        P.pindA.value > 0.004f || !gfx_ring_ok() || !fig__face_ring(&r, b)) return false;
    b[0] = b[1] = 0; b[2] = FIG_REF_W; b[3] = FIG_REF_H;
    return true;
}

const fig_screen_t FIG_SCREEN_FACE = { .name = "face", .time = true, .time_alpha = home_time_alpha, .enter = home_enter,
                                       .step = home_step, .draw = home_draw, .draw_moving = home_moving, .moving_box = home_moving_box,
                                       .press = home_press, .tap = home_tap,
                                       .drag = home_drag, .swipe = FIG_SWIPE_CONTENT, .top_press = home_top_press, .rotary = home_rotary,
                                       .edge_action = fig__face_edge, .edge_tap = fig__face_edge_tap };
