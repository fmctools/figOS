#include "fig_os.h"
#include "fig_dialog.h"
#include "menu.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "audio.h"
#include "curved_text.h"
#include "icons.h"
#include "figos.h"
#include "fig_list_detail.h"
#include "widgets.h"

#define C 233.0f
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

/// EasingLinearOutSlowIn, CubicBezier(0, 0, 0.2, 1) (the swipe's release)
static float ease_losi(float x)
{
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    float t = x;
    for (int i = 0; i < 8; i++) {
        float it = 1 - t, xt = 3 * it * t * t * 0.2f + t * t * t - x, dx = 6 * it * t * 0.2f - 3 * t * t * 0.2f + 3 * t * t;
        if (fabsf(dx) < 1e-6f) break;
        t -= xt / dx;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
    }
    float it = 1 - t;
    return 3 * it * t * t + t * t * t;
}

typedef struct {
    bool on, live;
    fig_spring_t vis, al;                // scale progress (1125, 1); alpha (3150 in / 1400 out)
    double t;
} dlg_t;
static dlg_t al_, cf_;
static fig_spring_t parent;              // 0…1: the screens behind at 1 → 0.85
static struct { bool on, rel, commit; float p, from, to, t; } swipe;
static fig_alert_t A;
static char *strs;                   // the alert's title and text, copied (PSRAM)
#define STR_TITLE 192
#define STR_TEXT 448
static unsigned alertGen;            // counts fig_alert_open (a callback that opened another one keeps it)
static float scroll;
static int pressed;
static bool confOk;
#define CONF_TEXT 32
static char *confText;               // the confirmation's words (PSRAM, after strs)
static const struct fig_app *confApp;
static fig_spring_t confH, confCorner, confShake;
static int shakeStep;
static bool ready;

static const fig_spring_spec_t DIALOG_SCALE = { 1125, 1 }, DIALOG_ALPHA_IN = { 3150, 1 }, DIALOG_ALPHA_OUT = { 1400, 1 };

static void init_once(void)
{
    if (ready) return;
    ready = true;
    if (!strs) strs = heap_caps_calloc(1, STR_TITLE + STR_TEXT + CONF_TEXT, MALLOC_CAP_SPIRAM);
    static char none[1];
    confText = strs ? strs + STR_TITLE + STR_TEXT : none;
    fig_spring_init(&al_.vis, 0, DIALOG_SCALE, 0.0005f); fig_spring_init(&al_.al, 0, DIALOG_ALPHA_IN, 0.0005f);
    fig_spring_init(&cf_.vis, 0, DIALOG_SCALE, 0.0005f); fig_spring_init(&cf_.al, 0, DIALOG_ALPHA_IN, 0.0005f);
    fig_spring_init(&parent, 0, DIALOG_SCALE, 0.0005f);
    fig_spring_init(&confH, 250, (fig_spring_spec_t){ 800, 0.55f }, 0.05f);
    fig_spring_init(&confCorner, 125, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.05f);
    fig_spring_init(&confShake, -8, (fig_spring_spec_t){ 350, 0.75f }, 0.02f);
}

static void dlg_open(dlg_t *d)
{
    init_once();
    if (!d->live) { fig_spring_snap(&d->vis, 0); fig_spring_snap(&d->al, 0); }
    d->on = d->live = true; d->t = 0;
    d->al.spec = DIALOG_ALPHA_IN;
    fig_spring_to(&d->vis, 1); fig_spring_to(&d->al, 1);
    fig_spring_to(&parent, 1);
}

static void dlg_close(dlg_t *d)
{
    if (!d->on) return;
    d->on = false;
    d->al.spec = DIALOG_ALPHA_OUT;
    fig_spring_to(&d->vis, 0); fig_spring_to(&d->al, 0);
    if (!al_.on && !cf_.on) fig_spring_to(&parent, 0);
}

static void dlg_kill(dlg_t *d) { d->on = d->live = false; fig_spring_snap(&d->vis, 0); fig_spring_snap(&d->al, 0); }

// Called from a task other than the frame loop (nav.c's check): an alert's copy, its strings with it, in PSRAM.
extern bool fig__dialog_wrong_task(const char *what, int op, bool ok, void *copy);
extern bool fig__on_loop(void);
typedef struct { fig_alert_t a; char title[192], text[448]; } alert_copy_t;
void fig__dialog_deferred(int op, bool ok, void *p)
{
    switch (op) {
    case 0: { alert_copy_t *c = p; if (!c) return; fig_alert_open(&c->a); heap_caps_free(c); break; }
    case 1: { char *t = p; fig_confirm_show(ok, t ? t + sizeof(void *) : "", t ? *(const struct fig_app **)t : NULL); heap_caps_free(t); break; }
    case 2: fig_alert_close(); break;
    case 3: fig_confirm_close(); break;
    case 4: fig_dialogs_close_now(); break;
    case 5: fig_alert_put_away(); break;
    }
}

void fig_alert_open(const fig_alert_t *a)
{
    if (!a) return;
    if (!fig__on_loop()) {
        alert_copy_t *c = heap_caps_calloc(1, sizeof *c, MALLOC_CAP_SPIRAM);
        if (c) {
            c->a = *a;
            snprintf(c->title, sizeof c->title, "%s", a->title ? a->title : ""); c->a.title = a->title ? c->title : NULL;
            snprintf(c->text, sizeof c->text, "%s", a->text ? a->text : ""); c->a.text = a->text ? c->text : NULL;
        }
        if (fig__dialog_wrong_task("fig_alert_open", 0, false, c)) return;
    }
    A = *a;
    alertGen++;
    init_once();
    if (strs) {
        // through a temporary copy: the caller may pass the strings of the alert showing now (these buffers)
        char *tmp = heap_caps_malloc(STR_TITLE + STR_TEXT, MALLOC_CAP_SPIRAM);
        if (tmp) {
            snprintf(tmp, STR_TITLE, "%s", a->title ? a->title : "");
            snprintf(tmp + STR_TITLE, STR_TEXT, "%s", a->text ? a->text : "");
            memcpy(strs, tmp, STR_TITLE + STR_TEXT);
            heap_caps_free(tmp);
            A.title = a->title ? strs : NULL;
            A.text = a->text ? strs + STR_TITLE : NULL;
        }
    }
    scroll = 0; pressed = 0; swipe.on = false;
    dlg_open(&al_);
}
void fig_alert_close(void) { if (fig__dialog_wrong_task("fig_alert_close", 2, false, NULL)) return; swipe.on = false; dlg_close(&al_); }
void fig_alert_put_away(void)
{
    if (fig__dialog_wrong_task("fig_alert_put_away", 5, false, NULL)) return;
    if (!fig_alert_up()) return;
    fig_alert_t was = A;
    swipe.on = false;
    dlg_kill(&al_);
    if (!cf_.on) fig_spring_to(&parent, 0);            // the screens behind come back (they stayed at 0.85 before)
    if (was.on_swiped) was.on_swiped(was.ctx);     // closed without an answer, as a swipe away
}
bool fig_alert_up(void) { return al_.on && !(swipe.on && swipe.rel && swipe.commit); }
void *fig_alert_ctx(void) { return al_.on ? A.ctx : NULL; }

void fig_confirm_show(bool success, const char *text, const struct fig_app *app)
{
    if (!fig__on_loop()) {
        size_t n = strlen(text ? text : "") + 1;
        char *c = heap_caps_malloc(sizeof(void *) + n, MALLOC_CAP_SPIRAM);
        if (c) { *(const struct fig_app **)c = app; memcpy(c + sizeof(void *), text ? text : "", n); }
        if (fig__dialog_wrong_task("fig_confirm_show", 1, success, c)) return;
    }
    init_once();
    confOk = success; confApp = app;
    if (strs) { strncpy(confText, text ? text : "", CONF_TEXT - 1); confText[CONF_TEXT - 1] = 0; }
    fig_spring_snap(&confH, 250); fig_spring_snap(&confCorner, 125);
    confShake.spec = (fig_spring_spec_t){ 350, 0.75f }; fig_spring_snap(&confShake, -8); shakeStep = 0;
    swipe.on = false;
    dlg_close(&al_);                 // the alert leaves with the out motion while this comes in
    dlg_open(&cf_);
}
bool fig_confirm_up(void) { return cf_.on; }
void fig_confirm_close(void) { if (fig__dialog_wrong_task("fig_confirm_close", 3, false, NULL)) return; dlg_close(&cf_); }

void fig_dialogs_close_now(void)
{
    if (fig__dialog_wrong_task("fig_dialogs_close_now", 4, false, NULL)) return;
    fig_menu_close_now();                       // (an app menu's dropdown goes with them)
    init_once();
    bool alert = fig_alert_up();
    fig_alert_t was = A;
    dlg_kill(&al_); dlg_kill(&cf_);
    swipe.on = false;
    fig_spring_snap(&parent, 0);
    if (alert && was.on_swiped) was.on_swiped(was.ctx);   // closed without an answer, as a swipe away
}
bool fig_dialog_any(void) { return al_.live || cf_.live; }

void fig_dialog_step(float dt)
{
    init_once();
    for (int i = 0; i < 2; i++) {
        dlg_t *d = i ? &cf_ : &al_;
        if (!d->live) continue;
        d->t += dt;
        fig_spring_step(&d->vis, dt); fig_spring_step(&d->al, dt);
        if (!d->on && !fig_spring_moving(&d->al) && d->al.value < 0.01f) dlg_kill(d);
    }
    fig_spring_step(&parent, dt);
    if (cf_.live && cf_.on) {
        if (cf_.t > 0.1) { if (confOk) fig_spring_to(&confH, 302); else fig_spring_to(&confCorner, 72); }
        fig_spring_step(&confH, dt); fig_spring_step(&confCorner, dt);
        if (!confOk) {
            if (shakeStep == 0 && cf_.t > 0.15) { fig_spring_to(&confShake, -15); shakeStep = 1; }
            if (shakeStep == 1 && !fig_spring_moving(&confShake)) { confShake.spec = (fig_spring_spec_t){ 350, 0.5f }; fig_spring_to(&confShake, 0); shakeStep = 2; }
            fig_spring_step(&confShake, dt);
        }
        if (cf_.t > 4) dlg_close(&cf_);
    }
    if (swipe.on && swipe.rel) {
        swipe.t += dt;
        float u = clamp01(swipe.t / 0.2f);
        swipe.p = lerpf(swipe.from, swipe.to, ease_losi(u));
        if (u >= 1) {
            swipe.on = false;
            if (swipe.commit) {
                dlg_kill(&al_);
                if (!cf_.on) fig_spring_snap(&parent, 0);
                if (A.on_swiped) A.on_swiped(A.ctx);
            }
        }
    }
}

void fig_dialog_parent(fig_xf_t *f, float *a, float *time_a)
{
    init_once();
    float vis = 1, pk = 1 - 0.15f * parent.value, tt;
    if (al_.live) vis *= 1 - clamp01(al_.al.value);
    if (cf_.live) vis *= 1 - clamp01(cf_.al.value);
    tt = vis;
    if (swipe.on && al_.live) {
        pk = 0.85f + 0.15f * swipe.p;
        vis = (1 - 0.5f * (1 - swipe.p)) * (cf_.live ? 1 - clamp01(cf_.al.value) : 1);
        tt = swipe.p;
    }
    *f = (fig_xf_t){ pk, 0, 0 };
    *a = vis;
    *time_a = tt;
}

// ----- the alert's layout: the column (icon, then the title and text or the app's block) centred in y 6 (48 without
// an icon) … 264; the pair pinned to the bottom (AlertDialogContentFixedWithConfirmationButtons) -----

typedef struct { float iconTop, top, titleH, textH; const fig_text_layer_t *title; } lay_t;

static lay_t layout(void)
{
    lay_t L = { 0 };
    bool icon = A.icon > 0 || A.draw_icon;
    if (A.draw_content) {
        float h = A.content_h;
        if (icon) { L.iconTop = 6 + (258 - (74 + h)) / 2; L.top = L.iconTop + 74; }
        else L.top = 48 + (216 - h) / 2;
        return L;
    }
    const fig_text_layer_t *t = A.title ? fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, A.title, 302, 3, FIG_TEXT_CENTER) : NULL;
    L.titleH = t ? t->box_h : 0;
    const fig_text_layer_t *x = A.text ? fig_text_layer(&FIG_TYPE_BODY_MEDIUM, A.text, 374, 4, FIG_TEXT_CENTER) : NULL;
    L.textH = x ? x->box_h + 8 : 0;
    float top0 = icon ? 6 : 48, h = (icon ? 56 + 8 : 0) + L.titleH + (L.textH ? 8 + L.textH : 0);
    L.iconTop = top0 + (264 - top0 - h) / 2;
    L.top = L.iconTop + (icon ? 64 : 0);
    return L;
}

static void draw_alert(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    lay_t L = layout();
    if (A.draw_icon) A.draw_icon(f, a, C, L.iconTop + 29, 58, A.ctx);
    else if (A.icon > 0) fig_icon(f, A.icon, C, L.iconTop + 28, 48, th->primary, a);
    if (A.draw_content) {
        A.draw_content(f, a, L.top, scroll, A.ctx);
        if (A.scroll_max > 0) {
            float view = A.scroll_view > 0 ? A.scroll_view : 98, frac = clamp01(view / (view + A.scroll_max));
            fig_scroll_indicator(f, a, clamp01(scroll / A.scroll_max), frac < 0.3f ? 0.3f : frac > 0.7f ? 0.7f : frac);
        }
    } else {
        if (A.title) fig_layer(fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, A.title, 302, 3, FIG_TEXT_CENTER), f, 82, L.top, th->onBackground, a);
        if (A.text) fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, A.text, 374, 4, FIG_TEXT_CENTER), f, 46, L.top + L.titleH + 16, th->onBackground, a);
    }
    if (A.dismiss_only) {                // the dismiss alone: at the bottom edge, so an EdgeButton ("Cancel")
        fig_edge_button(f, a, 112, FIG_ICON_CLOSE, "Cancel", true, pressed < 0);
        return;
    }
    // the pair: dismiss (CornerMedium 120 × 120) and confirm (a 126 × 108 stadium turned −45°)
    fig_rrect(f, 108, 298, 120, 120, FIG_RADIUS_M, th->surfaceContainer, a);
    if (pressed < 0) fig_rrect(f, 108, 298, 120, 120, FIG_RADIUS_M, th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, FIG_ICON_CLOSE, 168, 358, 56, th->onSurface, a);
    const float d = 9 * 0.70710678f, k = f->k;
    fig_gfx_line(FIG_X(f, 305 - d), FIG_Y(f, 357 + d), FIG_X(f, 305 + d), FIG_Y(f, 357 - d), 108 * k, th->primary, a);
    if (pressed == 1) fig_gfx_line(FIG_X(f, 305 - d), FIG_Y(f, 357 + d), FIG_X(f, 305 + d), FIG_Y(f, 357 - d), 108 * k, th->onPrimary, a * FIG_STATE_PRESSED);
    fig_icon(f, FIG_ICON_CHECK, 305, 357, 56, th->onPrimary, a);
}

static void draw_confirm(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    const float k = f->k;
    if (confOk) {
        // a 250 px pill turned 45°, its length growing to 302
        float half = (confH.value - 250) / 2 * 0.70710678f;
        fig_gfx_line(FIG_X(f, C + half), FIG_Y(f, C - half), FIG_X(f, C - half), FIG_Y(f, C + half), 250 * k, th->primaryDim, a);
        fig_icon(f, FIG_ICON_CHECK, C, C, 104, th->onPrimary, a);
    } else {
        float sx = confShake.value;
        fig_rrect(f, 108 + sx, 108, 250, 250, confCorner.value, th->errorDim, a);
        fig_icon(f, FIG_ICON_CLOSE, C + sx, C, 104, th->onError, a);
    }
    fig_curved_style_t st = fig_curved_bottom(&FIG_TYPE_ARC_LARGE_BOTTOM);
    st.max_sweep = 120;
    fig_curved_draw(&st, confText, th->onBackground, a);
}


void fig_dialog_draw(void)
{
    if (al_.live) {
        fig__set_theme(nav_theme_of(&(fig_screen_t){ .app = A.app }));
        float ca = cf_.live ? 1 - clamp01(cf_.al.value) : 1;
        if (swipe.on) {
            float sc = 1 - 0.3f * swipe.p, txp = (1 - sc) * C;
            if (swipe.rel && swipe.commit && swipe.p > 0.7f) txp = lerpf((1 - sc) * C, FIG_REF_W, (swipe.p - 0.7f) / 0.3f);
            fig_xf_t f = { sc, txp, 0 };
            fig_gfx_fill_circle(FIG_X(&f, C), FIG_Y(&f, C), C * f.k, fig_rgb(0, 0, 0), 1);     // its own black, in a circle
            draw_alert(&f, ca * (1 - fminf(swipe.p / 2, 0.3f)));
        } else {
            fig_xf_t f = { 1.25f - 0.25f * al_.vis.value, 0, 0 };
            draw_alert(&f, clamp01(al_.al.value) * ca);
        }
    }
    if (cf_.live) {
        fig__set_theme(nav_theme_of(&(fig_screen_t){ .app = confApp }));
        fig_xf_t f = { 1.25f - 0.25f * cf_.vis.value, 0, 0 };
        draw_confirm(&f, clamp01(cf_.al.value));
    }
    fig__set_theme(NULL);
}

// ----- touch -----

static int hit(float x, float y)
{
    if (A.dismiss_only) return fig_edge_button_hit(112, x, y) ? -1 : y < 290 ? 2 : 0;
    if (x >= 108 && x < 228 && y >= 298 && y < 418) return -1;
    // the confirm stadium: 18 px long, 54 px round, turned −45° about (305, 357)
    float dx = x - 305, dy = y - 357, along = (dx - dy) * 0.70710678f;
    if (along > 9) along = 9;
    if (along < -9) along = -9;
    float px = dx - along * 0.70710678f, py = dy + along * 0.70710678f;
    return px * px + py * py < 54 * 54 ? 1 : 0;
}

static struct { bool down, moved, ignore; int drag; float x0, y0, x, y, lastY, px, py; vtrack_t vt; } T;

bool fig_alert_pressed(float *x, float *y)
{
    if (pressed != 2 || !T.down) return false;
    *x = T.px; *y = T.py;
    return true;
}

void fig_dialog_touch_cancel(void) { T.down = false; T.moved = false; pressed = 0; if (swipe.on && !swipe.rel) swipe.on = false; }

bool fig_dialog_touch(bool on, float x, float y, double t)
{
    if (on && !T.down) {
        if (!fig_dialog_any()) return false;
        memset(&T, 0, sizeof T);
        T.down = true; T.x0 = T.x = x; T.y0 = T.y = y;
        vtrack_reset(&T.vt);
        T.ignore = !(fig_alert_up() || fig_confirm_up());       // one is leaving
        pressed = 0;
        if (fig_alert_up() && !fig_confirm_up()) {
            pressed = hit(x, y);
            if (pressed == 0 && A.on_content_tap && y < 290) pressed = 2;
        }
        T.px = x; T.py = y;
    }
    if (!T.down) return false;
    if (on) {
        T.x = x; T.y = y;
        vtrack_add(&T.vt, t, x);
        if (T.ignore || fig_confirm_up()) return true;
        float dx = x - T.x0, dy = y - T.y0;
        if (!T.moved && hypotf(dx, dy) > 16) {
            T.moved = true; pressed = 0;
            if (dx > 0 && fabsf(dx) > fabsf(dy)) T.drag = 1;
            else if (fabsf(dy) > fabsf(dx) && A.scroll_max > 0) { T.drag = 2; T.lastY = y; }
        }
        if (T.drag == 1 && al_.on) { swipe.on = true; swipe.rel = false; swipe.commit = false; swipe.p = clamp01(dx / FIG_REF_W); }
        else if (T.drag == 2) {
            scroll -= y - T.lastY; T.lastY = y;
            if (scroll < 0) scroll = 0;
            if (scroll > A.scroll_max) scroll = A.scroll_max;
        }
        return true;
    }
    T.down = false;
    if (T.ignore) return true;
    if (fig_confirm_up()) { pressed = 0; if (!T.moved) fig_confirm_close(); return true; }
    if (T.drag == 1 && swipe.on) {
        bool go = (T.x - T.x0) >= FIG_REF_W * 0.5f || vtrack_velocity(&T.vt) > 1600;
        swipe.rel = true; swipe.commit = go; swipe.from = swipe.p; swipe.to = go ? 1 : 0; swipe.t = 0;
    } else if (!T.moved && al_.on) {
        int h = hit(T.x, T.y);
        unsigned gen = alertGen;
        if (h == 2 || (h == 0 && A.on_content_tap && T.y < 290)) { pressed = 0; if (A.on_content_tap) A.on_content_tap(T.x, T.y, A.ctx); return true; }
        if (h == 1) { if (A.on_confirm) A.on_confirm(A.ctx); }
        else if (h < 0) { if (A.on_dismiss) A.on_dismiss(A.ctx); }
        // it closes itself once answered, unless the callback put something else up
        if (h != 0 && gen == alertGen && al_.on && !cf_.on) fig_alert_close();
    }
    pressed = 0;
    return true;
}

bool fig_dialog_back(void)
{
    if (fig_confirm_up()) { fig_confirm_close(); return true; }
    if (fig_alert_up()) { fig_alert_close(); if (A.on_swiped) A.on_swiped(A.ctx); return true; }
    return fig_dialog_any();
}

/// The knob while a dialog is up (rotary.c): taken, and nothing changes (a turn never confirms or dismisses).
bool fig__dialog_rotary(int detents) { (void)detents; return true; }
