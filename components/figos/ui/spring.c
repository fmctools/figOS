#include "fig_os.h"
#include "fig_list_detail.h"

#include <math.h>
#include <string.h>

// ----- spring: Compose's SpringSimulation.updateValues, in float -----

// Compose: a spring is at rest when |velocity| < threshold × 1000 / 16 and |displacement| < threshold
#define VELOCITY_THRESHOLD_MULTIPLIER 62.5f

void fig_spring_init(fig_spring_t *s, float value, fig_spring_spec_t spec, float threshold)
{
    memset(s, 0, sizeof *s);
    s->value = s->target = value;
    s->spec = spec;
    s->threshold = threshold > 0 ? threshold : 0.01f;
    s->resting = true;
}

void fig_spring_to(fig_spring_t *s, float target)
{
    if (target == s->target && s->resting) return;
    s->fresh = s->resting;
    s->target = target;
    s->resting = false;
}

void fig_spring_snap(fig_spring_t *s, float value) { s->value = s->target = value; s->velocity = 0; s->resting = true; }

void fig_spring_kick(fig_spring_t *s, float velocity) { s->velocity += velocity; s->resting = false; }

/// Displacement x and velocity v after t seconds, from x0 and v0 (the target at 0).
static void solve(fig_spring_spec_t sp, float x0, float v0, float t, float *x, float *v)
{
    float w = sqrtf(sp.stiffness > 0 ? sp.stiffness : 1e-6f), z = sp.damping;
    if (z > 1.0001f) {
        // overdamped: two real roots
        float s = w * sqrtf(z * z - 1), gm = -z * w - s, gp = -z * w + s;
        float A = x0 - (gm * x0 - v0) / (gm - gp), B = (gm * x0 - v0) / (gm - gp);
        float em = expf(gm * t), ep = expf(gp * t);
        *x = A * em + B * ep;
        *v = A * gm * em + B * gp * ep;
    } else if (z >= 0.9999f) {
        // critical
        float A = x0, B = v0 + w * x0, e = expf(-w * t);
        *x = (A + B * t) * e;
        *v = (A + B * t) * e * -w + B * e;
    } else {
        // underdamped: it overshoots and rings down
        float r = -z * w, wd = w * sqrtf(1 - z * z);
        float C = x0, S = (v0 - r * x0) / wd;
        float e = expf(r * t), c = cosf(wd * t), sn = sinf(wd * t);
        *x = e * (C * c + S * sn);
        *v = *x * r + e * (-wd * C * sn + wd * S * c);
    }
}

bool fig_spring_step(fig_spring_t *s, float dt)
{
    if (s->resting) return false;
    if (!(dt > 0)) return true;
    // set off by what woke a sleeping loop (a button on a still screen): dt is the sleep's, before the motion began
    if (s->fresh && dt > 1 / 30.0f) dt = 1 / 30.0f;
    s->fresh = false;
    if (dt > 1) dt = 1;                                   // a stall longer than this: it simply arrives a bit later
    float x, v;
    solve(s->spec, s->value - s->target, s->velocity, dt, &x, &v);
    if (!isfinite(x) || !isfinite(v)) { fig_spring_snap(s, s->target); return false; }
    s->value = s->target + x;
    s->velocity = v;
    if (fabsf(x) < s->threshold && fabsf(v) < s->threshold * VELOCITY_THRESHOLD_MULTIPLIER) {
        fig_spring_snap(s, s->target);
        return false;
    }
    return true;
}

float fig_spring_settle_seconds(fig_spring_spec_t spec, float displacement, float velocity, float threshold)
{
    // stepped at 4 ms: exact (each step is the closed form), only the stopping point is quantised
    float x = displacement, v = velocity, t = 0;
    if (threshold <= 0) threshold = 0.01f;
    while (t < 10) {
        if (fabsf(x) < threshold && fabsf(v) < threshold * VELOCITY_THRESHOLD_MULTIPLIER) return t;
        float nx, nv;
        solve(spec, x, v, 0.004f, &nx, &nv);
        x = nx; v = nv; t += 0.004f;
    }
    return t;
}

// ----- fling: android.widget.OverScroller's spline, as Compose's AndroidFlingSpline / SplineBasedFloatDecay -----

#define NB_SAMPLES 100
#define INFLEXION 0.35f
#define START_TENSION 0.5f
#define END_TENSION 1.0f
#define SCROLL_FRICTION 0.015f              // ViewConfiguration.getScrollFriction()
#define GRAVITY_EARTH 9.80665f
#define INCHES_PER_METER 39.37f

static float spline_pos[NB_SAMPLES + 1];
static bool spline_ready;
static float deceleration_rate;             // ln 0.78 / ln 0.9

static void spline_init(void)
{
    if (spline_ready) return;
    deceleration_rate = logf(0.78f) / logf(0.9f);
    const float P1 = START_TENSION * INFLEXION, P2 = 1 - END_TENSION * (1 - INFLEXION);
    for (int i = 0; i < NB_SAMPLES; i++) {
        float alpha = (float)i / NB_SAMPLES, lo = 0, hi = 1, x = 0, coef = 0;
        for (int it = 0; it < 60; it++) {
            x = lo + (hi - lo) / 2;
            coef = 3 * x * (1 - x);
            float tx = coef * ((1 - x) * P1 + x * P2) + x * x * x;
            if (fabsf(tx - alpha) < 1e-5f) break;
            if (tx > alpha) hi = x; else lo = x;
        }
        spline_pos[i] = coef * ((1 - x) * START_TENSION + x) + x * x * x;
    }
    spline_pos[NB_SAMPLES] = 1;
    spline_ready = true;
}

void fling_start(fling_t *f, float velocity, float density)
{
    spline_init();
    memset(f, 0, sizeof *f);
    float speed = fabsf(velocity);
    if (speed < 50 * density) return;                      // Compose's minimum fling velocity is 50 dp/s
    float phys = GRAVITY_EARTH * INCHES_PER_METER * density * 160 * 0.84f;   // ppi = 160 × density
    float l = logf(INFLEXION * speed / (SCROLL_FRICTION * phys));
    f->duration = expf(l / (deceleration_rate - 1));
    f->distance = SCROLL_FRICTION * phys * expf(deceleration_rate / (deceleration_rate - 1) * l) * (velocity < 0 ? -1 : 1);
    f->v0 = velocity;
    f->on = true;
}

static void spline_at(float u, float *pos, float *slope)
{
    if (u >= 1) { *pos = 1; *slope = 0; return; }
    if (u < 0) u = 0;
    int i = (int)(NB_SAMPLES * u);
    float t0 = (float)i / NB_SAMPLES, t1 = (float)(i + 1) / NB_SAMPLES;
    float d0 = spline_pos[i], d1 = spline_pos[i + 1];
    *slope = (d1 - d0) / (t1 - t0);
    *pos = d0 + (u - t0) * *slope;
}

float fling_step(fling_t *f, float dt)
{
    if (!f->on) return 0;
    f->t += dt;
    float p, sl;
    spline_at(f->duration > 0 ? f->t / f->duration : 1, &p, &sl);
    float pos = p * f->distance, d = pos - f->pos;
    f->pos = pos;
    if (f->t >= f->duration) f->on = false;
    return d;
}

float fling_velocity(const fling_t *f)
{
    if (!f->on || f->duration <= 0) return 0;
    float p, sl;
    spline_at(f->t / f->duration, &p, &sl);
    return sl * f->distance / f->duration;
}

// ----- velocity tracker -----

void vtrack_reset(vtrack_t *v) { memset(v, 0, sizeof *v); }

void vtrack_add(vtrack_t *v, double t, float pos)
{
    if (v->n == 0) v->t0 = t;
    v->t[v->head] = (float)(t - v->t0); v->p[v->head] = pos;
    v->head = (v->head + 1) % VT_SAMPLES;
    if (v->n < VT_SAMPLES) v->n++;
}

float vtrack_velocity(const vtrack_t *v)
{
    if (v->n < 2) return 0;
    int last = (v->head + VT_SAMPLES - 1) % VT_SAMPLES;
    float tl = v->t[last];
    // a straight line through the samples of the last 100 ms, two at least: there is one a frame, at rest too, so a gap
    // between them is a slow frame (a list's on the watch: 40 to 60 ms), not a finger that stopped
    float st = 0, sp = 0, stt = 0, stp = 0;
    int n = 0;
    for (int k = 0; k < v->n; k++) {
        int i = (last - k + VT_SAMPLES) % VT_SAMPLES;
        float dt = v->t[i] - tl;
        if (dt < -0.1f && n >= 2) break;
        st += dt; sp += v->p[i]; stt += dt * dt; stp += dt * v->p[i]; n++;
    }
    if (n < 2) return 0;
    float den = n * stt - st * st;
    if (fabsf(den) < 1e-9f) return 0;
    return (n * stp - st * sp) / den;
}
