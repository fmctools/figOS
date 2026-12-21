// Heart rate and the day's health records, from a watch's own system (the CMF Watch Pro 2's: its stock firmware
// measures and keeps them). `fig_has(FIG_HW_HEART)` says there's a heart-rate sensor, `fig_has(FIG_HW_HEALTH)` that
// the system keeps the records; a board without them answers FIG_ERR_UNSUPPORTED.
//
// Personal data: an app asks once (FIG_PERM_HEALTH, the system's dialog), never logs it and never sends it off the
// device without the user saying so. fig_hr_start and fig_health_today ask by themselves the first time.
//
//   enter:   fig_hr_start(&APP);                     // FIG_OK: measuring, or asking the user (it starts once allowed)
//   step:    fig_hr_t h; if (fig_hr_get(&APP, &h) && h.bpm) … h.bpm …
//   on_lock / leaving: fig_hr_stop(&APP);             // the sensor's LED costs battery: stop it when unseen
//
// The sensor measures while some app has it started and the screen is on (as the IMU: with the screen off it pauses).
// A reading comes about once a second; bpm 0 means none yet (it takes a few seconds) or the watch is off the wrist.
// Scenarios and the board's console play it: `console watch hr 72`, `console watch hr off-wrist`, `console watch hr off`.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

struct fig_app;

typedef struct {
    int bpm;                             // beats a minute; 0: no reading yet, or off the wrist
    bool worn;                           // on the wrist
    double t;                            // fig_now() of the reading
} fig_hr_t;

/// Starts the heart-rate sensor for app (one hold per app; again does nothing). FIG_OK: measuring, or the user is
/// being asked (FIG_PERM_HEALTH; it starts once they allow it). FIG_ERR_DENIED: they said no (Settings › Apps changes
/// it). FIG_ERR_UNSUPPORTED: no sensor.
int fig_hr_start(const struct fig_app *app);
/// Lets it go; the sensor turns off with the last app that held it.
void fig_hr_stop(const struct fig_app *app);
/// The latest reading for an app that started it; false before the first (or when it isn't allowed).
bool fig_hr_get(const struct fig_app *app, fig_hr_t *out);

#define FIG_HEALTH_HOURS 24
/// Today, from midnight, as the system keeps it; each hour i is i:00…i:59 local time. 0 in an hour: no record.
typedef struct {
    int kcal, kcal_goal;                 // active calories burned today and the daily goal (-1: unknown)
    int hr_min, hr_max;                  // today's heart rate range, bpm (0: none)
    uint8_t hr_lo[FIG_HEALTH_HOURS], hr_hi[FIG_HEALTH_HOURS];         // each hour's lowest and highest bpm
    uint8_t spo2_lo[FIG_HEALTH_HOURS], spo2_hi[FIG_HEALTH_HOURS];     // blood oxygen, %
    uint8_t stress_lo[FIG_HEALTH_HOURS], stress_hi[FIG_HEALTH_HOURS]; // stress, 1…100
    int steps, steps_goal, dist_m;       // steps today, the daily goal, metres walked (-1: unknown)
    uint16_t steps_h[FIG_HEALTH_HOURS], kcal_h[FIG_HEALTH_HOURS];     // each hour's steps and active calories
} fig_health_day_t;

#define FIG_SLEEP_STAGES 50
/// The last night's sleep: from start to end (UTC), as stages in order. A stage's `kind` is the system's own, 0…3,
/// one row each as its sleep chart draws them (top to bottom); which is awake, REM, light and deep isn't known yet
/// (cmf-watch-sdk docs/recon.md, "Watch 3 Pro faces"), so don't name them.
typedef struct {
    bool valid;                          // false: no sleep recorded
    time_t start, end;
    int n;
    struct { uint8_t kind; uint32_t seconds; } stage[FIG_SLEEP_STAGES];
} fig_sleep_t;

/// Today's records. FIG_OK; FIG_ERR_DENIED (not allowed: asked the first time, call again after the answer);
/// FIG_ERR_UNSUPPORTED (the system keeps none). Cheap to call: read again at most every few seconds.
int fig_health_today(const struct fig_app *app, fig_health_day_t *out);
/// The last night's sleep; the same answers.
int fig_health_sleep(const struct fig_app *app, fig_sleep_t *out);
