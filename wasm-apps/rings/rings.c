// Rings: an installable watch face in the manner of the Apple Watch's Activity Analog: the day's three rings (calories,
// exercise, stand, as figOS's Activity app has them) under an analog clock. Inside the rings two slots (the date and the
// steps until the user picks others) stand on the axis the hour hand is away from, so it never covers them. It reads the
// day's records (health_today, with the activity fields), so the first time it shows the OS asks for health data.
// Build: tools/wasm/build.sh wasm-apps/rings/rings.c   Install: bin/figos install wasm-apps/rings/rings.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("rings", "Rings", "F3AE07", "timelapse");
FIG_ICON("rings.icon");

#define C 233.0f
#define TAU 6.2831853f
#define R_SLOT 68                         // the slots' middles, from the glass's
#define D_SLOT 92

// the rings: fig_theme_t's ringMove, ringExercise and ringStand, the same in every scheme, and each one's track
#define NRINGS 3
#define RING_R(i) (193 - 28 * (i))
#define RING_W 24
static const int RING[NRINGS] = { FIG_RGB(0xFF1254), FIG_RGB(0x92E82A), FIG_RGB(0x1EEAEF) };
static const int TRACK[NRINGS] = { FIG_RGB(0x380412), FIG_RGB(0x203309), FIG_RGB(0x073335) };

static int day[FIG_HEALTH_INTS];
static float part[NRINGS];                // of each goal, 0…1
static int have;                          // the records were read once: health data is allowed
static int refused = -1;                  // the ten seconds of the day it was last refused in

/// Today's rings. ask: the OS may bring its question (the face on the glass); the always-on display reads only once
/// that was answered.
static void read_day(int ask)
{
    int m = fig_clock() / 10;
    if (!ask && !have) return;
    // ponytail: refused and being asked read the same here, so it tries every ten seconds: the rings fill that soon
    // after the answer, and a question swiped away comes back that soon (its × is the lasting no)
    if (m == refused) return;
    if (fig_health_today(day, sizeof day) != FIG_OK) { refused = m; part[0] = part[1] = part[2] = 0; return; }
    have = 1; refused = -1;
    const int v[NRINGS] = { day[FIG_H_KCAL], day[FIG_H_ACTIVE_MIN], day[FIG_H_STAND] };
    const int goal[NRINGS] = { day[FIG_H_GOAL], day[FIG_H_ACTIVE_GOAL], day[FIG_H_STAND_GOAL] };
    for (int i = 0; i < NRINGS; i++) part[i] = v[i] <= 0 || goal[i] <= 0 ? 0 : v[i] >= goal[i] ? 1 : (float)v[i] / (float)goal[i];
}

static float sx(float turn, float r) { return C + r * sinf(turn * TAU); }
static float sy(float turn, float r) { return C - r * cosf(turn * TAU); }
/// A line from r0 to r1 from the middle (r0 < 0: past it) at `turn` of the dial (0…1 clockwise from 12).
static void seg(float turn, float r0, float r1, float width, int color)
{
    fig_line(sx(turn, r0), sy(turn, r0), sx(turn, r1), sy(turn, r1), width, color, 1);
}
/// A hand: a slim stem from the middle, then its blade, on a black edge that parts it from the rings.
static void hand(float turn, float r, float width)
{
    seg(turn, 24, r + 2, width + 8, FIG_C_BACKGROUND);
    seg(turn, 0, 32, 8, FIG_C_ON_SURFACE);
    seg(turn, 32, r, width, FIG_C_ON_SURFACE);
}
/// The same as an outline: few lit pixels for the always-on display.
static void hollow(float turn, float r, float width)
{
    seg(turn, 24, r + 2, width + 8, FIG_C_BACKGROUND);
    seg(turn, 32, r, width, FIG_C_ON_SURFACE);
    seg(turn, 32, r, width - 6, FIG_C_BACKGROUND);
    seg(turn, 8, 32, 2, FIG_C_ON_SURFACE);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    int t = fig_clock();                  // seconds since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    read_day(1);
    float hour = (t % 43200) / 43200.0f, min = (t % 3600) / 3600.0f;
    for (int i = 0; i < NRINGS; i++) {
        if (part[i] < 1) fig_arc(C, C, RING_R(i), RING_W, 0, 360, TRACK[i], 1);
        if (part[i] > 0) fig_arc(C, C, RING_R(i), RING_W, -90, -90 + 360 * part[i], RING[i], 1);
    }
    for (int i = 0; i < 12; i++) seg(i / 12.0f, 213, 225, 4, i % 3 ? FIG_C_OUTLINE : FIG_C_ON_SURFACE);
    int upright = fabsf(sinf(hour * TAU)) > 0.7071f;
    fig_face_slot(0, upright ? C : C + R_SLOT, upright ? C - R_SLOT : C, D_SLOT, FIG_S("sys.date"), FIG_C_PRIMARY, FIG_C_BACKGROUND, FIG_C_SURFACE_CONTAINER_HIGH);
    fig_face_slot(1, upright ? C : C - R_SLOT, upright ? C + R_SLOT : C, D_SLOT, FIG_S("activity.steps"), FIG_C_PRIMARY, FIG_C_BACKGROUND, FIG_C_SURFACE_CONTAINER_HIGH);
    hand(hour, 98, 16);
    hand(min, 178, 12);
    seg((t % 60) / 60.0f, -48, 209, 4, FIG_C_PRIMARY);
    fig_fill_circle(C, C, 8, FIG_C_PRIMARY, 1);
    fig_fill_circle(C, C, 4, FIG_C_BACKGROUND, 1);
}

/// The always-on display, once a minute: what is filled of each ring as a thin arc, the hands hollow; no seconds, no slots.
FIG_EXPORT(face_aod) void face_aod(void)
{
    int t = fig_clock();
    if (t < 0) return;
    read_day(0);
    float hour = (t % 43200) / 43200.0f, min = (t % 3600) / 3600.0f;
    for (int i = 0; i < NRINGS; i++)                      // (face_aod dims the roles, not FIG_RGB: the rings at half)
        if (part[i] > 0) fig_arc(C, C, RING_R(i), 4, -90, -90 + 360 * part[i], FIG_RGB((RING[i] & 0xFEFEFE) >> 1), 1);
    for (int i = 0; i < 12; i += 3) seg(i / 12.0f, 213, 225, 4, FIG_C_OUTLINE);
    hollow(hour, 98, 16);
    hollow(min, 178, 12);
}
