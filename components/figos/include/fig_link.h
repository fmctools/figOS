// figOS Link for apps give an app a computer side. The OS owns the
// pairing, the keys, the per-app grants and the transport; an app talks only to the host apps the user granted it,
// with live messages and requests. A host app is any program on a computer built on the Link protocol (usually with
// the reference library, link/js: @figos/link). AGENTS.md, "Give your app a computer side", says how.
//
//   static void on_link(const fig_link_event_t *e, void *ctx) { if (e->kind == FIG_LINK_EV_MESSAGE) … }
//   static void on_start(void) { fig_link_register(&MY_APP, &(fig_link_app_t){ .on_event = on_link }); }
//   fig_link_request(&MY_APP, "act", body, len, 0, 1000, got_reply, NULL);   // got_reply(status, reply, ctx) later
//
// Everything is per app: an app names itself (its fig_app_t) and reaches only its own namespace. Callbacks run on the
// frame loop (apps stay resident, so they run whether or not the app's screen shows). Nothing blocks.
//
// Phase L1 live messages (FIG_LINK_NOW) and requests over the LAN. Phase L2 durable messages
// (FIG_LINK_QUEUE, FIG_LINK_LATEST) and files, kept on flash until the host app acknowledges them, delivered at least
// once and in order (the host drops resends by number): a note made while the Mac sleeps lands once when it wakes.
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct fig_app;
struct cJSON;

#include "fig_err.h"                    // fig_err_t, FIG_OK, FIG_ERR_* 
#define FIG_LINK_BODY_MAX 4000           // a message's or request's body, bytes (the frame holds the path too)

typedef struct {
    uint32_t host;                       // the host app it came from (fig_link_hosts' id)
    uint64_t msg_id;                     // the sender's id for it, the same on a resend: an idempotency key
    const char *path;                    // the app's own route, "note/add" (≤ 47 bytes of a-z 0-9 . _ / -)
    const void *body;                    // bytes (in PSRAM), valid only during the callback: copy what you keep
    int len;
    int status;                          // a reply's: 0, or the host's FIG_ERR_* (FIG_ERR_REMOTE: body says why)
    bool durable;                        // a durable message (on_durable; EV_SAVED, EV_SENT, EV_EXPIRED)
    double deadline;                     // a request or a durable message: fig_now() past which it mustn't be acted on (< 0: never)
} fig_link_msg_t;

typedef enum {
    FIG_LINK_EV_MESSAGE,                 // msg: a live message from a host app (durable ones: on_durable)
    FIG_LINK_EV_REQUEST,                 // msg + request: answer with fig_link_reply(request) before msg->deadline
    FIG_LINK_EV_REACH,                   // reachable, host: a host app granted to this app connected or went away
    FIG_LINK_EV_SENT,                    // msg (path, msg_id), status: a durable message acknowledged (0), refused by
                                         //   the host for good (FIG_ERR_*), or dropped (FIG_ERR_DENIED: the grant went)
    FIG_LINK_EV_EXPIRED,                 // msg, status: it ran out of time unsent (FIG_ERR_EXPIRED), or after it was
                                         //   sent (FIG_ERR_TIMEOUT: the host may have it)
    FIG_LINK_EV_GRANTS,                  // the user changed what this app may reach (a grant, a pairing, a forget)
    FIG_LINK_EV_SAVED,                   // msg (path, msg_id): a durable message is on this device's flash: it survives a restart
} fig_link_ev_kind_t;

typedef struct {                         // one extensible event (fields grow at the end)
    fig_link_ev_kind_t kind;
    const fig_link_msg_t *msg;
    uint32_t request;                    // REQUEST: the token for fig_link_reply
    bool reachable;                      // REACH
    uint32_t host;                       // REACH, GRANTS: which host app
    int status;                          // SENT, EXPIRED
} fig_link_event_t;

typedef struct {
    void (*on_event)(const fig_link_event_t *e, void *ctx);
    /// A durable message from a host app. Return FIG_OK once it's safe (written to your store): the host is told, and it
    /// won't come again. Return FIG_ERR_BUSY, _FULL, _IO or _NO_MEM when you can't take it now: nothing is recorded and the
    /// host sends it again later. Any other error refuses it for good, and the host is told that. NULL: every durable
    /// message is refused. Use msg_id for idempotency: a crash after your write brings it again.
    fig_err_t (*on_durable)(const fig_link_msg_t *m, void *ctx);
    void *ctx;
    uint16_t version;                    // this app's own message version, told to hosts in HELLO (0: 1)
    uint32_t outbox_bytes;               // its durable messages and files on flash, at most (0: 64 KB; at most 1 MB)
} fig_link_app_t;

/// In on_start: this app uses Link (copied). Its screen in front then holds a session to its granted host apps, so a
/// press is one LAN round trip.
fig_err_t fig_link_register(const struct fig_app *app, const fig_link_app_t *cfg);

// ----- permission: "Connected devices", per app and per host app -----
typedef enum { FIG_LINK_ASK, FIG_LINK_ALLOWED, FIG_LINK_DENIED } fig_link_perm_t;
/// host 0: any. ASK: no paired host app serves this app yet; DENIED: some do, none granted.
fig_link_perm_t fig_link_permission(const struct fig_app *app, uint32_t host);
/// Opens Settings › Connected devices (pairing when nothing is paired); answer(allowed) when the user comes back.
void fig_link_request_permission(const struct fig_app *app, void (*answer)(bool allowed, void *ctx), void *ctx);

// ----- state -----
bool fig_link_reachable(const struct fig_app *app);                    // a granted host app is connected now
bool fig_link_connecting(const struct fig_app *app);                   // one is being connected to
/// Try its host apps again now (a "Retry" the user pressed), instead of after the backoff.
void fig_link_retry(const struct fig_app *app);
bool fig_link_has(const struct fig_app *app, const char *capability);  // a granted host app declared it for this app
typedef struct {
    uint32_t id;
    char name[48], computer[48];
    bool granted, reachable, connecting;
    uint16_t app_version;                // the host's message version for this app, while connected (0: it didn't say)
} fig_link_host_t;
/// The host apps that serve this app (granted or not): how many were written to out.
int fig_link_hosts(const struct fig_app *app, fig_link_host_t *out, int max);

// ----- what's wrong, in words one state per cause, each with its one fix -----
typedef enum {
    FIG_LINK_ST_NO_HOST,                 // no paired host app serves this app: pair one ("Pair")
    FIG_LINK_ST_DENIED,                  // paired, not allowed to reach this app ("Allow")
    FIG_LINK_ST_CONNECTED,
    FIG_LINK_ST_CONNECTING,              // the first try since the app came to the front, or a redial after a drop
    FIG_LINK_ST_NO_WIFI,                 // this device isn't on Wi-Fi, or is joined and nothing answers (it joins again)
    FIG_LINK_ST_APP_NOT_RUNNING,         // the Mac answers, its host app doesn't: "Open Notes Host on your Mac"
    FIG_LINK_ST_ASLEEP,                  // the Mac doesn't answer and the router does: asleep (a wake is tried: .waking)
    FIG_LINK_ST_OTHER_WIFI,              // the Mac was last on another network than this device's
    FIG_LINK_ST_NOT_ANSWERING,           // it answered, then stopped (a busy or stuck host app, a weak link) ("Retry")
    FIG_LINK_ST_REFUSED,                 // the host app closed the door: it forgot this device, or needs updating
} fig_link_state_t;
typedef struct {
    fig_link_state_t state;
    uint32_t host;                       // the host app it's about (0: none)
    char host_name[48];                  // what it calls itself: "Notes host"
    char computer_name[48];              // the computer without its owner's name: "MacBook Pro"
    char app_name[32];                   // the app to open on the Mac, when the host said ("Notes Host"; empty: unknown)
    bool login;                          // that app starts at login already
    bool retrying;                       // being dialled now
    bool waking;                         // ASLEEP: a wake is being tried (Wake-on-LAN, DNS-SD, a dial every 3 s for 30 s)
    char here[33];                       // OTHER_WIFI: this device's network (empty: unknown)
    char title[96];                      // the words, ready to show: "Notes Host isn't running on MacBook Pro"
    char body[200];                      //   "Open Notes Host on your Mac. Turn on Start at Login in its menu so it's always there."
    const char *action;                  // the one fix as a button: "Retry", "Wake", "Pair", "Allow", or NULL
} fig_link_status_t;
/// The state of this app's Link now, and its words (host 0: the connected one, else the most telling one). The OS's
/// view of it (ui/link_status.h) draws it; fig_link_status_act does its action.
fig_link_state_t fig_link_status(const struct fig_app *app, uint32_t host, fig_link_status_t *out);

// ----- messages and requests -----
enum {
    FIG_LINK_NOW = 0,                    // live: FIG_ERR_OFFLINE at once when no host app is connected
    FIG_LINK_QUEUE = 1 << 0,             // durable: kept on flash, sent in order when a host app is there, at least once
    FIG_LINK_LATEST = 1 << 1,            // durable, only the newest per path kept (a state, not events)
};
#define FIG_LINK_NO_EXPIRY (-1)          // ttl_s of a QUEUE message where late is fine and no risk (a note to capture)
#define FIG_LINK_QUEUE_BODY_MAX 3800     // a durable message's body, bytes (bigger: a file)
#define FIG_LINK_FILE_MAX (512 * 1024)   // a file's, bytes
typedef struct {
    uint32_t host;                       // 0: the only granted one (NOW: connected) (FIG_ERR_BUSY when two are: name one)
    unsigned flags;                      // FIG_LINK_NOW, FIG_LINK_QUEUE or FIG_LINK_LATEST
    int ttl_s;                           // durable: > 0, or FIG_LINK_NO_EXPIRY (QUEUE only). Never acted on after it: past it,
                                         // EV_EXPIRED. After a restart a message with a TTL goes only once the clock is
                                         // valid and it had a UTC deadline; without one it's given up (FIG_ERR_TIMEOUT:
                                         // it may have gone before the restart)
} fig_link_send_t;
/// A message (body copied). opt NULL: NOW to the default host app. msg_id may be NULL. Durable: FIG_OK once it's in the
/// outbox in memory; EV_SAVED when it's on flash (a restart keeps it); EV_SENT when the host has it. FIG_ERR_NO_HOST / DENIED as for NOW (it needs a
/// host app granted to it, connected or not); FIG_ERR_FULL (its outbox_bytes); FIG_ERR_TOO_BIG. NOW: FIG_ERR_BUSY while
/// the session's transport is backed up (TCP is taking it slower than it's given): send the rest on a later frame.
fig_err_t fig_link_send(const struct fig_app *app, const char *path, const void *body, int len, const fig_link_send_t *opt, uint64_t *msg_id);

/// A durable file (a voice memo): data and meta (≤ 512 bytes, e.g. JSON the host reads) copied, written to flash
/// over the next frames, sent in chunks when a host app is there. opt: QUEUE (and a TTL or FIG_LINK_NO_EXPIRY). As
/// fig_link_send otherwise.
fig_err_t fig_link_send_file(const struct fig_app *app, const char *path, const void *meta, int meta_len, const void *data, int len,
                             const fig_link_send_t *opt, uint64_t *msg_id);
/// Still waiting for its host app (in memory or on flash, not acknowledged, not dropped).
bool fig_link_pending(const struct fig_app *app, uint64_t msg_id);
/// Its durable messages still waiting, oldest first: how many (up to max ids written).
int fig_link_outbox(const struct fig_app *app, uint64_t *ids, int max);
/// Gives a waiting one up (no event). False when it isn't waiting any more.
bool fig_link_unsend(const struct fig_app *app, uint64_t msg_id);

/// status: 0 or FIG_ERR_*; reply: the host's answer (body valid during the call), NULL when none came.
typedef void (*fig_link_cb)(int status, const fig_link_msg_t *reply, void *ctx);
#define FIG_LINK_TIMEOUT_MAX 60000       // a request's timeout, ms
typedef struct {
    uint32_t host;                       // 0: the only granted one
    int timeout_ms;                      // 1…FIG_LINK_TIMEOUT_MAX (0: 5 s). The time the receiver gets from when it arrives
    uint64_t op_id;                      // the operation's id, the host's msg_id for it: 0: a new one. Give the same one
                                         // when you retry something safe to repeat, so the host can drop the repeat
} fig_link_req_t;
/// A request: → its id (≥ 1), or a FIG_ERR_* (< 0, and the callback never runs). opt may be NULL. FIG_ERR_TIMEOUT in the
/// callback means the outcome is unknown: say so, and never retry an action on your own. At most 4 in flight per app.
int fig_link_request(const struct fig_app *app, const char *path, const void *body, int len, const fig_link_req_t *opt,
                     fig_link_cb cb, void *ctx);
/// Its callback won't run (the host may already be acting on it).
void fig_link_cancel(int id);
/// Answers an EV_REQUEST (now or later, before msg->deadline), with status 0 or a FIG_ERR_* and a body. FIG_ERR_EXPIRED:
/// too late, or its session went.
fig_err_t fig_link_reply(const struct fig_app *app, uint32_t request, int status, const void *body, int len);
/// An EV_REQUEST still waits for its reply: its deadline hasn't passed and its session is up. Check before a slow step.
bool fig_link_request_live(const struct fig_app *app, uint32_t request);

/// The body as JSON (parsed now, in PSRAM; NULL when it isn't): free with cJSON_Delete.
struct cJSON *fig_link_json(const fig_link_msg_t *m);

