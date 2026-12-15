// figOS Link's network task (link_int.h): TCP, the protocol's state machines (lk_proto.c) and DNS-SD, for the board
// (lwIP sockets, ESP-IDF's mdns component) and for `figos sim --link` (POSIX sockets, mDNSResponder's dns_sd). The
// frame loop sends commands and gets events through two queues; buffers are in PSRAM. Nothing here writes flash:
// the frame loop stores what pairing yields (secret.h).
//
// The task runs its own loop: a select() over its sockets (10 ms on the board; on the host harness, which runs one
// task at a time, a non-blocking poll and a short delay, so the simulator's frames keep going).
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fig_os.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "link_int.h"
#include "lk_crypto.h"
#include "net.h"
#include "pm.h"

#ifdef HOST
#include <arpa/inet.h>
#include <dns_sd.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "lk_mdns.h"
#endif

static const char *TAG = "link-net";

#ifdef HOST
bool host_link_fake = false;             // (link_fake.c, the scenario's network, says true)
#endif

#define CONNECT_S 6.0                    // a cached address that doesn't answer in this long: ask DNS-SD (lwIP sends the SYN
                                         // again at 1.5 and 4.5 s: two lost on a weak link don't fail the dial)
#define HANDSHAKE_S 8.0                  // the IK handshake and HELLO take 0.3 s on the LAN; on a link losing a quarter of its
                                         // packets TCP's retries stretch them past 3 s, where this used to give up
#define OBUF_CAP (2 * (2 + LK_RECORD_MAX) + 512)   // a session's records not yet taken by TCP: two whole ones and the small ones
#define OBUF_ROOM (2 + LK_RECORD_MAX + 256)        // a frame from the frame loop goes in only with this much free (pings and pongs keep the rest)
#define FQ_CAP 12                                  // a session's frames from the frame loop waiting for OBUF_ROOM (encoded, PSRAM)
// the keepalive (SPEC §5.4): a ping after 3 s of our own silence, which the host answers; nothing from the host for 30 s
// (or TCP taking nothing for 30 s) and the session is dead: closed, and dialled again while it's wanted. The host pings
// too (after 4 s) and closes a device silent for 35 s. At 10 s a weak link's gaps (TCP backing off 1, 2, 4, 8 s on a
// lost packet) ended sessions that would have come back, and each new one cost a handshake on the same weak link.
#define PING_S 3.0
#define DEAD_S 30.0
#define PROBE_S 0.8                      // a ping (ICMP echo) to the Mac or the router answers within this, or doesn't
#define SESSION_MAX_S 3600.0             // a fresh handshake every hour (§5.4)
#define PAIR_STEP_S 10.0

typedef struct {
    bool used;
    int slot, fd, st;                    // st: CS_*
    double t0, last_rx, last_tx, last_ping;
    uint32_t ip;
    uint16_t port;
    uint8_t pub[32];
    char fp[17];
    bool mdns_tried, got_reply;
    bool reset;                          // a dial was refused with a reset: the Mac is up, nothing listens on that port
    bool wake;                           // a wake attempt: a Wake-on-LAN packet if the Mac doesn't answer
    uint8_t mac[6];
    double dial_at;                      // for the log: when it dialled, and how long the IK computation took
    float hs_ms;
    uint32_t cand_ip[4];                 // addresses DNS-SD gave (an old registration may linger: each is tried)
    uint16_t cand_port[4];
    int ncand;
    char *hello;
    int hello_len;
    lk_sess_t *s;
    uint8_t *rbuf;
    int rlen;
    uint8_t *obuf;                       // sealed records (with their 2-byte lengths) TCP hasn't taken yet: a full send buffer is
    int olen, ooff;                      // backpressure, never a reason to close; bytes ooff…olen go out when the socket is writable
    double out_at;                       // when TCP last took bytes of it (or it became non-empty): a stall past DEAD_S closes
    double full_at;                      // when TCP's send buffer was first found full in this backlog (0: not), for the log
    int full_bytes;                      // the most that waited in obuf meanwhile
    bool broken;                         // a send failed (not EAGAIN), or obuf overflowed: the session goes on the next step
    struct { void *d; int n; } fq[FQ_CAP];   // its frames from the frame loop not yet sealed (a backlog of its own: other
    int fq_h, fq_n;                      // sessions' frames and every other command go on meanwhile)
} conn_t;
enum { CS_CONNECT, CS_HANDSHAKE, CS_HELLO, CS_OPEN };

typedef struct {
    bool open;
    int lfd, cfd;
    uint32_t peer_ip;
    lk_pair_t *p;
    uint8_t *rbuf;
    int rlen;
    double step_at;
    char info[128];
    lk_pair_state_t last;
    bool last_conf;
    uint32_t attempt;                    // bumps with each accepted connection, so an Allow reaches only the attempt it was shown
} pairing_t;

static uint8_t priv[32];
static QueueHandle_t cmdq, evq;
static conn_t *conns;                    // LK_MAX_SESS, PSRAM
static pairing_t *pr;                    // PSRAM

static double tnow(void) { return esp_timer_get_time() / 1e6; }
static volatile int fq_most;             // the longest session backlog now (link_net_room, read by the frame loop)
static void *ps(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM); }

static void post(link_ev_t e)
{
    if (xQueueSend(evq, &e, pdMS_TO_TICKS(50)) != pdTRUE) { if (e.data) heap_caps_free(e.data); ESP_LOGW(TAG, "event queue full"); }
    else pm_kick();                      // the frame loop takes it now, also while it sleeps with the screen off (pm.h)
}

void link_net_cmd(const link_cmd_t *c)
{
    if (!cmdq || xQueueSend(cmdq, c, 0) != pdTRUE) { if (c->data) heap_caps_free(c->data); ESP_LOGW(TAG, "command queue full"); }
}

bool link_net_poll(link_ev_t *e) { return evq && xQueueReceive(evq, e, 0) == pdTRUE; }
int link_net_room(void)                  // 4 of the queue kept for the rest; less while a session's TCP is backed up
{
    int n = cmdq ? (int)uxQueueSpacesAvailable(cmdq) - 4 : 0, f = FQ_CAP - fq_most;
    if (f < n) n = f;
    return n > 0 ? n : 0;
}

// ----- sockets -----

static void nonblock(int fd) { int fl = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, fl | O_NONBLOCK); }

// pairing's records (2-byte length + bytes), a few hundred bytes each and one at a time: a short wait for buffer space
// is enough. Sessions don't use this: their records go through the session's own buffer (conn_flush)
static bool write_all(int fd, const uint8_t *b, size_t n)
{
    double t0 = tnow();
    while (n) {
        ssize_t k = send(fd, b, n, 0);
        if (k > 0) { b += k; n -= (size_t)k; continue; }
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && tnow() - t0 < 0.5) { vTaskDelay(1); continue; }
        return false;
    }
    return true;
}
static bool send_record(int fd, const uint8_t *r, size_t n)
{
    uint8_t h[2] = { (uint8_t)(n >> 8), (uint8_t)n };
    if (fd >= 0 && write_all(fd, h, 2) && write_all(fd, r, n)) return true;
    ESP_LOGW(TAG, "a record didn't go out: closing");
    return false;
}

// reads what's there into rbuf; then hands out whole records. Returns −1 when the peer closed or erred.
static int fill(int fd, uint8_t *rbuf, int *rlen)
{
    int cap = 2 + LK_RECORD_MAX - *rlen;
    if (cap <= 0) return -1;
    ssize_t k = recv(fd, rbuf + *rlen, (size_t)cap, 0);
    if (k == 0) { errno = 0; return -1; }       // (an orderly close: errno 0)
    if (k < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
    *rlen += (int)k;
    return (int)k;
}
// the next whole record in rbuf (its length; 0: none yet; −1: a bad length)
static int next_record(uint8_t *rbuf, int *rlen, uint8_t **rec)
{
    if (*rlen < 2) return 0;
    int n = rbuf[0] << 8 | rbuf[1];
    if (n == 0 || n > LK_RECORD_MAX) return -1;
    if (*rlen < 2 + n) return 0;
    *rec = rbuf + 2;
    return n;
}
static void consume(uint8_t *rbuf, int *rlen, int n) { memmove(rbuf, rbuf + 2 + n, (size_t)(*rlen - 2 - n)); *rlen -= 2 + n; }

static uint32_t my_ip(void)
{
#ifdef HOST
    struct ifaddrs *ifs, *i;
    uint32_t ip = 0;
    if (getifaddrs(&ifs)) return 0;
    for (i = ifs; i && !ip; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK))
            ip = ((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr;
    freeifaddrs(ifs);
    return ip;
#else
    esp_netif_ip_info_t info;
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    return n && esp_netif_get_ip_info(n, &info) == ESP_OK ? info.ip.addr : 0;
#endif
}

// ----- DNS-SD -----

#ifdef HOST
static DNSServiceRef adv;
static void mdns_advertise(const char *instance, uint16_t port, const char *fp)
{
    TXTRecordRef t;
    TXTRecordCreate(&t, 0, NULL);
    TXTRecordSetValue(&t, "v", 1, "1");
    TXTRecordSetValue(&t, "fp", (uint8_t)strlen(fp), fp);
    if (DNSServiceRegister(&adv, 0, 0, instance, "_figlink-pair._tcp", NULL, NULL, htons(port), TXTRecordGetLength(&t), TXTRecordGetBytesPtr(&t), NULL, NULL) != kDNSServiceErr_NoError)
        adv = NULL;
    TXTRecordDeallocate(&t);
}
static void mdns_stop(void) { if (adv) { DNSServiceRefDeallocate(adv); adv = NULL; } }

typedef struct { char names[8][64]; int n; char host[256]; uint16_t port; bool fp_ok, resolved; const char *fp; } browse_t;
static void browse_cb(DNSServiceRef r, DNSServiceFlags f, uint32_t ifi, DNSServiceErrorType e, const char *name, const char *type, const char *dom, void *ctx)
{
    browse_t *b = ctx;
    if (!e && (f & kDNSServiceFlagsAdd) && b->n < 8) snprintf(b->names[b->n++], 64, "%s", name);
}
static void resolve_cb(DNSServiceRef r, DNSServiceFlags f, uint32_t ifi, DNSServiceErrorType e, const char *full, const char *host, uint16_t port,
                       uint16_t tl, const unsigned char *txt, void *ctx)
{
    browse_t *b = ctx;
    b->resolved = true;
    if (e) return;
    uint8_t vl = 0;
    const void *v = TXTRecordGetValuePtr(tl, txt, "fp", &vl);
    b->fp_ok = v && vl == 16 && !memcmp(v, b->fp, 16);
    snprintf(b->host, sizeof b->host, "%s", host);
    b->port = ntohs(port);
}
static void pump(DNSServiceRef r, double secs, bool *until)
{
    int fd = DNSServiceRefSockFD(r);
    double t0 = tnow();
    while (tnow() - t0 < secs && !(until && *until)) {
        fd_set s; FD_ZERO(&s); FD_SET(fd, &s);
        struct timeval tv = { 0, 50000 };
        if (select(fd + 1, &s, NULL, NULL, &tv) > 0) DNSServiceProcessResult(r);
    }
}
// the host apps with this fingerprint on the LAN (an old registration may linger): up to max addresses and ports
static int mdns_find(const char *fp, uint32_t *ips, uint16_t *ports, int max)
{
    browse_t b = { .fp = fp };
    DNSServiceRef br;
    int found = 0;
    if (DNSServiceBrowse(&br, 0, 0, "_figlink._tcp", NULL, browse_cb, &b)) return 0;
    pump(br, 1.0, NULL);
    DNSServiceRefDeallocate(br);
    for (int i = 0; i < b.n && found < max; i++) {
        DNSServiceRef rr;
        b.resolved = b.fp_ok = false;
        if (DNSServiceResolve(&rr, 0, 0, b.names[i], "_figlink._tcp", "local.", resolve_cb, &b)) continue;
        pump(rr, 1.0, &b.resolved);
        DNSServiceRefDeallocate(rr);
        if (!b.fp_ok) continue;
        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res;
        if (getaddrinfo(b.host, NULL, &hints, &res)) continue;
        ips[found] = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
        freeaddrinfo(res);
        ports[found++] = b.port;
    }
    return found;
}
#else
// the board: lk_mdns.c (a responder only while the window is open, a one-shot query; no mdns component)
static void mdns_advertise(const char *instance, uint16_t port, const char *fp)
{
    char host[24];
    snprintf(host, sizeof host, "figos-%.4s", fp);
    for (char *c = host; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
    lk_mdns_advertise(instance, host, port, fp, my_ip());
}
static void mdns_stop(void) { lk_mdns_stop(); }
static int mdns_find(const char *fp, uint32_t *ips, uint16_t *ports, int max) { return lk_mdns_find(fp, ips, ports, max, 1500); }
#endif

// ----- what's wrong when a host can't be reached: the Mac, the router, the network -----

// This device's address and netmask (network order), and its router
static void here(uint32_t *ip, uint32_t *mask, uint32_t *gw)
{
#ifdef HOST
    *ip = *mask = *gw = 0;
    struct ifaddrs *ifs, *i;
    if (getifaddrs(&ifs)) return;
    for (i = ifs; i && !*ip; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK) && i->ifa_netmask) {
            *ip = ((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr;
            *mask = ((struct sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr;
        }
    freeifaddrs(ifs);
#else
    net_addr(ip, mask, gw);
#endif
}

static uint16_t csum(const uint8_t *b, int n)
{
    uint32_t s = 0;
    for (int i = 0; i + 1 < n; i += 2) s += (uint32_t)(b[i] << 8 | b[i + 1]);
    if (n & 1) s += (uint32_t)(b[n - 1] << 8);
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}

// An ICMP echo to ip, answered within PROBE_S (three tries). On the board a raw socket (lwIP); in `figos sim --link`
// an unprivileged ICMP datagram socket (macOS). −1: no socket to ask with (unknown).
static int icmp_probe(uint32_t ip)
{
    if (!ip) return -1;
#ifdef HOST
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
#else
    int fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
#endif
    if (fd < 0) return -1;
    nonblock(fd);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = ip };
    static uint16_t seq;
    uint16_t id = (uint16_t)(esp_timer_get_time() & 0xffff);
    int got = 0;
    double t0 = tnow();
    for (int k = 0; k < 3 && !got; k++) {
        uint8_t p[16] = { 8, 0, 0, 0, (uint8_t)(id >> 8), (uint8_t)id, 0, 0, 'f', 'i', 'g', 'l', 'i', 'n', 'k', '!' };
        uint16_t sq = ++seq;
        p[6] = (uint8_t)(sq >> 8); p[7] = (uint8_t)sq;
        uint16_t c = csum(p, sizeof p);
        p[2] = (uint8_t)(c >> 8); p[3] = (uint8_t)c;
        sendto(fd, p, sizeof p, 0, (struct sockaddr *)&to, sizeof to);
        double until = t0 + PROBE_S * (k + 1) / 3.0;
        while (!got && tnow() < until) {
            fd_set r; FD_ZERO(&r); FD_SET(fd, &r);
            struct timeval tv = { 0, 30000 };
            if (select(fd + 1, &r, NULL, NULL, &tv) <= 0) continue;
            uint8_t b[128];
            struct sockaddr_in from; socklen_t fl = sizeof from;
            ssize_t n = recvfrom(fd, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
            if (n <= 0 || from.sin_addr.s_addr != ip) continue;
            int at = (b[0] >> 4) == 4 ? (b[0] & 15) * 4 : 0;          // (an IP header in front of it, or not)
            if (n >= at + 8 && b[at] == 0) got = 1;                   // an echo reply from it
        }
    }
    close(fd);
    return got;
}

// Wake-on-LAN: the magic packet (6 × 0xff, then the Mac's hardware address 16 times) to the network's broadcast address
static void wake_on_lan(const uint8_t mac[6], uint32_t ip, uint32_t mask)
{
    static const uint8_t none[6];
    if (!memcmp(mac, none, 6)) return;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    uint8_t p[102];
    memset(p, 0xff, 6);
    for (int i = 0; i < 16; i++) memcpy(p + 6 + i * 6, mac, 6);
    uint32_t bc[2] = { (ip & mask) | ~mask, 0xffffffff };
    for (int k = 0; k < 2; k++) {
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = bc[k] };
        sendto(fd, p, sizeof p, 0, (struct sockaddr *)&to, sizeof to);
    }
    close(fd);
    ESP_LOGI(TAG, "sent Wake-on-LAN to %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

// What a host's last failures found, per host slot (PSRAM): a failure like the last one within DIAG_KEEP_S isn't
// looked into again (DNS-SD and the pings block this task for up to 3 s, and while one of its apps is in front the
// frame loop redials every 3-5 s: the other session and the pairing window must keep being served)
#define DIAG_KEEP_S 30.0
typedef struct { double at, mdns_at; int reason; } diag_t;
static diag_t *dcache;                   // LK_MAX_HOSTS
static struct { int join; uint32_t gw; bool answered; int fails; } router;   // the router, since this Wi-Fi join

static bool others_busy(const conn_t *c)
{
    if (pr && pr->open) return true;
    for (int i = 0; i < LK_MAX_SESS; i++) if (conns[i].used && &conns[i] != c && conns[i].st == CS_OPEN) return true;
    return false;
}

// Neither the cached address nor DNS-SD reached the host app: say why, as precisely as this device can tell
static int diagnose(conn_t *c, int reason)
{
    if (!net_up()) return LK_DOWN_NO_WIFI;
    if (reason != LK_DOWN_UNREACHABLE) return reason;                 // it answered, then went quiet: "stopped answering"
    uint32_t ip, mask, gw;
    here(&ip, &mask, &gw);
    if (ip && mask && c->ip && (c->ip & mask) != (ip & mask)) return LK_DOWN_OTHER_NET;
    if (c->reset) return LK_DOWN_NO_LISTENER;                         // the Mac sent a reset: it's up, its host isn't
    diag_t *d = dcache && c->slot >= 0 && c->slot < LK_MAX_HOSTS ? &dcache[c->slot] : NULL;
    double t = tnow();
    if (d && d->at && t - d->at < DIAG_KEEP_S && d->reason != LK_DOWN_WIFI_DEAD) {
        if (d->reason == LK_DOWN_MAC_SILENT && c->wake) wake_on_lan(c->mac, ip, mask);
        return d->reason;                                             // the same silence as a moment ago
    }
    if (others_busy(c)) return LK_DOWN_UNREACHABLE;                   // no pings while another session or a pairing needs us
    int mac = icmp_probe(c->ip);
    int r;
    if (mac > 0) r = LK_DOWN_NO_LISTENER;                             // the Mac answers a ping, not on the port
    else if (mac < 0) r = LK_DOWN_UNREACHABLE;                        // couldn't ask (no socket): don't guess "asleep"
    else {
        int join = net_joins();
        if (join != router.join || gw != router.gw) { router.join = join; router.gw = gw; router.answered = false; router.fails = 0; }
        int rt = gw ? icmp_probe(gw) : -1;
        if (rt > 0) { router.answered = true; router.fails = 0; }
        ESP_LOGI(TAG, "no answer from %u.%u.%u.%u:%u (ping: the Mac no, the router %s; rssi %d)", (unsigned)(c->ip & 0xff),
                 (unsigned)(c->ip >> 8 & 0xff), (unsigned)(c->ip >> 16 & 0xff), (unsigned)(c->ip >> 24), c->port,
                 rt < 0 ? "?" : rt ? "yes" : "no", net_rssi());
        // a router that answered pings since this join and now doesn't, twice running: the link is dead (seen on a
        // mesh: hours like this); join again. One that never answers pings (many don't) says nothing either way.
        if (rt == 0 && router.answered && ++router.fails >= 2) {
            router.fails = 0;
            net_rejoin("the router stopped answering");
            r = LK_DOWN_WIFI_DEAD;
        } else {
            if (c->wake) wake_on_lan(c->mac, ip, mask);
            r = LK_DOWN_MAC_SILENT;
        }
    }
    if (d) { d->at = t; d->reason = r; }
    return r;
}

// ----- sessions -----

static conn_t *conn_of(int slot) { for (int i = 0; i < LK_MAX_SESS; i++) if (conns[i].used && conns[i].slot == slot) return &conns[i]; return NULL; }

static void fq_note(void);
static void conn_free(conn_t *c)
{
    if (c->fd >= 0) close(c->fd);
    if (c->s) { lk_sess_close(c->s); heap_caps_free(c->s); }
    if (c->rbuf) heap_caps_free(c->rbuf);
    if (c->obuf) heap_caps_free(c->obuf);
    for (int i = 0; i < c->fq_n; i++) heap_caps_free(c->fq[(c->fq_h + i) % FQ_CAP].d);
    if (c->hello) heap_caps_free(c->hello);
    memset(c, 0, sizeof *c);
    c->fd = -1;
    fq_note();
}
static void conn_down(conn_t *c, int reason)
{
    post((link_ev_t){ .kind = NE_DOWN, .slot = c->slot, .reason = reason });
    conn_free(c);
}

static bool conn_dial(conn_t *c)
{
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
    if (!c->ip || !c->port) return false;
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0) return false;
    nonblock(c->fd);
    int one = 1;
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(c->port), .sin_addr.s_addr = c->ip };
    int r = connect(c->fd, (struct sockaddr *)&a, sizeof a);
    if (r < 0 && errno != EINPROGRESS) { close(c->fd); c->fd = -1; return false; }
    c->st = CS_CONNECT;
    c->t0 = c->dial_at = tnow();
    c->got_reply = false;
    c->reset = false;
    c->rlen = 0;
    c->olen = c->ooff = 0;               // (a redial: nothing of the old socket's goes on the new one)
    c->full_at = 0; c->full_bytes = 0;
    c->broken = false;
    return true;
}

#ifdef HOST
// FIGOS_SIM_LINK_RATE=20000: the simulator's sessions take at most that many bytes a second, and a send past it gets
// EAGAIN (a full send buffer, as on the board over slow Wi-Fi; the Mac's loopback never fills one)
static ssize_t sess_send(int fd, const void *b, size_t n)
{
    static double rate = -1, tokens, at;
    if (rate < 0) { const char *r = getenv("FIGOS_SIM_LINK_RATE"); rate = r && atof(r) > 0 ? atof(r) : 0; at = tnow(); }
    if (rate > 0) {
        double t = tnow();
        tokens += (t - at) * rate; at = t;
        if (tokens > 4096) tokens = 4096;
        if (tokens < 1) { errno = EAGAIN; return -1; }
        if (n > (size_t)tokens) n = (size_t)tokens;
        tokens -= (double)n;
    }
    return send(fd, b, n, 0);
}
#else
#define sess_send(fd, b, n) send(fd, b, n, 0)
#endif

// What TCP takes now of the records waiting (never blocks). False: the socket failed (not EAGAIN). Only ever called on
// the network task, and it never frees or closes anything: conn_step does that, outside the protocol's callbacks.
static bool conn_flush(conn_t *c)
{
    while (c->ooff < c->olen) {
        ssize_t k = sess_send(c->fd, c->obuf + c->ooff, (size_t)(c->olen - c->ooff));
        if (k > 0) { c->ooff += (int)k; c->out_at = tnow(); continue; }
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {                // full: the rest when it's writable
            if (!c->full_at) c->full_at = tnow();
            if (c->olen - c->ooff > c->full_bytes) c->full_bytes = c->olen - c->ooff;
            return true;
        }
        if (k < 0 && errno == EINTR) continue;
        return false;
    }
    c->olen = c->ooff = 0;
    if (c->full_at) {
        double ms = (tnow() - c->full_at) * 1000;
        if (ms >= 100) ESP_LOGI(TAG, "TCP's send buffer was full for %.0f ms (up to %d bytes waited here): sent, no drop", ms, c->full_bytes);
        c->full_at = 0; c->full_bytes = 0;
    }
    return true;
}
static int conn_obuf_free(const conn_t *c) { return OBUF_CAP - (c->olen - c->ooff); }
static void fq_note(void) { int m = 0; for (int i = 0; i < LK_MAX_SESS; i++) if (conns[i].used && conns[i].fq_n > m) m = conns[i].fq_n; fq_most = m; }

// The protocol's output (lk_sess_* call it with a sealed record): appended whole to obuf, then as much as TCP takes.
// Records are sealed in order with consecutive nonces, so they go out in that order, each whole, or not at all: a
// record that doesn't fit (it can't, while the frame loop's frames wait for OBUF_ROOM) marks the session broken.
static bool conn_send_cb(void *ctx, const uint8_t *r, size_t n)
{
    conn_t *c = ctx;
    c->last_tx = tnow();
    if (c->broken || c->fd < 0 || !c->obuf) return false;
    if (c->ooff > 0 && c->olen + 2 + (int)n > OBUF_CAP) { memmove(c->obuf, c->obuf + c->ooff, (size_t)(c->olen - c->ooff)); c->olen -= c->ooff; c->ooff = 0; }
    if (c->olen + 2 + (int)n > OBUF_CAP) {
        ESP_LOGW(TAG, "a record didn't fit behind %d bytes TCP hasn't taken: closing", c->olen - c->ooff);
        c->broken = true;
        return false;
    }
    if (c->olen == c->ooff) c->out_at = tnow();          // (the stall clock starts when there's something to send)
    c->obuf[c->olen] = (uint8_t)(n >> 8); c->obuf[c->olen + 1] = (uint8_t)n;
    memcpy(c->obuf + c->olen + 2, r, n);
    c->olen += 2 + (int)n;
    if (!conn_flush(c)) { ESP_LOGW(TAG, "send failed (%d): closing", errno); c->broken = true; return false; }
    return true;
}

// the cached address failed: look the host up once by its fingerprint, and try what DNS-SD says, in turn
static void conn_retry_or_down(conn_t *c, int reason)
{
    diag_t *d = dcache && c->slot >= 0 && c->slot < LK_MAX_HOSTS ? &dcache[c->slot] : NULL;
    if (!c->mdns_tried && net_up() && !(d && d->mdns_at && tnow() - d->mdns_at < DIAG_KEEP_S && !c->reset)) {
        c->mdns_tried = true;
        c->ncand = mdns_find(c->fp, c->cand_ip, c->cand_port, 4);
        if (d) d->mdns_at = c->ncand ? 0 : tnow();                    // found nothing: not asked again for a while
    }
    while (c->ncand > 0) {
        c->ncand--;
        uint32_t ip = c->cand_ip[c->ncand];
        uint16_t port = c->cand_port[c->ncand];
        if (ip == c->ip && port == c->port) continue;
        c->ip = ip; c->port = port;
        if (conn_dial(c)) return;
    }
    conn_down(c, diagnose(c, reason));
}

static void on_conn_frame(void *ctx, const lk_frame_t *f)
{
    conn_t *c = ctx;
    if (c->st == CS_HELLO) {            // the host's HELLO: the session is up
        c->st = CS_OPEN;
        ESP_LOGI(TAG, "session up: TCP connect to HELLO in %.0f ms (IK handshake %.1f ms of it)", (tnow() - c->dial_at) * 1000, c->hs_ms);
        char *h = heap_caps_malloc(f->len + 1u, MALLOC_CAP_SPIRAM);
        if (h) { memcpy(h, f->payload, f->len); h[f->len] = 0; }
        post((link_ev_t){ .kind = NE_UP, .slot = c->slot, .ip = c->ip, .port = c->port, .data = h, .len = h ? f->len : 0 });
        return;
    }
    if (f->type == LK_PING) {
        if (!(f->flags & LK_FLAG_PONG)) { lk_frame_t p = *f; p.flags = LK_FLAG_PONG; p.len = 0; lk_sess_send(c->s, &p); }
        return;
    }
    uint8_t *b = heap_caps_malloc(LK_FRAME_HDR + f->len, MALLOC_CAP_SPIRAM);
    if (!b) return;
    int n = lk_frame_encode(f, b, LK_FRAME_HDR + f->len);
    post((link_ev_t){ .kind = NE_FRAME, .slot = c->slot, .data = b, .len = n });
}

static void conn_read(conn_t *c)
{
    int k = fill(c->fd, c->rbuf, &c->rlen);
    if (k < 0) {
        int err = errno;
        ESP_LOGW(TAG, "the session's socket closed (%s, errno %d, up %.0f s, rssi %d)", err ? strerror(err) : "by the host",
                 err, tnow() - c->t0, net_rssi());
        // closed before the host answered the handshake: maybe it doesn't know this device (forgotten), maybe the network:
        // nothing authenticated says which, so it's tried again with backoff, never given up on
        conn_down(c, c->st == CS_HANDSHAKE && !c->got_reply ? LK_DOWN_TURNED_AWAY : LK_DOWN_CLOSED);
        return;
    }
    uint8_t *rec;
    int n;
    while ((n = next_record(c->rbuf, &c->rlen, &rec)) != 0) {
        if (n < 0) { conn_down(c, LK_DOWN_PROTOCOL); return; }
        c->last_rx = tnow();
        if (c->st == CS_HANDSHAKE) {
            c->got_reply = true;
            double h0 = tnow();
            bool ok = lk_sess_input(c->s, rec, (size_t)n, on_conn_frame, c);
            c->hs_ms += (float)((tnow() - h0) * 1000);
            if (!ok) {
                conn_down(c, c->s->error == -100 - LK_E_VERSION ? LK_DOWN_VERSION : LK_DOWN_PROTOCOL);
                return;
            }
            consume(c->rbuf, &c->rlen, n);
            c->st = CS_HELLO;
            lk_frame_t h = { .type = LK_HELLO, .payload = (const uint8_t *)c->hello, .len = (uint16_t)c->hello_len };
            if (!lk_sess_send(c->s, &h)) { conn_down(c, c->broken ? LK_DOWN_CLOSED : LK_DOWN_PROTOCOL); return; }
            continue;
        }
        if (!lk_sess_input(c->s, rec, (size_t)n, on_conn_frame, c)) { conn_down(c, c->broken ? LK_DOWN_CLOSED : LK_DOWN_PROTOCOL); return; }
        consume(c->rbuf, &c->rlen, n);
    }
}

// its waiting frames sealed and sent while obuf has room for a whole record. False: a send failed (the caller downs it)
static bool conn_pump(conn_t *c)
{
    while (c->fq_n && c->st == CS_OPEN && !c->broken && conn_obuf_free(c) >= OBUF_ROOM) {
        void *d = c->fq[c->fq_h].d;
        int n = c->fq[c->fq_h].n;
        c->fq_h = (c->fq_h + 1) % FQ_CAP; c->fq_n--;
        lk_frame_t f;
        bool ok = lk_frame_decode(d, (size_t)n, &f) != 0 || lk_sess_send(c->s, &f);   // (a frame that doesn't decode: dropped)
        heap_caps_free(d);
        if (!ok) { fq_note(); return false; }
    }
    fq_note();
    return true;
}

static void conn_step(conn_t *c, fd_set *rd, fd_set *wr)
{
    double t = tnow();
    if (c->st == CS_CONNECT) {
        if (FD_ISSET(c->fd, wr)) {
            int err = 0;
            socklen_t l = sizeof err;
            getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &l);
            // the Mac answered with a reset: nothing on that port (lwIP reports it as ECONNRESET, POSIX as ECONNREFUSED)
            if (err == ECONNREFUSED || err == ECONNRESET) c->reset = true;
            if (err) { conn_retry_or_down(c, LK_DOWN_UNREACHABLE); return; }
            c->st = CS_HANDSHAKE;
            c->t0 = c->last_rx = t;
            c->got_reply = false;
            double h0 = tnow();
            if (!lk_sess_start(c->s, priv, c->pub, conn_send_cb, c)) { conn_down(c, LK_DOWN_PROTOCOL); return; }
            c->hs_ms = (float)((tnow() - h0) * 1000);
        } else if (t - c->t0 > CONNECT_S) conn_retry_or_down(c, LK_DOWN_UNREACHABLE);
        return;
    }
    if (c->broken) { conn_down(c, LK_DOWN_CLOSED); return; }
    if (c->olen > c->ooff && FD_ISSET(c->fd, wr) && !conn_flush(c)) { ESP_LOGW(TAG, "send failed (%d): closing", errno); conn_down(c, LK_DOWN_CLOSED); return; }
    if (c->fq_n && !conn_pump(c)) { conn_down(c, c->broken ? LK_DOWN_CLOSED : LK_DOWN_PROTOCOL); return; }
    if (FD_ISSET(c->fd, rd)) { conn_read(c); if (!c->used) return; }
    if (c->broken) { conn_down(c, LK_DOWN_CLOSED); return; }
    if (c->olen > c->ooff && t - c->out_at > DEAD_S) {
        ESP_LOGW(TAG, "TCP took nothing of %d bytes in %.0f s (rssi %d): closing", c->olen - c->ooff, DEAD_S, net_rssi());
        conn_down(c, LK_DOWN_TIMEOUT);
        return;
    }
    if (c->st != CS_OPEN && t - c->t0 > HANDSHAKE_S) { conn_down(c, LK_DOWN_TIMEOUT); return; }
    if (c->st == CS_OPEN) {
        if (t - c->last_rx > DEAD_S) {
            ESP_LOGI(TAG, "nothing from the host for %.0f s (up %.0f s, rssi %d): closing", t - c->last_rx, t - c->t0, net_rssi());
            conn_down(c, LK_DOWN_TIMEOUT);
            return;
        }
        if (t - c->t0 > SESSION_MAX_S) { conn_down(c, LK_DOWN_CLOSED); return; }
        // a ping after 3 s of our silence, and after 3 s of the host's (while we stream a file the host may say
        // nothing back; its pong keeps the session alive), at most one every 3 s
        if ((t - c->last_tx > PING_S || t - c->last_rx > PING_S) && t - c->last_ping > PING_S) {
            c->last_ping = t;
            lk_frame_t p = { .type = LK_PING, .id = (uint32_t)(t * 1000) };
            lk_sess_send(c->s, &p);
        }
    }
}

// ----- pairing -----

static void pair_snapshot(void)
{
    lk_pair_t *p = pr->p;
    lk_pair_info_t *i = heap_caps_calloc(1, sizeof *i, MALLOC_CAP_SPIRAM);
    if (!i) return;
    i->state = p->state; i->fail = p->fail; i->peer_aborted = p->peer_aborted; i->host_confirmed = p->host_confirmed;
    memcpy(i->code, p->code, sizeof i->code);
    memcpy(i->host_name, p->host_name, sizeof i->host_name);
    memcpy(i->computer, p->computer, sizeof i->computer);
    memcpy(i->platform, p->platform, sizeof i->platform);
    memcpy(i->host_pub, p->host_pub, 32);
    i->host_port = p->host_port;
    i->peer_ip = pr->peer_ip;
    i->napps = p->napps;
    memcpy(i->apps, p->apps, sizeof i->apps);
    i->attempt = pr->attempt;
    pr->last = p->state;
    pr->last_conf = p->host_confirmed;
    post((link_ev_t){ .kind = NE_PAIR, .data = i, .len = sizeof *i });
}

static void pair_drop_conn(bool tell)
{
    if (pr->p && tell && pr->p->state != LK_PAIR_PAIRED && pr->p->state != LK_PAIR_FAILED) {
        pr->p->state = LK_PAIR_FAILED; pr->p->fail = LK_AB_BAD;
        pair_snapshot();
    }
    if (pr->cfd >= 0) { close(pr->cfd); pr->cfd = -1; }
    if (pr->p) { lk_pair_wipe(pr->p); heap_caps_free(pr->p); pr->p = NULL; }
    pr->rlen = 0;
}

static void pair_close(void)
{
    pair_drop_conn(false);
    if (pr->lfd >= 0) { close(pr->lfd); pr->lfd = -1; }
    mdns_stop();
    pr->open = false;
}

static bool pair_send_cb(void *ctx, const uint8_t *r, size_t n)
{
    (void)ctx;
    if (send_record(pr->cfd, r, n)) return true;
    if (pr->cfd >= 0) shutdown(pr->cfd, SHUT_RDWR);
    return false;
}

static void pair_open(const char *info)
{
    if (pr->open) pair_close();
    snprintf(pr->info, sizeof pr->info, "%s", info ? info : "{}");
    uint32_t ip = my_ip();
    if (!net_up() || !ip) { post((link_ev_t){ .kind = NE_PAIR_LISTENING, .reason = 1 }); return; }
    pr->lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(pr->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(LK_PAIR_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (pr->lfd < 0 || bind(pr->lfd, (struct sockaddr *)&a, sizeof a) || listen(pr->lfd, 2)) {
        ESP_LOGW(TAG, "can't listen on %d (%d)", LK_PAIR_PORT, errno);
        if (pr->lfd >= 0) close(pr->lfd);
        pr->lfd = -1;
        post((link_ev_t){ .kind = NE_PAIR_LISTENING, .reason = 2 });
        return;
    }
    nonblock(pr->lfd);
    pr->open = true;
    // the instance: the device's name, from its info ({"name":"figOS-ABCD",…}); TXT fp: a hint only
    char name[24] = "figOS", fp[17];
    const char *n = strstr(pr->info, "\"name\":\"");
    if (n) { n += 8; int k = 0; while (n[k] && n[k] != '"' && k < 23) { name[k] = n[k]; k++; } name[k] = 0; }
    uint8_t pub[32];
    lk_x25519_public(pub, priv);
    lk_fingerprint(pub, fp);
    mdns_advertise(name, LK_PAIR_PORT, fp);
    post((link_ev_t){ .kind = NE_PAIR_LISTENING, .ip = ip, .port = LK_PAIR_PORT });
    ESP_LOGI(TAG, "pairing window open on port %d", LK_PAIR_PORT);
}

static void pair_accept(void)
{
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    int fd = accept(pr->lfd, (struct sockaddr *)&a, &l);
    if (fd < 0) return;
    if (pr->cfd >= 0) { close(fd); return; }               // one pairing at a time
    nonblock(fd);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    pr->p = heap_caps_calloc(1, sizeof(lk_pair_t), MALLOC_CAP_SPIRAM);
    if (!pr->p) { close(fd); return; }
    pr->cfd = fd;
    pr->attempt++;
    pr->peer_ip = a.sin_addr.s_addr;
    pr->rlen = 0;
    pr->step_at = tnow();
    lk_pair_init(pr->p, priv, pr->info, pair_send_cb, NULL);
}

static void pair_read(void)
{
    int k = fill(pr->cfd, pr->rbuf, &pr->rlen);
    if (k < 0) { pair_drop_conn(true); return; }
    uint8_t *rec;
    int n;
    while (pr->p && (n = next_record(pr->rbuf, &pr->rlen, &rec)) != 0) {
        if (n < 0) { pair_drop_conn(true); return; }
        lk_pair_state_t st = lk_pair_input(pr->p, rec, (size_t)n);
        consume(pr->rbuf, &pr->rlen, n);
        pr->step_at = tnow();
        if (st != pr->last || pr->p->host_confirmed != pr->last_conf) pair_snapshot();
        if (st == LK_PAIR_FAILED) { pair_drop_conn(false); return; }
    }
}

// ----- commands -----

static void command(link_cmd_t *c)
{
    switch (c->kind) {
    case NC_PAIR_OPEN: pair_open(c->data); break;
    case NC_PAIR_CLOSE: if (pr->open) pair_close(); break;
    case NC_PAIR_ALLOW:
        if (pr->p && (uint32_t)c->reason == pr->attempt) {   // another attempt since the screen showed it: not this one's Allow
            const char *g[LK_MAX_REQ_APPS];
            int n = 0;
            for (int at = 0; c->data && at < c->len && n < LK_MAX_REQ_APPS; at += (int)strlen((char *)c->data + at) + 1) g[n++] = (char *)c->data + at;
            lk_pair_allow(pr->p, g, n);
            pr->step_at = tnow();
            pair_snapshot();
        }
        break;
    case NC_PAIR_ABORT: if (pr->p) { lk_pair_abort(pr->p, c->reason); pair_snapshot(); pair_drop_conn(false); } break;
    case NC_PAIR_STORED:
        if (pr->p) { lk_pair_stored(pr->p); pair_snapshot(); pair_drop_conn(false); }
        pair_close();
        break;
    case NC_CONNECT: {
        conn_t *x = conn_of(c->slot);
        if (x) conn_free(x);
        for (int i = 0; i < LK_MAX_SESS && !x; i++) if (!conns[i].used) x = &conns[i];
        if (!x) { post((link_ev_t){ .kind = NE_DOWN, .slot = c->slot, .reason = LK_DOWN_CLOSED }); break; }   // no free session: not a fault
        memset(x, 0, sizeof *x);
        x->used = true; x->fd = -1; x->slot = c->slot; x->ip = c->ip; x->port = c->port;
        memcpy(x->pub, c->pub, 32); memcpy(x->fp, c->fp, 17);
        x->wake = c->reason == 1; memcpy(x->mac, c->mac, 6);
        x->hello = c->data; x->hello_len = c->len; c->data = NULL;
        x->s = heap_caps_calloc(1, sizeof(lk_sess_t), MALLOC_CAP_SPIRAM);
        x->rbuf = heap_caps_malloc(2 + LK_RECORD_MAX, MALLOC_CAP_SPIRAM);
        x->obuf = heap_caps_malloc(OBUF_CAP, MALLOC_CAP_SPIRAM);
        if (!x->s || !x->rbuf || !x->obuf) { conn_down(x, LK_DOWN_PROTOCOL); break; }
        if (!net_up()) { conn_down(x, LK_DOWN_NO_WIFI); break; }
        if (!conn_dial(x)) conn_retry_or_down(x, LK_DOWN_UNREACHABLE);
        break;
    }
    case NC_CLOSE: { conn_t *x = conn_of(c->slot); if (x) conn_free(x); break; }
    case NC_FRAME: {                     // into its session's backlog (in order), then as much as its buffer takes
        conn_t *x = conn_of(c->slot);
        if (x && x->st == CS_OPEN && !x->broken && c->data && x->fq_n < FQ_CAP) {
            x->fq[(x->fq_h + x->fq_n) % FQ_CAP].d = c->data; x->fq[(x->fq_h + x->fq_n) % FQ_CAP].n = c->len;
            x->fq_n++;
            c->data = NULL;
            if (!conn_pump(x)) conn_down(x, x->broken ? LK_DOWN_CLOSED : LK_DOWN_PROTOCOL);
        }
        break;
    }
    }
    if (c->data) heap_caps_free(c->data);
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        // commands in order; a frame goes into its session's backlog (conn_pump sends it when TCP has taken enough), so a
        // slow session holds up only its own frames. Its backlog full (the frame loop sends past link_net_room): the
        // queue waits here until it moves
        link_cmd_t c;
        while (xQueuePeek(cmdq, &c, 0) == pdTRUE) {
            if (c.kind == NC_FRAME) {
                conn_t *x = conn_of(c.slot);
                if (x && x->st == CS_OPEN && !x->broken && x->fq_n >= FQ_CAP) break;
            }
            if (xQueueReceive(cmdq, &c, 0) != pdTRUE) break;
            command(&c);
        }
        // the hotspot runs (Wi-Fi setup, net.h): no sessions, so their sockets and buffers are free
        if (net_setup_on()) for (int i = 0; i < LK_MAX_SESS; i++) if (conns[i].used) conn_down(&conns[i], LK_DOWN_NO_WIFI);
        fd_set rd, wr;
        FD_ZERO(&rd); FD_ZERO(&wr);
        int mx = -1;
        for (int i = 0; i < LK_MAX_SESS; i++) {
            conn_t *x = &conns[i];
            if (!x->used || x->fd < 0) continue;
            if (x->st == CS_CONNECT) FD_SET(x->fd, &wr);
            else { FD_SET(x->fd, &rd); if (x->olen > x->ooff) FD_SET(x->fd, &wr); }
            if (x->fd > mx) mx = x->fd;
        }
        if (pr->lfd >= 0) { FD_SET(pr->lfd, &rd); if (pr->lfd > mx) mx = pr->lfd; }
        if (pr->cfd >= 0) { FD_SET(pr->cfd, &rd); if (pr->cfd > mx) mx = pr->cfd; }
#ifndef HOST
        int mfd = lk_mdns_fd();
        if (mfd >= 0) { FD_SET(mfd, &rd); if (mfd > mx) mx = mfd; }
#endif
#ifdef HOST
        struct timeval tv = { 0, 0 };
#else
        // 10 ms while the chip is held awake; with the screen off and nothing busy (pm.h) 100 ms, so the CPU can sleep
        // between (a frame from the frame loop, or the first after a wake, waits that long at most; the keepalive's 3 s
        // and 10 s don't notice)
        struct timeval tv = { 0, pm_awake() ? 10000 : 100000 };
#endif
        int r = mx >= 0 ? select(mx + 1, &rd, &wr, NULL, &tv) : 0;
        if (r < 0) { FD_ZERO(&rd); FD_ZERO(&wr); }
#ifndef HOST
        if (mfd >= 0 && FD_ISSET(mfd, &rd)) lk_mdns_poll();
#endif
        if (pr->lfd >= 0 && FD_ISSET(pr->lfd, &rd)) pair_accept();
        if (pr->cfd >= 0 && FD_ISSET(pr->cfd, &rd)) pair_read();
        // wire steps get 10 s each; the users' decisions (DECIDE, and DONE_WAIT until the computer confirms) the window
        bool wire = pr->p && (pr->p->state < LK_PAIR_DECIDE || (pr->p->state == LK_PAIR_DONE_WAIT && pr->p->host_confirmed));
        if (wire && tnow() - pr->step_at > PAIR_STEP_S) { lk_pair_abort(pr->p, LK_AB_TIMEOUT); pair_snapshot(); pair_drop_conn(false); }
        for (int i = 0; i < LK_MAX_SESS; i++) if (conns[i].used) conn_step(&conns[i], &rd, &wr);
        // once after each Wi-Fi join, while nothing else needs this task: does the router answer pings? (only one that
        // does can later be taken as "the link died" when it stops: diagnose)
        if (net_up() && router.join != net_joins() && !others_busy(NULL)) {
            uint32_t ip, mask, gw;
            here(&ip, &mask, &gw);
            router.join = net_joins(); router.gw = gw; router.fails = 0;
            router.answered = gw && icmp_probe(gw) > 0;
            ESP_LOGI(TAG, "joined: the router %s pings (rssi %d)", router.answered ? "answers" : "doesn't answer", net_rssi());
        }
#ifdef HOST
        vTaskDelay(pdMS_TO_TICKS(8));
#else
        if (mx < 0) vTaskDelay(pdMS_TO_TICKS(pm_awake() ? 20 : 250));
#endif
    }
}

void link_net_start(const uint8_t device_priv[32])
{
    if (cmdq) return;
    memcpy(priv, device_priv, 32);
    // the queues in PSRAM too (internal RAM is the radio's): neither is touched from an ISR or with the cache off
    cmdq = xQueueCreateWithCaps(16, sizeof(link_cmd_t), MALLOC_CAP_SPIRAM);
    evq = xQueueCreateWithCaps(24, sizeof(link_ev_t), MALLOC_CAP_SPIRAM);
    conns = heap_caps_calloc(LK_MAX_SESS, sizeof(conn_t), MALLOC_CAP_SPIRAM);
    pr = heap_caps_calloc(1, sizeof(pairing_t), MALLOC_CAP_SPIRAM);
    dcache = heap_caps_calloc(LK_MAX_HOSTS, sizeof(diag_t), MALLOC_CAP_SPIRAM);
    if (pr) pr->rbuf = heap_caps_malloc(2 + LK_RECORD_MAX, MALLOC_CAP_SPIRAM);
    if (!cmdq || !evq || !conns || !pr || !pr->rbuf) { ESP_LOGW(TAG, "no memory"); return; }
    for (int i = 0; i < LK_MAX_SESS; i++) conns[i].fd = -1;
    pr->lfd = pr->cfd = -1;
    // its stack in PSRAM (it never writes flash; the frame loop stores what it learns)
    if (xTaskCreatePinnedToCoreWithCaps(task, "link", 12288, NULL, 4, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) ESP_LOGW(TAG, "no network task");
}

#ifdef HOST
// the scenario's `link …` words play the network in scenario runs (link_fake.c); with real sockets they don't apply
void fig__link_fake(const char *args) { ESP_LOGW(TAG, "link %s: the simulator's Link is real (--link); scenario words don't apply", args); }
#endif
