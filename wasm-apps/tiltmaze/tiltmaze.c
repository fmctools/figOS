// Tilt Maze as an installable app: roll a ball through a round maze by tilting the watch, into the hole at the centre.
// A theta maze (rings cut into cells) carved by a depth-first search, the same each time for a level, so its best time
// means something; 240 physics steps a second. The built-in one's id and settings, so levels and best times carry over:
// tmz.lvl, tmz.dif (0 Easy, 1 Normal, 2 Hard), tmz.zx, tmz.zy (held "level", g x 1000), tmz.b<d>.<level> (centiseconds).
// The top bar's blind: Restart, the difficulty, Calibrate (the way you hold it now is level from then on).
#include <stdint.h>
#include "../util.h"

FIG_APP("tiltmaze", "Tilt Maze", "9BC2E5", "grid");
FIG_ICON("tiltmaze.icon");
typedef _Bool bool;
#define true 1
#define false 0

#define C 233.0f                           // the middle of the screen (px)
#define PI_F 3.14159265f
#define TAU (2 * PI_F)

// ===== the maze =====

#define R_OUT 176.0f                       // the outer wall's middle radius: clear of the top bar's band (185)
#define WALL 5.0f                          // wall thickness (round caps)
#define MAXR 6                             // rings at most
#define MAXC 64                            // cells in a ring at most
#define MAXW 300                           // walls (arcs and radial segments) at most

typedef struct { float r, a0, a1, x0, y0, x1, y1; } arc_t;   // an arc of radius r from a0 to a1 (radians, a1 > a0; 0 at 3
                                                            // o'clock, clockwise), and its ends (px)
typedef struct { float a, r0, r1, ca, sa; } radial_t;       // a radial segment at angle a from r0 to r1; cos a, sin a

typedef struct {
    int n;                                 // rings (1…n; ring 0 is the goal)
    float r0, w, ball;                     // the goal's radius, a ring's width, the ball's radius
    int cnt[MAXR + 1];                     // cells in each ring
    uint8_t inner[MAXR + 1][MAXC];         // a wall on the cell's inner side (toward ring i − 1)
    uint8_t ccw[MAXR + 1][MAXC];           // a wall on its counter-clockwise side (the radial at its start angle)
    int entrance;                          // the ring-1 cell open to the goal
    int start;                             // the start cell (ring n)
    int narc, nrad;
    arc_t arc[MAXW];
    radial_t rad[MAXW];
    int16_t stack[MAXR * MAXC];            // the carving's stack; then the path search's queue
    int16_t dist[MAXR + 1][MAXC];
    uint8_t seen[MAXR + 1][MAXC];          // the carving's visited cells
} maze_t;

static maze_t maze, *const M = &maze;

static uint32_t rng;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static float ring_in(int i) { return M->r0 + (i - 1) * M->w; }     // ring i's inner radius
static float cell_a0(int i, int j) { return j * TAU / M->cnt[i] - PI_F / 2; }   // from 12 o'clock
static int parent(int i, int j) { return j * M->cnt[i - 1] / M->cnt[i]; }

/// The neighbours of cell (i, j) that the carving may open: up to 2 + 1 + 2.
static int neighbours(int i, int j, int *ni, int *nj)
{
    int k = 0, c = M->cnt[i];
    ni[k] = i; nj[k++] = (j + 1) % c;
    ni[k] = i; nj[k++] = (j + c - 1) % c;
    if (i > 1) { ni[k] = i - 1; nj[k++] = parent(i, j); }
    if (i < M->n) {
        int q = M->cnt[i + 1] / c;
        for (int t = 0; t < q; t++) { ni[k] = i + 1; nj[k++] = j * q + t; }
    }
    return k;
}

/// The wall between (i, j) and its neighbour (p, q), as a pointer into the wall flags.
static uint8_t *wall_between(int i, int j, int p, int q)
{
    if (p == i) {
        int c = M->cnt[i];
        return q == (j + 1) % c ? &M->ccw[i][q] : &M->ccw[i][j];
    }
    return p < i ? &M->inner[i][j] : &M->inner[p][q];
}

static bool open_between(int i, int j, int p, int q) { return !*wall_between(i, j, p, q); }

/// How far each cell is from (si, sj) along the maze (breadth first).
static void distances(int si, int sj)
{
    for (int i = 0; i <= MAXR; i++) for (int j = 0; j < MAXC; j++) M->dist[i][j] = -1;
    int h = 0, t = 0;
    M->dist[si][sj] = 0;
    M->stack[t++] = (int16_t)(si * MAXC + sj);
    while (h < t) {
        int i = M->stack[h] / MAXC, j = M->stack[h] % MAXC;
        h++;
        int ni[5], nj[5], k = neighbours(i, j, ni, nj);
        for (int e = 0; e < k; e++)
            if (M->dist[ni[e]][nj[e]] < 0 && open_between(i, j, ni[e], nj[e])) {
                M->dist[ni[e]][nj[e]] = (int16_t)(M->dist[i][j] + 1);
                M->stack[t++] = (int16_t)(ni[e] * MAXC + nj[e]);
            }
    }
}

/// Runs of walls along each ring boundary as arcs, and each radial wall, for drawing and for collisions.
static void build_walls(void)
{
    M->narc = M->nrad = 0;
    for (int i = 1; i <= M->n + 1; i++) {
        float r = i <= M->n ? ring_in(i) : R_OUT;
        if (i > M->n) { M->arc[M->narc++] = (arc_t){ .r = r, .a0 = 0, .a1 = TAU }; continue; }   // the outer wall, whole
        int c = M->cnt[i], gap = -1;
        for (int j = 0; j < c; j++) if (!M->inner[i][j]) { gap = j; break; }
        if (gap < 0) { M->arc[M->narc++] = (arc_t){ .r = r, .a0 = 0, .a1 = TAU }; continue; }
        // from the first gap round: each run of walls is one arc
        int run = -1;
        for (int s = 1; s <= c; s++) {
            int j = (gap + s) % c;
            bool w = M->inner[i][j] && s < c;
            if (w && run < 0) run = gap + s;
            if (!w && run >= 0) {
                float a0 = run * TAU / c - PI_F / 2, a1 = (gap + s) * TAU / c - PI_F / 2;
                if (M->narc < MAXW) M->arc[M->narc++] = (arc_t){ .r = r, .a0 = a0, .a1 = a1 };
                run = -1;
            }
        }
    }
    for (int i = 1; i <= M->n; i++)
        for (int j = 0; j < M->cnt[i]; j++)
            if (M->ccw[i][j] && M->nrad < MAXW) {
                float a = cell_a0(i, j);
                M->rad[M->nrad++] = (radial_t){ a, ring_in(i), ring_in(i) + M->w, cosf(a), sinf(a) };
            }
    for (int k = 0; k < M->narc; k++) {           // the ends, once (the collisions use them every substep)
        arc_t *w = &M->arc[k];
        w->x0 = C + w->r * cosf(w->a0); w->y0 = C + w->r * sinf(w->a0);
        w->x1 = C + w->r * cosf(w->a1); w->y1 = C + w->r * sinf(w->a1);
    }
}

static const int RINGS[3][2] = { { 3, 4 }, { 4, 5 }, { 5, 6 } };   // Easy, Normal, Hard: rings at level 1 and at most

static void generate(int diff, int level)
{
    memset(M, 0, sizeof *M);
    int n = RINGS[diff][0] + (level - 1) / 3;
    if (n > RINGS[diff][1]) n = RINGS[diff][1];
    M->n = n;
    // the goal's radius and the rings' width; the ball a third of a ring, 7…11 px
    M->r0 = 30 + 2.0f * (MAXR - n);
    M->w = (R_OUT - M->r0) / n;
    M->ball = fminf(11, fmaxf(7, M->w * 0.3f));
    // cells: as many as keep each cell's inner arc a ball and a wall wider than the ball's diameter; a ring doubles its
    // cells when they'd be over twice that long (later levels make them shorter: more turns)
    float minArc = 2 * M->ball + WALL + 10 - fminf(4, (level - 1) * 0.5f);
    M->cnt[0] = 1;
    int c = (int)(TAU * M->r0 / minArc);
    if (c < 4) c = 4;
    M->cnt[1] = c;
    for (int i = 2; i <= n; i++) {
        M->cnt[i] = M->cnt[i - 1];
        if (TAU * ring_in(i) / M->cnt[i] >= 2 * minArc * 1.15f && M->cnt[i] * 2 <= MAXC) M->cnt[i] *= 2;
    }
    for (int i = 1; i <= n; i++) for (int j = 0; j < M->cnt[i]; j++) M->inner[i][j] = M->ccw[i][j] = 1;
    M->inner[0][0] = 1;
    rng = 0x9E3779B9u ^ (uint32_t)(diff * 7919 + level * 104729);
    for (int k = 0; k < 8; k++) rnd();
    // the start: the outer ring's cell at 6 o'clock; carve from it
    M->start = M->cnt[n] / 2;
    uint8_t (*seen)[MAXC] = M->seen;      // (zeroed with the maze)
    int sp = 0;
    M->stack[sp++] = (int16_t)(n * MAXC + M->start);
    seen[n][M->start] = 1;
    while (sp) {
        int i = M->stack[sp - 1] / MAXC, j = M->stack[sp - 1] % MAXC;
        int ni[5], nj[5], k = neighbours(i, j, ni, nj), free_[5], nf = 0;
        for (int e = 0; e < k; e++) if (!seen[ni[e]][nj[e]]) free_[nf++] = e;
        if (!nf) { sp--; continue; }
        int e = free_[rnd() % nf];
        *wall_between(i, j, ni[e], nj[e]) = 0;
        seen[ni[e]][nj[e]] = 1;
        M->stack[sp++] = (int16_t)(ni[e] * MAXC + nj[e]);
    }
    // the goal opens onto the ring-1 cell farthest from the start along the maze
    distances(n, M->start);
    int far = 0;
    for (int j = 0; j < M->cnt[1]; j++) if (M->dist[1][j] > M->dist[1][far]) far = j;
    M->entrance = far;
    M->inner[1][far] = 0;
    build_walls();
}

// ===== the game =====

static const char *const DIFF[3] = { "Easy", "Normal", "Hard" };
static int diff, level;
static float zx, zy, acc[3];               // the calibration (g); the last reading
static int have;
enum { PLAY, SINKING, DONE };
static int state;
static float bx, by, vx, vy;               // the ball (px, px/s)
static int moved, bestCs, newBest;         // the clock runs from the ball's first move
static float elapsed;
static spring_t sx, sy, sk, done;          // the ball dropping into the hole; the result over the dimmed maze
static double lastClick;

static const char *best_key(void)
{
    static char k[16];
    int n = putn(k, 0, 0);
    n = putn(k, put(k, 0, "tmz.b"), diff);
    n = putn(k, put(k, n, "."), level);
    k[n] = 0;
    return k;
}
static void bar(void) { char b[16]; fig_top_bar(b, putn(b, put(b, 0, "Level "), level), 0, 0); }
static void start_level(void)
{
    generate(diff, level);
    int n = M->n;
    float a = cell_a0(n, M->start) + PI_F / M->cnt[n], r = ring_in(n) + M->w / 2;
    bx = C + r * cosf(a); by = C + r * sinf(a); vx = vy = 0;
    state = PLAY; moved = newBest = 0; elapsed = 0;
    done = (spring_t){ 0, 0, 0 };
    bestCs = load_int(best_key(), 0, 0, 100000000);
    fig_edge_button("", 0, 0);
    bar();
}
static void reach_goal(void)
{
    state = SINKING;
    sx = (spring_t){ bx, C, 0 }; sy = (spring_t){ by, C, 0 }; sk = (spring_t){ 1, 0.7f, 0 };
    int cs = (int)(elapsed * 100 + 0.5f);
    newBest = !bestCs || cs < bestCs;
    if (newBest) save_int(best_key(), cs);
    fig_sfx(FIG_SFX_SUCCESS); fig_vibrate(60, 0.6f);
}

// ----- physics -----

#define G_PX 2300.0f                       // px/s² for 1 g along the glass (2026-10-19: 1100 felt like a ping-pong ball)
#define ROLL 20.0f                         // rolling friction, px/s²
#define DRAG 0.22f                         // air and spin, 1/s: low, so the ball carries its momentum
#define STATIC_A 45.0f                     // below this push (px/s²) a still ball stays still
#define VMAX 1400.0f
#define BOUNCE 0.3f
#define WALL_GRIP 1.5f                      // friction along a wall the ball touches, 1/s
#define PHYS_DT (1.0f / 240)                 // the physics' step (s): at VMAX a step moves under 6 px, so it never tunnels a wall

/// Pushes the ball out of one wall point/segment contact along n (unit), penetration pen; returns the impact speed.
static float contact(float nx, float ny, float pen)
{
    bx += nx * pen; by += ny * pen;
    float vn = vx * nx + vy * ny;
    if (vn >= 0) return 0;
    vx -= (1 + BOUNCE) * vn * nx; vy -= (1 + BOUNCE) * vn * ny;
    // a little grip along the wall, per second of contact (it was 8 % a physics step: at 240 steps a second the ball
    // stuck to walls as if glued; 2026-10-19). WALL_GRIP 1/s: a ball rolling along a wall keeps ~85 % of its
    // speed after a tenth of a second, like rolling on the floor.
    float tx = -ny, ty = nx, vt = vx * tx + vy * ty, k = WALL_GRIP * PHYS_DT;
    vx -= k * vt * tx; vy -= k * vt * ty;
    return -vn;
}

static float near_point(float px, float py, float reach)
{
    float dx = bx - px, dy = by - py, d2 = dx * dx + dy * dy;
    if (d2 >= reach * reach || d2 < 1e-6f) return 0;
    float d = sqrtf(d2);
    return contact(dx / d, dy / d, reach - d);
}

static bool angle_in(float a, float a0, float a1)       // a in [a0, a1] (mod 2π)?
{
    float d = a - a0;
    d -= TAU * floorf(d / TAU);
    return d <= a1 - a0;
}

static float collide(void)
{
    float hit = 0, reach = M->ball + WALL / 2;
    float dx = bx - C, dy = by - C, r = sqrtf(dx * dx + dy * dy), a = 0;
    bool haveA = false;
#define MOVED() do { dx = bx - C; dy = by - C; r = sqrtf(dx * dx + dy * dy); haveA = false; } while (0)
    for (int k = 0; k < M->narc; k++) {
        const arc_t *w = &M->arc[k];
        if (fabsf(r - w->r) >= reach) continue;
        float h = 0;
        bool whole = w->a1 - w->a0 >= TAU - 1e-4f;
        if (!whole && !haveA) { a = atan2f(dy, dx); haveA = true; }
        if (whole || angle_in(a, w->a0, w->a1)) {
            float s = r > w->r ? 1 : -1, ux = dx / (r + 1e-6f), uy = dy / (r + 1e-6f);
            h = contact(s * ux, s * uy, reach - fabsf(r - w->r));
        } else {
            h = fmaxf(near_point(w->x0, w->y0, reach), near_point(w->x1, w->y1, reach));
        }
        if (h > 0 || bx - C != dx || by - C != dy) MOVED();
        hit = fmaxf(hit, h);
    }
    for (int k = 0; k < M->nrad; k++) {
        const radial_t *w = &M->rad[k];
        if (r < w->r0 - reach || r > w->r1 + reach) continue;
        // along the segment and across it
        float along = dx * w->ca + dy * w->sa, across = -dx * w->sa + dy * w->ca;
        if (fabsf(across) >= reach) continue;
        float h;
        if (along < w->r0) h = near_point(C + w->r0 * w->ca, C + w->r0 * w->sa, reach);
        else if (along > w->r1) h = near_point(C + w->r1 * w->ca, C + w->r1 * w->sa, reach);
        else {
            float s = across > 0 ? 1 : -1;
            h = contact(-w->sa * s, w->ca * s, reach - fabsf(across));
        }
        if (bx - C != dx || by - C != dy) MOVED();
        hit = fmaxf(hit, h);
    }
#undef MOVED
    return hit;
}

static void physics(float dt)
{
    if (dt > 0.05f) dt = 0.05f;
    // gravity in the glass's plane pulls toward the low side: the reading is the table's push, so the ball goes the
    // other way (x to 3 o'clock; the screen's y is down, the sensor's y is up)
    float tx = acc[0] - zx, ty = acc[1] - zy;
    float ax = -tx * G_PX, ay = ty * G_PX, push = sqrtf(ax * ax + ay * ay);
    float sp = sqrtf(vx * vx + vy * vy);
    if (sp < 6 && push < STATIC_A) { vx = vy = 0; return; }      // stays where it is
    int steps = 1 + (int)(sp * dt / (M->ball * 0.6f));   // under 0.6 ball radii a substep: never through a wall
    if (steps > 8) steps = 8;
    float h = dt / steps, hit = 0;
    for (int s = 0; s < steps; s++) {
        vx += ax * h; vy += ay * h;
        sp = sqrtf(vx * vx + vy * vy);
        if (sp > 0) {
            float slow = (ROLL + DRAG * sp) * h, k = sp > slow ? (sp - slow) / sp : 0;
            vx *= k; vy *= k; sp *= k;
        }
        if (sp > VMAX) { vx *= VMAX / sp; vy *= VMAX / sp; }
        bx += vx * h; by += vy * h;
        hit = fmaxf(hit, collide());
    }
    if (!moved && (fabsf(vx) + fabsf(vy)) > 20) moved = true;
    if (hit > 90 && fig_now() - lastClick > 0.08) { lastClick = fig_now(); fig_sfx(FIG_SFX_CLICK); }   // a hard hit
    float dx = bx - C, dy = by - C;
    if (dx * dx + dy * dy < (M->r0 - M->ball * 0.4f) * (M->r0 - M->ball * 0.4f)) reach_goal();
}

// ===== the screen =====

FIG_EXPORT(enter) void enter(void)
{
    int first = !level;
    zx = load_int("tmz.zx", 0, -2000, 2000) / 1000.0f; zy = load_int("tmz.zy", 0, -2000, 2000) / 1000.0f;
    if (first) { level = load_int("tmz.lvl", 1, 1, 9999); diff = load_int("tmz.dif", 1, 0, 2); start_level(); }
    else { bar(); if (state == DONE) fig_edge_button(FIG_S("Next level"), 0); }
    have = 0;
    fig_imu_start(60);
    fig_keep_on(1);
}

FIG_EXPORT(step) void step(float dt)
{
    static float left;
    if (fig_imu_get(acc, sizeof acc)) have = 1;
    if (state == PLAY && have) {
        left += dt > 0.1f ? 0.1f : dt;     // fixed steps, whatever the frame rate: the same tilt rolls it the same way
        for (; left >= PHYS_DT && state == PLAY; left -= PHYS_DT) {
            physics(PHYS_DT);
            if (moved && state == PLAY) elapsed += PHYS_DT;
        }
        if (state != PLAY) left = 0;
    } else if (state == SINKING) {
        spring(&sx, dt, 400, 1); spring(&sy, dt, 400, 1); spring(&sk, dt, 200, 1);
        bx = sx.v; by = sy.v;
        if (sk.v < 0.72f && fabsf(bx - C) < 0.5f && fabsf(by - C) < 0.5f) { state = DONE; done.to = 1; fig_edge_button(FIG_S("Next level"), 0); }
    }
    spring(&done, dt, 200, 1);
}

static int put_time(char *b, int n, int cs) { n = put(b, putn(b, n, cs / 6000), ":"); n = put(b, put2(b, n, cs / 100 % 60), "."); return putn(b, n, cs / 10 % 10); }

FIG_EXPORT(draw) void draw(void)
{
    float o = done.v, dim = 1 - 0.85f * o, hole = M->r0 - WALL / 2 - 3, deg = 180 / PI_F;
    fig_fill_circle(C, C, hole, state != PLAY ? FIG_C_SUCCESS : FIG_C_SUCCESS_CONTAINER, dim);
    if (state == PLAY) fig_fill_circle(C, C, hole * 0.45f, FIG_C_SUCCESS, dim);
    for (int i = 0; i < M->narc; i++) { const arc_t *w = &M->arc[i]; fig_arc(C, C, w->r, WALL, w->a0 * deg, w->a1 * deg, FIG_C_SEED, dim); }
    for (int i = 0; i < M->nrad; i++) {
        const radial_t *w = &M->rad[i];
        fig_line(C + w->r0 * w->ca, C + w->r0 * w->sa, C + w->r1 * w->ca, C + w->r1 * w->sa, WALL, FIG_C_SEED, dim);
    }
    if (state != DONE) {                   // an eighth of a pixel: the sensor's noise under that changes nothing
        float x = roundf(bx * 8) / 8, y = roundf(by * 8) / 8, r = M->ball * (state == PLAY ? 1 : sk.v);
        fig_fill_circle(x, y, r, FIG_C_TERTIARY, 1);
        fig_fill_circle(x - r * 0.32f, y - r * 0.36f, r * 0.3f, FIG_C_ON_TERTIARY, 0.25f);
    }
    if (o > 0.01f) {
        char b[32];
        fig_text(FIG_T_TITLE_MEDIUM, b, putn(b, put(b, 0, "Level "), level), C, 128, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, o);
        fig_text(FIG_T_NUMERAL_MEDIUM, b, put_time(b, 0, (int)(elapsed * 100 + 0.5f)), C, 170, FIG_ALIGN_CENTER, FIG_C_TERTIARY, o);
        if (newBest) fig_text(FIG_T_BODY_MEDIUM, FIG_S("New best"), C, 262, FIG_ALIGN_CENTER, FIG_C_SUCCESS, o);
        else fig_text(FIG_T_BODY_MEDIUM, b, put_time(b, put(b, 0, "Best "), bestCs), C, 262, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, o);
    }
}

FIG_EXPORT(edge_tap) void edge_tap(void) { level++; save_int("tmz.lvl", level); start_level(); fig_sfx(FIG_SFX_START); }

FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return 5; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    (void)m;
    static const char *const RINGS_S[3] = { "3 to 4 rings", "4 to 5 rings", "5 to 6 rings" };
    char b[24];
    if (i == 0) { fig_menu_row(FIG_S("Restart"), b, put(b, putn(b, put(b, 0, "Level "), level), " again"), FIG_I_RESTART); return FIG_ROW_ACTION; }
    if (i == 4) { fig_menu_row(FIG_S("Calibrate"), FIG_S("Zero the tilt"), FIG_I_CENTER); return FIG_ROW_ACTION | FIG_ROW_APART; }
    fig_menu_row(DIFF[i - 1], LEN(DIFF[i - 1]), RINGS_S[i - 1], LEN(RINGS_S[i - 1]), FIG_I_GRID);
    return FIG_ROW_CHOICE | (diff == i - 1 ? FIG_ROW_ON : 0) | (i == 1 ? FIG_ROW_APART : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    (void)m;
    if (i == 0) start_level();
    else if (i < 4) { if (diff != i - 1) { diff = i - 1; save_int("tmz.dif", diff); start_level(); } }
    else if (have) {
        zx = acc[0]; zy = acc[1];
        save_int("tmz.zx", (int)roundf(zx * 1000)); save_int("tmz.zy", (int)roundf(zy * 1000));
        fig_confirm(1, FIG_S("Calibrated"));
    } else fig_confirm(0, FIG_S("No reading"));
}
