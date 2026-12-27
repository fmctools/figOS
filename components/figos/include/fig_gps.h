// The GPS (`fig_has(FIG_HW_GPS)`: the CMF Watch Pro 2 has one). Where the device is, from satellites; for a place
// chosen by the user (a weather city) use fig_place.h instead.
//
// Location is personal data: an app asks once (FIG_PERM_LOCATION, the system's dialog), never logs it and never sends
// it off the device without the user saying so. fig_gps_start asks by itself the first time.
//
//   enter:   fig_gps_start(&APP);                    // FIG_OK: on, or asking the user (it starts once allowed)
//   step:    fig_gps_t g; if (fig_gps_get(&APP, &g) && g.fix) … g.lat, g.lon …
//   on_lock / leaving: fig_gps_stop(&APP);            // the receiver costs battery
//
// The receiver is on while some app has it started and the screen is on (off: as the heart rate, only while that app has
// an ongoing activity). A first fix takes from seconds to minutes under open sky; a new one comes about once a second. Speed and course: from successive fixes.
// Scenarios and the board's console play it: `console watch gps LAT LON [ALT]`, `console watch gps nofix`, `… gps off`.
#pragma once
#include <stdbool.h>

struct fig_app;

typedef struct {
    bool fix;                            // a position; false: still looking (lat, lon 0)
    double lat, lon;                     // degrees, WGS 84
    float alt_m;                         // metres above sea level
    int sats;                            // satellites in use
    double t;                            // fig_now() of the fix
} fig_gps_t;

/// Starts it for app (one hold per app). FIG_OK: on, or the user is being asked (FIG_PERM_LOCATION).
/// FIG_ERR_DENIED: they said no. FIG_ERR_UNSUPPORTED: no GPS.
int fig_gps_start(const struct fig_app *app);
/// Lets it go; the receiver turns off with the last app that held it.
void fig_gps_stop(const struct fig_app *app);
/// The latest state for an app that started it; false while it's off or not allowed.
bool fig_gps_get(const struct fig_app *app, fig_gps_t *out);
