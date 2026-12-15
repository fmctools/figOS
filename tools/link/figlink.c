// figlink: a fake figOS device on the command line, built from the device's own Link code (components/figos/link:
// lk_proto.c, noise.c, lk_crypto.c), for testing a host app without a board (bin/figos link test runs it).
//
//   figlink pair [--port 7790]           wait in pairing mode; a host app pairs (the code is printed: compare it with
//                                        the host's); every app it asks for is granted (--grant a,b: only those)
//   figlink check [--app ID]             the conformance checks against the host it paired with (link/SPEC.md §9)
//   figlink run SCRIPT                   scripted device-side traffic (below); exits non-zero when an expectation fails
//   figlink hosts | forget               the hosts it paired with / forget them (tells a connected host)
//   options: --state DIR (default ~/.figos/link-test), --host N (which paired host, default the last)
//
// Script lines (# comments):
//   request APP PATH [BODY] [-> STATUS] [timeout MS]    send a request; expect STATUS (ok, DENIED, UNKNOWN_PATH, …)
//   send APP PATH [BODY]                                a message
//   expect APP PATH [within S]                          a message from the host for APP on PATH
//   wait S | ping | drop (close, connect again) | reboot (a new boot epoch, then connect)
// Durable messages (L2, SPEC §5.8), through the firmware's own queue and store (lk_queue.c, lk_store.c) on a flash image
// in the state folder, so they outlive figlink like a board's outlive a restart:
//   queue APP PATH [BODY] [ttl S]                       a durable message (no expiry unless ttl)
//   file APP PATH SIZE [META]                           a durable file of SIZE bytes (a pattern), with meta
//   deliver [within S]                                  send what's queued until every message is acknowledged
//   pending N                                           N messages still waiting
//   expect-durable APP PATH [within S]                  a durable message from the host (delivered, then acknowledged)
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#endif
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

// Windows (MSYS2 clang64): Winsock's names for the few calls that differ (after every system header: io.h's close())
#ifdef _WIN32
#define poll WSAPoll
#define close(fd) closesocket(fd)            // (every close() here is a socket's)
#define fchmod(fd, mode) 0                   // (a file in the user's own profile; no modes on Windows)
#define peer_reset(k) ((k) < 0 && WSAGetLastError() == WSAECONNRESET)
#else
#define peer_reset(k) ((k) < 0 && errno == ECONNRESET)
#endif

#include "cJSON.h"
#include "lk_crypto.h"
#include "lk_proto.h"
#include "lk_queue.h"
#include "lk_store.h"
#include "tl_util.h"

static char stateDir[512], statePath[600];
static uint8_t priv[32], pub[32];
static char myfp[17], myname[24];
static cJSON *state;                     // { "key": hex, "epoch": n, "hosts": [ { "pub", "name", "ip", "port", "apps": [ids] } ] }
static int failures;

static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static void fail_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("FAIL "); vprintf(fmt, a); printf("\n"); va_end(a); failures++; }

// ----- state -----

static void save_state(void)
{
    char *s = cJSON_Print(state), tmp[620];
    snprintf(tmp, sizeof tmp, "%s.tmp", statePath);
    FILE *f = fopen(tmp, "w");
    if (!f) { perror(tmp); exit(2); }
    fchmod(fileno(f), 0600);
    fputs(s, f); fclose(f); free(s);
#ifdef _WIN32
    MoveFileExA(tmp, statePath, MOVEFILE_REPLACE_EXISTING);   // (Windows' rename() refuses an existing target)
#else
    rename(tmp, statePath);
#endif
}

static void load_state(void)
{
    mkdir(stateDir, 0700);
    snprintf(statePath, sizeof statePath, "%s/state.json", stateDir);
    FILE *f = fopen(statePath, "r");
    if (f) { fclose(f); state = load_json(statePath); }
    else state = cJSON_CreateObject();
    const char *k = jstr(state, "key");
    if (strlen(k) == 64) fig_hex(k, priv, 32);
    else {
        char h[65];
        lk_random(priv, 32);
        tohex(priv, 32, h);
        cJSON_DeleteItemFromObject(state, "key");
        cJSON_AddStringToObject(state, "key", h);
        if (!cJSON_GetObjectItem(state, "hosts")) cJSON_AddItemToObject(state, "hosts", cJSON_CreateArray());
        save_state();
    }
    lk_x25519_public(pub, priv);
    lk_fingerprint(pub, myfp);
    snprintf(myname, sizeof myname, "figOS-%.4s", myfp);
}

// ----- records over a blocking socket -----

static int sock_fd = -1;
static bool send_rec(void *ctx, const uint8_t *r, size_t n)
{
    int fd = ctx ? *(int *)ctx : sock_fd;
    uint8_t h[2] = { (uint8_t)(n >> 8), (uint8_t)n };
    return send(fd, (const char *)h, 2, 0) == 2 && send(fd, (const char *)r, (int)n, 0) == (ssize_t)n;
}
static bool read_full(int fd, uint8_t *b, size_t n, double until)
{
    while (n) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int ms = (int)((until - now()) * 1000);
        if (ms <= 0 || poll(&p, 1, ms) <= 0) return false;
        ssize_t k = recv(fd, (char *)b, (int)n, 0);
        if (k <= 0) return false;
        b += k; n -= (size_t)k;
    }
    return true;
}
// the next record (its length; 0: closed or timed out)
static int recv_rec(int fd, uint8_t *b, size_t cap, double secs)
{
    uint8_t h[2];
    double until = now() + secs;
    if (!read_full(fd, h, 2, until)) return 0;
    size_t n = (size_t)(h[0] << 8 | h[1]);
    if (n == 0 || n > cap || !read_full(fd, b, n, until)) return 0;
    return (int)n;
}
static bool closed_soon(int fd, double secs)   // the peer closes the connection (and sends nothing) within secs
{
    uint8_t b[64];
    double until = now() + secs;
    for (;;) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int ms = (int)((until - now()) * 1000);
        if (ms <= 0 || poll(&p, 1, ms) <= 0) return false;
        ssize_t k = recv(fd, (char *)b, sizeof b, 0);
        if (k == 0 || peer_reset(k)) return true;
        if (k > 0) return false;
    }
}

static int dial(const char *ip, int port)
{
    int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    inet_pton(AF_INET, ip, &a.sin_addr);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) { close(fd); return -1; }
    return fd;
}

// ----- pairing: the device's side -----

static int cmd_pair(int port, const char *grant)
{
    int lfd = (int)socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(lfd, (struct sockaddr *)&a, sizeof a) || listen(lfd, 1)) { perror("listen"); return 2; }
    {   // --port 0: the system picks a free port, and the line below says which (the tests read it from there)
        socklen_t al = sizeof a;
        if (getsockname(lfd, (struct sockaddr *)&a, &al) == 0) port = ntohs(a.sin_port);
    }
    printf("%s in pairing mode on port %d (key %.4s %.4s %.4s %.4s): pair from the host app now\n", myname, port, myfp, myfp + 4, myfp + 8, myfp + 12);
    fflush(stdout);
    struct sockaddr_in peer;
    socklen_t pl = sizeof peer;
    int fd = (int)accept(lfd, (struct sockaddr *)&peer, &pl);
    close(lfd);
    if (fd < 0) { perror("accept"); return 2; }
    static lk_pair_t p;
    char info[96];
    snprintf(info, sizeof info, "{\"name\":\"%s\",\"os\":\"figlink\"}", myname);
    lk_pair_init(&p, priv, info, send_rec, &fd);
    static uint8_t b[LK_RECORD_MAX];
    bool told = false;
    while (p.state != LK_PAIR_PAIRED && p.state != LK_PAIR_FAILED) {
        int n = recv_rec(fd, b, sizeof b, 120);
        if (!n) { printf("FAIL the host closed the connection or went quiet\n"); return 1; }
        lk_pair_input(&p, b, (size_t)n);
        if (p.state == LK_PAIR_DECIDE && !told) {
            told = true;
            printf("%s on %s asks for:", p.host_name, p.computer);
            for (int i = 0; i < p.napps; i++) printf(" %s [%s]", p.apps[i].id, p.apps[i].caps);
            printf("\ncode %.3s %.3s: check the host app shows the same, then confirm there\n", p.code, p.code + 3);
            fflush(stdout);
            const char *g[LK_MAX_REQ_APPS];
            int ng = 0;
            for (int i = 0; i < p.napps; i++)
                if (!grant || strstr(grant, p.apps[i].id)) g[ng++] = p.apps[i].id;
            lk_pair_allow(&p, g, ng);
        }
        if (p.state == LK_PAIR_STORE) {
            cJSON *h = cJSON_CreateObject(), *apps = cJSON_CreateArray();
            char hp[65], ip[INET_ADDRSTRLEN];
            tohex(p.host_pub, 32, hp);
            inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
            cJSON_AddStringToObject(h, "pub", hp);
            cJSON_AddStringToObject(h, "name", p.host_name);
            cJSON_AddStringToObject(h, "ip", ip);
            cJSON_AddNumberToObject(h, "port", p.host_port);
            for (int i = 0; i < p.napps; i++) if (!grant || strstr(grant, p.apps[i].id)) cJSON_AddItemToArray(apps, cJSON_CreateString(p.apps[i].id));
            cJSON_AddItemToObject(h, "apps", apps);
            cJSON_AddItemToArray(cJSON_GetObjectItem(state, "hosts"), h);
            save_state();
            lk_pair_stored(&p);
        }
    }
    close(fd);
    if (p.state != LK_PAIR_PAIRED) { printf("FAIL pairing ended (%s%d)\n", p.peer_aborted ? "the host said no: " : "", p.fail); return 1; }
    printf("ok   paired with %s (sessions on %d)\n", p.host_name, p.host_port);
    return 0;
}

// ----- a session -----

typedef struct {
    int fd;
    lk_sess_t s;
    const cJSON *host;
    char apps[8][24];
    int napps;
    uint32_t next;
    // frames read while waiting for something else
    struct { uint8_t type, app; uint32_t id; uint16_t ref; char path[48]; char body[512]; } got[16];
    int ngot;
} sess_t;
static sess_t S;
static bool host_durable;                // the host named "durable" in its HELLO

// ----- the durable store on a flash image (state/flash.img, 256 KB) and the queue over it -----
#define IMG (64 * LKS_SECTOR)
static uint8_t *img;
static FILE *imgf;
static lks_t *store;
static lkq_t *Q;
static double t_start;
static uint8_t cur_h8[8];
static bool i_read(void *c, uint32_t a, void *b, size_t n) { (void)c; if (a + n > IMG) return false; memcpy(b, img + a, n); return true; }
static void i_sync(uint32_t a, size_t n) { fseek(imgf, (long)a, SEEK_SET); fwrite(img + a, 1, n, imgf); fflush(imgf); }
static bool i_write(void *c, uint32_t a, const void *b, size_t n) { (void)c; if (a + n > IMG) return false; for (size_t i = 0; i < n; i++) img[a + i] &= ((const uint8_t *)b)[i]; i_sync(a, n); return true; }
static bool i_erase(void *c, uint32_t a) { (void)c; if (a + LKS_SECTOR > IMG) return false; memset(img + a, 0xff, LKS_SECTOR); i_sync(a, LKS_SECTOR); return true; }
static int app_index(const char *id);
static bool q_send(void *c, const uint8_t *h, const char *app, uint8_t type, uint8_t flags, uint32_t id, uint16_t ref, const uint8_t *pl, int len)
{
    (void)c; (void)h;
    if (S.fd < 0 || !host_durable) return false;
    lk_frame_t f = { .type = type, .flags = flags, .app = (uint8_t)app_index(app), .id = id, .ref = ref, .payload = pl, .len = (uint16_t)len };
    return lk_sess_send(&S.s, &f);
}
static int q_room(void *c, const uint8_t *h) { (void)c; (void)h; return 8; }
static int nacked, nexpired;
static void q_done(void *c, const char *app, const uint8_t *h, uint64_t id, const char *path, int code)
{
    (void)c; (void)h;
    static const char *const N[] = { "ok", "DENIED", "OFFLINE", "NO_HOST", "TIMEOUT", "FULL", "TOO_BIG", "BUSY", "EXPIRED", "REMOTE", "UNKNOWN_APP", "UNKNOWN_PATH" };
    printf("     %s %s %08x:%u: %s\n", app, path, (unsigned)(id >> 32), (unsigned)id, code >= 0 && code < 12 ? N[code] : "?");
    if (code == LK_E_EXPIRED || code == LK_E_TIMEOUT) nexpired++; else nacked++;
}
static int ndelivered;
static struct { char app[24], path[48], body[256]; } dlv[16];
static int q_deliver(void *c, const char *app, const uint8_t *h, uint64_t id, uint8_t kind, const char *path, const uint8_t *b, int len, double dl)
{
    (void)c; (void)h; (void)kind; (void)dl;
    printf("     from the host, durable: %s %s %08x:%u %.*s\n", app, path, (unsigned)(id >> 32), (unsigned)id, len < 200 ? len : 200, (const char *)b);
    if (ndelivered < 16) { snprintf(dlv[ndelivered].app, 24, "%s", app); snprintf(dlv[ndelivered].path, 48, "%s", path); snprintf(dlv[ndelivered].body, 256, "%.*s", len, (const char *)b); ndelivered++; }
    return LK_E_OK;
}
static uint32_t q_utc(void *c) { (void)c; return (uint32_t)time(NULL); }
static double now(void);
static double q_up(void *c) { (void)c; return now() - t_start; }
static void q_rand(void *c, void *b, int n) { (void)c; lk_random(b, (size_t)n); }

static const lkq_io_t QIO = { q_send, q_room, q_done, q_deliver, q_utc, q_up, q_rand, NULL };
static void open_queue(void)
{
    if (Q) return;
    char p[700];
    snprintf(p, sizeof p, "%s/flash.img", stateDir);
    img = malloc(IMG);
    memset(img, 0xff, IMG);
    imgf = fopen(p, "r+b");
    if (imgf) { if (fread(img, 1, IMG, imgf) != IMG) memset(img, 0xff, IMG); }
    else { imgf = fopen(p, "w+b"); fwrite(img, 1, IMG, imgf); fflush(imgf); }
    static const lks_flash_t F = { .read = i_read, .write = i_write, .erase = i_erase, .size = IMG };
    store = lks_open(&F);
    t_start = now();
}

static void on_frame(void *ctx, const lk_frame_t *f)
{
    (void)ctx;
    if (S.ngot >= 16) return;
    typeof(S.got[0]) *g = &S.got[S.ngot++];
    memset(g, 0, sizeof *g);
    g->type = f->type; g->app = f->app; g->id = f->id; g->ref = f->ref;
    const uint8_t *body = f->payload; size_t bl = f->len;
    uint32_t x;
    if (Q && f->type == LK_ACK && f->app >= 1 && f->app <= S.napps) { lkq_on_ack(Q, cur_h8, S.apps[f->app - 1], f->id, f->ref, f->payload, f->len); S.ngot--; return; }
    if (Q && f->type == LK_MSG && (f->flags & LK_FLAG_DURABLE) && f->app >= 1 && f->app <= S.napps) {
        if (!lkq_on_msg(Q, cur_h8, S.apps[f->app - 1], f->flags, f->id, f->payload, f->len)) printf("FAIL a durable frame the queue refused\n");
        S.ngot--;
        return;
    }
    if (f->type == LK_MSG) lk_msg_decode(f->payload, f->len, &x, g->path, &body, &bl);
    snprintf(g->body, sizeof g->body, "%.*s", (int)(bl < 500 ? bl : 500), (const char *)body);
}

static const cJSON *pick_host(int which)
{
    const cJSON *hosts = cJSON_GetObjectItem(state, "hosts");
    int n = cJSON_GetArraySize(hosts);
    if (!n) { printf("no host paired: figlink pair first\n"); exit(2); }
    return cJSON_GetArrayItem(hosts, which >= 0 && which < n ? which : n - 1);
}

static uint32_t epoch(void) { const cJSON *e = cJSON_GetObjectItem(state, "epoch"); return cJSON_IsNumber(e) ? (uint32_t)e->valuedouble : 1; }

static bool connect_host(const cJSON *h, const uint8_t *key, const char *const *apps, int napps, bool quiet)
{
    memset(&S, 0, sizeof S);
    S.host = h;
    S.fd = dial(jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port")));
    if (S.fd < 0) { if (!quiet) printf("FAIL can't reach %s at %s:%d\n", jstr(h, "name"), jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port"))); return false; }
    uint8_t hp[32];
    fig_hex(jstr(h, "pub"), hp, 32);
    sock_fd = S.fd;
    if (!lk_sess_start(&S.s, key, hp, send_rec, NULL)) return false;
    static uint8_t b[LK_RECORD_MAX];
    int n = recv_rec(S.fd, b, sizeof b, 5);
    if (!n || !lk_sess_input(&S.s, b, (size_t)n, on_frame, NULL)) { if (!quiet) printf("FAIL no handshake answer from %s\n", jstr(h, "name")); close(S.fd); return false; }
    // HELLO: the apps granted, numbered from 1
    cJSON *j = cJSON_CreateObject(), *arr = cJSON_AddArrayToObject(j, "apps"), *v = cJSON_AddArrayToObject(j, "link");
    cJSON_AddItemToArray(v, cJSON_CreateNumber(1)); cJSON_AddItemToArray(v, cJSON_CreateNumber(0));
    cJSON_AddStringToObject(j, "device", myname);
    cJSON *feat = cJSON_AddArrayToObject(j, "features");
    cJSON_AddItemToArray(feat, cJSON_CreateString("durable"));
    for (int i = 0; i < napps && i < 8; i++) {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "id", apps[i]); cJSON_AddNumberToObject(a, "i", i + 1); cJSON_AddNumberToObject(a, "v", 1);
        cJSON_AddItemToArray(arr, a);
        snprintf(S.apps[S.napps++], 24, "%s", apps[i]);
    }
    char *s = cJSON_PrintUnformatted(j);
    lk_frame_t f = { .type = LK_HELLO, .payload = (uint8_t *)s, .len = (uint16_t)strlen(s) };
    lk_sess_send(&S.s, &f);
    free(s); cJSON_Delete(j);
    n = recv_rec(S.fd, b, sizeof b, 5);
    if (!n || !lk_sess_input(&S.s, b, (size_t)n, on_frame, NULL) || S.s.state != LK_SESS_OPEN) {
        if (!quiet) printf("FAIL no HELLO from %s\n", jstr(h, "name"));
        close(S.fd); return false;
    }
    if (!quiet) printf("ok   session with %s: HELLO %s\n", jstr(h, "name"), S.got[0].body);
    cJSON *hj = cJSON_Parse(S.got[0].body), *fe;
    host_durable = false;
    cJSON_ArrayForEach(fe, cJSON_GetObjectItem(hj, "features")) if (cJSON_IsString(fe) && !strcmp(fe->valuestring, "durable")) host_durable = true;
    cJSON_Delete(hj);
    { uint8_t d[32]; lk_sha256((lk_part_t[]){ { hp, 32 } }, 1, d); memcpy(cur_h8, d, 8); }
    if (Q && host_durable) lkq_up(Q, cur_h8);
    S.ngot = 0;
    return true;
}
static bool connect_paired(int which)
{
    const cJSON *h = pick_host(which), *a;
    const char *apps[8];
    int n = 0;
    cJSON_ArrayForEach(a, cJSON_GetObjectItem(h, "apps")) if (n < 8) apps[n++] = a->valuestring;
    return connect_host(h, priv, apps, n, false);
}

static int app_index(const char *id) { for (int i = 0; i < S.napps; i++) if (!strcmp(S.apps[i], id)) return i + 1; return 99; }

// reads frames until one matches (type, app, id/path) or the time is up; answers the host's PINGs and requests
static int wait_frame(uint8_t type, int app, uint32_t id, const char *path, double secs)
{
    static uint8_t b[LK_RECORD_MAX];
    double until = now() + secs;
    for (;;) {
        for (int i = 0; i < S.ngot; i++) {
            if (S.got[i].type == type && (app < 0 || S.got[i].app == app) && (!path || !strcmp(S.got[i].path, path)) && (type != LK_RSP || S.got[i].id == id)) {
                int k = i;
                return k;
            }
        }
        double left = until - now();
        if (left <= 0) return -1;
        int n = recv_rec(S.fd, b, sizeof b, left);
        if (!n) return -2;
        int before = S.ngot;
        if (!lk_sess_input(&S.s, b, (size_t)n, on_frame, NULL)) return -2;
        for (int i = before; i < S.ngot; i++) {
            if (S.got[i].type == LK_PING && !(S.got[i].ref & 0)) { lk_frame_t p = { .type = LK_PING, .flags = LK_FLAG_PONG, .id = S.got[i].id }; lk_sess_send(&S.s, &p); }
        }
    }
}
static void drop_got(int k) { memmove(&S.got[k], &S.got[k + 1], sizeof S.got[0] * (size_t)(S.ngot - k - 1)); S.ngot--; }

static const char *const ERR[] = { "ok", "DENIED", "OFFLINE", "NO_HOST", "TIMEOUT", "FULL", "TOO_BIG", "BUSY", "EXPIRED", "REMOTE",
                                   "UNKNOWN_APP", "UNKNOWN_PATH", "BAD_FRAME", "VERSION" };
static int err_code(const char *s) { for (int i = 0; i < 14; i++) if (!strcasecmp(s, ERR[i])) return i; return atoi(s); }

static int request(const char *app, const char *path, const char *body, int timeout_ms, char *reply, size_t cap)
{
    uint8_t pl[LK_PAYLOAD_MAX];
    uint32_t id = ++S.next;
    int n = lk_req_encode((uint32_t)timeout_ms, (uint64_t)0xF1 << 32 | id, path, body, strlen(body), pl, sizeof pl);
    lk_frame_t f = { .type = LK_REQ, .app = (uint8_t)app_index(app), .id = id, .payload = pl, .len = (uint16_t)n };
    double t0 = now();
    if (n < 0 || !lk_sess_send(&S.s, &f)) return -1;
    int k = wait_frame(LK_RSP, -1, id, NULL, timeout_ms / 1000.0 + 0.2);
    if (k < 0) return -1;
    int st = S.got[k].ref;
    if (reply) snprintf(reply, cap, "%s", S.got[k].body);
    printf("     %s %s → %s %s (%.0f ms)\n", app, path, st < 14 ? ERR[st] : "?", S.got[k].body, (now() - t0) * 1000);
    drop_got(k);
    return st;
}

// ----- the conformance checks (SPEC §9) -----

static int cmd_check(int which, const char *app)
{
    const cJSON *h = pick_host(which), *a;
    if (!app) { a = cJSON_GetArrayItem(cJSON_GetObjectItem(h, "apps"), 0); app = a ? a->valuestring : "hello"; }
    printf("checking %s (%s:%d) as %s, app %s\n", jstr(h, "name"), jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port")), myname, app);
    // 1. a paired device: a session, HELLO both ways, PING
    const char *apps[] = { app };
    if (!connect_host(h, priv, apps, 1, false)) return 1;
    lk_frame_t p = { .type = LK_PING, .id = 77 };
    lk_sess_send(&S.s, &p);
    int k = wait_frame(LK_PING, -1, 0, NULL, 3);
    if (k < 0) fail_msg("no answer to PING"); else { printf("ok   PING answered\n"); drop_got(k); }
    // 2. a path the app doesn't have: an error, not silence
    int st = request(app, "figlink.no-such-path", "", 2000, NULL, 0);
    if (st <= 0) fail_msg("a request on an unknown path got %s", st < 0 ? "no answer" : "ok"); else printf("ok   unknown path refused (%s)\n", ERR[st]);
    // 3. an app this device didn't grant (index 9): refused
    uint8_t pl[64];
    int n = lk_req_encode(1000, 9001, "x", NULL, 0, pl, sizeof pl);
    lk_frame_t f = { .type = LK_REQ, .app = 9, .id = 9001, .payload = pl, .len = (uint16_t)n };
    lk_sess_send(&S.s, &f);
    k = wait_frame(LK_RSP, -1, 9001, NULL, 2);
    if (k < 0 || S.got[k].ref == 0) fail_msg("a request for an app the device didn't grant wasn't refused"); else { printf("ok   ungranted app refused (%s)\n", ERR[S.got[k].ref]); drop_got(k); }
    // 4. a request whose time is already up: never handled
    n = lk_req_encode(0, 9002, "ping", NULL, 0, pl, sizeof pl);
    f = (lk_frame_t){ .type = LK_REQ, .app = 1, .id = 9002, .payload = pl, .len = (uint16_t)n };
    lk_sess_send(&S.s, &f);
    k = wait_frame(LK_RSP, -1, 9002, NULL, 1);
    if (k >= 0 && S.got[k].ref == 0) fail_msg("a request with no time left was handled"); else printf("ok   a request with no time left isn't handled\n");
    // 5. a tampered record: the host closes
    uint8_t rec[LK_RECORD_MAX];
    lk_frame_t pf = { .type = LK_PING, .id = 5 };
    uint8_t pt[LK_FRAME_HDR];
    int pn = lk_frame_encode(&pf, pt, sizeof pt);
    size_t rn;
    lk_cipher_encrypt(&S.s.tx, pt, (size_t)pn, rec, sizeof rec, &rn);
    rec[2] ^= 0x20;
    send_rec(&S.fd, rec, rn);
    if (closed_soon(S.fd, 3)) printf("ok   a tampered record closes the session\n"); else fail_msg("a tampered record didn't close the session");
    close(S.fd);
    // 6. a frame before HELLO: the host closes
    {
        uint8_t hp[32];
        fig_hex(jstr(h, "pub"), hp, 32);
        int fd = dial(jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port")));
        static lk_sess_t s;
        sock_fd = fd;
        lk_sess_start(&s, priv, hp, send_rec, NULL);
        static uint8_t b[LK_RECORD_MAX];
        int m = recv_rec(fd, b, sizeof b, 5);
        if (m && lk_sess_input(&s, b, (size_t)m, on_frame, NULL)) {
            s.state = LK_SESS_OPEN;      // pretend: send a PING before HELLO
            lk_frame_t q = { .type = LK_PING, .id = 6 };
            lk_sess_send(&s, &q);
            if (closed_soon(fd, 3)) printf("ok   a frame before HELLO closes the session\n"); else fail_msg("a frame before HELLO was accepted");
        } else fail_msg("no handshake for check 6");
        close(fd);
    }
    // 7. a device the host never paired with: refused before any answer
    {
        uint8_t other[32], hp[32];
        lk_random(other, 32);
        fig_hex(jstr(h, "pub"), hp, 32);
        int fd = dial(jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port")));
        static lk_sess_t s;
        sock_fd = fd;
        lk_sess_start(&s, other, hp, send_rec, NULL);
        static uint8_t b[LK_RECORD_MAX];
        if (recv_rec(fd, b, sizeof b, 3)) fail_msg("the host answered a device it never paired with");
        else printf("ok   an unknown device is refused without an answer\n");
        close(fd);
    }
    // 8. a version the host can't speak: no 1.x session
    {
        uint8_t hp[32];
        fig_hex(jstr(h, "pub"), hp, 32);
        int fd = dial(jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port")));
        uint8_t pre[11];
        lk_sess_preamble(pre, 1);
        pre[9] = 9;                      // offers only 9.0
        static lk_handshake_t hs;
        lk_hs_init(&hs, LK_IK, true, pre, sizeof pre, priv, hp, NULL);
        uint8_t m1[200];
        size_t m1n;
        lk_hs_write(&hs, NULL, 0, m1, sizeof m1, &m1n);
        send_rec(&fd, pre, sizeof pre);
        send_rec(&fd, m1, m1n);
        static uint8_t b[LK_RECORD_MAX];
        int m = recv_rec(fd, b, sizeof b, 3);
        uint8_t v[8];
        size_t vn = 0;
        bool refused = !m || lk_hs_read(&hs, b, (size_t)m, v, sizeof v, &vn) || vn != 2 || v[0] != 9;
        if (refused) printf("ok   an unknown version gets no session (%s)\n", m && vn == 2 ? "it answered 0.0" : "it closed");
        else fail_msg("the host accepted version 9.0");
        close(fd);
    }
    printf(failures ? "%d check(s) FAILED\n" : "every check passes\n", failures);
    return failures ? 1 : 0;
}

// ----- a script -----

static int cmd_run(int which, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return 2; }
    open_queue();
    Q = lkq_open(store, &QIO, epoch());
    if (!connect_paired(which)) return 1;
    char line[1024];
    int ln = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *c = line;
        while (*c == ' ') c++;
        if (!*c || *c == '#') continue;
        char w[16] = "", a[24] = "", p[48] = "";
        int off = 0;
        sscanf(c, "%15s %n", w, &off);
        char *rest = c + off;
        if (!strcmp(w, "request")) {
            int o2 = 0;
            sscanf(rest, "%23s %47s %n", a, p, &o2);
            char body[512] = "", *arrow = strstr(rest + o2, "->"), *to = strstr(rest + o2, "timeout ");
            int want = -1, tms = 1000;
            if (to) { tms = atoi(to + 8); *to = 0; }
            if (arrow) { char ws[24] = ""; sscanf(arrow + 2, "%23s", ws); want = err_code(ws); *arrow = 0; }
            snprintf(body, sizeof body, "%s", rest + o2);
            for (int k = (int)strlen(body) - 1; k >= 0 && body[k] == ' '; k--) body[k] = 0;
            int st = request(a, p, body, tms, NULL, 0);
            if (st < 0) fail_msg("line %d: no reply to %s %s in %d ms", ln, a, p, tms);
            else if (want >= 0 && st != want) fail_msg("line %d: %s %s got %s, wanted %s", ln, a, p, ERR[st], ERR[want]);
        } else if (!strcmp(w, "send")) {
            int o2 = 0;
            sscanf(rest, "%23s %47s %n", a, p, &o2);
            uint8_t pl[LK_PAYLOAD_MAX];
            int n = lk_msg_encode(epoch(), p, rest + o2, strlen(rest + o2), pl, sizeof pl);
            lk_frame_t fr = { .type = LK_MSG, .app = (uint8_t)app_index(a), .id = ++S.next, .payload = pl, .len = (uint16_t)n };
            lk_sess_send(&S.s, &fr);
            printf("     sent %s %s\n", a, p);
        } else if (!strcmp(w, "expect")) {
            double secs = 5;
            char *wi = strstr(rest, "within ");
            if (wi) secs = atof(wi + 7);
            sscanf(rest, "%23s %47s", a, p);
            int k = wait_frame(LK_MSG, app_index(a), 0, p, secs);
            if (k < 0) fail_msg("line %d: no %s %s within %.1f s", ln, a, p, secs);
            else { printf("ok   %s %s: %s\n", a, p, S.got[k].body); drop_got(k); }
        } else if (!strcmp(w, "wait")) {
            double until = now() + atof(rest);
            while (now() < until) { wait_frame(255, -1, 0, NULL, until - now()); }
        } else if (!strcmp(w, "ping")) {
            lk_frame_t q = { .type = LK_PING, .id = 1 };
            double t0 = now();
            lk_sess_send(&S.s, &q);
            int k = wait_frame(LK_PING, -1, 0, NULL, 3);
            if (k < 0) fail_msg("line %d: no PONG", ln); else { printf("ok   PONG in %.1f ms\n", (now() - t0) * 1000); drop_got(k); }
        } else if (!strcmp(w, "queue") || !strcmp(w, "file")) {
            int o2 = 0;
            sscanf(rest, "%23s %47s %n", a, p, &o2);
            char body[1024] = "", *tt = strstr(rest + o2, " ttl ");
            int ttl = -1;
            if (tt) { ttl = atoi(tt + 5); *tt = 0; }
            snprintf(body, sizeof body, "%s", rest + o2);
            uint64_t id = 0;
            int r;
            if (w[0] == 'f') {
                int size = atoi(body);
                char *meta = strchr(body, ' ');
                uint8_t *data = malloc((size_t)size);
                for (int i = 0; i < size; i++) data[i] = (uint8_t)(i * 13 + 5);
                r = lkq_send_file(Q, a, cur_h8, ttl, p, meta ? meta + 1 : "", meta ? (int)strlen(meta + 1) : 0, data, size, 1024 * 1024, &id);
                free(data);
            } else r = lkq_send(Q, a, cur_h8, LK_KIND_QUEUE, ttl, p, body, (int)strlen(body), 1024 * 1024, &id);
            if (r) fail_msg("line %d: %s %s %s refused (%d)", ln, w, a, p, r);
            else printf("     queued %s %s %08x:%u\n", a, p, (unsigned)(id >> 32), (unsigned)id);
            for (int k = 0; k < 200; k++) lkq_step(Q, true);   // on flash now
        } else if (!strcmp(w, "deliver")) {
            double secs = 10;
            char *wi = strstr(rest, "within ");
            if (wi) secs = atof(wi + 7);
            if (!host_durable) fail_msg("line %d: the host didn't name \"durable\" in its HELLO", ln);
            double until = now() + secs;
            int before = nacked;
            while (now() < until) {
                lkq_step(Q, true);
                int pend = 0;
                for (int i = 0; i < S.napps; i++) pend += lkq_list(Q, S.apps[i], NULL, 0);
                if (!pend) break;
                wait_frame(255, -1, 0, NULL, 0.05);
            }
            int pend = 0;
            for (int i = 0; i < S.napps; i++) pend += lkq_list(Q, S.apps[i], NULL, 0);
            if (pend) fail_msg("line %d: %d still unacknowledged after %.1f s", ln, pend, secs);
            else printf("ok   %d acknowledged\n", nacked - before);
        } else if (!strcmp(w, "pending")) {
            int pend = 0;
            for (int i = 0; i < S.napps; i++) pend += lkq_list(Q, S.apps[i], NULL, 0);
            if (pend != atoi(rest)) fail_msg("line %d: %d pending, wanted %d", ln, pend, atoi(rest));
            else printf("ok   %d pending\n", pend);
        } else if (!strcmp(w, "expect-durable")) {
            double secs = 5;
            char *wi = strstr(rest, "within ");
            if (wi) secs = atof(wi + 7);
            sscanf(rest, "%23s %47s", a, p);
            double until = now() + secs;
            int found = -1;
            while (found < 0 && now() < until) {
                for (int i = 0; i < ndelivered; i++) if (!strcmp(dlv[i].app, a) && !strcmp(dlv[i].path, p)) { found = i; break; }
                if (found < 0) { lkq_step(Q, true); wait_frame(255, -1, 0, NULL, 0.05); }
            }
            if (found < 0) fail_msg("line %d: no durable %s %s within %.1f s", ln, a, p, secs);
            else { printf("ok   durable %s %s: %s\n", a, p, dlv[found].body); memmove(&dlv[found], &dlv[found + 1], sizeof dlv[0] * (size_t)(ndelivered - found - 1)); ndelivered--; }
        } else if (!strcmp(w, "drop") || !strcmp(w, "reboot")) {
            close(S.fd);
            S.fd = -1;
            if (Q) lkq_down(Q, cur_h8);
            if (w[0] == 'r') {
                cJSON_DeleteItemFromObject(state, "epoch"); cJSON_AddNumberToObject(state, "epoch", epoch() + 1); save_state();
                // the queue and store start again from the flash image, as after a power cut
                if (Q) { free(Q); lks_close(store); Q = NULL; store = NULL; fclose(imgf); free(img); open_queue(); Q = lkq_open(store, &QIO, epoch()); }
            }
            if (!connect_paired(which)) fail_msg("line %d: no session after %s", ln, w);
        } else fail_msg("line %d: unknown word %s", ln, w);
    }
    fclose(f);
    close(S.fd);
    printf(failures ? "%d FAILED\n" : "script passes\n", failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "", *grant = NULL, *app = NULL, *script = NULL;
    int port = 7790, which = -1;
    const char *home = getenv("HOME");
#ifdef _WIN32
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    if (!home) home = getenv("USERPROFILE");
#endif
    snprintf(stateDir, sizeof stateDir, "%s/.figos/link-test", home ? home : ".");
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--state") && i + 1 < argc) snprintf(stateDir, sizeof stateDir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--grant") && i + 1 < argc) grant = argv[++i];
        else if (!strcmp(argv[i], "--app") && i + 1 < argc) app = argv[++i];
        else if (!strcmp(argv[i], "--host") && i + 1 < argc) which = atoi(argv[++i]);
        else script = argv[i];
    }
    load_state();
    if (!strcmp(cmd, "pair")) return cmd_pair(port, grant);
    if (!strcmp(cmd, "check")) return cmd_check(which, app);
    if (!strcmp(cmd, "run") && script) return cmd_run(which, script);
    if (!strcmp(cmd, "hosts")) {
        const cJSON *h;
        int i = 0;
        printf("%s (key %s)\n", myname, myfp);
        cJSON_ArrayForEach(h, cJSON_GetObjectItem(state, "hosts")) printf("  %d %s at %s:%d\n", i++, jstr(h, "name"), jstr(h, "ip"), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(h, "port")));
        return 0;
    }
    if (!strcmp(cmd, "forget")) {
        if (connect_paired(which)) {
            uint8_t pl[32];
            int n = lk_msg_encode(epoch(), "sys/forget", NULL, 0, pl, sizeof pl);
            lk_frame_t f = { .type = LK_MSG, .app = 0, .id = 1, .payload = pl, .len = (uint16_t)n };
            lk_sess_send(&S.s, &f);
            close(S.fd);
        }
        cJSON *hosts = cJSON_GetObjectItem(state, "hosts");
        int n = cJSON_GetArraySize(hosts);
        if (n) cJSON_DeleteItemFromArray(hosts, which >= 0 && which < n ? which : n - 1);
        save_state();
        printf("ok   forgot it\n");
        return 0;
    }
    fprintf(stderr, "usage: figlink pair [--port P] [--grant a,b] | check [--app ID] | run SCRIPT | hosts | forget  [--state DIR] [--host N]\n");
    return 2;
}
