// figOS Link, the frame loop's side (link_int.h): the device's identity and paired host apps (in the secret store), the
// grants, the apps' API (fig_link.h), which sessions to hold, requests and their deadlines, and pairing's state for the
// system UI. Every call here runs on the frame loop; the network task (link_net.c) does sockets and cryptography.
// Durable messages and files (L2, link/SPEC.md §5.8) go through the queue (lk_queue.c) and the store on flash
// (lk_store.c): written here, on the frame loop, never while the mic records.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fig_os.h"
#include "cJSON.h"
#include "fig_link_int.h"
#include "console.h"
#include "fig_dialog.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "fig_link.h"
#include "pm.h"
#include "figos.h"
#include "link_int.h"
#include "logring.h"
#include "lk_crypto.h"
#include "net.h"
#include "secret.h"

static const char *TAG = "link";

#define MAX_APPS 8                       // apps registered for Link
#define MAX_OUT 8                        // requests in flight, all apps (4 per app)
#define MAX_IN 8                         // requests from hosts waiting for an app's reply
#define HOLD_IDLE_S 30                   // a session nobody needs closes after this (§3.4)
#define PAIR_WINDOW_S 120
#define PAIR_LOCK_S 60
#define PAIR_MAX_FAILS 3

typedef struct {
    bool used;
    lk_hostrec_t r;
    char fp[17];
    uint16_t gen;                        // bumps when the slot is reused, so old ids die
    // the session
    enum { H_IDLE, H_CONNECTING, H_UP } st;
    double retry_at, backoff, unneeded_since;
    double up_at;                        // when this session came up (a drop after a while up is retried at once)
    bool refused;                        // refused the handshake: not retried until the user opens its app again
    uint32_t next_frame;                 // our frame ids (requests)
    uint32_t sess;                       // which session this is since boot (an answer belongs to its own session)
    uint16_t appv[LK_MAX_HAPPS];         // this session: each of r.apps' message version, as the host said in HELLO (0: unknown)
    const fig_app_t *idx[LK_MAX_HAPPS + 1];   // this session's app table: index → app (1…)
    int nidx;
    uint8_t h8[LKS_HOST];                // its key's first 8 bytes of SHA-256: how the store names it
    bool durable;                        // this session: it named "durable"
    bool no_durable;                     // a session said it doesn't: queued messages don't hold one (until a restart)
    // what's wrong when it can't be reached (fig_link_status)
    int diag;                            // how the last connection failed (LK_DOWN_*; 0: none since it was last up)
    double diag_at;
    bool dialled;                        // a connection was tried since its app came to the front ("Connecting" is the first)
    double wake_until;                   // a wake attempt runs until then (Wake-on-LAN, DNS-SD, dials every 3 s)
    bool woke;                           // one was tried on its own since the app came to the front
    uint8_t turned;                      // TURNED_AWAY in a row (one can be the host's rate limit: two say it)
    struct {                             // "where" from its HELLO, kept in the secret store ("x0"…"x7")
        uint8_t mac[6];
        uint8_t login;                   // its app starts at login
        char app[32];                    // the app to open on the Mac ("Notes Host"; empty: unknown)
    } x;
} host_t;

typedef struct { const fig_app_t *app; fig_link_app_t cfg; bool was_front; } reg_t;
typedef struct { int id; const fig_app_t *app; int host; uint32_t sess; uint8_t idx; uint32_t fid; double deadline; fig_link_cb cb; void *ctx; } out_t;
typedef struct { uint32_t token; int host; uint8_t app; uint32_t fid; double deadline; const fig_app_t *owner; } in_t;

typedef struct {
    uint8_t priv[32], pub[32];
    char name[32], fp[17];
    bool have_id;                        // made (a first boot waits for Wi-Fi: the RNG's entropy)
    uint32_t epoch;                      // boot count: the high half of our message ids
    bool epoch_kept;                     // it reached flash (else durable TTLs go by UTC alone)
    uint32_t msgs;
    uint32_t ops;                        // requests sent: with the epoch, their operation ids
    bool deferred;                       // q_deliver: an app couldn't take a durable message now
    host_t hosts[LK_MAX_HOSTS];
    reg_t regs[MAX_APPS];
    int nregs;
    out_t out[MAX_OUT];
    in_t in[MAX_IN];
    int next_req;
    uint32_t next_token;
    // pairing
    lp_state_t pst;
    lk_pair_info_t pinfo;
    double pair_until, lock_until;
    int pair_fails;
    char pair_addr[24];
    char pair_why[96];
    bool pair_allowed;
    bool pgrant[LK_MAX_REQ_APPS];        // the switches the user turned on, kept with the host once both confirm
    // request_permission
    volatile int console_req;            // the console's (its own task): 1 pair, 2 devices, 3 + N forget N
    void (*perm_answer)(bool, void *);
    void *perm_ctx;
    const fig_app_t *perm_app;
    bool perm_open;
    // durable delivery (L2)
    lks_t *store;
    lkq_t *q;
    // sys/logs: an export approved on the device, for one host, for a while (never kept across a restart)
    uint8_t logs_h8[LKS_HOST];
    uint32_t logs_gen;                   // the host slot's generation it was given to (a forgotten host loses it)
    int logs_hi;
    double logs_until, logs_asked_at;
} link_t;

static link_t *L;                        // PSRAM

// ----- small helpers -----

static double now(void) { return fig_now(); }
static uint32_t wall(void) { time_t t = time(NULL); return t > 1700000000 ? (uint32_t)t : 0; }
static void *ps_alloc(size_t n) { return heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM); }
static void *ps_dup(const void *p, size_t n) { void *d = ps_alloc(n + 1); if (d) { memcpy(d, p, n); ((char *)d)[n] = 0; } return d; }

static reg_t *reg_of(const fig_app_t *app) { for (int i = 0; i < L->nregs; i++) if (L->regs[i].app == app) return &L->regs[i]; return NULL; }
const fig_app_t *link_app_by_id(const char *id) { for (int i = 0; L && i < L->nregs; i++) if (!strcmp(L->regs[i].app->id, id)) return L->regs[i].app; return NULL; }
const fig_app_t *link_installed_app(const char *id) { for (int i = 0; i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return fig_app_at(i); return NULL; }

static lk_happ_t *happ(host_t *h, const char *id) { for (int i = 0; i < h->r.napps; i++) if (!strcmp(h->r.apps[i].id, id)) return &h->r.apps[i]; return NULL; }
static bool granted(host_t *h, const fig_app_t *app) { lk_happ_t *a = happ(h, app->id); return a && a->granted; }
static uint32_t host_id(int i) { return (uint32_t)((L->hosts[i].gen << 8) | (i + 1)); }
static int host_of_id(uint32_t id) { int i = (int)(id & 0xff) - 1; return i >= 0 && i < LK_MAX_HOSTS && L->hosts[i].used && host_id(i) == id ? i : -1; }
static uint8_t idx_of(host_t *h, const fig_app_t *app) { for (int k = 1; k <= h->nidx; k++) if (h->idx[k] == app) return (uint8_t)k; return 0; }

static void set_h8(host_t *h) { uint8_t d[32]; lk_sha256((lk_part_t[]){ { h->r.pub, 32 } }, 1, d); memcpy(h->h8, d, LKS_HOST); }
static int host_of_h8(const uint8_t *h8) { for (int i = 0; i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && !memcmp(L->hosts[i].h8, h8, LKS_HOST)) return i; return -1; }

static void emit(const fig_app_t *app, fig_link_event_t *e)
{
    reg_t *r = reg_of(app);
    if (!r || !r->cfg.on_event) return;
    r->cfg.on_event(e, r->cfg.ctx);
}
static void emit_hosts(int hi, fig_link_ev_kind_t kind, bool reach)
{
    host_t *h = &L->hosts[hi];
    for (int k = 0; k < h->r.napps; k++) {
        const fig_app_t *app = link_app_by_id(h->r.apps[k].id);
        if (app && (kind == FIG_LINK_EV_GRANTS || h->r.apps[k].granted)) emit(app, &(fig_link_event_t){ .kind = kind, .reachable = reach, .host = host_id(hi) });
    }
}

// ----- the secret store: "id" the identity, "ep" the boot count, "h0"…"h7" the hosts, "plk" the pairing lockout -----

// false when the flash didn't take it (memory has the change already: a revoked grant or a forgotten host is refused
// now, even if a reboot would bring the old record back; the error log says so)
static bool save_host(int i)
{
    char k[4] = { 'h', (char)('0' + i), 0 };
    host_t *h = &L->hosts[i];
    bool ok = h->used ? secret_set(k, &h->r, offsetof(lk_hostrec_t, apps) + h->r.napps * sizeof(lk_happ_t))   // only its apps
                      : secret_erase(k);
    if (!ok) ESP_LOGE(TAG, "the secret store didn't keep host slot %d: a reboot may restore it", i);
    return ok;
}

static void save_where(int i)
{
    char k[4] = { 'x', (char)('0' + i), 0 };
    if (L->hosts[i].used) secret_set(k, &L->hosts[i].x, sizeof L->hosts[i].x); else secret_erase(k);
}

static void save_lock(void)
{
    uint32_t v[2] = { (uint32_t)L->pair_fails, L->lock_until > now() ? (uint32_t)(L->lock_until - now() + 1) : 0 };
    if (!secret_set("plk", v, sizeof v)) ESP_LOGE(TAG, "the secret store didn't keep the pairing lockout");
}

// The device's identity: made once, only with a true random source. The S3's RNG is one only while the radio runs
// (Espressif's RNG notes), so on the board a first boot waits for Wi-Fi before making it; until then Link has no
// identity and pairing says "No Wi-Fi".
static bool make_identity(void)
{
#ifdef HOST
    extern bool host_link_fake;
    if (host_link_fake) lk_sha256((lk_part_t[]){ { "figos scenario device", 21 } }, 1, L->priv);   // the same every run
    else lk_random(L->priv, 32);
#else
    if (!net_up()) return false;
    lk_random(L->priv, 32);
#endif
    if (!secret_set("id", L->priv, 32)) { ESP_LOGE(TAG, "couldn't store this device's identity"); lk_wipe(L->priv, 32); return false; }
    ESP_LOGI(TAG, "made this device's identity");
    return true;
}

static void identity_ready(void)
{
    lk_x25519_public(L->pub, L->priv);
    lk_fingerprint(L->pub, L->fp);
    // its name: the setting "name" (Settings › About; `set name …` from a computer), else figOS and 4 hex digits
    char n[sizeof L->name];
    if (settings_get("name", n, sizeof n)) snprintf(L->name, sizeof L->name, "%s", n);
    else snprintf(L->name, sizeof L->name, "figOS-%.4s", L->fp);
    L->have_id = true;
    link_net_start(L->priv);
}

static void load(void)
{
    if (secret_get("id", L->priv, 32) == 32 || make_identity()) identity_ready();
    else snprintf(L->name, sizeof L->name, "figOS");
    uint32_t ep = 0;
    secret_get("ep", &ep, sizeof ep);
    L->epoch = ++ep;
    L->epoch_kept = secret_set("ep", &ep, sizeof ep);
    if (!L->epoch_kept) ESP_LOGW(TAG, "couldn't keep the boot count: durable messages with a TTL go by the clock alone this boot");
    for (int i = 0; i < LK_MAX_HOSTS; i++) {
        char k[4] = { 'h', (char)('0' + i), 0 };
        host_t *h = &L->hosts[i];
        memset(&h->r, 0, sizeof h->r);
        int n = secret_get(k, &h->r, sizeof h->r);
        if (n < (int)offsetof(lk_hostrec_t, apps) || h->r.napps > LK_MAX_HAPPS || n != (int)(offsetof(lk_hostrec_t, apps) + h->r.napps * sizeof(lk_happ_t))) continue;
        h->r.name[LK_NAME_MAX] = h->r.computer[LK_NAME_MAX] = 0;
        h->used = true;
        lk_fingerprint(h->r.pub, h->fp);
        set_h8(h);
        char xk[4] = { 'x', (char)('0' + i), 0 };
        if (secret_get(xk, &h->x, sizeof h->x) != (int)sizeof h->x) memset(&h->x, 0, sizeof h->x);
        h->x.app[sizeof h->x.app - 1] = 0;
    }
    uint32_t lk[2];
    if (secret_get("plk", lk, sizeof lk) == sizeof lk) {      // a reboot doesn't reset the pairing lockout
        L->pair_fails = (int)lk[0];
        if (lk[1]) L->lock_until = now() + lk[1];
    }
}

// ----- registration and the apps' API -----

fig_err_t fig_link_register(const fig_app_t *app, const fig_link_app_t *cfg)
{
    if (!L || !app || !cfg) return FIG_ERR_ARG;
    reg_t *r = reg_of(app);
    if (!r) { if (L->nregs >= MAX_APPS) return FIG_ERR_FULL; r = &L->regs[L->nregs++]; }
    memset(r, 0, sizeof *r);
    r->app = app;
    r->cfg = *cfg;
    return FIG_OK;
}

fig_link_perm_t fig_link_permission(const fig_app_t *app, uint32_t host)
{
    if (!L) return FIG_LINK_ASK;
    bool serves = false;
    for (int i = 0; i < LK_MAX_HOSTS; i++) {
        host_t *h = &L->hosts[i];
        if (!h->used || (host && host_id(i) != host) || !happ(h, app->id)) continue;
        serves = true;
        if (granted(h, app)) return FIG_LINK_ALLOWED;
    }
    return serves ? FIG_LINK_DENIED : FIG_LINK_ASK;
}

extern const fig_screen_t FIG_SCREEN_LINK, FIG_SCREEN_LINK_PAIR;
void fig_link_request_permission(const fig_app_t *app, void (*answer)(bool, void *), void *ctx)
{
    if (!L) { if (answer) answer(false, ctx); return; }
    L->perm_answer = answer; L->perm_ctx = ctx; L->perm_app = app; L->perm_open = true;
    fig_nav_push(link_host_count() ? &FIG_SCREEN_LINK : &FIG_SCREEN_LINK_PAIR, FIG_ENTER_PUSH);
}

bool fig_link_reachable(const fig_app_t *app)
{
    for (int i = 0; L && i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && L->hosts[i].st == H_UP && granted(&L->hosts[i], app)) return true;
    return false;
}
bool fig_link_connecting(const fig_app_t *app)
{
    for (int i = 0; L && i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && L->hosts[i].st == H_CONNECTING && granted(&L->hosts[i], app)) return true;
    return false;
}

void fig_link_retry(const fig_app_t *app)
{
    for (int i = 0; L && i < LK_MAX_HOSTS; i++)
        if (L->hosts[i].used && granted(&L->hosts[i], app)) {
            host_t *h = &L->hosts[i];
            h->refused = false; h->backoff = 0; h->retry_at = 0;
            // a Mac found asleep: Retry tries to wake it (30 s of Wake-on-LAN, DNS-SD and dials every 3 s)
            if (h->diag == LK_DOWN_MAC_SILENT) h->wake_until = now() + 30;
        }
}

bool fig_link_has(const fig_app_t *app, const char *cap)
{
    size_t cl = cap ? strlen(cap) : 0;
    for (int i = 0; L && cl && i < LK_MAX_HOSTS; i++) {
        host_t *h = &L->hosts[i];
        lk_happ_t *a = h->used ? happ(h, app->id) : NULL;
        if (!a || !a->granted) continue;
        for (const char *c = a->caps; *c;) {
            const char *e = strchr(c, ',');
            size_t n = e ? (size_t)(e - c) : strlen(c);
            if (n == cl && !memcmp(c, cap, n)) return true;
            c += n + (e ? 1 : 0);
        }
    }
    return false;
}

int fig_link_hosts(const fig_app_t *app, fig_link_host_t *out, int max)
{
    int n = 0;
    for (int i = 0; L && i < LK_MAX_HOSTS && n < max; i++) {
        host_t *h = &L->hosts[i];
        if (!h->used || !happ(h, app->id)) continue;
        fig_link_host_t *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->id = host_id(i);
        snprintf(o->name, sizeof o->name, "%s", h->r.name);
        snprintf(o->computer, sizeof o->computer, "%s", h->r.computer);
        o->granted = granted(h, app);
        o->reachable = h->st == H_UP && o->granted;
        o->connecting = h->st == H_CONNECTING && o->granted;
        o->app_version = o->reachable ? h->appv[happ(h, app->id) - h->r.apps] : 0;
    }
    return n;
}

// ----- what's wrong, in words (fig_link_status, API 1.16) -----

/// "Sam's MacBook Pro" → "MacBook Pro" (the Mac's own name is what people recognise; the owner's takes the room)
static void computer_short(const char *computer, char *out, size_t n)
{
    const char *c = computer && computer[0] ? computer : "your Mac";
    const char *q = strstr(c, "'s "), *q2 = strstr(c, "\xE2\x80\x99s ");
    if (q2 && (!q || q2 < q)) c = q2 + 5; else if (q) c = q + 3;
    snprintf(out, n, "%s", c);
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"     // (the words are cut to their buffers on purpose)
fig_link_state_t fig_link_status(const fig_app_t *app, uint32_t host, fig_link_status_t *o)
{
    fig_link_status_t st = { 0 };
    int hi = -1;
    if (L && app) {
        // the host app named, else the one connected, else the most telling granted one (a fresh failure first)
        for (int i = 0; i < LK_MAX_HOSTS; i++) {
            host_t *h = &L->hosts[i];
            if (!h->used || !happ(h, app->id) || (host && host_id(i) != host)) continue;
            if (hi < 0) { hi = i; continue; }
            host_t *b = &L->hosts[hi];
            int score = granted(h, app) * 4 + (h->st == H_UP) * 2 + (h->st != H_UP && h->diag != 0);
            int bscore = granted(b, app) * 4 + (b->st == H_UP) * 2 + (b->st != H_UP && b->diag != 0);
            if (score > bscore) hi = i;
        }
    }
    const char *an = app && app->name ? app->name : "this app";
    if (hi < 0) {
        st.state = FIG_LINK_ST_NO_HOST;
        snprintf(st.title, sizeof st.title, "Pair your Mac");
        snprintf(st.body, sizeof st.body, "Run %s's host on your Mac, then pair it.", an);
        st.action = "Pair";
        if (o) *o = st;
        return st.state;
    }
    host_t *h = &L->hosts[hi];
    st.host = host_id(hi);
    snprintf(st.host_name, sizeof st.host_name, "%s", h->r.name);
    computer_short(h->r.computer, st.computer_name, sizeof st.computer_name);
    snprintf(st.app_name, sizeof st.app_name, "%s", h->x.app);
    st.login = h->x.login;
    st.retrying = h->st == H_CONNECTING;
    bool waking = now() < h->wake_until;
    const char *mac = st.computer_name, *who = st.app_name[0] ? st.app_name : st.host_name;
    double age = now() - h->diag_at;
    int d = h->st == H_UP ? 0 : h->diag;
    // a session that just dropped is being dialled again at once: "Connecting", not an error, for its first seconds;
    // an old diagnosis isn't shown when the app comes back to the front later (it's found out again)
    if ((d == LK_DOWN_TIMEOUT || d == LK_DOWN_CLOSED || d == LK_DOWN_PROTOCOL) && age < 4) d = 0;
    if (d && !h->dialled && age > 600) d = 0;
    if (!granted(h, app)) st.state = FIG_LINK_ST_DENIED;
    else if (!net_up()) st.state = FIG_LINK_ST_NO_WIFI;
    else if (h->st == H_UP) st.state = FIG_LINK_ST_CONNECTED;
    else if (!d) st.state = FIG_LINK_ST_CONNECTING;
    else switch (d) {
        case LK_DOWN_NO_WIFI: case LK_DOWN_WIFI_DEAD: st.state = FIG_LINK_ST_NO_WIFI; break;
        case LK_DOWN_NO_LISTENER: st.state = FIG_LINK_ST_APP_NOT_RUNNING; break;
        case LK_DOWN_MAC_SILENT: st.state = FIG_LINK_ST_ASLEEP; break;
        case LK_DOWN_OTHER_NET: st.state = FIG_LINK_ST_OTHER_WIFI; break;
        case LK_DOWN_REFUSED: case LK_DOWN_VERSION: st.state = FIG_LINK_ST_REFUSED; break;
        case LK_DOWN_TURNED_AWAY: st.state = h->turned >= 2 ? FIG_LINK_ST_REFUSED : FIG_LINK_ST_CONNECTING; break;
        default: st.state = FIG_LINK_ST_NOT_ANSWERING; break;   // it answered, then stopped (a hung host, a dead link)
    }
    char ssid[33] = "";                  // (read only when it's said: settings are in flash)
    if (st.state == FIG_LINK_ST_NO_WIFI || st.state == FIG_LINK_ST_OTHER_WIFI) settings_get("ssid", ssid, sizeof ssid);
    switch (st.state) {
    case FIG_LINK_ST_DENIED:
        snprintf(st.title, sizeof st.title, "Not allowed yet");
        snprintf(st.body, sizeof st.body, "Let %s reach %s in Connected devices.", st.host_name, an);
        st.action = "Allow";
        break;
    case FIG_LINK_ST_CONNECTED:
        snprintf(st.title, sizeof st.title, "Connected");
        snprintf(st.body, sizeof st.body, "%s on %s", who, mac);
        break;
    case FIG_LINK_ST_CONNECTING:
        snprintf(st.title, sizeof st.title, "Connecting");
        snprintf(st.body, sizeof st.body, "%s", mac);
        break;
    case FIG_LINK_ST_NO_WIFI:
        if (net_up()) {
            snprintf(st.title, sizeof st.title, "Wi-Fi isn't working here");
            snprintf(st.body, sizeof st.body, "Joined to %s, but nothing answers. Joining again.", ssid[0] ? ssid : "Wi-Fi");
        } else {
            snprintf(st.title, sizeof st.title, "This device isn't on Wi-Fi");
            snprintf(st.body, sizeof st.body, "%s", ssid[0] ? "Joining again. If it doesn't, check Settings \xE2\x80\xBA Wi-Fi." : "Set up Wi-Fi in Settings.");
        }
        st.action = "Retry";
        break;
    case FIG_LINK_ST_APP_NOT_RUNNING:
        snprintf(st.title, sizeof st.title, "%s isn't running on %s", who, mac);
        if (st.app_name[0])
            snprintf(st.body, sizeof st.body, "%s", st.login ? "Open it on your Mac." : "Open it, and turn on Start at Login in its menu.");
        else snprintf(st.body, sizeof st.body, "Start %s on your Mac.", st.host_name);
        st.action = "Retry";
        break;
    case FIG_LINK_ST_ASLEEP:
        st.waking = waking;
        // (it doesn't answer and the router does: asleep, most likely; a firewall that drops everything looks the same)
        snprintf(st.title, sizeof st.title, "%s may be asleep", mac);
        snprintf(st.body, sizeof st.body, "%s", st.waking ? "Trying to wake it\xE2\x80\xA6" : "Wake it (a key, or open the lid), then tap Wake.");
        st.action = st.waking ? NULL : "Wake";
        break;
    case FIG_LINK_ST_OTHER_WIFI:
        snprintf(st.title, sizeof st.title, "Not on the same Wi-Fi as %s", mac);
        snprintf(st.here, sizeof st.here, "%s", ssid);
        snprintf(st.body, sizeof st.body, "This device is on %s. Join the Mac's Wi-Fi, or move the Mac to this one.", ssid[0] ? ssid : "another Wi-Fi");
        st.action = "Retry";
        break;
    case FIG_LINK_ST_REFUSED:
        snprintf(st.title, sizeof st.title, "%s didn't let this device in", who);
        snprintf(st.body, sizeof st.body, "%s", d == LK_DOWN_VERSION ? "It needs updating on your Mac."
                 : "If this device was forgotten on the Mac, pair again in Connected devices.");
        st.action = d == LK_DOWN_VERSION ? NULL : "Retry";
        break;
    default:
        snprintf(st.title, sizeof st.title, "%s stopped answering", mac);
        snprintf(st.body, sizeof st.body, "%s may be busy, or the Wi-Fi is weak here.", who);
        st.action = "Retry";
        break;
    }
    // (an older caller's smaller struct gets what fits: structs only grow at their end)
    if (o) *o = st;
    return st.state;
}
#pragma GCC diagnostic pop

// the host for a send or request: the one named, else the only granted connected one
static int pick_host(const fig_app_t *app, uint32_t host, fig_err_t *err)
{
    if (host) {
        int i = host_of_id(host);
        if (i < 0 || !happ(&L->hosts[i], app->id)) { *err = FIG_ERR_NO_HOST; return -1; }
        if (!granted(&L->hosts[i], app)) { *err = FIG_ERR_DENIED; return -1; }
        if (L->hosts[i].st != H_UP) { *err = FIG_ERR_OFFLINE; return -1; }
        return i;
    }
    int found = -1, n = 0;
    for (int i = 0; i < LK_MAX_HOSTS; i++)
        if (L->hosts[i].used && L->hosts[i].st == H_UP && granted(&L->hosts[i], app)) { if (found < 0) found = i; n++; }
    if (n > 1) { *err = FIG_ERR_BUSY; return -1; }
    if (found < 0) {
        fig_link_perm_t p = fig_link_permission(app, 0);
        *err = p == FIG_LINK_ASK ? FIG_ERR_NO_HOST : p == FIG_LINK_DENIED ? FIG_ERR_DENIED : FIG_ERR_OFFLINE;
    }
    return found;
}

// the host for a durable send: the one named, else the only granted one serving the app (connected or not)
static int pick_durable(const fig_app_t *app, uint32_t host, fig_err_t *err)
{
    if (host) {
        int i = host_of_id(host);
        if (i < 0 || !happ(&L->hosts[i], app->id)) { *err = FIG_ERR_NO_HOST; return -1; }
        if (!granted(&L->hosts[i], app)) { *err = FIG_ERR_DENIED; return -1; }
        return i;
    }
    int found = -1, n = 0;
    for (int i = 0; i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && granted(&L->hosts[i], app)) { if (found < 0) found = i; n++; }
    if (n > 1) { *err = FIG_ERR_BUSY; return -1; }
    if (found < 0) *err = fig_link_permission(app, 0) == FIG_LINK_ASK ? FIG_ERR_NO_HOST : FIG_ERR_DENIED;
    return found;
}

static uint32_t quota_of(const fig_app_t *app)
{
    reg_t *r = reg_of(app);
    uint32_t q = r && r->cfg.outbox_bytes ? r->cfg.outbox_bytes : 64 * 1024;
    return q > 1024 * 1024 ? 1024 * 1024 : q;
}

static int durable_err(int code)
{
    switch (code) {
    case LK_E_OK: return FIG_OK; case LK_E_FULL: return FIG_ERR_FULL; case LK_E_TOO_BIG: return FIG_ERR_TOO_BIG;
    default: return FIG_ERR_ARG;
    }
}

static fig_err_t durable_send(const fig_app_t *app, const char *path, const void *meta, int mlen, const void *body, int len,
                              const fig_link_send_t *opt, uint64_t *msg_id, bool file)
{
    if (!L->q) return FIG_ERR_UNSUPPORTED;
    fig_err_t err = FIG_OK;
    int hi = pick_durable(app, opt->host, &err);
    if (hi < 0) return err;
    int r = file ? lkq_send_file(L->q, app->id, L->hosts[hi].h8, opt->ttl_s, path, meta, mlen, body, len, quota_of(app), msg_id)
                 : lkq_send(L->q, app->id, L->hosts[hi].h8, opt->flags & FIG_LINK_LATEST ? LK_KIND_LATEST : LK_KIND_QUEUE, opt->ttl_s, path, body, len,
                            quota_of(app), msg_id);
    if (r == LK_E_OK) { L->hosts[hi].retry_at = 0; L->hosts[hi].backoff = 0; }   // something to deliver: try now
    return durable_err(r);
}

fig_err_t fig_link_send_file(const fig_app_t *app, const char *path, const void *meta, int meta_len, const void *data, int len,
                             const fig_link_send_t *opt, uint64_t *msg_id)
{
    if (!L || !app || !reg_of(app) || !lk_path_ok(path) || !opt || !(opt->flags & FIG_LINK_QUEUE) || (opt->flags & FIG_LINK_LATEST)) return FIG_ERR_ARG;
    if (len > FIG_LINK_FILE_MAX || meta_len > LK_META_MAX) return FIG_ERR_TOO_BIG;
    return durable_send(app, path, meta, meta_len, data, len, opt, msg_id, true);
}
bool fig_link_pending(const fig_app_t *app, uint64_t id) { return L && L->q && app && lkq_pending(L->q, app->id, id); }
int fig_link_outbox(const fig_app_t *app, uint64_t *ids, int max) { return L && L->q && app ? lkq_list(L->q, app->id, ids, max) : 0; }
bool fig_link_unsend(const fig_app_t *app, uint64_t id) { return L && L->q && app && lkq_cancel(L->q, app->id, id); }

static bool send_frame(int hi, uint8_t type, uint8_t flags, uint8_t app, uint32_t id, uint16_t ref, const uint8_t *pl, int len)
{
    uint8_t *b = ps_alloc(LK_FRAME_HDR + (size_t)len);
    if (!b) return false;
    lk_frame_t f = { .type = type, .flags = flags, .app = app, .id = id, .ref = ref, .payload = pl, .len = (uint16_t)len };
    int n = lk_frame_encode(&f, b, LK_FRAME_HDR + (size_t)len);
    if (n < 0) { heap_caps_free(b); return false; }
    link_net_cmd(&(link_cmd_t){ .kind = NC_FRAME, .slot = hi, .data = b, .len = n });
    return true;
}

fig_err_t fig_link_send(const fig_app_t *app, const char *path, const void *body, int len, const fig_link_send_t *opt, uint64_t *msg_id)
{
    if (!L || !app || !lk_path_ok(path) || len < 0 || (len && !body)) return FIG_ERR_ARG;
    if (!reg_of(app)) return FIG_ERR_ARG;
    if (opt && opt->flags != FIG_LINK_NOW) {
        if ((opt->flags != FIG_LINK_QUEUE && opt->flags != FIG_LINK_LATEST)) return FIG_ERR_ARG;
        if (len > FIG_LINK_QUEUE_BODY_MAX) return FIG_ERR_TOO_BIG;
        return durable_send(app, path, NULL, 0, body, len, opt, msg_id, false);
    }
    if (len > FIG_LINK_BODY_MAX) return FIG_ERR_TOO_BIG;
    fig_err_t err = FIG_OK;
    int hi = pick_host(app, opt ? opt->host : 0, &err);
    if (hi < 0) return err;
    host_t *h = &L->hosts[hi];
    if (link_net_room() <= 0) return FIG_ERR_BUSY;        // the transport is backed up (TCP is slow to take it): try next frame
    uint8_t *pl = ps_alloc(LK_PAYLOAD_MAX);
    if (!pl) return FIG_ERR_FULL;
    uint32_t lo = ++L->msgs;
    int n = lk_msg_encode(L->epoch, path, body, (size_t)len, pl, LK_PAYLOAD_MAX);
    bool ok = n > 0 && send_frame(hi, LK_MSG, 0, idx_of(h, app), lo, 0, pl, n);
    heap_caps_free(pl);
    if (!ok) return n > 0 ? FIG_ERR_FULL : FIG_ERR_TOO_BIG;
    if (msg_id) *msg_id = (uint64_t)L->epoch << 32 | lo;
    h->unneeded_since = now();
    return FIG_OK;
}

int fig_link_request(const fig_app_t *app, const char *path, const void *body, int len, const fig_link_req_t *opt, fig_link_cb cb, void *ctx)
{
    if (!L || !app || !reg_of(app) || !lk_path_ok(path) || len < 0 || (len && !body)) return FIG_ERR_ARG;
    if (len > FIG_LINK_BODY_MAX) return FIG_ERR_TOO_BIG;
    int timeout_ms = opt && opt->timeout_ms ? opt->timeout_ms : 5000;
    if (timeout_ms < 1 || timeout_ms > FIG_LINK_TIMEOUT_MAX) return FIG_ERR_ARG;
    int mine = 0, slot = -1;
    for (int i = 0; i < MAX_OUT; i++) { if (L->out[i].id) { if (L->out[i].app == app) mine++; } else if (slot < 0) slot = i; }
    if (mine >= 4 || slot < 0) return FIG_ERR_BUSY;
    fig_err_t err = FIG_OK;
    int hi = pick_host(app, opt ? opt->host : 0, &err);
    if (hi < 0) return err;
    host_t *h = &L->hosts[hi];
    uint8_t *pl = ps_alloc(LK_PAYLOAD_MAX);
    if (!pl) return FIG_ERR_NO_MEM;
    uint32_t fid = ++h->next_frame ? h->next_frame : ++h->next_frame;
    uint64_t op = opt && opt->op_id ? opt->op_id : (uint64_t)L->epoch << 32 | ++L->ops;
    int n = lk_req_encode((uint32_t)timeout_ms, op, path, body, (size_t)len, pl, LK_PAYLOAD_MAX);
    bool ok = n > 0 && send_frame(hi, LK_REQ, 0, idx_of(h, app), fid, 0, pl, n);
    heap_caps_free(pl);
    if (!ok) return n > 0 ? FIG_ERR_FULL : FIG_ERR_TOO_BIG;
    if (++L->next_req <= 0) L->next_req = 1;
    L->out[slot] = (out_t){ .id = L->next_req, .app = app, .host = hi, .sess = h->sess, .idx = idx_of(h, app), .fid = fid,
                            .deadline = now() + timeout_ms / 1000.0, .cb = cb, .ctx = ctx };
    h->unneeded_since = now();
    return L->next_req;
}

void fig_link_cancel(int id)
{
    for (int i = 0; L && id > 0 && i < MAX_OUT; i++) if (L->out[i].id == id) L->out[i].cb = NULL;   // kept until its deadline
}

static int err_to_wire(int s)
{
    switch (s) {
    case FIG_OK: return LK_E_OK; case FIG_ERR_DENIED: return LK_E_DENIED; case FIG_ERR_OFFLINE: return LK_E_OFFLINE;
    case FIG_ERR_NO_HOST: return LK_E_NO_HOST; case FIG_ERR_TIMEOUT: return LK_E_TIMEOUT; case FIG_ERR_FULL: return LK_E_FULL;
    case FIG_ERR_TOO_BIG: return LK_E_TOO_BIG; case FIG_ERR_BUSY: return LK_E_BUSY; case FIG_ERR_EXPIRED: return LK_E_EXPIRED;
    default: return LK_E_REMOTE;
    }
}
static int wire_to_err(int w)
{
    switch (w) {
    case LK_E_OK: return FIG_OK; case LK_E_DENIED: return FIG_ERR_DENIED; case LK_E_OFFLINE: return FIG_ERR_OFFLINE;
    case LK_E_NO_HOST: case LK_E_UNKNOWN_APP: return FIG_ERR_NO_HOST; case LK_E_TIMEOUT: return FIG_ERR_TIMEOUT;
    case LK_E_FULL: return FIG_ERR_FULL; case LK_E_TOO_BIG: return FIG_ERR_TOO_BIG; case LK_E_BUSY: return FIG_ERR_BUSY;
    case LK_E_EXPIRED: return FIG_ERR_EXPIRED; case LK_E_UNKNOWN_PATH: return FIG_ERR_ARG;
    default: return FIG_ERR_REMOTE;
    }
}

fig_err_t fig_link_reply(const fig_app_t *app, uint32_t request, int status, const void *body, int len)
{
    if (!L || !request || len < 0 || len > FIG_LINK_BODY_MAX) return len > FIG_LINK_BODY_MAX ? FIG_ERR_TOO_BIG : FIG_ERR_ARG;
    for (int i = 0; i < MAX_IN; i++) {
        in_t *q = &L->in[i];
        if (q->token != request || q->owner != app) continue;
        q->token = 0;
        if (now() > q->deadline || L->hosts[q->host].st != H_UP) return FIG_ERR_EXPIRED;
        return send_frame(q->host, LK_RSP, 0, q->app, q->fid, (uint16_t)err_to_wire(status), body, len) ? FIG_OK : FIG_ERR_FULL;
    }
    return FIG_ERR_EXPIRED;
}

bool fig_link_request_live(const fig_app_t *app, uint32_t request)
{
    for (int i = 0; L && request && i < MAX_IN; i++) {
        in_t *q = &L->in[i];
        if (q->token == request && q->owner == app) return now() <= q->deadline && L->hosts[q->host].st == H_UP;
    }
    return false;
}

cJSON *fig_link_json(const fig_link_msg_t *m) { return m && m->body && m->len > 0 ? cJSON_ParseWithLength(m->body, (size_t)m->len) : NULL; }

// ----- sessions: which to hold (§3.4) -----

static bool wanted(int hi);
static void host_down(int hi, int reason)
{
    host_t *h = &L->hosts[hi];
    bool was = h->st == H_UP;
    bool w = was && wanted(hi);          // (before its requests end below: one in flight is work waiting)
    h->st = H_IDLE;
    h->nidx = 0;
    if (L->q && h->durable) lkq_down(L->q, h->h8);
    h->durable = false;
    if (reason == LK_DOWN_REFUSED || reason == LK_DOWN_VERSION) h->refused = true;
    if (reason != LK_DOWN_CLOSED || was) { h->diag = reason == LK_DOWN_CLOSED ? 0 : reason; h->diag_at = now(); }
    h->turned = reason == LK_DOWN_TURNED_AWAY ? (uint8_t)(h->turned < 9 ? h->turned + 1 : 9) : 0;
    h->backoff = h->backoff ? h->backoff * 2 : 1;
    // a Mac that's asleep: tried again at most every 5 minutes; with notes waiting for it, every minute; while one of its
    // apps is in front, every 5 s (the user is looking: the host app may be opened, the Mac woken, any moment), every
    // 3 s while a wake is tried
    double cap = L->q && !h->no_durable && lkq_wants(L->q, h->h8) ? 60 : 300;
    const fig_app_t *fg = fig_locked() ? NULL : fig_app_foreground();
    // (a host that turned it away may be rate-limiting handshakes, 10 a minute: not more often than every 10 s)
    if (fg && reg_of(fg) && granted(h, fg)) cap = reason == LK_DOWN_TURNED_AWAY ? 10 : now() < h->wake_until ? 3 : 5;
    if (h->backoff > cap) h->backoff = cap;
    h->retry_at = now() + h->backoff * (0.75 + (esp_random() % 500) / 1000.0);
    // a session that was up a while dropped with work waiting (the app in front, durable messages, a request): dialled
    // again at once (the cached address, 3.2 s to connect), its backoff starting over; one that drops again within 5 s
    // of coming up backs off as before, so a host that closes every session isn't hammered
    if (w && !h->refused && now() - h->up_at > 5) { h->backoff = 0; h->retry_at = 0; }
    // its requests end now: outcome unknown (the host may have acted)
    for (int i = 0; i < MAX_OUT; i++) {
        out_t *o = &L->out[i];
        if (!o->id || o->host != hi) continue;
        fig_link_cb cb = o->cb; void *ctx = o->ctx;
        o->id = 0;
        if (cb) cb(FIG_ERR_TIMEOUT, NULL, ctx);
    }
    for (int i = 0; i < MAX_IN; i++) if (L->in[i].token && L->in[i].host == hi) L->in[i].token = 0;
    if (was) emit_hosts(hi, FIG_LINK_EV_REACH, false);
}

// the device's HELLO for host hi: the apps it may reach, numbered (§5.3)
static char *hello_for(int hi, int *len)
{
    host_t *h = &L->hosts[hi];
    cJSON *j = cJSON_CreateObject(), *apps = cJSON_CreateArray();
    cJSON *v = cJSON_CreateArray();
    cJSON_AddItemToArray(v, cJSON_CreateNumber(LK_VERSION_MAJOR)); cJSON_AddItemToArray(v, cJSON_CreateNumber(LK_VERSION_MINOR));
    cJSON_AddItemToObject(j, "link", v);
    cJSON_AddStringToObject(j, "device", L->name);
    cJSON_AddStringToObject(j, "os", "figOS");
    h->nidx = 0;
    for (int k = 0; k < h->r.napps; k++) {
        const fig_app_t *app = link_app_by_id(h->r.apps[k].id);
        if (!app || !h->r.apps[k].granted) continue;
        h->idx[++h->nidx] = app;
        cJSON *a = cJSON_CreateObject();
        reg_t *r = reg_of(app);
        cJSON_AddStringToObject(a, "id", app->id);
        cJSON_AddNumberToObject(a, "i", h->nidx);
        cJSON_AddNumberToObject(a, "v", r && r->cfg.version ? r->cfg.version : 1);
        cJSON_AddItemToArray(apps, a);
    }
    cJSON_AddItemToObject(j, "apps", apps);
    cJSON *feat = cJSON_CreateArray();
    if (L->q) cJSON_AddItemToArray(feat, cJSON_CreateString("durable"));
    cJSON_AddItemToObject(j, "features", feat);
    cJSON_AddNumberToObject(j, "time", wall());
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    char *d = s ? ps_dup(s, strlen(s)) : NULL;
    *len = s ? (int)strlen(s) : 0;
    cJSON_free(s);
    return d;
}

static bool wanted(int hi)
{
    host_t *h = &L->hosts[hi];
    if (!h->used) return false;
    for (int i = 0; i < MAX_OUT; i++) if (L->out[i].id && L->out[i].host == hi) return true;
    if (L->q && !h->no_durable && lkq_wants(L->q, h->h8)) return true;   // durable messages waiting for it
    const fig_app_t *fg = fig_locked() ? NULL : fig_app_foreground();
    return fg && reg_of(fg) && granted(h, fg);
}

static void policy(void)
{
    int up = 0;
    for (int i = 0; i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && L->hosts[i].st != H_IDLE) up++;
    // an app coming to the front clears its hosts' refusals and backoff: the user is asking again
    const fig_app_t *fg = fig_locked() ? NULL : fig_app_foreground();
    for (int r = 0; r < L->nregs; r++) {
        bool front = L->regs[r].app == fg;
        if (front && !L->regs[r].was_front)
            for (int i = 0; i < LK_MAX_HOSTS; i++)
                if (L->hosts[i].used && granted(&L->hosts[i], fg)) {
                    host_t *h = &L->hosts[i];
                    h->refused = false; h->backoff = 0; h->retry_at = 0; h->no_durable = false;
                    if (h->st != H_UP) h->dialled = false;              // "Connecting", then what's wrong if it is
                    h->woke = false;
                }
        L->regs[r].was_front = front;
    }
    for (int i = 0; i < LK_MAX_HOSTS; i++) {
        host_t *h = &L->hosts[i];
        if (!h->used) continue;
        bool w = wanted(i);
        if (w) h->unneeded_since = now();
        if (h->st == H_IDLE && w && !h->refused && now() >= h->retry_at && up < LK_MAX_SESS) {
            int hl = 0;
            char *hello = hello_for(i, &hl);
            if (!hello) continue;
            if (!h->nidx) { heap_caps_free(hello); continue; }    // nothing granted: nothing to say
            link_cmd_t c = { .kind = NC_CONNECT, .slot = i, .ip = h->r.ip, .port = h->r.port, .data = hello, .len = hl,
                             .reason = now() < h->wake_until ? 1 : 0 };
            memcpy(c.pub, h->r.pub, 32);
            memcpy(c.fp, h->fp, 17);
            memcpy(c.mac, h->x.mac, 6);
            link_net_cmd(&c);
            h->st = H_CONNECTING;
            h->dialled = true;
            up++;
        } else if (h->st == H_UP && !w && !fig_locked() && now() - h->unneeded_since > HOLD_IDLE_S) {
            // (a session up when the screen went off stays up while it's off: the Mac can reach the device, and a note
            // made just before goes at once; the 30 s count starts again when the screen comes on)
            link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = i });
            host_down(i, LK_DOWN_CLOSED);
            h->backoff = 0; h->retry_at = 0;
        }
    }
}

// ----- frames from hosts -----

static void on_hello(int hi, const char *s, int n)
{
    host_t *h = &L->hosts[hi];
    cJSON *j = cJSON_ParseWithLength(s, (size_t)n);
    const cJSON *serves = cJSON_GetObjectItem(j, "serves"), *a;
    // the capabilities it declares now replace the ones from pairing (for apps it asked for then; never new grants)
    cJSON_ArrayForEach(a, serves) {
        const cJSON *id = cJSON_GetObjectItem(a, "id"), *caps = cJSON_GetObjectItem(a, "caps"), *c;
        lk_happ_t *ha = cJSON_IsString(id) ? happ(h, id->valuestring) : NULL;
        if (!ha) continue;
        const cJSON *v = cJSON_GetObjectItem(a, "v");
        h->appv[ha - h->r.apps] = cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble < 65536 ? (uint16_t)v->valuedouble : 0;
        ha->caps[0] = 0;
        cJSON_ArrayForEach(c, caps) {
            if (!cJSON_IsString(c) || !lk_path_ok(c->valuestring)) continue;
            size_t l = strlen(ha->caps);
            if (l + strlen(c->valuestring) + 2 < sizeof ha->caps) snprintf(ha->caps + l, sizeof ha->caps - l, "%s%s", l ? "," : "", c->valuestring);
        }
    }
    const cJSON *feat = cJSON_GetObjectItem(j, "features"), *fe;
    h->durable = false;
    cJSON_ArrayForEach(fe, feat) if (cJSON_IsString(fe) && !strcmp(fe->valuestring, "durable")) h->durable = true;
    h->no_durable = !h->durable;
    if (L->q && h->durable) lkq_up(L->q, h->h8);
    const cJSON *comp = cJSON_GetObjectItem(j, "computer");
    if (cJSON_IsString(comp) && comp->valuestring[0]) snprintf(h->r.computer, sizeof h->r.computer, "%s", comp->valuestring);
    // where it is (SPEC §5.3): the app to open, whether it starts at login, the Mac's hardware address (to wake it)
    const cJSON *wh = cJSON_GetObjectItem(j, "where");
    if (cJSON_IsObject(wh)) {
        typeof(h->x) was = h->x;
        const cJSON *app = cJSON_GetObjectItem(wh, "app"), *login = cJSON_GetObjectItem(wh, "login"), *mac = cJSON_GetObjectItem(wh, "mac");
        snprintf(h->x.app, sizeof h->x.app, "%s", cJSON_IsString(app) ? app->valuestring : "");
        h->x.login = cJSON_IsTrue(login);
        unsigned m[6];
        if (cJSON_IsString(mac) && sscanf(mac->valuestring, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6)
            for (int k = 0; k < 6; k++) h->x.mac[k] = (uint8_t)m[k];
        if (memcmp(&was, &h->x, sizeof was)) save_where(hi);
    }
    cJSON_Delete(j);
}

// ----- sys/logs: the device's log ring, only with the user's yes on the device (design/os/foundation.md) -----

#define LOGS_OK_S 600                    // an approval lasts 10 minutes
#define LOGS_ASK_GAP_S 30                // a host asking again sooner isn't asked about again

static bool logs_allowed(int hi)
{
    host_t *h = &L->hosts[hi];
    return L->logs_until > now() && L->logs_hi == hi && L->logs_gen == h->gen && !memcmp(L->logs_h8, h->h8, LKS_HOST);
}
static struct { int hi; uint32_t gen; uint8_t h8[LKS_HOST]; } logsAsk;   // whom the open question is about
static void logs_yes(void *ctx)
{
    (void)ctx;
    int hi = logsAsk.hi;
    // the same host as when it was asked (its slot not reused by another since: generation and key)
    if (!L || hi < 0 || hi >= LK_MAX_HOSTS || !L->hosts[hi].used || L->hosts[hi].gen != logsAsk.gen ||
        memcmp(L->hosts[hi].h8, logsAsk.h8, LKS_HOST)) return;
    L->logs_hi = hi; L->logs_gen = L->hosts[hi].gen;
    memcpy(L->logs_h8, L->hosts[hi].h8, LKS_HOST);
    L->logs_until = now() + LOGS_OK_S;
    ESP_LOGI(TAG, "%s may read this device's logs for %d minutes", L->hosts[hi].r.name, LOGS_OK_S / 60);
}
/// Asks on the device (once in a while per request): "Send this device's logs to <host>?"
static void logs_ask(int hi)
{
    if (now() - L->logs_asked_at < LOGS_ASK_GAP_S && L->logs_asked_at > 0) return;
    if (fig_alert_up()) return;                         // (something else is being asked: it asks again later)
    L->logs_asked_at = now();
    logsAsk.hi = hi; logsAsk.gen = L->hosts[hi].gen;
    memcpy(logsAsk.h8, L->hosts[hi].h8, LKS_HOST);
    char title[96];
    snprintf(title, sizeof title, "Send this device's logs to %s?", L->hosts[hi].r.name);
    fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_INFO, .title = title,
        .text = "What the system and apps did lately, passwords and keys taken out. For the next 10 minutes.",
        .on_confirm = logs_yes });
}

static void deliver(int hi, const uint8_t *b, int n)
{
    host_t *h = &L->hosts[hi];
    lk_frame_t f;
    if (lk_frame_decode(b, (size_t)n, &f)) return;
    if (f.type == LK_RSP || f.type == LK_ERR) {
        for (int i = 0; i < MAX_OUT; i++) {
            out_t *o = &L->out[i];
            // an answer is the one to this session's request of this app (SPEC §5.5): any other is dropped
            if (!o->id || o->host != hi || o->sess != h->sess || o->idx != f.app || o->fid != f.id) continue;
            fig_link_cb cb = o->cb; void *ctx = o->ctx;
            o->id = 0;
            int st = wire_to_err(f.ref);
            fig_link_msg_t m = { .host = host_id(hi), .path = "", .body = f.payload, .len = f.len, .status = st };
            if (cb) cb(st, &m, ctx);
            return;
        }
        if (f.type == LK_ERR) ESP_LOGW(TAG, "%s: error %d", h->r.name, f.ref);
        return;
    }
    if (f.app == 0) {
        if (f.type == LK_MSG) {
            uint32_t hi32; char path[LK_PATH_MAX + 1]; const uint8_t *body; size_t bl;
            if (lk_msg_decode(f.payload, f.len, &hi32, path, &body, &bl) == 0 && !strcmp(path, "sys/forget")) {
                ESP_LOGI(TAG, "%s forgot this device", h->r.name);
                link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = hi });
                host_down(hi, LK_DOWN_CLOSED);
                if (L->q) lkq_revoke(L->q, NULL, h->h8);
                emit_hosts(hi, FIG_LINK_EV_GRANTS, false);
                h->used = false; h->gen++;
                save_host(hi);
            }
        } else if (f.type == LK_REQ) {
            // sys/logs (SPEC §5.7, design/os/foundation.md): the device's log ring, redacted, from a byte cursor (body: u32
            // LE, empty: the oldest kept); the reply: u32 next cursor, u32 newest cursor, then up to 3,000 bytes of text
            uint32_t a32; uint64_t op; char path[LK_PATH_MAX + 1]; const uint8_t *body; size_t bl;
            uint8_t *out = NULL;
            bool logs = lk_req_decode(f.payload, f.len, &a32, &op, path, &body, &bl) == 0 && !strcmp(path, "sys/logs");
            if (logs && !logs_allowed(hi)) {
                // not approved on the device (or the approval ran out): refused, and the device asks the user; the host
                // asks again once they've said yes
                logs_ask(hi);
                send_frame(hi, LK_RSP, 0, 0, f.id, LK_E_DENIED, NULL, 0);
            } else if (logs && (out = ps_alloc(8 + 3000))) {
                uint32_t from = 0, next = 0, total = 0;
                if (bl >= 4) memcpy(&from, body, 4);
                int n = logring_read(from, (char *)out + 8, 3000, &next, &total);
                memcpy(out, &next, 4); memcpy(out + 4, &total, 4);
                send_frame(hi, LK_RSP, 0, 0, f.id, 0, out, 8 + n);
                heap_caps_free(out);
            } else send_frame(hi, LK_RSP, 0, 0, f.id, LK_E_DENIED, NULL, 0);    // no other system requests
        }
        return;
    }
    const fig_app_t *app = f.app <= h->nidx ? h->idx[f.app] : NULL;
    if (f.type == LK_ACK) { if (app && L->q && h->durable) lkq_on_ack(L->q, h->h8, app->id, f.id, f.ref, f.payload, f.len); return; }
    if (f.type != LK_MSG && f.type != LK_REQ) return;               // features not negotiated: ignored (§8)
    if (f.type == LK_MSG && (f.flags & LK_FLAG_DURABLE)) {
        if (!app || !granted(h, app)) { send_frame(hi, LK_ERR, 0, f.app, f.id, LK_E_UNKNOWN_APP, NULL, 0); return; }
        // a durable frame without the feature, malformed, or more than can wait for flash: the session closes (it all
        // comes again in the next)
        L->deferred = false;
        if (!L->q || !h->durable || !lkq_on_msg(L->q, h->h8, app->id, f.flags, f.id, f.payload, f.len)) {
            link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = hi });
            host_down(hi, L->deferred ? LK_DOWN_CLOSED : LK_DOWN_PROTOCOL);
            if (L->deferred) { h->backoff = 10; h->retry_at = now() + 10; }    // it comes again, not at once
        }
        return;
    }
    if (!app || !granted(h, app)) {
        send_frame(hi, f.type == LK_REQ ? LK_RSP : LK_ERR, 0, f.app, f.id, LK_E_UNKNOWN_APP, NULL, 0);
        return;
    }
    char path[LK_PATH_MAX + 1];
    const uint8_t *body;
    size_t bl;
    uint32_t a32;
    if (f.type == LK_MSG) {
        if (lk_msg_decode(f.payload, f.len, &a32, path, &body, &bl)) return;
        fig_link_msg_t m = { .host = host_id(hi), .msg_id = (uint64_t)a32 << 32 | f.id, .path = path, .body = body, .len = (int)bl };
        emit(app, &(fig_link_event_t){ .kind = FIG_LINK_EV_MESSAGE, .msg = &m, .host = m.host });
        return;
    }
    uint64_t op = 0;
    if (lk_req_decode(f.payload, f.len, &a32, &op, path, &body, &bl)) return;
    if (a32 < 1 || a32 > FIG_LINK_TIMEOUT_MAX) { send_frame(hi, LK_RSP, 0, f.app, f.id, LK_E_EXPIRED, NULL, 0); return; }   // §5.5
    int slot = -1;
    for (int i = 0; i < MAX_IN; i++) if (!L->in[i].token || now() > L->in[i].deadline) { slot = i; break; }
    if (slot < 0 || !reg_of(app)->cfg.on_event) { send_frame(hi, LK_RSP, 0, f.app, f.id, LK_E_BUSY, NULL, 0); return; }
    if (!++L->next_token) ++L->next_token;
    double deadline = now() + a32 / 1000.0;
    L->in[slot] = (in_t){ .token = L->next_token, .host = hi, .app = f.app, .fid = f.id, .deadline = deadline, .owner = app };
    fig_link_msg_t m = { .host = host_id(hi), .msg_id = op, .path = path, .body = body, .len = (int)bl, .deadline = deadline };
    emit(app, &(fig_link_event_t){ .kind = FIG_LINK_EV_REQUEST, .msg = &m, .request = L->next_token, .host = m.host });
}

// ----- pairing -----

static void pair_fail(const char *why)
{
    snprintf(L->pair_why, sizeof L->pair_why, "%s", why);
    L->pst = LP_FAILED;
    if (++L->pair_fails >= PAIR_MAX_FAILS) { L->lock_until = now() + PAIR_LOCK_S; L->pair_fails = 0; }
    save_lock();
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_CLOSE });
}

void link_pair_open(void)
{
    if (!L) return;
    if (now() < L->lock_until) { L->pst = LP_LOCKED; return; }
    if (L->pst == LP_WAITING || L->pst == LP_DECIDE || L->pst == LP_CONFIRMING) return;
    memset(&L->pinfo, 0, sizeof L->pinfo);
    L->pair_allowed = false;
    memset(L->pgrant, 0, sizeof L->pgrant);
    L->pst = LP_WAITING;
    L->pair_until = now() + PAIR_WINDOW_S;
    L->pair_addr[0] = 0;
    char info[96];
    int n = snprintf(info, sizeof info, "{\"name\":\"%s\",\"os\":\"figOS\"}", L->name);
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_OPEN, .data = ps_dup(info, (size_t)n), .len = n });
}

void link_pair_close(void)
{
    if (!L || L->pst == LP_CLOSED) return;
    if (L->pst == LP_DECIDE || L->pst == LP_CONFIRMING) link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_ABORT, .reason = LK_AB_DECLINED });
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_CLOSE });
    L->pst = LP_CLOSED;
}

lp_state_t link_pair_state(void) { return L ? L->pst : LP_CLOSED; }
/// The same as an int, for the screen-off timer (os.c): LP_LOCKED and on (a code shown, a choice) keep the screen on.
int link_pair_state_i(void) { lp_state_t s = link_pair_state(); return s == LP_PAIRED || s == LP_FAILED ? 0 : (int)s; }
const lk_pair_info_t *link_pair_info(void) { return L ? &L->pinfo : NULL; }
const char *link_pair_address(void) { return L ? L->pair_addr : ""; }
float link_pair_left(void) { return L && L->pst != LP_CLOSED ? (float)(L->pair_until - now()) : 0; }
float link_pair_locked_for(void) { return L && now() < L->lock_until ? (float)(L->lock_until - now()) : 0; }
const char *link_pair_failure(void) { return L ? L->pair_why : ""; }

void link_pair_allow(const char *const *g, int n)
{
    if (!L || L->pst != LP_DECIDE) return;
    char buf[LK_MAX_REQ_APPS * (LK_APPID_MAX + 1) + 1];
    int at = 0;
    for (int i = 0; i < n && g[i]; i++) at += snprintf(buf + at, sizeof buf - at, "%s", g[i]) + 1;
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_ALLOW, .reason = (int)L->pinfo.attempt, .data = ps_dup(buf, (size_t)at), .len = at });
    L->pair_allowed = true;
    L->pst = LP_CONFIRMING;
    for (int k = 0; k < L->pinfo.napps; k++) {
        L->pgrant[k] = false;
        for (int i = 0; i < n; i++) if (g[i] && !strcmp(g[i], L->pinfo.apps[k].id)) L->pgrant[k] = true;
    }
}

void link_pair_decline(void)
{
    if (!L || (L->pst != LP_DECIDE && L->pst != LP_CONFIRMING)) return;
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_ABORT, .reason = LK_AB_DECLINED });
    snprintf(L->pair_why, sizeof L->pair_why, "Not allowed");
    L->pst = LP_FAILED;
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_CLOSE });
}

static void pair_store(void)
{
    lk_pair_info_t *p = &L->pinfo;
    int slot = -1;
    for (int i = 0; i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && !memcmp(L->hosts[i].r.pub, p->host_pub, 32)) slot = i;   // paired again
    for (int i = 0; slot < 0 && i < LK_MAX_HOSTS; i++) if (!L->hosts[i].used) slot = i;
    if (slot < 0) { link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_ABORT, .reason = LK_AB_BUSY }); pair_fail("This device already has 8 connected devices. Forget one first."); return; }
    host_t *h = &L->hosts[slot];
    if (h->used) {
        link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = slot }); host_down(slot, LK_DOWN_CLOSED);
        if (L->q) lkq_revoke(L->q, NULL, h->h8);           // paired again: both sides' streams start over
    } else h->gen++;
    memset(&h->r, 0, sizeof h->r);
    memcpy(h->r.pub, p->host_pub, 32);
    snprintf(h->r.name, sizeof h->r.name, "%s", p->host_name);
    snprintf(h->r.computer, sizeof h->r.computer, "%s", p->computer);
    h->r.paired_at = h->r.last_seen = wall();
    h->r.ip = p->peer_ip;
    h->r.port = p->host_port;
    for (int k = 0; k < p->napps && h->r.napps < LK_MAX_HAPPS; k++) {
        lk_happ_t *a = &h->r.apps[h->r.napps++];
        a->granted = L->pgrant[k];
        snprintf(a->id, sizeof a->id, "%s", p->apps[k].id);
        snprintf(a->caps, sizeof a->caps, "%s", p->apps[k].caps);
    }
    h->used = true;
    h->st = H_IDLE; h->refused = false; h->backoff = 0; h->retry_at = 0; h->no_durable = false;
    lk_fingerprint(h->r.pub, h->fp);
    set_h8(h);
    if (!save_host(slot)) {              // the device writes last (§4.6), and says STORED only once it's kept
        h->used = false; h->gen++;
        link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_ABORT, .reason = LK_AB_BUSY });
        pair_fail("This device couldn't store the pairing. Try again.");
        return;
    }
    link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_STORED });
    L->pst = LP_PAIRED;
    L->pair_fails = 0;
    save_lock();
    emit_hosts(slot, FIG_LINK_EV_GRANTS, false);
    ESP_LOGI(TAG, "paired with %s (%s)", h->r.name, h->fp);
}

static void on_pair_event(const lk_pair_info_t *p)
{
    lk_pair_state_t was = L->pinfo.state;
    L->pinfo = *p;
    if (L->pst == LP_CLOSED) return;
    switch (p->state) {
    case LK_PAIR_DECIDE: if (L->pst == LP_WAITING) L->pst = LP_DECIDE; break;
    case LK_PAIR_STORE: pair_store(); break;
    case LK_PAIR_FAILED:
        if (L->pst == LP_FAILED) break;
        if (p->peer_aborted && p->fail == LK_AB_DECLINED) pair_fail("Not allowed on the computer");
        else if (p->fail == LK_AB_MAC || p->fail == LK_AB_COMMIT) pair_fail("The codes didn't match. Try again.");
        else if (was < LK_PAIR_REQ) { L->pst = LP_WAITING; }  // a connection that wasn't a pairing: keep waiting
        else pair_fail("The connection was lost. Try again.");
        break;
    default: break;
    }
}

// ----- the frame loop -----

void fig__link_frame(void)
{
    if (!L) return;
    if (!L->have_id) {                   // a first boot: the identity once the radio gives entropy
        if (make_identity()) identity_ready();
        if (L->pst == LP_WAITING) pair_fail("No Wi-Fi: connect this device to a network first.");
        return;
    }
    link_ev_t e;
    int guard = 32;
    while (guard-- > 0 && link_net_poll(&e)) {
        host_t *h = e.slot >= 0 && e.slot < LK_MAX_HOSTS ? &L->hosts[e.slot] : NULL;
        switch (e.kind) {
        case NE_PAIR: if (e.data) on_pair_event(e.data); break;
        case NE_PAIR_LISTENING:
            if (e.reason) { pair_fail("No Wi-Fi: connect this device to a network first."); break; }
            snprintf(L->pair_addr, sizeof L->pair_addr, "%u.%u.%u.%u", (unsigned)(e.ip & 0xff), (unsigned)(e.ip >> 8 & 0xff),
                     (unsigned)(e.ip >> 16 & 0xff), (unsigned)(e.ip >> 24));
            break;
        case NE_UP:
            if (!h || !h->used || h->st != H_CONNECTING) { link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = e.slot }); break; }
            h->st = H_UP;
            h->sess++;
            h->backoff = 0;
            if (h->diag) ESP_LOGI(TAG, "%s connected %.1f s after the first failure", h->r.name, now() - h->diag_at);
            h->diag = 0; h->wake_until = 0;
            h->up_at = h->unneeded_since = now();
            if (e.data) on_hello(e.slot, e.data, e.len);
            if (e.ip && (e.ip != h->r.ip || e.port != h->r.port)) { h->r.ip = e.ip; h->r.port = e.port; }
            h->r.last_seen = wall();
            save_host(e.slot);
            ESP_LOGI(TAG, "%s connected", h->r.name);
            emit_hosts(e.slot, FIG_LINK_EV_REACH, true);
            break;
        case NE_DOWN:
            if (h && h->used && h->st != H_IDLE) {
                static const char *const why[LK_DOWN_COUNT] = { "closed", "not reachable", "refused this device", "timed out",
                    "protocol error", "needs a newer Link version", "no Wi-Fi", "the Mac answers, its host app doesn't",
                    "the Mac doesn't answer (asleep?)", "nothing answers on this Wi-Fi", "on another network",
                    "closed before answering (it may not know this device)" };
                if (e.reason != LK_DOWN_CLOSED) ESP_LOGI(TAG, "%s: %s", h->r.name, e.reason >= 0 && e.reason < LK_DOWN_COUNT ? why[e.reason] : "?");
                host_down(e.slot, e.reason);
                // asleep while one of its apps is in front: try to wake it once on its own (Retry tries again)
                const fig_app_t *fg = fig_locked() ? NULL : fig_app_foreground();
                if (e.reason == LK_DOWN_MAC_SILENT && !h->woke && fg && reg_of(fg) && granted(h, fg)) {
                    h->woke = true; h->wake_until = now() + 30; h->backoff = 0; h->retry_at = now() + 1;
                }
            }
            break;
        case NE_FRAME:
            if (h && h->used && h->st == H_UP && e.data) { h->unneeded_since = wanted(e.slot) ? now() : h->unneeded_since; deliver(e.slot, e.data, e.len); }
            break;
        }
        if (e.data) heap_caps_free(e.data);
    }
    // requests past their deadline: outcome unknown
    for (int i = 0; i < MAX_OUT; i++) {
        out_t *o = &L->out[i];
        if (!o->id || now() < o->deadline) continue;
        fig_link_cb cb = o->cb; void *ctx = o->ctx;
        o->id = 0;
        if (cb) cb(FIG_ERR_TIMEOUT, NULL, ctx);
    }
    // the pairing window
    if ((L->pst == LP_WAITING || L->pst == LP_DECIDE || L->pst == LP_CONFIRMING) && now() > L->pair_until) {
        link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_ABORT, .reason = LK_AB_TIMEOUT });
        if (L->pst == LP_WAITING) { L->pst = LP_FAILED; snprintf(L->pair_why, sizeof L->pair_why, "No computer connected in 2 minutes."); link_net_cmd(&(link_cmd_t){ .kind = NC_PAIR_CLOSE }); }
        else pair_fail("Pairing took too long. Try again.");
    }
    if (L->pst == LP_LOCKED && now() >= L->lock_until) L->pst = LP_CLOSED;
    // the window closes with its screen (§3.3: "on leaving the screen")
    if ((L->pst == LP_WAITING || L->pst == LP_DECIDE || L->pst == LP_CONFIRMING) && !fig_nav_on_stack(&FIG_SCREEN_LINK_PAIR)) link_pair_close();
    if (L->console_req) {
        extern void fig__link_ui_open(bool pair);
        int r = L->console_req;
        if (r == 1 && fig_nav_on_stack(&FIG_SCREEN_LINK_PAIR)) L->console_req = 0;                         // already there
        else if (r == 1 && fig_nav_showing(&FIG_SCREEN_LINK)) { L->console_req = 0; fig__link_ui_open(true); }   // then Pair, once it shows
        else if (r == 1) { if (!fig_nav_on_stack(&FIG_SCREEN_LINK)) fig__link_ui_open(false); }
        else { L->console_req = 0; if (r == 2) fig__link_ui_open(false); else link_forget(r - 3); }
    }
    // the permission request: answered when its screens are gone
    if (L->perm_open && !fig_nav_on_stack(&FIG_SCREEN_LINK) && !fig_nav_on_stack(&FIG_SCREEN_LINK_PAIR)) {
        L->perm_open = false;
        if (L->perm_answer) L->perm_answer(fig_link_permission(L->perm_app, 0) == FIG_LINK_ALLOWED, L->perm_ctx);
    }
    // durable delivery: writes (not while the mic records: a flash write stalls the cache under the audio task), sending
    if (L->q) lkq_step(L->q, !audio_recording());
    policy();
    // a durable transfer to a host that is up (and takes them) holds the chip and the radio awake while it goes (pm.h)
    bool sending = false;
    for (int i = 0; L->q && i < LK_MAX_HOSTS && !sending; i++) {
        host_t *h = &L->hosts[i];
        sending = h->used && h->st == H_UP && !h->no_durable && lkq_wants(L->q, h->h8);
    }
    static bool wasSending;
    if (sending != wasSending) { wasSending = sending; pm_busy(PM_LINK, sending); }
}

// ----- the system UI's view -----

int link_host_count(void) { int n = 0; for (int i = 0; L && i < LK_MAX_HOSTS; i++) n += L->hosts[i].used; return n; }
static int nth(int k) { for (int i = 0; L && i < LK_MAX_HOSTS; i++) if (L->hosts[i].used && k-- == 0) return i; return -1; }
const lk_hostrec_t *link_host_at(int k) { int i = nth(k); return i < 0 ? NULL : &L->hosts[i].r; }
uint32_t link_host_id(int k) { int i = nth(k); return i < 0 ? 0 : host_id(i); }
bool link_host_up(int k) { int i = nth(k); return i >= 0 && L->hosts[i].st == H_UP; }
bool link_host_connecting(int k) { int i = nth(k); return i >= 0 && L->hosts[i].st == H_CONNECTING; }
const char *link_host_fp(int k) { int i = nth(k); return i < 0 ? "" : L->hosts[i].fp; }
const char *link_device_name(void) { return L ? L->name : "figOS"; }
const char *link_device_fp(void) { return L ? L->fp : ""; }

void link_host_grant(int k, const char *app, bool on)
{
    int i = nth(k);
    if (i < 0) return;
    host_t *h = &L->hosts[i];
    lk_happ_t *a = happ(h, app);
    if (!a || (bool)a->granted == on) return;
    a->granted = on;
    save_host(i);
    if (!on && L->q) lkq_revoke(L->q, app, h->h8);         // its queued messages go at once, never to another host
    // the session's app table changes: start it again (revoking drops what was in flight for that app at once)
    if (h->st != H_IDLE) { link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = i }); host_down(i, LK_DOWN_CLOSED); h->backoff = 0; h->retry_at = 0; }
    emit_hosts(i, FIG_LINK_EV_GRANTS, false);
}

void link_forget(int k)
{
    int i = nth(k);
    if (i < 0) return;
    host_t *h = &L->hosts[i];
    if (h->st == H_UP) {                 // tell it (§3.6), then close
        uint8_t pl[32];
        int n = lk_msg_encode(L->epoch, "sys/forget", NULL, 0, pl, sizeof pl);
        if (n > 0) send_frame(i, LK_MSG, 0, 0, ++L->msgs, 0, pl, n);
    }
    if (h->st != H_IDLE) link_net_cmd(&(link_cmd_t){ .kind = NC_CLOSE, .slot = i });
    host_down(i, LK_DOWN_CLOSED);
    if (L->q) lkq_revoke(L->q, NULL, h->h8);
    emit_hosts(i, FIG_LINK_EV_GRANTS, false);
    ESP_LOGI(TAG, "forgot %s", h->r.name);
    lk_wipe(&h->r, sizeof h->r);
    memset(&h->x, 0, sizeof h->x);
    h->used = false;
    h->gen++;
    save_host(i);
    save_where(i);
}

// ----- console: link (status), link pair (the pairing screen), link forget N, link hold on|off -----

static bool holdDurable;

static void cmd_link(const char *a, const char *b)
{
    if (!L) { printf("@ERR link: not started\n"); return; }
    // the console runs on its own task: the frame loop does what it asks
    if (a && !strcmp(a, "pair")) { L->console_req = 1; printf("@OK link pair\n"); return; }
    if (a && !strcmp(a, "devices")) { L->console_req = 2; printf("@OK link devices\n"); return; }
    if (a && !strcmp(a, "forget") && b) { L->console_req = 3 + atoi(b); printf("@OK link forget\n"); return; }
    // (tests: durable messages stay queued while held, e.g. a note kept across a reflash; a restart lets them go)
    if (a && !strcmp(a, "hold")) { holdDurable = !(b && !strcmp(b, "off")); printf("@OK link hold %s\n", holdDurable ? "on" : "off"); return; }
    printf("@OK link %s %s, %d paired, pairing %d\n", L->name, L->fp, link_host_count(), (int)L->pst);
    if (L->store) {
        int used, fr; uint32_t w, e;
        lks_stats(L->store, &used, &fr, &w, &e);
        int pend = 0;
        for (int r = 0; L->q && r < L->nregs; r++) pend += lkq_list(L->q, L->regs[r].app->id, NULL, 0);   // (no queue: the store opened, the queue didn't)
        printf("  durable: %d waiting, %u bytes, %d sectors used, %d free, %u writes, %u erases since boot\n", pend, (unsigned)lks_used(L->store, NULL), used, fr, (unsigned)w, (unsigned)e);
    }
    for (int k = 0; k < link_host_count(); k++) {
        const lk_hostrec_t *r = link_host_at(k);
        printf("  %d %s on %s: %s, %u.%u.%u.%u:%u\n", k, r->name, r->computer, link_host_up(k) ? "connected" : link_host_connecting(k) ? "connecting" : "not connected",
               (unsigned)(r->ip & 0xff), (unsigned)(r->ip >> 8 & 0xff), (unsigned)(r->ip >> 16 & 0xff), (unsigned)(r->ip >> 24), r->port);
    }
}

// ----- durable delivery: the queue's I/O -----

static bool q_send(void *c, const uint8_t *h8, const char *app, uint8_t type, uint8_t flags, uint32_t id, uint16_t ref, const uint8_t *pl, int len)
{
    (void)c;
    if (holdDurable) return false;
    int hi = host_of_h8(h8);
    if (hi < 0 || L->hosts[hi].st != H_UP || !L->hosts[hi].durable) return false;
    const fig_app_t *a = link_app_by_id(app);
    uint8_t idx = a ? idx_of(&L->hosts[hi], a) : 0;
    if (!idx || link_net_room() <= 0) return false;
    L->hosts[hi].unneeded_since = now();
    return send_frame(hi, type, flags, idx, id, ref, pl, len);
}
static int q_room(void *c, const uint8_t *h8) { (void)c; (void)h8; return link_net_room(); }
static void q_done(void *c, const char *app, const uint8_t *h8, uint64_t id, const char *path, int code)
{
    (void)c;
    const fig_app_t *a = link_app_by_id(app);
    int hi = host_of_h8(h8);
    if (!a) return;
    bool expired = code == LK_E_EXPIRED || code == LK_E_TIMEOUT;
    int st = code == LK_E_OK ? FIG_OK : code == LK_E_EXPIRED ? FIG_ERR_EXPIRED : code == LK_E_TIMEOUT ? FIG_ERR_TIMEOUT :
             code == LK_E_DENIED ? FIG_ERR_DENIED : wire_to_err(code);
    fig_link_msg_t m = { .host = hi >= 0 ? host_id(hi) : 0, .msg_id = id, .path = path, .status = st, .durable = true };
    emit(a, &(fig_link_event_t){ .kind = expired ? FIG_LINK_EV_EXPIRED : FIG_LINK_EV_SENT, .msg = &m, .host = m.host, .status = st });
}
static int q_deliver(void *c, const char *app, const uint8_t *h8, uint64_t id, uint8_t kind, const char *path, const uint8_t *b, int len, double dl)
{
    (void)c; (void)kind;
    const fig_app_t *a = link_app_by_id(app);
    int hi = host_of_h8(h8);
    reg_t *r = a ? reg_of(a) : NULL;
    if (!r || !r->cfg.on_durable) return LK_E_UNKNOWN_PATH;         // nobody to hand it to: refused, not lost silently
    fig_link_msg_t m = { .host = hi >= 0 ? host_id(hi) : 0, .msg_id = id, .path = path, .body = b, .len = len, .durable = true,
                         .deadline = dl };
    fig_err_t e = r->cfg.on_durable(&m, r->cfg.ctx);
    if (e == FIG_ERR_BUSY || e == FIG_ERR_FULL || e == FIG_ERR_IO || e == FIG_ERR_NO_MEM) { L->deferred = true; return LKQ_DEFER; }
    return err_to_wire(e);
}
static void q_saved(void *c, const char *app, const uint8_t *h8, uint64_t id, const char *path)
{
    (void)c;
    const fig_app_t *a = link_app_by_id(app);
    int hi = host_of_h8(h8);
    if (!a) return;
    fig_link_msg_t m = { .host = hi >= 0 ? host_id(hi) : 0, .msg_id = id, .path = path, .durable = true };
    emit(a, &(fig_link_event_t){ .kind = FIG_LINK_EV_SAVED, .msg = &m, .host = m.host });
}
static uint32_t q_utc(void *c) { (void)c; return wall(); }
static double q_up(void *c) { (void)c; return now(); }
static void q_rand(void *c, void *b, int n) { (void)c; lk_random(b, (size_t)n); }
// the flash may be written now: not while the mic records (a write stalls the cache, the audio task's stack is in PSRAM)
static bool q_can_write(void *c) { (void)c; return !audio_recording() && !fig_mic_live(); }

// after a restart: what's queued for a host app that's gone, or for an app no longer granted to it (a revoke whose
// record a power cut took, while writing was held) is dropped before anything is sent
static void reconcile(void)
{
    for (int i = 0; i < lks_msg_count(L->store); i++) {
        lks_msg_t *m = lks_msg_at(L->store, i);
        if (!m->live || !lkq_pending(L->q, m->app, (uint64_t)m->stream << 32 | m->seq)) continue;
        int hi = host_of_h8(m->host);
        lk_happ_t *a = hi >= 0 ? happ(&L->hosts[hi], m->app) : NULL;
        if (a && a->granted) continue;
        uint8_t h8[LKS_HOST];
        char app[LKS_APP];
        memcpy(h8, m->host, LKS_HOST); memcpy(app, m->app, LKS_APP);
        ESP_LOGW(TAG, "dropping %s's queued messages for a host app that may not have them any more", app);
        lkq_revoke(L->q, app, h8);
        i = -1;                          // (the store's list may have changed)
    }
}

void link_store_stats(int *pending, uint32_t *bytes, int *free_sectors)
{
    int p = 0;
    for (int r = 0; L && L->q && r < L->nregs; r++) p += lkq_list(L->q, L->regs[r].app->id, NULL, 0);
    if (pending) *pending = p;
    if (bytes) *bytes = L && L->store ? lks_used(L->store, NULL) : 0;
    if (free_sectors) *free_sectors = L && L->store ? lks_free_sectors(L->store) : 0;
}

/// When the frame loop next has Link work (os.c sleeps until then with the screen off; events wake it through
/// link_net.c's pm_kick): a request's deadline, the pairing window's end, a wanted host's redial, an unneeded session's
/// close, durable messages going to a host that's up (every 0.1 s while they go).
static double link_due(void)
{
    if (!L) return INFINITY;
    double d = INFINITY, t = now();
    for (int i = 0; i < MAX_OUT; i++) if (L->out[i].id && L->out[i].deadline < d) d = L->out[i].deadline;
    if (L->pst == LP_WAITING || L->pst == LP_DECIDE || L->pst == LP_CONFIRMING) d = fmin(d, L->pair_until);
    if (L->pst == LP_LOCKED) d = fmin(d, L->lock_until);
    if (!L->have_id) d = fmin(d, t + 1);
    for (int i = 0; i < LK_MAX_HOSTS; i++) {
        host_t *h = &L->hosts[i];
        if (!h->used) continue;
        bool w = wanted(i);
        // a redial: at its retry time; one due now that policy() skipped (no grants, no free session) is looked at
        // again in 0.25 s, not at once
        if (h->st == H_IDLE && w && !h->refused) d = fmin(d, h->retry_at > t ? h->retry_at : t + 0.25);
        if (h->st == H_UP && !w && !fig_locked()) d = fmin(d, h->unneeded_since + HOLD_IDLE_S);
        if (h->st == H_UP && L->q && !h->no_durable && lkq_wants(L->q, h->h8)) d = fmin(d, t + 0.1);
    }
    return d;
}

void fig__link_init(void)
{
    if (L) return;
    fig__link_due = link_due;
    L = heap_caps_calloc(1, sizeof *L, MALLOC_CAP_SPIRAM);
    if (!L) { ESP_LOGW(TAG, "no memory for Link"); return; }
    load();
    lks_flash_t fl;
    if (lk_flash_open(&fl) && (L->store = lks_open(&fl))) {
        L->q = lkq_open(L->store, &(lkq_io_t){ q_send, q_room, q_done, q_deliver, q_utc, q_up, q_rand, NULL, q_can_write, q_saved },
                        L->epoch_kept ? L->epoch : LKQ_BOOT_UNKNOWN);
        if (L->q) { lkq_step(L->q, true); reconcile(); }
        int used, fr;
        lks_stats(L->store, &used, &fr, NULL, NULL);
        ESP_LOGI(TAG, "durable store: %u bytes waiting, %d sectors used, %d free", (unsigned)lks_used(L->store, NULL), used, fr);
    } else ESP_LOGW(TAG, "durable store not opened: durable messages are off");
    fig_console_add("link", cmd_link);
    ESP_LOGI(TAG, "%s, %d paired", L->name, link_host_count());
}

// the scenario's stand-in for a pairing (link_fake.c): a host app kept as if it had paired; its slot, or −1
int link__add_host(const lk_hostrec_t *r)
{
    if (!L) return -1;
    for (int i = 0; i < LK_MAX_HOSTS; i++) {
        host_t *h = &L->hosts[i];
        if (h->used) continue;
        memset(h, 0, sizeof *h);
        h->r = *r;
        h->used = true;
        h->gen++;
        lk_fingerprint(h->r.pub, h->fp);
        set_h8(h);
        save_host(i);
        return i;
    }
    return -1;
}
