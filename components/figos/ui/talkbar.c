#include "fig_os.h"
#include "fig_talkbar.h"

#include <math.h>

#include "audio.h"
#include "gfx.h"
#include "text.h"

#define C 233.0f
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// the device's talk bar (Renderer.swift drawTalkBar, design points × 1.92): × at (46, 64), ✓ at (152, 64), the slide
// in units of 46 pt, armed at 0.75 of it
#define BAR_Y 123.6f
#define BAR_XC 131.2f
#define BAR_XV 334.8f
#define BAR_UNIT 88.3f
#define BAR_ARMED 0.75f

static void ready(fig_talkbar_t *b)
{
    if (b->ready) return;
    b->ready = true;
    fig_spring_init(&b->alpha, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.002f);
    fig_spring_init(&b->slide, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.001f);
}

void fig_talkbar_begin(fig_talkbar_t *b)
{
    ready(b);
    b->talking = true;
    fig_spring_to(&b->alpha, 1);
    fig_spring_snap(&b->slide, 0);
    b->armedWas = 0;
    b->grace = 0;
}

void fig_talkbar_grace(fig_talkbar_t *b, float p) { ready(b); b->grace = 1 + (p < 0 ? 0 : p > 1 ? 1 : p); fig_spring_to(&b->slide, 0); }
bool fig_talkbar_hit_send(const fig_talkbar_t *b, float x, float y) { return b->talking && hypotf(x - BAR_XV, y - BAR_Y) < 46; }

void fig_talkbar_end(fig_talkbar_t *b) { ready(b); b->talking = false; b->grace = 0; fig_spring_to(&b->alpha, 0); }

void fig_talkbar_step(fig_talkbar_t *b, float dt)
{
    ready(b);
    fig_spring_step(&b->slide, dt);
    fig_spring_step(&b->alpha, dt);
}

void fig_talkbar_slide(fig_talkbar_t *b, float dx)
{
    ready(b);
    float s = dx / BAR_UNIT;
    fig_spring_to(&b->slide, s < -1 ? -1 : s > 1 ? 1 : s);
}

bool fig_talkbar_cancel_armed(const fig_talkbar_t *b) { return b->ready && b->slide.target <= -BAR_ARMED; }
bool fig_talkbar_hit_cancel(const fig_talkbar_t *b, float x, float y) { return b->talking && hypotf(x - BAR_XC, y - BAR_Y) < 46; }
bool fig_talkbar_visible(const fig_talkbar_t *b) { return b->ready && (b->talking || b->alpha.value >= 0.01f); }

// the Wear kit's close and check (24-unit grid, 2-unit round strokes)
static void icon_close(float cx, float cy, float size, fig_color_t c, float a)
{
    float u = size / 24, d = 5.6f * u, w = 2 * u;
    fig_gfx_line(cx - d, cy - d, cx + d, cy + d, w, c, a);
    fig_gfx_line(cx + d, cy - d, cx - d, cy + d, w, c, a);
}

static void icon_check(float cx, float cy, float size, fig_color_t c, float a)
{
    float u = size / 24;
    float p[6] = { cx - 6.73f * u, cy + 0.29f * u, cx - 2.45f * u, cy + 4.575f * u, cx + 6.725f * u, cy - 4.61f * u };
    fig_gfx_polyline(p, 3, 2 * u, c, a);
}

void fig_talkbar_draw(fig_talkbar_t *b, const fig_xf_t *f, float a, const fig_theme_t *th, float voice, double t)
{
    ready(b);
    float al = a * clamp01(b->alpha.value);
    if (al <= 0.004f) return;
    const float k = f->k, s = b->slide.value;
    float cancelK = clamp01(-s / BAR_ARMED), sendK = clamp01(s / BAR_ARMED);
    int armed = s <= -BAR_ARMED ? -1 : s >= BAR_ARMED ? 1 : 0;
    if (armed != b->armedWas) { b->armedWas = armed; if (armed) fig_sfx(FIG_SFX_ARMED); }
    // ×: 64 px round (Wear's small icon button), 20 % larger on the way to cancelling, errorContainer once armed
    float kx = 1 + 0.2f * cancelK, ax = al * (1 - 0.5f * sendK);
    fig_gfx_fill_circle(FIG_X(f, BAR_XC), FIG_Y(f, BAR_Y), 32 * kx * k, armed < 0 ? th->errorContainer : th->surfaceContainerHigh, ax);
    icon_close(FIG_X(f, BAR_XC), FIG_Y(f, BAR_Y), 32 * kx * k, armed < 0 ? th->onErrorContainer : th->onSurface, ax);
    // ✓
    float kv = 1 + 0.2f * sendK, av = al * (1 - 0.5f * cancelK);
    fig_gfx_fill_circle(FIG_X(f, BAR_XV), FIG_Y(f, BAR_Y), 32 * kv * k, th->primary, av);
    icon_check(FIG_X(f, BAR_XV), FIG_Y(f, BAR_Y), 32 * kv * k, th->onPrimary, av);
    if (b->grace > 0) {                  // waiting to send: a ring fills round ✓ (the app says "Sending…" above)
        float p = b->grace - 1;
        fig_gfx_arc(FIG_X(f, BAR_XV), FIG_Y(f, BAR_Y), 40 * k, 5 * k, 0, 6.2831853f, th->surfaceContainerHigh, al);
        if (p > 0.01f) fig_gfx_arc(FIG_X(f, BAR_XV), FIG_Y(f, BAR_Y), 40 * k, 5 * k, -1.5707963f, -1.5707963f + 6.2831853f * p, th->primary, al);
        voice = 0;
    }
    // 11 bars between them (2.6 pt wide, 2.5 pt apart), their height from the voice
    const int n = 11;
    const float w = 2.6f * 1.92f, gap = 2.5f * 1.92f, x0 = C - (n * w + (n - 1) * gap) / 2;
    float vo = clamp01(voice);
    for (int i = 0; i < n; i++) {
        float c = 1 - fabsf(i - (n - 1) / 2.0f) / (n / 2.0f);
        float wob = 0.5f + 0.5f * (float)sin(t * (7.3 + i * 0.9) + i * 1.7);
        float hgt = (3 + (0.12f + 0.88f * vo) * (6 + 15 * c) * (0.55f + 0.45f * wob)) * 1.92f;
        float bx = x0 + i * (w + gap);
        fig_gfx_fill_rrect(FIG_X(f, bx), FIG_Y(f, BAR_Y - hgt / 2), w * k, hgt * k, w / 2 * k, th->onSurface, al * (1 - 0.35f * cancelK));
    }
}
