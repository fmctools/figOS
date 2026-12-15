// The loading indicator (fig_loading.h): Material 3 Expressive's LoadingIndicator. Its seven shapes are written here as
// radius functions round the centre, sampled at the same angles, so a morph is a blend of two radius lists and the
// shape stays one convex-enough outline at every step. Each shape holds briefly, then morphs into the next on a spring
// that overshoots a little, turning a quarter more as it goes, while the whole indicator turns slowly.
#include <math.h>

#include "esp_heap_caps.h"

#include "fig_loading.h"
#include "fig_nav.h"
#include "fig_theme.h"
#include "fig_widgets.h"

double fig_now(void);

#define N 72                          // points round the outline
#define SHAPES 7
#define STEP_S 0.65f                  // a shape's turn: its hold and its morph into the next
#define MORPH_S 0.50f                 // the morph's part of it
#define TURN_S 4.0f                   // the slow turn of the whole indicator, s a revolution
#define ACTIVE 0.79f                  // the shape's size in its box (Wear: 38 of 48 dp)
#define CONTAINED 0.62f               // inside the container's disc

static float (*R)[N];                 // [SHAPES][N], 2 KB: in PSRAM, made at first use (internal RAM is the board's scarcest)

static float peaks(float t, float n, float lo, float sharp) { float c = 0.5f + 0.5f * cosf(n * t); return lo + (1 - lo) * powf(c, sharp); }
static float ellipse(float t, float b) { float c = cosf(t), s = sinf(t) / b; return 1 / sqrtf(c * c + s * s); }
static float superellipse(float t, float b, float p) { return powf(powf(fabsf(cosf(t)), p) + powf(fabsf(sinf(t) / b), p), -1 / p); }
static float polygon(float t, int n, float round)
{
    float seg = 2 * FIG_PI / n, u = fmodf(t + FIG_PI / 2, seg) - seg / 2;      // a corner at the top
    float r = cosf(seg / 2) / cosf(u);
    return powf(r, round);                                                     // round < 1 softens the corners
}

static bool make(void)
{
    R = heap_caps_malloc(sizeof(float) * SHAPES * N, MALLOC_CAP_SPIRAM);
    if (!R) return false;
    for (int i = 0; i < N; i++) {
        float t = 2 * FIG_PI * i / N;
        R[0][i] = peaks(t, 10, 0.78f, 2.2f);           // soft burst
        R[1][i] = peaks(t, 9, 0.86f, 1.0f);            // 9-sided cookie
        R[2][i] = polygon(t, 5, 0.55f);                // pentagon
        R[3][i] = superellipse(t, 0.60f, 3.0f);        // pill
        R[4][i] = peaks(t, 8, 0.84f, 1.6f);            // sunny
        R[5][i] = peaks(t, 4, 0.80f, 1.0f);            // 4-sided cookie
        R[6][i] = ellipse(t, 0.74f);                   // oval
    }
    for (int s = 0; s < SHAPES; s++) {                  // each one's farthest point on the box's edge
        float m = 0;
        for (int i = 0; i < N; i++) m = fmaxf(m, R[s][i]);
        for (int i = 0; i < N; i++) R[s][i] /= m;
    }
    return true;
}

/// A spring's step response, critically under-damped a little (Expressive's spatial overshoot), 0 → 1 over 0…1.
static float springy(float u)
{
    if (u <= 0) return 0;
    if (u >= 1) return 1;
    const float z = 0.6f, w = 9.0f;
    float wd = w * sqrtf(1 - z * z);
    return 1 - expf(-z * w * u) * (cosf(wd * u) + z * w / wd * sinf(wd * u));
}

void fig_loading(const fig_xf_t *f, float a, float cx, float cy, float size, bool contained)
{
    if (!R && !make()) return;
    const fig_theme_t *th = fig_theme();
    double now = fig_now();                                    // (the step and phases in double: a float of the uptime
    long k = (long)floor(now / STEP_S);                        // loses its milliseconds after a few days)
    int s = (int)(k % SHAPES), s2 = (s + 1) % SHAPES;
    float in = (float)(now - (double)k * STEP_S), hold = STEP_S - MORPH_S;
    float p = springy((in - hold) / MORPH_S);
    // each morph turns it a quarter more; four quarters are a whole turn, so k % 4 wraps with no jump
    float turn = (float)(2 * FIG_PI * fmod(now, TURN_S) / TURN_S) + ((float)(k % 4) + p) * FIG_PI / 2;
    float rad = size / 2 * (contained ? CONTAINED : ACTIVE);
    if (contained) fig_circle(f, cx, cy, size / 2, th->primaryContainer, a);
    float xy[2 * N];
    for (int i = 0; i < N; i++) {
        float r = rad * (R[s][i] + (R[s2][i] - R[s][i]) * p);
        float t = 2 * FIG_PI * i / N + turn;
        xy[2 * i] = FIG_X(f, cx + r * cosf(t));
        xy[2 * i + 1] = FIG_Y(f, cy + r * sinf(t));
    }
    fig_gfx_fill_poly(xy, N, contained ? th->onPrimaryContainer : th->primary, a);
}

bool fig_loading_box(float cx, float cy, float size, int box[4])
{
    float h = size / 2 + 4;                                    // the overshoot and the antialiased edge
    box[0] = (int)floorf(cx - h); box[1] = (int)floorf(cy - h);
    box[2] = (int)ceilf(cx + h); box[3] = (int)ceilf(cy + h);
    return true;
}
