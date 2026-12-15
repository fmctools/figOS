// figOS Link's service, inside the OS (not for apps): the frame loop's side (link.c: the hosts, the grants, the API,
// the policy), the network task's side (link_net.c: sockets, the protocol, DNS-SD), and the scenario's stand-in for
// the network (link_fake.c, the host harness only). The two sides talk through link_net_cmd / link_net_poll.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "lk_proto.h"
#include "lk_queue.h"
#include "lk_store.h"

#define LK_MAX_HOSTS 8
#define LK_MAX_HAPPS 8                   // device apps one host app serves (as it asked at pairing)
#define LK_MAX_SESS 2                    // sessions at once (sessions: link/SPEC.md §5)
#define LK_PAIR_PORT 7790                // the device's pairing port, during a pairing window only
#define LK_CAPS_MAX 96

typedef struct {
    char id[LK_APPID_MAX + 1];
    char caps[LK_CAPS_MAX];              // comma-separated, as the host declared them
    uint8_t granted;
} lk_happ_t;

typedef struct {                         // one paired host app, as kept in the secret store
    uint8_t pub[32];
    char name[LK_NAME_MAX + 1], computer[LK_NAME_MAX + 1];
    uint32_t paired_at;                  // unix seconds (0: the device had no time then)
    uint32_t last_seen;
    uint32_t ip;                         // the last address (network order) and port
    uint16_t port;
    uint8_t napps;
    lk_happ_t apps[LK_MAX_HAPPS];
} lk_hostrec_t;

// what a pairing shows (net → frame loop)
typedef struct {
    lk_pair_state_t state;
    int fail;
    bool peer_aborted, host_confirmed;
    char code[7];
    char host_name[LK_NAME_MAX + 1], computer[LK_NAME_MAX + 1], platform[16];
    uint8_t host_pub[32];
    uint16_t host_port;
    uint32_t peer_ip;
    int napps;
    lk_app_req_t apps[LK_MAX_REQ_APPS];
    uint32_t attempt;                    // which connection to the pairing window this is (an Allow names it)
} lk_pair_info_t;

// ----- frame loop → network -----
typedef enum {
    NC_PAIR_OPEN,                        // listen and advertise (data: the device's info JSON)
    NC_PAIR_CLOSE,
    NC_PAIR_ALLOW,                       // data: granted ids, NUL-separated; reason: the attempt shown (lk_pair_info_t.attempt)
    NC_PAIR_ABORT,                       // reason
    NC_PAIR_STORED,
    NC_CONNECT,                          // slot (host), pub, ip, port; data: the device's HELLO JSON; fp: for DNS-SD;
                                         // reason 1: a wake attempt (mac: the Mac's, for Wake-on-LAN when it's asleep)
    NC_CLOSE,                            // slot
    NC_FRAME,                            // slot; data: an encoded frame (plaintext)
} nc_kind_t;

typedef struct {
    nc_kind_t kind;
    int slot, reason;
    uint32_t ip;
    uint16_t port;
    uint8_t pub[32];
    char fp[17];
    void *data;                          // PSRAM, owned by the receiver from then on
    int len;
    uint8_t mac[6];                      // NC_CONNECT: the Mac's hardware address (all 0: unknown)
} link_cmd_t;

// ----- network → frame loop -----
typedef enum {
    NE_PAIR,                             // data: lk_pair_info_t
    NE_PAIR_LISTENING,                   // ip, port: where hosts reach the window (or reason: why it couldn't open)
    NE_UP,                               // slot; data: the host's HELLO JSON; ip, port: where it was reached
    NE_DOWN,                             // slot; reason: LK_DOWN_*
    NE_FRAME,                            // slot; data: a decrypted frame (whole, header included)
} ne_kind_t;
enum { LK_DOWN_CLOSED = 0, LK_DOWN_UNREACHABLE, LK_DOWN_REFUSED, LK_DOWN_TIMEOUT, LK_DOWN_PROTOCOL, LK_DOWN_VERSION, LK_DOWN_NO_WIFI,
       // why a connection couldn't be made, as found out when the cached address and DNS-SD both failed (link_net.c):
       LK_DOWN_NO_LISTENER,              // the Mac answered (a reset, or a ping) but nothing listens for this host app
       LK_DOWN_MAC_SILENT,               // the Mac didn't answer at all while the router did: asleep, off or gone
       LK_DOWN_WIFI_DEAD,                // not even the router answered: this device's Wi-Fi is joined but not working
       LK_DOWN_OTHER_NET,                // the Mac's last address isn't on this device's network
       LK_DOWN_TURNED_AWAY,              // the host app closed the connection before answering the handshake (it doesn't
                                         // know this device, or it was stopping): nothing authenticated says which
       LK_DOWN_COUNT };

typedef struct {
    ne_kind_t kind;
    int slot, reason;
    uint32_t ip;
    uint16_t port;
    void *data;
    int len;
} link_ev_t;

/// The transport (link_net.c on the board and in `figos sim --link`; link_fake.c in scenario runs).
void link_net_start(const uint8_t device_priv[32]);
void link_net_cmd(const link_cmd_t *c);  // data is handed over
bool link_net_poll(link_ev_t *e);        // the next event, or false
/// Commands the transport takes now without dropping one (durable sending paces itself by it).
int link_net_room(void);
/// The durable store's flash (lk_flash.c). False: none (durable messages off).
bool lk_flash_open(lks_flash_t *f);

// ----- the frame loop's service, for the system UI (sys/link_ui.c) -----
int link_host_count(void);
/// The i-th paired host app (0…count−1), NULL past the end.
const lk_hostrec_t *link_host_at(int i);
uint32_t link_host_id(int i);
bool link_host_up(int i);
bool link_host_connecting(int i);
const char *link_host_fp(int i);
void link_host_grant(int i, const char *app, bool on);
void link_forget(int i);
/// This device: its name ("figOS-ABCD") and fingerprint (16 hex digits).
const char *link_device_name(void);
const char *link_device_fp(void);
/// The durable store, for the console and Settings: messages waiting, bytes, sectors free.
void link_store_stats(int *pending, uint32_t *bytes, int *free_sectors);

// pairing (Settings › Connected devices › Pair new device)
typedef enum { LP_CLOSED, LP_WAITING, LP_LOCKED, LP_DECIDE, LP_CONFIRMING, LP_PAIRED, LP_FAILED } lp_state_t;
void link_pair_open(void);
void link_pair_close(void);
lp_state_t link_pair_state(void);
const lk_pair_info_t *link_pair_info(void);
/// The address hosts reach the window at, for the screen ("192.168.1.20"), and seconds left in the window.
const char *link_pair_address(void);
float link_pair_left(void);
float link_pair_locked_for(void);
void link_pair_allow(const char *const *granted, int n);
void link_pair_decline(void);
const char *link_pair_failure(void);     // why it failed, in words

/// A device app registered for Link, by id (NULL: not installed or not a Link app).
const struct fig_app *link_app_by_id(const char *id);
const struct fig_app *link_installed_app(const char *id);

/// The scenario's words (host harness): link …
void fig__link_fake(const char *args);
