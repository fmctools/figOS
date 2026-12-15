// The place where the device is, for apps that need a location (weather, sun and moon times). The board has
// no GPS, so it's a setting: a city from a short built-in list, or any latitude and longitude set from the console
// (bin/figos-board set place.lat 37.77, place.lon -122.42, place.name "Home"). Apps read it and offer the list
// (Weather's menu does); a change bumps fig_place_version().
//
//   fig_place_t p; fig_place_get(&p);   // p.name, p.lat, p.lon
#pragma once
#include <stdbool.h>

typedef struct {
    char name[32];
    float lat, lon;                      // degrees, north and east positive
} fig_place_t;

/// The built-in cities.
int fig_place_count(void);
const fig_place_t *fig_place_at(int i);
/// The current place: the settings place.name / place.lat / place.lon, else the list's first city.
void fig_place_get(fig_place_t *out);
/// Which built-in city it is (−1: a place of its own, set by latitude and longitude).
int fig_place_index(void);
/// Sets it (kept in the settings) and bumps the version.
void fig_place_set(const fig_place_t *p);
/// Bumps on every change, from any app or the console.
int fig_place_version(void);
