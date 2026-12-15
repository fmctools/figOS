// Orbit: a game made for a dial and a tap on a round glass (the CrowPanel's knob; on a board without one, a finger
// dragged round the rim). A ball flies inside the glass; you guard the rim with a paddle, an arc you turn round it.
//
//   the knob      turns the paddle round the rim: 15 degrees a slow click, a fast turn accelerated (half the OS's)
//   a tap         slows time for 1.5 s, to reach a ball you'd miss; it charges again over 6 s (the ring round the score)
//   a ball saved  1 point, and the ball a little faster
//   a gem         the ball flies through it: amber is 5 points; a blue one is a bonus, its name under the score:
//                 a wider paddle (12 s), two paddles opposite each other (12 s), two balls with two paddles (15 s);
//                 a green one is a life back
//   a ball lost   a red mark on the rim where it went out; the last ball in play costs a life (three, the dots over the
//                 score); the round ends with the last
//
// Before a round it plays itself: the paddle follows the ball, so the screen shows what to do. A tap
// starts a round.
//
// On a board with a motion sensor and no knob (the Waveshare 1.75C) the device itself is the dial: the paddle stays at
// the bottom of the glass and the playfield turns as you turn the board, as if it stayed level while you swing the paddle
// round it. Held up, the angle is gravity's in the screen's plane (no drift); lying flat, the gyro's turn is added up;
// in between, both, gravity correcting the gyro.
//
// The lights (fig_hw.h): the paddle as an arc of light round the ring (fig_leds_arc), where it is on the glass; a gem
// is one pulse; a lost ball a red point where it went out, then a red flash.
// The best score is kept in the settings ("best").
#include "orbit.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"

#define C 233.0f
#define PI_F 3.14159265f
#define RIM 206.0f                 // the paddle's radius (its middle)
#define PAD_W 14.0f                // its thickness
#define BALL_R 11.0f
#define GEM_R 14.0f
#define LOST_R 236.0f              // past this the ball is gone
#define MAXB 2

enum { S_READY, S_PLAY, S_OVER };
static int state = S_READY, score, best, lives;
static float padA, padT;           // the paddle's angle (radians, 0 at 12 o'clock, clockwise) and where it's going
static float padHalf = 0.42f;      // its half-length (radians); shorter as the score grows
typedef struct { bool on; float x, y, vx, vy; float wait; float tx[3], ty[3]; } ball_t;   // tx, ty: where it was (its trail)
static ball_t B[MAXB];
enum { G_POINTS, G_WIDE, G_TWIN, G_SPLIT, G_LIFE };
static struct { bool on; int kind; float x, y, age; } gem;
static float slowT, charge = 1;    // the slow-down left (s), its charge 0…1
static float wideT, twinT;         // the bonuses left (s): the wider paddle, the second paddle opposite
static float hitFlash, t;
static float lostA, lostK;         // where a ball went out (its angle), its red mark fading (1 → 0)
static struct { const char *s; float k; } note;   // a bonus's name under the score, fading (k 1 → 0)
static bool autoPlay;              // `orbit auto 1` (console): the paddle plays the round itself, as before one (tests)
static volatile int gemAsk = -1;  // `orbit gem K` (console): a gem of kind K next frame, on the ball's way
static struct { float a, k; } spark;  // a save: a burst on the rim at angle a, fading (k 1 → 0)
static uint32_t rng = 0x9e3779b9u;
static fig_spring_t scoreK;
// turning the board (no knob, an IMU): the view's rotation (radians, clockwise) and the sensor
static float wrap(float a);
static bool tiltMode;
static float est, bias, estNow;     // the board's turn as the sensor sees it (estNow: with the look-ahead)
static float rot, rot0;              // rot0: the view's turn when the round began (how the board faced you)
// The last match, frame by frame, kept on the board (it's played unplugged, on battery): orbit dump on the console
// once the cable is back. 90 s at 40 frames a second, in PSRAM, from the round's start.
typedef struct { float t, dt, gz, bias, ax, ay, az, est, rot; } rec_t;
#define REC_MAX 3600
static rec_t *rec;
static int recN;
static float rec_t0;
static int imuH = -1;
/// Text centred on (x, y) of the screen, turned by `ang` (radians, clockwise). Curved text on a very large circle is
/// straight text at any angle, each glyph rasterised turned (sharp); the angle in whole degrees, so the glyphs' cache is
/// reused.
static void text_turned(const fig_text_style_t *st, const char *str, const fig_xf_t *f, float x, float y, fig_color_t c, float a, float ang)
{
    float deg = roundf(wrap(ang) * 180 / PI_F);
    if (deg == 0) { fig_text_mid(st, str, f, x, y, c, a); return; }
    const float R = 4000;
    float t = deg * PI_F / 180, ux = sinf(t), uy = -cosf(t);   // the text's up, turned
    fig_curved_style_t cs = { .font = st->font, .px = st->size * f->k, .side = FIG_CURVED_TOP, .radius = R };
    cs.radius = R - st->size * f->k * 0.72f / 2 + fig_curved_ascent(&cs);   // (its caps centred on the point)
    cs.cx = FIG_X(f, x) - R * ux; cs.cy = FIG_Y(f, y) - R * uy;
    cs.angle = atan2f(uy, ux) * 180 / PI_F;
    fig_curved_draw(&cs, str, c, a);
}

static void rec_add(float dt, const fig_imu_t *m)
{
    if (!rec) return;
    rec[recN % REC_MAX] = (rec_t){ (float)fig_now() - rec_t0, dt, m->gz, bias, m->ax, m->ay, m->az, est * 180 / PI_F, rot * 180 / PI_F };
    recN++;
}

/// A playfield point (x, y round the middle) where it shows on the glass: turned by the view's rotation.
static float SX(float x, float y) { return C + x * cosf(rot) - y * sinf(rot); }
static float SY(float x, float y) { return C + x * sinf(rot) + y * cosf(rot); }
static bool demo;                  // playing itself (before a round)

static float frand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (rng & 0xFFFFFF) / 16777216.0f; }
static float wrap(float a) { while (a > PI_F) a -= 2 * PI_F; while (a < -PI_F) a += 2 * PI_F; return a; }

static uint32_t hex_of(fig_color_t c) { return (uint32_t)(c.r * 255) << 16 | (uint32_t)(c.g * 255) << 8 | (uint32_t)(c.b * 255); }

/// The lights (the CrowPanel's five round the edge) follow the paddle as a ring would: the paddle is an arc of light
/// (fig_leds_arc: the OS shares it over the lights it covers in physical light, so the light given off stays the same
/// wherever it is and its middle moves evenly with it, no dip between two lights). A save turns it white for a moment;
/// a ball lost lights red where it went out. The demo: half as bright. A game over: one red flash, then they let go.
static int paddles(void);
static float pad_half(void);
static float padHold = -1;                            // `orbit pad DEG`: the paddle held at a screen angle (the lights' test)

static void lights(void)
{
    if (!fig_leds_count()) return;
    if (padHold < 0 && (state == S_OVER || (state != S_PLAY && !demo))) { fig_leds_set(&ORBIT_APP, NULL, 0); return; }
    const fig_theme_t *th = fig_theme_for_seed(ORBIT_APP.seed);
    uint32_t c = hex_of(th->primary), mix = 0;
    for (int k = 0; k < 3; k++) {                        // the paddle's colour, white for a moment after a save
        float ch = ((c >> (16 - 8 * k)) & 255) * (1 - hitFlash) + 255 * hitFlash;
        mix |= (uint32_t)fminf(ch, 255) << (16 - 8 * k);
    }
    fig_leds_begin(&ORBIT_APP);
    for (int p = 0; p < paddles(); p++)
        fig_leds_arc(&ORBIT_APP, padA + p * PI_F + rot, pad_half(), mix, state == S_PLAY || padHold >= 0 ? 1 : 0.5f);
    if (state == S_PLAY && lostK > 0) fig_leds_point(&ORBIT_APP, lostA + rot, hex_of(th->error), powf(lostK, 1 / 2.2f));
}

static int paddles(void) { return twinT > 0 ? 2 : 1; }
static float pad_half(void) { return padHalf * (wideT > 0 ? 1.6f : 1); }

static void serve(ball_t *b, float wait)
{
    float a = frand() * 2 * PI_F, sp = 140 + score * 2.5f;
    if (sp > 260) sp = 260;
    b->on = true; b->x = 0; b->y = 0; b->vx = sinf(a) * sp; b->vy = -cosf(a) * sp; b->wait = wait;
    for (int k = 0; k < 3; k++) { b->tx[k] = 0; b->ty[k] = 0; }
}

static void place_gem(void)
{
    float a = frand() * 2 * PI_F, r = 40 + frand() * 110;
    gem.on = true; gem.x = sinf(a) * r; gem.y = -cosf(a) * r; gem.age = 0; gem.kind = G_POINTS;
    float k = frand();
    if (score >= 6) {                                    // (the first points: only amber ones)
        if (k < 0.20f) gem.kind = G_WIDE;
        else if (k < 0.36f) gem.kind = G_TWIN;
        else if (k < 0.52f && score >= 12 && !(B[0].on && B[1].on)) gem.kind = G_SPLIT;
        else if (k < 0.60f && lives < 3) gem.kind = G_LIFE;
    }
}

static void turn(ball_t *b, float an, float k)
{
    float c = cosf(an) * k, s = sinf(an) * k, vx = b->vx;
    b->vx = vx * c - b->vy * s; b->vy = vx * s + b->vy * c;
}

/// A gem the ball b flew through.
static void collect(ball_t *b)
{
    static const char *names[] = { "+5", "Wider paddle", "Two paddles", "Two balls", "Extra life" };
    gem.on = false; fig_spring_snap(&scoreK, 1.25f); fig_spring_to(&scoreK, 1);
    fig_leds_flash(&ORBIT_APP, 0);
    fig_sfx(FIG_SFX_SUCCESS);
    switch (gem.kind) {
    case G_POINTS: score += 5; break;
    case G_WIDE: wideT = 12; break;
    case G_TWIN: twinT = fmaxf(twinT, 12); break;
    case G_SPLIT: {                                      // the ball splits in two, a little slower, apart by 50 degrees
        ball_t *o = &B[b == &B[0]];
        if (!o->on) { *o = *b; turn(o, 0.44f, 0.9f); turn(b, -0.44f, 0.9f); }
        twinT = fmaxf(twinT, 15);
        break;
    }
    case G_LIFE: if (lives < 3) lives++; lights(); break;
    }
    note.s = names[gem.kind]; note.k = 1;
}

static void start(void)
{
    demo = false;
    if (!rec) rec = heap_caps_calloc(REC_MAX, sizeof(rec_t), MALLOC_CAP_SPIRAM);
    recN = 0; rec_t0 = (float)fig_now();
    rot = rot0 = estNow;                                 // the board faces you this way now: the score's upright
    state = S_PLAY; score = 0; lives = 3; charge = 1; slowT = 0; padHalf = 0.42f; wideT = twinT = 0; note.k = lostK = 0;
    rng ^= (uint32_t)(fig_now() * 1000);
    for (int i = 0; i < MAXB; i++) B[i].on = false;
    serve(&B[0], 0.8f);
    gem.on = false;
    fig_sfx(FIG_SFX_START);
    lights();
}

static void lose(ball_t *b)
{
    b->on = false;
    if (state != S_PLAY) return;                         // (the demo's)
    lostA = atan2f(b->x, -b->y); lostK = 1;              // (a mark where it went out, on the track and the lights)
    int live = 0;
    for (int i = 0; i < MAXB; i++) live += B[i].on;
    if (live) { fig_sfx(FIG_SFX_FAILURE); return; }   // (the other ball plays on)
    if (--lives <= 0) {
        state = S_OVER;
        fig_leds_flash(&ORBIT_APP, hex_of(fig_theme_for_seed(ORBIT_APP.seed)->error));
        if (score > best) { best = score; char v[12]; snprintf(v, sizeof v, "%d", best); fig_settings_set(&ORBIT_APP, "best", v); }
        fig_sfx(FIG_SFX_FAILURE);
    } else { serve(&B[0], 1.0f); fig_sfx(FIG_SFX_FAILURE); }
    lights();
}

/// One ball, one small step: walls of the gem, the paddle at the rim, the loss past it.
static void ball_step(ball_t *b, float dt)
{
    if (b->wait > 0) { b->wait -= dt; return; }
    b->x += b->vx * dt; b->y += b->vy * dt;
    float r = sqrtf(b->x * b->x + b->y * b->y);
    if (gem.on && hypotf(b->x - gem.x, b->y - gem.y) < BALL_R + GEM_R) collect(b);
    float out = RIM - PAD_W / 2 - BALL_R;
    if (r >= out && r < out + 14 && (b->x * b->vx + b->y * b->vy) > 0) {
        float a = atan2f(b->x, -b->y), off = 0, reach = pad_half() + (BALL_R + PAD_W * 0.6f) / RIM;
        bool hit = false;
        for (int p = 0; p < paddles() && !hit; p++) { off = wrap(a - padA - p * PI_F); hit = fabsf(off) <= reach; }
        if (hit) {                       // saved: reflected off the rim, steered by where it hit
            float nx = b->x / r, ny = b->y / r, dot = b->vx * nx + b->vy * ny;
            b->vx -= 2 * dot * nx; b->vy -= 2 * dot * ny;
            float tx = -ny, ty = nx, sp = sqrtf(b->vx * b->vx + b->vy * b->vy), steer = off / reach * 0.55f;
            b->vx += tx * sp * steer; b->vy += ty * sp * steer;
            float s2 = sqrtf(b->vx * b->vx + b->vy * b->vy), want = sp * 1.025f;
            if (want > 290) want = 290;
            b->vx *= want / s2; b->vy *= want / s2;
            b->x = nx * (out - 1); b->y = ny * (out - 1);
            score++; hitFlash = 1; spark.a = a; spark.k = 1;
            if (state != S_PLAY) return;                 // (the demo: no sound, no second ball, no gems)
            fig_spring_snap(&scoreK, 1.15f); fig_spring_to(&scoreK, 1);
            fig_sfx(FIG_SFX_CLICK);
            padHalf = 0.42f - score * 0.004f; if (padHalf < 0.26f) padHalf = 0.26f;
            if (!gem.on && frand() < 0.4f) place_gem();
        }
    }
    if (r > LOST_R) lose(b);
}

/// The angle where ball b will reach the rim (for the demo's paddle).
static float exit_angle(const ball_t *b)
{
    float out = RIM - PAD_W / 2 - BALL_R, vv = b->vx * b->vx + b->vy * b->vy, pv = b->x * b->vx + b->y * b->vy;
    float pp = b->x * b->x + b->y * b->y, disc = pv * pv - vv * (pp - out * out);
    float tt = vv > 0 && disc > 0 ? (-pv + sqrtf(disc)) / vv : 0;
    return atan2f(b->x + b->vx * tt, -(b->y + b->vy * tt));
}

static void step(float dt)
{
    t += dt;
    fig_spring_step(&scoreK, dt);
    // the paddle follows its target, quickly but smoothly (a detent is a step; a fast spin is a sweep)
    if (tiltMode) {
        fig_imu_t m;
        if (imuH >= 0 && fig_imu_get(imuH, &m)) {       // (the estimate runs before a round too: a round starts from it)
            // A gyroscope's filter: the gyro (fast, smooth) turns the view at once; gravity (slow, noisy, upset by the
            // hand's own moves) only pulls the estimate back, a little each frame, when the board is held up; the gyro's
            // offset at rest is learnt while it's still. What's drawn leads the estimate by the display's latency.
            float gz = m.gz - bias;
            // the offset at rest, learnt only when the board is truly still: all three axes quiet and gravity steady for
            // a second (learnt while turning slowly, it took the turn for offset: a recorded match drifted 25° in 30 s)
            static float stillT, gzPrev;
            float an = sqrtf(m.ax * m.ax + m.ay * m.ay + m.az * m.az);
            bool quiet = fabsf(gz) < 3 && fabsf(m.gx) < 6 && fabsf(m.gy) < 6 && fabsf(an - 1) < 0.05f;
            stillT = quiet ? stillT + dt : 0;
            if (stillT > 1.0f) bias += gz * (1 - expf(-dt * 1.5f));          // still (on a desk): learnt in a second
            else if (fabsf(gz) < 1.0f) bias += gz * (1 - expf(-dt * 0.03f));  // in the hand, near still: over ~30 s
            static float savedAt = -10;                  // kept: the next round starts with it, also from the hand
            if (stillT > 3.0f && fig_now() - savedAt > 10) {
                char v[16]; snprintf(v, sizeof v, "%.3f", bias); fig_settings_set(&ORBIT_APP, "gzb", v); savedAt = (float)fig_now();
            }
            est = wrap(est + (gz + gzPrev) * 0.5f * PI_F / 180 * dt);   // the trapezoid: this frame's rate and the last's
            gzPrev = gz;
            float planar = sqrtf(m.ax * m.ax + m.ay * m.ay), norm = sqrtf(planar * planar + m.az * m.az);
            if (planar > 0.35f && fabsf(norm - 1) < 0.15f) {   // held up, and not being swung (|a| near 1 g)
                float target = wrap(atan2f(-m.ax, -m.ay) - PI_F), w = (planar - 0.35f) / 0.4f;
                w = (w > 1 ? 1 : w) * (1 - expf(-dt * 2.0f));
                est = wrap(est + wrap(target - est) * w);
            }
            rot = wrap(est + gz * PI_F / 180 * 0.025f);  // 25 ms ahead: the frame reaches the glass that much later
            estNow = rot;
            if (state == S_PLAY) rec_add(dt, &m);        // the match's recording (orbit dump), on the board
        }
        if (state == S_READY) rot = wrap(PI_F - padA);   // the demo: the view turns to bring its ball to the paddle
        else { padT = wrap(PI_F - rot); padA = padT; }   // the paddle: always the bottom of the glass
    }
    float d = wrap(padT - padA);
    padA = fabsf(d) < 0.002f ? padT : wrap(padA + d * (1 - expf(-dt * 40)));   // (there: still, so nothing is redrawn)
    if (hitFlash > 0 && (hitFlash -= dt * 3) < 0) hitFlash = 0;
    if (lostK > 0 && (lostK -= dt * 1.2f) < 0) lostK = 0;
    if (padHold >= 0) { padA = padT = wrap(padHold * PI_F / 180 - rot); hitFlash = 0; lights(); return; }
    lights();                                            // they follow the paddle every frame
    if (note.k > 0 && (note.k -= dt / 1.8f) < 0) note.k = 0;
    if (spark.k > 0 && (spark.k -= dt * 2.5f) < 0) spark.k = 0;
    for (int i = 0; i < MAXB; i++) {                     // the trail: three places behind, a frame apart
        for (int k = 2; k > 0; k--) { B[i].tx[k] = B[i].tx[k - 1]; B[i].ty[k] = B[i].ty[k - 1]; }
        B[i].tx[0] = B[i].x; B[i].ty[0] = B[i].y;
    }
    if (state == S_READY) {                              // the demo: the paddle follows the ball
        if (!demo) { demo = true; score = 0; padHalf = 0.42f; wideT = twinT = 0; for (int i = 0; i < MAXB; i++) B[i].on = false; serve(&B[0], 0.5f); gem.on = false; }
        if (B[0].on && B[0].wait <= 0) padT = exit_angle(&B[0]) + 0.12f * sinf(t * 1.7f);   // (not quite perfect)
        for (int s = 0; s < 4; s++) if (B[0].on) ball_step(&B[0], dt / 4);
        if (!B[0].on || score > 30) { score = 0; serve(&B[0], 0.6f); }
        return;
    }
    if (state != S_PLAY) return;
    if (gemAsk >= G_POINTS && gemAsk <= G_LIFE && B[0].on) {   // (the console's: just ahead of the ball)
        float x = B[0].x + B[0].vx * 0.05f, y = B[0].y + B[0].vy * 0.05f, r = hypotf(x, y);
        if (r > 150) { x *= 150 / r; y *= 150 / r; }
        gem.on = true; gem.kind = gemAsk; gem.x = x; gem.y = y; gem.age = 0;
    }
    gemAsk = -1;
    if (autoPlay && !tiltMode) {                         // (the console's: the paddle to the nearest ball's way out)
        ball_t *n = NULL;
        for (int i = 0; i < MAXB; i++) if (B[i].on && B[i].wait <= 0 && (!n || hypotf(B[i].x, B[i].y) > hypotf(n->x, n->y))) n = &B[i];
        if (n) padT = exit_angle(n);
    }
    if (slowT > 0) slowT -= dt; else if (charge < 1) { charge += dt / 6; if (charge > 1) charge = 1; }
    if (wideT > 0 && (wideT -= dt) < 0) wideT = 0;
    if (twinT > 0 && (twinT -= dt) < 0) twinT = 0;
    float k = slowT > 0 ? 0.35f : 1;
    for (int s = 0; s < 4; s++) for (int i = 0; i < MAXB; i++) if (B[i].on) ball_step(&B[i], dt * k / 4);
    if (gem.on && (gem.age += dt) > 9) gem.on = false;   // a gem left alone goes
}

static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    // the track the paddle runs on: wide and faint (a thin line aliases on the small panel)
    fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), RIM * f->k, PAD_W * f->k, 0, 2 * PI_F, th->surfaceContainer, a);
    // the score in the middle, big and quiet, with the slow-down's charge round it
    char sc[12];
    snprintf(sc, sizeof sc, "%d", state == S_READY ? best : score);
    if (state == S_READY && best) {                      // (in play: with what moves, the moving part)
        float k = scoreK.value;
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ k, (C - 233) * (1 - k), (C - 233) * (1 - k) });
        fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, sc, &g, C, C, th->surfaceContainerHigh, a);
    }
    if (state == S_PLAY) {
        float ca = charge >= 1 ? 1 : 0.5f;
        // the slow-down's charge: a thin, quiet ring round the score (coloured only while time is slowed)
        float ch = ceilf((slowT > 0 ? slowT / 1.5f : charge) * 24) / 24;   // (in steps: a still screen between them)
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 80 * f->k, 3 * f->k, 0, 2 * PI_F, th->surfaceContainer, a);
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 80 * f->k, 3 * f->k, -PI_F / 2, -PI_F / 2 + 2 * PI_F * ch,
                    slowT > 0 ? th->tertiary : th->onSurfaceVariant, a * (slowT > 0 ? 1 : 0.45f * ca + 0.1f));
        if (!tiltMode)                                   // the lives: three dots over the score
            for (int i = 0; i < 3; i++)
                fig_circle(f, C + (i - 1) * 14, C - 66, 4, i < lives ? th->onSurfaceVariant : th->surfaceContainer, a);
    }
    if (state == S_READY) {
        fig_text_c(&FIG_TYPE_TITLE_LARGE, "Orbit", f, C, 120, th->onSurface, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, fig_has(FIG_HW_KNOB) ? "Turn to guard the rim. Tap to slow time." : tiltMode ? "Turn the board to guard the rim. Tap to slow time." : "Drag round the rim to guard it. Tap to slow time.", 280, 3, FIG_TEXT_CENTER),
                  f, C - 140, 290, th->onSurfaceVariant, a);
        if (best) fig_text_c(&FIG_TYPE_LABEL_SMALL, "BEST", f, C, 182, th->onSurfaceVariant, a);
    }
    if (state == S_OVER) {
        fig_text_c(&FIG_TYPE_TITLE_MEDIUM, "Game over", f, C, 110, th->onSurfaceVariant, a);
        fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, sc, f, C, C - 10, th->onSurface, a);
        char b[24];
        snprintf(b, sizeof b, score >= best && score ? "New best" : "Best %d", best);
        fig_text_c(&FIG_TYPE_BODY_MEDIUM, b, f, C, 290, score >= best && score ? th->tertiary : th->onSurfaceVariant, a);
    }
}

/// The balls: drawn over the still screen, and only their boxes sent while nothing else changes (nav.h draw_moving).
/// The paddle's arc in screen angles (radians from 3 o'clock, clockwise).
/// Paddle p (1: the bonus one, opposite).
static void paddle_arc(int p, float *a0, float *a1)
{
    float m = padA + p * PI_F + rot - PI_F / 2, h = pad_half();
    *a0 = m - h; *a1 = m + h;
}
static void gem_draw(const fig_xf_t *f, float a);

/// What moves, over the still screen (nav.h draw_moving): the balls, the score in play, the gem, the save's spark and
/// the paddle. Each has its own box (moving_boxes), and only those are sent while the rest is still: a ball at the rim
/// and the score in the middle are two small boxes, not one big one.
static void draw_moving(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (state == S_PLAY) {
        char sc[12];
        snprintf(sc, sizeof sc, "%d", score);
        if (tiltMode) text_turned(&FIG_TYPE_NUMERAL_SMALL, sc, f, C, C, th->surfaceContainerHigh, a, rot - rot0);   // facing you
        else {
            float k = scoreK.value;
            fig_xf_t g = fig_xf_in(f, (fig_xf_t){ k, (C - 233) * (1 - k), (C - 233) * (1 - k) });
            fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, sc, &g, C, C, th->surfaceContainerHigh, a);
        }
        if (gem.on && !(gem.age > 7 && (int)(gem.age * 4) % 2)) gem_draw(f, a);
        if (note.k > 0) {                                // a bonus's name, under the score, past the slow-down's ring
            float ang = tiltMode ? rot - rot0 : 0, nx = C - 106 * sinf(ang), ny = C + 106 * cosf(ang);
            text_turned(&FIG_TYPE_LABEL_MEDIUM, note.s, f, nx, ny, th->onSurface, a * fminf(1, note.k * 3), ang);
        }
        if (lostK > 0) {                                 // where a ball went out: a red mark on the track
            float m = lostA + rot - PI_F / 2;
            fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), RIM * f->k, PAD_W * f->k, m - 0.2f, m + 0.2f, th->error, a * lostK * 0.8f);
        }
        if (spark.k > 0)                                 // the save's spark: short rays out from where the ball hit
            for (int r = -2; r <= 2; r++) {
                float sa = spark.a + rot + r * 0.09f - PI_F / 2, r0 = RIM - 4, r1 = RIM - 4 - (12 + 26 * (1 - spark.k)) * (r == 0 ? 1.3f : 1);
                fig_gfx_line(FIG_X(f, C + r0 * cosf(sa)), FIG_Y(f, C + r0 * sinf(sa)), FIG_X(f, C + r1 * cosf(sa)), FIG_Y(f, C + r1 * sinf(sa)),
                             3 * f->k, th->primaryContainer, a * spark.k);
            }
    }
    // the paddles: an arc on the track with a soft glow under it, lighter for a moment at each save (never darker: the
    // container colour made it hard to see); a bonus blinks in its last 2 s
    for (int p = 0; p < paddles(); p++) {
        float a0, a1, left = p ? twinT : wideT, pa = a * (left > 0 && left < 2 && (int)(left * 6) % 2 ? 0.45f : 1);
        paddle_arc(p, &a0, &a1);
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), RIM * f->k, (PAD_W + 10) * f->k, a0, a1, th->primary, pa * (0.18f + 0.25f * hitFlash));
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), RIM * f->k, PAD_W * f->k, a0, a1, th->primary, pa);
        if (hitFlash > 0) fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), RIM * f->k, PAD_W * f->k, a0, a1, th->onSurface, pa * 0.6f * hitFlash);
    }
    for (int i = 0; i < MAXB; i++) {
        if (!B[i].on || (state == S_READY && B[i].wait > 0)) continue;
        if (state == S_READY) fig_circle(f, SX(B[i].x, B[i].y), SY(B[i].x, B[i].y), BALL_R, th->onSurfaceVariant, a * 0.6f);
        else if (state == S_PLAY) {
            if (B[i].wait > 0) {                         // a serve: it grows out of the middle
                float g = 1 - B[i].wait / 1.0f; g = g < 0.15f ? 0.15f : g > 1 ? 1 : g;
                fig_circle(f, C, C, BALL_R * g, th->onSurface, a * g);
                continue;
            }
            for (int k = 2; k >= 0; k--)                  // its trail
                fig_circle(f, SX(B[i].tx[k], B[i].ty[k]), SY(B[i].tx[k], B[i].ty[k]), BALL_R * (0.85f - k * 0.18f), th->onSurfaceVariant, a * (0.28f - k * 0.08f));
            fig_circle(f, SX(B[i].x, B[i].y), SY(B[i].x, B[i].y), BALL_R, slowT > 0 ? th->tertiary : th->onSurface, a);
        }
    }
}

/// A gem, its colour and mark saying what it gives: amber with a core (points), blue with the bonus's shape (a wide bar,
/// two arcs opposite, two dots), green with a plus (a life).
static void gem_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float gx = SX(gem.x, gem.y), gy = SY(gem.x, gem.y), X = FIG_X(f, gx), Y = FIG_Y(f, gy), k = f->k;
    fig_color_t c = gem.kind == G_POINTS ? th->tertiary : gem.kind == G_LIFE ? th->success : th->info;
    fig_gfx_arc(X, Y, GEM_R * k, 3 * k, 0, 2 * PI_F, c, a);
    switch (gem.kind) {
    case G_POINTS: fig_circle(f, gx, gy, GEM_R * 0.45f, c, a); break;
    case G_WIDE: fig_gfx_line(X - 7 * k, Y, X + 7 * k, Y, 4 * k, c, a); break;
    case G_TWIN:
        fig_gfx_arc(X, Y, 6 * k, 3 * k, -PI_F / 2 - 0.8f, -PI_F / 2 + 0.8f, c, a);
        fig_gfx_arc(X, Y, 6 * k, 3 * k, PI_F / 2 - 0.8f, PI_F / 2 + 0.8f, c, a);
        break;
    case G_SPLIT: fig_circle(f, gx - 4, gy, 3, c, a); fig_circle(f, gx + 4, gy, 3, c, a); break;
    case G_LIFE: fig_gfx_line(X - 6 * k, Y, X + 6 * k, Y, 3 * k, c, a); fig_gfx_line(X, Y - 6 * k, X, Y + 6 * k, 3 * k, c, a); break;
    }
}

static void box_add(int b[][4], int *n, int max, float x0, float y0, float x1, float y1)
{
    if (*n >= max) {                                     // (full: into the one it grows least, two paddles being opposite)
        int best = 0;
        float grow = 1e18f;
        for (int i = 0; i < max; i++) {
            float w = fmaxf(b[i][2], x1) - fminf(b[i][0], x0), h = fmaxf(b[i][3], y1) - fminf(b[i][1], y0);
            float g = w * h - (float)(b[i][2] - b[i][0]) * (b[i][3] - b[i][1]);
            if (g < grow) { grow = g; best = i; }
        }
        int *l = b[best];
        if (x0 < l[0]) l[0] = (int)x0;
        if (y0 < l[1]) l[1] = (int)y0;
        if (x1 > l[2]) l[2] = (int)x1 + 1;
        if (y1 > l[3]) l[3] = (int)y1 + 1;
        return;
    }
    b[*n][0] = (int)floorf(x0); b[*n][1] = (int)floorf(y0); b[*n][2] = (int)ceilf(x1); b[*n][3] = (int)ceilf(y1);
    (*n)++;
}

static int moving_boxes(int b[][4], int max)
{
    int n = 0;
    if (state == S_OVER) return 0;
    // each paddle (and the lost ball's mark): its arc's box (sampled along it), the glow's width round it
    float w = (PAD_W + 10) / 2 + 2;
    for (int p = 0; p < paddles() + (state == S_PLAY && lostK > 0); p++) {
        float a0, a1, mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
        if (p < paddles()) paddle_arc(p, &a0, &a1);
        else { a0 = lostA + rot - PI_F / 2 - 0.2f; a1 = a0 + 0.4f; }
        for (int k = 0; k <= 8; k++) {
            float an = a0 + (a1 - a0) * k / 8, x = C + RIM * cosf(an), y = C + RIM * sinf(an);
            mnx = fminf(mnx, x); mxx = fmaxf(mxx, x); mny = fminf(mny, y); mxy = fmaxf(mxy, y);
        }
        box_add(b, &n, max, mnx - w, mny - w, mxx + w, mxy + w);
    }
    if (state == S_PLAY) {
        // the score: as wide as its digits (a box whose corner sat on the slow-down's ring lost the ring's pixels at
        // 240 px: the OS's clipped arc)
        char sc[12];
        snprintf(sc, sizeof sc, "%d", score);
        float sw = fminf(62, fig_text_width(&FIG_TYPE_NUMERAL_MEDIUM, sc) / 2 + 6);
        float sr = tiltMode ? (score >= 100 ? 66 : score >= 10 ? 50 : 36) : sw * scoreK.value + 4, sy = tiltMode ? sr : 46 * scoreK.value + 4;
        box_add(b, &n, max, C - sr, C - sy, C + sr, C + sy);
        if (note.k > 0) {                                // the bonus's name: its box, turned with it
            float ang = tiltMode ? rot - rot0 : 0, nx = C - 106 * sinf(ang), ny = C + 106 * cosf(ang);
            float tw = fig_text_width(&FIG_TYPE_LABEL_MEDIUM, note.s) / 2 + 8, th2 = FIG_TYPE_LABEL_MEDIUM.size * 0.8f + 4;
            float hw = tw * fabsf(cosf(ang)) + th2 * fabsf(sinf(ang)), hh = tw * fabsf(sinf(ang)) + th2 * fabsf(cosf(ang));
            box_add(b, &n, max, nx - hw, ny - hh, nx + hw, ny + hh);
        }
        if (gem.on) { float gx = SX(gem.x, gem.y), gy = SY(gem.x, gem.y), r = GEM_R + 7; box_add(b, &n, max, gx - r, gy - r, gx + r, gy + r); }   // (its ring: a pixel wide at least)
        if (spark.k > 0) {                               // the spark: round its rays' ends (as draw_moving draws them)
            float mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
            for (int r = -2; r <= 2; r++) {
                float sa = spark.a + rot + r * 0.09f - PI_F / 2, r0 = RIM - 4, r1 = RIM - 4 - (12 + 26 * (1 - spark.k)) * (r == 0 ? 1.3f : 1);
                float xs[2] = { C + r0 * cosf(sa), C + r1 * cosf(sa) }, ys[2] = { C + r0 * sinf(sa), C + r1 * sinf(sa) };
                for (int e = 0; e < 2; e++) { mnx = fminf(mnx, xs[e]); mxx = fmaxf(mxx, xs[e]); mny = fminf(mny, ys[e]); mxy = fmaxf(mxy, ys[e]); }
            }
            box_add(b, &n, max, mnx - 5, mny - 5, mxx + 5, mxy + 5);
        }
    }
    for (int i = 0; i < MAXB; i++) {                     // each ball with its trail
        if (!B[i].on || (state == S_READY && B[i].wait > 0)) continue;
        float x0 = SX(B[i].x, B[i].y), x1 = x0, y0 = SY(B[i].x, B[i].y), y1 = y0;
        if (B[i].wait > 0) { x0 = x1 = y0 = y1 = C; }
        else for (int k = 0; k < 3; k++) {
            float px = SX(B[i].tx[k], B[i].ty[k]), py = SY(B[i].tx[k], B[i].ty[k]);
            x0 = fminf(x0, px); x1 = fmaxf(x1, px); y0 = fminf(y0, py); y1 = fmaxf(y1, py);
        }
        box_add(b, &n, max, x0 - BALL_R - 2, y0 - BALL_R - 2, x1 + BALL_R + 3, y1 + BALL_R + 3);
    }
    return n;
}

static bool rotary(int d)
{
    // 15 degrees a click when turned slowly, every click; a fast turn accelerates, with half the OS's extra (d is the
    // OS's accelerated steps, fig_rotary_raw the clicks): at 12 clicks a second about 21 degrees a click, at most 45 (the
    // UI's full curve reached 75, and with the knob read as 2 edges a click it doubled, 2026-11-08). Half the
    // glass is 12 slow clicks or a quick flick.
    int raw = fig_rotary_raw();
    padT = wrap(padT + (raw + (d - raw) * 0.5f) * (2 * PI_F / 24));
    return true;
}

static void tap(float x, float y)
{
    if (state != S_PLAY) { start(); return; }
    if (charge >= 1 && slowT <= 0) { slowT = 1.5f; charge = 0; fig_sfx(FIG_SFX_ARMED); }
}

/// A finger dragged on the glass (a board with no knob, or by choice): the paddle goes to its angle.
static float dragX0, dragY0;
static void press(float x, float y, bool down) { if (down) { dragX0 = x; dragY0 = y; } }
static bool drag(int phase, int axis, float dx, float dy, float v)
{
    if (tiltMode) return true;                           // (the board is the dial)
    float x = dragX0 + dx - C, y = dragY0 + dy - C;
    if (x * x + y * y > 60 * 60) padT = atan2f(x, -y);
    return true;
}

static const char *edge(int *icon, bool *tonal) { (void)icon; *tonal = false; return state == S_OVER ? "Again" : NULL; }
static void edge_tap(void) { start(); }

static void enter(void)
{
    char v[12];
    best = fig_settings_get(&ORBIT_APP, "best", v, sizeof v) ? atoi(v) : 0;
    fig_spring_init(&scoreK, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.002f);
    if (state == S_PLAY) state = S_READY;                // back in: a fresh round on a tap
    demo = false;
    lights();
}

static const fig_screen_t MAIN = { .name = "orbit", .app = &ORBIT_APP, .enter = enter, .step = step, .draw = draw,
                                   .draw_moving = draw_moving, .moving_boxes = moving_boxes, .tap = tap, .press = press, .drag = drag, .rotary = rotary, .swipe = FIG_SWIPE_CONTENT,
                                   .edge_action = edge, .edge_tap = edge_tap };

static void on_frame(float dt)
{
    // the motion sensor, only while the game shows with the screen on (it's powered only while some app has it)
    bool want = tiltMode && fig_nav_showing(&MAIN) && !fig_locked();
    if (want && imuH < 0) imuH = fig_imu_start(&ORBIT_APP, 60, 0);
    if (!want && imuH >= 0) { fig_imu_stop(imuH); imuH = -1; }
    // the game pauses when it isn't in front (the screen off, home, another app): a round never goes on unseen
    if (state == S_PLAY && !fig_nav_showing(&MAIN)) { state = S_READY; demo = false; lights(); }
    fig_screen_keep_on(&ORBIT_APP, (state == S_PLAY || padHold >= 0) && fig_nav_showing(&MAIN));
}
/// The console: `orbit dump` prints the last match's recording (each frame: t dt gz bias ax ay az est rot, degrees),
/// taken on the board while it played unplugged; `orbit gem K` puts a gem in the ball's way (0 points, 1 wider paddle,
/// 2 two paddles, 3 two balls, 4 a life); `orbit auto 1` plays the paddle itself; `orbit` says how much there is.
static void cmd_orbit(const char *a, const char *b)
{
    char w[16] = "";
    int n = -1;
    if (a) sscanf(a, "%15s %d", w, &n);                  // (the board splits the words; the simulator passes them in a)
    if (b) n = atoi(b);
    if (!strcmp(w, "auto") && n >= 0) { autoPlay = n; printf("@OK orbit auto %d\n", n); return; }
    if (!strcmp(w, "pad")) { padHold = n >= 0 ? n % 360 : -1; printf("@OK orbit pad %d\n", (int)padHold); return; }
    if (!strcmp(w, "gem") && n >= 0) { gemAsk = n; printf("@OK orbit gem %d\n", n); return; }
    if (!strcmp(w, "dump") && rec) {
        int first = recN > REC_MAX ? recN - REC_MAX : 0;
        for (int i = first; i < recN; i++) {
            const rec_t *r = &rec[i % REC_MAX];
            printf("@O %.3f %.4f %.1f %.2f %.3f %.3f %.3f %.1f %.1f\n", r->t, r->dt, r->gz, r->bias, r->ax, r->ay, r->az, r->est, r->rot);
            if ((i & 63) == 0) fflush(stdout);
        }
        printf("@OK orbit dump %d\n", recN - first);
        return;
    }
    char v[16] = "";
    fig_settings_get(&ORBIT_APP, "gzb", v, sizeof v);
    printf("@OK orbit %d frames recorded (orbit dump prints them); gyro offset %.3f deg/s (kept: %s)\n", recN > REC_MAX ? REC_MAX : recN, bias, v[0] ? v : "none");
}
static void on_start(void) { fig_console_add("orbit", cmd_orbit); }

static void on_open(void)
{
    tiltMode = !fig_has(FIG_HW_KNOB) && fig_has(FIG_HW_IMU);
    char v[16];                                          // the gyro's offset at rest, as last learnt on this board
    if (tiltMode && bias == 0 && fig_settings_get(&ORBIT_APP, "gzb", v, sizeof v)) bias = (float)atof(v);
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);               // already open underneath: start again from the face, not a second copy
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}
static void on_lock(void) { if (imuH >= 0) { fig_imu_stop(imuH); imuH = -1; } }

extern const fig_app_icon_t ORBIT_ICON;   // orbit_icon.c (tools/gen-app-icons.py, design/round-shell/icons/orbit.svg)
const fig_app_t ORBIT_APP = { .icon_image = &ORBIT_ICON,
    .id = "orbit", .name = "Orbit", .icon = FIG_ICON_TARGET, .seed = 0x9BC2E5,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .on_lock = on_lock,
};
