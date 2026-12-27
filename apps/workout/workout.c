// Workout: a list of kinds, then one screen that is ready, runs or is paused, a summary, and the last workouts.
//   home      the kinds and the history; while a workout goes on, a row back to it instead of the kinds. Its top bar's
//             blind: the last seven days, and Settings
//   workout   ready (heart rate, whether the GPS has a fix), then live: time, heart rate with its zone, distance; the
//             crown or a vertical swipe: pace, average, calories. Pause; End only while paused, and it asks (a sleeve)
//   summary   a finished workout: totals and the time in each heart rate zone; Delete
// A running workout has an ongoing activity, so its sensors and on_frame go on with the screen off (once a second).
//
// Time is the wall clock's (time(NULL)), added up a step at a time: fig_now() may stand still while the watch sleeps.
// A step no clock could make (back, or far past what fig_now() saw) is the clock being set: fig_now()'s counts then.
//
// Personal data: positions and heart rate are never logged, and the route isn't kept anywhere: a fix is only compared
// with the one before it. The store has totals.
//
// Store: "now" the workout going on, about once a minute (a restart brings it back paused); "hist" the last ones.
// Settings: wo.kg, wo.max, wo.mi, wo.buzz.
#include "workout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#define TAG "workout"

// ----- the kinds -----
// met: the Compendium of Physical Activities (2011), rounded. vmax: faster than this between two fixes is a bad fix, m/s.
typedef struct { const char *name; int icon; bool outdoor, speed; float met, vmax; } kind_t;
static const kind_t KIND[] = {
    { "Run", FIG_ICON_STEPS, true, false, 9.8f, 9 },
    { "Walk", FIG_ICON_STAND, true, false, 3.5f, 4 },
    { "Cycle", FIG_ICON_TARGET, true, true, 7.5f, 25 },
    { "Treadmill", FIG_ICON_STEPS, false, false, 9.0f, 0 },
    { "Strength", FIG_ICON_EXERCISE, false, false, 5.0f, 0 },
    { "Other", FIG_ICON_STOPWATCH, false, false, 5.0f, 0 },
};
#define NKINDS (int)(sizeof KIND / sizeof KIND[0])
#define ZONES 5

// ----- state -----
#define VER 1
/// A workout's totals: the one going on, the checkpoint and a history entry alike.
typedef struct {
    uint8_t ver, kind;
    uint16_t hr_max;
    int32_t laps;
    int64_t start;                                          // unix time
    float secs, dist, kcal;                                 // running time, s; metres; an estimate
    float hr_sum, hr_secs;                                  // for the average
    float zone[ZONES];                                      // seconds in each
    float lap_at;                                           // secs at the last lap
} wk_t;

#define HIST 40                                             // (one store value: ≤ 3,968 bytes)
static wk_t *hist;                                          // newest first; PSRAM
static int nhist;
static wk_t W;                                              // the workout going on (or getting ready)
static enum { READY, RUNNING, PAUSED } st;
static int version;                                         // bumps when the home list's rows change

typedef struct { bool have; double lat, lon; float t; int bad; } track_t;   // the fix distance is measured from
static track_t trk;
static float speed, movedAt;                                // smoothed m/s; W.secs at the last movement
static float lapS;                                          // the last lap's time, shown for LAP_SHOW s
static time_t wallAt, pausedAt;                             // the last tick; when it was paused
static double nowAt;                                        // fig_now() at the last tick
static int kept;                                            // the minute of the last checkpoint

static struct { int kg, max; bool miles, buzz; } cfg = { 70, 190, false, true };

static bool active(void) { return st != READY; }
static bool allowed(void) { return fig_permission(&WORKOUT_APP, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED; }

// ----- the sums -----
#define JITTER_M 5.0f                                       // a fix closer than this to the last one isn't movement yet
#define BAD_FIXES 5
/// Metres from the anchor to a fix t seconds into the workout, 0 while it's jitter, drift or a jump; *v its speed.
// ponytail: a distance gate and a speed gate; a Kalman filter if routes under trees measure long
static float track_step(track_t *k, double lat, double lon, float t, float vmax, float *v)
{
    float dt = t - k->t, d = 0;
    if (k->have) {
        // equirectangular: exact enough over the few metres between fixes
        float dy = (float)(lat - k->lat) * 111195.0f, dx = (float)(lon - k->lon) * 111195.0f * cosf((float)lat * FIG_PI / 180);
        d = sqrtf(dx * dx + dy * dy);
        if (dt < 1) dt = 1;
        if (d < JITTER_M) { k->bad = 0; return 0; }         // the anchor stays: a slow walk adds up to a step
        if (d > vmax * (dt + 1) && ++k->bad < BAD_FIXES) return 0;     // a jump; several in a row: the anchor was wrong
    }
    bool counts = k->have && d <= vmax * (dt + 1) && d > 0.3f * dt;    // (slower than 0.3 m/s: standing, the fix wanders)
    *k = (track_t){ .have = true, .lat = lat, .lon = lon, .t = t };
    if (!counts) return 0;
    *v = d / dt;
    return d;
}
static int zone_of(int bpm)                                 // 0…4: under 60, 70, 80, 90 % of the highest, and over
{
    int z = bpm * 10 / cfg.max - 5;
    return z < 0 ? 0 : z >= ZONES ? ZONES - 1 : z;
}
/// kcal = MET × kg × hours (the Compendium's): by kind and weight alone, so an estimate.
static float burn(int kind, float s) { return KIND[kind].met * cfg.kg * s / 3600; }
/// Seconds since the last tick, by the wall clock unless it was set in between.
static float step_s(double wall, double own) { return wall < 0 || wall > own + 120 ? (float)own : (float)wall; }

// ----- the store and the settings -----
static void keep_now(void) { kept = (int)(W.secs / 60); if (fig_store_put(&WORKOUT_APP, "now", &W, sizeof W) != FIG_OK) ESP_LOGW(TAG, "the checkpoint wasn't kept"); }
static bool keep_hist(bool ended)
{
    fig_store_txn_t *t = fig_store_begin(&WORKOUT_APP);
    if (!t) return false;
    if (nhist) fig_store_txn_put(t, "hist", hist, nhist * (int)sizeof *hist);
    else fig_store_txn_delete(t, "hist");
    if (ended) fig_store_txn_delete(t, "now");
    return fig_store_commit(t) == FIG_OK;
}
static void load(void)
{
    int n = 0;
    nhist = 0; st = READY;
    if (hist && fig_store_get(&WORKOUT_APP, "hist", hist, HIST * sizeof *hist, &n) == FIG_OK && n % sizeof *hist == 0 && hist[0].ver == VER) nhist = n / (int)sizeof *hist;
    if (fig_store_get(&WORKOUT_APP, "now", &W, sizeof W, &n) == FIG_OK && n == sizeof W && W.ver == VER && W.kind < NKINDS) { st = PAUSED; pausedAt = 0; }
    version++;
}
static int load_int(const char *k, int def, int lo, int hi)
{
    char b[16];
    if (!fig_settings_get(&WORKOUT_APP, k, b, sizeof b)) return def;
    int v = atoi(b);
    return v < lo ? lo : v > hi ? hi : v;
}
static void save_int(const char *k, int v) { char b[16]; snprintf(b, sizeof b, "%d", v); fig_settings_set(&WORKOUT_APP, k, b); }

// ----- how things read -----
static float unit_m(void) { return cfg.miles ? 1609.344f : 1000; }
static const char *unit(void) { return cfg.miles ? "mi" : "km"; }
static const char *hms(char b[16], float secs)
{
    int s = (int)secs;
    if (s < 3600) snprintf(b, 16, "%d:%02d", s / 60, s % 60);
    else snprintf(b, 16, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    return b;
}
static const char *dist(char b[16], float m) { snprintf(b, 16, "%.2f", (double)(floorf(m / unit_m() * 100) / 100)); return b; }
/// A speed as the kind's: minutes a kilometre, or km/h; "--" while standing.
static const char *pace(char b[16], int kind, float v)
{
    if (KIND[kind].speed) { snprintf(b, 16, "%.1f", (double)(v * 3600 / unit_m())); return b; }
    return v < 0.3f ? strcpy(b, "--") : hms(b, unit_m() / v);
}
static const char *pace_unit(int kind) { return KIND[kind].speed ? cfg.miles ? "mph" : "km/h" : cfg.miles ? "/mi" : "/km"; }
static const char *pace_name(int kind) { return KIND[kind].speed ? "Speed" : "Pace"; }
static int hr_avg(const wk_t *w) { return w->hr_secs > 0 ? (int)(w->hr_sum / w->hr_secs + 0.5f) : 0; }
static const char *bpm(char b[16], int v) { if (v) snprintf(b, 16, "%d", v); else strcpy(b, "--"); return b; }
static const char *when(char b[32], int64_t t)
{
    static const char *const MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    time_t at = (time_t)t;
    struct tm tm;
    localtime_r(&at, &tm);
    if (tm.tm_year < 125) snprintf(b, 32, "Date not known");                // the clock wasn't set
    else snprintf(b, 32, "%d %s, %d:%02d", tm.tm_mday, MON[tm.tm_mon], tm.tm_hour, tm.tm_min);
    return b;
}
static fig_color_t zone_color(int z)
{
    const fig_theme_t *th = fig_theme();
    return z == 0 ? th->onSurfaceVariant : z == 1 ? th->info : z == 2 ? th->success : z == 3 ? th->warning : th->error;
}
/// A value and its unit on one baseline, centred on cx; the value's capitals centred on cy.
static void amount(const fig_xf_t *f, float a, const fig_text_style_t *st_, const char *v, const char *u, float cx, float cy, fig_color_t c)
{
    const fig_text_style_t *su = &FIG_TYPE_TITLE_SMALL;
    float wv = fig_text_width(st_, v), wu = fig_text_width(su, u), x = cx - (wv + FIG_SPACE_XS + wu) / 2;
    fig_text_mid(st_, v, f, x + wv / 2, cy, c, a);
    fig_text_mid(su, u, f, x + wv + FIG_SPACE_XS + wu / 2, cy + (fig_text_cap_height(st_) - fig_text_cap_height(su)) / 2, fig_theme()->onSurfaceVariant, a);
}

// ----- the workout, a tick at a time (whatever shows, the screen on or off) -----
static const fig_screen_t HOME, LIVE, SUMMARY;
static bool hrHeld, gpsHeld;                                // the sensors, started for it
static fig_hr_t hr;
static bool haveHr;
static fig_gps_t gps;
static bool fix;                                            // a position, and not an old one

static void sensors(void)
{
    // while it runs, or its screen gets ready; paused, for ten minutes (a traffic light, not a forgotten workout)
    bool want = st == RUNNING || (st == PAUSED && time(NULL) - pausedAt < 600) || (st == READY && fig_nav_top() == &LIVE && !fig_locked());
    bool wantGps = want && KIND[W.kind].outdoor;
    if (want && !hrHeld) hrHeld = fig_hr_start(&WORKOUT_APP) == FIG_OK;
    if (!want && hrHeld) { fig_hr_stop(&WORKOUT_APP); hrHeld = false; }
    if (wantGps && !gpsHeld) gpsHeld = fig_gps_start(&WORKOUT_APP) == FIG_OK;
    if (!wantGps && gpsHeld) { fig_gps_stop(&WORKOUT_APP); gpsHeld = false; }
    haveHr = fig_hr_get(&WORKOUT_APP, &hr);
    fix = fig_gps_get(&WORKOUT_APP, &gps) && gps.fix && fig_now() - gps.t < 10;
}
static int bpm_now(void) { return haveHr ? hr.bpm : 0; }

static void tick(void)
{
    time_t w = time(NULL);
    double n = fig_now();
    if (w == wallAt) return;
    float dt = step_s(difftime(w, wallAt), n - nowAt);
    wallAt = w; nowAt = n;
    W.secs += dt;
    W.kcal += burn(W.kind, dt);
    int b = bpm_now();
    if (b && dt < 10) {                                     // (after a stretch nobody measured, one reading doesn't speak for it)
        W.hr_sum += b * dt; W.hr_secs += dt;
        W.zone[zone_of(b)] += dt;
        if (b > W.hr_max) W.hr_max = (uint16_t)b;
    }
    if (fix) {
        float v = 0, d = track_step(&trk, gps.lat, gps.lon, W.secs, KIND[W.kind].vmax, &v);
        if (d > 0) {
            float gap = W.secs - movedAt;
            speed = speed > 0 ? speed + (v - speed) * gap / (gap + 8) : v;
            movedAt = W.secs;
            W.dist += d;
        }
    }
    if (W.secs - movedAt > 10) speed = 0;                   // standing
    int laps = (int)(W.dist / unit_m());
    if (laps > W.laps) {
        lapS = W.secs - W.lap_at;
        W.laps = laps; W.lap_at = W.secs;
        if (cfg.buzz) fig_vibrate(500, 1);
    }
    if ((int)(W.secs / 60) != kept) keep_now();
}
static void run(void)                                       // from ready, or on from a pause
{
    if (st == READY) W = (wk_t){ .ver = VER, .kind = W.kind, .start = time(NULL) };
    st = RUNNING;
    wallAt = time(NULL); nowAt = fig_now();
    trk.have = false; speed = 0; movedAt = W.secs;          // (what was walked while paused doesn't count)
    version++;
    keep_now();
    fig_vibrate(80, 0.7f);
}
static void pause(void)
{
    st = PAUSED; pausedAt = time(NULL);
    version++;
    keep_now();
    fig_vibrate(80, 0.7f);
}

// ----- the face: the time, and the ongoing activity (which keeps the sensors on with the screen off) -----
static bool time_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = active() ? KIND[W.kind].icon : FIG_ICON_EXERCISE;
    if (!active()) { d->type = FIG_COMP_EMPTY; fig_comp_time(d->text, 0); }  // (its "0:00" shows in a slot the user chose)
    else if (st == RUNNING) d->count_from = fig_now() - W.secs;
    else fig_comp_time(d->text, (int)W.secs);
    if (st != RUNNING) d->tint = FIG_TINT_QUIET;
    snprintf(d->desc, sizeof d->desc, "Workout%s", st == RUNNING ? ", running" : active() ? ", paused" : "");
    return true;
}
static const fig_comp_provider_t TIME = { .id = "workout.time", .name = "Workout time", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = time_get };
static const fig_comp_provider_t *const COMPS[] = { &TIME, NULL };

static void face_follow(void)
{
    static int chip = -1, was = -1;
    static double from;
    double f = fig_now() - W.secs;
    // counted from a start: said again when fig_now() stood still in the watch's sleep
    if ((int)st != was || (st == RUNNING && fabs(f - from) > 1.5)) {        // figos-lint: allow (double: a boot-long clock)
        was = (int)st; from = f;
        fig_comp_changed("workout.time");
        if (chip >= 0) { fig_ongoing_end(chip); chip = -1; }
    }
    if (!active()) return;
    if (chip < 0) chip = fig_ongoing_start(&WORKOUT_APP, &(fig_ongoing_t){ .icon = KIND[W.kind].icon, .same_as = "workout.time", .timeout_s = UINT16_MAX,
                             .status = st == RUNNING ? "Workout %T" : "Paused", .count_from = st == RUNNING ? f : 0 });
    // its ring: this kilometre, or this hour (never the turning arc: it would redraw the face every frame)
    float p = KIND[W.kind].outdoor ? W.dist / unit_m() : W.secs / 3600;
    fig_ongoing_update(chip, p - floorf(p), NULL);
}

static void on_frame(float dt)
{
    (void)dt;
    sensors();
    if (st == RUNNING) tick();
    face_follow();
    fig_screen_keep_on(&WORKOUT_APP, st == READY && gpsHeld && !fix && fig_nav_top() == &LIVE);     // (off, the search would stop)
}

// ===== the workout's screen =====
#define TIME_Y 114.0f
#define MID_Y 194.0f
#define ZONE_Y 235.0f
#define LOW_Y 298.0f
#define END_Y 284.0f
#define END_R 40.0f
#define LAP_SHOW 15
static fig_spring_t pg;                                     // the page shown, fractional while it turns
static int page;
static bool dragging, onEnd;
static float pgAtDown;

static void go_page(int p) { if (p != page) { page = p; fig_sfx(FIG_SFX_CLICK); } fig_spring_to(&pg, (float)page); }
static void live_enter(void)
{
    page = 0; dragging = onEnd = false;
    hrHeld = gpsHeld = false;                               // started again: allowed in Settings since
    fig_spring_init(&pg, 0, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.001f);
}
static void live_step(float dt) { fig_spring_step(&pg, dt); }

static const char *hr_says(void)                            // instead of a zone
{
    return !allowed() ? "Health data is off" : haveHr && !hr.worn ? "Not on your wrist" : "Measuring";
}
static bool gps_off(void) { return !gpsHeld && KIND[W.kind].outdoor; }
static bool finding(void) { return st == READY && KIND[W.kind].outdoor && gpsHeld && !fix && fig_permission(&WORKOUT_APP, FIG_PERM_LOCATION) == FIG_PERM_ALLOWED; }

static void draw_hr(const fig_xf_t *f, float a, float y, bool zone)
{
    const fig_theme_t *th = fig_theme();
    int b = bpm_now(), z = b ? zone_of(b) : 0;
    char n[16], s[32];
    snprintf(s, sizeof s, zone && b ? "Zone %d" : "bpm", z + 1);
    const char *say = b ? s : hr_says();
    const fig_text_style_t *sn = &FIG_TYPE_NUMERAL_SMALL, *ss = b ? &FIG_TYPE_TITLE_SMALL : &FIG_TYPE_BODY_MEDIUM;
    float wn = b ? fig_text_width(sn, bpm(n, b)) + FIG_SPACE_S : 0, ws = fig_text_width(ss, say);
    float x = FIG_REF_C - (FIG_ICON_SIZE_M + FIG_SPACE_S + wn + ws) / 2;
    fig_icon(f, FIG_ICON_HEART, x + FIG_ICON_SIZE_M / 2, y, FIG_ICON_SIZE_M, b && zone ? zone_color(z) : b ? th->vivid : th->outline, a);
    x += FIG_ICON_SIZE_M + FIG_SPACE_S;
    if (b) fig_text_mid(sn, n, f, x + (wn - FIG_SPACE_S) / 2, y, th->onSurface, a);
    fig_text_mid(ss, say, f, x + wn + ws / 2, y, th->onSurfaceVariant, a);
}

#define SEG_W 48.0f
static void draw_main(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    const kind_t *k = &KIND[W.kind];
    static const fig_text_style_t *const BIG[] = { &FIG_TYPE_NUMERAL_LARGE, &FIG_TYPE_NUMERAL_MEDIUM };
    char t[16], n[16], s[24];
    hms(t, W.secs);
    fig_text_mid(BIG[W.secs >= 3600], t, f, FIG_REF_C, TIME_Y, st == PAUSED ? th->onSurfaceVariant : th->onSurface, a);

    if (st == PAUSED) {                                     // what it came to, and End
        if (k->outdoor) amount(f, a, &FIG_TYPE_NUMERAL_SMALL, dist(n, W.dist), unit(), FIG_REF_C, MID_Y, th->onSurface);
        else { snprintf(n, sizeof n, "%d", (int)W.kcal); amount(f, a, &FIG_TYPE_NUMERAL_SMALL, n, "kcal", FIG_REF_C, MID_Y, th->onSurface); }
        fig_circle(f, FIG_REF_C, END_Y, END_R, th->errorContainer, a);
        if (onEnd) fig_circle(f, FIG_REF_C, END_Y, END_R, th->onErrorContainer, a * FIG_STATE_PRESSED);
        fig_icon(f, FIG_ICON_STOP, FIG_REF_C, END_Y, FIG_ICON_SIZE_L, th->onErrorContainer, a);
        return;
    }
    draw_hr(f, a, MID_Y, true);
    int b = bpm_now(), z = b ? zone_of(b) : -1;
    for (int i = 0; i < ZONES; i++) {
        float x = FIG_REF_C + (i - ZONES / 2.0f) * (SEG_W + FIG_SPACE_XXS) + FIG_SPACE_XXS / 2;
        fig_rrect(f, x, ZONE_Y - FIG_STROKE_TRACK / 2, SEG_W, FIG_STROKE_TRACK, FIG_RADIUS_FULL(FIG_STROKE_TRACK),
                  i == z ? zone_color(i) : fig_color_dim(zone_color(i), FIG_RING_TRACK), a);
    }
    if (!k->outdoor) { snprintf(n, sizeof n, "%d", (int)W.kcal); amount(f, a, &FIG_TYPE_NUMERAL_SMALL, n, "kcal", FIG_REF_C, LOW_Y, th->onSurface); }
    else if (W.laps && W.secs - W.lap_at < LAP_SHOW && lapS > 0) {
        snprintf(s, sizeof s, "for %s %d", unit(), (int)W.laps);
        amount(f, a, &FIG_TYPE_NUMERAL_SMALL, hms(n, lapS), s, FIG_REF_C, LOW_Y, th->vivid);
    }
    else if (W.dist <= 0 && !fix) fig_text_mid(&FIG_TYPE_TITLE_SMALL, gps_off() ? "Location is off" : "Finding GPS", f, FIG_REF_C, LOW_Y, th->onSurfaceVariant, a);
    else amount(f, a, &FIG_TYPE_NUMERAL_SMALL, dist(n, W.dist), unit(), FIG_REF_C, LOW_Y, fix ? th->onSurface : th->onSurfaceVariant);
}

static void draw_line(const fig_xf_t *f, float a, float y, const char *label, const char *v, const char *u)
{
    const fig_theme_t *th = fig_theme();
    const fig_text_style_t *sl = &FIG_TYPE_BODY_LARGE, *sv = &FIG_TYPE_NUMERAL_EXTRA_SMALL, *su = &FIG_TYPE_BODY_SMALL;
    float wu = fig_text_width(su, u), wv = fig_text_width(sv, v), x1 = FIG_REF_W - 62, base = y + fig_text_cap_height(sv) / 2;
    fig_text_mid(sl, label, f, 62 + fig_text_width(sl, label) / 2, base - fig_text_cap_height(sl) / 2, th->onSurfaceVariant, a);
    fig_text_mid(sv, v, f, x1 - wu - FIG_SPACE_XS - wv / 2, y, th->onSurface, a);
    fig_text_mid(su, u, f, x1 - wu / 2, base - fig_text_cap_height(su) / 2, th->onSurfaceVariant, a);
}
static void draw_more(const fig_xf_t *f, float a)
{
    char n[16];
    if (KIND[W.kind].outdoor) {
        draw_line(f, a, 124, pace_name(W.kind), pace(n, W.kind, fix ? speed : 0), pace_unit(W.kind));
        draw_line(f, a, 204, "Average", pace(n, W.kind, W.secs > 0 ? W.dist / W.secs : 0), pace_unit(W.kind));
        snprintf(n, sizeof n, "%d", (int)W.kcal);
        draw_line(f, a, 284, "Calories", n, "kcal");
    } else {
        draw_line(f, a, 156, "Average", bpm(n, hr_avg(&W)), "bpm");
        draw_line(f, a, 244, "Highest", bpm(n, W.hr_max), "bpm");
    }
}

#define READY_ICON_Y 112.0f
static void draw_ready(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    const kind_t *k = &KIND[W.kind];
    if (!finding()) fig_icon(f, k->icon, FIG_REF_C, READY_ICON_Y, FIG_ICON_SIZE_XL, th->vivid, a);
    fig_text_mid(&FIG_TYPE_TITLE_LARGE, k->name, f, FIG_REF_C, 180, th->onSurface, a);
    if (k->outdoor)
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, gps_off() ? "Location is off: no distance" : fix ? "GPS is ready" : finding() ? "Finding GPS" : "Waiting for GPS",
                     f, FIG_REF_C, 226, fix ? th->success : th->onSurfaceVariant, a);
    draw_hr(f, a, k->outdoor ? 286 : 250, false);
}

#define TURN 140.0f                                         // a page moves this far as it fades
static void live_draw(const fig_xf_t *f, float a)
{
    if (st == READY) { draw_ready(f, a); return; }
    for (int p = 0; p < 2; p++) {
        float off = p - pg.value, k = 1 - 2 * fabsf(off);   // one gone before the other comes: never two over each other
        if (k <= 0.01f) continue;
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, 0, off * TURN });
        (p ? draw_more : draw_main)(&g, a * (k > 1 ? 1 : k));
    }
    fig_scroll_indicator(f, a, pg.value < 0 ? 0 : pg.value > 1 ? 1 : pg.value, 0.5f);
}
static void live_moving(const fig_xf_t *f, float a) { if (finding()) fig_loading(f, a, FIG_REF_C, READY_ICON_Y, FIG_LOADING_M, false); }
static bool live_box(int b[4]) { return finding() && fig_loading_box(FIG_REF_C, READY_ICON_Y, FIG_LOADING_M, b); }

static const char *live_lead(void) { return st == PAUSED ? "Paused" : st == RUNNING ? KIND[W.kind].name : NULL; }
static const char *live_edge(int *icon, bool *tonal) { (void)icon; *tonal = st == RUNNING; return st == READY ? "Start" : st == RUNNING ? "Pause" : "Resume"; }
static void live_edge_tap(void)
{
    if (st == RUNNING) { pause(); fig_spring_to(&pg, (float)(page = 0)); }  // End is on the first page
    else run();
}

static bool end_hit(float x, float y)
{
    float dx = x - FIG_REF_C, dy = y - END_Y;
    return st == PAUSED && page == 0 && dx * dx + dy * dy < FIG_TARGET_MIN * FIG_TARGET_MIN / 4;
}
static void show(int i);
static void end_yes(void *ctx)
{
    (void)ctx;
    if (hist) {
        if (nhist == HIST) nhist--;
        memmove(hist + 1, hist, nhist * sizeof *hist);
        hist[0] = W; nhist++;
    }
    bool ok = hist && keep_hist(true);
    st = READY; version++;
    fig_nav_jump(&HOME);
    if (!ok) { fig_confirm_show(false, "Not saved", &WORKOUT_APP); return; }
    fig_alert_close();
    fig_sfx(FIG_SFX_SUCCESS);
    show(0);
}
static void live_press(float x, float y, bool down) { onEnd = down && end_hit(x, y); }
static void live_tap(float x, float y)
{
    if (!end_hit(x, y)) return;
    fig_sfx(FIG_SFX_CLICK);
    char t[16], text[48];
    snprintf(text, sizeof text, "%s goes to your history.", hms(t, W.secs));
    fig_alert_open(&(fig_alert_t){ .app = &WORKOUT_APP, .icon = FIG_ICON_STOP, .title = "End workout?", .text = text, .on_confirm = end_yes });
}
static bool live_drag(int phase, int axis, float dx, float dy, float v)
{
    (void)dx;
    if (phase == FIG_DRAG_BEGIN) { dragging = axis == 1 && active(); pgAtDown = pg.value; onEnd = false; return dragging; }
    if (!dragging) return false;
    float p = pgAtDown - dy / 260;
    pg.value = p < 0 ? p * 0.3f : p > 1 ? 1 + (p - 1) * 0.3f : p;
    if (phase == FIG_DRAG_END) {
        dragging = false;
        int to = v < -500 ? 1 : v > 500 ? 0 : pg.value > 0.5f;
        fig_spring_init(&pg, pg.value, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.001f);
        go_page(to);
    }
    return true;
}
static bool live_rotary(int n)
{
    int to = n > 0;
    if (!active() || to == page) return false;
    go_page(to);
    return true;
}
static const fig_screen_t LIVE = { .name = "workout live", .app = &WORKOUT_APP, .time = true, .lead = live_lead, .enter = live_enter,
                                   .step = live_step, .draw = live_draw, .draw_moving = live_moving, .moving_box = live_box,
                                   .edge_action = live_edge, .edge_tap = live_edge_tap, .press = live_press, .tap = live_tap,
                                   .drag = live_drag, .rotary = live_rotary };

// ===== the summary =====
#define SUM_W 340                                           // a line's width
#define SUM_H 60
static fig_list_t *sum;
static wk_t S;                                              // what it shows (a copy: deleted, it still slides away)
static int sAt;                                             // its place in the history
static struct { const char *label, *unit; char v[16]; } line[8];
static int nline;

static void add(const char *label, const char *u) { line[nline].label = label; line[nline].unit = u; nline++; }   // (after its .v is written)
static void sum_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L; (void)r; (void)pressed;
    const fig_theme_t *th = fig_theme();
    char b[32];
    if (i == 0) {
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, KIND[S.kind].name, f, w / 2, 26, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, when(b, S.start), f, w / 2, 66, th->onSurfaceVariant, a);
        return;
    }
    if (--i < nline) {
        const fig_text_style_t *sv = &FIG_TYPE_TITLE_LARGE, *sl = &FIG_TYPE_BODY_MEDIUM;
        float wu = line[i].unit[0] ? fig_text_width(sl, line[i].unit) + FIG_SPACE_XS : 0, base = h / 2 + fig_text_cap_height(sv) / 2;
        float ly = base - fig_text_cap_height(sl) / 2;
        fig_text_mid(sl, line[i].label, f, fig_text_width(sl, line[i].label) / 2, ly, th->onSurfaceVariant, a);
        fig_text_mid(sv, line[i].v, f, w - wu - fig_text_width(sv, line[i].v) / 2, h / 2, th->onSurface, a);
        if (wu > 0) fig_text_mid(sl, line[i].unit, f, w - fig_text_width(sl, line[i].unit) / 2, ly, th->onSurfaceVariant, a);
        return;
    }
    if ((i -= nline) == 0) { fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Heart rate zones", f, w / 2, h / 2 + 6, th->onSurface, a); return; }
    int z = ZONES - i;                                      // the hardest first
    float top = 1;
    for (int k = 0; k < ZONES; k++) top = fmaxf(top, S.zone[k]);
    float x0 = 36, full = w - x0 - 92, bw = fmaxf(FIG_STROKE_RING, full * S.zone[z] / top);
    snprintf(b, sizeof b, "%d", z + 1);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, 10, h / 2, th->onSurfaceVariant, a);
    fig_rrect(f, x0, (h - FIG_STROKE_RING) / 2, S.zone[z] > 0 ? bw : FIG_STROKE_RING, FIG_STROKE_RING, FIG_RADIUS_FULL(FIG_STROKE_RING),
              S.zone[z] > 0 ? zone_color(z) : th->surfaceContainerHigh, a);
    hms(b, S.zone[z]);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, w - fig_text_width(&FIG_TYPE_BODY_MEDIUM, b) / 2, h / 2, th->onSurfaceVariant, a);
}
static void sum_enter(void)
{
    if (!sum && !(sum = fig_list_alloc())) return;
    nline = 0;
    hms(line[nline].v, S.secs); add("Time", "");
    if (KIND[S.kind].outdoor) {
        dist(line[nline].v, S.dist); add("Distance", unit());
        pace(line[nline].v, S.kind, S.secs > 0 ? S.dist / S.secs : 0); add(pace_name(S.kind), pace_unit(S.kind));
    }
    snprintf(line[nline].v, sizeof line[0].v, "%d", (int)S.kcal); add("Calories", "kcal");
    bpm(line[nline].v, hr_avg(&S)); add("Heart rate", "bpm");
    bpm(line[nline].v, S.hr_max); add("Highest", "bpm");
    sum->n = 1 + nline + (S.hr_secs > 0 ? 1 + ZONES : 0);
    sum->draw = sum_item;
    for (int i = 0; i < sum->n; i++) {
        sum->w[i] = SUM_W; sum->r0[i] = 0;
        sum->h[i] = i == 0 ? FIG_LIST_HEADER_H : i <= nline ? SUM_H : i == nline + 1 ? 72 : 44;
    }
    fig_list_footer(sum, -1, "Delete", true);
    fig_list_reset(sum, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void show(int i) { S = hist[i]; sAt = i; fig_nav_push(&SUMMARY, FIG_ENTER_PUSH); }
static void delete_yes(void *ctx)
{
    (void)ctx;
    nhist--;
    memmove(hist + sAt, hist + sAt + 1, (nhist - sAt) * sizeof *hist);
    if (!keep_hist(false)) ESP_LOGW(TAG, "the history wasn't kept");
    version++;
    fig_alert_close();
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_back();
}
static void sum_step(float dt) { if (sum) fig_list_step(sum, dt); }
static void sum_draw(const fig_xf_t *f, float a) { if (sum) fig_list_draw(sum, f, a); }
static void sum_press(float x, float y, bool down) { if (sum) { fig_list_press(sum, x, y, down); if (sum->pressed >= 0) sum->pressed = -1; } }
static void sum_tap(float x, float y)
{
    if (!sum || fig_list_hit(sum, x, y) != FIG_LIST_FOOTER) return;
    char b[32], text[64];
    fig_sfx(FIG_SFX_CLICK);
    snprintf(text, sizeof text, "%s, %s", KIND[S.kind].name, when(b, S.start));
    fig_alert_open(&(fig_alert_t){ .app = &WORKOUT_APP, .icon = FIG_ICON_CLOSE, .title = "Delete workout?", .text = text, .on_confirm = delete_yes });
}
static bool sum_drag(int phase, int axis, float dx, float dy, float v) { (void)dx; (void)v; return sum && fig_list_drag(sum, phase, axis, dy); }
static const fig_screen_t SUMMARY = { .name = "workout summary", .app = &WORKOUT_APP, .enter = sum_enter, .step = sum_step,
                                      .draw = sum_draw, .press = sum_press, .tap = sum_tap, .drag = sum_drag };

// ===== home: the kinds (or the workout going on), then the history =====
static fig_list_t *home;
static int built = -1;
enum { R_HEAD, R_BACK, R_KIND, R_SUB, R_PAST };
static int row(int i, int *k)                               // what row i is, and which one of them
{
    int top = active() ? 1 : NKINDS;
    *k = i - 1;
    if (i == 0) return R_HEAD;
    if (i <= top) return active() ? R_BACK : R_KIND;
    *k = i - top - 2;
    return *k < 0 ? R_SUB : R_PAST;
}
static fig_button_t row_button(int kind, int k, char sub[48])
{
    char t[16], d[32];
    if (kind == R_KIND) return (fig_button_t){ .icon = KIND[k].icon, .label = KIND[k].name, .kind = FIG_BTN_TONAL };
    if (kind == R_BACK) {
        snprintf(sub, 48, "%s%s", st == PAUSED ? "Paused \u00B7 " : "", hms(t, W.secs));
        return (fig_button_t){ .icon = KIND[W.kind].icon, .label = KIND[W.kind].name, .sub = sub, .kind = FIG_BTN_FILLED };
    }
    const wk_t *w = &hist[k];
    if (KIND[w->kind].outdoor && w->dist >= 10) snprintf(sub, 48, "%s %s \u00B7 ", dist(t, w->dist), unit());
    else snprintf(sub, 48, "%s \u00B7 ", hms(t, w->secs));
    char *c = strchr(when(d, w->start), ',');
    if (c) *c = 0;                                          // the day alone
    strcat(sub, d);
    return (fig_button_t){ .icon = KIND[w->kind].icon, .label = KIND[w->kind].name, .sub = sub, .kind = FIG_BTN_CONTAINER };
}
static void home_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    int k, what = row(i, &k);
    char sub[48];
    if (what == R_HEAD) fig_list_header(f, a, "Workout", w / 2, FIG_SPACE_XL);
    else if (what == R_SUB) fig_list_subheader(f, a, "History", 28, FIG_SPACE_XL);
    else { fig_button_t b = row_button(what, k, sub); fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed); }
}
static void home_build(bool atEnd)
{
    if (!home && !(home = fig_list_alloc())) return;
    home->n = 1 + (active() ? 1 : NKINDS) + (nhist ? 1 + nhist : 0);
    home->draw = home_item;
    for (int i = 0; i < home->n; i++) {
        int k, what = row(i, &k);
        char sub[48];
        bool text = what == R_HEAD || what == R_SUB;
        fig_button_t b = text ? (fig_button_t){ 0 } : row_button(what, k, sub);
        home->w[i] = what == R_HEAD ? FIG_LIST_HEADER_W : FIG_ROW_W;
        home->r0[i] = text ? 0 : FIG_RADIUS_L;
        home->h[i] = what == R_HEAD ? FIG_LIST_HEADER_H : what == R_SUB ? 80 : (int16_t)fig_button_height(&b, FIG_ROW_W);
    }
    built = version;
    fig_list_reset(home, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, atEnd);
}
static void home_enter(void) { home_build(false); }
static void home_step(float dt)
{
    if (home && built != version) home_build(home->sl.at_bottom);       // (one deleted near the end: still there)
    if (home) fig_list_step(home, dt);
}
static void home_draw(const fig_xf_t *f, float a) { if (home && built == version) fig_list_draw(home, f, a); }
static void home_press(float x, float y, bool down)
{
    if (!home) return;
    int k;
    fig_list_press(home, x, y, down);
    if (home->pressed >= 0 && (row(home->pressed, &k) == R_HEAD || row(home->pressed, &k) == R_SUB)) home->pressed = -1;
}
static void home_tap(float x, float y)
{
    int k, i = home ? fig_list_hit(home, x, y) : -1;
    if (i < 0) return;
    int what = row(i, &k);
    if (what == R_HEAD || what == R_SUB) return;
    fig_sfx(FIG_SFX_CLICK);
    if (what == R_PAST) { show(k); return; }
    if (what == R_KIND) W.kind = (uint8_t)k;
    fig_nav_push(&LIVE, FIG_ENTER_PUSH);
}
static bool home_drag(int phase, int axis, float dx, float dy, float v) { (void)dx; (void)v; return home && fig_list_drag(home, phase, axis, dy); }

// ----- its blind: the last seven days, Settings -----
#define KG_LO 40
#define MAX_LO 150
#define STEP 5
static int kg_count(void) { return (150 - KG_LO) / STEP + 1; }
static int max_count(void) { return (220 - MAX_LO) / STEP + 1; }
static void value_item(int i, int v, int now, const char *u, fig_menu_item_t *o)
{
    static char b[(150 - KG_LO) / STEP + 1][10];            // (the blind keeps the pointers; one submenu at a time)
    snprintf(b[i], sizeof b[i], "%d %s", v, u);
    o->label = b[i]; o->checked = v == now;
}
static void kg_item(int i, fig_menu_item_t *o) { value_item(i, KG_LO + i * STEP, cfg.kg, "kg", o); }
static void max_item(int i, fig_menu_item_t *o) { value_item(i, MAX_LO + i * STEP, cfg.max, "bpm", o); }
static void kg_pick(int i) { save_int("wo.kg", cfg.kg = KG_LO + i * STEP); }
static void max_pick(int i) { save_int("wo.max", cfg.max = MAX_LO + i * STEP); }
static const fig_menu_t KG_M = { .app = &WORKOUT_APP, .title = "Weight", .count = kg_count, .item = kg_item, .pick = kg_pick };
static const fig_menu_t MAX_M = { .app = &WORKOUT_APP, .title = "Highest heart rate", .count = max_count, .item = max_item, .pick = max_pick };

static int set_count(void) { return 4; }
static void set_item(int i, fig_menu_item_t *o)
{
    static char b[2][16];
    switch (i) {
    case 0: snprintf(b[0], sizeof b[0], "%d kg", cfg.kg); o->label = "Weight"; o->sub = b[0]; o->kind = FIG_MENU_SUBMENU; o->submenu = &KG_M; break;
    case 1: snprintf(b[1], sizeof b[1], "%d bpm", cfg.max); o->label = "Highest heart rate"; o->sub = b[1]; o->kind = FIG_MENU_SUBMENU; o->submenu = &MAX_M; break;
    case 2: o->label = "Miles"; o->kind = FIG_MENU_SWITCH; o->on = cfg.miles; o->apart = true; break;
    default: o->label = cfg.miles ? "Buzz every mile" : "Buzz every km"; o->kind = FIG_MENU_SWITCH; o->on = cfg.buzz; break;
    }
}
static void set_pick(int i)
{
    if (i == 2) {
        save_int("wo.mi", cfg.miles = !cfg.miles);
        W.laps = (int)(W.dist / unit_m()); W.lap_at = W.secs; lapS = 0;     // laps count in the new unit from here
        version++;
    } else if (i == 3) save_int("wo.buzz", cfg.buzz = !cfg.buzz);
}
static const fig_menu_t SETTINGS_M = { .app = &WORKOUT_APP, .title = "Settings", .count = set_count, .item = set_item, .pick = set_pick };

static int week_count(void) { return 1; }
static void week_item(int i, fig_menu_item_t *o)
{
    (void)i;
    static char a[24], b[48];
    float s = 0, d = 0;
    int n = 0;
    for (int k = 0; k < nhist; k++) if (hist[k].start > time(NULL) - 7 * 86400) { n++; s += hist[k].secs; if (KIND[hist[k].kind].outdoor) d += hist[k].dist; }
    char t[16], m[16];
    snprintf(a, sizeof a, n == 0 ? "No workouts yet" : n == 1 ? "1 workout" : "%d workouts", n);
    if (d > 0) snprintf(b, sizeof b, "%s \u00B7 %s %s", hms(t, s), dist(m, d), unit());
    else hms(b, s);
    o->kind = FIG_MENU_INFO; o->icon = -1; o->label = a; o->sub = n ? b : NULL;
}
static const fig_menu_t WEEK_M = { .app = &WORKOUT_APP, .title = "Last 7 days", .count = week_count, .item = week_item, .settings_menu = &SETTINGS_M };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = -1, .label = "Last 7 days", .menu = &WEEK_M } } };
    return &b;
}
static const fig_screen_t HOME = { .name = "workout", .app = &WORKOUT_APP, .enter = home_enter, .step = home_step, .draw = home_draw,
                                   .press = home_press, .tap = home_tap, .drag = home_drag, .top_bar = bar };

// ===== the app =====
static void on_open(void)                                   // the workout going on, else the kinds
{
    if (fig_nav_has(&HOME) || fig_nav_has(&LIVE)) fig_nav_jump(NULL);
    fig_nav_push(active() ? &LIVE : &HOME, FIG_ENTER_PUSH);
}

/// The sums' self-check: walks a made-up track (no real position). An error in the log fails a scenario.
static void selftest(void)
{
    track_t k = { 0 };
    float v = 0, d = 0, e = 0;
    const double M = 1 / 111195.0;                          // a metre of latitude, degrees
    for (int i = 0; i <= 400; i++) d += track_step(&k, 50 + 2.5 * i * M, 14, (float)i, 9, &v);      // 1 km at 2.5 m/s
    bool ok = fabsf(d - 1000) < 6 && fabsf(v - 2.5f) < 0.1f;
    for (int i = 1; i <= 60; i++) e += track_step(&k, 50 + (1000 + i % 4) * M, 14, 400.0f + i, 9, &v);      // standing: jitter
    ok = ok && e == 0;
    e += track_step(&k, 50 + 1900 * M, 14, 461, 9, &v);     // one fix 900 m off, then back
    e += track_step(&k, 50 + 1002 * M, 14, 462, 9, &v);
    ok = ok && e == 0;
    for (int i = 0; i < 20; i++) e += track_step(&k, 50 + (3000 + 3 * i) * M, 14, 463.0f + i, 9, &v);       // moved there for good
    ok = ok && e > 30 && e < 60;
    k.have = false;
    track_step(&k, 60, 14, 0, 9, &v);
    e = track_step(&k, 60, 14 + 20 * M, 4, 9, &v);          // 20 m of latitude's degrees eastward: half at 60°
    ok = ok && fabsf(e - 10) < 0.2f;
    ok = ok && step_s(1, 1) == 1 && step_s(30, 1) == 30 && step_s(-3600, 1) == 1 && step_s(7200, 2) == 2;
    int was = cfg.max;
    cfg.max = 200;
    ok = ok && zone_of(80) == 0 && zone_of(119) == 0 && zone_of(120) == 1 && zone_of(160) == 3 && zone_of(180) == 4 && zone_of(230) == 4;
    cfg.max = was;
    if (ok) ESP_LOGI(TAG, "selftest ok"); else ESP_LOGE(TAG, "selftest failed");
}
// the console, for scenarios: workout selftest; workout restart (as after a restart: only the store is left);
// workout add SECONDS (the workout going on, that much longer)
static volatile int asked, addS;                            // (its task sets them; on_frame's runs them)
static void cmd(const char *a, const char *rest)
{
    char b[48], w[16] = "";
    int n = 0;
    snprintf(b, sizeof b, "%s %s", a ? a : "", rest ? rest : "");
    sscanf(b, "%15s %d", w, &n);
    addS = n;
    asked = !strcmp(w, "selftest") ? 1 : !strcmp(w, "restart") ? 2 : !strcmp(w, "add") ? 3 : 0;
}
static void frame(float dt)
{
    int q = asked;
    asked = 0;
    if (q == 1) selftest();
    if (q == 2) load();
    if (q == 3 && active()) { W.secs += addS; W.kcal += burn(W.kind, (float)addS); movedAt = trk.t = W.secs; }
    on_frame(dt);
}

static void on_start(void)
{
    hist = heap_caps_calloc(HIST, sizeof *hist, MALLOC_CAP_SPIRAM);
    cfg.kg = load_int("wo.kg", 70, KG_LO, 150);
    cfg.max = load_int("wo.max", 190, MAX_LO, 220);
    cfg.miles = load_int("wo.mi", 0, 0, 1);
    cfg.buzz = load_int("wo.buzz", 1, 0, 1);
    load();
    fig_console_add("workout", cmd);
}

extern const fig_app_icon_t WORKOUT_ICON;      // workout_icon.c (tools/gen-app-icons.py, design/round-shell/icons/workout.svg)
const fig_app_t WORKOUT_APP = {
    .id = "workout", .name = "Workout", .icon = FIG_ICON_EXERCISE, .icon_image = &WORKOUT_ICON, .seed = 0x8AD7A7,
    .needs = FIG_HW_HEART, .on_start = on_start, .on_frame = frame, .on_open = on_open, .complications = COMPS,
};
