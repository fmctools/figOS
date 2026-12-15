// net.h and portal.h in the simulator: Wi-Fi as the scenario plays it (`console wifi sim WORD`), the saved networks in
// the harness's settings (core/net_saved.c, the board's code), the hotspot's page from core/portal_http.c.
//   console wifi sim up | joining | wrong-password | not-found | lost   the saved network's state
//   console wifi sim phone | phone-left                                  a phone on the hotspot
//   console wifi sim try SSID|PASS                                      the page's Join (what portal_http.c does)
//   console wifi sim no-ram                                             the next hotspot doesn't fit
// A tried network joins 1.5 s later, unless its name has "wrong" in it (wrong password) or is "Nowhere" (not found).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net.h"
#include "portal.h"

extern double host_now(void);

bool host_net_down;                      // (link_fake.c: the scenario's `link wifi off`)
static struct {
    net_state_t state;
    net_why_t why;
    double retry_at, try_at;
    int slot, fails;
    bool setup;
    net_try_t try_state;
    net_why_t try_why;
    char try_ssid[33], try_pass[65];
} N = { NET_UP, NET_WHY_NONE, 0, 0, 0, 0, false, NET_TRY_IDLE, NET_WHY_NONE, "", "" };

void net_start(void) {}
bool net_up(void) { return !host_net_down && N.state == NET_UP && !N.setup; }
void net_addr(uint32_t *ip, uint32_t *mask, uint32_t *gw)
{
    // the scenario's network: 192.168.1.42/24 (link_fake.c's hosts are at 192.168.1.10)
    bool up = net_up();
    if (ip) *ip = up ? 0x2a01a8c0 : 0;
    if (mask) *mask = up ? 0x00ffffff : 0;
    if (gw) *gw = up ? 0x0101a8c0 : 0;
}
int net_rssi(void) { return net_up() ? -55 : 0; }
int net_joins(void) { return 1; }
bool net_rejoin(const char *why) { (void)why; return false; }
bool net_wait(int ms) { (void)ms; return net_up(); }

void net_status(net_status_t *s)
{
    memset(s, 0, sizeof *s);
    int n = net_saved_count();
    s->slot = N.try_state == NET_TRY_RUNNING ? -1 : n ? N.slot : -1;
    if (s->slot >= 0) net_saved_at(s->slot, s->ssid, NULL);
    if (N.try_state == NET_TRY_RUNNING) { snprintf(s->ssid, sizeof s->ssid, "%s", N.try_ssid); s->state = NET_JOINING; return; }
    if (N.setup && N.try_state != NET_TRY_OK) { s->state = NET_SETUP; return; }
    if (!n) { s->state = NET_NONE; s->ssid[0] = 0; return; }
    if (host_net_down) { s->state = NET_JOINING; return; }
    s->state = N.state;
    s->why = N.why;
    s->fails = N.fails;
    if (N.state == NET_WAITING) { s->retry_in = (float)(N.retry_at - host_now()); if (s->retry_in < 0) s->retry_in = 0; }
}
void net_retry_now(void) { if (N.state == NET_WAITING) N.retry_at = host_now(); }
void net_join_saved(int slot) { if (slot >= 0 && slot < net_saved_count()) { N.slot = slot; N.state = NET_UP; N.why = NET_WHY_NONE; } }
bool net_forget(int slot)
{
    bool ok = net_saved_forget(slot);
    if (ok && slot == N.slot) { N.slot = 0; N.state = net_saved_count() ? NET_UP : NET_NONE; }
    else if (ok && slot < N.slot) N.slot--;
    return ok;
}

bool net_try(const char *ssid, const char *pass)
{
    size_t ls = ssid ? strlen(ssid) : 0, lp = pass ? strlen(pass) : 0;
    if (ls < 1 || ls > 32 || (lp && (lp < 8 || lp > 64)) || N.try_state == NET_TRY_RUNNING || N.try_state == NET_TRY_SAVING) return false;
    snprintf(N.try_ssid, sizeof N.try_ssid, "%s", ssid);
    snprintf(N.try_pass, sizeof N.try_pass, "%s", pass ? pass : "");
    N.try_state = NET_TRY_RUNNING;
    N.try_at = host_now() + 1.5;
    return true;
}
net_try_t net_try_state(net_why_t *why, char ssid[33])
{
    if (why) *why = N.try_why;
    if (ssid) snprintf(ssid, 33, "%s", N.try_ssid);
    return N.try_state;
}
void net_try_clear(void) { if (N.try_state == NET_TRY_OK || N.try_state == NET_TRY_FAILED) N.try_state = NET_TRY_IDLE; }

int net_scan(net_ap_t *out, int max)
{
    static const net_ap_t A[] = { { "Home-5G", -48, true }, { "Studio", -63, true }, { "Café <Lobby> & \"Guests\"", -70, false }, { "Neighbour", -82, true } };
    int n = 0;
    for (int i = 0; i < (int)(sizeof A / sizeof A[0]) && n < max; i++) out[n++] = A[i];
    return n;
}
void net_radio_cmd(const char *what, const char *arg) { (void)what; (void)arg; printf("@OK wifi radio (simulator: no radio)\n"); }
void net_scan_print(void)                // (the console's wifi scan: the same networks, one node each)
{
    net_ap_t a[8];
    int n = net_scan(a, 8);
    for (int i = 0; i < n; i++) printf("@SCAN 02:00:00:00:00:%02x ch %d rssi %d %s\n", i, 1 + 5 * (i % 3), a[i].rssi, a[i].ssid);
    printf("@OK wifi scan\n");
}

void net_setup_begin(void) { N.setup = true; }
void net_setup_end(void) { N.setup = false; }
bool net_setup_on(void) { return N.setup; }

void net_frame(void)
{
    double t = host_now();
    if (N.state == NET_WAITING && t >= N.retry_at) N.state = NET_JOINING;
    if (N.try_state == NET_TRY_RUNNING && t >= N.try_at) {
        if (strstr(N.try_ssid, "wrong")) { N.try_state = NET_TRY_FAILED; N.try_why = NET_WHY_PASSWORD; }
        else if (!strcmp(N.try_ssid, "Nowhere")) { N.try_state = NET_TRY_FAILED; N.try_why = NET_WHY_NOT_FOUND; }
        else { N.try_state = NET_TRY_SAVING; N.try_why = NET_WHY_NONE; }
    }
    if (N.try_state == NET_TRY_SAVING) {
        net_saved_add(N.try_ssid, N.try_pass);
        memset(N.try_pass, 0, sizeof N.try_pass);
        N.slot = 0; N.state = NET_UP; N.why = NET_WHY_NONE; N.fails = 0;
        N.try_state = NET_TRY_OK;
    }
    if (N.try_state == NET_TRY_FAILED) memset(N.try_pass, 0, sizeof N.try_pass);
}

// ----- the hotspot -----

static hs_state_t hs;
static int phones;
static bool noRam;
static double hsAt, joinedAt;

bool portal_start(void)
{
    if (hs == HS_STARTING || hs == HS_ON) return false;
    if (noRam) { noRam = false; hs = HS_NO_RAM; return true; }      // (started, and found no room: as the board)
    hs = HS_ON; phones = 0; hsAt = host_now(); joinedAt = 0;
    net_setup_begin();
    return true;
}
void portal_stop(void) { if (hs == HS_ON || hs == HS_STARTING) { hs = HS_OFF; phones = 0; net_setup_end(); } }
bool portal_busy(void) { return hs == HS_ON || hs == HS_STARTING; }
void portal_info(hs_info_t *i)
{
    memset(i, 0, sizeof *i);
    i->state = hs;
    snprintf(i->ssid, sizeof i->ssid, "%s", portal_name());
    if (hs == HS_ON) snprintf(i->pass, sizeof i->pass, "k7mq-4xtp-93hd");   // (the board's is random each time)
    i->stations = phones;
    if (hs == HS_NO_RAM) { i->free_kb = 19; i->need_kb = 24; }
    i->left = (float)(PORTAL_LIMIT_S - (host_now() - hsAt));
}
void portal_frame(void)
{
    if (hs != HS_ON) return;
    if (N.try_state == NET_TRY_OK && !joinedAt) joinedAt = host_now();
    if ((joinedAt && host_now() - joinedAt > 5) || host_now() - hsAt > PORTAL_LIMIT_S) portal_stop();
}
const char *portal_name(void) { extern const char *link_device_name(void); return link_device_name(); }
const char *portal_base(void) { return ""; }
const char *portal_nonce(void) { return "0123456789abcdef"; }
int portal_networks(net_ap_t *out, int max) { return net_scan(out, max); }
void portal_rescan(void) {}
void portal_joining(void) {}

void net_host_sim(const char *w)
{
    if (!strcmp(w, "up")) { N.state = NET_UP; N.why = NET_WHY_NONE; N.fails = 0; }
    else if (!strcmp(w, "joining")) N.state = NET_JOINING;
    else if (!strcmp(w, "wrong-password") || !strcmp(w, "not-found") || !strcmp(w, "lost")) {
        N.state = NET_WAITING;
        N.why = w[0] == 'w' ? NET_WHY_PASSWORD : w[0] == 'n' ? NET_WHY_NOT_FOUND : NET_WHY_OTHER;
        N.fails++;
        N.retry_at = host_now() + (N.fails > 1 ? 120 : 30);
    }
    else if (!strcmp(w, "phone")) phones = 1;
    else if (!strcmp(w, "phone-left")) phones = 0;
    else if (!strcmp(w, "no-ram")) noRam = true;
    else if (!strncmp(w, "try ", 4) || !strncmp(w, "try_", 4)) {
        // the page's Join, through the page's own code: a form posted to /join
        char ssid[40] = "", pass[72] = "", req[256], *out = malloc(8192);
        const char *bar = strchr(w + 4, '|');
        snprintf(ssid, sizeof ssid, "%.*s", bar ? (int)(bar - (w + 4)) : (int)strlen(w + 4), w + 4);
        if (bar) snprintf(pass, sizeof pass, "%s", bar + 1);
        snprintf(req, sizeof req, "POST /join HTTP/1.1\r\nHost: 192.168.4.1\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\nn=%s&s=%s&o=&p=%s", portal_nonce(), ssid, pass);
        if (out) { portal_respond(req, (int)strlen(req), out, 8192); free(out); }
    }
}
