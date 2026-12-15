// figOS Link's system UI (link/SPEC.md): Settings › Connected devices (every paired host app, this
// device's key, Pair), a host app's page (what it may reach, Forget), and pairing ("<host app> wants to connect": the
// code to compare, "name not verified", a switch per app it asked for, all off, Allow).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "fig_os.h"
#include "fig_dialog.h"
#include "esp_heap_caps.h"
#include "fig_link.h"
#include "figos.h"
#include "link_int.h"
#include "fig_list.h"
#include "widgets.h"

#define C 233.0f
#define PI_F FIG_PI
#define MAXR 24

extern const fig_screen_t FIG_SCREEN_LINK, FIG_SCREEN_LINK_HOST, FIG_SCREEN_LINK_PAIR;

// ----- rows: a list of buttons, sub-headers, notes and cards -----

enum { R_BUTTON, R_SUB, R_NOTE, R_CARD, R_CODE, R_ASK };
typedef struct {
    fig_list_t L;
    int kind[MAXR], tag[MAXR];
    fig_button_t b[MAXR];
    char label[MAXR][96], sub[MAXR][176];
    const char *head;
    char headbuf[96];
    int n;
} rows_t;

static void app_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx)
{
    const fig_app_t *app = ctx;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    if (app->icon_image || app->draw_icon) fig_app_icon(f, a, app, cx, cy, size);
    else { fig_circle(f, cx, cy, size / 2, th->onPrimaryContainer, a); fig_icon(f, app->icon, cx, cy, size * 0.55f, th->primaryContainer, a); }
    fig__set_theme(NULL);
}

static float card_title_h(const char *title)
{
    if (!title[0]) return 0;
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_SMALL, title, FIG_ROW_W - 2 * FIG_PAD_SCREEN, 2, FIG_TEXT_LEFT);
    return (t ? t->box_h : 30) + FIG_SPACE_XXS;
}
static float card_h(const char *title, const char *body)
{
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, body, FIG_ROW_W - 2 * FIG_PAD_SCREEN, 6, FIG_TEXT_LEFT);
    return FIG_PAD_SCREEN + card_title_h(title) + (t ? t->box_h : 30) + FIG_PAD_SCREEN;
}

static void rows_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    rows_t *R = L->ctx;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f, a, R->head, w / 2, 32); return; }
    switch (R->kind[i]) {
    case R_SUB: fig_list_subheader(f, a, R->label[i], 28, 32); break;
    case R_NOTE:
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->label[i], w - 2 * FIG_SPACE_L, 4, FIG_TEXT_CENTER), f, FIG_SPACE_L, FIG_SPACE_XS, th->onSurfaceVariant, a);
        break;
    case R_CARD:
        fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
        if (R->label[i][0]) fig_layer(fig_text_layer(&FIG_TYPE_TITLE_SMALL, R->label[i], w - 2 * FIG_PAD_SCREEN, 2, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN, FIG_PAD_SCREEN, th->onSurface, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, R->sub[i], w - 2 * FIG_PAD_SCREEN, 6, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN,
                  FIG_PAD_SCREEN + card_title_h(R->label[i]), th->onSurfaceVariant, a);
        break;
    case R_CODE: {                       // the code to compare: big, in primary, on its container
        fig_rrect(f, 0, 0, w, h, r, th->primaryContainer, a);
        fig_text_c(&FIG_TYPE_NUMERAL_MEDIUM, R->label[i], f, w / 2, FIG_SPACE_L, th->onPrimaryContainer, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->sub[i], w - 2 * FIG_PAD_SCREEN, 2, FIG_TEXT_CENTER), f, FIG_PAD_SCREEN, h - FIG_SPACE_L - 40, th->onPrimaryContainer, a);
        break;
    }
    case R_ASK: {                        // "<host> wants to connect" and "Name not verified"
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, R->label[i], w - 2 * FIG_SPACE_XL, 3, FIG_TEXT_CENTER);
        fig_layer(t, f, FIG_SPACE_XL, 0, th->onSurface, a);
        fig_text_c(&FIG_TYPE_LABEL_SMALL, R->sub[i], f, w / 2, (t ? t->box_h : 40) + FIG_SPACE_XS, th->warning, a);
        break;
    }
    default: fig_button_draw(f, a, &R->b[i], 0, 0, w, h, r, 1, pressed);
    }
}

static void rows_begin(rows_t *R, const char *head) { R->n = 1; R->head = head; fig_list_footer_off(&R->L); }
static int add(rows_t *R, int kind, int tag)
{
    if (R->n >= MAXR) return MAXR - 1;
    int i = R->n++;
    R->kind[i] = kind; R->tag[i] = tag;
    R->label[i][0] = R->sub[i][0] = 0;
    memset(&R->b[i], 0, sizeof R->b[i]);
    R->b[i].icon = -1;
    return i;
}
static void rows_layout(rows_t *R)
{
    fig_list_t *L = &R->L;
    L->n = R->n; L->draw = rows_item; L->ctx = R;
    L->h[0] = FIG_LIST_HEADER_H; L->w[0] = FIG_LIST_HEADER_W; L->r0[0] = 0;
    for (int i = 1; i < R->n; i++) {
        int k = R->kind[i];
        L->w[i] = k == R_NOTE ? 340 : k == R_ASK ? 380 : FIG_ROW_W;
        L->r0[i] = k == R_SUB || k == R_NOTE || k == R_ASK ? 0 : k == R_CARD || k == R_CODE ? FIG_RADIUS_M : FIG_RADIUS_L;
        if (k == R_SUB) L->h[i] = 80;
        else if (k == R_NOTE) { const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_SMALL, R->label[i], 340 - 2 * FIG_SPACE_L, 4, FIG_TEXT_CENTER); L->h[i] = (int16_t)((t ? t->box_h : 40) + FIG_SPACE_M); }
        else if (k == R_CARD) L->h[i] = (int16_t)card_h(R->label[i], R->sub[i]);
        else if (k == R_CODE) L->h[i] = 196;
        else if (k == R_ASK) { const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, R->label[i], 380 - 2 * FIG_SPACE_XL, 3, FIG_TEXT_CENTER); L->h[i] = (int16_t)((t ? t->box_h : 40) + FIG_SPACE_XS + 32 + FIG_SPACE_S); }
        else { R->b[i].label = R->label[i]; R->b[i].sub = R->sub[i][0] ? R->sub[i] : NULL; L->h[i] = (int16_t)fig_button_height(&R->b[i], FIG_ROW_W); }
    }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

// refills a list keeping where it was scrolled to
typedef struct { int anchor; float edge; bool up; } scroll_t;
static scroll_t scroll_of(fig_list_t *L) { return (scroll_t){ L->sl.anchor, L->sl.anchor_edge, L->sl.anchor_up }; }
static void scroll_to(fig_list_t *L, scroll_t s) { if (s.anchor < L->n) { L->sl.anchor = s.anchor; L->sl.anchor_edge = s.edge; L->sl.anchor_up = s.up; } }

static void ip_str(uint32_t ip, char *out, size_t n) { snprintf(out, n, "%u.%u.%u.%u", (unsigned)(ip & 0xff), (unsigned)(ip >> 8 & 0xff), (unsigned)(ip >> 16 & 0xff), (unsigned)(ip >> 24)); }
static void fp_str(const char *fp, char *out, size_t n) { snprintf(out, n, "%.4s %.4s %.4s %.4s", fp, fp + 4, fp + 8, fp + 12); }
static const char *app_name(const char *id) { const fig_app_t *a = link_installed_app(id); return a ? a->name : id; }

// ----- Settings › Connected devices -----

static rows_t *Dp;
static int version, shownVersion = -1;
static int host_state(int k) { return link_host_up(k) ? 2 : link_host_connecting(k) ? 1 : 0; }
static int dev_hash(void) { int h = link_host_count() * 7; for (int k = 0; k < link_host_count(); k++) h = h * 31 + host_state(k) + 3; return h; }

static void devices_fill(void)
{
    rows_t *R = Dp;
    rows_begin(R, "Connected devices");
    int nh = link_host_count();
    for (int k = 0; k < nh; k++) {
        const lk_hostrec_t *r = link_host_at(k);
        int i = add(R, R_BUTTON, k);
        R->b[i].icon = FIG_ICON_LAPTOP;
        snprintf(R->label[i], sizeof R->label[i], "%s", r->name);
        int on = 0;
        for (int a = 0; a < r->napps; a++) on += r->apps[a].granted;
        snprintf(R->sub[i], sizeof R->sub[i], "%s%s", host_state(k) == 2 ? "Connected · " : host_state(k) == 1 ? "Connecting · " : "", r->computer);
        R->b[i].sub_role = host_state(k) == 2 ? 1 : 0;
    }
    if (!nh) {
        int i = add(R, R_NOTE, -1);
        snprintf(R->label[i], sizeof R->label[i], "Nothing is paired yet.");
    }
    int i = add(R, R_SUB, -1);
    snprintf(R->label[i], sizeof R->label[i], "This device");
    i = add(R, R_CARD, -2);
    char fp[24];
    fp_str(link_device_fp(), fp, sizeof fp);
    snprintf(R->label[i], sizeof R->label[i], "%s", link_device_name());
    snprintf(R->sub[i], sizeof R->sub[i], "Key\n%s", fp);
    fig_list_footer(&R->L, FIG_ICON_ADD, "Pair", false);
    rows_layout(R);
    shownVersion = dev_hash();
}
static void devices_enter(void) { if (!Dp) Dp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM); if (Dp) devices_fill(); }
static void devices_step(float dt)
{
    if (!Dp) return;
    if (dev_hash() != shownVersion) {
        // a state changed: keep the place; a host came or went: back to the top, where hosts are
        static int hostsShown = -1;
        bool same = hostsShown == link_host_count();
        scroll_t s = scroll_of(&Dp->L);
        devices_fill();
        if (same) scroll_to(&Dp->L, s);
        hostsShown = link_host_count();
    }
    fig_list_step(&Dp->L, dt);
}
static void devices_draw(const fig_xf_t *f, float a) { if (Dp) fig_list_draw(&Dp->L, f, a); }
static void devices_press(float x, float y, bool d) { if (Dp) fig_list_press(&Dp->L, x, y, d); }
static int hostShown;
static void devices_tap(float x, float y)
{
    int i = Dp ? fig_list_hit(&Dp->L, x, y) : -1;
    if (i == FIG_LIST_FOOTER) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_LINK_PAIR, FIG_ENTER_PUSH); return; }
    if (i < 1 || Dp->kind[i] != R_BUTTON || Dp->tag[i] < 0) return;
    fig_sfx(FIG_SFX_CLICK);
    hostShown = Dp->tag[i];
    fig_nav_push(&FIG_SCREEN_LINK_HOST, FIG_ENTER_PUSH);
}
static bool devices_drag(int p, int axis, float dx, float dy, float v) { return Dp ? fig_list_drag(&Dp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_LINK = { .name = "connected devices", .time = true, .enter = devices_enter, .step = devices_step,
                                       .draw = devices_draw, .press = devices_press, .tap = devices_tap, .drag = devices_drag };

// ----- a host app's page -----

static rows_t *Hp;
static uint32_t hostShownId;
static int host_index(void) { for (int k = 0; k < link_host_count(); k++) if (link_host_id(k) == hostShownId) return k; return -1; }
static int host_hash(int k)
{
    if (k < 0) return -1;
    const lk_hostrec_t *r = link_host_at(k);
    int h = host_state(k);
    for (int a = 0; a < r->napps; a++) h = h * 3 + r->apps[a].granted;
    return h;
}
static int hostShownHash;

static void host_fill(void)
{
    rows_t *R = Hp;
    int k = host_index();
    if (k < 0) return;
    const lk_hostrec_t *r = link_host_at(k);
    snprintf(R->headbuf, sizeof R->headbuf, "%s", r->name);
    rows_begin(R, R->headbuf);
    int i = add(R, R_CARD, -1);
    char ip[20], fp[24], when[40] = "";
    ip_str(r->ip, ip, sizeof ip);
    fp_str(link_host_fp(k), fp, sizeof fp);
    if (r->paired_at) { time_t t = r->paired_at; struct tm tm; localtime_r(&t, &tm); strftime(when, sizeof when, "\nPaired %b %e", &tm); }
    snprintf(R->label[i], sizeof R->label[i], "%s", host_state(k) == 2 ? "Connected" : host_state(k) == 1 ? "Connecting" : "Not connected");
    snprintf(R->sub[i], sizeof R->sub[i], "On %s\n%s · key\n%s%s", r->computer, ip, fp, when);
    i = add(R, R_NOTE, -1);
    snprintf(R->label[i], sizeof R->label[i], "The name is the one the app gave itself: it isn't verified.");
    i = add(R, R_SUB, -1);
    snprintf(R->label[i], sizeof R->label[i], "Can reach");
    for (int a = 0; a < r->napps; a++) {
        const fig_app_t *app = link_installed_app(r->apps[a].id);
        i = add(R, R_BUTTON, 100 + a);
        snprintf(R->label[i], sizeof R->label[i], "%s", app_name(r->apps[a].id));
        if (app) { R->b[i].draw_avatar = app_avatar; R->b[i].ctx = (void *)app; R->b[i].trailing = r->apps[a].granted ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF; }
        else snprintf(R->sub[i], sizeof R->sub[i], "Not installed on this device");
    }
    fig_list_footer(&R->L, -1, "Forget", false);
    rows_layout(R);
    hostShownHash = host_hash(k);
}
static void host_enter(void)
{
    if (!Hp) Hp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    hostShownId = link_host_id(hostShown);
    if (Hp) host_fill();
}
static void host_step(float dt)
{
    if (!Hp) return;
    int k = host_index();
    if (k >= 0 && host_hash(k) != hostShownHash) { scroll_t s = scroll_of(&Hp->L); host_fill(); scroll_to(&Hp->L, s); }
    fig_list_step(&Hp->L, dt);
}
static void host_draw(const fig_xf_t *f, float a) { if (Hp && host_index() >= 0) fig_list_draw(&Hp->L, f, a); }
static void host_press(float x, float y, bool d) { if (Hp) fig_list_press(&Hp->L, x, y, d); }
static void forget_yes(void *ctx)
{
    int k = host_index();
    if (k < 0) return;
    link_forget(k);
    fig_nav_back();
    fig_confirm_show(true, "Forgotten", NULL);
}
static void host_tap(float x, float y)
{
    int i = Hp ? fig_list_hit(&Hp->L, x, y) : -1, k = host_index();
    if (k < 0) return;
    const lk_hostrec_t *r = link_host_at(k);
    if (i == FIG_LIST_FOOTER) {
        fig_sfx(FIG_SFX_CLICK);
        char t[96];
        snprintf(t, sizeof t, "Forget %s?", r->name);
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = t, .text = "It can't reach this device until you pair it again.", .on_confirm = forget_yes });
        return;
    }
    if (i < 1 || Hp->tag[i] < 100) return;
    int a = Hp->tag[i] - 100;
    if (!link_installed_app(r->apps[a].id)) return;
    fig_sfx(FIG_SFX_CLICK);
    link_host_grant(k, r->apps[a].id, !r->apps[a].granted);
}
static bool host_drag(int p, int axis, float dx, float dy, float v) { return Hp ? fig_list_drag(&Hp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_LINK_HOST = { .name = "connected device", .time = true, .enter = host_enter, .step = host_step,
                                            .draw = host_draw, .press = host_press, .tap = host_tap, .drag = host_drag };

// ----- pairing -----

static rows_t *Pp;
static bool grant[LK_MAX_REQ_APPS];
static lp_state_t pairShown = (lp_state_t)-1;
static bool pairConfShown;
static float spin;                       // the waiting arc's turn
static double pairedAt;

static void pair_fill(void)
{
    rows_t *R = Pp;
    const lk_pair_info_t *p = link_pair_info();
    rows_begin(R, "Pair new device");
    int i = add(R, R_ASK, -1);
    snprintf(R->label[i], sizeof R->label[i], "%s wants to connect", p->host_name);
    snprintf(R->sub[i], sizeof R->sub[i], "Name not verified");
    i = add(R, R_CODE, -1);
    snprintf(R->label[i], sizeof R->label[i], "%.3s %.3s", p->code, p->code + 3);
    snprintf(R->sub[i], sizeof R->sub[i], link_pair_state() == LP_CONFIRMING ? "Now confirm the code on the computer" : "Check the computer shows the same code");
    i = add(R, R_SUB, -1);
    snprintf(R->label[i], sizeof R->label[i], "Let it reach");
    for (int a = 0; a < p->napps; a++) {
        const fig_app_t *app = link_installed_app(p->apps[a].id);
        i = add(R, R_BUTTON, 100 + a);
        snprintf(R->label[i], sizeof R->label[i], "%s", app_name(p->apps[a].id));
        if (app) { R->b[i].draw_avatar = app_avatar; R->b[i].ctx = (void *)app; R->b[i].trailing = grant[a] ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF; }
        else snprintf(R->sub[i], sizeof R->sub[i], "Not installed on this device");
    }
    if (!p->napps) { i = add(R, R_NOTE, -1); snprintf(R->label[i], sizeof R->label[i], "It asked for no apps."); }
    i = add(R, R_CARD, -1);
    char ip[20], fp[24];
    ip_str(p->peer_ip, ip, sizeof ip);
    uint8_t d[32];
    char hex[17];
    lk_fingerprint(p->host_pub, hex);
    (void)d;
    fp_str(hex, fp, sizeof fp);
    snprintf(R->label[i], sizeof R->label[i], "%s", p->computer[0] ? p->computer : "A computer");
    snprintf(R->sub[i], sizeof R->sub[i], "%s · key\n%s", ip, fp);
    if (link_pair_state() == LP_DECIDE) {
        i = add(R, R_BUTTON, 1);
        snprintf(R->label[i], sizeof R->label[i], "Don't allow");
        R->b[i].icon = FIG_ICON_CLOSE;
        fig_list_footer(&R->L, -1, "Allow", false);
    }
    rows_layout(R);
}

static void pair_enter(void)
{
    if (!Pp) Pp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    memset(grant, 0, sizeof grant);
    pairShown = (lp_state_t)-1;
    link_pair_open();
}
static bool listed(lp_state_t s) { return s == LP_DECIDE || s == LP_CONFIRMING; }
static void pair_step(float dt)
{
    if (!Pp) return;
    lp_state_t s = link_pair_state();
    const lk_pair_info_t *p = link_pair_info();
    if (s != pairShown || (listed(s) && p->host_confirmed != pairConfShown)) {
        if (listed(s)) { scroll_t sc = scroll_of(&Pp->L); bool keep = listed(pairShown); pair_fill(); if (keep) scroll_to(&Pp->L, sc); }
        if (s == LP_PAIRED) { fig_sfx(FIG_SFX_SUCCESS); fig_confirm_show(true, "Connected", NULL); pairedAt = fig_now(); }
        if (s == LP_FAILED && listed(pairShown)) fig_sfx(FIG_SFX_FAILURE);
        pairShown = s; pairConfShown = p->host_confirmed;
    }
    // paired: back to where pairing was opened from, once the confirmation has shown
    if (s == LP_PAIRED && fig_now() - pairedAt > 1.2 && fig_nav_top() == &FIG_SCREEN_LINK_PAIR) { link_pair_close(); fig_nav_back(); }
    if (listed(s)) fig_list_step(&Pp->L, dt);
    spin += dt;
    if (spin > 1000) spin = 0;
}

static void pair_draw(const fig_xf_t *f, float a)
{
    if (!Pp) return;
    lp_state_t s = link_pair_state();
    const fig_theme_t *th = fig_theme();
    if (listed(s)) { fig_list_draw(&Pp->L, f, a); return; }
    char line[96];
    if (s == LP_WAITING || s == LP_CLOSED || s == LP_PAIRED) {
        // the window: an arc along the rim for the time left, the device's name and address in the middle
        // whole seconds: the arc changes once a second, so the screen is drawn once a second, not every frame
        float left = ceilf(link_pair_left()) / 120.0f;
        if (left < 0) left = 0;
        // the time left in the window: an arc along the rim, from 12 o'clock, shrinking
        const float r = 221 * f->k, a0 = -PI_F / 2, gap = 0.30f;
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), r, 8 * f->k, a0 + gap, a0 + 2 * PI_F - gap, th->surfaceContainer, a);
        if (left > 0.002f) fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), r, 8 * f->k, a0 + gap, a0 + gap + (2 * PI_F - 2 * gap) * left, th->primary, a);
        fig_icon(f, FIG_ICON_DEVICES, C, 96, 40, th->primary, a);
        fig_text_c(&FIG_TYPE_TITLE_MEDIUM, "Pair new device", f, C, 126, th->onSurface, a);
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, "Choose this device on your computer.", 360, 2, FIG_TEXT_CENTER);
        fig_layer(t, f, C - 180, 166, th->onSurfaceVariant, a);
        float top = 166 + (t ? t->box_h : 60) + FIG_SPACE_S;
        // the device as the computer lists it, and its address for typing in
        fig_rrect(f, C - 150, top, 300, 92, 46, th->surfaceContainer, a);
        fig_text_c(&FIG_TYPE_TITLE_SMALL, link_device_name(), f, C, top + FIG_SPACE_M, th->onSurface, a);
        snprintf(line, sizeof line, "%s", link_pair_address()[0] ? link_pair_address() : "Joining the network…");
        fig_text_c(&FIG_TYPE_BODY_SMALL, line, f, C, top + FIG_SPACE_M + 36, th->onSurfaceVariant, a);
        return;
    }
    // locked or failed: what happened, and Try again
    bool locked = s == LP_LOCKED;
    fig_circle(f, C, 140, 40, th->errorContainer, a);
    fig_icon(f, locked ? FIG_ICON_LOCK : FIG_ICON_CLOSE, C, 140, 40, th->onErrorContainer, a);
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, locked ? "Too many tries" : "Not paired", f, C, 196, th->onSurface, a);
    if (locked) snprintf(line, sizeof line, "Pairing opens again in %d s.", (int)ceilf(link_pair_locked_for()));
    else snprintf(line, sizeof line, "%s", link_pair_failure());
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, line, 320, 3, FIG_TEXT_CENTER), f, C - 160, 240, th->onSurfaceVariant, a);
}

static void pair_press(float x, float y, bool d) { if (Pp && listed(link_pair_state())) fig_list_press(&Pp->L, x, y, d); }
static void pair_tap(float x, float y)
{
    if (!Pp || link_pair_state() != LP_DECIDE) return;
    int i = fig_list_hit(&Pp->L, x, y);
    const lk_pair_info_t *p = link_pair_info();
    if (i == FIG_LIST_FOOTER) {
        const char *g[LK_MAX_REQ_APPS];
        int n = 0;
        for (int a = 0; a < p->napps; a++) if (grant[a] && link_installed_app(p->apps[a].id)) g[n++] = p->apps[a].id;
        fig_sfx(FIG_SFX_CLICK);
        link_pair_allow(g, n);
        return;
    }
    if (i < 1) return;
    if (Pp->kind[i] == R_BUTTON && Pp->tag[i] == 1) { fig_sfx(FIG_SFX_CLICK); link_pair_decline(); return; }
    if (Pp->tag[i] >= 100) {
        int a = Pp->tag[i] - 100;
        if (!link_installed_app(p->apps[a].id)) return;
        fig_sfx(FIG_SFX_CLICK);
        grant[a] = !grant[a];
        Pp->b[i].trailing = grant[a] ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF;
    }
}
static bool pair_drag(int p, int axis, float dx, float dy, float v) { return Pp && listed(link_pair_state()) ? fig_list_drag(&Pp->L, p, axis, dy) : false; }
static const char *pair_edge(int *icon, bool *tonal)
{
    lp_state_t s = link_pair_state();
    *tonal = true; *icon = -1;
    if (s == LP_FAILED) return "Try again";
    if (s == LP_WAITING) return "Cancel";
    return NULL;
}
static void pair_edge_tap(void)
{
    fig_sfx(FIG_SFX_CLICK);
    if (link_pair_state() == LP_FAILED) { link_pair_close(); link_pair_open(); }
    else { link_pair_close(); fig_nav_back(); }
}
const fig_screen_t FIG_SCREEN_LINK_PAIR = { .name = "pair", .time = true, .enter = pair_enter, .step = pair_step, .draw = pair_draw,
                                            .press = pair_press, .tap = pair_tap, .drag = pair_drag, .edge_action = pair_edge,
                                            .edge_tap = pair_edge_tap };

/// The console's `link pair` and `link devices` (run on the frame loop): Settings › Connected devices (› Pair).
void fig__link_ui_open(bool pair)
{
    if (pair) { fig_nav_push(&FIG_SCREEN_LINK_PAIR, FIG_ENTER_PUSH); return; }   // over Connected devices, once it shows
    fig_dialogs_close_now();
    fig_nav_jump(NULL);
    fig_nav_push(&FIG_SCREEN_LINK, FIG_ENTER_PUSH);
}
