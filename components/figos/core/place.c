// The place (place.h): three settings, read once and cached until fig_place_set changes them.
#include "fig_os.h"
#include "fig_place.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "settings.h"

static const fig_place_t CITIES[] = {
    { "San Francisco", 37.7749f, -122.4194f },
    { "Los Angeles", 34.0522f, -118.2437f },
    { "New York", 40.7128f, -74.0060f },
    { "Mexico City", 19.4326f, -99.1332f },
    { "São Paulo", -23.5505f, -46.6333f },
    { "Rio de Janeiro", -22.9068f, -43.1729f },
    { "Lisbon", 38.7223f, -9.1393f },
    { "London", 51.5074f, -0.1278f },
    { "Berlin", 52.5200f, 13.4050f },
    { "Tokyo", 35.6762f, 139.6503f },
    { "Sydney", -33.8688f, 151.2093f },
};
#define NC (int)(sizeof CITIES / sizeof CITIES[0])

static fig_place_t cur;
static bool loaded;
static int version = 1;

int fig_place_count(void) { return NC; }
const fig_place_t *fig_place_at(int i) { return i >= 0 && i < NC ? &CITIES[i] : NULL; }

static void load(void)
{
    char la[24], lo[24], nm[32] = "";
    cur = CITIES[0];
    if (settings_get("place.lat", la, sizeof la) && settings_get("place.lon", lo, sizeof lo)) {
        cur.lat = (float)atof(la); cur.lon = (float)atof(lo);
        snprintf(cur.name, sizeof cur.name, "%s", settings_get("place.name", nm, sizeof nm) && nm[0] ? nm : "Custom");
    }
    loaded = true;
}

void fig_place_get(fig_place_t *out)
{
    if (!loaded) load();
    *out = cur;
}

int fig_place_index(void)
{
    if (!loaded) load();
    for (int i = 0; i < NC; i++)
        if (!strcmp(CITIES[i].name, cur.name) && CITIES[i].lat == cur.lat && CITIES[i].lon == cur.lon) return i;
    return -1;
}

void fig_place_set(const fig_place_t *p)
{
    char b[24];
    snprintf(b, sizeof b, "%.4f", p->lat); settings_set("place.lat", b);
    snprintf(b, sizeof b, "%.4f", p->lon); settings_set("place.lon", b);
    settings_set("place.name", p->name);
    cur = *p; loaded = true;
    version++;
}

int fig_place_version(void)
{
    // a change from the console (set place.lat …) is seen within a second: compare the settings now and then
    static double at; extern double fig_now(void);
    if (loaded && fig_now() - at > 1) {
        at = fig_now();
        fig_place_t before = cur;
        load();
        if (before.lat != cur.lat || before.lon != cur.lon || strcmp(before.name, cur.name)) version++;
    }
    return version;
}
