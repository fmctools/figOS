// Wi-Fi (net.h, design/os/wifi-setup.md). Every change of state runs on the default event loop's task (sys_evt): the
// driver's events, the backoff's timer and the calls below post to it, so the state has one writer. That task's stack
// is small (2304 bytes) and must not read flash: it joins from a copy of the saved networks kept in PSRAM, refreshed
// by net_cache (frame loop, console) after every write.
#include "fig_os.h"
#include "net.h"

#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "settings.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "pm.h"
#include <stdlib.h>
#include <time.h>

static const char *TAG = "net";
static EventGroupHandle_t ev;
static volatile int joins;
#define UP BIT0

ESP_EVENT_DEFINE_BASE(NET_EV);
enum { EV_RETRY, EV_TRY, EV_JOIN_SLOT, EV_SETUP_BEGIN, EV_SETUP_END, EV_SAVED, EV_TRY_TIMEOUT, EV_FORGOTTEN };
#define TRY_S 30                         // a tried network: joined with an address within this, or not joined

// the backoff: a lost connection again at once, then these (seconds); the last repeats
static const int16_t DELAYS[] = { 2, 5, 15, 30, 60, 120, 300 };
#define NDELAYS (int)(sizeof DELAYS / sizeof DELAYS[0])
#define FAILS_BEFORE_NEXT 3              // failures in a row on one network before the next saved one is tried

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
typedef struct { int n; char ssid[NET_SAVED_MAX][33]; char pass[NET_SAVED_MAX][65]; } cache_t;
static cache_t *cache;                   // PSRAM: the saved networks, for the event task
static struct {
    bool started, connecting, was_up, setup, trying, ignore_leave;
    int slot;                            // the saved network joined or being joined; -1 none (or a try)
    int fails, attempt;
    net_why_t why;
    int64_t next_at;                     // µs; 0 none
    char ssid[33];
    net_try_t try_state;
    net_why_t try_why;
    int try_fails;
    char try_ssid[33];
} N = { .slot = -1 };
static char *try_pass;                   // PSRAM, 65 bytes, wiped when the try ends
static esp_timer_handle_t retry_timer, try_timer;
static SemaphoreHandle_t scan_lock;

static bool post(int id, int arg) { return ev && esp_event_post(NET_EV, id, &arg, sizeof arg, pdMS_TO_TICKS(50)) == ESP_OK; }

/// The saved networks read again into the event task's copy (a task that may read flash).
static void net_cache(void)
{
    if (!cache) return;
    cache_t *c = heap_caps_calloc(1, sizeof *c, MALLOC_CAP_SPIRAM);
    if (!c) return;
    for (int i = 0; i < NET_SAVED_MAX; i++) if (net_saved_at(i, c->ssid[c->n], c->pass[c->n])) c->n++; else break;
    taskENTER_CRITICAL(&mux);
    memcpy(cache, c, sizeof *c);
    taskEXIT_CRITICAL(&mux);
    memset(c, 0, sizeof *c);
    heap_caps_free(c);
}

static wifi_config_t wc;                 // (static: the event task's stack is small)
static int listen = 3;
static uint8_t lockBssid[6];             // the console's `wifi bssid`: join this access point only (all zero: any)
static void apply(const char *ssid, const char *pass)
{
    memset(&wc, 0, sizeof wc);
    strncpy((char *)wc.sta.ssid, ssid, sizeof wc.sta.ssid);
    strncpy((char *)wc.sta.password, pass, sizeof wc.sta.password);
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    // every channel scanned, the strongest access point of the network joined: with a mesh (two or more access points
    // under one name) the first one found can be the far one, and a weak link drops packets for seconds at a time
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    // with the screen off pm.c puts the radio in modem sleep: the min one (the default) wakes at every DTIM beacon; the
    // max one (setting "pm.ps" "max") every listen interval, in beacons (setting "pm.listen", 3 by default), which the
    // access point learns as the device joins
    wc.sta.listen_interval = listen;           // (read at start: this runs on the event task, which mustn't read flash)
    static const uint8_t none[6];
    if (memcmp(lockBssid, none, 6)) { wc.sta.bssid_set = true; memcpy(wc.sta.bssid, lockBssid, 6); }
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(wc.sta.password, 0, sizeof wc.sta.password);
}

static void leave(void)
{
    if (N.connecting || net_up()) { N.ignore_leave = true; esp_wifi_disconnect(); }
    N.connecting = false;
    xEventGroupClearBits(ev, UP);
}
static void stop_timer(void) { esp_timer_stop(retry_timer); N.next_at = 0; }
static void schedule(int sec)
{
    stop_timer();
    if (sec <= 0) { post(EV_RETRY, 0); return; }
    N.next_at = esp_timer_get_time() + (int64_t)sec * 1000000;
    esp_timer_start_once(retry_timer, (uint64_t)sec * 1000000);
}

static void join_slot(int i)
{
    char s[33], p[65];
    taskENTER_CRITICAL(&mux);
    int n = cache ? cache->n : 0;
    if (i < 0 || i >= n) i = 0;                   // (a slot that's gone: the newest)
    bool have = n > 0;
    if (have) { memcpy(s, cache->ssid[i], 33); memcpy(p, cache->pass[i], 65); }
    taskEXIT_CRITICAL(&mux);
    if (!have) { N.slot = -1; N.ssid[0] = 0; return; }
    N.slot = i;
    memcpy(N.ssid, s, 33);
    apply(s, p);
    memset(p, 0, sizeof p);
    N.connecting = esp_wifi_connect() == ESP_OK;
    if (!N.connecting) { schedule(DELAYS[0]); return; }   // (a scan running refuses it: again shortly)
    ESP_LOGI(TAG, "joining %s", s);
}

static net_why_t classify(int r)
{
    switch (r) {
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: case WIFI_REASON_AUTH_FAIL: case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE: case WIFI_REASON_802_1X_AUTH_FAILED: return NET_WHY_PASSWORD;
    case WIFI_REASON_NO_AP_FOUND: case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY: case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD: return NET_WHY_NOT_FOUND;
    default: return NET_WHY_OTHER;
    }
}

static void try_end(bool ok, net_why_t why)
{
    esp_timer_stop(try_timer);
    if (try_pass && !ok) memset(try_pass, 0, 65);
    N.try_state = ok ? NET_TRY_SAVING : NET_TRY_FAILED;
    N.try_why = why;
    N.trying = false;
    pm_kick();                               // (the frame loop saves it, also with the screen off)
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        N.started = true;
        if (!N.setup && !N.trying) join_slot(0);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(ev, UP);
        wifi_event_sta_disconnected_t *d = data;
        int r = d ? d->reason : -1;
        if (N.ignore_leave && r == WIFI_REASON_ASSOC_LEAVE) { N.ignore_leave = false; return; }   // (the one left: a connect may run now)
        N.connecting = false;
        N.ignore_leave = false;
        if (N.trying) {
            ESP_LOGW(TAG, "not joined %s (reason %d)", N.try_ssid, r);
            if (++N.try_fails < 2) { N.connecting = esp_wifi_connect() == ESP_OK; return; }
            try_end(false, classify(r));
            N.slot = -1; N.ssid[0] = 0;
            if (!N.setup) { N.fails = N.attempt = 0; join_slot(0); }
            return;
        }
        if (N.setup || N.slot < 0) return;
        bool drop = N.was_up;
        N.was_up = false;
        N.fails++;
        N.why = classify(r);
        int n = cache ? cache->n : 0;
        if (N.fails >= FAILS_BEFORE_NEXT && n > 1) {
            N.slot = (N.slot + 1) % n; N.fails = 0;
            taskENTER_CRITICAL(&mux);
            memcpy(N.ssid, cache->ssid[N.slot], 33);         // (what's shown is the one tried next)
            taskEXIT_CRITICAL(&mux);
        }
        int wait = drop ? 0 : DELAYS[N.attempt < NDELAYS ? N.attempt : NDELAYS - 1];
        if (!drop) N.attempt++;
        ESP_LOGW(TAG, "Wi-Fi %s (reason %d, rssi %d): next try in %d s", drop ? "lost" : "not joined", r, d ? d->rssi : 0, wait);
        schedule(wait);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Wi-Fi up, " IPSTR, IP2STR(&e->ip_info.ip));
        joins++;
        N.connecting = false; N.was_up = true; N.fails = N.attempt = 0; N.why = NET_WHY_NONE;
        stop_timer();
        if (N.trying) try_end(true, NET_WHY_NONE);
        // the join's all-channel scan left its access points listed in internal RAM: freed (it's the radio's RAM)
        esp_wifi_clear_ap_list();
        xEventGroupSetBits(ev, UP);
        // the time, for TimeText: SNTP once Wi-Fi is up (UTC; the time zone was set at boot, sys/os.c tz_apply)
        static bool sntp;
        if (!sntp) {
            sntp = true;
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "pool.ntp.org");
            esp_sntp_setservername(1, "time.apple.com");
            esp_sntp_init();
        }
    } else if (base == NET_EV) {
        int a = data ? *(int *)data : 0;
        switch (id) {
        case EV_RETRY:
            N.next_at = 0;
            if (N.started && !N.setup && !N.trying && !net_up() && !N.connecting) join_slot(N.slot >= 0 ? N.slot : 0);
            break;
        case EV_JOIN_SLOT:
            if (N.setup || N.trying) break;
            stop_timer(); leave();
            N.fails = N.attempt = 0; N.why = NET_WHY_NONE;
            join_slot(a);
            break;
        case EV_SAVED:                       // a tried network saved: it's slot 0 now; or a forget: the list moved
            if (a >= 0) { N.slot = a; if (!net_up() && !N.connecting && !N.setup && !N.trying) schedule(0); break; }
            if (!net_up() && !N.trying && !N.setup) { stop_timer(); leave(); N.fails = N.attempt = 0; join_slot(0); }
            break;
        case EV_TRY_TIMEOUT:                 // associated (or still trying) but no address: not joined
            if (!N.trying) break;
            ESP_LOGW(TAG, "not joined %s: no address in %d s", N.try_ssid, TRY_S);
            leave();
            try_end(false, NET_WHY_OTHER);
            N.slot = -1; N.ssid[0] = 0;
            if (!N.setup) { N.fails = N.attempt = 0; join_slot(0); }
            break;
        case EV_TRY: {
            stop_timer(); leave();
            esp_timer_stop(try_timer);
            esp_timer_start_once(try_timer, (uint64_t)TRY_S * 1000000);
            N.trying = true; N.try_fails = 0; N.slot = -1;
            memcpy(N.ssid, N.try_ssid, 33);
            apply(N.try_ssid, try_pass ? try_pass : "");
            N.connecting = esp_wifi_connect() == ESP_OK;
            ESP_LOGI(TAG, "trying %s", N.try_ssid);
            break;
        }
        case EV_FORGOTTEN:                   // slot a forgotten (the list closed up)
            if (N.trying) break;
            if (N.slot == a) {
                stop_timer(); leave(); N.slot = -1; N.ssid[0] = 0; N.fails = N.attempt = 0; N.why = NET_WHY_NONE;
                if (!N.setup) join_slot(0);
            } else if (N.slot > a) N.slot--;
            break;
        case EV_SETUP_BEGIN:
            N.setup = true;
            stop_timer();
            if (!N.trying) { leave(); N.slot = -1; N.ssid[0] = 0; }
            break;
        case EV_SETUP_END:
            N.setup = false;
            if (!net_up() && !N.trying) { N.fails = N.attempt = 0; join_slot(0); }
            else if (net_up()) N.slot = N.slot >= 0 ? N.slot : 0;
            break;
        }
    }
}

static void retry_fire(void *arg) { post(EV_RETRY, 0); }
static void try_fire(void *arg) { post(EV_TRY_TIMEOUT, 0); }

void net_start(void)
{
    ev = xEventGroupCreate();
    scan_lock = xSemaphoreCreateMutex();
    cache = heap_caps_calloc(1, sizeof *cache, MALLOC_CAP_SPIRAM);
    try_pass = heap_caps_calloc(1, 65, MALLOC_CAP_SPIRAM);
    net_saved_secrets();
    net_cache();
    char li[4] = "";
    listen = settings_get("pm.listen", li, sizeof li) ? atoi(li) : 3;
    if (listen < 1 || listen > 10) listen = 3;
    if (!cache || !cache->n) ESP_LOGW(TAG, "no Wi-Fi network saved: started for Improv and the hotspot");
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    // the networks are in the settings (net_saved.c), the hotspot's password nowhere: not the driver's own copy in
    // flash too (and a try's wrong password never written there)
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_event_handler_register(NET_EV, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_timer_create(&(esp_timer_create_args_t){ .callback = retry_fire, .name = "net.retry" }, &retry_timer);
    esp_timer_create(&(esp_timer_create_args_t){ .callback = try_fire, .name = "net.try" }, &try_timer);
    esp_wifi_set_mode(WIFI_MODE_STA);
    // no power save while the screen is on (the long poll and the voice want the radio awake); pm.c owns it from here
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_start();                    // (its STA_START joins the newest saved network)
}

bool net_up(void) { return ev && (xEventGroupGetBits(ev) & UP); }

bool net_wait(int ms)
{
    if (!ev) return false;
    return xEventGroupWaitBits(ev, UP, pdFALSE, pdTRUE, pdMS_TO_TICKS(ms)) & UP;
}

void net_addr(uint32_t *ip, uint32_t *mask, uint32_t *gw)
{
    esp_netif_ip_info_t info = { 0 };
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!net_up() || !n || esp_netif_get_ip_info(n, &info) != ESP_OK) memset(&info, 0, sizeof info);
    if (ip) *ip = info.ip.addr;
    if (mask) *mask = info.netmask.addr;
    if (gw) *gw = info.gw.addr;
}

int net_rssi(void)
{
    wifi_ap_record_t ap;
    return net_up() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}

bool net_rejoin(const char *why)
{
    static int64_t last;
    int64_t t = esp_timer_get_time();
    if (!ev || !net_up() || N.setup || N.trying || (last && t - last < 60000000)) return false;
    last = t;
    ESP_LOGW(TAG, "Wi-Fi joined but %s (rssi %d): joining again", why, net_rssi());
    esp_wifi_disconnect();               // its event joins again, from a fresh scan
    return true;
}

int net_joins(void) { return joins; }

void net_status(net_status_t *s)
{
    memset(s, 0, sizeof *s);
    taskENTER_CRITICAL(&mux);
    int n = cache ? cache->n : 0;
    s->slot = N.trying ? -1 : N.slot;
    memcpy(s->ssid, N.ssid, sizeof s->ssid);
    s->why = N.why; s->fails = N.fails;
    int64_t at = N.next_at;
    bool trying = N.trying, setup = N.setup, connecting = N.connecting;
    taskEXIT_CRITICAL(&mux);
    if (setup && !trying && !net_up()) s->state = NET_SETUP;   // (joined from the page: connected, the hotspot stopping)
    else if (net_up()) s->state = NET_UP;
    else if (trying || connecting) s->state = NET_JOINING;
    else if (!n && !trying) s->state = NET_NONE;
    else if (at) { s->state = NET_WAITING; s->retry_in = (at - esp_timer_get_time()) / 1e6f; if (s->retry_in < 0) s->retry_in = 0; }
    else s->state = NET_JOINING;
    if (s->state == NET_NONE) s->ssid[0] = 0;
}

void net_retry_now(void) { post(EV_RETRY, 0); }
void net_join_saved(int slot) { post(EV_JOIN_SLOT, slot); }

bool net_forget(int slot)
{
    char s[33];
    if (!net_saved_at(slot, s, NULL)) return false;
    bool ok = net_saved_forget(slot);
    net_cache();
    ESP_LOGI(TAG, "forgot a saved network (slot %d)", slot);
    post(EV_FORGOTTEN, slot);                              // left if it's the one joined, the newest joined then
    return ok;
}

bool net_try(const char *ssid, const char *pass)
{
    size_t ls = ssid ? strlen(ssid) : 0, lp = pass ? strlen(pass) : 0;
    if (!ev || !try_pass || ls < 1 || ls > 32 || (lp && (lp < 8 || lp > 64))) return false;
    taskENTER_CRITICAL(&mux);
    bool busy = N.trying || N.try_state == NET_TRY_SAVING;
    if (!busy) {
        N.trying = true;                     // (claimed here; the event task does the rest)
        N.try_state = NET_TRY_RUNNING; N.try_why = NET_WHY_NONE;
        memset(N.try_ssid, 0, sizeof N.try_ssid);
        memcpy(N.try_ssid, ssid, ls);
        memset(try_pass, 0, 65);
        memcpy(try_pass, pass ? pass : "", lp);
    }
    taskEXIT_CRITICAL(&mux);
    if (busy) return false;
    if (!post(EV_TRY, 0)) {
        // the event queue was full: the try is given back, so the next Join can claim it
        taskENTER_CRITICAL(&mux);
        N.trying = false; N.try_state = NET_TRY_IDLE;
        memset(try_pass, 0, 65);
        taskEXIT_CRITICAL(&mux);
        return false;
    }
    return true;
}

net_try_t net_try_state(net_why_t *why, char ssid[33])
{
    taskENTER_CRITICAL(&mux);
    net_try_t t = N.try_state;
    if (why) *why = N.try_why;
    if (ssid) memcpy(ssid, N.try_ssid, 33);
    taskEXIT_CRITICAL(&mux);
    return t;
}

void net_try_clear(void)
{
    taskENTER_CRITICAL(&mux);
    if (N.try_state == NET_TRY_OK || N.try_state == NET_TRY_FAILED) N.try_state = NET_TRY_IDLE;
    taskEXIT_CRITICAL(&mux);
}

void net_frame(void)
{
    if (N.try_state != NET_TRY_SAVING) return;
    bool ok = net_saved_add(N.try_ssid, try_pass);
    memset(try_pass, 0, 65);
    net_cache();
    if (!ok) ESP_LOGE(TAG, "joined %s but it couldn't be saved", N.try_ssid);
    else ESP_LOGI(TAG, "joined and saved %s", N.try_ssid);
    taskENTER_CRITICAL(&mux);
    N.try_state = NET_TRY_OK;
    taskEXIT_CRITICAL(&mux);
    post(EV_SAVED, 0);
}

/// The console's radio experiments (`wifi radio b|bg|bgn`, `wifi bssid AA:BB:..|any`, `wifi txp DBM`): each takes
/// effect at once (a protocol or access point change joins again). Not kept across a restart.
void net_radio_cmd(const char *what, const char *arg)
{
    if (!strcmp(what, "radio") && arg) {
        uint8_t m = !strcmp(arg, "b") ? WIFI_PROTOCOL_11B : !strcmp(arg, "bg") ? (WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G)
                  : (WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
        esp_err_t e = esp_wifi_set_protocol(WIFI_IF_STA, m);
        printf("@OK wifi radio %s: %s\n", arg, esp_err_to_name(e));
        esp_wifi_disconnect();
    } else if (!strcmp(what, "bssid") && arg) {
        unsigned b[6] = { 0 };
        if (strcmp(arg, "any") && sscanf(arg, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) { printf("@ERR wifi bssid AA:BB:CC:DD:EE:FF|any\n"); return; }
        for (int i = 0; i < 6; i++) lockBssid[i] = (uint8_t)b[i];
        printf("@OK wifi bssid %s\n", arg);
        esp_wifi_disconnect();               // (its event joins again through apply)
    } else if (!strcmp(what, "txp") && arg) {
        esp_err_t e = esp_wifi_set_max_tx_power((int8_t)(atof(arg) * 4));
        int8_t q = 0; esp_wifi_get_max_tx_power(&q);
        printf("@OK wifi txp %s: %s, now %.2f dBm\n", arg, esp_err_to_name(e), q / 4.0);
    } else printf("@ERR wifi radio b|bg|bgn, bssid MAC|any, txp DBM\n");
}

void net_scan_print(void)
{
    if (!ev || N.connecting || N.trying || xSemaphoreTake(scan_lock, pdMS_TO_TICKS(5000)) != pdTRUE) { printf("@ERR wifi scan: busy\n"); return; }
    wifi_ap_record_t now = { 0 };
    bool up = esp_wifi_sta_get_ap_info(&now) == ESP_OK;
    if (up) printf("@SCAN joined %02x:%02x:%02x:%02x:%02x:%02x ch %d rssi %d\n", now.bssid[0], now.bssid[1], now.bssid[2], now.bssid[3],
                   now.bssid[4], now.bssid[5], now.primary, now.rssi);
    if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
        wifi_ap_record_t *r = heap_caps_malloc(sizeof *r, MALLOC_CAP_SPIRAM);
        while (r && esp_wifi_scan_get_ap_record(r) == ESP_OK)            // every access point, each name's nodes apart
            printf("@SCAN %02x:%02x:%02x:%02x:%02x:%02x ch %d rssi %d %s\n", r->bssid[0], r->bssid[1], r->bssid[2], r->bssid[3],
                   r->bssid[4], r->bssid[5], r->primary, r->rssi, r->ssid[0] ? (const char *)r->ssid : "(hidden)");
        heap_caps_free(r);
        esp_wifi_clear_ap_list();
    }
    xSemaphoreGive(scan_lock);
    printf("@OK wifi scan\n");
}

int net_scan(net_ap_t *out, int max)
{
    if (!ev || max <= 0) return -1;
    if (N.connecting || N.trying) return -1;
    if (xSemaphoreTake(scan_lock, pdMS_TO_TICKS(5000)) != pdTRUE) return -1;
    int n = -1;
    if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
        n = 0;
        wifi_ap_record_t *r = heap_caps_malloc(sizeof *r, MALLOC_CAP_SPIRAM);
        while (r && esp_wifi_scan_get_ap_record(r) == ESP_OK) {          // (each one read is freed from the driver's list)
            const char *s = (const char *)r->ssid;
            if (!s[0]) continue;                                          // hidden networks: typed on the page
            int k;
            for (k = 0; k < n && strcmp(out[k].ssid, s); k++) {}
            if (k < n) { if (r->rssi > out[k].rssi) out[k].rssi = r->rssi; continue; }
            if (n == max) {                                                // full: the weakest gives way
                int w = 0;
                for (int j = 1; j < n; j++) if (out[j].rssi < out[w].rssi) w = j;
                if (out[w].rssi >= r->rssi) continue;
                k = w;
            } else k = n++;
            snprintf(out[k].ssid, sizeof out[k].ssid, "%s", s);
            out[k].rssi = r->rssi;
            out[k].secure = r->authmode != WIFI_AUTH_OPEN;
        }
        heap_caps_free(r);
        esp_wifi_clear_ap_list();
        for (int i = 1; i < n; i++) for (int j = i; j > 0 && out[j].rssi > out[j - 1].rssi; j--) { net_ap_t t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }
    }
    xSemaphoreGive(scan_lock);
    return n;
}

void net_setup_begin(void) { post(EV_SETUP_BEGIN, 0); }
void net_setup_end(void) { post(EV_SETUP_END, 0); }
bool net_setup_on(void) { return N.setup; }
