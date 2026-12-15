// The hotspot for setting Wi-Fi up from a phone (portal.c on the board, the simulator's stand-in in the harness;
// the page in portal_http.c; design/os/wifi-setup.md).
#pragma once
#include <stdbool.h>
#include "net.h"

#define PORTAL_NETS 12                   // networks listed on the page
#define PORTAL_LIMIT_S 600               // it stops by itself this long after it started

typedef enum { HS_OFF, HS_STARTING, HS_ON, HS_STOPPING, HS_NO_RAM, HS_FAILED } hs_state_t;
typedef struct {
    hs_state_t state;
    char ssid[33];                       // the hotspot's name (the device's)
    char pass[16];                       // its password, made for this time (shown on the screen, never logged)
    int stations;                        // phones on it now with an address from it
    unsigned free_kb, need_kb;           // HS_NO_RAM: internal RAM free and what it needs
    float left;                          // seconds until it stops by itself
} hs_info_t;

/// Frame loop. False when it's already running or stopping, or couldn't start (HS_FAILED).
bool portal_start(void);
/// True while one is starting, running or stopping (its task not yet gone): portal_start would refuse.
bool portal_busy(void);
/// Frame loop: it stops (the station joins its saved network again, unless a try joined one).
void portal_stop(void);
void portal_info(hs_info_t *i);
/// Frame loop, every frame: a stop that finished, the time limit.
void portal_frame(void);

// ----- for the page (portal_http.c) -----

/// One request in (NUL-terminated), the whole response out; its length.
int portal_respond(const char *req, int n, char *out, int cap);
const char *portal_name(void);
/// "http://192.168.4.1" on the board ("" in the simulator: redirects stay on its own address).
const char *portal_base(void);
int portal_networks(net_ap_t *out, int max);
void portal_rescan(void);
/// Made new each time it starts: the form's hidden field; a POST /join without it is refused.
const char *portal_nonce(void);
/// A try started from the page (the device's screen shows it).
void portal_joining(void);
