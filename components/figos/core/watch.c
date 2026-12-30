// A watch's own sensors, records and phone for apps (fig_health.h, fig_gps.h, fig_phone.h, fig_vibrate in fig_hw.h).
// The board reads them from its system (boards/wp2: the stock firmware); here they're held per app, gated by the
// user's permission, paused with the screen and read at most once a second. The weak board_* below are a board
// without them. The console's `watch` plays any of them (scenarios, the simulator, a board on a desk).
#include "fig_os.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fig_console.h"
#include "figos.h"

#define TAG "watch"                      // (a literal: no static pointer in internal RAM)

// ----- a board without them -----
__attribute__((weak)) void board_hr_power(bool on) { (void)on; }
__attribute__((weak)) int board_hr_read(bool *worn) { *worn = false; return 0; }
__attribute__((weak)) void board_gps_power(bool on) { (void)on; }
__attribute__((weak)) bool board_gps_read(fig_gps_t *out) { (void)out; return false; }
__attribute__((weak)) bool board_health(fig_health_day_t *day, fig_sleep_t *sleep) { (void)day; (void)sleep; return false; }
__attribute__((weak)) void board_measure(fig_measure_t what, bool on) { (void)what; (void)on; }
__attribute__((weak)) int board_measure_read(fig_measure_t what) { (void)what; return -1; }
__attribute__((weak)) int board_phone_rpc(const void *msg, int n) { (void)msg; (void)n; return FIG_ERR_UNSUPPORTED; }
__attribute__((weak)) bool board_media(fig_media_t *out) { (void)out; return false; }
__attribute__((weak)) bool board_media_cmd(fig_media_cmd_t cmd) { (void)cmd; return false; }
__attribute__((weak)) bool board_weather(fig_weather_t *out) { (void)out; return false; }
__attribute__((weak)) void board_vibrate(float strength, int ms) { (void)strength; (void)ms; }
__attribute__((weak)) int board_bt(int set) { (void)set; return -1; }
__attribute__((weak)) bool board_bt_peer(char *name, int cap) { (void)name; (void)cap; return false; }
__attribute__((weak)) void board_bt_disconnect(void) {}
__attribute__((weak)) int board_raise_wake(int set) { (void)set; return -1; }
__attribute__((weak)) int board_aod(int set) { (void)set; return -1; }
__attribute__((weak)) bool board_charge_screen(void) { return false; }
__attribute__((weak)) int board_dnd(int set) { (void)set; return -1; }
// (board_phone_link's weak default is sys/qs.c's)

#define HOLDS 8                          // apps holding one sensor at once
typedef struct {
    const fig_app_t *app[HOLDS];
    bool on;                             // the sensor powered for them
    double next;                         // fig_now() of the next reading
} hold_t;

typedef struct {
    hold_t hr, gps;
    fig_hr_t hrv;
    int hr_last;                         // the last bpm read, kept when the sensor stops (fig_health_day_t.hr_last)
    fig_gps_t gpsv;
    double mediaAt, weatherAt, healthAt; // when each was last read (a cache of a second, a second, 5 s)
    bool media_ok, weather_ok, health_ok;
    fig_media_t media;
    fig_weather_t weather;
    fig_health_day_t day;
    fig_sleep_t sleep;
    struct {                             // the one measurement (fig_measure_*)
        const fig_app_t *app;
        fig_measure_t what;
        fig_measure_state_t state;
        int value;
        double since, next;              // when it started, when it's read next
    } ms;
    struct {                             // what `watch` plays instead of the board
        uint32_t hw;                     // FIG_HW_* played
        int bpm; bool worn;
        int measure;                     // board_measure_read's answer, 3 s after the start
        fig_gps_t gps;
        bool linked, btOff;
        fig_media_t media;
        fig_weather_t weather;
        fig_health_day_t day;
        fig_sleep_t sleep;
    } inj;
    bool screenOff;
} watch_t;
static watch_t *W;                       // PSRAM (statics are internal RAM)

uint32_t fig__watch_injected(void) { return W ? W->inj.hw : 0; }
static bool played(uint32_t hw) { return W && (W->inj.hw & hw); }

// ----- a sensor held per app, on while one of them is allowed it and the screen is on (or its activity runs) -----
static int hold_add(hold_t *h, const fig_app_t *app, uint32_t hw, fig_perm_kind_t kind)
{
    if (!W || !app) return FIG_ERR_ARG;
    if (!fig_has(hw)) return FIG_ERR_UNSUPPORTED;
    fig_perm_t p = fig_permission(app, kind);
    if (p == FIG_PERM_DENIED) return FIG_ERR_DENIED;
    int slot = -1;
    for (int i = 0; i < HOLDS; i++) {
        if (h->app[i] == app) return FIG_OK;
        if (!h->app[i] && slot < 0) slot = i;
    }
    if (slot < 0) return FIG_ERR_BUSY;
    h->app[slot] = app;
    if (p == FIG_PERM_ASK) fig_permission_request(app, kind, NULL, NULL);   // held meanwhile: on once they allow it
    return FIG_OK;
}
static void hold_drop(hold_t *h, const fig_app_t *app)
{
    for (int i = 0; W && i < HOLDS; i++) if (h->app[i] == app) h->app[i] = NULL;
}
static bool held(const hold_t *h, const fig_app_t *app, fig_perm_kind_t kind)
{
    for (int i = 0; W && app && i < HOLDS; i++) if (h->app[i] == app) return fig_permission(app, kind) == FIG_PERM_ALLOWED;
    return false;
}
// whether it should be on now: with the screen off only for an app with an ongoing activity (a workout: the chip on the
// face says it runs); a hold the user refused (or revoked in Settings) is dropped
static bool hold_want(hold_t *h, fig_perm_kind_t kind)
{
    bool want = false;
    for (int i = 0; i < HOLDS; i++) {
        if (!h->app[i]) continue;
        fig_perm_t p = fig_permission(h->app[i], kind);
        if (p == FIG_PERM_DENIED) h->app[i] = NULL;
        else if (p == FIG_PERM_ALLOWED && !want) {
            bool running = !W->screenOff;
            if (!running) fig_ongoing_progress(h->app[i], &running);
            want = running;
        }
    }
    return want;
}

// ----- heart rate -----
int fig_hr_start(const fig_app_t *app) { return W ? hold_add(&W->hr, app, FIG_HW_HEART, FIG_PERM_HEALTH) : FIG_ERR_NO_MEM; }
void fig_hr_stop(const fig_app_t *app) { if (W) hold_drop(&W->hr, app); }
bool fig_hr_get(const fig_app_t *app, fig_hr_t *out)
{
    if (!W || !held(&W->hr, app, FIG_PERM_HEALTH) || !W->hr.on || W->hrv.t <= 0) return false;
    *out = W->hrv;
    return true;
}

// ----- GPS -----
int fig_gps_start(const fig_app_t *app) { return W ? hold_add(&W->gps, app, FIG_HW_GPS, FIG_PERM_LOCATION) : FIG_ERR_NO_MEM; }
void fig_gps_stop(const fig_app_t *app) { if (W) hold_drop(&W->gps, app); }
bool fig_gps_get(const fig_app_t *app, fig_gps_t *out)
{
    if (!W || !held(&W->gps, app, FIG_PERM_LOCATION) || !W->gps.on) return false;
    *out = W->gpsv;
    return true;
}

// ----- the health records -----
static int health_gate(const fig_app_t *app)
{
    if (!W || !app) return FIG_ERR_ARG;
    if (!fig_has(FIG_HW_HEALTH)) return FIG_ERR_UNSUPPORTED;
    fig_perm_t p = fig_permission(app, FIG_PERM_HEALTH);
    if (p == FIG_PERM_ASK) fig_permission_request(app, FIG_PERM_HEALTH, NULL, NULL);
    if (p != FIG_PERM_ALLOWED) return FIG_ERR_DENIED;
    double now = fig_now();
    if (!W->health_ok || now - W->healthAt >= 5) {
        W->healthAt = now;
        W->health_ok = true;
        memset(&W->day, 0, sizeof W->day);
        memset(&W->sleep, 0, sizeof W->sleep);
        if (played(FIG_HW_HEALTH)) { W->day = W->inj.day; W->sleep = W->inj.sleep; W->day.hr_last = played(FIG_HW_HEART) ? W->inj.bpm : 0; }
        else if (!board_health(&W->day, &W->sleep)) { memset(&W->day, 0, sizeof W->day); memset(&W->sleep, 0, sizeof W->sleep); W->day.kcal = W->day.kcal_goal = W->day.steps = W->day.steps_goal = W->day.dist_m = W->day.active_min = W->day.active_goal = W->day.stand = W->day.stand_goal = -1; }
        if (W->day.hr_last) W->hr_last = W->day.hr_last;
    }
    return FIG_OK;
}
int fig_health_today(const fig_app_t *app, fig_health_day_t *out)
{
    int r = health_gate(app);
    if (r == FIG_OK) { *out = W->day; out->hr_last = W->hr_last; }
    return r;
}
int fig_health_sleep(const fig_app_t *app, fig_sleep_t *out)
{
    int r = health_gate(app);
    if (r == FIG_OK) *out = W->sleep;
    return r;
}

// ----- the phone -----
// Bluetooth, for Settings: off (until a restart) or on, the connected device, disconnect. -1: a board that can't
int fig__bt(int set)
{
    if (!played(FIG_HW_PHONE)) return board_bt(set);
    if (set >= 0) { W->inj.btOff = !set; if (!set) W->inj.linked = false; }
    return !W->inj.btOff;
}
bool fig__bt_peer(char *name, int cap)
{
    if (!played(FIG_HW_PHONE)) return board_bt_peer(name, cap);
    if (!W->inj.linked) return false;
    snprintf(name, (size_t)cap, "Pixel");
    return true;
}
void fig__bt_disconnect(void)
{
    if (played(FIG_HW_PHONE)) W->inj.linked = false; else board_bt_disconnect();
}
bool fig_phone_linked(void) { return played(FIG_HW_PHONE) ? W->inj.linked : fig_has(FIG_HW_PHONE) && board_phone_link(); }

bool fig_media_get(fig_media_t *out)
{
    if (!W || !fig_has(FIG_HW_PHONE)) return false;
    double now = fig_now();
    if (now - W->mediaAt >= 1 || W->mediaAt == 0) {
        W->mediaAt = now;
        memset(&W->media, 0, sizeof W->media);
        W->media_ok = played(FIG_HW_PHONE) ? W->inj.linked && W->inj.media.available && (W->media = W->inj.media, true)
                                           : board_media(&W->media);
    }
    if (W->media_ok) *out = W->media;
    return W->media_ok;
}

int fig_media_cmd(fig_media_cmd_t cmd)
{
    if (!W || cmd < FIG_MEDIA_PLAY || cmd > FIG_MEDIA_VOLUME_DOWN) return FIG_ERR_ARG;
    if (!fig_has(FIG_HW_PHONE)) return FIG_ERR_UNSUPPORTED;
    W->mediaAt = 0;                      // read again: the state it changes
    if (played(FIG_HW_PHONE)) {
        if (!W->inj.linked || !W->inj.media.available) return FIG_ERR_OFFLINE;
        if (cmd == FIG_MEDIA_PLAY || cmd == FIG_MEDIA_PAUSE) W->inj.media.playing = cmd == FIG_MEDIA_PLAY;
        ESP_LOGI(TAG, "media command %d", (int)cmd);
        return FIG_OK;
    }
    return board_media_cmd(cmd) ? FIG_OK : FIG_ERR_OFFLINE;
}

bool fig_weather_get(fig_weather_t *out)
{
    if (!W || !fig_has(FIG_HW_PHONE)) return false;
    double now = fig_now();
    if (now - W->weatherAt >= 1 || W->weatherAt == 0) {
        W->weatherAt = now;
        W->weather_ok = played(FIG_HW_PHONE) ? W->inj.weather.city[0] && (W->weather = W->inj.weather, true)
                                             : board_weather(&W->weather);
    }
    if (W->weather_ok) *out = W->weather;
    return W->weather_ok;
}

// ----- the motor -----
void fig__vibrate(int ms, float strength)
{
    if (!fig_has(FIG_HW_VIBRATE) || ms <= 0 || !(strength > 0)) return;
    if (ms > 2000) ms = 2000;
    if (strength > 1) strength = 1;
    if (played(FIG_HW_VIBRATE)) ESP_LOGI(TAG, "vibrate %d ms at %.2f", ms, strength);
    else board_vibrate(strength, ms);
}
void fig_vibrate(int ms, float strength)
{
    // (alarms and timers buzz through fig__vib_buzz, Settings' preview too: those still do)
    if (!fig__dnd_now()) fig__vibrate(ms, strength);
}

// ----- a measurement -----
#define MEASURE_S(what) ((what) == FIG_MEASURE_SPO2 ? 60 : 90)   // given up after (the stock's own stress test ends sooner)
static void measure_end(fig_measure_state_t state)
{
    if (W->ms.state != FIG_MEASURE_RUNNING) return;
    W->ms.state = state;
    if (!played(FIG_HW_HEALTH)) board_measure(W->ms.what, false);
    W->health_ok = false;                // the records have it: read them again
}
int fig_measure_start(const fig_app_t *app, fig_measure_t what)
{
    int r = health_gate(app);
    if (r != FIG_OK) return r;
    if (W->ms.state == FIG_MEASURE_RUNNING) {
        if (W->ms.app != app) return FIG_ERR_BUSY;
        if (W->ms.what == what) return FIG_OK;
        measure_end(FIG_MEASURE_IDLE);
    }
    double now = fig_now();
    W->ms.app = app; W->ms.what = what; W->ms.state = FIG_MEASURE_RUNNING; W->ms.value = 0;
    W->ms.since = now; W->ms.next = now + 1;
    if (!played(FIG_HW_HEALTH)) board_measure(what, true);
    return FIG_OK;
}
void fig_measure_stop(const fig_app_t *app)
{
    if (!W || !app || W->ms.app != app) return;
    measure_end(FIG_MEASURE_IDLE);
    W->ms.state = FIG_MEASURE_IDLE;
}
fig_measure_state_t fig_measure_get(const fig_app_t *app, int *value)
{
    if (!W || !app || W->ms.app != app || fig_permission(app, FIG_PERM_HEALTH) != FIG_PERM_ALLOWED) return FIG_MEASURE_IDLE;
    if (value && W->ms.state == FIG_MEASURE_DONE) *value = W->ms.value;
    return W->ms.state;
}
static void measure_frame(double now)
{
    if (W->ms.state != FIG_MEASURE_RUNNING) return;
    if (W->screenOff || fig_permission(W->ms.app, FIG_PERM_HEALTH) != FIG_PERM_ALLOWED) { measure_end(FIG_MEASURE_IDLE); return; }
    if (now < W->ms.next) return;
    W->ms.next = now + 1;
    int v = !played(FIG_HW_HEALTH) ? board_measure_read(W->ms.what) : now - W->ms.since >= 3 ? W->inj.measure : 0;
    if (v > 0) {
        W->ms.value = v;                 // (never logged: personal data)
        if (played(FIG_HW_HEALTH)) *(W->ms.what == FIG_MEASURE_SPO2 ? &W->inj.day.spo2_last : &W->inj.day.stress_last) = v;
        measure_end(FIG_MEASURE_DONE);
    } else if (v == -2) measure_end(FIG_MEASURE_OFF_WRIST);
    else if (v < 0 || now - W->ms.since >= MEASURE_S(W->ms.what)) measure_end(FIG_MEASURE_FAILED);
}

// ----- the frame loop -----
void fig__watch_screen(bool on) { if (W) W->screenOff = !on; }

void fig__watch_frame(double now)
{
    if (!W) return;
    measure_frame(now);
    bool want = hold_want(&W->hr, FIG_PERM_HEALTH);
    if (want != W->hr.on) {
        W->hr.on = want;
        if (!played(FIG_HW_HEART)) board_hr_power(want);
        memset(&W->hrv, 0, sizeof W->hrv);          // no reading from before: it starts again
        W->hr.next = now;
        ESP_LOGI(TAG, "heart rate %s", want ? "on" : "off");
    }
    if (want && now >= W->hr.next) {
        W->hr.next = now + 1;
        bool worn = false;
        int bpm = played(FIG_HW_HEART) ? (worn = W->inj.worn, W->inj.bpm) : board_hr_read(&worn);
        W->hrv = (fig_hr_t){ .bpm = worn ? bpm : 0, .worn = worn, .t = now };   // (never logged: personal data)
        if (W->hrv.bpm) W->hr_last = W->hrv.bpm;
    }
    want = hold_want(&W->gps, FIG_PERM_LOCATION);
    if (want != W->gps.on) {
        W->gps.on = want;
        if (!played(FIG_HW_GPS)) board_gps_power(want);
        memset(&W->gpsv, 0, sizeof W->gpsv);
        W->gps.next = now;
        ESP_LOGI(TAG, "GPS %s", want ? "on" : "off");
    }
    if (want && now >= W->gps.next) {
        W->gps.next = now + 1;
        fig_gps_t g = { 0 };
        if (played(FIG_HW_GPS) ? (g = W->inj.gps, true) : board_gps_read(&g)) {
            if (!g.fix) g.lat = g.lon = 0, g.alt_m = 0;
            g.t = now;
            W->gpsv = g;
        }
    }
}

// ----- `watch`: plays the sensors, the records and the phone -----
//   watch                                       what's played
//   watch hr BPM | off-wrist | off               watch gps LAT LON [ALT] | nofix | off
//   watch phone on | off                         watch media playing|paused TITLE|ARTIST | off
//   watch weather TEMP CODE CITY | off           watch health KCAL GOAL BPM_LO BPM_HI [STEPS GOAL [MINUTES GOAL STAND GOAL]] | off
//   watch vibrate on | off                       (fig_vibrate logged instead of buzzing)
//   watch measure VALUE | fail | off-wrist | off (a measurement's answer; with `watch health`)
//   watch sleep START_MIN KIND:MIN,KIND:MIN,… [NIGHTS_AGO] | off   (after `watch health`: the last night, fell asleep at that
//                                                minute of the local day, its stages by fig_sleep_t's kind)
static void day_fill(fig_health_day_t *d, int kcal, int goal, int lo, int hi, int steps, int steps_goal, int act, int act_goal, int stand, int stand_goal)
{
    memset(d, 0, sizeof *d);
    d->kcal = kcal; d->kcal_goal = goal; d->hr_min = lo; d->hr_max = hi;
    d->steps = steps; d->steps_goal = steps_goal; d->dist_m = steps * 7 / 10;
    d->active_min = act; d->active_goal = act_goal; d->stand = stand; d->stand_goal = stand_goal;
    static const uint8_t PART[FIG_HEALTH_HOURS] = { [7] = 6, 14, 9, 3, 4, 12, 8, 2, 3, 5, 10, 16, 8 };   // % of the day by hour (7:00 … 19:00)
    for (int h = 0; h < FIG_HEALTH_HOURS; h++) {
        d->hr_lo[h] = (uint8_t)lo; d->hr_hi[h] = (uint8_t)(lo + (hi - lo) * (h % 6 + 1) / 6);
        d->steps_h[h] = (uint16_t)(steps * PART[h] / 100); d->kcal_h[h] = (uint16_t)(kcal * PART[h] / 100);
        d->active_h[h] = (uint8_t)(act * PART[h] / 100); d->stand_h[h] = h >= 7 && h < 7 + stand;   // (a stand an hour from 7:00)
        if (!hi) continue;               // (never worn: no oxygen, no stress)
        d->spo2_lo[h] = (uint8_t)(94 + h % 3); d->spo2_hi[h] = (uint8_t)(97 + h % 3);
        d->stress_lo[h] = (uint8_t)(15 + h % 4 * 5); d->stress_hi[h] = (uint8_t)(35 + h % 5 * 8);
    }
    if (hi) { d->spo2_last = 97; d->stress_last = 42; }
}
static void sleep_fill(fig_sleep_t *s)
{
    time_t now = time(NULL);
    s->valid = true; s->end = now - now % 86400 + 7 * 3600; s->start = s->end - 8 * 3600; s->n = 8;
    for (int i = 0; i < s->n; i++) { s->stage[i].kind = (uint8_t)((i * 3 + 1) % 4); s->stage[i].seconds = 3600; }
}
/// "1390 2:25,3:40,0:5 [ago]": the latest such night that is over by now, `ago` nights back; false: can't read it.
static bool sleep_play(fig_sleep_t *s, const char *a)
{
    int start, used = 0, ago = 0, all = 0;
    memset(s, 0, sizeof *s);
    if (sscanf(a, " %*s %d %n", &start, &used) != 1 || !used) return false;
    for (a += used; s->n < FIG_SLEEP_STAGES; a++) {
        int kind, min, k = 0;
        if (sscanf(a, "%d:%d%n", &kind, &min, &k) != 2 || min <= 0) return false;
        s->stage[s->n].kind = (uint8_t)kind; s->stage[s->n++].seconds = (uint32_t)min * 60;
        all += min * 60;
        a += k;
        if (*a != ',') break;
    }
    sscanf(a, " %d", &ago);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_hour = tm.tm_sec = 0; tm.tm_min = start;
    s->start = mktime(&tm);
    while (s->start + all > now) s->start -= 86400;
    s->start -= (time_t)ago * 86400;
    s->end = s->start + all;
    s->valid = true;
    return true;
}
static void weather_fill(fig_weather_t *w, int t, int code, const char *city)
{
    memset(w, 0, sizeof *w);
    snprintf(w->city, sizeof w->city, "%s", city);
    w->temp_c = t; w->code = code;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    w->first_hour = (tm.tm_hour + 1) % 24;
    for (int i = 0; i < FIG_WEATHER_HOURS; i++) { w->hour[i].temp_c = t + (i % 12 < 6 ? i % 6 : 6 - i % 6) - 3; w->hour[i].code = code; }
    for (int d = 0; d < FIG_WEATHER_DAYS; d++) { w->day[d].lo_c = t - 4 + d % 3; w->day[d].hi_c = t + 3 + d % 2; w->day[d].code = code; }
    w->sunrise = now - now % 86400 + 6 * 3600; w->sunset = w->sunrise + 12 * 3600; w->received = now;
}

static void cmd_watch(const char *a0, const char *rest0)
{
    if (!W) { printf("@ERR watch: no memory\n"); return; }
    // the board's console splits off the first word; the host harness hands the whole line: read either the same way
    char line[256], what[12] = "", arg[24] = "";
    snprintf(line, sizeof line, "%s %s", a0 ? a0 : "", rest0 ? rest0 : "");
    int used = 0;
    sscanf(line, " %11s %23s %n", what, arg, &used);
    const char *rest = line + used;
    bool off = !strcmp(arg, "off");
    if (!what[0]) {
        printf("@OK watch played 0x%x hr %d%s gps %s phone %s media %s weather %s health %s\n", (unsigned)W->inj.hw,
               W->inj.bpm, W->inj.worn ? "" : " off-wrist", played(FIG_HW_GPS) ? (W->inj.gps.fix ? "fix" : "nofix") : "-",
               played(FIG_HW_PHONE) ? (W->inj.linked ? "on" : "off") : "-", W->inj.media.available ? (W->inj.media.playing ? "playing" : "paused") : "-",
               W->inj.weather.city[0] ? W->inj.weather.city : "-", played(FIG_HW_HEALTH) ? "on" : "-");
        return;
    }
    if (!strcmp(what, "hr")) {
        if (off) W->inj.hw &= ~FIG_HW_HEART;
        else { W->inj.hw |= FIG_HW_HEART; W->inj.worn = strcmp(arg, "off-wrist") != 0; W->inj.bpm = W->inj.worn ? atoi(arg) : 0; }
        W->hr.next = 0;
    } else if (!strcmp(what, "gps")) {
        double lat, lon;
        float alt = 0;
        if (off) W->inj.hw &= ~FIG_HW_GPS;
        else if (!strcmp(arg, "nofix")) { W->inj.hw |= FIG_HW_GPS; W->inj.gps = (fig_gps_t){ .sats = 3 }; }
        else if (sscanf(line, " %*s %lf %lf %f", &lat, &lon, &alt) >= 2) {
            W->inj.hw |= FIG_HW_GPS;
            W->inj.gps = (fig_gps_t){ .fix = true, .lat = lat, .lon = lon, .alt_m = alt, .sats = 9 };
        } else { printf("@ERR watch gps LAT LON [ALT] | nofix | off\n"); return; }
        W->gps.next = 0;
    } else if (!strcmp(what, "phone")) {
        if (off) W->inj.linked = false;
        else { W->inj.hw |= FIG_HW_PHONE; W->inj.linked = true; }
    } else if (!strcmp(what, "media")) {
        if (off) memset(&W->inj.media, 0, sizeof W->inj.media);
        else {
            W->inj.hw |= FIG_HW_PHONE; W->inj.linked = true;
            W->inj.media.available = true;
            W->inj.media.playing = !strcmp(arg, "playing");
            const char *bar = strchr(rest, '|');
            snprintf(W->inj.media.title, sizeof W->inj.media.title, "%.*s", bar ? (int)(bar - rest) : (int)strlen(rest), rest);
            snprintf(W->inj.media.artist, sizeof W->inj.media.artist, "%s", bar ? bar + 1 : "");
            for (char *e = W->inj.media.artist + strlen(W->inj.media.artist); e > W->inj.media.artist && (e[-1] == '\n' || e[-1] == ' '); ) *--e = 0;
        }
        W->mediaAt = 0;
    } else if (!strcmp(what, "weather")) {
        int t, code;
        char city[33] = "";
        if (off) memset(&W->inj.weather, 0, sizeof W->inj.weather);
        else if (sscanf(line, " %*s %d %d %32[^\n]", &t, &code, city) == 3) {
            for (char *e = city + strlen(city); e > city && e[-1] == ' '; ) *--e = 0;   // ("New York" keeps its space)
            W->inj.hw |= FIG_HW_PHONE; W->inj.linked = true;
            weather_fill(&W->inj.weather, t, code, city);
        } else { printf("@ERR watch weather TEMP CODE CITY | off\n"); return; }
        W->weatherAt = 0;
    } else if (!strcmp(what, "health")) {
        int kcal, goal, lo, hi, steps = 0, steps_goal = 0, act = 0, act_goal = 0, stand = 0, stand_goal = 0;
        if (off) W->inj.hw &= ~FIG_HW_HEALTH;
        else if (sscanf(line, " %*s %d %d %d %d %d %d %d %d %d %d", &kcal, &goal, &lo, &hi, &steps, &steps_goal, &act, &act_goal, &stand, &stand_goal) >= 4) {
            W->inj.hw |= FIG_HW_HEALTH;
            day_fill(&W->inj.day, kcal, goal, lo, hi, steps, steps_goal, act, act_goal, stand, stand_goal);
            sleep_fill(&W->inj.sleep);
        } else { printf("@ERR watch health KCAL GOAL BPM_LO BPM_HI [STEPS GOAL [MINUTES GOAL STAND GOAL]] | off\n"); return; }
        W->health_ok = false;
    } else if (!strcmp(what, "sleep")) {
        fig_sleep_t s = { 0 };
        if (!off && !sleep_play(&s, line)) { printf("@ERR watch sleep START_MIN KIND:MIN,KIND:MIN,… [NIGHTS_AGO] | off\n"); return; }
        W->inj.sleep = s;
        W->health_ok = false;
    } else if (!strcmp(what, "measure")) {
        W->inj.measure = !strcmp(arg, "off-wrist") ? -2 : !strcmp(arg, "fail") ? -1 : atoi(arg);
    } else if (!strcmp(what, "vibrate")) {
        if (off) W->inj.hw &= ~FIG_HW_VIBRATE; else W->inj.hw |= FIG_HW_VIBRATE;
    } else { printf("@ERR watch hr|gps|phone|media|weather|health|sleep|measure|vibrate …\n"); return; }
    printf("@OK watch %s %s\n", what, off ? "off" : "played");
}

void fig__watch_init(void)
{
    W = heap_caps_calloc(1, sizeof *W, MALLOC_CAP_SPIRAM);
    if (!W) ESP_LOGE(TAG, "no memory for the watch's services");
    fig_console_add("watch", cmd_watch);
}
