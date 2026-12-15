// The benchmark's app (design/os/installable-apps.md, "The benchmark"): a small screen that draws through host calls
// as a real app does: a dial of 60 ticks, a progress arc, a numeral, 6 rows (a pill and a label each), an icon, a spring
// stepped each frame. ~80 host calls a frame. Built to wasm32 (wasi-sdk) and natively (FIG_APP_NATIVE) to compare.
// kernel(n): pure computation (no host calls), the interpreter's speed alone.
#include "../figos_app.h"

FIG_APP("bench", "Bench", "D97757", "timer");

static float pos, vel, target = 1.0f;
static int frames;

static float sinp(float x)            // a parabola sine (no libm), x in radians
{
    const float PI = 3.14159265f;
    while (x > PI) x -= 2 * PI;
    while (x < -PI) x += 2 * PI;
    float y = 1.27323954f * x - 0.405284735f * x * (x < 0 ? -x : x);
    return 0.225f * (y * (y < 0 ? -y : y) - y) + y;
}

FIG_EXPORT(step) void step(float dt)
{
    float f = -200.0f * (pos - target) - 20.0f * vel;   // a spring
    vel += f * dt; pos += vel * dt;
    if (++frames % 90 == 0) target = target > 0.5f ? 0.0f : 1.0f;
}

FIG_EXPORT(draw) void draw(void)
{
    for (int i = 0; i < 60; i++) {
        float a = i * 0.10471976f, s = sinp(a), c = sinp(a + 1.5707963f);
        float r0 = i % 5 ? 206.0f : 196.0f;
        fig_line(233 + c * r0, 233 + s * r0, 233 + c * 220, 233 + s * 220, i % 5 ? 2.0f : 4.0f, i % 5 ? FIG_C_OUTLINE_VARIANT : FIG_C_ON_SURFACE, 1.0f);
    }
    fig_arc(233, 233, 180, 12, -90, -90 + 360 * pos, FIG_C_PRIMARY, 1.0f);
    char b[16];
    int n = fig_itoa((int)(pos * 100), b);
    fig_text(FIG_T_NUMERAL_LARGE, b, n, 233, 120, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1.0f);
    static const char *const labels[6] = { "Focus", "Break", "Long break", "Rounds", "Sound", "Settings" };
    for (int i = 0; i < 6; i++) {
        float y = 200 + i * 30;
        fig_fill_rrect(120, y, 226, 26, 13, i == frames / 30 % 6 ? FIG_C_PRIMARY_CONTAINER : FIG_C_SURFACE_CONTAINER, 1.0f);
        fig_text(FIG_T_LABEL_MEDIUM, labels[i], fig_strlen(labels[i]), 140, y + 4, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1.0f);
    }
    fig_icon(FIG_I_TIMER, 233, 400, 40, FIG_C_PRIMARY, 1.0f);
}

FIG_EXPORT(kernel) int kernel(int n)
{
    unsigned h = 2166136261u;          // a hash and a small sort: integer work, branches, memory
    int v[32];
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < 32; i++) { h = (h ^ (unsigned)(i + k)) * 16777619u; v[i] = (int)(h >> 8) & 1023; }
        for (int i = 1; i < 32; i++) { int x = v[i], j = i - 1; while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
        h += (unsigned)v[k & 31];
    }
    return (int)h;
}
