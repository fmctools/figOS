// Improv Wi-Fi over serial (https://www.improv-wifi.com/serial/), on the USB console (design/os/wifi-setup.md).
// console.c hands every byte it reads to improv_feed first: "IMPROV" starts a packet; a byte that ends the match early
// goes back to the console with the ones held, so ordinary lines pass as before. The join runs while the console
// keeps reading (improv_poll, each turn of its loop). The packet's buffer is in PSRAM and wiped after each packet.
#include "improv.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fig_version.h"
#include "net.h"

enum { T_STATE = 1, T_ERROR = 2, T_RPC = 3, T_RESULT = 4 };
enum { S_READY = 2, S_PROVISIONING = 3, S_PROVISIONED = 4 };
enum { E_NONE = 0, E_INVALID = 1, E_UNKNOWN = 2, E_UNABLE = 3, E_UNKNOWN_ERR = 0xff };
enum { RPC_WIFI = 1, RPC_STATE = 2, RPC_INFO = 3, RPC_SCAN = 4 };

static const uint8_t MAGIC[6] = { 'I', 'M', 'P', 'R', 'O', 'V' };
#define CAP (9 + 255 + 1)
static uint8_t *pk;                      // the packet being read (PSRAM)
static int got;                          // bytes of it so far
static int64_t lastByte;                 // µs: a packet left half-read for a second is dropped
static bool joining;
extern const char *link_device_name(void);

static void send(int type, const uint8_t *data, int n)
{
    uint8_t p[9 + 255 + 2];
    if (n > 255) n = 255;
    memcpy(p, MAGIC, 6);
    p[6] = 1; p[7] = (uint8_t)type; p[8] = (uint8_t)n;
    memcpy(p + 9, data, n);
    uint8_t sum = 0;
    for (int i = 0; i < 9 + n; i++) sum += p[i];
    p[9 + n] = sum;
    p[10 + n] = '\n';                    // (the next log line starts on its own)
    // one write (the console's lock is held for all of it: a log line from another task can't land inside), with the
    // console's \n → \r\n off for it, so a byte 0x0a in a length or a checksum goes out as it is (another task's line
    // written just then may end in \n alone)
    fflush(stdout);
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_LF);
    write(fileno(stdout), p, 11 + n);
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_CRLF);
}
static void state(int s) { uint8_t b = (uint8_t)s; send(T_STATE, &b, 1); }
static void error(int e) { uint8_t b = (uint8_t)e; send(T_ERROR, &b, 1); }

/// An RPC result: the command, then strings, each with its length.
static void result(int cmd, const char *const *s, int ns)
{
    uint8_t d[255];
    int n = 2;
    for (int i = 0; i < ns; i++) {
        int l = (int)strlen(s[i]);
        if (n + 1 + l > 255) break;
        d[n++] = (uint8_t)l;
        memcpy(d + n, s[i], l);
        n += l;
    }
    d[0] = (uint8_t)cmd; d[1] = (uint8_t)(n - 2);
    send(T_RESULT, d, n);
}

static void current_state(void)
{
    net_status_t st;
    net_status(&st);
    state(joining ? S_PROVISIONING : st.state == NET_UP ? S_PROVISIONED : S_READY);
}

static void rpc(const uint8_t *d, int n)
{
    if (n < 2 || d[1] != n - 2) { error(E_INVALID); return; }
    const uint8_t *a = d + 2;
    int an = d[1];
    switch (d[0]) {
    case RPC_WIFI: {
        int ls = an >= 1 ? a[0] : 99;
        if (ls < 1 || ls > 32 || 2 + ls > an || a[1 + ls] > 64 || 2 + ls + a[1 + ls] > an) { error(E_INVALID); return; }
        int lp = a[1 + ls];
        char ssid[33] = "", pass[65] = "";
        memcpy(ssid, a + 1, ls);
        memcpy(pass, a + 2 + ls, lp);
        if (strlen(ssid) != (size_t)ls || strlen(pass) != (size_t)lp) { memset(pass, 0, sizeof pass); error(E_INVALID); return; }
        if (joining || net_setup_on() || !net_try(ssid, pass)) {
            memset(pass, 0, sizeof pass);
            error(joining || net_setup_on() ? E_UNKNOWN_ERR : E_INVALID);
            return;
        }
        memset(pass, 0, sizeof pass);
        joining = true;
        error(E_NONE);
        state(S_PROVISIONING);
        ESP_LOGI("improv", "joining %s", ssid);
        return;
    }
    case RPC_STATE:
        current_state();
        if (!joining) { net_status_t st; net_status(&st); if (st.state == NET_UP) result(RPC_STATE, NULL, 0); }
        return;
    case RPC_INFO: {
        const char *s[4] = { "figOS", FIG_OS_VERSION, "ESP32-S3", link_device_name() };
        result(RPC_INFO, s, 4);
        return;
    }
    case RPC_SCAN: {
        net_ap_t *ap = heap_caps_malloc(sizeof(net_ap_t) * 16, MALLOC_CAP_SPIRAM);
        int k = ap ? net_scan(ap, 16) : -1;
        if (k < 0) { heap_caps_free(ap); error(E_UNKNOWN_ERR); return; }
        for (int i = 0; i < k; i++) {
            char rssi[8];
            snprintf(rssi, sizeof rssi, "%d", ap[i].rssi);
            const char *s[3] = { ap[i].ssid, rssi, ap[i].secure ? "YES" : "NO" };
            result(RPC_SCAN, s, 3);
        }
        result(RPC_SCAN, NULL, 0);           // the end of the list
        heap_caps_free(ap);
        return;
    }
    default: error(E_UNKNOWN);
    }
}

static void packet(void)
{
    int n = pk[8];
    uint8_t sum = 0;
    for (int i = 0; i < 9 + n; i++) sum += pk[i];
    if (sum != pk[9 + n] || pk[6] != 1) error(E_INVALID);
    else if (pk[7] == T_RPC) rpc(pk + 9, n);
    memset(pk, 0, CAP);
}

int improv_feed(uint8_t c, const uint8_t **replay)
{
    static uint8_t held[7];
    if (got == 0 && c != MAGIC[0]) return 0;
    if (!pk) pk = heap_caps_calloc(1, CAP, MALLOC_CAP_SPIRAM);
    if (!pk) return 0;
    if (got < 6) {
        if (c == MAGIC[got]) { pk[got++] = c; lastByte = esp_timer_get_time(); return -1; }
        // not a packet: the bytes held go to the console, this one with them
        memcpy(held, MAGIC, got);
        held[got] = c;
        int n = got + 1;
        got = 0;
        *replay = held;
        return n;
    }
    pk[got++] = c;
    lastByte = esp_timer_get_time();
    if (got >= 9 && got == 9 + pk[8] + 1) { packet(); got = 0; }
    return -1;
}

void improv_poll(void)
{
    if (got && esp_timer_get_time() - lastByte > 1000000) { got = 0; memset(pk, 0, CAP); }
    if (!joining) return;
    net_why_t why;
    net_try_t t = net_try_state(&why, NULL);
    if (t == NET_TRY_OK) { joining = false; net_try_clear(); state(S_PROVISIONED); result(RPC_WIFI, NULL, 0); }
    else if (t == NET_TRY_FAILED) { joining = false; net_try_clear(); error(E_UNABLE); state(S_READY); }
}

bool improv_busy(void) { return got > 0 || joining; }
