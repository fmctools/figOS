// Wi-Fi: the saved networks (up to NET_SAVED_MAX, the newest first), joined with a backoff; a new network tried
// (Improv over USB, the hotspot); the hotspot's AP+STA mode (design/os/wifi-setup.md).
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// At boot: Wi-Fi started (also with no network saved: Improv and the hotspot find it running) and the newest saved
/// network joined.
void net_start(void);
bool net_up(void);
/// Wait until connected, at most ms; true when connected.
bool net_wait(int ms);
/// This device's address, netmask and router (network order; 0 when not connected).
void net_addr(uint32_t *ip, uint32_t *mask, uint32_t *gw);
/// How many times it got an address since boot (a new join: what was learned about the network may not hold).
int net_joins(void);
/// The access point's signal now, dBm (0: not connected).
int net_rssi(void);
/// Joined but nothing answers (not even the router): join again, from a fresh scan (the strongest access point of the
/// network). At most once a minute; false when it wasn't done now.
bool net_rejoin(const char *why);

// ----- the saved networks (net_saved.c; settings ssid/pass, ssid.N/pass.N). Writes: from a task whose stack is in
// internal RAM (the frame loop, the console) -----

#define NET_SAVED_MAX 4
int net_saved_count(void);
/// Slot i's network (and password: pass may be NULL); false when the slot is empty.
bool net_saved_at(int i, char ssid[33], char pass[65]);
int net_saved_find(const char *ssid);
/// First in the list (it was there: moved up, with this password).
bool net_saved_add(const char *ssid, const char *pass);
bool net_saved_forget(int i);
/// pass.1… registered as console secrets (at boot).
void net_saved_secrets(void);

// ----- its state -----

typedef enum { NET_NONE, NET_JOINING, NET_UP, NET_WAITING, NET_SETUP } net_state_t;
typedef enum { NET_WHY_NONE, NET_WHY_PASSWORD, NET_WHY_NOT_FOUND, NET_WHY_OTHER } net_why_t;
typedef struct {
    net_state_t state;         // none saved, joining, connected, waiting for the next try, the hotspot runs
    char ssid[33];             // the network joined or being joined ("" with none)
    int slot;                  // its saved slot (-1: a new network being tried)
    net_why_t why;             // the last failure, while waiting
    float retry_in;            // seconds to the next try, while waiting
    int fails;                 // failures in a row
} net_status_t;
void net_status(net_status_t *s);
/// The wait skipped: the current saved network tried now.
void net_retry_now(void);
/// That saved network joined now (the others wait).
void net_join_saved(int slot);
/// Forgotten (left first if it's the one joined; the next saved one is joined). Frame loop.
bool net_forget(int slot);
/// Words for a reason: "Wrong password", "Not found", "Couldn't connect".
const char *net_why_str(net_why_t w);

// ----- a new network tried: joined, it's saved first and reported once saved (net_frame); not joined, the saved one
// is joined again (not while the hotspot runs) -----

typedef enum { NET_TRY_IDLE, NET_TRY_RUNNING, NET_TRY_SAVING, NET_TRY_OK, NET_TRY_FAILED } net_try_t;
/// False when another try runs or the name or password can't be a network's (name 1–32 bytes, password 0 or 8–64).
bool net_try(const char *ssid, const char *pass);
net_try_t net_try_state(net_why_t *why, char ssid[33]);
/// The result read: back to idle.
void net_try_clear(void);

// ----- scanning (the hotspot's page, Improv's RPC 4): blocking, up to ~3 s; the strongest of each name, strongest
// first. −1 when Wi-Fi can't scan now (joining) -----

typedef struct { char ssid[33]; int8_t rssi; bool secure; } net_ap_t;
int net_scan(net_ap_t *out, int max);
/// The console's `wifi scan`: the joined access point, then every one in range (address, channel, signal, name).
void net_scan_print(void);
/// The console's radio experiments: `wifi radio b|bg|bgn`, `wifi bssid MAC|any`, `wifi txp DBM`.
void net_radio_cmd(const char *what, const char *arg);

// ----- the hotspot's side: the station leaves its network and joins nothing by itself until net_setup_end -----

void net_setup_begin(void);
void net_setup_end(void);
bool net_setup_on(void);

/// The frame loop, every frame: a tried network saved.
void net_frame(void);
