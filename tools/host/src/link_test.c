// `figos-host link-test` (make test): the device under a hostile host. The host side of Link is checked against the
// fake device (`figos link test check`); this is the other way round: raw frames into the firmware's own link.c through
// the scenario network (link_fake.c), and what it does with them.
#include <stdio.h>
#include <string.h>

#include "fig_os.h"
#include "link_int.h"

typedef struct { uint8_t type, flags, app; uint32_t id; uint16_t ref; } sent_t;
extern void link__fake_inject(int slot, const lk_frame_t *f);
extern int link__fake_sent(const sent_t **out);
extern void link__fake_clear(void);
extern int link__fake_closes(void);
extern void link__fake_serves(const char *app, int v);
extern void fig__link_fake(const char *args);
extern void fig__link_init(void);
extern void fig__link_frame(void);
extern void host_clock_add(double s);

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const fig_app_t TA;
static struct {
    int msgs, reqs, sent_ev, saved, expired, durable, reach;
    uint32_t token; uint64_t op; double deadline; int sent_status;
    fig_err_t answer;                    // what on_durable returns next
    int cb, cb_status;
} T;

static void on_event(const fig_link_event_t *e, void *ctx)
{
    (void)ctx;
    switch (e->kind) {
    case FIG_LINK_EV_MESSAGE: T.msgs++; break;
    case FIG_LINK_EV_REQUEST: T.reqs++; T.token = e->request; T.op = e->msg->msg_id; T.deadline = e->msg->deadline; break;
    case FIG_LINK_EV_SENT: T.sent_ev++; T.sent_status = e->status; break;
    case FIG_LINK_EV_SAVED: T.saved++; break;
    case FIG_LINK_EV_EXPIRED: T.expired++; break;
    case FIG_LINK_EV_REACH: T.reach++; break;
    default: break;
    }
}
static fig_err_t on_durable(const fig_link_msg_t *m, void *ctx) { (void)m; (void)ctx; T.durable++; return T.answer; }
static void got(int status, const fig_link_msg_t *r, void *ctx) { (void)r; (void)ctx; T.cb++; T.cb_status = status; }

static const fig_app_t TA = { .id = "ta", .name = "Test" };

static void run(double s) { for (double t = 0; t < s; t += 0.05) { host_clock_add(0.05); fig__link_frame(); } }

static int count(uint8_t type, int ref)
{
    const sent_t *f;
    int n = link__fake_sent(&f), k = 0;
    for (int i = 0; i < n; i++) if (f[i].type == type && (ref < 0 || f[i].ref == ref)) k++;
    return k;
}

static void inject_req(uint8_t app, uint32_t id, uint32_t timeout, uint64_t op, const char *path)
{
    uint8_t pl[128];
    int n = lk_req_encode(timeout, op, path, NULL, 0, pl, sizeof pl);
    link__fake_inject(0, &(lk_frame_t){ .type = LK_REQ, .app = app, .id = id, .payload = pl, .len = (uint16_t)n });
}
static void inject_durable(uint32_t stream, uint32_t seq, const char *path)
{
    lk_durable_t d = { .stream = stream, .kind = LK_KIND_QUEUE, .left = LK_NEVER, .body = (const uint8_t *)"{}", .blen = 2 };
    snprintf(d.path, sizeof d.path, "%s", path);
    uint8_t pl[128];
    int n = lk_durable_encode(&d, pl, sizeof pl);
    link__fake_inject(0, &(lk_frame_t){ .type = LK_MSG, .flags = LK_FLAG_DURABLE, .app = 1, .id = seq, .payload = pl, .len = (uint16_t)n });
}
static void connect_host(void)
{
    // a durable message makes the device dial
    fig_link_send_t o = { .flags = FIG_LINK_QUEUE, .ttl_s = FIG_LINK_NO_EXPIRY };
    fig__link_fake("up Evil");
    fig_link_retry(&TA);
    CHECK(fig_link_send(&TA, "dial", "{}", 2, &o, NULL) == FIG_OK, "a durable send");
    run(2);
    CHECK(fig_link_reachable(&TA), "connected");
}

static void test_public_boundaries(void)
{
    // registration says what's wrong, loudly
    static const fig_app_t SECOND = { .id = "ta", .name = "Again" }, BADID = { .id = "No Spaces", .name = "x" }, NONAME = { .id = "nn" };
    CHECK(fig_app_register(NULL) == FIG_ERR_ARG, "no app");
    CHECK(fig_app_register(&BADID) == FIG_ERR_ARG, "a bad id");
    CHECK(fig_app_register(&NONAME) == FIG_ERR_ARG, "no name");
    CHECK(fig_app_register(&SECOND) == FIG_ERR_EXISTS, "a taken id");
    static fig_app_t many[56];
    static char ids[56][8];
    int ok = 0, full = 0;
    for (int i = 0; i < 56; i++) {
        snprintf(ids[i], 8, "m%d", i);
        many[i] = (fig_app_t){ .id = ids[i], .name = "M" };
        fig_err_t e = fig_app_register(&many[i]);
        ok += e == FIG_OK; full += e == FIG_ERR_FULL;
    }
    CHECK(fig_app_count() == 48 && full == 56 - ok, "the 49th app is refused (48: built-in and installed): %d apps, %d refused", fig_app_count(), full);
    CHECK(!strcmp(fig_err_str(FIG_ERR_FULL), "FIG_ERR_FULL: no room") && fig_err_str(-999), "fig_err_str");

    // settings are per app, and an app reaches only its own
    static const fig_app_t OTHER = { .id = "other", .name = "O" };
    char v[16];
    settings_set("pass", "secret");
    CHECK(!fig_settings_get(&TA, "pass", v, sizeof v) && !v[0], "an app read the system's setting");
    CHECK(fig_settings_set(&TA, "k", "mine") && fig_settings_get(&TA, "k", v, sizeof v) && !strcmp(v, "mine"), "its own");
    CHECK(!fig_settings_get(&OTHER, "k", v, sizeof v), "another app's");
    CHECK(!fig_settings_set(NULL, "k", "x") && !fig_settings_set(&TA, "", "x") && !fig_settings_set(&TA, "a/b", "x") &&
          !fig_settings_set(&TA, "sixteen-letters!", "x") && !fig_settings_get(&TA, NULL, v, sizeof v) && !fig_settings_get(&TA, "k", NULL, 4), "bad arguments");
    CHECK(settings_erase_apps() && !fig_settings_get(&TA, "k", v, sizeof v), "Reset app data erases them");
    CHECK(settings_get("pass", v, sizeof v) && !strcmp(v, "secret"), "and keeps the system's");

    // the store's boundary
    CHECK(fig_store_put(&TA, "k", NULL, 4) == FIG_ERR_ARG, "NULL with a length");
    fig_store_txn_t *t = fig_store_begin(&TA);
    CHECK(t && fig_store_txn_put(t, "k", NULL, 4) != FIG_OK, "a transaction refuses it too");
    fig_store_abort(t);
    CHECK(fig_store_get(&TA, "k", NULL, 8, NULL) == FIG_ERR_ARG && fig_store_get(&TA, "k", v, -1, NULL) == FIG_ERR_ARG, "reads");

    // the HTTP client's
    CHECK(fig_http_request(NULL, NULL, NULL) == FIG_ERR_ARG, "no request");
    CHECK(fig_http_request(&(fig_http_request_t){ .url = "https://x", .method = "BREW" }, NULL, NULL) == FIG_ERR_ARG, "a bad method");
    CHECK(fig_http_request(&(fig_http_request_t){ .url = "https://x", .len = 4 }, NULL, NULL) == FIG_ERR_ARG, "a body with no pointer");
    CHECK(fig_http_request(&(fig_http_request_t){ .url = "https://x", .body = v, .len = FIG_HTTP_BODY_MAX + 1 }, NULL, NULL) == FIG_ERR_TOO_BIG, "too long");
    CHECK(fig_http_request(&(fig_http_request_t){ .url = "https://x", .method = "POST", .body = "{}", .len = 2,
                                                  .headers = (fig_http_header_t[]){ { "X-Key", "v" } }, .nheaders = 1 }, NULL, NULL) > 0, "a POST with a header");
    CHECK(fig_http_get(NULL, 0, NULL, NULL) == FIG_ERR_ARG, "no URL");
    CHECK(fig_link_request(&TA, "a", NULL, 0, &(fig_link_req_t){ .timeout_ms = 60001 }, NULL, NULL) == FIG_ERR_ARG, "a timeout past the most");
}

int link_test(void)
{
    fig_app_register(&TA);
    fig__link_init();
    fig__link_fake("ack on");
    fig_link_register(&TA, &(fig_link_app_t){ .on_event = on_event, .on_durable = on_durable, .version = 3 });
    fig__link_fake("host Evil|Mac|ta:ta.all granted");
    link__fake_serves("ta", 9);
    run(0.2);

    // the milestones of a durable send: saved on this device, then the host has it
    connect_host();
    CHECK(T.saved == 1 && T.sent_ev == 1 && T.sent_status == 0, "EV_SAVED, then EV_SENT (saved %d, sent %d, status %d)", T.saved, T.sent_ev, T.sent_status);

    // the host's version of the app's messages is told to the app; a mismatch isn't Link's to refuse
    fig_link_host_t hs[2];
    CHECK(fig_link_hosts(&TA, hs, 2) == 1 && hs[0].app_version == 9, "app_version %d", hs[0].app_version);

    // a reply only counts for its own session, app and request
    fig_link_req_t ro = { .timeout_ms = 2000 };
    int id = fig_link_request(&TA, "nothing/here", NULL, 0, &ro, got, NULL);
    CHECK(id > 0, "a request: %d", id);
    run(0.2);
    const sent_t *f; int n = link__fake_sent(&f);
    uint32_t fid = 0;
    for (int i = 0; i < n; i++) if (f[i].type == LK_REQ) fid = f[i].id;
    link__fake_inject(0, &(lk_frame_t){ .type = LK_RSP, .app = 0, .id = fid });          // the wrong app
    link__fake_inject(0, &(lk_frame_t){ .type = LK_RSP, .app = 7, .id = fid });
    link__fake_inject(0, &(lk_frame_t){ .type = LK_RSP, .app = 1, .id = fid + 100 });    // the wrong id
    run(0.2);
    CHECK(T.cb == 0, "a reply from the wrong app or id was taken");
    link__fake_inject(0, &(lk_frame_t){ .type = LK_RSP, .app = 1, .id = fid });
    run(0.2);
    CHECK(T.cb == 1 && T.cb_status == 0, "the right reply: %d, status %d", T.cb, T.cb_status);
    link__fake_inject(0, &(lk_frame_t){ .type = LK_RSP, .app = 1, .id = fid });          // once
    run(0.2);
    CHECK(T.cb == 1, "a second reply was taken");

    // a request in flight when the session dies ends unknown; the old id means nothing in the next session
    T.cb = 0;
    id = fig_link_request(&TA, "nothing/here", NULL, 0, &ro, got, NULL);
    run(0.2);
    n = link__fake_sent(&f);
    for (int i = 0; i < n; i++) if (f[i].type == LK_REQ) fid = f[i].id;
    fig__link_fake("drop Evil");
    run(0.5);
    CHECK(T.cb == 1 && T.cb_status == FIG_ERR_TIMEOUT, "a drop mid-request: %d, status %d", T.cb, T.cb_status);
    connect_host();
    T.cb = 0;
    link__fake_inject(0, &(lk_frame_t){ .type = LK_RSP, .app = 1, .id = fid });
    run(0.2);
    CHECK(T.cb == 0, "an answer from the session before was taken");

    // request timeouts: 0 and past the maximum refused, the app never hears of them; valid ones honoured, not cut to 30 s
    link__fake_clear();
    inject_req(1, 50, 0, 1, "act");
    inject_req(1, 51, 60001, 2, "act");
    inject_req(1, 52, 0xFFFFFFFFu, 3, "act");
    run(0.2);
    CHECK(T.reqs == 0 && count(LK_RSP, LK_E_EXPIRED) == 3, "bad timeouts: %d reached the app, %d refused", T.reqs, count(LK_RSP, LK_E_EXPIRED));
    inject_req(1, 53, 45000, 0xABCDEF0012345678ull, "act");
    run(0.2);
    CHECK(T.reqs == 1 && T.op == 0xABCDEF0012345678ull, "the sender's operation id: %llx", (unsigned long long)T.op);
    CHECK(T.deadline > fig_now() + 44 && T.deadline <= fig_now() + 45, "the deadline is exposed: %.1f s left", T.deadline - fig_now());
    uint32_t tok = T.token;
    for (double t = 0; t < 40; t += 3) { fig_link_send(&TA, "keep", NULL, 0, NULL, NULL); run(3); }   // (a session kept up)
    CHECK(fig_link_request_live(&TA, tok), "live before its deadline, 40 s in");
    CHECK(fig_link_reply(&TA, tok, FIG_OK, "ok", 2) == FIG_OK, "45 s is honoured: a reply 40 s in");
    CHECK(count(LK_RSP, 0) >= 1, "the reply went");
    inject_req(1, 54, 1000, 5, "act");
    run(0.2);
    tok = T.token;
    run(1.2);
    CHECK(!fig_link_request_live(&TA, tok), "not live past its deadline");
    CHECK(fig_link_reply(&TA, tok, FIG_OK, NULL, 0) == FIG_ERR_EXPIRED, "too late to reply");

    // malformed and misaddressed frames: dropped or refused, nothing reaches the app, the session survives the refusals
    link__fake_clear(); T.msgs = T.reqs = 0;
    uint8_t junk[3] = { 1, 2, 3 };
    link__fake_inject(0, &(lk_frame_t){ .type = LK_REQ, .app = 1, .id = 60, .payload = junk, .len = 3 });
    link__fake_inject(0, &(lk_frame_t){ .type = LK_MSG, .app = 1, .id = 61, .payload = junk, .len = 3 });
    inject_req(9, 62, 1000, 6, "act");                                                  // an index not in the table
    run(0.2);
    CHECK(T.msgs == 0 && T.reqs == 0, "junk reached the app");
    CHECK(count(LK_RSP, LK_E_UNKNOWN_APP) == 1, "an unknown index is refused");
    CHECK(fig_link_reachable(&TA), "the session survives");

    // sys/logs without the user's yes on the device: denied
    link__fake_clear();
    inject_req(0, 63, 1000, 7, "sys/logs");
    inject_req(0, 64, 1000, 8, "sys/other");
    run(0.2);
    CHECK(count(LK_RSP, LK_E_DENIED) == 2, "the logs without an approval: %d denied", count(LK_RSP, LK_E_DENIED));
    extern void fig_alert_put_away(void);
    fig_alert_put_away();

    // a durable message the app can't take now: nothing recorded, nothing acknowledged, the session closes, it comes again
    link__fake_clear(); T.durable = 0;
    T.answer = FIG_ERR_FULL;
    inject_durable(0xBEEF, 1, "note/a");
    run(0.3);
    CHECK(T.durable == 1 && count(LK_ACK, -1) == 0 && link__fake_closes() == 1, "storage full: delivered %d, %d acks, %d closes", T.durable, count(LK_ACK, -1), link__fake_closes());
    T.answer = FIG_OK;
    fig_link_retry(&TA);
    connect_host();
    link__fake_clear();
    inject_durable(0xBEEF, 1, "note/a");
    run(0.3);
    CHECK(T.durable == 2 && count(LK_ACK, 0) == 1, "it came again and was taken: delivered %d, %d acks", T.durable, count(LK_ACK, 0));
    inject_durable(0xBEEF, 1, "note/a");                                                 // a lost ACK: not handled twice
    run(0.3);
    CHECK(T.durable == 2 && count(LK_ACK, 0) == 2, "a resend isn't delivered: %d", T.durable);
    // refused for good: acknowledged with its refusal, and not delivered again
    link__fake_clear();
    T.answer = FIG_ERR_ARG;
    inject_durable(0xBEEF, 2, "note/b");
    run(0.3);
    CHECK(T.durable == 3 && count(LK_ACK, LK_E_REMOTE) == 1 && link__fake_closes() == 0, "a refusal is an ACK: %d", count(LK_ACK, LK_E_REMOTE));
    inject_durable(0xBEEF, 2, "note/b");
    run(0.3);
    CHECK(T.durable == 3, "a refused message isn't delivered again");
    T.answer = FIG_OK;

    // the grant goes in the middle of things: what's queued is dropped (DENIED), what comes is refused
    fig__link_fake("ack off");
    fig_link_send_t q = { .flags = FIG_LINK_QUEUE, .ttl_s = FIG_LINK_NO_EXPIRY };
    T.sent_ev = 0;
    CHECK(fig_link_send(&TA, "note/x", "{}", 2, &q, NULL) == FIG_OK, "queued");
    run(0.3);
    int hostn = 0; (void)hostn;
    link_host_grant(0, "ta", false);
    run(0.3);
    CHECK(T.sent_ev == 1 && T.sent_status == FIG_ERR_DENIED, "revoked mid-transfer: %d, status %d", T.sent_ev, T.sent_status);
    link__fake_clear();
    int was = T.durable;
    inject_durable(0xBEEF, 3, "note/c");
    inject_req(1, 70, 1000, 9, "act");
    run(0.3);
    CHECK(T.durable == was, "a revoked host's durable message was delivered");
    CHECK(T.reqs == 0, "a revoked host's request was delivered");

    test_public_boundaries();

    printf("link-test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
