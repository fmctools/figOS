// Dial: an installable watch face in the manner of the Pixel Watch's: upright numerals, a wide hour hand, a slim minute
// hand, the battery in a ring and the date. The two stand on the axis the hour hand is away from, so it never covers them.
// Build: tools/wasm/build.sh wasm-apps/dial/dial.c   Install: bin/figos install wasm-apps/dial/dial.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("dial", "Dial", "F3AE07", "timelapse");
FIG_ICON("dial.icon");

#define C 233.0f
#define R_NUM 188                         // the numerals' circle
#define R_COMP 94                         // the battery's and the date's middles, from the glass's
#define R_RING 42

static float sx(float turn, float r) { return C + r * sinf(turn * 6.2831853f); }
static float sy(float turn, float r) { return C - r * cosf(turn * 6.2831853f); }

/// A hand r long from the middle at `turn` (0…1 clockwise from 12).
static void hand(float turn, float r, float width, int color) { fig_line(C, C, sx(turn, r), sy(turn, r), width, color, 1); }

/// The same as an outline: few lit pixels for the always-on display.
static void hollow(float turn, float r, float width, int color)
{
    fig_line(sx(turn, 24), sy(turn, 24), sx(turn, r), sy(turn, r), width, color, 1);
    fig_line(sx(turn, 24), sy(turn, 24), sx(turn, r), sy(turn, r), width - 5, FIG_C_BACKGROUND, 1);
}

static void numerals(int color)
{
    for (int i = 1; i <= 12; i++) {
        char s[12];
        fig_text(FIG_T_TITLE_MEDIUM, s, fig_itoa(i, s), sx(i / 12.0f, R_NUM), sy(i / 12.0f, R_NUM), FIG_ALIGN_MIDDLE, color, 1);
    }
}

static void battery(float x, float y)
{
    int b = fig_battery();
    if (b < 0) return;
    int pc = b & 255, low = pc <= 15 && b < 256;
    // open at the top, where the icon sits: 300° from 1 o'clock round to 11 (0° at 3 o'clock)
    fig_arc(x, y, R_RING, 6, -60, 240, FIG_C_SURFACE_CONTAINER_HIGH, 1);
    if (pc) fig_arc(x, y, R_RING, 6, -60, -60 + 3.0f * pc, low ? FIG_C_ERROR : FIG_C_PRIMARY_DIM, 1);
    fig_icon(FIG_I_BOLT, x, y - R_RING, 28, low ? FIG_C_ERROR : FIG_C_PRIMARY_DIM, 1);
    char s[12];
    fig_text(FIG_T_LABEL_MEDIUM, s, fig_itoa(pc, s), x, y + 2, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}

static void date(float x, float y)
{
    int d = fig_date();
    if (!d) return;
    int yr = d / 10000, m = d / 100 % 100, day = d % 100;
    static const char off[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };       // Sakamoto's day of the week, 0: Sunday
    int yy = yr - (m < 3), wd = (yy + yy / 4 - yy / 100 + yy / 400 + off[m - 1] + day) % 7;
    char s[12];
    fig_text(FIG_T_LABEL_SMALL, &"SUNMONTUEWEDTHUFRISAT"[wd * 3], 3, x, y - 19, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY_DIM, 1);
    fig_text(FIG_T_TITLE_LARGE, s, fig_itoa(day, s), x, y + 13, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    int t = fig_clock();                  // seconds since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    float hour = (t % 43200) / 43200.0f;
    numerals(FIG_C_ON_SURFACE_VARIANT);
    if (fabsf(sinf(hour * 6.2831853f)) > 0.7071f) { date(C, C - R_COMP); battery(C, C + R_COMP); }
    else { date(C + R_COMP + 4, C); battery(C - R_COMP - 4, C); }

    float min = (t % 3600) / 3600.0f;
    hand(hour, 104, 30, FIG_C_PRIMARY_DIM);
    // a black edge parts the minute hand from the hour hand under it
    fig_line(sx(min, 28), sy(min, 28), sx(min, 160), sy(min, 160), 18, FIG_C_BACKGROUND, 1);
    hand(min, 160, 10, FIG_C_ON_SURFACE);
    hand((t % 60) / 60.0f, 168, 4, FIG_C_SEED);
    fig_fill_circle(C, C, 10, FIG_C_SEED, 1);
    fig_fill_circle(C, C, 4, FIG_C_BACKGROUND, 1);
}

/// The always-on display, once a minute: no seconds, no battery, the hands hollow.
FIG_EXPORT(face_aod) void face_aod(void)
{
    int t = fig_clock();
    if (t < 0) return;
    float hour = (t % 43200) / 43200.0f, min = (t % 3600) / 3600.0f;
    numerals(FIG_C_OUTLINE);
    if (fabsf(sinf(hour * 6.2831853f)) > 0.7071f) date(C, C - R_COMP);
    else date(C + R_COMP + 4, C);
    hollow(hour, 104, 28, FIG_C_PRIMARY_DIM);
    fig_line(sx(min, 24), sy(min, 24), sx(min, 160), sy(min, 160), 20, FIG_C_BACKGROUND, 1);
    hollow(min, 160, 12, FIG_C_ON_SURFACE);
    fig_arc(C, C, 8, 4, 0, 360, FIG_C_ON_SURFACE_VARIANT, 1);
}
