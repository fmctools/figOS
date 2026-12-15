// figOS Link's DNS-SD on the board (RFC 6762/6763), as small as Link needs it, instead of the mdns component (its
// statics cost ~2 KB of internal RAM for good): a responder that runs only while a pairing window is open
// (_figlink-pair._tcp: PTR, SRV, TXT and the A record), and a one-shot query for _figlink._tcp when a host's cached
// address fails. Sockets only while used; buffers on the network task's stack (PSRAM). Every read is bounds-checked:
// these are packets from anyone on the LAN.
#include "lk_mdns.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "link-mdns";

#define MDNS_PORT 5353
#define MDNS_GROUP 0xFB0000E0            // 224.0.0.251, network order on a little-endian CPU
#define T_A 1
#define T_PTR 12
#define T_TXT 16
#define T_SRV 33
#define T_ANY 255
#define PKT 1200

// ----- writing -----

typedef struct { uint8_t *b; int n, cap; bool bad; } wr_t;
static void put8(wr_t *w, uint8_t v) { if (w->n + 1 > w->cap) { w->bad = true; return; } w->b[w->n++] = v; }
static void put16(wr_t *w, uint16_t v) { put8(w, (uint8_t)(v >> 8)); put8(w, (uint8_t)v); }
static void put32(wr_t *w, uint32_t v) { put16(w, (uint16_t)(v >> 16)); put16(w, (uint16_t)v); }
static void putbytes(wr_t *w, const void *p, int n) { if (w->n + n > w->cap) { w->bad = true; return; } memcpy(w->b + w->n, p, (size_t)n); w->n += n; }
// a name from dot-separated labels, the first of which may hold dots or spaces (an instance name), never compressed
static void putname(wr_t *w, const char *first, const char *rest)
{
    if (first) { int l = (int)strlen(first); if (l > 63) l = 63; put8(w, (uint8_t)l); putbytes(w, first, l); }
    for (const char *s = rest; s && *s;) {
        const char *d = strchr(s, '.');
        int l = d ? (int)(d - s) : (int)strlen(s);
        if (l > 63) { w->bad = true; return; }
        put8(w, (uint8_t)l); putbytes(w, s, l);
        s += l + (d ? 1 : 0);
    }
    put8(w, 0);
}
static void rr(wr_t *w, const char *first, const char *rest, uint16_t type, bool flush, uint32_t ttl)
{
    putname(w, first, rest);
    put16(w, type); put16(w, flush ? 0x8001 : 1); put32(w, ttl);
}

// ----- reading -----

typedef struct { const uint8_t *b; int n, at; bool bad; } rd_t;
static int get8(rd_t *r) { if (r->at + 1 > r->n) { r->bad = true; return 0; } return r->b[r->at++]; }
static int get16(rd_t *r) { int a = get8(r); return a << 8 | get8(r); }
static uint32_t get32(rd_t *r) { uint32_t a = (uint32_t)get16(r); return a << 16 | (uint32_t)get16(r); }
// a name into out ("label.label."), following compression pointers (at most 16 jumps); returns false when malformed
static bool getname(rd_t *r, char *out, int cap)
{
    int at = r->at, jumps = 0, o = 0;
    bool jumped = false;
    for (;;) {
        if (at >= r->n) return r->bad = true, false;
        int l = r->b[at];
        if ((l & 0xC0) == 0xC0) {
            if (at + 1 >= r->n || ++jumps > 16) return r->bad = true, false;
            int to = (l & 0x3F) << 8 | r->b[at + 1];
            if (!jumped) r->at = at + 2;
            jumped = true;
            at = to;
            continue;
        }
        if (l & 0xC0) return r->bad = true, false;
        at++;
        if (l == 0) break;
        if (at + l > r->n || o + l + 2 > cap) return r->bad = true, false;
        memcpy(out + o, r->b + at, (size_t)l);
        o += l; out[o++] = '.';
        at += l;
    }
    out[o] = 0;
    if (!jumped) r->at = at;
    return true;
}

static bool name_is(const char *got, const char *want)   // case-insensitive, "a.b.local." against "a.b.local"
{
    size_t lw = strlen(want), lg = strlen(got);
    return lg == lw + 1 && got[lw] == '.' && !strncasecmp(got, want, lw);
}

// ----- the responder: the pairing window's _figlink-pair._tcp -----

static int rsock = -1;
static char rInstance[32], rHost[32], rFp[17];
static uint16_t rPort;
static uint32_t rIp;

// legacy: a query from a port other than 5353 (RFC 6762 §6.7): the answer repeats its id and its question
static int answer(uint8_t *b, int cap, bool ptr, bool srvtxt, bool a, uint16_t id, const uint8_t *question, int qlen)
{
    wr_t w = { b, 0, cap, false };
    char host[48];
    snprintf(host, sizeof host, "%s.local", rHost);
    int n = (ptr ? 1 : 0) + (srvtxt ? 2 : 0) + (a ? 1 : 0);
    put16(&w, id); put16(&w, 0x8400); put16(&w, question ? 1 : 0); put16(&w, (uint16_t)n); put16(&w, 0); put16(&w, 0);
    if (question) putbytes(&w, question, qlen);
    if (ptr) {
        rr(&w, NULL, "_figlink-pair._tcp.local", T_PTR, false, 120);
        int at = w.n; put16(&w, 0);
        putname(&w, rInstance, "_figlink-pair._tcp.local");
        uint16_t len = (uint16_t)(w.n - at - 2); w.b[at] = (uint8_t)(len >> 8); w.b[at + 1] = (uint8_t)len;
    }
    if (srvtxt) {
        rr(&w, rInstance, "_figlink-pair._tcp.local", T_SRV, true, 120);
        int at = w.n; put16(&w, 0);
        put16(&w, 0); put16(&w, 0); put16(&w, rPort);
        putname(&w, NULL, host);
        uint16_t len = (uint16_t)(w.n - at - 2); w.b[at] = (uint8_t)(len >> 8); w.b[at + 1] = (uint8_t)len;
        rr(&w, rInstance, "_figlink-pair._tcp.local", T_TXT, true, 120);
        char fp[24];
        int fl = snprintf(fp, sizeof fp, "fp=%s", rFp);
        put16(&w, (uint16_t)(1 + 3 + 1 + fl));
        put8(&w, 3); putbytes(&w, "v=1", 3);
        put8(&w, (uint8_t)fl); putbytes(&w, fp, fl);
    }
    if (a) {
        rr(&w, NULL, host, T_A, true, 120);
        put16(&w, 4); putbytes(&w, &rIp, 4);
    }
    return w.bad ? -1 : w.n;
}

static void send_to_group(int s, const uint8_t *b, int n)
{
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(MDNS_PORT), .sin_addr.s_addr = MDNS_GROUP };
    sendto(s, b, (size_t)n, 0, (struct sockaddr *)&to, sizeof to);
}

bool lk_mdns_advertise(const char *instance, const char *hostname, uint16_t port, const char *fp, uint32_t ip)
{
    lk_mdns_stop();
    snprintf(rInstance, sizeof rInstance, "%s", instance);
    snprintf(rHost, sizeof rHost, "%s", hostname);
    snprintf(rFp, sizeof rFp, "%s", fp);
    rPort = port; rIp = ip;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return false;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(MDNS_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    struct ip_mreq m = { .imr_multiaddr.s_addr = MDNS_GROUP, .imr_interface.s_addr = ip };
    uint8_t ttl = 255;
    if (bind(s, (struct sockaddr *)&a, sizeof a) || setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m)) {
        ESP_LOGW(TAG, "no multicast (%d)", errno);
        close(s);
        return false;
    }
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    int ttl_u = 255;                     // unicast answers too: mDNSResponder ignores a response whose IP TTL isn't 255
    setsockopt(s, IPPROTO_IP, IP_TTL, &ttl_u, sizeof ttl_u);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    rsock = s;
    uint8_t b[PKT];
    int n = answer(b, sizeof b, true, true, true, 0, NULL, 0);   // announce it once
    if (n > 0) send_to_group(s, b, n);
    return true;
}

int lk_mdns_fd(void) { return rsock; }

void lk_mdns_poll(void)
{
    if (rsock < 0) return;
    uint8_t b[PKT];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    int n = (int)recvfrom(rsock, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
    if (n < 12) return;
    rd_t r = { b, n, 0, false };
    uint16_t qid = (uint16_t)get16(&r);
    int flags = get16(&r), qd = get16(&r);
    get16(&r); get16(&r); get16(&r);
    if (flags & 0x8000) return;          // a response, not a query
    int q0 = r.at, q1 = r.at;            // the first question's bytes (for a legacy answer)
    bool ptr = false, srv = false, a = false, unicast = false;
    char name[256], host[48];
    snprintf(host, sizeof host, "%s.local", rHost);
    for (int i = 0; i < qd && i < 16 && !r.bad; i++) {
        if (!getname(&r, name, sizeof name)) return;
        int t = get16(&r), c = get16(&r);
        if (c & 0x8000) unicast = true;
        if ((t == T_PTR || t == T_ANY) && name_is(name, "_figlink-pair._tcp.local")) ptr = srv = a = true;
        char inst[96];
        snprintf(inst, sizeof inst, "%s._figlink-pair._tcp.local", rInstance);
        if ((t == T_SRV || t == T_TXT || t == T_ANY) && name_is(name, inst)) srv = a = true;
        if ((t == T_A || t == T_ANY) && name_is(name, host)) a = true;
        if (i == 0) q1 = r.at;
    }
    if (r.bad || !(ptr || srv || a)) return;
    uint8_t out[PKT];
    bool legacy = ntohs(from.sin_port) != MDNS_PORT;
    // a legacy question is copied only when it was written without compression (the usual case)
    bool plain = legacy && q1 > q0 && memchr(b + q0, 0xC0, (size_t)(q1 - q0)) == NULL;
    int m = answer(out, sizeof out, ptr, srv, a, legacy ? qid : 0, plain ? b + q0 : NULL, plain ? q1 - q0 : 0);
    if (m <= 0) return;
    // a legacy query or one asking for unicast: answer the asker; else the group
    if (unicast || legacy) sendto(rsock, out, (size_t)m, 0, (struct sockaddr *)&from, sizeof from);
    else send_to_group(rsock, out, m);
}

void lk_mdns_stop(void)
{
    if (rsock < 0) return;
    // a goodbye: the same records with TTL 0 would be polite; the PTR's 2-minute TTL ends it anyway
    close(rsock);
    rsock = -1;
}

// ----- the one-shot query: _figlink._tcp, the hosts whose TXT fp matches -----

typedef struct { char inst[128]; char target[128]; uint16_t port; bool fp_ok, have_srv; } cand_t;

int lk_mdns_find(const char *fp, uint32_t *ips, uint16_t *ports, int max, int ms)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = 0, .sin_addr.s_addr = htonl(INADDR_ANY) };
    bind(s, (struct sockaddr *)&a, sizeof a);     // a legacy unicast query (RFC 6762 §6.7): answers come to this port
    uint8_t b[PKT];
    wr_t w = { b, 0, sizeof b, false };
    put16(&w, 0x6c6b); put16(&w, 0); put16(&w, 1); put16(&w, 0); put16(&w, 0); put16(&w, 0);
    putname(&w, NULL, "_figlink._tcp.local");
    put16(&w, T_PTR); put16(&w, 1);
    send_to_group(s, b, w.n);
    cand_t c[6];
    int nc = 0;
    struct { char name[128]; uint32_t ip; } addr[6];
    int na = 0;
    int64_t until = esp_timer_get_time() + (int64_t)ms * 1000;
    while (esp_timer_get_time() < until) {
        fd_set rs; FD_ZERO(&rs); FD_SET(s, &rs);
        struct timeval tv = { 0, 100000 };
        if (select(s + 1, &rs, NULL, NULL, &tv) <= 0) continue;
        int n = (int)recv(s, b, sizeof b, 0);
        if (n < 12) continue;
        rd_t r = { b, n, 0, false };
        get16(&r);
        int flags = get16(&r), qd = get16(&r), an = get16(&r), ns = get16(&r), ar = get16(&r);
        if (!(flags & 0x8000)) continue;
        char name[256];
        for (int i = 0; i < qd && !r.bad; i++) { getname(&r, name, sizeof name); get16(&r); get16(&r); }
        for (int i = 0; i < an + ns + ar && i < 32 && !r.bad; i++) {
            if (!getname(&r, name, sizeof name)) break;
            int t = get16(&r);
            get16(&r); get32(&r);
            int len = get16(&r), end = r.at + len;
            if (r.bad || end > r.n) break;
            if (t == T_PTR && name_is(name, "_figlink._tcp.local")) {
                char inst[256];
                if (getname(&r, inst, sizeof inst) && nc < 6) {
                    int k;
                    for (k = 0; k < nc; k++) if (!strcmp(c[k].inst, inst)) break;
                    if (k == nc && strlen(inst) < sizeof c[0].inst) { memset(&c[nc], 0, sizeof c[nc]); snprintf(c[nc].inst, sizeof c[nc].inst, "%s", inst); nc++; }
                }
            } else if (t == T_SRV || t == T_TXT) {
                int k;
                for (k = 0; k < nc; k++) if (!strcasecmp(c[k].inst, name)) break;
                if (k == nc && nc < 6 && strlen(name) < sizeof c[0].inst) { memset(&c[nc], 0, sizeof c[nc]); snprintf(c[nc].inst, sizeof c[nc].inst, "%s", name); nc++; }
                if (k < nc && t == T_SRV) {
                    get16(&r); get16(&r);
                    c[k].port = (uint16_t)get16(&r);
                    char tg[256];
                    if (getname(&r, tg, sizeof tg) && strlen(tg) < sizeof c[k].target) { snprintf(c[k].target, sizeof c[k].target, "%s", tg); c[k].have_srv = true; }
                } else if (k < nc) {
                    while (r.at < end && !r.bad) {                 // TXT strings: fp=…
                        int l = get8(&r);
                        if (r.at + l > end) { r.bad = true; break; }
                        if (l == 19 && !memcmp(r.b + r.at, "fp=", 3) && !memcmp(r.b + r.at + 3, fp, 16)) c[k].fp_ok = true;
                        r.at += l;
                    }
                }
            } else if (t == T_A && len == 4 && na < 6 && strlen(name) < sizeof addr[0].name) {
                snprintf(addr[na].name, sizeof addr[na].name, "%s", name);
                memcpy(&addr[na].ip, r.b + r.at, 4);
                na++;
            }
            r.at = end;
        }
    }
    close(s);
    int found = 0;
    for (int k = 0; k < nc && found < max; k++) {
        if (!c[k].fp_ok || !c[k].have_srv) continue;
        for (int i = 0; i < na; i++)
            if (!strcasecmp(addr[i].name, c[k].target)) { ips[found] = addr[i].ip; ports[found++] = c[k].port; break; }
    }
    return found;
}
