// Settings › Wi-Fi (design/os/wifi-setup.md): the network now and the saved ones, a network's page (Join now, Forget),
// and Use your phone (the hotspot: two QR codes, one to join it and one to open its page). The console's `wifi`
// command. Everything here runs on the frame loop; the service is core/net.c, the hotspot core/portal.c.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fig_os.h"
#include "fig_dialog.h"
#include "esp_heap_caps.h"
#include "figos.h"
#include "fig_list.h"
#include "net.h"
#include "portal.h"
#include "third_party/qrcodegen/qrcodegen.h"
#include "widgets.h"

#define MAXR 16
extern const fig_screen_t FIG_SCREEN_WIFI, FIG_SCREEN_WIFI_NET, FIG_SCREEN_WIFI_PHONE;

// ----- rows: buttons, sub-headers, notes, cards and the QR code -----

enum { R_BUTTON, R_SUB, R_NOTE, R_CARD, R_QR, R_CRED };
typedef struct {
    fig_list_t L;
    int kind[MAXR], tag[MAXR];
    fig_button_t b[MAXR];
    char label[MAXR][160], sub[MAXR][200];
    const char *head;
    char headbuf[40];
    int n;
} rows_t;

static uint8_t *qr;                      // PSRAM: the hotspot's code (qrcodegen), or NULL
#define QR_VER 7
#define QR_BUF qrcodegen_BUFFER_LEN_FOR_VERSION(QR_VER)
#define QR_ROW 252                       // the code's row: its square and the space round it

static float card_title_h(const char *title)
{
    if (!title[0]) return 0;
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_SMALL, title, 414 - 2 * FIG_PAD_SCREEN, 2, FIG_TEXT_LEFT);
    return (t ? t->box_h : 30) + FIG_SPACE_XXS;
}
static float card_h(const char *title, const char *body)
{
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, body, 414 - 2 * FIG_PAD_SCREEN, 8, FIG_TEXT_LEFT);
    return FIG_PAD_SCREEN + card_title_h(title) + (t ? t->box_h : 30) + FIG_PAD_SCREEN;
}

/// The code: dark modules on a light square, a quiet zone of two modules; each row's run of dark modules one shape.
static void qr_draw(const fig_xf_t *f, float a, float w, float h)
{
    const fig_theme_t *th = fig_theme();
    if (!qr) return;
    int n = qrcodegen_getSize(qr);
    float side = 232, m = side / (n + 4), x0 = (w - side) / 2, y0 = (h - side) / 2;
    fig_rrect(f, x0, y0, side, side, 20, th->onSurface, a);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n;) {
            if (!qrcodegen_getModule(qr, x, y)) { x++; continue; }
            int e = x;
            while (e < n && qrcodegen_getModule(qr, e, y)) e++;
            fig_rrect(f, x0 + (x + 2) * m, y0 + (y + 2) * m, (e - x) * m + 0.5f, m + 0.5f, 0, fig_rgb(0, 0, 0), a);
            x = e;
        }
}

static void rows_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    rows_t *R = L->ctx;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f, a, R->head, w / 2, 32); return; }
    switch (R->kind[i]) {
    case R_SUB: fig_list_subheader(f, a, R->label[i], 28, 32); break;
    case R_NOTE:
        // (the width rows_layout measured it at: the row's w can be narrower near the glass's edge)
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->label[i], 340 - 2 * FIG_SPACE_L, 8, FIG_TEXT_CENTER), f, (w - 340) / 2 + FIG_SPACE_L, FIG_SPACE_XS, th->onSurfaceVariant, a);
        break;
    case R_CARD:
        fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);          // (tag 2: a failure, its title in error)
        if (R->label[i][0]) fig_layer(fig_text_layer(&FIG_TYPE_TITLE_SMALL, R->label[i], w - 2 * FIG_PAD_SCREEN, 2, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN, FIG_PAD_SCREEN,
                                      R->tag[i] == 2 ? th->error : th->onSurface, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, R->sub[i], w - 2 * FIG_PAD_SCREEN, 8, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN,
                  FIG_PAD_SCREEN + card_title_h(R->label[i]), th->onSurfaceVariant, a);
        break;
    case R_QR: qr_draw(f, a, w, h); break;
    case R_CRED: {                       // the hotspot's name and password: what's typed on the phone, large
        fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
        float y = FIG_PAD_SCREEN;
        fig_text(&FIG_TYPE_LABEL_MEDIUM, "Network", f, FIG_PAD_SCREEN, y, th->onSurfaceVariant, a);
        fig_layer(fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, R->label[i], w - 2 * FIG_PAD_SCREEN, 2, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN, y + 30, th->onSurface, a);
        y += 30 + 44 + FIG_SPACE_XS;
        fig_text(&FIG_TYPE_LABEL_MEDIUM, "Password", f, FIG_PAD_SCREEN, y, th->onSurfaceVariant, a);
        fig_text(&FIG_TYPE_TITLE_MEDIUM, R->sub[i], f, FIG_PAD_SCREEN, y + 30, th->primary, a);
        break;
    }
    default: fig_button_draw(f, a, &R->b[i], 0, 0, w, h, r, 1, pressed);
    }
}

static void rows_begin(rows_t *R, const char *head)
{
    R->n = 1; R->head = head; fig_list_footer_off(&R->L);
    memset(R->label, 0, sizeof R->label); memset(R->sub, 0, sizeof R->sub);   // (the hotspot's password goes with them)
}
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
        L->w[i] = k == R_NOTE ? 340 : k == R_QR ? 300 : FIG_ROW_W;
        L->r0[i] = k == R_SUB || k == R_NOTE || k == R_QR ? 0 : k == R_CARD ? FIG_RADIUS_M : FIG_RADIUS_L;
        if (k == R_SUB) L->h[i] = 80;
        else if (k == R_NOTE) { const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_SMALL, R->label[i], 340 - 2 * FIG_SPACE_L, 8, FIG_TEXT_CENTER); L->h[i] = (int16_t)((t ? t->box_h : 40) + FIG_SPACE_M); }
        else if (k == R_CARD) L->h[i] = (int16_t)card_h(R->label[i], R->sub[i]);
        else if (k == R_QR) L->h[i] = QR_ROW;
        else if (k == R_CRED) L->h[i] = (int16_t)(2 * FIG_PAD_SCREEN + 30 + 44 + FIG_SPACE_XS + 30 + 40);
        else { R->b[i].label = R->label[i]; R->b[i].sub = R->sub[i][0] ? R->sub[i] : NULL; L->h[i] = (int16_t)fig_button_height(&R->b[i], FIG_ROW_W); }
    }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
typedef struct { int anchor; float edge; bool up; } scroll_t;
static scroll_t scroll_of(fig_list_t *L) { return (scroll_t){ L->sl.anchor, L->sl.anchor_edge, L->sl.anchor_up }; }
static void scroll_to(fig_list_t *L, scroll_t s) { if (s.anchor < L->n) { L->sl.anchor = s.anchor; L->sl.anchor_edge = s.edge; L->sl.anchor_up = s.up; } }

static void wait_str(float s, char *out, size_t n)
{
    int k = (int)ceilf(s);
    if (k >= 60) snprintf(out, n, "next try in %d min", (k + 59) / 60);
    else snprintf(out, n, "next try in %d s", k);
}

/// The current network's state in words, for its row and its page.
static void state_words(const net_status_t *st, char *out, size_t n)
{
    char w[32];
    switch (st->state) {
    case NET_UP: snprintf(out, n, "Connected"); break;
    case NET_JOINING: snprintf(out, n, "Connecting"); break;
    case NET_WAITING: wait_str(st->retry_in, w, sizeof w); snprintf(out, n, "%s · %s", net_why_str(st->why), w); break;
    case NET_SETUP: snprintf(out, n, "Hotspot on"); break;
    default: snprintf(out, n, "No network saved");
    }
}
static int status_hash(const net_status_t *st)
{
    int h = st->state * 131 + st->slot * 17 + st->why * 7 + net_saved_count();
    if (st->state == NET_WAITING) h = h * 31 + (int)ceilf(st->retry_in >= 60 ? ceilf(st->retry_in / 60) * 1000 : st->retry_in);
    for (const char *s = st->ssid; *s; s++) h = h * 33 + *s;
    return h;
}

// ----- Settings › Wi-Fi -----

static rows_t *Wp;
static int wShown;
static int netShown;                     // the saved slot a network's page shows
enum { T_CURRENT = 1, T_PHONE = 2, T_SAVED = 100 };

static void wifi_fill(void)
{
    rows_t *R = Wp;
    net_status_t st;
    net_status(&st);
    rows_begin(R, "Wi-Fi");
    int i = add(R, R_BUTTON, T_CURRENT);
    bool up = st.state == NET_UP;
    R->b[i].icon = st.state == NET_NONE ? FIG_ICON_WIFI_OFF : FIG_ICON_WIFI;
    snprintf(R->label[i], sizeof R->label[i], "%s", st.state == NET_NONE ? "No network saved" : st.ssid[0] ? st.ssid : "Wi-Fi");
    if (st.state == NET_NONE) snprintf(R->sub[i], sizeof R->sub[i], "Add one below");
    else state_words(&st, R->sub[i], sizeof R->sub[i]);
    R->b[i].kind = up ? FIG_BTN_TONAL : FIG_BTN_CONTAINER;
    R->b[i].trailing = up ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE;
    R->b[i].sub_role = st.state == NET_WAITING ? 2 : 0;
    int n = net_saved_count(), others = 0;
    for (int k = 0; k < n; k++) if (k != st.slot) others++;
    if (others) {
        i = add(R, R_SUB, -1);
        snprintf(R->label[i], sizeof R->label[i], "Saved networks");
        for (int k = 0; k < n; k++) {
            if (k == st.slot) continue;
            char s[33];
            if (!net_saved_at(k, s, NULL)) continue;
            i = add(R, R_BUTTON, T_SAVED + k);
            R->b[i].icon = FIG_ICON_WIFI;
            snprintf(R->label[i], sizeof R->label[i], "%s", s);
            snprintf(R->sub[i], sizeof R->sub[i], "Saved");
        }
    }
    i = add(R, R_SUB, -1);
    snprintf(R->label[i], sizeof R->label[i], "Add a network");
    i = add(R, R_BUTTON, T_PHONE);
    R->b[i].icon = FIG_ICON_DEVICES;
    snprintf(R->label[i], sizeof R->label[i], "Use your phone");
    snprintf(R->sub[i], sizeof R->sub[i], "Scan a code, pick your network");
    i = add(R, R_NOTE, -1);
    snprintf(R->label[i], sizeof R->label[i], "Or connect this device to a computer by USB and run figos-board wifi there.");
    rows_layout(R);
    wShown = status_hash(&st);
}
static void wifi_enter(void) { if (!Wp) Wp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM); if (Wp) wifi_fill(); }
static void wifi_step(float dt)
{
    if (!Wp) return;
    net_status_t st;
    net_status(&st);
    if (status_hash(&st) != wShown) { scroll_t s = scroll_of(&Wp->L); wifi_fill(); scroll_to(&Wp->L, s); }
    fig_list_step(&Wp->L, dt);
}
static void wifi_draw(const fig_xf_t *f, float a) { if (Wp) fig_list_draw(&Wp->L, f, a); }
static void wifi_press(float x, float y, bool d) { if (Wp) fig_list_press(&Wp->L, x, y, d); }
static void wifi_tap(float x, float y)
{
    int i = Wp ? fig_list_hit(&Wp->L, x, y) : -1;
    if (i < 1 || Wp->kind[i] != R_BUTTON) return;
    int t = Wp->tag[i];
    if (t == T_PHONE) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_WIFI_PHONE, FIG_ENTER_PUSH); return; }
    net_status_t st;
    net_status(&st);
    int slot = t == T_CURRENT ? st.slot : t - T_SAVED;
    if (slot < 0) return;                // (nothing saved: a fact, not a page)
    fig_sfx(FIG_SFX_CLICK);
    netShown = slot;
    fig_nav_push(&FIG_SCREEN_WIFI_NET, FIG_ENTER_PUSH);
}
static bool wifi_drag(int p, int axis, float dx, float dy, float v) { return Wp ? fig_list_drag(&Wp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_WIFI = { .name = "wi-fi", .time = true, .enter = wifi_enter, .step = wifi_step, .draw = wifi_draw,
                                       .press = wifi_press, .tap = wifi_tap, .drag = wifi_drag };

// ----- a saved network's page -----

static rows_t *Np;
static char netSsid[33];
static int nShown;
static void ip_str(uint32_t ip, char *out, size_t n) { snprintf(out, n, "%u.%u.%u.%u", (unsigned)(ip & 0xff), (unsigned)(ip >> 8 & 0xff), (unsigned)(ip >> 16 & 0xff), (unsigned)(ip >> 24)); }

static void net_fill(void)
{
    rows_t *R = Np;
    net_status_t st;
    net_status(&st);
    snprintf(R->headbuf, sizeof R->headbuf, "%s", netSsid);
    rows_begin(R, R->headbuf);
    bool current = st.slot == netShown && st.state != NET_SETUP;
    int i = add(R, R_CARD, current && st.state == NET_WAITING ? 2 : 1);
    if (current && st.state == NET_UP) {
        uint32_t ip;
        char a[20];
        net_addr(&ip, NULL, NULL);
        ip_str(ip, a, sizeof a);
        snprintf(R->label[i], sizeof R->label[i], "Connected");
        snprintf(R->sub[i], sizeof R->sub[i], "Address %s\nSignal %d dBm", a, net_rssi());
    } else if (current && st.state == NET_WAITING) {
        char w[32];
        wait_str(st.retry_in, w, sizeof w);
        snprintf(R->label[i], sizeof R->label[i], "%s", net_why_str(st.why));
        w[0] = (char)(w[0] - 'a' + 'A');         // ("Next try in 30 s")
        snprintf(R->sub[i], sizeof R->sub[i], "%s%s.", st.why == NET_WHY_PASSWORD ? "The network refused the password. " :
                 st.why == NET_WHY_NOT_FOUND ? "The network isn't in range. " : "", w);
    } else if (current) {
        snprintf(R->label[i], sizeof R->label[i], "Connecting");
        snprintf(R->sub[i], sizeof R->sub[i], "Joining this network now.");
    } else {
        snprintf(R->label[i], sizeof R->label[i], "Saved");
        snprintf(R->sub[i], sizeof R->sub[i], "Joined when the networks above it in the list fail three times in a row.");
    }
    if (!current || st.state == NET_WAITING) {
        i = add(R, R_BUTTON, 1);
        R->b[i].icon = FIG_ICON_WIFI;
        snprintf(R->label[i], sizeof R->label[i], current ? "Try now" : "Join now");
    }
    fig_list_footer(&R->L, -1, "Forget", false);
    rows_layout(R);
    nShown = status_hash(&st);
}
static void netpage_enter(void)
{
    if (!Np) Np = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!net_saved_at(netShown, netSsid, NULL)) netSsid[0] = 0;
    if (Np) net_fill();
}
static void netpage_step(float dt)
{
    if (!Np) return;
    if (net_saved_find(netSsid) != netShown) {       // forgotten, or the list moved: find it, or leave
        int k = net_saved_find(netSsid);
        if (k < 0) { if (fig_nav_top() == &FIG_SCREEN_WIFI_NET) fig_nav_back(); return; }
        netShown = k;
    }
    net_status_t st;
    net_status(&st);
    if (status_hash(&st) != nShown) { scroll_t s = scroll_of(&Np->L); net_fill(); scroll_to(&Np->L, s); }
    fig_list_step(&Np->L, dt);
}
static void netpage_draw(const fig_xf_t *f, float a) { if (Np) fig_list_draw(&Np->L, f, a); }
static void netpage_press(float x, float y, bool d) { if (Np) fig_list_press(&Np->L, x, y, d); }
static void forget_yes(void *ctx)
{
    (void)ctx;
    int k = net_saved_find(netSsid);
    if (k < 0 || !net_forget(k)) return;
    fig_nav_back();
    fig_confirm_show(true, "Forgotten", NULL);
}
static void netpage_tap(float x, float y)
{
    int i = Np ? fig_list_hit(&Np->L, x, y) : -1;
    if (i == FIG_LIST_FOOTER) {
        fig_sfx(FIG_SFX_CLICK);
        char t[64];
        snprintf(t, sizeof t, "Forget %s?", netSsid);
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = t, .text = "The device leaves this network and won't join it again.", .on_confirm = forget_yes });
        return;
    }
    if (i < 1 || Np->kind[i] != R_BUTTON) return;
    fig_sfx(FIG_SFX_CLICK);
    net_status_t st;
    net_status(&st);
    if (st.slot == netShown) net_retry_now(); else net_join_saved(netShown);
}
static bool netpage_drag(int p, int axis, float dx, float dy, float v) { return Np ? fig_list_drag(&Np->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_WIFI_NET = { .name = "wi-fi network", .time = true, .enter = netpage_enter, .step = netpage_step,
                                           .draw = netpage_draw, .press = netpage_press, .tap = netpage_tap, .drag = netpage_drag };

// ----- Use your phone: the hotspot -----
//
// One screen, one thing on it at a time (no list, nothing to scroll): the loading indicator while the hotspot starts;
// code 1 (join the hotspot) in the middle of the glass while it waits for a phone; a beat of "Phone connected" once the
// phone has an address; code 2 (open the page) until a join starts; the loading indicator while it joins; a refusal
// says why; success is the OS's confirmation, then back to Wi-Fi. A swipe back stops the hotspot.

static int pShown = -1;
static bool wantStart;                   // entered: the hotspot starts (once one still stopping has stopped)
typedef enum { P_STARTING, P_QR, P_JOINED, P_PHONE, P_JOINING, P_REFUSED, P_NO_RAM, P_FAILED, P_STOPPED } pstate_t;
#define P_BEAT_S 1.5                     // "Phone connected" before the second code: the change shows
// its state and words, in PSRAM (made at first use; wiped, password and all, once the screen has left)
static struct {
    pstate_t pst;
    bool phoneSeen;                      // a phone joined since the screen opened (it leaving says so)
    double phoneAt;                      // when the phone now joined did (0: none on it)
    double okAt;                         // when the join from the page succeeded (0: not yet)
    bool refused;                        // the title is why a join failed (drawn in the error colour)
    int qrOf;                            // what the code holds now: P_QR (the network) or P_PHONE (the page); -1: nothing
    char title[64], body[160], ssid[33], pass[16];
} *Pt;

static void qr_text(const char *t)
{
    if (!qr) qr = heap_caps_calloc(2, QR_BUF, MALLOC_CAP_SPIRAM);
    if (!qr) return;
    if (!qrcodegen_encodeText(t, qr + QR_BUF, qr, qrcodegen_Ecc_MEDIUM, 1, QR_VER, qrcodegen_Mask_AUTO, true)) { heap_caps_free(qr); qr = NULL; }
}
/// The code a phone camera joins from: WIFI:T:WPA;S:<name>;P:<password>;; (\ ; , : " escaped)
static void qr_make(const char *ssid, const char *pass)
{
    char t[160];
    int n = snprintf(t, sizeof t, "WIFI:T:WPA;S:");
    for (const char *s = ssid; *s && n < (int)sizeof t - 40; s++) { if (strchr("\\;,:\"", *s)) t[n++] = '\\'; t[n++] = *s; }
    snprintf(t + n, sizeof t - n, ";P:%s;;", pass);
    qr_text(t);
    memset(t, 0, sizeof t);
}
static void qr_drop(void) { if (qr) { memset(qr, 0, 2 * QR_BUF); heap_caps_free(qr); qr = NULL; } }

static int phone_hash(const hs_info_t *h)
{
    char s[33];
    net_why_t why;
    net_try_t t = net_try_state(&why, s);
    bool beat = Pt->phoneAt && fig_now() - Pt->phoneAt < P_BEAT_S;
    return h->state * 1000 + h->stations * 100 + t * 10 + why + (wantStart ? 50000 : 0) + (beat ? 100000 : 0);
}
/// The state from the hotspot and the join, and its words.
static void phone_fill(void)
{
    if (!Pt) return;
    hs_info_t h;
    portal_info(&h);
    char s[33] = "";
    net_why_t why = 0;
    net_try_t t = net_try_state(&why, s);
    Pt->title[0] = Pt->body[0] = 0;
    Pt->refused = t == NET_TRY_FAILED;
    if (h.state == HS_NO_RAM) {
        Pt->pst = P_NO_RAM;
        snprintf(Pt->title, sizeof Pt->title, "Not enough memory");
        snprintf(Pt->body, sizeof Pt->body, "Use a computer: figos-board wifi.");
    } else if (h.state == HS_FAILED) {
        Pt->pst = P_FAILED;
        snprintf(Pt->title, sizeof Pt->title, "It didn't start");
        snprintf(Pt->body, sizeof Pt->body, "Go back and try again.");
    } else if (wantStart || h.state == HS_STARTING) {
        Pt->pst = P_STARTING;
        snprintf(Pt->title, sizeof Pt->title, "Getting ready");
    } else if (h.state != HS_ON || !h.pass[0]) {          // it stopped under the screen: the 10 minutes, or a join
        Pt->pst = P_STOPPED;
        snprintf(Pt->title, sizeof Pt->title, "The hotspot stopped");
        snprintf(Pt->body, sizeof Pt->body, "Go back and start again.");
    } else if (t == NET_TRY_RUNNING || t == NET_TRY_SAVING) {
        Pt->pst = P_JOINING;
        snprintf(Pt->title, sizeof Pt->title, "Joining %s", s);
        snprintf(Pt->body, sizeof Pt->body, "Your phone may drop off for a moment.");
    } else if (t == NET_TRY_FAILED && !h.stations) {      // refused, and the phone dropped off (the join moved the
        Pt->pst = P_QR;                                     // channel): code 1 again, with the reason
        Pt->phoneAt = 0;
        snprintf(Pt->title, sizeof Pt->title, "%s", net_why_str(why));
    } else if (t == NET_TRY_FAILED && Pt->phoneSeen) {     // refused, the phone on (again): code 2 with the reason, so
        Pt->pst = P_PHONE;                                  // the page is a scan away even if its sheet closed
        snprintf(Pt->title, sizeof Pt->title, "%s", net_why_str(why));
    } else if (t == NET_TRY_FAILED) {
        Pt->pst = P_REFUSED;
        snprintf(Pt->title, sizeof Pt->title, "%s", net_why_str(why));
        snprintf(Pt->body, sizeof Pt->body, "%s %s. Try again on your phone.", why == NET_WHY_PASSWORD ? "Refused by" :
                 why == NET_WHY_NOT_FOUND ? "Can't find" : "Couldn't join", s);
    } else if (h.stations) {
        // joined: a beat of "Phone connected" (the change must show), then the second code, which opens the page that
        // picks the network: a phone doesn't always open the sign-in page by itself (iOS decides, and says nothing)
        if (!Pt->phoneAt) Pt->phoneAt = fig_now();
        Pt->phoneSeen = true;
        if (fig_now() - Pt->phoneAt < P_BEAT_S) { Pt->pst = P_JOINED; snprintf(Pt->title, sizeof Pt->title, "Phone connected"); }
        else { Pt->pst = P_PHONE; snprintf(Pt->title, sizeof Pt->title, "Open setup"); }
    } else {
        Pt->pst = P_QR;
        Pt->phoneAt = 0;
        snprintf(Pt->title, sizeof Pt->title, Pt->phoneSeen ? "Your phone left. Scan again" : "Join %s", h.ssid);
    }
    snprintf(Pt->ssid, sizeof Pt->ssid, "%s", h.ssid);
    memset(Pt->pass, 0, sizeof Pt->pass);               // (all of the old one, not just its first byte)
    snprintf(Pt->pass, sizeof Pt->pass, "%s", h.pass);
    if (Pt->pst == P_QR || Pt->pst == P_PHONE) {
        if (Pt->qrOf != (int)Pt->pst || !qr) {
            if (Pt->pst == P_QR) qr_make(h.ssid, h.pass); else qr_text("http://192.168.4.1/");
            Pt->qrOf = Pt->pst;
        }
    } else { qr_drop(); Pt->qrOf = -1; }
    pShown = phone_hash(&h);
}
static void phone_enter(void)
{
    if (!Pt) Pt = heap_caps_calloc(1, sizeof *Pt, MALLOC_CAP_SPIRAM);
    wantStart = true;
    // a hotspot still up from before (left within its 5 s after a join, or still stopping): a new one, new password
    hs_info_t h;
    portal_info(&h);
    if (h.state == HS_ON || h.state == HS_STARTING) portal_stop();
    if (!Pt) return;                     // (no PSRAM left: the screen stays blank, and back works)
    Pt->okAt = 0;
    Pt->phoneSeen = false;
    Pt->phoneAt = 0;
    Pt->qrOf = -1;
    net_try_clear();
    phone_fill();
}
static void phone_step(float dt)
{
    (void)dt;
    if (!Pt) return;
    hs_info_t h;
    portal_info(&h);
    // one start, once the one before has gone; a failed start shows as HS_FAILED, never tried again every frame
    if (wantStart && !portal_busy()) { portal_start(); wantStart = false; portal_info(&h); pShown = -1; }
    net_try_t t = net_try_state(NULL, NULL);
    if (t == NET_TRY_OK && !Pt->okAt) { Pt->okAt = fig_now(); fig_sfx(FIG_SFX_SUCCESS); fig_confirm_show(true, "Connected", NULL); }
    if (Pt->okAt && fig_now() - Pt->okAt > 1.2 && fig_nav_top() == &FIG_SCREEN_WIFI_PHONE) { fig_nav_back(); return; }
    if (phone_hash(&h) != pShown) phone_fill();
}
static bool waiting(void) { return Pt && (Pt->pst == P_STARTING || Pt->pst == P_JOINED || Pt->pst == P_JOINING); }
#define P_LOAD_Y 196.0f                  // the loading shape's centre: a little above the middle, its words under it

/// Centred text, wrapped to w, its top at y: the height it took.
static float centred(const fig_text_style_t *st, const char *s, float w, int lines, float y, fig_color_t c, const fig_xf_t *f, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, w, lines, FIG_TEXT_CENTER);
    if (!l) return 0;
    fig_layer(l, f, FIG_REF_C - w / 2, y, c, a);
    return l->box_h;
}
/// The code: dark modules on a light square with a quiet zone of two modules, centred on the glass; each row's run
/// of dark modules one shape.
static void qr_centred(const fig_xf_t *f, float a, float side, float cy)
{
    const fig_theme_t *th = fig_theme();
    if (!qr) return;
    int n = qrcodegen_getSize(qr);
    float m = side / (n + 4), x0 = FIG_REF_C - side / 2, y0 = cy - side / 2;
    fig_rrect(f, x0, y0, side, side, FIG_RADIUS_S, th->onSurface, a);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n;) {
            if (!qrcodegen_getModule(qr, x, y)) { x++; continue; }
            int e = x;
            while (e < n && qrcodegen_getModule(qr, e, y)) e++;
            fig_rrect(f, x0 + (x + 2) * m, y0 + (y + 2) * m, (e - x) * m + 0.5f, m + 0.5f, 0, fig_rgb(0, 0, 0), a);
            x = e;
        }
}
static void phone_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!Pt) return;
    if (Pt->pst == P_QR) {
        centred(&FIG_TYPE_LABEL_SMALL, "1 of 2", 200, 1, 46, th->onSurfaceVariant, f, a);
        centred(&FIG_TYPE_LABEL_MEDIUM, Pt->title, 360, 1, 72, Pt->refused ? th->error : th->onSurface, f, a);
        qr_centred(f, a, 220, 226);
        // what to do with it, the password for joining by hand, and what to expect (it has no internet: a phone
        // says so, and that's right)
        centred(&FIG_TYPE_LABEL_MEDIUM, "Scan with your camera", 380, 1, 346, th->onSurfaceVariant, f, a);
        centred(&FIG_TYPE_LABEL_MEDIUM, Pt->pass, 300, 1, 374, th->onSurface, f, a);
        centred(&FIG_TYPE_LABEL_SMALL, "It has no internet", 290, 1, 404, th->onSurfaceVariant, f, a);
        return;
    }
    if (Pt->pst == P_PHONE) {                                // the second code: the page, and its address to type
        centred(&FIG_TYPE_LABEL_SMALL, "2 of 2", 200, 1, 46, th->onSurfaceVariant, f, a);
        centred(&FIG_TYPE_LABEL_MEDIUM, Pt->title, 360, 1, 72, Pt->refused ? th->error : th->onSurface, f, a);
        qr_centred(f, a, 220, 226);
        centred(&FIG_TYPE_LABEL_MEDIUM, "Pick your home Wi-Fi", 380, 1, 346, th->onSurfaceVariant, f, a);
        centred(&FIG_TYPE_LABEL_MEDIUM, "192.168.4.1", 300, 1, 374, th->onSurface, f, a);
        return;
    }
    if (waiting()) {                                     // the shape is the moving part; its words are still
        float y = P_LOAD_Y + FIG_LOADING_M / 2 + FIG_SPACE_L;
        y += centred(&FIG_TYPE_TITLE_MEDIUM, Pt->title, 320, 2, y, th->onSurface, f, a) + FIG_SPACE_XS;
        if (Pt->body[0]) centred(&FIG_TYPE_BODY_MEDIUM, Pt->body, 340, 3, y, th->onSurfaceVariant, f, a);
        return;
    }
    // a refusal or a failure: its sign in the error container, the reason, what to do
    fig_circle(f, FIG_REF_C, 128, 44, th->errorContainer, a);
    fig_icon(f, FIG_ICON_CLOSE, FIG_REF_C, 128, FIG_ICON_SIZE_L, th->onErrorContainer, a);
    float y = 128 + 44 + FIG_SPACE_M;
    y += centred(&FIG_TYPE_TITLE_MEDIUM, Pt->title, 320, 2, y, th->onSurface, f, a) + FIG_SPACE_XS;
    centred(&FIG_TYPE_BODY_MEDIUM, Pt->body, 340, 3, y, th->onSurfaceVariant, f, a);
}
static void phone_moving(const fig_xf_t *f, float a) { if (waiting()) fig_loading(f, a, FIG_REF_C, P_LOAD_Y, FIG_LOADING_M, false); }
static bool phone_box(int b[4]) { return waiting() && fig_loading_box(FIG_REF_C, P_LOAD_Y, FIG_LOADING_M, b); }
static const char *phone_edge(int *icon, bool *tonal)
{
    *icon = -1; *tonal = true;
    return Pt && (Pt->pst == P_FAILED || Pt->pst == P_NO_RAM || Pt->pst == P_STOPPED) ? "Back" : NULL;
}
static void phone_edge_tap(void) { portal_stop(); fig_nav_back(); }
const fig_screen_t FIG_SCREEN_WIFI_PHONE = { .name = "wi-fi from a phone", .enter = phone_enter, .step = phone_step,
                                             .draw = phone_draw, .draw_moving = phone_moving, .moving_box = phone_box,
                                             .edge_action = phone_edge, .edge_tap = phone_edge_tap };

// ----- the frame loop's part, and the console -----

static void cmd_wifi(const char *a, const char *b);
static volatile int want;                // a console request, done on the frame loop
static volatile int wantArg;
enum { W_NONE, W_OPEN, W_PHONE, W_STOP, W_FORGET, W_RETRY, W_JOIN };

/// The screen stays on while the hotspot's screen shows (its password is on it; the hotspot stops by itself).
bool fig__wifi_keep_on(void) { hs_info_t h; portal_info(&h); return (h.state == HS_ON || h.state == HS_STARTING) && fig_nav_showing(&FIG_SCREEN_WIFI_PHONE); }

/// The screen locks: the hotspot stops (its screen then says so, with Back). A join that already worked keeps it the
/// 5 s that let the phone's page say so.
void fig__wifi_lock(void)
{
    hs_info_t h;
    portal_info(&h);
    if ((h.state == HS_ON || h.state == HS_STARTING) && net_try_state(NULL, NULL) != NET_TRY_OK) portal_stop();
}

void fig__wifi_frame(void)
{
    static bool init;
    if (!init) { init = true; fig_console_add("wifi", cmd_wifi); }
    net_frame();
    portal_frame();
    hs_info_t h;
    portal_info(&h);
    // the hotspot runs only while its screen is there (back, the launcher: it stops; the screen off: fig__wifi_lock)
    // (joined: it stops by itself 5 s later, so the phone's page can say so: portal_frame)
    if ((h.state == HS_ON || h.state == HS_STARTING) && !fig_nav_on_stack(&FIG_SCREEN_WIFI_PHONE) && net_try_state(NULL, NULL) != NET_TRY_OK) portal_stop();
    if (h.state == HS_OFF && !fig_nav_on_stack(&FIG_SCREEN_WIFI_PHONE)) {      // (the code and the words hold the password)
        if (qr) qr_drop();
        if (Pt && (Pt->pass[0] || Pt->title[0])) memset(Pt, 0, sizeof *Pt);
    }
    static bool phoneNext;               // Wi-Fi pushed for `wifi phone`: the phone's screen over it once it shows
    if (phoneNext && fig_nav_top() == &FIG_SCREEN_WIFI && !fig_nav_moving()) { phoneNext = false; fig_nav_push(&FIG_SCREEN_WIFI_PHONE, FIG_ENTER_PUSH); }
    int w = want;
    if (!w) return;
    want = W_NONE;
    if (w == W_PHONE && fig_nav_on_stack(&FIG_SCREEN_WIFI_PHONE)) return;     // (already there: the hotspot goes on)
    if (w == W_OPEN || w == W_PHONE) {
        fig_dialogs_close_now();
        fig_nav_jump(NULL);
        fig_nav_push(&FIG_SCREEN_WIFI, FIG_ENTER_PUSH);
        phoneNext = w == W_PHONE;
    } else if (w == W_STOP) portal_stop();
    else if (w == W_FORGET) printf(net_forget(wantArg) ? "@OK wifi forget %d\n" : "@ERR wifi forget %d\n", wantArg);
    else if (w == W_RETRY) net_retry_now();
    else if (w == W_JOIN) net_join_saved(wantArg);
}

#ifdef HOST
extern void net_host_sim(const char *what);
#else
extern void portal_ram_print(void);
#endif
static void cmd_wifi(const char *a, const char *b)
{
    char buf[120];
    if (a && !b && strchr(a, ' ')) {                     // (the simulator hands the words as one: split the first off)
        snprintf(buf, sizeof buf, "%s", a);
        char *sp = strchr(buf, ' ');
        *sp = 0; a = buf; b = sp + 1;
    }
    if (a && !strcmp(a, "scan")) { net_scan_print(); return; }
    if (a && (!strcmp(a, "radio") || !strcmp(a, "bssid") || !strcmp(a, "txp"))) { net_radio_cmd(a, b); return; }
    if (!a || !strcmp(a, "status")) {
        net_status_t st;
        hs_info_t h;
        net_status(&st);
        portal_info(&h);
        static const char *const S[] = { "none", "joining", "up", "waiting", "setup" }, *const H[] = { "off", "starting", "on", "stopping", "no-ram", "failed" };
        printf("@OK wifi {\"state\": \"%s\", \"slot\": %d, \"saved\": %d, \"why\": %d, \"retry_in\": %.0f, \"fails\": %d, \"hotspot\": \"%s\", \"phones\": %d}\n",
               S[st.state], st.slot, net_saved_count(), st.why, st.retry_in, st.fails, H[h.state], h.stations);
        return;
    }
    if (!strcmp(a, "open")) want = W_OPEN;
    else if (!strcmp(a, "phone")) {
#ifndef HOST
        extern bool portal_force;
        portal_force = b && !strcmp(b, "force");
#endif
        want = W_PHONE;
    }
    else if (!strcmp(a, "stop")) want = W_STOP;
    else if (!strcmp(a, "retry")) want = W_RETRY;
    else if ((!strcmp(a, "forget") || !strcmp(a, "join")) && b) {
        int k = atoi(b);
        if (k < 0 || k >= net_saved_count()) { printf("@ERR wifi %s: no saved network %d\n", a, k); return; }
        wantArg = k; want = a[0] == 'f' ? W_FORGET : W_JOIN;
        if (want == W_FORGET) return;
    }
#ifndef HOST
    else if (!strcmp(a, "ram")) { portal_ram_print(); return; }
#else
    else if (!strcmp(a, "sim") && b) { net_host_sim(b); printf("@OK wifi sim\n"); return; }
#endif
    else { printf("@ERR wifi: status | open | phone | stop | retry | join N | forget N | ram\n"); return; }
    printf("@OK wifi %s\n", a);
}

