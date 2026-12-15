// figOS Link's network as a scenario plays it (the host harness's test and scenario runs; `figos sim --link` uses the
// real one, link_net.c). Hosts, their answers and pairings come from `link …` lines (tools/host/README.md):
//
//   link host NAME|COMPUTER|app[:cap,cap][;app…][|APP] [granted]   a paired host app (granted: its apps switched on;
//                                                            APP: the Mac app it says it runs in, "Controller Host")
//   link up NAME, link down NAME [WHY]                       it answers / it doesn't: WHY asleep (the default: the Mac
//                                                            doesn't answer), app (the Mac does, its host app doesn't),
//                                                            other (the Mac is on another network), silent (it answers
//                                                            TCP, then nothing), away (it closes the door: forgotten)
//   link wifi off|on                                         this device's Wi-Fi
//   link reply PATH STATUS TEXT|-                            a request on PATH gets STATUS (0, or a FIG_ERR_* name) and TEXT
//   link hold, link release                                  replies wait / come
//   link msg NAME|APP|PATH|TEXT                              a message from that host app
//   link pair NAME|COMPUTER|app[:caps][;app…]                a host app connects to the open pairing window (code 123 456)
//   link pair-confirm, link pair-decline, link pair-mismatch  what the computer does
//   link drop NAME                                           its session dies (a request in flight times out)
//   link ack on|off                                          (L2) the host app acknowledges durable messages (on), or
//                                                            keeps them unacknowledged (off: they stay queued)
//   link queue NAME|APP|PATH|TEXT                            (L2) a durable message from that host app
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fig_os.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "figos.h"
#include "link_int.h"
#include "lk_crypto.h"

bool host_link_fake = true;

typedef struct { uint8_t type, flags, app; uint32_t id; uint16_t ref; } link_fake_frame_t;

#define MAXQ 32
typedef struct {
    link_ev_t q[MAXQ];
    double qat[MAXQ];
    int nq;
    bool hold;
    struct { char path[48]; int status; char text[2048]; } rules[16];
    int nrules;
    struct { bool used, up; int why; char name[48], app[32]; } fh[LK_MAX_HOSTS];
    bool pairing, pair_allowed, pair_confirmed;
    lk_pair_info_t pinfo;
    bool noack;                          // durable messages aren't acknowledged
    struct { uint32_t S, H, have; } rx[LK_MAX_HOSTS][LK_MAX_HAPPS + 1];   // the host's receiver state per slot and app index
    uint32_t qseq[LK_MAX_HOSTS];         // its own durable sequence (to the device)
    // for the conformance test (tools/host/src/link_test.c): what the device sent, what it closed, what the host says
    link_fake_frame_t sent[64];
    int nsent, closes;
    char serve_id[24];
    int serve_v;
} fake_t;
static fake_t *F;                        // PSRAM, at first use (the OS's statics are internal RAM's budget)
#define q F->q
#define qat F->qat
#define nq F->nq
#define hold F->hold
#define rules F->rules
#define nrules F->nrules
#define fh F->fh
#define pairing F->pairing
#define pair_allowed F->pair_allowed
#define pair_confirmed F->pair_confirmed
#define pinfo F->pinfo
static bool fake(void) { if (!F) F = heap_caps_calloc(1, sizeof *F, MALLOC_CAP_SPIRAM); return F != NULL; }

static double tnow(void) { return fig_now(); }
static void *dup(const void *p, size_t n) { char *d = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM); memcpy(d, p, n); d[n] = 0; return d; }

static void post_at(link_ev_t e, double at)
{
    if (nq >= MAXQ) { if (e.data) heap_caps_free(e.data); return; }
    q[nq] = e; qat[nq++] = at;
}
static void post(link_ev_t e) { post_at(e, 0); }

bool link_net_poll(link_ev_t *e)
{
    if (!fake()) return false;
    for (int i = 0; i < nq; i++) {
        if (qat[i] > tnow() || (hold && q[i].kind == NE_FRAME)) continue;
        *e = q[i];
        memmove(&q[i], &q[i + 1], sizeof q[0] * (size_t)(nq - i - 1));
        memmove(&qat[i], &qat[i + 1], sizeof qat[0] * (size_t)(nq - i - 1));
        nq--;
        return true;
    }
    return false;
}

void link_net_start(const uint8_t priv[32]) { (void)priv; }
int link_net_room(void) { return 8; }

static int slot_of(const char *name)
{
    for (int k = 0; k < link_host_count(); k++) {
        const lk_hostrec_t *r = link_host_at(k);
        if (!strcmp(r->name, name)) {
            for (int i = 0; i < LK_MAX_HOSTS; i++) if (fh[i].used && !strcmp(fh[i].name, name)) return i;
        }
    }
    return -1;
}

static void pair_post(lk_pair_state_t st, int fail, bool aborted)
{
    pinfo.state = st; pinfo.fail = fail; pinfo.peer_aborted = aborted; pinfo.host_confirmed = pair_confirmed;
    post((link_ev_t){ .kind = NE_PAIR, .data = dup(&pinfo, sizeof pinfo), .len = sizeof pinfo });
}

// a durable message from the device, as a host following §5.8 handles it (logged; acknowledged unless `link ack off`)
static void durable_in(int slot, const lk_frame_t *f)
{
    lk_durable_t d;
    if (slot < 0 || slot >= LK_MAX_HOSTS || f->app > LK_MAX_HAPPS || lk_durable_decode(f->payload, f->len, f->flags & LK_FLAG_FILE, &d)) return;
    if (F->noack) { ESP_LOGI("link-fake", "durable %s seq %u: not acknowledged (link ack off)", d.path, (unsigned)f->id); return; }
    typeof(F->rx[0][0]) *r = &F->rx[slot][f->app];
    if (d.stream != r->S) { r->S = d.stream; r->H = 0; }
    bool last = !d.file || d.offset + d.blen >= d.total;
    if (f->id <= r->H) { if (!d.file || !d.offset) ESP_LOGI("link-fake", "durable %s seq %u: a resend, acknowledged again", d.path, (unsigned)f->id); else return; }
    else if (!last) return;
    else {
        if (d.file) ESP_LOGI("link-fake", "durable file %s seq %u: %u bytes", d.path, (unsigned)f->id, (unsigned)d.total);
        else ESP_LOGI("link-fake", "durable %s seq %u: %.*s", d.path, (unsigned)f->id, (int)d.blen, (const char *)d.body);
        r->H = f->id;
    }
    uint8_t pl[4] = { (uint8_t)(d.stream >> 24), (uint8_t)(d.stream >> 16), (uint8_t)(d.stream >> 8), (uint8_t)d.stream };
    uint8_t *a = heap_caps_malloc(LK_FRAME_HDR + 4, MALLOC_CAP_SPIRAM);
    lk_frame_t af = { .type = LK_ACK, .app = f->app, .id = r->H, .payload = pl, .len = 4 };
    int an = lk_frame_encode(&af, a, LK_FRAME_HDR + 4);
    post_at((link_ev_t){ .kind = NE_FRAME, .slot = slot, .data = a, .len = an }, tnow() + 0.05);
}

static void frame_out(int slot, const uint8_t *b, int n)
{
    lk_frame_t f;
    if (lk_frame_decode(b, (size_t)n, &f)) return;
    if (F->nsent < 64) F->sent[F->nsent++] = (link_fake_frame_t){ f.type, f.flags, f.app, f.id, f.ref };
    if (f.type == LK_MSG && (f.flags & LK_FLAG_DURABLE)) { durable_in(slot, &f); return; }
    if (f.type != LK_REQ) return;
    uint32_t to; uint64_t op; char path[LK_PATH_MAX + 1]; const uint8_t *body; size_t bl;
    if (lk_req_decode(f.payload, f.len, &to, &op, path, &body, &bl)) return;
    ESP_LOGI("link-fake", "request %s %.*s", path, (int)bl, (const char *)body);
    for (int i = nrules - 1; i >= 0; i--) {
        if (strcmp(rules[i].path, path)) continue;
        size_t tl = strlen(rules[i].text);
        uint8_t *r = heap_caps_malloc(LK_FRAME_HDR + tl, MALLOC_CAP_SPIRAM);
        lk_frame_t rf = { .type = LK_RSP, .app = f.app, .id = f.id, .ref = (uint16_t)rules[i].status, .payload = (const uint8_t *)rules[i].text, .len = (uint16_t)tl };
        int rn = lk_frame_encode(&rf, r, LK_FRAME_HDR + tl);
        post_at((link_ev_t){ .kind = NE_FRAME, .slot = slot, .data = r, .len = rn }, tnow() + 0.05);
        return;
    }
}

void link_net_cmd(const link_cmd_t *c)
{
    if (!fake()) return;
    switch (c->kind) {
    case NC_PAIR_OPEN: pairing = true; pair_allowed = pair_confirmed = false; post((link_ev_t){ .kind = NE_PAIR_LISTENING, .ip = 0x2a01a8c0, .port = LK_PAIR_PORT }); break;
    case NC_PAIR_CLOSE: pairing = false; break;
    case NC_PAIR_ALLOW: pair_allowed = true; pair_post(pair_confirmed ? LK_PAIR_STORE : LK_PAIR_DONE_WAIT, 0, false); break;
    case NC_PAIR_ABORT: break;
    case NC_PAIR_STORED: pair_post(LK_PAIR_PAIRED, 0, false); pairing = false; break;
    case NC_CONNECT: {
        bool up = c->slot >= 0 && c->slot < LK_MAX_HOSTS && fh[c->slot].used && fh[c->slot].up;
        extern bool host_net_down;
        if (host_net_down) { post_at((link_ev_t){ .kind = NE_DOWN, .slot = c->slot, .reason = LK_DOWN_NO_WIFI }, tnow() + 0.1); break; }
        if (!up) {
            int why = c->slot >= 0 && c->slot < LK_MAX_HOSTS && fh[c->slot].why ? fh[c->slot].why : LK_DOWN_MAC_SILENT;
            post_at((link_ev_t){ .kind = NE_DOWN, .slot = c->slot, .reason = why }, tnow() + (why == LK_DOWN_TIMEOUT ? 3.0 : 0.3));
            break;
        }
        // the host's HELLO: what it serves, from its record (caps as at pairing)
        char hello[512], serves[64] = "";
        if (F->serve_v) snprintf(serves, sizeof serves, "{\"id\":\"%s\",\"v\":%d}", F->serve_id, F->serve_v);
        int n = snprintf(hello, sizeof hello, "{\"link\":[1,0],\"name\":\"%s\",\"serves\":[%s],\"features\":[\"durable\"],"
                         "\"where\":{\"app\":\"%s\",\"login\":false,\"mac\":\"02:00:00:00:00:01\"}}", fh[c->slot].name, serves, fh[c->slot].app);
        post_at((link_ev_t){ .kind = NE_UP, .slot = c->slot, .ip = c->ip, .port = c->port, .data = dup(hello, (size_t)n), .len = n }, tnow() + 0.15);
        break;
    }
    case NC_CLOSE: F->closes++; break;
    case NC_FRAME: frame_out(c->slot, c->data, c->len); break;
    }
    if (c->data) heap_caps_free(c->data);
}

// "app:cap,cap;app2" into a pairing request's apps
static int parse_apps(char *s, lk_app_req_t *out, int max)
{
    int n = 0;
    for (char *a = strtok(s, ";"); a && n < max; a = strtok(NULL, ";")) {
        char *colon = strchr(a, ':');
        if (colon) *colon = 0;
        memset(&out[n], 0, sizeof out[n]);
        snprintf(out[n].id, sizeof out[n].id, "%s", a);
        if (colon) snprintf(out[n].caps, sizeof out[n].caps, "%s", colon + 1);
        n++;
    }
    return n;
}

extern int link__add_host(const lk_hostrec_t *r);

void fig__link_fake(const char *args)
{
    if (!fake()) return;
    char w[16] = "", rest[2200] = "";
    sscanf(args, "%15s %2199[^\n]", w, rest);
    if (!strcmp(w, "host")) {
        char *granted = strstr(rest, " granted");
        if (granted) *granted = 0;
        char *name = strtok(rest, "|"), *comp = strtok(NULL, "|"), *apps = strtok(NULL, "|"), *mapp = strtok(NULL, "|");
        if (!name) return;
        lk_hostrec_t r = { 0 };
        lk_sha256((lk_part_t[]){ { "fake host ", 10 }, { name, strlen(name) } }, 2, r.pub);
        snprintf(r.name, sizeof r.name, "%s", name);
        snprintf(r.computer, sizeof r.computer, "%s", comp ? comp : "Mac");
        r.ip = 0x0a01a8c0; r.port = 49200; r.paired_at = 1792251420;
        lk_app_req_t a[LK_MAX_HAPPS];
        int n = apps ? parse_apps(apps, a, LK_MAX_HAPPS) : 0;
        for (int i = 0; i < n; i++) { memcpy(r.apps[i].id, a[i].id, sizeof r.apps[i].id); snprintf(r.apps[i].caps, sizeof r.apps[i].caps, "%s", a[i].caps); r.apps[i].granted = granted != NULL; }
        r.napps = (uint8_t)n;
        int s = link__add_host(&r);
        if (s >= 0) { fh[s].used = true; fh[s].up = false; snprintf(fh[s].name, sizeof fh[s].name, "%s", name); snprintf(fh[s].app, sizeof fh[s].app, "%s", mapp ? mapp : ""); }
    } else if (!strcmp(w, "wifi")) {
        extern bool host_net_down;
        host_net_down = !strcmp(rest, "off");
    } else if (!strcmp(w, "up") || !strcmp(w, "down")) {
        char *why = strrchr(rest, ' ');
        int reason = LK_DOWN_MAC_SILENT;
        if (why && w[0] == 'd') {
            static const struct { const char *w; int r; } k[] = { { "asleep", LK_DOWN_MAC_SILENT }, { "app", LK_DOWN_NO_LISTENER },
                { "other", LK_DOWN_OTHER_NET }, { "silent", LK_DOWN_TIMEOUT }, { "away", LK_DOWN_TURNED_AWAY } };
            for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (!strcmp(why + 1, k[i].w)) { reason = k[i].r; *why = 0; break; }
        }
        int s = slot_of(rest);
        if (s >= 0) { fh[s].up = w[0] == 'u'; fh[s].why = reason; }
        if (s >= 0 && w[0] == 'd') post((link_ev_t){ .kind = NE_DOWN, .slot = s, .reason = LK_DOWN_CLOSED });
    } else if (!strcmp(w, "drop")) {
        int s = slot_of(rest);
        if (s >= 0) post((link_ev_t){ .kind = NE_DOWN, .slot = s, .reason = LK_DOWN_TIMEOUT });
    } else if (!strcmp(w, "reply")) {
        char path[48] = "", st[24] = "";
        int off = 0;
        if (sscanf(rest, "%47s %23s %n", path, st, &off) < 2 || nrules >= 16) return;
        static const char *names[] = { "0", "DENIED", "OFFLINE", "NO_HOST", "TIMEOUT", "FULL", "TOO_BIG", "BUSY", "EXPIRED", "REMOTE" };
        int status = atoi(st);
        for (int i = 1; i < 10; i++) if (!strcmp(st, names[i])) status = i;
        snprintf(rules[nrules].path, sizeof rules[nrules].path, "%s", path);
        rules[nrules].status = status;
        snprintf(rules[nrules].text, sizeof rules[nrules].text, "%s", strcmp(rest + off, "-") ? rest + off : "");
        nrules++;
    } else if (!strcmp(w, "ack")) F->noack = !strcmp(rest, "off");
    else if (!strcmp(w, "queue")) {
        char name[48] = "", app[24] = "", path[48] = "";
        int off = 0;
        if (sscanf(rest, "%47[^|]|%23[^|]|%47[^|]|%n", name, app, path, &off) < 3) return;
        int s = slot_of(name);
        if (s < 0) return;
        const lk_hostrec_t *r = NULL;
        for (int k = 0; k < link_host_count(); k++) if (!strcmp(link_host_at(k)->name, name)) r = link_host_at(k);
        int idx = 0, i = 0;
        for (int k = 0; r && k < r->napps; k++) if (r->apps[k].granted && link_app_by_id(r->apps[k].id)) { i++; if (!strcmp(r->apps[k].id, app)) idx = i; }
        uint8_t pl[1024], *b = heap_caps_malloc(LK_FRAME_HDR + sizeof pl, MALLOC_CAP_SPIRAM);
        lk_durable_t d = { .stream = 0xF00D0000u + (uint32_t)s, .kind = LK_KIND_QUEUE, .left = LK_NEVER, .body = (const uint8_t *)rest + off, .blen = strlen(rest + off) };
        snprintf(d.path, sizeof d.path, "%s", path);
        int pn = lk_durable_encode(&d, pl, sizeof pl);
        lk_frame_t f = { .type = LK_MSG, .flags = LK_FLAG_DURABLE, .app = (uint8_t)idx, .id = ++F->qseq[s], .payload = pl, .len = (uint16_t)(pn > 0 ? pn : 0) };
        int n = lk_frame_encode(&f, b, LK_FRAME_HDR + sizeof pl);
        post((link_ev_t){ .kind = NE_FRAME, .slot = s, .data = b, .len = n });
    } else if (!strcmp(w, "hold")) hold = true;
    else if (!strcmp(w, "release")) hold = false;
    else if (!strcmp(w, "msg")) {
        char name[48] = "", app[24] = "", path[48] = "";
        int off = 0;
        if (sscanf(rest, "%47[^|]|%23[^|]|%47[^|]|%n", name, app, path, &off) < 3) return;
        int s = slot_of(name);
        if (s < 0) return;
        // the app's index in this session: its place among the host's granted apps (as hello_for numbers them)
        const lk_hostrec_t *r = NULL;
        for (int k = 0; k < link_host_count(); k++) if (!strcmp(link_host_at(k)->name, name)) r = link_host_at(k);
        int idx = 0, i = 0;
        for (int k = 0; r && k < r->napps; k++) if (r->apps[k].granted && link_app_by_id(r->apps[k].id)) { i++; if (!strcmp(r->apps[k].id, app)) idx = i; }
        uint8_t pl[512], *b = heap_caps_malloc(LK_FRAME_HDR + sizeof pl, MALLOC_CAP_SPIRAM);
        int pn = lk_msg_encode(7, path, rest + off, strlen(rest + off), pl, sizeof pl);
        lk_frame_t f = { .type = LK_MSG, .app = (uint8_t)idx, .id = 1, .payload = pl, .len = (uint16_t)(pn > 0 ? pn : 0) };
        int n = lk_frame_encode(&f, b, LK_FRAME_HDR + sizeof pl);
        post((link_ev_t){ .kind = NE_FRAME, .slot = s, .data = b, .len = n });
    } else if (!strcmp(w, "pair")) {
        if (!pairing) return;
        char *name = strtok(rest, "|"), *comp = strtok(NULL, "|"), *apps = strtok(NULL, "|");
        memset(&pinfo, 0, sizeof pinfo);
        snprintf(pinfo.host_name, sizeof pinfo.host_name, "%s", name ? name : "Host");
        snprintf(pinfo.computer, sizeof pinfo.computer, "%s", comp ? comp : "Mac");
        snprintf(pinfo.platform, sizeof pinfo.platform, "macos");
        snprintf(pinfo.code, sizeof pinfo.code, "123456");
        lk_sha256((lk_part_t[]){ { "fake host ", 10 }, { pinfo.host_name, strlen(pinfo.host_name) } }, 2, pinfo.host_pub);
        pinfo.peer_ip = 0x0a01a8c0; pinfo.host_port = 49200;
        pinfo.napps = apps ? parse_apps(apps, pinfo.apps, LK_MAX_REQ_APPS) : 0;
        pair_post(LK_PAIR_DECIDE, 0, false);
    } else if (!strcmp(w, "pair-confirm")) {
        pair_confirmed = true;
        pair_post(pair_allowed ? LK_PAIR_STORE : LK_PAIR_DECIDE, 0, false);
    } else if (!strcmp(w, "pair-decline")) pair_post(LK_PAIR_FAILED, LK_AB_DECLINED, true);
    else if (!strcmp(w, "pair-mismatch")) pair_post(LK_PAIR_FAILED, LK_AB_MAC, false);
    else ESP_LOGW("link-fake", "unknown: link %s", args);
}

// ----- the conformance test's hands (tools/host/src/link_test.c): a hostile host's raw frames -----

void link__fake_inject(int slot, const lk_frame_t *f)
{
    if (!fake()) return;
    size_t cap = LK_FRAME_HDR + f->len;
    uint8_t *b = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    int n = lk_frame_encode(f, b, cap);
    post((link_ev_t){ .kind = NE_FRAME, .slot = slot, .data = b, .len = n });
}
int link__fake_sent(const link_fake_frame_t **out) { if (!fake()) return 0; *out = F->sent; return F->nsent; }
void link__fake_clear(void) { if (fake()) F->nsent = F->closes = 0; }
int link__fake_closes(void) { return fake() ? F->closes : 0; }
void link__fake_serves(const char *app, int v) { if (fake()) { snprintf(F->serve_id, sizeof F->serve_id, "%s", app); F->serve_v = v; } }
