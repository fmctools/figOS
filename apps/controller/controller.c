// Controller: a deck of actions on your Mac, from the device. figOS's reference app for Link
// (fig_link.h): the actions are the host's, never the device's; the device sends only an action's id. The host is the
// example in link/examples/controller (Node, @figos/link), or any host app serving "controller".
//   main      the deck the host sent (for the app in front on the Mac: a header with its name), one button an action;
//             a press is a request "act" with a 2.5 s deadline, never queued or retried; dangerous actions ask first.
//             No host: how to get one (Pair). Not granted: Allow. Not connected: what's wrong, in the OS's words
//             (fig_link_status: "Controller Host isn't running on MacBook Pro", "MacBook Pro is asleep", …) and its fix.
//             The top bar: one blind button, the Mac ("MacBook Pro"; "No Mac"); no clock. Its blind: the
//             deck's parts when it has two or more (which part shows), the Mac (a submenu of the Macs serving
//             Controller with two or more), or Pair a Mac; Settings (Reload the deck, the last press's time).
//   sound     two levels of the Mac side by side (two half-discs of the pill slider), from a deck row, when the host
//             offers two controls; each drags on its own; a swipe right is back
//   dial      the levels on a ring (the rim slider), the mode pill in its mouth picks which one, from a deck row, when
//             the host offers a control
//
// Messages (Controller's own, version 1; link/examples/controller/README.md):
//   device → host  REQ deck {}                       → {"enabled","locked","front","actions":[{id,label,icon,sub,confirm,warn}],"why"}
//   host → device  MSG deck {…the same…}               when the front app, the lock or the config changes
//   device → host  REQ act {"id","confirmed"} (2.5 s)   → {"ms"} or an error: REMOTE with the reason ("Your Mac is locked")
//   the deck's "controls":[{id,label,icon,value}]     levels the Mac offers (value 0…1); none: no sound or dial row
//   device → host  REQ set {"id","value"} (2.5 s)       → {"value"}; one at a time, the newest value next, never queued
#include "controller.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "figos.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "controller";

#define C 233.0f
#define PI_F 3.14159265f
#define MAXA 16
#define MAXC 4
#define ACT_TIMEOUT_MS 2500              // presses: answered in 2.5 s or "Didn't hear back"; at 1 s one TCP retry on a weak link (1 s, then 2) failed a press that arrived

typedef struct {
    char id[24], label[40], sub[48], warn[96], group[32];
    int icon;
    bool confirm;
} action_t;

typedef struct {
    char id[24], label[24];
    int icon;
    float value;                         // 0…1, as last shown here
    float want;                          // to send (< 0: nothing)
    double changedAt;                    // when a finger last set it: the host's word waits, it may be older
} control_t;

static struct {
    action_t a[MAXA];
    int n;
    bool have, enabled, locked;
    char front[40], why[160];
    char needPane[16], needMsg[160];     // a permission the Mac lacks (the host says which, and what to switch on)
    int settingsReq;
    uint32_t host;                       // the Mac chosen in the Mac blind (0: the only one)
    int deckReq;                         // the deck request in flight (0: none)
    double deckAt;                       // when the deck was last asked for
    int actReq;                          // the press in flight
    int actRow;                          // its row
    int64_t actT0;                       // µs, for the latency
    int doneRow;                         // the row showing its result
    double doneAt;
    char doneSub[48];
    int ver;                             // bumps when the rows change
    bool wasReach;
    float lastMs;                        // the last press's round trip
    int presses;
    // the deck's rows (here, in PSRAM: statics are internal RAM)
    fig_button_t btn[2 * MAXA + 1];
    int rowAction[2 * MAXA + 1];         // a row's action (−1: the header or a group's sub-header)
    char rowGroup[2 * MAXA + 1][40];
    fig_link_host_t hosts[4];            // the Macs serving Controller
    int nhosts;
    char rimLabel[48];
    char secGroup[4][32];                // the deck's parts: its own actions (""), then each app's group
    int nsec, section;                   // how many; the one shown (several: the deck blind picks)
    bool toTop;                          // the next rows build scrolls to the top (where the permission card is)
    fig_link_status_t ls;
    control_t ctl[MAXC];                 // the levels the Mac offers
    int nctl;
    int setReq;                          // the "set" in flight (0: none)
    char soundLabel[64];
    fig_pill_t soundA, soundB;
    float soundV[2];
    fig_rim_slider_t dial;
    float dialV;
    int dialMode;
    fig_spring_t wheel;
    bool wheelDown;
} *Dp;
#define D (*Dp)
#define LS D.ls                          // the Link's state while not connected (main_step)

static const fig_screen_t MAIN;
static const fig_menu_t BLIND;

// ----- the host's icon names → the OS's icons -----

static int icon_of(const char *s)
{
    static const struct { const char *n; int i; } map[] = {
        { "play", FIG_ICON_PLAY }, { "playpause", FIG_ICON_PLAY }, { "pause", FIG_ICON_PAUSE }, { "stop", FIG_ICON_STOP },
        { "next", FIG_ICON_SKIP_NEXT }, { "previous", FIG_ICON_SKIP_PREVIOUS }, { "volume_up", FIG_ICON_VOLUME_UP },
        { "volume_down", FIG_ICON_VOLUME_DOWN }, { "mute", FIG_ICON_VOLUME_OFF }, { "volume", FIG_ICON_VOLUME }, { "keyboard", FIG_ICON_KEYBOARD },
        { "terminal", FIG_ICON_TERMINAL }, { "open", FIG_ICON_OPEN_IN_NEW }, { "screenshot", FIG_ICON_SCREENSHOT_MONITOR },
        { "lock", FIG_ICON_LOCK }, { "light", FIG_ICON_LIGHT_MODE }, { "bolt", FIG_ICON_BOLT }, { "music", FIG_ICON_MUSIC_NOTE },
        { "mic", FIG_ICON_MIC }, { "timer", FIG_ICON_TIMER }, { "edit", FIG_ICON_EDIT }, { "laptop", FIG_ICON_LAPTOP }, { "refresh", FIG_ICON_REFRESH },
        { "settings", FIG_ICON_SETTINGS }, { "apps", FIG_ICON_APPS }, { "coffee", FIG_ICON_COFFEE }, { "notifications", FIG_ICON_NOTIFICATIONS },
    };
    for (size_t k = 0; s && k < sizeof map / sizeof map[0]; k++) if (!strcmp(map[k].n, s)) return map[k].i;
    return FIG_ICON_BOLT;
}

static void str(char *dst, size_t n, const cJSON *o, const char *k) { const cJSON *j = cJSON_GetObjectItem(o, k); snprintf(dst, n, "%s", cJSON_IsString(j) ? j->valuestring : ""); }

static void take_deck(const void *body, int len)
{
    cJSON *j = cJSON_ParseWithLength(body, (size_t)len);
    if (!j) return;
    D.have = true;
    D.enabled = !cJSON_IsFalse(cJSON_GetObjectItem(j, "enabled"));
    D.locked = cJSON_IsTrue(cJSON_GetObjectItem(j, "locked"));
    str(D.front, sizeof D.front, j, "front");
    str(D.why, sizeof D.why, j, "why");
    const cJSON *nd = cJSON_GetObjectItem(j, "needs");
    str(D.needPane, sizeof D.needPane, nd, "pane");
    str(D.needMsg, sizeof D.needMsg, nd, "message");
    int was = D.nctl;
    D.nctl = 0;
    const cJSON *cj;
    cJSON_ArrayForEach(cj, cJSON_GetObjectItem(j, "controls")) {
        if (D.nctl >= MAXC) break;
        control_t c = { .want = -1 };
        str(c.id, sizeof c.id, cj, "id");
        if (!c.id[0]) continue;
        str(c.label, sizeof c.label, cj, "label");
        char ic[24];
        str(ic, sizeof ic, cj, "icon");
        c.icon = icon_of(ic);
        const cJSON *v = cJSON_GetObjectItem(cj, "value");
        c.value = cJSON_IsNumber(v) ? (float)v->valuedouble : 0;
        c.value = c.value < 0 ? 0 : c.value > 1 ? 1 : c.value;
        control_t *o = &D.ctl[D.nctl];
        if (D.nctl < was && !strcmp(o->id, c.id)) {      // a value set here stands over a deck sent before the Mac had it
            c.changedAt = o->changedAt;
            if (o->want >= 0 || fig_now() - o->changedAt < 3) { c.value = o->value; c.want = o->want; }
        }
        *o = c;
        D.nctl++;
    }
    D.n = 0;
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItem(j, "actions")) {
        if (D.n >= MAXA) break;
        action_t *x = &D.a[D.n];
        str(x->id, sizeof x->id, a, "id");
        if (!x->id[0]) continue;
        str(x->label, sizeof x->label, a, "label");
        str(x->sub, sizeof x->sub, a, "sub");
        str(x->warn, sizeof x->warn, a, "warn");
        str(x->group, sizeof x->group, a, "group");
        char ic[24];
        str(ic, sizeof ic, a, "icon");
        x->icon = icon_of(ic);
        x->confirm = cJSON_IsTrue(cJSON_GetObjectItem(a, "confirm"));
        if (x->confirm && !x->sub[0]) snprintf(x->sub, sizeof x->sub, "Asks first");
        D.n++;
    }
    cJSON_Delete(j);
    D.nsec = 0;
    for (int k = 0; k < D.n; k++) {                  // the parts in the deck's order (its own first, then each app's)
        bool seen = false;
        for (int q = 0; q < D.nsec; q++) if (!strcmp(D.secGroup[q], D.a[k].group)) seen = true;
        if (!seen && D.nsec < 4) { memcpy(D.secGroup[D.nsec], D.a[k].group, sizeof D.secGroup[0]); D.secGroup[D.nsec++][sizeof D.secGroup[0] - 1] = 0; }
    }
    if (D.section >= D.nsec) D.section = 0;
    D.doneRow = -1;
    D.ver++;
}

// ----- Link -----

static const fig_link_host_t *host_shown(void);
static uint32_t target(void) { const fig_link_host_t *h = host_shown(); return h ? h->id : 0; }

static void got_deck(int status, const fig_link_msg_t *r, void *ctx)
{
    D.deckReq = 0;
    if (status == FIG_OK && r) take_deck(r->body, r->len);
    else ESP_LOGW(TAG, "deck: %d", status);
}

static void ask_deck(void)
{
    const fig_link_host_t *h = host_shown();
    if (D.deckReq > 0 || !h || !h->reachable) return;
    D.deckAt = fig_now();
    int id = fig_link_request(&CONTROLLER_APP, "deck", "{}", 2, &(fig_link_req_t){ .host = target(), .timeout_ms = 8000 }, got_deck, NULL);
    D.deckReq = id > 0 ? id : 0;
}

static void on_link(const fig_link_event_t *e, void *ctx)
{
    if (!Dp) return;
    if (e->kind == FIG_LINK_EV_MESSAGE && !strcmp(e->msg->path, "deck") && e->msg->host == target()) take_deck(e->msg->body, e->msg->len);
    else if (e->kind == FIG_LINK_EV_REACH && !e->reachable) { D.actReq = 0; D.ver++; }
    else if (e->kind == FIG_LINK_EV_GRANTS) { D.have = false; D.n = 0; D.ver++; }
}

static void alert_ok(void *ctx) { (void)ctx; }

// ----- the Mac's levels: one "set" in flight, the newest value next; never queued, never retried -----

static void set_next(void);
static void set_done(int status, const fig_link_msg_t *r, void *ctx)
{
    D.setReq = 0;
    // no answer in time: a level isn't an action, the newest value replaces it and the slider goes on. A refusal stops it
    if (status == FIG_OK || status == FIG_ERR_TIMEOUT) {
        if (status) ESP_LOGW(TAG, "set: no answer in %d ms", ACT_TIMEOUT_MS);
        set_next();
        return;
    }
    for (int i = 0; i < D.nctl; i++) D.ctl[i].want = -1;
    fig_sfx(FIG_SFX_FAILURE);
    char why[200];
    snprintf(why, sizeof why, "%.*s", r && r->len ? r->len : 0, r && r->body ? (const char *)r->body : "");
    fig_alert_open(&(fig_alert_t){ .app = &CONTROLLER_APP, .icon = FIG_ICON_CLOSE, .title = "Not done", .text = why[0] && why[0] != '{' ? why : "The Mac couldn't do it.",
                                   .dismiss_only = true, .on_dismiss = alert_ok });
}
static void set_next(void)
{
    if (D.setReq) return;
    for (int i = 0; i < D.nctl; i++) {
        control_t *c = &D.ctl[i];
        if (c->want < 0) continue;
        char body[64];
        int n = snprintf(body, sizeof body, "{\"id\":\"%s\",\"value\":%.3f}", c->id, c->want);
        c->want = -1;
        int id = fig_link_request(&CONTROLLER_APP, "set", body, n, &(fig_link_req_t){ .host = target(), .timeout_ms = ACT_TIMEOUT_MS }, set_done, NULL);
        if (id > 0) D.setReq = id; else fig_sfx(FIG_SFX_FAILURE);
        return;
    }
}
static void control_to(int i, float v)
{
    if (i < 0 || i >= D.nctl) return;
    D.ctl[i].value = v; D.ctl[i].want = v; D.ctl[i].changedAt = fig_now();
    set_next();
}

static void acted(int status, const fig_link_msg_t *r, void *ctx)
{
    int row = (int)(intptr_t)ctx;
    float ms = (float)(esp_timer_get_time() - D.actT0) / 1000.0f;
    D.actReq = 0;
    D.doneRow = row;
    D.doneAt = fig_now();
    if (status == FIG_OK) {
        D.lastMs = ms;
        D.presses++;
        snprintf(D.doneSub, sizeof D.doneSub, "Done · %.0f ms", ms);
        ESP_LOGI(TAG, "act %s: done in %.1f ms", row < D.n ? D.a[row].id : "?", ms);
        fig_sfx(FIG_SFX_SUCCESS);
    } else {
        D.doneRow = -1;
        fig_sfx(FIG_SFX_FAILURE);
        ESP_LOGI(TAG, "act %s: answered %d in %.1f ms", row < D.n ? D.a[row].id : "?", status, ms);
        char why[200];
        if (status == FIG_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "act %s: no answer in %d ms", row < D.n ? D.a[row].id : "?", ACT_TIMEOUT_MS);
            fig_alert_open(&(fig_alert_t){ .app = &CONTROLLER_APP, .icon = FIG_ICON_LAPTOP, .title = "Didn't hear back from your Mac",
                                           .text = "It may have done it or not. Check the Mac before you press again.", .dismiss_only = true, .on_dismiss = alert_ok });
        } else if (r && r->len && ((const char *)r->body)[0] == '{') {
            // {"message", "needs": {"pane", "app", "message"}}: the Mac lacks a permission; the deck says so and offers
            // "Open on Mac" at its top
            cJSON *j = cJSON_ParseWithLength(r->body, (size_t)r->len), *nd = cJSON_GetObjectItem(j, "needs");
            str(D.needPane, sizeof D.needPane, nd, "pane");
            str(D.needMsg, sizeof D.needMsg, nd, "message");
            if (!D.needPane[0]) str(D.needMsg, sizeof D.needMsg, j, "message");
            cJSON_Delete(j);
            D.toTop = true;
        } else {
            snprintf(why, sizeof why, "%.*s", r && r->len ? r->len : 0, r && r->body ? (const char *)r->body : "");
            ESP_LOGW(TAG, "act: %d %s", status, why);
            fig_alert_open(&(fig_alert_t){ .app = &CONTROLLER_APP, .icon = FIG_ICON_CLOSE, .title = "Not done",
                                           .text = why[0] ? why : "The Mac couldn't do it.", .dismiss_only = true, .on_dismiss = alert_ok });
        }
    }
    D.ver++;
}

static void press(int row, bool confirmed)
{
    if (row < 0 || row >= D.n || D.actReq) return;
    char body[96];
    int n = snprintf(body, sizeof body, "{\"id\":\"%s\",\"confirmed\":%s}", D.a[row].id, confirmed ? "true" : "false");
    D.actT0 = esp_timer_get_time();
    int id = fig_link_request(&CONTROLLER_APP, "act", body, n, &(fig_link_req_t){ .host = target(), .timeout_ms = ACT_TIMEOUT_MS }, acted, (void *)(intptr_t)row);
    if (id < 0) {                        // no session: no press (never queued); what's wrong, in the OS's words
        fig_sfx(FIG_SFX_FAILURE);
        fig_link_status_t st;
        fig_link_status(&CONTROLLER_APP, target(), &st);
        char text[240];
        snprintf(text, sizeof text, "Nothing was sent. %s", st.state == FIG_LINK_ST_CONNECTED ? "" : st.body);
        fig_alert_open(&(fig_alert_t){ .app = &CONTROLLER_APP, .icon = fig_link_status_icon(&st),
                                       .title = st.state == FIG_LINK_ST_CONNECTED ? "Mac busy" : st.title, .text = text,
                                       .dismiss_only = true, .on_dismiss = alert_ok });
        return;
    }
    fig_sfx(FIG_SFX_CLICK);
    D.actReq = id;
    D.actRow = row;
    D.doneRow = -1;
    D.ver++;
}

// "Open on Mac": the host opens System Settings at the pane with the switch (it needs no permission for that)
static void opened(int status, const fig_link_msg_t *r, void *ctx)
{
    D.settingsReq = 0;
    D.ver++;
    if (status == FIG_OK) { fig_sfx(FIG_SFX_SUCCESS); fig_confirm_show(true, "Opened on Mac", &CONTROLLER_APP); }
    else { fig_sfx(FIG_SFX_FAILURE); fig_confirm_show(false, "Not opened", &CONTROLLER_APP); }
}
static void open_on_mac(void)
{
    if (D.settingsReq) return;
    char body[48];
    int n = snprintf(body, sizeof body, "{\"pane\":\"%s\"}", D.needPane);
    int id = fig_link_request(&CONTROLLER_APP, "settings", body, n, &(fig_link_req_t){ .host = target(), .timeout_ms = 3000 }, opened, NULL);
    if (id < 0) { fig_sfx(FIG_SFX_FAILURE); return; }
    fig_sfx(FIG_SFX_CLICK);
    D.settingsReq = id;
    D.ver++;
}

// the action asked about, by its id: a new deck from the host can move rows while the question is up
static char confirmId[24];
static void confirm_yes(void *ctx)
{
    (void)ctx;
    for (int i = 0; i < D.n; i++) if (!strcmp(D.a[i].id, confirmId)) { press(i, true); return; }
}
static void ask_first(int row)
{
    snprintf(confirmId, sizeof confirmId, "%s", D.a[row].id);
    char t[80];
    snprintf(t, sizeof t, "%s?", D.a[row].label);
    fig_alert_open(&(fig_alert_t){ .app = &CONTROLLER_APP, .icon = D.a[row].icon, .title = t,
                                   .text = D.a[row].warn[0] ? D.a[row].warn : "This runs on your Mac.", .on_confirm = confirm_yes });
}

// ----- the top bar: one blind button, the Mac; its blind: the deck's parts, the Macs or Pair a Mac, then Settings -----

#define hosts D.hosts
#define nhosts D.nhosts
static void hosts_now(void) { nhosts = fig_link_hosts(&CONTROLLER_APP, hosts, 4); }
/// The computer shown: the one picked while it's connected, else one that is (a PC that's off or away doesn't hide the
/// Mac that answers: the board showed "stopped answering" for a Windows PC while the Mac was connected), else the one
/// picked, else the first allowed.
static const fig_link_host_t *host_shown(void)
{
    const fig_link_host_t *picked = NULL;
    for (int i = 0; i < nhosts; i++) if (hosts[i].id == D.host) picked = &hosts[i];
    if (picked && picked->reachable) return picked;
    for (int i = 0; i < nhosts; i++) if (hosts[i].granted && hosts[i].reachable) return &hosts[i];
    if (picked) return picked;
    for (int i = 0; i < nhosts; i++) if (hosts[i].granted) return &hosts[i];
    return nhosts ? &hosts[0] : NULL;
}
static int menu_count(void) { hosts_now(); return nhosts; }
static void menu_item(int i, fig_menu_item_t *o)
{
    const fig_link_host_t *s = host_shown();
    o->icon = FIG_ICON_LAPTOP;
    o->label = hosts[i].computer[0] ? hosts[i].computer : hosts[i].name;
    o->sub = !hosts[i].granted ? "Not allowed" : hosts[i].reachable ? "Connected" : "Not connected";
    o->checked = s && s->id == hosts[i].id;
}
static void menu_pick(int i) { if (i < nhosts) { D.host = hosts[i].id; D.have = false; D.n = 0; D.nsec = 0; D.section = 0; D.ver++; ask_deck(); } }
static const fig_menu_t MACS = { .app = &CONTROLLER_APP, .title = "Macs", .count = menu_count,
                                 .item = menu_item, .pick = menu_pick };

/// A part of the deck by name: the deck's own actions are "Mac", an app's group its app's name.
static const char *section_name(int q) { return D.secGroup[q][0] ? D.secGroup[q] : "Mac"; }
static int deck_count(void) { return D.nsec; }
static void deck_item(int i, fig_menu_item_t *o)
{
    static char sub[4][24];
    int n = 0;
    for (int k = 0; k < D.n; k++) n += !strcmp(D.a[k].group, D.secGroup[i]);
    snprintf(sub[i], sizeof sub[i], "%d action%s", n, n == 1 ? "" : "s");
    o->label = section_name(i); o->sub = sub[i];
    o->icon = D.secGroup[i][0] ? FIG_ICON_APPS : FIG_ICON_LAPTOP;
    o->checked = i == D.section;
}
static void deck_pick(int i) { if (i < D.nsec && i != D.section) { D.section = i; D.toTop = true; D.ver++; } }
static int deck_version(void) { return D.ver; }
#define rimLabel D.rimLabel
typedef enum { S_NO_HOST, S_DENIED, S_LINK, S_LOADING, S_DISABLED, S_DECK } state_t;   // S_LINK: not connected (fig_link_status)
static state_t state(void);
static const fig_top_bar_t *bar_now(void)
{
    static fig_top_bar_t b;
    hosts_now();
    const fig_link_host_t *s = host_shown();
    // the Mac's name without the owner's ("Sam's MacBook Pro" → "MacBook Pro"): the rim has room for a few words
    const char *n = s ? (s->computer[0] ? s->computer : s->name) : "No Mac";
    const char *q = strstr(n, "'s "), *q2 = strstr(n, "\xE2\x80\x99s ");
    if (q2 && (!q || q2 < q)) n = q2 + 5; else if (q) n = q + 3;
    snprintf(rimLabel, sizeof rimLabel, "%s", n);
    b = (fig_top_bar_t){ .n = 1, .slot = {        // one blind button: the Mac ("No Mac"); no clock
        { .kind = FIG_SLOT_BLIND, .icon = nhosts ? FIG_ICON_LAPTOP : FIG_ICON_LAPTOP_OFF, .label = rimLabel, .a11y = "Mac", .menu = &BLIND } } };
    return &b;
}

// ----- the deck: a list -----

static const fig_screen_t SOUND, DIAL;
static fig_list_t *L;
static int shownVer = -1;
#define btn D.btn
#define rowAction D.rowAction
#define rowGroup D.rowGroup

static void item(fig_list_t *l, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "Deck", w / 2, 32); return; }
    if (rowAction[i] == -2) {            // what the Mac needs, on a warning card
        const fig_theme_t *th = fig_theme();
        fig_rrect(f, 0, 0, w, h, r, th->warningContainer, a);
        fig_text(&FIG_TYPE_TITLE_SMALL, D.needPane[0] == 'a' && D.needPane[1] == 'u' ? "Automation is off" : "Accessibility is off", f, FIG_PAD_SCREEN, FIG_PAD_SCREEN, th->onWarningContainer, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, D.needMsg, w - 2 * FIG_PAD_SCREEN, 4, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN, FIG_PAD_SCREEN + 36 + FIG_SPACE_XXS, th->onWarningContainer, a);
        return;
    }
    if (rowAction[i] == -1) { fig_list_subheader(f, a, rowGroup[i], 28, 32); return; }
    fig_button_draw(f, a, &btn[i], 0, 0, w, h, r, 1, pressed);
}

static void rows_build(void)
{
    if (!L) L = fig_list_alloc();
    if (!L) return;
    L->draw = item;
    L->h[0] = 92; L->w[0] = 320; L->r0[0] = 0;
    rowAction[0] = -1;
    int i = 1;
    if (D.needPane[0]) {                 // the permission card and "Open on Mac" (rowAction −2, −3)
        rowAction[i] = -2; L->w[i] = 414; L->r0[i] = 36;
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, D.needMsg, 414 - 2 * FIG_PAD_SCREEN, 4, FIG_TEXT_LEFT);
        L->h[i] = (int16_t)(FIG_PAD_SCREEN + 36 + FIG_SPACE_XXS + (t ? t->box_h : 60) + FIG_PAD_SCREEN);
        i++;
        rowAction[i] = -3;
        btn[i] = (fig_button_t){ .icon = FIG_ICON_OPEN_IN_NEW, .label = "Open on Mac", .sub = D.settingsReq ? "Opening…" : NULL,
                                 .kind = FIG_BTN_FILLED };
        L->w[i] = 414; L->r0[i] = 52; L->h[i] = (int16_t)fig_button_height(&btn[i], 414);
        i++;
    }
    if (D.nctl >= 2) {                   // the Mac's levels: pages of their own (rowAction −4, −5)
        rowAction[i] = -4;
        snprintf(D.soundLabel, sizeof D.soundLabel, "%s and %s", D.ctl[0].label, D.ctl[1].label);
        btn[i] = (fig_button_t){ .icon = D.ctl[0].icon, .label = D.soundLabel };
        L->w[i] = 414; L->r0[i] = 52; L->h[i] = (int16_t)fig_button_height(&btn[i], 414);
        i++;
    }
    if (D.nctl >= 1) {
        rowAction[i] = -5;
        btn[i] = (fig_button_t){ .icon = FIG_ICON_TARGET, .label = "Dial" };
        L->w[i] = 414; L->r0[i] = 52; L->h[i] = (int16_t)fig_button_height(&btn[i], 414);
        i++;
    }
    bool part = D.nsec >= 2;                    // a deck in parts: the one picked in the deck blind
    for (int k = 0; k < D.n && i < FIG_LIST_MAX - 1; k++, i++) {
        if (part && strcmp(D.a[k].group, D.secGroup[D.section])) { i--; continue; }
        // the actions for the app in front on the Mac come after the deck's own, under its name
        if (!part && D.a[k].group[0] && (k == 0 || strcmp(D.a[k].group, D.a[k - 1].group))) {
            rowAction[i] = -1;
            char g[sizeof D.a[k].group];
            memcpy(g, D.a[k].group, sizeof g);
            snprintf(rowGroup[i], sizeof rowGroup[i], "In %s", g);
            L->w[i] = 414; L->r0[i] = 0; L->h[i] = 80;
            i++;
        }
        rowAction[i] = k;
        bool busy = D.actReq && D.actRow == k, done = D.doneRow == k;
        btn[i] = (fig_button_t){ .icon = D.a[k].icon, .label = D.a[k].label,
                                 .sub = busy ? "Sending…" : done ? D.doneSub : D.a[k].sub[0] ? D.a[k].sub : NULL,
                                 .sub_role = done ? 1 : 0, .kind = k == 0 ? FIG_BTN_FILLED : FIG_BTN_CONTAINER,
                                 .trailing = done ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE };
        L->w[i] = 414; L->r0[i] = 52;
        L->h[i] = (int16_t)fig_button_height(&btn[i], 414);
    }
    L->n = i;
    fig_list_footer_off(L);
    if (D.n) fig_list_footer(L, FIG_ICON_REFRESH, "Refresh", true);
    int n = L->n;
    bool keep = shownVer >= 0 && L->sl.anchor < n;
    int anchor = L->sl.anchor; float edge = L->sl.anchor_edge; bool up = L->sl.anchor_up;
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
    if (keep && !D.toTop) { L->sl.anchor = anchor; L->sl.anchor_edge = edge; L->sl.anchor_up = up; }
    D.toTop = false;
    shownVer = D.ver;
}

// ----- the main screen -----

// the state of the Mac shown in the top bar (the one picked in its sheet, else the first allowed)
static state_t state(void)
{
    const fig_link_host_t *h = host_shown();
    if (!h) return S_NO_HOST;
    if (!h->granted) return S_DENIED;
    if (!h->reachable) return S_LINK;
    if (!D.have) return S_LOADING;
    if (!D.enabled) return S_DISABLED;
    return S_DECK;
}

static void main_enter(void) { shownVer = -1; hosts_now(); }
static void main_step(float dt)
{
    if (!Dp) return;
    hosts_now();
    const fig_link_host_t *hs = host_shown();
    bool reach = hs && hs->reachable;
    if (reach && !D.wasReach) { D.have = false; ask_deck(); }       // a new session: the deck as it is now
    if (reach && !D.have && !D.deckReq && fig_now() - D.deckAt > 3) ask_deck();
    D.wasReach = reach;
    if (D.doneRow >= 0 && fig_now() - D.doneAt > 2.5) { D.doneRow = -1; D.ver++; }
    if (state() == S_DECK) {
        if (D.ver != shownVer) rows_build();
        if (L) fig_list_step(L, dt);
    }
    static double lsAt;                  // the Link's words, a few times a second (it reads the hosts' state)
    if (state() == S_LINK && fig_now() - lsAt > 0.25) { lsAt = fig_now(); fig_link_status(&CONTROLLER_APP, hs ? hs->id : 0, &LS); }
}

// while it connects or gets the deck, the loading indicator (fig_loading.h) takes the icon's place: the screen's moving
// part, so only its box is drawn and sent
#define LINK_CY 120                      // the status view's disc
#define EMPTY_CY 136                     // the empty views' disc
#define EMPTY_D 72.0f
static void spinner_draw(const fig_xf_t *f, float a)
{
    if (!Dp) return;
    if (state() == S_LINK) fig_link_status_moving(f, a, &LS, LINK_CY);
    else if (state() == S_LOADING) fig_loading(f, a, C, EMPTY_CY, EMPTY_D, true);
}
static bool spinner_box(int b[4])
{
    if (!Dp) return false;
    if (state() == S_LINK) return fig_link_status_box(&LS, LINK_CY, b);
    return state() == S_LOADING && fig_loading_box(C, EMPTY_CY, EMPTY_D, b);
}

static void empty(const fig_xf_t *f, float a, int icon, const char *title, const char *body, bool busy)
{
    const fig_theme_t *th = fig_theme();
    if (!busy) {                         // (busy: the loading indicator in its place is the moving part, spinner_draw)
        fig_circle(f, C, EMPTY_CY, EMPTY_D / 2, th->primaryContainer, a);
        fig_icon(f, icon, C, EMPTY_CY, 40, th->onPrimaryContainer, a);
    }
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, title, f, C, 196, th->onSurface, a);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, body, 340, 4, FIG_TEXT_CENTER), f, C - 170, 238, th->onSurfaceVariant, a);
}

static void main_draw(const fig_xf_t *f, float a)
{
    if (!Dp) return;
    const fig_link_host_t *h = host_shown();
    char body[200];
    switch (state()) {
    case S_NO_HOST:
        empty(f, a, FIG_ICON_LAPTOP, "Control your Mac", "Run the Controller host on your Mac, then pair it.", false);
        break;
    case S_DENIED:
        snprintf(body, sizeof body, "Let %s reach Controller in Connected devices.", h ? h->name : "the host app");
        empty(f, a, FIG_ICON_LOCK, "Not allowed yet", body, false);
        break;
    case S_LINK: fig_link_status_draw(f, a, &LS, LINK_CY); break;      // the OS's words for what's wrong, and its fix below
    case S_LOADING: empty(f, a, FIG_ICON_LAPTOP, "Connected", "Getting the deck…", true); break;
    case S_DISABLED: empty(f, a, FIG_ICON_LOCK, "Not turned on", D.why[0] ? D.why : "Turn on this device in the Controller host on the Mac.", false); break;
    case S_DECK: if (L && shownVer >= 0) fig_list_draw(L, f, a); break;
    }
}

static void main_press(float x, float y, bool d) { if (state() == S_DECK && L) fig_list_press(L, x, y, d); }
static void main_tap(float x, float y)
{
    if (state() != S_DECK || !L) return;
    int i = fig_list_hit(L, x, y);
    if (i == FIG_LIST_FOOTER) { fig_sfx(FIG_SFX_CLICK); D.have = false; ask_deck(); return; }
    if (i >= 0 && i < L->n && rowAction[i] == -3) { open_on_mac(); return; }
    if (i >= 0 && i < L->n && (rowAction[i] == -4 || rowAction[i] == -5)) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(rowAction[i] == -4 ? &SOUND : &DIAL, FIG_ENTER_PUSH); return; }
    int row = i >= 0 && i < L->n ? rowAction[i] : -1;
    if (row < 0 || row >= D.n || D.actReq) return;
    if (D.a[row].confirm) { fig_sfx(FIG_SFX_CLICK); ask_first(row); }
    else press(row, false);
}
static bool main_drag(int p, int axis, float dx, float dy, float v) { return state() == S_DECK && L ? fig_list_drag(L, p, axis, dy) : false; }

static void permission_back(bool allowed, void *ctx) { (void)ctx; if (allowed) { D.have = false; fig_link_retry(&CONTROLLER_APP); } }
static const char *main_edge(int *icon, bool *tonal)
{
    *tonal = true;
    switch (state()) {
    case S_NO_HOST: *tonal = false; return "Pair";
    case S_DENIED: *tonal = false; return "Allow";
    case S_LINK: return LS.action;     // Retry, Wake, or none (connecting, waking)
    default: return NULL;
    }
}
static void main_edge_tap(void)                   // (the OS makes the EdgeButton's click)
{
    state_t s = state();
    if (s == S_NO_HOST || s == S_DENIED) fig_link_request_permission(&CONTROLLER_APP, permission_back, NULL);
    else if (s == S_LINK) fig_link_status_act(&CONTROLLER_APP, &LS, permission_back, NULL);
    else fig_link_retry(&CONTROLLER_APP);
}

static const fig_screen_t MAIN = { .name = "controller", .app = &CONTROLLER_APP, .enter = main_enter, .step = main_step,
                                   .draw = main_draw, .press = main_press, .tap = main_tap, .drag = main_drag,
                                   .edge_action = main_edge, .edge_tap = main_edge_tap, .top_bar = bar_now,
                                   .draw_moving = spinner_draw, .moving_box = spinner_box };

// ----- the sound page: two levels side by side, the pill's two half-discs, each its own hue -----

#define TONE(i) ((i) % 2 ? FIG_PILL_TONE_NEUTRAL : FIG_PILL_TONE_QUIET)   // one family: grey and the primary (2026-11-05)

static void level_format(float v, char *out, int n) { snprintf(out, n, "%d", (int)(v * 100 + 0.5f)); }
static void sound_changed(float v, bool done, void *ctx) { (void)done; control_to((int)(intptr_t)ctx, v); }
/// A page shows only while the deck does: anything else (the Mac gone, the deck taken back) is the main screen's to say.
static void leave_if_gone(const fig_screen_t *s, int need) { if ((state() != S_DECK || D.nctl < need) && fig_nav_top() == s && !fig_nav_moving()) fig_nav_back(); }
static void sound_enter(void)
{
    D.soundV[0] = D.ctl[0].value; D.soundV[1] = D.ctl[1].value;
    for (int i = 0; i < 2; i++) {
        fig_pill_t *p = i ? &D.soundB : &D.soundA;
        *p = (fig_pill_t){ .axis = FIG_PILL_V, .size = i ? FIG_PILL_HALF_R : FIG_PILL_HALF_L, .tone = TONE(i), .value = &D.soundV[i], .icon = D.ctl[i].icon,
                           .icon_off = D.ctl[i].icon == FIG_ICON_VOLUME ? FIG_ICON_VOLUME_OFF : 0, .format = level_format, .changed = sound_changed, .ctx = (void *)(intptr_t)i };
        fig_pill_init(p);
    }
}
static void sound_step(float dt)
{
    leave_if_gone(&SOUND, 2);
    for (int i = 0; i < 2 && i < D.nctl; i++) { fig_pill_t *p = i ? &D.soundB : &D.soundA; if (!p->st.dragging) D.soundV[i] = D.ctl[i].value; }
    fig_pill_step(&D.soundA, dt); fig_pill_step(&D.soundB, dt);
}
static void sound_still(const fig_xf_t *f, float a) { (void)f; (void)a; }
static void sound_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &D.soundA); fig_pill_draw(f, a, &D.soundB); }
static bool sound_box(int b[4])
{
    int q[4];
    bool x = fig_pill_moving_box(&D.soundA, b), y = fig_pill_moving_box(&D.soundB, q);
    if (y && !x) memcpy(b, q, sizeof q);
    if (x && y) { if (q[0] < b[0]) b[0] = q[0]; if (q[1] < b[1]) b[1] = q[1]; if (q[2] > b[2]) b[2] = q[2]; if (q[3] > b[3]) b[3] = q[3]; }
    return x || y;
}
static void sound_press(float x, float y, bool d) { fig_pill_press(&D.soundA, x, y, d); fig_pill_press(&D.soundB, x, y, d); }
static void sound_tap(float x, float y) { if (!fig_pill_tap(&D.soundA, x, y)) fig_pill_tap(&D.soundB, x, y); }
static bool sound_drag(int p, int axis, float dx, float dy, float v)
{
    bool t = fig_pill_drag(&D.soundA, p, axis, dx, dy, v);
    return fig_pill_drag(&D.soundB, p, axis, dx, dy, v) || t;
}
static const fig_screen_t SOUND = { .name = "controller sound", .app = &CONTROLLER_APP, .enter = sound_enter, .step = sound_step, .draw = sound_still,
                                    .draw_moving = sound_moving, .moving_box = sound_box, .press = sound_press, .tap = sound_tap, .drag = sound_drag };

// ----- the dial: the levels on a ring; the mode pill in its mouth picks which one (one 180 × 96 target) -----

#define WHEEL_Y 318.0f
static void dial_changed(float v, bool done, void *ctx) { (void)done; (void)ctx; control_to(D.dialMode, v); }
static void dial_enter(void)
{
    if (D.dialMode >= D.nctl) D.dialMode = 0;
    D.dialV = D.ctl[D.dialMode].value;
    D.dial = (fig_rim_slider_t){ .r = 160, .width = 18, .a0 = 212, .a1 = 508, .dot = 13, .gap = 10.5f, .value = &D.dialV, .changed = dial_changed, .tone = TONE(D.dialMode) };
    fig_rim_slider_init(&D.dial);
    fig_spring_init(&D.wheel, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.002f);
    D.wheelDown = false;
}
static void dial_step(float dt)
{
    leave_if_gone(&DIAL, 1);
    if (D.dialMode >= D.nctl) return;
    if (!D.dial.st.dragging) D.dialV = D.ctl[D.dialMode].value;
    fig_rim_slider_step(&D.dial, dt);
    fig_spring_step(&D.wheel, dt);
}
static void dial_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    int n = D.nctl;
    if (!n) return;
    // the modes as a wheel: the one picked in the pill, its neighbours fading above and below (with one mode, the pill alone)
    float m = D.wheel.value;
    int at = (int)floorf(m);
    for (int i = at - 1; i <= at + 2; i++) {
        float dd = i - m, d = fabsf(dd), y = WHEEL_Y + dd * 46, al = a * (d > 1.3f ? 0 : 1 - d * 0.55f);
        if (al <= 0.01f || (n == 1 && d > 0.5f)) continue;
        const char *lab = D.ctl[(D.dialMode + i % n + n) % n].label;
        if (d < 0.5f) fig_rrect(f, C - 90, y - 28, 180, 56, FIG_RADIUS_FULL(56), th->surfaceContainerHigh, a * (1 - d * 1.6f));
        if (d < 0.5f && D.wheelDown) fig_rrect(f, C - 90, y - 28, 180, 56, FIG_RADIUS_FULL(56), th->onSurface, a * FIG_STATE_PRESSED);
        fig_text_mid(d < 0.5f ? &FIG_TYPE_LABEL_SMALL : &FIG_TYPE_BODY_SMALL, lab, f, C, y, d < 0.5f ? th->onSurface : th->onSurfaceVariant, d < 0.5f ? a : al * 0.75f);
    }
}
static void dial_moving(const fig_xf_t *f, float a)
{
    if (D.dialMode >= D.nctl) return;
    fig_rim_slider_draw(f, a, &D.dial);
    char b[8];
    level_format(D.dial.st.v.value, b, sizeof b);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, b, f, C, 202, fig_theme()->onSurface, a);
}
static bool dial_box(int b[4])
{
    if (!fig_rim_slider_moving_box(&D.dial, b)) return false;
    if (b[0] > C - 120) b[0] = (int)C - 120;             // the value in its middle
    if (b[1] > 140) b[1] = 140;
    if (b[2] < C + 120) b[2] = (int)C + 120;
    if (b[3] < 264) b[3] = 264;
    return true;
}
static bool wheel_hit(float x, float y) { return fabsf(x - C) < 90 && fabsf(y - WHEEL_Y) < 48; }
static void dial_press(float x, float y, bool d) { fig_rim_slider_press(&D.dial, x, y, d); D.wheelDown = d && D.nctl > 1 && wheel_hit(x, y); }
static void dial_tap(float x, float y)
{
    if (D.nctl > 1 && wheel_hit(x, y)) {
        fig_sfx(FIG_SFX_CLICK);
        D.dialMode = (D.dialMode + 1) % D.nctl;
        D.dialV = D.ctl[D.dialMode].value;
        D.dial.tone = TONE(D.dialMode);
        fig_spring_snap(&D.wheel, -1);                   // it turns from the mode it left
        fig_spring_to(&D.wheel, 0);
        return;
    }
    fig_rim_slider_tap(&D.dial, x, y);
}
static bool dial_drag(int p, int axis, float dx, float dy, float v) { return fig_rim_slider_drag(&D.dial, p, axis, dx, dy, v); }
static bool dial_claim(float x, float y) { return fig_rim_slider_hit(&D.dial, x, y); }
static const fig_screen_t DIAL = { .name = "controller dial", .app = &CONTROLLER_APP, .enter = dial_enter, .step = dial_step, .draw = dial_draw,
                                   .draw_moving = dial_moving, .moving_box = dial_box, .press = dial_press, .tap = dial_tap, .drag = dial_drag,
                                   .swipe_claim = dial_claim, .top_bar = bar_now };

// ----- the blind: the deck's parts (when it has two or more), the Mac (a choice with two or more), or Pair a Mac;
// then Settings (a submenu: Reload the deck, the last press). Nothing in it is a page of its own; pairing is the
// system's flow, run once the blind has folded -----

static char lastLine[48], macLine[64], macSub[48];
typedef enum { R_PAIR, R_PART, R_MACS, R_MAC } row_t;
static int rows_of(row_t *r)
{
    int n = 0;
    hosts_now();
    if (!nhosts) { r[n++] = R_PAIR; return n; }
    if (state() == S_DECK && D.nsec >= 2) for (int q = 0; q < D.nsec && q < 4; q++) r[n++] = R_PART;
    r[n++] = nhosts >= 2 ? R_MACS : R_MAC;
    return n;
}
static int blind_count(void) { row_t r[8]; return rows_of(r); }
static void blind_item(int i, fig_menu_item_t *o)
{
    row_t r[8];
    rows_of(r);
    const fig_link_host_t *s = host_shown();
    switch (r[i]) {
    case R_PAIR: o->kind = FIG_MENU_ACTION; o->icon = FIG_ICON_LAPTOP; o->label = "Pair a Mac"; o->sub = "Run the Controller host on your Mac first"; break;
    case R_PART: deck_item(i, o); break;                               // which part of the deck shows (a radio)
    case R_MACS:
        snprintf(macSub, sizeof macSub, "%s", s ? (s->computer[0] ? s->computer : s->name) : "");
        o->kind = FIG_MENU_SUBMENU; o->icon = FIG_ICON_LAPTOP; o->label = "Mac"; o->sub = macSub; o->submenu = &MACS; o->apart = i > 0; break;
    case R_MAC:
        if (s->granted && !s->reachable) { fig_link_status_t st; fig_link_status(&CONTROLLER_APP, s->id, &st); snprintf(macLine, sizeof macLine, "%.63s", st.title); }
        else snprintf(macLine, sizeof macLine, "%s", !s->granted ? "Not allowed" : "Connected");
        o->kind = FIG_MENU_INFO; o->icon = FIG_ICON_LAPTOP; o->label = s->computer[0] ? s->computer : s->name; o->sub = macLine; o->apart = i > 0; break;
    }
}
static void blind_pick(int i)
{
    row_t r[8];
    rows_of(r);
    if (r[i] == R_PAIR) fig_link_request_permission(&CONTROLLER_APP, permission_back, NULL);
    else if (r[i] == R_PART) deck_pick(i);
}

enum { SR_RELOAD, SR_SPEED, SR_N };
static int set_count(void) { return SR_N; }
static void set_item(int i, fig_menu_item_t *o)
{
    if (i == SR_RELOAD) {
        o->kind = FIG_MENU_ACTION; o->icon = FIG_ICON_REFRESH; o->label = "Reload the deck";
        o->sub = fig_link_reachable(&CONTROLLER_APP) ? NULL : "Your Mac isn't connected";
    } else {
        if (D.presses) snprintf(lastLine, sizeof lastLine, "Last press: %.0f ms there and back", D.lastMs);
        else snprintf(lastLine, sizeof lastLine, "No press yet");
        o->kind = FIG_MENU_INFO; o->icon = FIG_ICON_TIMER; o->label = "Speed"; o->sub = lastLine;
    }
}
static void set_pick(int i)
{
    if (i != SR_RELOAD) return;
    if (fig_link_reachable(&CONTROLLER_APP)) { D.have = false; D.ver++; ask_deck(); }
    else { fig_link_retry(&CONTROLLER_APP); D.ver++; }
}
static const fig_menu_t SETTINGS_M = { .app = &CONTROLLER_APP, .title = "Settings", .count = set_count,
                                       .item = set_item, .pick = set_pick, .version = deck_version };
static const fig_menu_t BLIND = { .app = &CONTROLLER_APP, .title = "Controller", .count = blind_count,
                                  .item = blind_item, .pick = blind_pick, .version = deck_version, .settings_menu = &SETTINGS_M };

// ----- the app -----

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// the console (to measure a press on a board without a finger): controller press ID; controller stats
static volatile int consolePress = -1;
static void cmd(const char *a, const char *rest)
{
    if (!Dp) return;
    char buf[64], w[12] = "", id[24] = "";
    snprintf(buf, sizeof buf, "%s %s", a ? a : "", rest ? rest : "");     // the board splits off the first word; the host doesn't
    sscanf(buf, "%11s %23s", w, id);
    if (!strcmp(w, "press")) {
        for (int k = 0; k < D.n; k++) if (!strcmp(D.a[k].id, id)) { consolePress = k; printf("@OK controller press %s\n", id); return; }
        printf("@ERR controller: no action %s on the deck\n", id);
    } else printf("@OK controller: %d presses, last %.1f ms, %s\n", D.presses, D.lastMs, state() == S_DECK ? "deck shown" : "no deck");
}
static void on_frame(float dt)
{
    (void)dt;
    if (Dp && consolePress >= 0) { int k = consolePress; consolePress = -1; if (fig_nav_top() == &MAIN) press(k, false); }
    fig_screen_keep_on(&CONTROLLER_APP, Dp && (fig_nav_top() == &MAIN || fig_nav_top() == &SOUND || fig_nav_top() == &DIAL) && state() == S_DECK);   // a remote: on while its deck shows (API 1.18)
}
static void on_start(void)
{
    Dp = heap_caps_calloc(1, sizeof *Dp, MALLOC_CAP_SPIRAM);
    if (!Dp) return;
    D.doneRow = -1;
    fig_link_register(&CONTROLLER_APP, &(fig_link_app_t){ .on_event = on_link, .version = 1 });
    fig_console_add("controller", cmd);
}

extern const fig_app_icon_t CONTROLLER_ICON;   // controller_icon.c (tools/gen-app-icons.py, design/round-shell/icons/controller.svg)
const fig_app_t CONTROLLER_APP = { .icon_image = &CONTROLLER_ICON,
    .id = "controller", .name = "Controller", .icon = FIG_ICON_PLAY, .seed = 0xFA674F,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open,
};
