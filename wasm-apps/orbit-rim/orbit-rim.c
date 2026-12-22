// Orbit as an installable app: a ball flies inside the glass, you guard the rim with a paddle, an arc you turn round it.
//   the crown (or the knob)   turns the paddle, 15 degrees a click; or a finger dragged round the rim
//   a tap                     slows time for 1.5 s; it charges again over 6 s (the ring round the score)
//   a ball saved              1 point, and the ball a little faster
//   a gem                     flown through: amber 5 points; blue a bonus (a wider paddle, two paddles, two balls); green
//                             a life back
//   a ball lost               a red mark on the rim; the last one in play costs a life of three
// Before a round it plays itself. The best score is its setting "best". (Its id isn't the built-in one's: the store has
// another app called orbit.)
#include "../util.h"

FIG_APP("orbit-rim", "Orbit", "9BC2E5", "target");
FIG_ICON("orbit-rim.icon");

#define C 233.0f
#define PI 3.14159265f
#define RIM 206.0f                 // the paddle's radius (its middle), its thickness
#define PAD 14.0f
#define BALL 11.0f
#define GEM 14.0f
#define OUT (RIM - PAD / 2 - BALL)
#define LOST 236.0f                // past this the ball is gone

enum { READY, PLAY, OVER };
static int state, score, best, lives, demo;
static float padA, padT, padHalf = 0.42f;      // the paddle's angle (0 at 12 o'clock, clockwise), where it's going, half its length
typedef struct { int on; float x, y, vx, vy, wait, tx[3], ty[3]; } ball_t;   // tx, ty: its trail
static ball_t B[2];
enum { POINTS, WIDE, TWIN, SPLIT, LIFE };
static struct { int on, kind; float x, y, age; } gem;
static float slowT, charge = 1, wideT, twinT, flash, lostA, lostK, sparkA, sparkK, noteK, t;
static const char *note;
static spring_t scoreK = { 1, 1, 0 };
static float dragX, dragY;
static uint32_t rng = 0x9e3779b9u;

static float frand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (float)(rng & 0xFFFFFF) / 16777216.0f; }
static float wrap(float a) { while (a > PI) a -= 2 * PI; while (a < -PI) a += 2 * PI; return a; }
static float len(float x, float y) { return sqrtf(x * x + y * y); }
static int paddles(void) { return twinT > 0 ? 2 : 1; }
static float half(void) { return padHalf * (wideT > 0 ? 1.6f : 1); }
static void fade(float *v, float by) { if (*v > 0 && (*v -= by) < 0) *v = 0; }
static void pop(float k) { scoreK.v = k; scoreK.sp = 0; scoreK.to = 1; }

static void serve(ball_t *b, float wait)
{
    float a = frand() * 2 * PI, sp = fminf(260, 140 + score * 2.5f);
    *b = (ball_t){ .on = 1, .vx = sinf(a) * sp, .vy = -cosf(a) * sp, .wait = wait };
}
static void place_gem(void)
{
    float a = frand() * 2 * PI, r = 40 + frand() * 110, k = frand();
    gem.on = 1; gem.x = sinf(a) * r; gem.y = -cosf(a) * r; gem.age = 0; gem.kind = POINTS;
    if (score < 6) return;                                       // (the first points: only amber ones)
    if (k < 0.20f) gem.kind = WIDE;
    else if (k < 0.36f) gem.kind = TWIN;
    else if (k < 0.52f && score >= 12 && !(B[0].on && B[1].on)) gem.kind = SPLIT;
    else if (k < 0.60f && lives < 3) gem.kind = LIFE;
}
static void turn(ball_t *b, float an, float k)
{
    float c = cosf(an) * k, s = sinf(an) * k, vx = b->vx;
    b->vx = vx * c - b->vy * s; b->vy = vx * s + b->vy * c;
}
static void collect(ball_t *b)
{
    static const char *const NAME[] = { "+5", "Wider paddle", "Two paddles", "Two balls", "Extra life" };
    gem.on = 0; pop(1.25f); fig_sfx(FIG_SFX_SUCCESS);
    if (gem.kind == POINTS) score += 5;
    else if (gem.kind == WIDE) wideT = 12;
    else if (gem.kind == TWIN) twinT = fmaxf(twinT, 12);
    else if (gem.kind == LIFE) { if (lives < 3) lives++; }
    else {                                                      // the ball in two, a little slower, 50 degrees apart
        ball_t *o = &B[b == &B[0]];
        if (!o->on) { *o = *b; turn(o, 0.44f, 0.9f); turn(b, -0.44f, 0.9f); }
        twinT = fmaxf(twinT, 15);
    }
    note = NAME[gem.kind]; noteK = 1;
}
static void begin(void)
{
    demo = 0; state = PLAY; score = 0; lives = 3; charge = 1; padHalf = 0.42f;
    slowT = wideT = twinT = noteK = lostK = 0;
    rng ^= (uint32_t)(int64_t)(fig_now() * 1000); if (!rng) rng = 1;
    B[1].on = 0; gem.on = 0;
    serve(&B[0], 0.8f);
    fig_edge_button("", 0, 0); fig_keep_on(1); fig_sfx(FIG_SFX_START);
}
static void lose(ball_t *b)
{
    b->on = 0;
    if (state != PLAY) return;                                  // (the demo's)
    lostA = atan2f(b->x, -b->y); lostK = 1;
    fig_sfx(FIG_SFX_FAILURE);
    if (B[0].on || B[1].on) return;                             // (the other ball plays on)
    if (--lives > 0) { serve(&B[0], 1); return; }
    state = OVER;
    if (score > best) { best = score; save_int("best", best); }
    fig_edge_button(FIG_S("Again"), 0); fig_keep_on(0);
}
static void ball_step(ball_t *b, float dt)
{
    if (b->wait > 0) { b->wait -= dt; return; }
    b->x += b->vx * dt; b->y += b->vy * dt;
    float r = len(b->x, b->y);
    if (gem.on && len(b->x - gem.x, b->y - gem.y) < BALL + GEM) collect(b);
    if (r >= OUT && r < OUT + 14 && b->x * b->vx + b->y * b->vy > 0) {
        float a = atan2f(b->x, -b->y), off = 0, reach = half() + (BALL + PAD * 0.6f) / RIM;
        int hit = 0;
        for (int p = 0; p < paddles() && !hit; p++) { off = wrap(a - padA - p * PI); hit = fabsf(off) <= reach; }
        if (hit) {                                              // reflected off the rim, steered by where it hit
            float nx = b->x / r, ny = b->y / r, dot = b->vx * nx + b->vy * ny;
            b->vx -= 2 * dot * nx; b->vy -= 2 * dot * ny;
            float sp = len(b->vx, b->vy), st = off / reach * 0.55f;
            b->vx -= ny * sp * st; b->vy += nx * sp * st;
            float k = fminf(290, sp * 1.025f) / len(b->vx, b->vy);
            b->vx *= k; b->vy *= k;
            b->x = nx * (OUT - 1); b->y = ny * (OUT - 1);
            score++; flash = 1; sparkA = a; sparkK = 1;
            if (state != PLAY) return;                          // (the demo: no sound, no gems)
            pop(1.15f); fig_sfx(FIG_SFX_CLICK);
            padHalf = fmaxf(0.26f, 0.42f - score * 0.004f);
            if (!gem.on && frand() < 0.4f) place_gem();
        }
    }
    if (r > LOST) lose(b);
}
static float exit_angle(const ball_t *b)                        // where it will reach the rim (the demo's paddle)
{
    float vv = b->vx * b->vx + b->vy * b->vy, pv = b->x * b->vx + b->y * b->vy;
    float d = pv * pv - vv * (b->x * b->x + b->y * b->y - OUT * OUT), u = vv > 0 && d > 0 ? (sqrtf(d) - pv) / vv : 0;
    return atan2f(b->x + b->vx * u, -(b->y + b->vy * u));
}

FIG_EXPORT(enter) void enter(void)
{
    best = load_int("best", 0, 0, 100000000);
    if (state == PLAY) state = READY;                           // back in: a fresh round on a tap
    demo = 0;
    if (state == OVER) fig_edge_button(FIG_S("Again"), 0); else fig_edge_button("", 0, 0);
    fig_keep_on(0);
    fig_swipe_content(1);
}

FIG_EXPORT(step) void step(float dt)
{
    if (dt > 0.1f) dt = 0.1f;
    t += dt;
    spring(&scoreK, dt, 800, 0.6f);
    float d = wrap(padT - padA);
    padA = fabsf(d) < 0.002f ? padT : wrap(padA + d * (1 - expf(-dt * 40)));
    fade(&flash, dt * 3); fade(&lostK, dt * 1.2f); fade(&noteK, dt / 1.8f); fade(&sparkK, dt * 2.5f);
    for (int i = 0; i < 2; i++) {
        for (int k = 2; k > 0; k--) { B[i].tx[k] = B[i].tx[k - 1]; B[i].ty[k] = B[i].ty[k - 1]; }
        B[i].tx[0] = B[i].x; B[i].ty[0] = B[i].y;
    }
    if (state == READY) {                                       // the demo: the paddle follows the ball, not quite perfectly
        if (!demo) { demo = 1; score = 0; padHalf = 0.42f; wideT = twinT = 0; B[1].on = 0; gem.on = 0; serve(&B[0], 0.5f); }
        if (B[0].on && B[0].wait <= 0) padT = exit_angle(&B[0]) + 0.12f * sinf(t * 1.7f);
        for (int s = 0; s < 4 && B[0].on; s++) ball_step(&B[0], dt / 4);
        if (!B[0].on || score > 30) { score = 0; serve(&B[0], 0.6f); }
        return;
    }
    if (state != PLAY) return;
    if (slowT > 0) slowT -= dt; else if (charge < 1) charge = fminf(1, charge + dt / 6);
    fade(&wideT, dt); fade(&twinT, dt);
    float k = slowT > 0 ? 0.35f : 1;
    for (int s = 0; s < 4; s++) for (int i = 0; i < 2; i++) if (B[i].on) ball_step(&B[i], dt * k / 4);
    if (gem.on && (gem.age += dt) > 9) gem.on = 0;              // a gem left alone goes
}

static void gem_draw(void)                                      // its colour and mark say what it gives
{
    float x = C + gem.x, y = C + gem.y;
    int c = gem.kind == POINTS ? FIG_C_TERTIARY : gem.kind == LIFE ? FIG_C_SUCCESS : FIG_C_INFO;
    fig_arc(x, y, GEM, 3, 0, 360, c, 1);
    if (gem.kind == POINTS) fig_fill_circle(x, y, GEM * 0.45f, c, 1);
    else if (gem.kind == WIDE) fig_line(x - 7, y, x + 7, y, 4, c, 1);
    else if (gem.kind == TWIN) { fig_arc(x, y, 6, 3, -136, -44, c, 1); fig_arc(x, y, 6, 3, 44, 136, c, 1); }
    else if (gem.kind == SPLIT) { fig_fill_circle(x - 4, y, 3, c, 1); fig_fill_circle(x + 4, y, 3, c, 1); }
    else { fig_line(x - 6, y, x + 6, y, 3, c, 1); fig_line(x, y - 6, x, y + 6, 3, c, 1); }
}

FIG_EXPORT(draw) void draw(void)
{
    char b[24];
    const float deg = 180 / PI;
    fig_arc(C, C, RIM, PAD, 0, 360, FIG_C_SURFACE_CONTAINER, 1);
    if (state == READY) {
        fig_text(FIG_T_TITLE_LARGE, FIG_S("Orbit"), C, 112, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
        if (best) {
            fig_text(FIG_T_LABEL_SMALL, FIG_S("BEST"), C, 172, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
            fig_text(FIG_T_NUMERAL_MEDIUM, b, putn(b, 0, best), C, C, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
        }
        fig_text(FIG_T_BODY_MEDIUM, FIG_S("Turn the crown to guard"), C, 286, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        fig_text(FIG_T_BODY_MEDIUM, FIG_S("the rim. Tap to start"), C, 318, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    }
    if (state == PLAY) {
        float ch = ceilf((slowT > 0 ? slowT / 1.5f : charge) * 24) / 24;   // the slow-down's charge round the score, in steps
        fig_arc(C, C, 80, 3, 0, 360, FIG_C_SURFACE_CONTAINER, 1);
        if (ch > 0) fig_arc(C, C, 80, 3, -90, -90 + 360 * ch, slowT > 0 ? FIG_C_TERTIARY : FIG_C_ON_SURFACE_VARIANT, slowT > 0 ? 1 : charge >= 1 ? 0.55f : 0.32f);
        for (int i = 0; i < 3; i++) fig_fill_circle(C + (i - 1) * 14, C - 62, 4, i < lives ? FIG_C_ON_SURFACE_VARIANT : FIG_C_SURFACE_CONTAINER, 1);
        fig_text(FIG_T_NUMERAL_MEDIUM, b, putn(b, 0, score), C, C, FIG_ALIGN_MIDDLE, FIG_C_SURFACE_CONTAINER_HIGH, 1);
        if (scoreK.v > 1.01f) fig_text(FIG_T_NUMERAL_MEDIUM, b, putn(b, 0, score), C, C, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, fminf(1, (scoreK.v - 1) * 4));
        if (gem.on && !(gem.age > 7 && (int)(gem.age * 4) % 2)) gem_draw();
        if (noteK > 0) fig_text(FIG_T_LABEL_MEDIUM, note, LEN(note), C, C + 106, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, fminf(1, noteK * 3));
        if (lostK > 0) fig_arc(C, C, RIM, PAD, lostA * deg - 101, lostA * deg - 79, FIG_C_ERROR, lostK * 0.8f);
        if (sparkK > 0) for (int r = -2; r <= 2; r++) {         // the save's spark: short rays in from the rim
            float a = sparkA + r * 0.09f - PI / 2, r0 = RIM - 4, r1 = r0 - (12 + 26 * (1 - sparkK)) * (r ? 1 : 1.3f);
            fig_line(C + r0 * cosf(a), C + r0 * sinf(a), C + r1 * cosf(a), C + r1 * sinf(a), 3, FIG_C_PRIMARY_CONTAINER, sparkK);
        }
    }
    if (state == OVER) {
        fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Game over"), C, 110, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        fig_text(FIG_T_NUMERAL_MEDIUM, b, putn(b, 0, score), C, C - 10, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
        if (score && score >= best) fig_text(FIG_T_BODY_MEDIUM, FIG_S("New best"), C, 290, FIG_ALIGN_CENTER, FIG_C_TERTIARY, 1);
        else fig_text(FIG_T_BODY_MEDIUM, b, putn(b, put(b, 0, "Best "), best), C, 290, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        return;
    }
    for (int p = 0; p < paddles(); p++) {                       // the paddles, lighter for a moment at a save; a bonus blinks at its end
        float m = (padA + p * PI) * deg - 90, h = half() * deg, lt = p ? twinT : wideT, a = lt > 0 && lt < 2 && (int)(lt * 6) % 2 ? 0.45f : 1;
        fig_arc(C, C, RIM, PAD + 10, m - h, m + h, FIG_C_PRIMARY, a * (0.18f + 0.25f * flash));
        fig_arc(C, C, RIM, PAD, m - h, m + h, FIG_C_PRIMARY, a);
        if (flash > 0) fig_arc(C, C, RIM, PAD, m - h, m + h, FIG_C_ON_SURFACE, a * 0.6f * flash);
    }
    for (int i = 0; i < 2; i++) {
        const ball_t *q = &B[i];
        if (!q->on || (state == READY && q->wait > 0)) continue;
        if (state == READY) { fig_fill_circle(C + q->x, C + q->y, BALL, FIG_C_ON_SURFACE_VARIANT, 0.6f); continue; }
        if (q->wait > 0) { float g = fmaxf(0.15f, fminf(1, 1 - q->wait)); fig_fill_circle(C, C, BALL * g, FIG_C_ON_SURFACE, g); continue; }
        for (int k = 2; k >= 0; k--) fig_fill_circle(C + q->tx[k], C + q->ty[k], BALL * (0.85f - k * 0.18f), FIG_C_ON_SURFACE_VARIANT, 0.28f - k * 0.08f);
        fig_fill_circle(C + q->x, C + q->y, BALL, slowT > 0 ? FIG_C_TERTIARY : FIG_C_ON_SURFACE, 1);
    }
}

FIG_EXPORT(rotary) int rotary(int d) { if (state != PLAY) return 0; padT = wrap(padT + d * (2 * PI / 24)); return 1; }
FIG_EXPORT(press) void press(float x, float y, int down) { if (down) { dragX = x; dragY = y; } }
FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    (void)phase; (void)axis; (void)v;
    float x = dragX + dx - C, y = dragY + dy - C;
    if (state == PLAY && x * x + y * y > 60 * 60) padT = atan2f(x, -y);
    return 1;
}
FIG_EXPORT(tap) void tap(float x, float y)
{
    (void)x; (void)y;
    if (state != PLAY) { begin(); return; }
    if (charge >= 1 && slowT <= 0) { slowT = 1.5f; charge = 0; fig_sfx(FIG_SFX_CLICK); }
}
FIG_EXPORT(edge_tap) void edge_tap(void) { begin(); }
