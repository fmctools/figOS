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
#define CAP_X (C + (R_SEC + R_MIN) / 2 + 2)   // the seconds' capsule
// its palettes (a face's own: figos_app.h, FIG_RGB): the main colour, and the accent of the hour hand and the slots
#define NPAL 6
static const int MAIN[NPAL] = { FIG_RGB(0xCDFF8A), FIG_RGB(0x9FE8FF), FIG_RGB(0xFFD27A), FIG_RGB(0xFFB3D1), FIG_RGB(0xD2C2FF), FIG_RGB(0xE8E8E8) };
static const int ACCENT[NPAL] = { FIG_RGB(0xA58CFF), FIG_RGB(0xFF8A70), FIG_RGB(0x7FB8FF), FIG_RGB(0x7CE8C0), FIG_RGB(0xC8F06A), FIG_RGB(0xFF5A4F) };
#define WHITE FIG_RGB(0xFFFFFF)
#define GREY FIG_RGB(0x8C9088)
#define BLACK FIG_C_BACKGROUND

/// A colour at pc % of its light.
static int shade(int c, int pc) { return FIG_RGB((c >> 16 & 255) * pc / 100 << 16 | (c >> 8 & 255) * pc / 100 << 8 | (c & 255) * pc / 100); }

/// A point r from (x, y) at `deg` clockwise from 12.
static float px(float x, float deg, float r) { return x + r * sinf(deg * 0.017453293f); }
static float py(float y, float deg, float r) { return y - r * cosf(deg * 0.017453293f); }

/// The sines of every 3 degrees, worked out once: the rings have 150 marks a frame.
static float SN[120], CS[120];
FIG_EXPORT(start) void start(void) { for (int i = 0; i < 120; i++) { SN[i] = sinf(i * 0.05235988f); CS[i] = cosf(i * 0.05235988f); } }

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
        const float off = i % 5 == 1 ? 0.014f : i % 5 == 4 ? -0.014f : 0;  // a hair off the numerals beside them
        const float sn = SN[i * 2] + off * CS[i * 2], cs = CS[i * 2] - off * SN[i * 2];
        if (i % 5) fig_line(C + sn * (R_MIN - 5), C - cs * (R_MIN - 5), C + sn * (R_MIN + 5), C - cs * (R_MIN + 5), 5, tick, 1);
        else if (i) fig_text_arc(FIG_T_LABEL_SMALL, s, two(i, s), R_MIN, deg - 90, ink, 1);
    }
    float x = C, y = C - R_MIN;
    fig_line(x - 6, y - 5, x + 6, y - 5, 13, ink, 1); fig_line(x + 6, y - 5, x, y + 5, 13, ink, 1); fig_line(x, y + 5, x - 6, y - 5, 13, ink, 1);
    fig_fill_circle(x, y - 1, 7, BLACK, 1);
    fig_fill_circle(x, y - 1, 4, dot, 1);
}

/// The seconds: the ring turning all the time, second `ms` / 1000 of it at 3 o'clock, under the capsule.
static void seconds(int ms, int main_)
{
    char s[2];
    const int sec = ms / 1000, dot = shade(main_, 36);
    const float turn = ms * (0.10471976f / 1000), s0 = sinf(turn) * R_SEC, c0 = cosf(turn) * R_SEC;
    for (int v = 0; v < 60; v++) {
        float off = remainderf(ms / 1000.0f - v, 60);         // seconds past the capsule, clockwise
        if (fabsf(off) < 0.5f) continue;
        if (v % 2) fig_fill_circle(C + c0 * CS[v * 2] + s0 * SN[v * 2], C + s0 * CS[v * 2] - c0 * SN[v * 2], 2, dot, 1);
        else fig_text_arc(FIG_T_BODY_SMALL, s, two(v, s), R_SEC, off * 6, GREY, 1);
    }
    const float x = CAP_X;
    fig_fill_rrect(x - 28, C - 21, 56, 42, 21, shade(main_, 60), 1);
    fig_fill_rrect(x - 24, C - 17, 48, 34, 17, BLACK, 1);
    fig_text(FIG_T_LABEL_MEDIUM, s, two(sec, s), x, C, FIG_ALIGN_MIDDLE, main_, 1);
}

/// The hour's dial: a hollow hand, the hour written across from it.
static void hours(float x, float y, int t, int hand, int ink, int dim)
{
    float deg = (t % 43200) / 120.0f;
    for (int i = 0; i < 24; i++) {
        float d = i * 15, away = fabsf(remainderf(d - deg, 360));
        if (away < 20) continue;
        const float sn = SN[i * 5], cs = CS[i * 5];
        if (i % 2) fig_fill_circle(x + sn * 50, y - cs * 50, 2, dim, 1);
        else fig_line(x + sn * 46, y - cs * 46, x + sn * 54, y - cs * 54, 4, ink, 1);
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

static int pal;                           // the one picked, for face_moving
FIG_EXPORT(face_draw) void face_draw(void)
{
    const int t = fig_clock();            // since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    float min = (t % 3600 / 5) / 2.0f;    // the minute hand's degrees, a step in 5 s: between them only the ring is drawn
    const int p = fig_face_palette(MAIN, sizeof MAIN), lime = MAIN[p], violet = ACCENT[p];
    const int moss = shade(lime, 60), dim = shade(lime, 36), disc = shade(lime, 13);
    pal = p;
    fig_face_ring(R_SEC - 12, CAP_X - 29, C - 22, 58, 44);
    minutes(WHITE, moss, violet, 1);

    int five = fig_face_slot(2, 0, 0, 0, FIG_S("sys.date"), 0, 0, 0);
    float x[NP], y[NP];
    for (int i = 0; i < NP; i++) { x[i] = px(C, min + DEG[five][i], DIST[five][i]); y[i] = py(C, min + DEG[five][i], DIST[five][i]); }
    fig_face_slot(0, x[P_A], y[P_A], 84, FIG_S("heart.app"), violet, disc, dim);
    fig_face_slot(1, x[P_B], y[P_B], 84, FIG_S("sys.battery"), violet, disc, dim);
    if (five) fig_face_slot(2, x[P_THIRD], y[P_THIRD], 64, FIG_S("sys.date"), lime, disc, dim);
    hours(x[P_HOURS], y[P_HOURS], t, violet, lime, dim);
    fig_fill_rrect(x[P_TIME] - 54, y[P_TIME] - 28, 108, 56, 28, dim, 1);
    fig_fill_rrect(x[P_TIME] - 51, y[P_TIME] - 25, 102, 50, 25, BLACK, 1);
    fig_fill_rrect(x[P_TIME] - 48, y[P_TIME] - 22, 96, 44, 22, shade(lime, 25), 1);
    digital(x[P_TIME], y[P_TIME], t, WHITE);

    hollow(C, C, min, 32, 142, 21, 4, lime);
    fig_arc(C, C, 9, 4, 0, 360, moss, 1);
}

/// The ring, at every frame.
FIG_EXPORT(face_moving) void face_moving(void)
{
    const int ms = fig_clock_ms();
    if (ms >= 0) seconds(ms % 60000, MAIN[pal]);
}

/// The always-on display, once a minute: no seconds, no slots, dimmer.
FIG_EXPORT(face_aod) void face_aod(void)
{
    int t = fig_clock();
    if (t < 0) return;
    float min = (t % 3600) / 10.0f;
    const int p = fig_face_palette(MAIN, sizeof MAIN), ink = FIG_RGB(0x909090), lime = shade(MAIN[p], 60), dim = shade(MAIN[p], 28), violet = shade(ACCENT[p], 60);
    minutes(ink, dim, violet, 0);
    hours(px(C, min + DEG[0][P_HOURS], DIST[0][P_HOURS]), py(C, min + DEG[0][P_HOURS], DIST[0][P_HOURS]), t, violet, lime, dim);
    digital(px(C, min + DEG[0][P_TIME], DIST[0][P_TIME]), py(C, min + DEG[0][P_TIME], DIST[0][P_TIME]), t, ink);
    hollow(C, C, min, 32, 142, 21, 3, lime);
    fig_arc(C, C, 9, 3, 0, 360, dim, 1);
}
