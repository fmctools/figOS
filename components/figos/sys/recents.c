// Recent apps (recents.h): the apps opened lately and the installed ones still in memory, as round cards on the carousel,
// each with a picture of its screen as it was left (the app's icon until there is one).
// A tap on the middle card opens it, a swipe up closes it, the EdgeButton closes them all. Closing an installed app
// unloads it (its memory comes back; its place is forgotten, and its background work stops until it's opened again). A built-in app is part of the
// firmware: closing it only takes it off this list.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "fig_os.h"
#include "fig_circular.h"
#include "fig_wasm.h"
#include "figos.h"
#include "gfx.h"
#include "nav.h"
#include "esp_heap_caps.h"
#include "recents.h"
#include "recovery.h"
#include "widgets.h"

#define NRECENT 8
#define NCARDS 16
#define CLOSE_DY 90.0f                 // a card swiped up this far closes
#define NSHOT NRECENT                  // pictures kept (PSRAM, packed: flat screens, small), the longest unused giving way
#define SHOT_PX 224                    // the middle card's own width, so it is copied as it is at rest

static const fig_app_t *recent[NRECENT];     // newest first
static const fig_app_t *cards[NCARDS];
static struct { const fig_app_t *app; uint8_t *px; uint32_t id; } shots[NSHOT];   // id: newest is highest
static uint32_t shotN;
static const fig_screen_t *seen;             // the app's screen in front, to picture when it's left
static int ncards, sel;
static fig_carousel_t car;
static fig_spring_t lift;                    // the middle card's way up under a swipe (px, ≤ 0)
static bool closing;                         // this drag is the card's, not the carousel's
static float downX, downY;
static const fig_screen_t RECENTS;

static bool registered(const fig_app_t *app)
{
    for (int i = 0; i < fig_app_count(); i++) if (fig_app_at(i) == app) return true;
    return false;
}

static void forget(const fig_app_t *app)
{
    int k = 0;
    for (int i = 0; i < NRECENT; i++) if (recent[i] && recent[i] != app) recent[k++] = recent[i];
    while (k < NRECENT) recent[k++] = NULL;
}

static int shot_of(const fig_app_t *app)
{
    for (int i = 0; i < NSHOT; i++) if (shots[i].px && shots[i].app == app) return i;
    return -1;
}
static void drop_shot(const fig_app_t *app)
{
    int i = shot_of(app);
    if (i >= 0) { heap_caps_free(shots[i].px); shots[i].px = NULL; shots[i].app = NULL; }
}
bool fig__recents_let_go(void)
{
    int old = -1;
    for (int i = 0; i < NSHOT; i++) if (shots[i].px && (old < 0 || shots[i].id < shots[old].id)) old = i;
    if (old < 0) return false;
    drop_shot(shots[old].app);
    return true;
}

static void draw_screen(void *ctx) { fig__nav_draw_screen(ctx); }
static void picture_seen(void)
{
    const fig_screen_t *s = seen;
    seen = NULL;
    if (!s || !registered(s->app) || (fig__wasm_is(s->app) && !fig__wasm_bytes(s->app))) return;   // (unloaded: it can't draw)
    int at = shot_of(s->app);
    if (at < 0) {
        at = 0;
        for (int i = 1; i < NSHOT; i++) if (!shots[i].px || (shots[at].px && shots[i].id < shots[at].id)) at = i;
    }
    uint8_t *px = gfx_thumb_take(SHOT_PX, draw_screen, (void *)s);
    if (!px) return;                                     // no memory: the last one, or the icon
    heap_caps_free(shots[at].px);
    shots[at].app = s->app; shots[at].px = px; shots[at].id = ++shotN;
}

void fig__recents_frame(void)
{
    if (fig_nav_moving()) return;                        // (mid-motion: neither here nor left yet)
    const fig_app_t *app = fig_app_foreground();
    if (seen && seen->app != app) picture_seen();
    if (!app || app == fig_face_app() || !registered(app)) return;
    seen = fig_nav_top()->app == app ? fig_nav_top() : NULL;
    if (app == recent[0]) return;
    forget(app);
    memmove(recent + 1, recent, (NRECENT - 1) * sizeof *recent);
    recent[0] = app;
}

static void add(const fig_app_t *app)
{
    if (!app || ncards >= NCARDS || app == fig_face_app() || !registered(app)) return;
    for (int i = 0; i < ncards; i++) if (cards[i] == app) return;
    cards[ncards++] = app;
}

static void collect(void)
{
    ncards = 0;
    for (int i = 0; i < NRECENT; i++) add(recent[i]);
    for (int i = 0; i < fig_app_count(); i++)           // and the ones holding memory in the background
        if (fig__wasm_bytes(fig_app_at(i))) add(fig_app_at(i));
}

static const char *name_of(int i, void *ctx) { (void)ctx; return i >= 0 && i < ncards ? cards[i]->name : ""; }

static void card(const fig_xf_t *f, float a, int i, float x, float y, float r, float lit, void *ctx)
{
    (void)ctx;
    if (i < 0 || i >= ncards) return;
    const fig_theme_t *th = fig_theme();
    if (i == sel) {
        y += lift.value;
        a *= 1 - fminf(1, fabsf(lift.value) / 300);
    }
    fig_circle(f, x, y, r + 3, fig_color_mix(th->surfaceContainerLow, th->outline, lit), a);
    int at = shot_of(cards[i]);
    if (at < 0) {
        fig_circle(f, x, y, r, th->surfaceContainerLow, a);
        fig_app_icon(f, a, cards[i], x, y, r * 0.9f);
        return;
    }
    gfx_thumb_blit(shots[at].px, SHOT_PX, shots[at].id, FIG_X(f, x), FIG_Y(f, y), r * f->k, a);
    fig_circle(f, x, y - r, r * 0.24f, th->surfaceContainerHigh, a);                   // whose it is, on its top rim
    fig_app_icon(f, a, cards[i], x, y - r, r * 0.4f);
}

static void open_card(int i, float x, float y, float r, void *ctx)
{
    (void)ctx;
    if (i < 0 || i >= ncards || !cards[i]->on_open) return;
    const fig_app_t *app = cards[i];
    fig_nav_open_from(x, y, r);
    const void *b = fig__blame_push(app);
    app->on_open();
    fig__blame_pop(b);
}

static void changed(int i, void *ctx) { (void)ctx; sel = i; }

static void show(int at)
{
    sel = at < 0 ? 0 : at >= ncards ? (ncards ? ncards - 1 : 0) : at;
    car = (fig_carousel_t){ .n = ncards, .value = &sel, .draw_item = card, .name = name_of, .picked = open_card,
                            .changed = changed, .cy = 224, .r0 = 112, .r1 = 66, .pitch = 204 };
    fig_carousel_init(&car);
    fig_spring_init(&lift, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.5f);
    closing = false;
}

static void close_card(const fig_app_t *app)
{
    forget(app);
    drop_shot(app);
    fig__wasm_close(app);
}

static void close_sel(void)
{
    if (sel < 0 || sel >= ncards) return;
    int at = sel;
    close_card(cards[at]);
    fig_sfx(FIG_SFX_CLICK);
    collect();
    show(at);
    if (at < ncards) {                                  // the next one slides in from the right
        fig_spring_init(&car.st.p, (float)sel + 0.6f, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.0005f);
        fig_spring_to(&car.st.p, (float)sel);
    }
}

static void enter(void)
{
    collect();
    show(0);
}

static void step(float dt)
{
    if (ncards) fig_carousel_step(&car, dt);
    fig_spring_step(&lift, dt);
}

static void still(const fig_xf_t *f, float a)
{
    if (!ncards) fig_text_c(&FIG_TYPE_TITLE_MEDIUM, "No open apps", f, FIG_REF_C, FIG_REF_C - 16, fig_theme()->onSurfaceVariant, a);
}

static void moving(const fig_xf_t *f, float a)
{
    if (!ncards) return;
    fig_carousel_draw(f, a, &car);
    float at = fminf(fmaxf(car.st.p.value, 0), (float)(ncards - 1));
    fig_page_indicator_top(f, a, ncards, at);
}

static bool box(int b[4])
{
    if (!ncards) return false;
    b[0] = 0; b[1] = 0; b[2] = FIG_REF_W; b[3] = 350;   // (the dots down to the card; the EdgeButton below stays put)
    return true;
}

static void press(float x, float y, bool down)
{
    if (down) { downX = x; downY = y; }
    if (ncards) fig_carousel_press(&car, x, y, down);
}

static void tap(float x, float y) { if (ncards) fig_carousel_tap(&car, x, y); }

static bool claim(float x, float y) { return ncards > 0 && fig_carousel_claim(&car, x, y); }

static bool drag(int phase, int axis, float dx, float dy, float v)
{
    if (!ncards) return false;
    if (phase == FIG_DRAG_BEGIN) closing = axis == 1 && dy < 0 && fabsf(downX - FIG_REF_C) < 110 && fabsf(downY - 224) < 120;
    if (!closing) return fig_carousel_drag(&car, phase, axis, dx, dy, v);
    if (phase != FIG_DRAG_END) {
        float up = fminf(0, dy);
        fig_spring_init(&lift, up, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.5f);
        return true;
    }
    closing = false;
    if (lift.value < -CLOSE_DY) close_sel();
    else fig_spring_to(&lift, 0);
    return true;
}

static const char *edge(int *icon, bool *tonal)
{
    if (!ncards) return NULL;
    *icon = FIG_ICON_NONE;
    *tonal = true;
    return "Close all";
}

static void edge_tap(void)
{
    for (int i = 0; i < ncards; i++) close_card(cards[i]);
    memset(recent, 0, sizeof recent);
    ncards = 0;
    fig_sfx(FIG_SFX_SUCCESS);
    fig_nav_home();
}

static const fig_screen_t RECENTS = {
    .name = "recents",
    .enter = enter, .step = step, .draw = still, .draw_moving = moving, .moving_box = box,
    .press = press, .tap = tap, .drag = drag, .swipe_claim = claim,
    .edge_action = edge, .edge_tap = edge_tap,
};

void fig__recents_open(void)
{
    if (fig_nav_top() == &RECENTS) return;
    extern bool fig__nav_card_from(const fig_screen_t *old);
    extern void fig__home_reset(void);
    fig_dialogs_close_now();
    if (fig_menu_up()) fig_menu_close();
    picture_seen();                              // (the screen we leave, before it goes)
    if (fig_nav_moving()) fig_nav_settle();      // (the first press's own way out may still be running)
    const fig_screen_t *old = fig_nav_top();
    fig_nav_jump(NULL);                          // nothing of an app's left on the stack: any of them can be closed
    fig_nav_push(&RECENTS, FIG_ENTER_RISE);
    if (!fig__nav_card_from(old)) fig__home_reset();
}
