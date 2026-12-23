// California: an installable watch face in the manner of the Apple Watch's, after the watchmakers' California dial: Roman
// numerals round the top, turned with the dial, Arabic ones upright round the bottom, bars at 3, 6 and 9 and a triangle at 12. Two slots (the date and the
// battery until the user picks others) stand on the axis the hour hand is away from, so it never covers them.
// Build: tools/wasm/build.sh wasm-apps/california/california.c   Install: bin/figos install wasm-apps/california/california.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("california", "California", "D97757", "timelapse");
FIG_ICON("california.icon");

#define C 233.0f
#define TAU 6.2831853f
#define R_NUM 178                         // the numerals' circle
#define R_COMP 92                         // the slots' middles, from the glass's

// its palettes: the numerals with the slots, and the second hand
#define NPAL 6
static const int NUM[NPAL] = { FIG_RGB(0xF2E6C8), FIG_RGB(0xC2D4EA), FIG_RGB(0xC8DDBE), FIG_RGB(0xEBC9CF), FIG_RGB(0xD6CCEC), FIG_RGB(0xDADADA) };
static const int SECOND[NPAL] = { FIG_RGB(0xFF7A2F), FIG_RGB(0x5AA9FF), FIG_RGB(0x6BD06B), FIG_RGB(0xFF6B85), FIG_RGB(0x9E7BFF), FIG_RGB(0xFF4A3D) };

static float sx(float turn, float r) { return C + r * sinf(turn * TAU); }
static float sy(float turn, float r) { return C - r * cosf(turn * TAU); }

/// A line from r0 to r1 from the middle (r0 < 0: past it) at `turn` of the dial (0…1 clockwise from 12).
static void seg(float turn, float r0, float r1, float width, int color)
{
    fig_line(sx(turn, r0), sy(turn, r0), sx(turn, r1), sy(turn, r1), width, color, 1);
}

/// The dial: its numerals and marks in `num`, the minutes between them in `tick` (< 0: none).
static void dial(int num, int tick)
{
    static const char *const N[12] = { 0, "I", "II", 0, "4", "5", 0, "7", "8", 0, "X", "XI" };
    for (int i = 0; i < 60 && tick >= 0; i++) seg(i / 60.0f, i % 5 ? 223 : 218, 229, 3, i % 5 ? tick : num);
    for (int h = 1; h < 12; h++) {
        if (!N[h]) seg(h / 12.0f, 160, 196, 14, num);
        else if (h > 3 && h < 9) fig_text(FIG_T_DISPLAY_SMALL, N[h], 1, sx(h / 12.0f, R_NUM), sy(h / 12.0f, R_NUM), FIG_ALIGN_MIDDLE, num, 1);   // upright: they read
        else fig_text_arc(FIG_T_DISPLAY_SMALL, N[h], fig_strlen(N[h]), R_NUM, h * 30 - 90, num, 1);                   // turned with the dial
    }
    fig_wedge(C, C - 150, 54, 244, 296, num, 1);          // 12: a triangle, its point to the middle
}

/// A hand: a slim stem from the middle, then its blade.
static void hand(float turn, float r, float width, int color)
{
    seg(turn, 0, 36, 6, color);
    seg(turn, 36, r, width, color);
}
/// The same as an outline: few lit pixels for the always-on display.
static void hollow(float turn, float r, float width, int color)
{
    seg(turn, 36, r, width, color);
    seg(turn, 36, r, width - 6, FIG_C_BACKGROUND);
    seg(turn, 10, 36, 3, color);
}

static void date(float x, float y, int accent)
{
    int d = fig_date();
    if (!d) return;
    int yr = d / 10000, m = d / 100 % 100, day = d % 100;
    static const char off[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };       // Sakamoto's day of the week, 0: Sunday
    int yy = yr - (m < 3), wd = (yy + yy / 4 - yy / 100 + yy / 400 + off[m - 1] + day) % 7;
    char s[12];
    fig_text(FIG_T_LABEL_SMALL, &"SUNMONTUEWEDTHUFRISAT"[wd * 3], 3, x, y - 19, FIG_ALIGN_MIDDLE, accent, 1);
    fig_text(FIG_T_TITLE_LARGE, s, fig_itoa(day, s), x, y + 13, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    int t = fig_clock();                  // seconds since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    const int p = fig_face_palette(NUM, sizeof NUM);
    float hour = (t % 43200) / 43200.0f, min = (t % 3600) / 3600.0f;
    dial(NUM[p], FIG_C_OUTLINE);
    int upright = fabsf(sinf(hour * TAU)) > 0.7071f;
    fig_face_slot(0, upright ? C : C + R_COMP, upright ? C - R_COMP : C, 80, FIG_S("sys.date"), NUM[p], FIG_C_BACKGROUND, FIG_C_SURFACE_CONTAINER_HIGH);
    fig_face_slot(1, upright ? C : C - R_COMP, upright ? C + R_COMP : C, 80, FIG_S("sys.battery"), NUM[p], FIG_C_BACKGROUND, FIG_C_SURFACE_CONTAINER_HIGH);

    hand(hour, 108, 18, FIG_C_ON_SURFACE);
    seg(min, 26, 170, 22, FIG_C_BACKGROUND);              // a black edge parts the minute hand from what is under it
    hand(min, 168, 14, FIG_C_ON_SURFACE);
    seg((t % 60) / 60.0f, -40, 198, 3, SECOND[p]);
    fig_fill_circle(C, C, 9, SECOND[p], 1);
    fig_fill_circle(C, C, 3, FIG_C_BACKGROUND, 1);
}

/// The always-on display, once a minute: no seconds, no minutes' track, no battery, the hands hollow.
FIG_EXPORT(face_aod) void face_aod(void)
{
    int t = fig_clock();
    if (t < 0) return;
    int num = NUM[fig_face_palette(NUM, sizeof NUM)];
    num = FIG_RGB((num & 0xFEFEFE) >> 1);                 // (face_aod dims the roles, not FIG_RGB)
    float hour = (t % 43200) / 43200.0f, min = (t % 3600) / 3600.0f;
    dial(num, -1);
    if (fabsf(sinf(hour * TAU)) > 0.7071f) date(C, C - R_COMP, num);
    else date(C + R_COMP, C, num);
    hollow(hour, 108, 18, FIG_C_ON_SURFACE);
    seg(min, 30, 170, 22, FIG_C_BACKGROUND);
    hollow(min, 168, 14, FIG_C_ON_SURFACE);
    fig_arc(C, C, 8, 4, 0, 360, FIG_C_ON_SURFACE_VARIANT, 1);
}
