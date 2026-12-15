// The hotspot (portal.h; design/os/wifi-setup.md), on the board: the station leaves its network, Wi-Fi goes to AP+STA
// with a WPA2 access point named as the device and a password made now, its DHCP server hands out this address as
// DNS and as the captive portal (RFC 8910), and one task answers DNS (every name is this device) and HTTP (the page,
// portal_http.c). The task's stack is in PSRAM: it never writes flash (the driver keeps its config in RAM: net.c).
// Free internal RAM is measured at every step (`wifi ram` on the console).
#include "portal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <fcntl.h>
#include "pm.h"

static const char *TAG = "hotspot";
extern const char *link_device_name(void);

// the internal RAM it needs free to start, once the station has left its network: what the hotspot takes at its
// lowest (the AP's interface and mode, its DHCP server, a phone, the sockets, a scan, a page served: 3.6 KB measured
// on the 1.75C with a large app loaded, design/os/wifi-setup.md), plus what is kept free under it (nothing in setup needs a TLS
// session; it ran at 23.8 KB lowest)
#define NEED_START (FIG_HS_COST + FIG_HS_FLOOR)
#define FIG_HS_COST (4 * 1024)
#define FIG_HS_FLOOR (20 * 1024)
#define REQ_CAP 2048
#define RESP_CAP 8192

static volatile hs_state_t state;
static volatile bool stopAsked, joinSeen;
static volatile int stations, addressed;   // phones on the hotspot, and those that have an address from it
static char name[33], pass[16];
static unsigned needKb, freeKb;
static int64_t startedAt, joinedAt;
static TaskHandle_t task_h;
bool portal_force;                       // (`wifi phone force`: past the RAM check, to measure what it costs)
static volatile bool taskDone;
static esp_netif_t *ap;
static net_ap_t *nets;                   // PSRAM: the last scan
static volatile int nnets;

// ----- the RAM at each step -----

#define NSTEPS 20
typedef struct { const char *step; unsigned free, low, largest; } ram_t;
static ram_t *ramLog;
static int nram;
static unsigned lowSince;                // the lowest free internal RAM sampled since the hotspot began
static unsigned now_free(void) { return (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL); }
static void sample(void) { unsigned f = now_free(); if (f < lowSince) lowSince = f; }
static void ram(const char *step)
{
    sample();
    unsigned f = now_free(), lg = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (!ramLog) ramLog = heap_caps_calloc(NSTEPS, sizeof *ramLog, MALLOC_CAP_SPIRAM);
    if (ramLog && nram < NSTEPS) ramLog[nram++] = (ram_t){ step, f, lowSince, lg };
    ESP_LOGI(TAG, "ram: %s: internal free %u, lowest since start %u, largest %u", step, f, lowSince, lg);
}
void portal_ram_print(void)
{
    printf("@OK wifi ram %d steps\n", nram);
    for (int i = 0; i < nram && ramLog; i++)
        printf("@RAM %-28s free %6u lowest %6u largest %6u\n", ramLog[i].step, ramLog[i].free, ramLog[i].low, ramLog[i].largest);
}

// ----- the password and the AP -----

static char nonce[20];                   // the page's form carries it: a POST without it isn't from the page
const char *portal_nonce(void) { return nonce; }
static void make_pass(void)
{
    uint8_t r[8];
    esp_fill_random(r, sizeof r);
    for (int i = 0; i < 8; i++) snprintf(nonce + 2 * i, 3, "%02x", r[i]);
    static const char A[] = "abcdefghjkmnpqrstuvwxyz23456789";   // (no 0 o 1 l i: read off a small screen)
    const int na = (int)sizeof A - 1;
    int k = 0;
    while (k < 14) {
        if (k == 4 || k == 9) { pass[k++] = '-'; continue; }
        uint8_t r;
        esp_fill_random(&r, 1);
        if (r >= 256 - 256 % na) continue;                         // (no bias toward the first letters)
        pass[k++] = A[r % na];
    }
    pass[k] = 0;
}

static void on_ap(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT) { if (addressed < stations) addressed++; ESP_LOGI(TAG, "a phone got its address"); pm_kick(); return; }
    if (id == WIFI_EVENT_AP_STACONNECTED) { stations++; ESP_LOGI(TAG, "a phone joined"); pm_kick(); }
    else if (id == WIFI_EVENT_AP_STADISCONNECTED) { if (stations > 0) stations--; if (addressed > stations) addressed = stations; ESP_LOGI(TAG, "a phone left"); pm_kick(); }
}

static bool ap_up(void)
{
    if (!ap) ap = esp_netif_create_default_wifi_ap();
    if (!ap) return false;
    ram("the AP's interface made");
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED, on_ap, NULL);
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, on_ap, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_ap, NULL);
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) return false;
    ram("AP+STA mode");
    wifi_config_t c = { 0 };
    size_t ln = strlen(name) < sizeof c.ap.ssid ? strlen(name) : sizeof c.ap.ssid;
    memcpy(c.ap.ssid, name, ln);
    c.ap.ssid_len = (uint8_t)ln;
    memcpy(c.ap.password, pass, strlen(pass));
    c.ap.channel = 6;
    c.ap.authmode = WIFI_AUTH_WPA2_PSK;
    c.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    c.ap.max_connection = 1;                       // one phone (each one costs internal RAM)
    c.ap.pmf_cfg.capable = true;
    esp_err_t e = esp_wifi_set_config(WIFI_IF_AP, &c);
    memset(&c, 0, sizeof c);
    if (e != ESP_OK) return false;
    ram("the AP configured");
    // DHCP: this address as the DNS server and the captive portal's URL (phones open it as the sign-in page)
    esp_netif_ip_info_t ip;
    esp_netif_get_ip_info(ap, &ip);
    esp_err_t e1 = esp_netif_dhcps_stop(ap);
    uint8_t offer = 1;                              // (OFFER_DNS)
    esp_err_t e2 = esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof offer);
    esp_netif_dns_info_t dns = { 0 };
    dns.ip.u_addr.ip4.addr = ip.ip.addr;
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    esp_err_t e3 = esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &dns);
    // No captive-portal URI (DHCP option 114): phones read it as RFC 8908's API, which must answer JSON over HTTPS, and
    // an iPhone given this page there joined and showed nothing. Without it a phone runs its own check
    // (captive.apple.com, connectivitycheck…), every name resolves here and the check is sent to the page (302).
    esp_err_t e5 = esp_netif_dhcps_start(ap);
    ESP_LOGI(TAG, "DHCP on " IPSTR ": stop %s, dns offer %s, dns %s, start %s", IP2STR(&ip.ip), esp_err_to_name(e1),
             esp_err_to_name(e2), esp_err_to_name(e3), esp_err_to_name(e5));
    ram("DHCP and DNS offered");
    return true;
}

static void ap_down(void)
{
    esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED, on_ap);
    esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, on_ap);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_ap);
    // The AP's interface is kept for the next start: destroyed and made again in one boot, its DHCP server started
    // but answered no phone (an iPhone joined three times and never got an address). Only its DHCP server stops.
    if (ap) esp_netif_dhcps_stop(ap);
    esp_wifi_set_mode(WIFI_MODE_STA);
    stations = addressed = 0;
}

// ----- DNS: every A question answered with this device -----

static void dns_answer(int fd, uint32_t ip)
{
    uint8_t q[512];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    int n = recvfrom(fd, q, sizeof q, 0, (struct sockaddr *)&from, &fl);
    if (n < 12 || (q[2] & 0x80) || q[4] || q[5] != 1) return;  // (too short, an answer, or not one question)
    int at = 12;                                               // the question's name, to its end
    while (at < n && q[at]) { if (q[at] & 0xc0) return; at += q[at] + 1; }
    if (at + 5 > n) return;
    at++;
    int type = q[at] << 8 | q[at + 1];
    if ((q[at + 2] << 8 | q[at + 3]) != 1) return;             // (class IN only)
    {   // the name asked, for the log ("dns: A captive.apple.com"): what the phone does after it joins
        char nm[64]; int o = 0;
        for (int i = 12; i < at - 1 && o < (int)sizeof nm - 2; ) { int l = q[i++]; if (o) nm[o++] = '.';
            for (int k = 0; k < l && i < at - 1 && o < (int)sizeof nm - 1; k++) nm[o++] = (char)q[i++]; }
        nm[o] = 0;
        static int logged;                                     // (the first 60 a run: phones ask a lot)
        if (logged++ < 60) ESP_LOGI(TAG, "dns: %s %s", type == 1 ? "A" : type == 28 ? "AAAA" : type == 65 ? "HTTPS" : "other", nm);
    }
    at += 4;
    uint8_t r[512 + 16];
    memcpy(r, q, at);
    r[2] = 0x81; r[3] = 0x80;                                  // an answer, recursion available, no error
    r[4] = 0; r[5] = 1;                                        // one question
    r[6] = 0; r[7] = type == 1 ? 1 : 0;                        // an answer for A; none for AAAA and the rest
    memset(r + 8, 0, 4);
    int m = at;
    if (type == 1) {
        const uint8_t a[] = { 0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4 };
        memcpy(r + m, a, sizeof a); m += sizeof a;
        memcpy(r + m, &ip, 4); m += 4;
    }
    sendto(fd, r, m, 0, (struct sockaddr *)&from, fl);
}

// ----- HTTP: a few connections at once -----
//
// A phone opens several connections and leaves some idle (iPhones keep a spare one). Each connection has a slot and
// is read as its bytes come, so one that says nothing holds up no other, and DNS is answered between them. A request
// is answered once it's whole: the response with an exact Content-Length (HEAD: the headers alone), then the
// connection closes. A slot that hasn't got a whole request in CONN_S is closed.

#define CONNS 3                          // sockets: lwIP has 10 in all, and Wi-Fi, DNS, the listener and Link take some
#define CONN_S 2.0                       // a connection's time to send a whole request

typedef struct { int fd, n, want; int64_t at; char *buf; } conn_t;
static conn_t conns[CONNS];
static bool scanned;                     // a scan ran in this pass (seconds long): the slots' timeouts wait for the next

static void conn_close(conn_t *c, const char *why)
{
    if (c->fd < 0) return;
    if (why) ESP_LOGI(TAG, "http: closed after %lld ms: %s", (long long)((esp_timer_get_time() - c->at) / 1000), why);
    close(c->fd);
    c->fd = -1;
    c->n = 0; c->want = -1;
    if (c->buf) memset(c->buf, 0, REQ_CAP);                // (a password may have been in it)
}
static void conn_accept(int lfd)
{
    int fd = accept(lfd, NULL, NULL);
    if (fd < 0) return;
    conn_t *c = NULL, *oldest = &conns[0];
    for (int i = 0; i < CONNS; i++) {
        if (conns[i].fd < 0) { c = &conns[i]; break; }
        if (conns[i].at < oldest->at) oldest = &conns[i];
    }
    if (!c) { conn_close(oldest, "the oldest, for a new one"); c = oldest; }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    struct timeval tv = { 2, 0 };                              // (sending: the response goes out whole or not at all)
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    c->fd = fd; c->n = 0; c->want = -1; c->at = esp_timer_get_time();
}
/// Adds Content-Length to a response portal_respond made (it may have one already), and drops a HEAD's body.
static int framed(char *r, int m, int cap, bool head)
{
    char *eoh = strstr(r, "\r\n\r\n");
    if (!eoh) return m;
    int hl = (int)(eoh - r) + 4, body = m - hl;
    if (!strcasestr(r, "\r\ncontent-length:") || strcasestr(r, "\r\ncontent-length:") > eoh) {
        char cl[32];
        int k = snprintf(cl, sizeof cl, "Content-Length: %d\r\n", body);
        if (m + k >= cap) return m;                            // (no room: closing the connection still ends it)
        memmove(eoh + 2 + k, eoh + 2, m - (hl - 2));
        memcpy(eoh + 2, cl, k);
        m += k; hl += k;
    }
    return head ? hl : m;
}
static void conn_read(conn_t *c, char *resp)
{
    int k = recv(c->fd, c->buf + c->n, REQ_CAP - 1 - c->n, 0);
    if (k == 0) { conn_close(c, c->n ? "the phone closed it mid-request" : NULL); return; }
    if (k < 0) { if (errno != EAGAIN && errno != EWOULDBLOCK) conn_close(c, "a read failed"); return; }
    c->n += k;
    c->buf[c->n] = 0;
    char *end = strstr(c->buf, "\r\n\r\n");
    if (!end) {
        if (c->n >= REQ_CAP - 1) {
            static const char big[] = "HTTP/1.1 413 Payload Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
            send(c->fd, big, sizeof big - 1, 0);
            conn_close(c, "too big");
        }
        return;
    }
    if (c->want < 0) {
        int len = 0;
        const char *cl = strcasestr(c->buf, "\r\ncontent-length:");
        if (cl && cl < end) {                                  // digits only, counted up to a cap (no atoi overflow)
            const char *d = cl + 17;
            while (*d == ' ') d++;
            if (*d < '0' || *d > '9') len = REQ_CAP;           // (malformed: refused just below)
            for (; *d >= '0' && *d <= '9' && len < REQ_CAP; d++) len = len * 10 + (*d - '0');
            if (len > REQ_CAP) len = REQ_CAP;
        }
        c->want = (int)(end + 4 - c->buf) + len;
        if (c->want > REQ_CAP - 1) {                 // (a body that can't fit: the form's is under 300 bytes)
            static const char big[] = "HTTP/1.1 413 Payload Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
            send(c->fd, big, sizeof big - 1, 0);
            conn_close(c, "too big");
            return;
        }
    }
    if (c->n < c->want) return;
    {   // the request line, Host and User-Agent, never the body (a password may be in it)
        char line[96] = "", host[48] = "", ua[72] = "";
        const char *h = strcasestr(c->buf, "\r\nhost:"), *u = strcasestr(c->buf, "\r\nuser-agent:");
        sscanf(c->buf, "%95[^\r\n]", line);
        if (h) sscanf(h + 7, " %47[^\r\n]", host);
        if (u) sscanf(u + 13, " %71[^\r\n]", ua);
        char *q = strchr(line, '?'); if (q) *q = 0;             // (no query string either)
        ESP_LOGI(TAG, "http: %s (Host %s) after %lld ms; UA %s", line, host, (long long)((esp_timer_get_time() - c->at) / 1000), ua);
    }
    sample();
    c->buf[c->want] = 0;                                       // the request ends where it said: bytes after it (a body
    c->n = c->want;                                            // longer than declared, a pipelined request) are dropped
    int m = portal_respond(c->buf, c->n, resp, RESP_CAP);
    if (m >= RESP_CAP - 1) ESP_LOGW(TAG, "http: the response filled its %d bytes (cut)", RESP_CAP);
    m = framed(resp, m, RESP_CAP, !strncmp(c->buf, "HEAD ", 5));
    int fl = fcntl(c->fd, F_GETFL, 0);
    fcntl(c->fd, F_SETFL, fl & ~O_NONBLOCK);                   // (the response goes out with the send timeout)
    for (int off = 0; off < m;) { int w = send(c->fd, resp + off, m - off, 0); if (w <= 0) break; off += w; }
    memset(resp, 0, RESP_CAP);
    sample();
    conn_close(c, NULL);
}

static void scan_now(void)
{
    if (!nets) return;
    int k = net_scan(nets, PORTAL_NETS);
    nnets = k < 0 ? 0 : k;
    ram("networks scanned");
}

static void task(void *arg)
{
    lowSince = now_free();
    nram = 0;
    ram("before (Wi-Fi joined)");
    net_setup_begin();
    for (int i = 0; i < 40 && net_up(); i++) vTaskDelay(pdMS_TO_TICKS(50));
    vTaskDelay(pdMS_TO_TICKS(800));                            // (sockets of what was connected close)
    ram("the station left");
    unsigned f = now_free();
    if (f < NEED_START && !portal_force) {
        freeKb = f / 1024; needKb = (NEED_START + 1023) / 1024;
        ESP_LOGW(TAG, "not started: it needs %u KB of internal RAM free and there is %u KB", needKb, freeKb);
        state = HS_NO_RAM;
        memset(pass, 0, sizeof pass);
        net_setup_end();
        taskDone = true;
        vTaskSuspend(NULL);
    }
    nets = heap_caps_calloc(PORTAL_NETS, sizeof *nets, MALLOC_CAP_SPIRAM);
    char *req = heap_caps_calloc(CONNS, REQ_CAP, MALLOC_CAP_SPIRAM), *resp = heap_caps_malloc(RESP_CAP, MALLOC_CAP_SPIRAM);
    int dfd = -1, hfd = -1;
    bool ok = nets && req && resp && ap_up();
    if (ok) {
        scan_now();
        dfd = socket(AF_INET, SOCK_DGRAM, 0);
        hfd = socket(AF_INET, SOCK_STREAM, 0);
        // the hotspot's address only: not the station's network, which a join from the page reaches while this runs
        esp_netif_ip_info_t ai = { 0 };
        // (no address read: nothing binds, rather than every network the device is on)
        ok = esp_netif_get_ip_info(ap, &ai) == ESP_OK && ai.ip.addr;
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = ai.ip.addr };
        int one = 1;
        setsockopt(hfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        a.sin_port = htons(53);
        ok = ok && dfd >= 0 && bind(dfd, (struct sockaddr *)&a, sizeof a) == 0;
        a.sin_port = htons(80);
        ok = ok && hfd >= 0 && bind(hfd, (struct sockaddr *)&a, sizeof a) == 0 && listen(hfd, 4) == 0;
        ram("DNS and HTTP listening");
    }
    esp_netif_ip_info_t ip = { 0 };
    if (ap) esp_netif_get_ip_info(ap, &ip);
    if (!ok) { ESP_LOGE(TAG, "not started"); state = HS_FAILED; }
    else { state = HS_ON; pm_kick(); ESP_LOGI(TAG, "on: %s", name); }
    bool phoneSeen = false;
    for (int i = 0; i < CONNS; i++) { conns[i].fd = -1; conns[i].buf = req ? req + i * REQ_CAP : NULL; conns[i].want = -1; }
    while (ok && !stopAsked) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(dfd, &rd); FD_SET(hfd, &rd);
        int top = dfd > hfd ? dfd : hfd;
        for (int i = 0; i < CONNS; i++) if (conns[i].fd >= 0) { FD_SET(conns[i].fd, &rd); if (conns[i].fd > top) top = conns[i].fd; }
        struct timeval tv = { 0, 100000 };
        int r = select(top + 1, &rd, NULL, NULL, &tv);
        sample();
        if (stations && !phoneSeen) { phoneSeen = true; ram("a phone joined"); }
        if (r > 0 && FD_ISSET(dfd, &rd)) dns_answer(dfd, ip.ip.addr);
        for (int i = 0; i < CONNS; i++)
            if (conns[i].fd >= 0 && r > 0 && FD_ISSET(conns[i].fd, &rd)) {
                conn_read(&conns[i], resp);
                static bool once; if (!once) { once = true; ram("the page served"); }
            }
        if (r > 0 && FD_ISSET(hfd, &rd)) conn_accept(hfd);
        int64_t now = esp_timer_get_time();
        if (scanned) {                                         // (the scan took seconds: a request may have come meanwhile)
            scanned = false;
            for (int i = 0; i < CONNS; i++) if (conns[i].fd >= 0) conns[i].at = now;
        }
        for (int i = 0; i < CONNS; i++)
            if (conns[i].fd >= 0 && now - conns[i].at > (int64_t)(CONN_S * 1e6)) conn_close(&conns[i], conns[i].n ? "the request never came whole" : "it sent nothing");
        if (joinSeen) {
            net_try_t t = net_try_state(NULL, NULL);
            if (t == NET_TRY_OK && !joinedAt) { joinedAt = esp_timer_get_time(); ram("joined from the page"); }
            if (t == NET_TRY_FAILED) { joinSeen = false; ram("a join failed"); }
        }
    }
    if (state == HS_ON) state = HS_STOPPING;
    for (int i = 0; i < CONNS; i++) conn_close(&conns[i], NULL);
    if (dfd >= 0) close(dfd);
    if (hfd >= 0) close(hfd);
    ap_down();
    net_setup_end();
    vTaskDelay(pdMS_TO_TICKS(500));
    ram("stopped");
    ESP_LOGI(TAG, "lowest internal RAM free while it ran: %u", lowSince);
    if (req) { memset(req, 0, CONNS * REQ_CAP); heap_caps_free(req); }
    heap_caps_free(resp);
    heap_caps_free(nets); nets = NULL; nnets = 0;
    memset(pass, 0, sizeof pass);
    taskDone = true;
    vTaskSuspend(NULL);
}

bool portal_start(void)
{
    if (state == HS_STARTING || state == HS_ON || state == HS_STOPPING || task_h) return false;
    snprintf(name, sizeof name, "%s", link_device_name());
    make_pass();
    stopAsked = joinSeen = false; taskDone = false; stations = addressed = 0; joinedAt = 0;
    startedAt = esp_timer_get_time();
    state = HS_STARTING;
    if (xTaskCreatePinnedToCoreWithCaps(task, "hotspot", 6144, NULL, 4, &task_h, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
        task_h = NULL; state = HS_FAILED; memset(pass, 0, sizeof pass);
        return false;
    }
    return true;
}

void portal_stop(void) { if (task_h) stopAsked = true; }
bool portal_busy(void) { return state == HS_STARTING || state == HS_ON || state == HS_STOPPING || task_h; }

void portal_frame(void)
{
    if (task_h && taskDone) {
        vTaskDeleteWithCaps(task_h);
        task_h = NULL;
        if (state != HS_NO_RAM && state != HS_FAILED) state = HS_OFF;
    }
    if (state == HS_ON && esp_timer_get_time() - startedAt > (int64_t)PORTAL_LIMIT_S * 1000000) { ESP_LOGI(TAG, "10 minutes: stopping"); portal_stop(); }
    if (state == HS_ON && joinedAt && esp_timer_get_time() - joinedAt > 5000000) portal_stop();   // joined: the page has said so
}

void portal_info(hs_info_t *i)
{
    memset(i, 0, sizeof *i);
    i->state = state;
    snprintf(i->ssid, sizeof i->ssid, "%s", name);
    if (state == HS_ON || state == HS_STARTING) snprintf(i->pass, sizeof i->pass, "%s", pass);
    i->stations = addressed;            // (a phone counts once it has an address: joined without one, it can't reach the page)
    i->free_kb = freeKb; i->need_kb = needKb;
    float left = PORTAL_LIMIT_S - (esp_timer_get_time() - startedAt) / 1e6f;
    i->left = left < 0 ? 0 : left;
}

const char *portal_name(void) { return name; }
const char *portal_base(void) { return "http://192.168.4.1"; }
int portal_networks(net_ap_t *out, int max)
{
    int n = nets ? nnets : 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) out[i] = nets[i];
    return n;
}
void portal_rescan(void) { scan_now(); scanned = true; }      // (asked by the page: on this task)
void portal_joining(void) { joinSeen = true; pm_kick(); }
