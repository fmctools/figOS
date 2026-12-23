// Regulator: an installable watch face in the manner of one of the Pixel Watch's. One long hollow hand is the minutes; the
// hour has a small dial of its own; the seconds turn past a capsule at 3 o'clock. The small dial, the time and the three
// slots go round with the minute hand, so it never covers them.
// Build: tools/wasm/build.sh wasm-apps/regulator/regulator.c   Install: bin/figos install wasm-apps/regulator/regulator.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("regulator", "Regulator", "FACD35", "timelapse");
FIG_ICON("regulator.icon");

#define C 233.0f
#define R_SEC 212                         // the seconds' ring, the minutes' inside it
#define R_MIN 182
// its palette (a face's own: figos_app.h, FIG_RGB)
#define LIME FIG_RGB(0xCDFF8A)
#define MOSS FIG_RGB(0x7E9A58)            // ticks, rings
#define MOSS_DIM FIG_RGB(0x4A5A36)
#define DISC FIG_RGB(0x1A2114)
#define PILL FIG_RGB(0x34422C)
#define VIOLET FIG_RGB(0xA58CFF)
#define WHITE FIG_RGB(0xFFFFFF)
#define GREY FIG_RGB(0x8C9088)
#define BLACK FIG_C_BACKGROUND

/// A point r from (x, y) at `deg` clockwise from 12.
static float px(float x, float deg, float r) { return x + r * sinf(deg * 0.017453293f); }
static float py(float y, float deg, float r) { return y - r * cosf(deg * 0.017453293f); }

/// A hollow capsule from r0 to r1 (its ends' middles) out of (x, y).
static void hollow(float x, float y, float deg, float r0, float r1, float width, float wall, int color)
{
    float x0 = px(x, deg, r0), y0 = py(y, deg, r0), x1 = px(x, deg, r1), y1 = py(y, deg, r1);
    fig_line(x0, y0, x1, y1, width, color, 1);
    fig_line(x0, y0, x1, y1, width - 2 * wall, BLACK, 1);
}

static int two(int v, char *s) { s[0] = (char)('0' + v / 10); s[1] = (char)('0' + v % 10); return 2; }

/// The minutes' ring: 05 … 55, a mark at 12; 15 is the seconds' capsule's place while it shows.
static void minutes(int ink, int tick, int dot, int capsule)
{
    char s[2];
    for (int i = 0; i < 60; i++) {
        float deg = i * 6;
        if (capsule && i > 12 && i < 18) continue;
        float d = deg + (i % 5 == 1 ? 0.8f : i % 5 == 4 ? -0.8f : 0);     // a hair off the numerals beside them
        if (i % 5) fig_line(px(C, d, R_MIN - 5), py(C, d, R_MIN - 5), px(C, d, R_MIN + 5), py(C, d, R_MIN + 5), 5, tick, 1);
        else if (i) fig_text_arc(FIG_T_LABEL_SMALL, s, two(i, s), R_MIN, deg - 90, ink, 1);
    }
    float x = C, y = C - R_MIN;
    fig_line(x - 6, y - 5, x + 6, y - 5, 13, ink, 1); fig_line(x + 6, y - 5, x, y + 5, 13, ink, 1); fig_line(x, y + 5, x - 6, y - 5, 13, ink, 1);
    fig_fill_circle(x, y - 1, 7, BLACK, 1);
    fig_fill_circle(x, y - 1, 4, dot, 1);
}

/// The seconds: the ring turned so that `sec` is at 3 o'clock, in the capsule.
static void seconds(int sec)
{
    char s[2];
    for (int v = 0; v < 60; v++) {
        int off = ((sec - v) % 60 + 60) % 60;                 // seconds past the capsule, clockwise
        if (off < 3 || off > 57) continue;
        if (v % 2) { float d = 90 + off * 6; fig_fill_circle(px(C, d, R_SEC), py(C, d, R_SEC), 2, MOSS_DIM, 1); }
        else fig_text_arc(FIG_T_BODY_SMALL, s, two(v, s), R_SEC, (float)(off * 6), GREY, 1);
    }
    float x = C + (R_SEC + R_MIN) / 2 + 2;
    fig_fill_rrect(x - 28, C - 21, 56, 42, 21, MOSS, 1);
    fig_fill_rrect(x - 24, C - 17, 48, 34, 17, BLACK, 1);
    fig_text(FIG_T_LABEL_MEDIUM, s, two(sec, s), x, C, FIG_ALIGN_MIDDLE, LIME, 1);
}

/// The hour's dial: a hollow hand, the hour written across from it.
static void hours(float x, float y, int t, int hand, int ink, int dim)
{
    float deg = (t % 43200) / 120.0f;
    for (int i = 0; i < 24; i++) {
        float d = i * 15, away = fabsf(remainderf(d - deg, 360));
        if (away < 20) continue;
        if (i % 2) fig_fill_circle(px(x, d, 50), py(y, d, 50), 2, dim, 1);
        else fig_line(px(x, d, 46), py(y, d, 46), px(x, d, 54), py(y, d, 54), 4, ink, 1);
    }
    fig_fill_circle(x, y, 4, dim, 1);
    hollow(x, y, deg, 26, 47, 17, 4, hand);
    int h = t / 3600;
    if (!fig_clock_24h()) h = (h + 11) % 12 + 1;
    char s[12];
    fig_text(FIG_T_LABEL_MEDIUM, s, fig_itoa(h, s), px(x, deg + 180, 24), py(y, deg + 180, 24), FIG_ALIGN_MIDDLE, ink, 1);
}

static void digital(float x, float y, int t, int ink)
{
    char s[16];
    int h = t / 3600;
    if (!fig_clock_24h()) h = (h + 11) % 12 + 1;
    int n = fig_itoa(h, s);
    s[n++] = ':'; n += two(t / 60 % 60, s + n);
    fig_text(FIG_T_LABEL_MEDIUM, s, n, x, y, FIG_ALIGN_MIDDLE, ink, 1);
}

// where each stands: degrees clockwise from the minute hand, and how far from the middle; with the third slot and without
enum { P_A, P_THIRD, P_HOURS, P_TIME, P_B, NP };
static const float DEG[2][NP] = { { 62, 0, 151, 231, 300 }, { 62, 112, 166, 233, 297 } };
static const float DIST[2][NP] = { { 98, 0, 88, 94, 98 }, { 104, 112, 100, 102, 104 } };

FIG_EXPORT(face_draw) void face_draw(void)
{
    int t = fig_clock();                  // seconds since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    float min = (t % 3600) / 10.0f;       // the minute hand's degrees
    seconds(t % 60);
    minutes(WHITE, MOSS, VIOLET, 1);

    int five = fig_face_slot(2, 0, 0, 0, FIG_S("sys.date"), 0, 0, 0);
    float x[NP], y[NP];
    for (int i = 0; i < NP; i++) { x[i] = px(C, min + DEG[five][i], DIST[five][i]); y[i] = py(C, min + DEG[five][i], DIST[five][i]); }
    fig_face_slot(0, x[P_A], y[P_A], 84, FIG_S("heart.app"), VIOLET, DISC, MOSS_DIM);
    fig_face_slot(1, x[P_B], y[P_B], 84, FIG_S("sys.battery"), VIOLET, DISC, MOSS_DIM);
    if (five) fig_face_slot(2, x[P_THIRD], y[P_THIRD], 64, FIG_S("sys.date"), LIME, DISC, MOSS_DIM);
    hours(x[P_HOURS], y[P_HOURS], t, VIOLET, LIME, MOSS_DIM);
    fig_fill_rrect(x[P_TIME] - 54, y[P_TIME] - 28, 108, 56, 28, MOSS_DIM, 1);
    fig_fill_rrect(x[P_TIME] - 51, y[P_TIME] - 25, 102, 50, 25, BLACK, 1);
    fig_fill_rrect(x[P_TIME] - 48, y[P_TIME] - 22, 96, 44, 22, PILL, 1);
    digital(x[P_TIME], y[P_TIME], t, WHITE);

    hollow(C, C, min, 32, 142, 21, 4, LIME);
    fig_arc(C, C, 9, 4, 0, 360, MOSS, 1);
}

/// The always-on display, once a minute: no seconds, no slots, dimmer.
FIG_EXPORT(face_aod) void face_aod(void)
{
    int t = fig_clock();
    if (t < 0) return;
    float min = (t % 3600) / 10.0f;
    const int ink = FIG_RGB(0x8E948A), lime = FIG_RGB(0x7B9A53), dim = FIG_RGB(0x39452B);
    minutes(ink, dim, FIG_RGB(0x635494), 0);
    hours(px(C, min + DEG[0][P_HOURS], DIST[0][P_HOURS]), py(C, min + DEG[0][P_HOURS], DIST[0][P_HOURS]), t, FIG_RGB(0x635494), lime, dim);
    digital(px(C, min + DEG[0][P_TIME], DIST[0][P_TIME]), py(C, min + DEG[0][P_TIME], DIST[0][P_TIME]), t, ink);
    hollow(C, C, min, 32, 142, 21, 3, lime);
    fig_arc(C, C, 9, 3, 0, 360, dim, 1);
}
