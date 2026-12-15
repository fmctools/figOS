// Tilt Maze: roll a ball through a round maze by tilting the device, into the hole at the centre. figOS's reference app
// for a game driven by the IMU service and for a screen's moving part (API 1.9):
//   - the maze is a theta maze made for the round glass: concentric rings cut into cells (a ring splits its cells in
//     two when they get long), walls carved by a depth-first search from the start (the outer ring at 6 o'clock), the
//     goal's one opening put on the ring-1 cell farthest along the maze from the start. Each level is the same maze
//     every time (its seed is the difficulty and the level), so its best time means something; levels add rings and
//     cells (Easy 3 to 4 rings, Normal 4 to 5, Hard 5 to 6)
//   - physics from the IMU service: the ball accelerates along gravity's component in the glass's plane, with rolling
//     friction and a little drag, a static threshold (a ball on a level device stays put, and the screen rests), wall
//     collisions against arcs and radial segments as round-capped capsules with a soft bounce (restitution 0.35), a
//     click on a hard hit (louder the harder), substeps so it never passes through a wall
//   - the walls are still, so the maze is the screen's .draw and the ball its .draw_moving with its .moving_box: while
//     nothing else changes, the OS redraws and sends only the ball's box (this frame's and the last), and the panel
//     keeps the maze
//   - a timer per level (from the ball's first move to the hole), the best time per level and difficulty kept
//   - the top bar's blind button ("Level 3", no clock) opens the menu as a blind: Restart, Easy / Normal / Hard, Calibrate (the
//     way you hold it now is level from then on); at the goal the maze dims, the time and the best show, and Next level
//     is the screen's EdgeButton
//
// Settings keys: tmz.lvl (the level), tmz.dif (0 Easy, 1 Normal, 2 Hard), tmz.zx, tmz.zy (the calibration, g × 1000),
// tmz.b<d>.<level> (the best time, centiseconds).
#include "tiltmaze.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "figos.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "tiltmaze";

#define C 233.0f                           // the middle of the screen (px)
#define PI_F 3.14159265f
#define TAU (2 * PI_F)

// ===== the maze =====

#define R_OUT 176.0f                       // the outer wall's middle radius: clear of the top bar's band (185)
#define WALL 5.0f                          // wall thickness (round caps)
#define MAXR 6                             // rings at most
#define MAXC 64                            // cells in a ring at most
#define MAXW 512                           // walls (arcs and radial segments) at most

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

static maze_t *M;                          // PSRAM (static RAM is internal, which Wi-Fi needs)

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

enum { DIFF_EASY, DIFF_NORMAL, DIFF_HARD };
static const char *const DIFF_NAME[3] = { "Easy", "Normal", "Hard" };
static int diff = DIFF_NORMAL, level = 1;
static float zx, zy;                       // the calibration: gravity's x and y when held "level" (g)

enum { PLAY, SINKING, DONE };
static int state;
static float bx, by, vx, vy;               // the ball (px, px/s)
static bool moved;                         // the clock runs from the ball's first move
static float elapsed;                      // s
static int bestCs;                         // this level's best (centiseconds; 0: none yet)
static bool newBest;
static fig_spring_t sinkX, sinkY, sinkK;       // the ball dropping into the hole: to the centre, shrinking
static fig_spring_t doneA;                     // the result's fade (the maze dims behind it)
static double lastClick;
static int imu = -1;
static fig_imu_t m;
static bool have;

static const fig_screen_t GAME;

static void best_key(char *k, size_t n) { snprintf(k, n, "tmz.b%d.%d", diff, level); }
static void load_best(void)
{
    char k[16], b[16];
    best_key(k, sizeof k);
    bestCs = fig_settings_get(&TILTMAZE_APP, k, b, sizeof b) ? atoi(b) : 0;
}

static void place_start(void)
{
    int n = M->n;
    float a = cell_a0(n, M->start) + PI_F / M->cnt[n], r = ring_in(n) + M->w / 2;
    bx = C + r * cosf(a); by = C + r * sinf(a);
    vx = vy = 0;
}

static void start_level(void)
{
    generate(diff, level);
    place_start();
    state = PLAY; moved = false; elapsed = 0; newBest = false;
    fig_spring_init(&doneA, 0, FIG_SPRING_WEAR_DEFAULT_EFFECTS, 0.002f);
    load_best();
}

static void save_level(void)
{
    char b[12];
    snprintf(b, sizeof b, "%d", level); fig_settings_set(&TILTMAZE_APP, "tmz.lvl", b);
    snprintf(b, sizeof b, "%d", diff); fig_settings_set(&TILTMAZE_APP, "tmz.dif", b);
}

static void reach_goal(void)
{
    state = SINKING;
    fig_spring_init(&sinkX, bx, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.05f); fig_spring_to(&sinkX, C);
    fig_spring_init(&sinkY, by, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.05f); fig_spring_to(&sinkY, C);
    fig_spring_init(&sinkK, 1, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.002f); fig_spring_to(&sinkK, 0.7f);
    int cs = (int)(elapsed * 100 + 0.5f);
    newBest = !bestCs || cs < bestCs;
    if (newBest) {
        char k[16], b[16];
        best_key(k, sizeof k);
        snprintf(b, sizeof b, "%d", cs);
        fig_settings_set(&TILTMAZE_APP, k, b);
    }
    fig_sfx(FIG_SFX_SUCCESS);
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
    float tx = have ? m.ax - zx : 0, ty = have ? m.ay - zy : 0;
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
    if (hit > 70 && fig_now() - lastClick > 0.06) {               // a click on a hard hit, louder the harder
        lastClick = fig_now();
        fig_sfx_gain(FIG_SFX_CLICK, fminf(1.6f, 0.35f + hit / 400));
    }
    float dx = bx - C, dy = by - C;
    if (dx * dx + dy * dy < (M->r0 - M->ball * 0.4f) * (M->r0 - M->ball * 0.4f)) reach_goal();
}

// ===== the sensor: on while the game shows and the screen is on =====

static void sensor_follow(void)
{
    bool want = fig_nav_top() == &GAME && !fig_locked();
    if (want && imu < 0) { imu = fig_imu_start(&TILTMAZE_APP, 60, 6); have = false; }
    if (!want && imu >= 0) { fig_imu_stop(imu); imu = -1; have = false; }
    fig_screen_keep_on(&TILTMAZE_APP, want);             // playing (tilting, not touching): the screen stays on (API 1.18)
    if (imu >= 0 && fig_imu_get(imu, &m)) have = true;
}

static void on_frame(float dt) { (void)dt; if (M) sensor_follow(); }

// ===== the menu: Restart, Easy / Normal / Hard, Calibrate =====

static void calibrate(void)
{
    if (!have) { fig_confirm_show(false, "No reading", &TILTMAZE_APP); return; }
    zx = m.ax; zy = m.ay;
    char b[12];
    snprintf(b, sizeof b, "%d", (int)lroundf(zx * 1000)); fig_settings_set(&TILTMAZE_APP, "tmz.zx", b);
    snprintf(b, sizeof b, "%d", (int)lroundf(zy * 1000)); fig_settings_set(&TILTMAZE_APP, "tmz.zy", b);
    fig_confirm_show(true, "Calibrated", &TILTMAZE_APP);
    fig_sfx(FIG_SFX_SUCCESS);
}

static int menu_count(void) { return 5; }
static void menu_item(int i, fig_menu_item_t *o)
{
    static char sub[24];
    static const char *const DS[3] = { "3 to 4 rings", "4 to 5 rings", "5 to 6 rings" };
    if (i == 0) { snprintf(sub, sizeof sub, "Level %d again", level); o->label = "Restart"; o->sub = sub; o->icon = FIG_ICON_RESTART; o->kind = FIG_MENU_ACTION; }
    else if (i <= 3) { o->label = DIFF_NAME[i - 1]; o->sub = DS[i - 1]; o->icon = FIG_ICON_GRID; o->checked = diff == i - 1; o->apart = i == 1; }
    else { o->label = "Calibrate"; o->sub = "Zero the tilt"; o->icon = FIG_ICON_CENTER_FOCUS; o->kind = FIG_MENU_ACTION; o->apart = true; }
}
static void menu_pick(int i)
{
    if (i == 0) start_level();
    else if (i <= 3) {
        if (diff != i - 1) { diff = i - 1; save_level(); start_level(); }
    } else calibrate();
}
static int menu_version(void) { return diff * 1000 + level; }
static const fig_menu_t MENU = { .app = &TILTMAZE_APP, .title = "Tilt Maze",
                                 .count = menu_count, .item = menu_item, .pick = menu_pick, .version = menu_version };

/// The level as the top bar's blind button at 12 o'clock (no clock: not a time app); its blind: Restart, the difficulty,
/// Calibrate.
static fig_top_bar_t bar;
static const fig_top_bar_t *bar_now(void)
{
    static char label[16];
    snprintf(label, sizeof label, "Level %d", level);
    bar = (fig_top_bar_t){ .n = 1, .slot = {
        { .kind = FIG_SLOT_BLIND, .icon = -1, .label = label, .menu = &MENU } } };
    return &bar;
}

// ===== the screen =====

static void game_enter(void) { if (!M->n) start_level(); }

static void game_step(float dt)
{
    if (!M) return;
    bool paused = fig_menu_up() || fig_alert_up() || !have;
    if (state == PLAY && !paused) {
        // fixed steps of 1/120 s, whatever the frame rate: the same tilt rolls the ball the same way at 60, 30 or 20 fps
        // (and a scenario's run is the same whether its frames are recorded or skipped)
        static float acc;
        acc += dt > 0.1f ? 0.1f : dt;
        while (acc >= PHYS_DT && state == PLAY) {
            physics(PHYS_DT);
            if (moved && state == PLAY) elapsed += PHYS_DT;
            acc -= PHYS_DT;
        }
        if (state != PLAY) acc = 0;
    } else if (state == SINKING) {
        fig_spring_step(&sinkX, dt); fig_spring_step(&sinkY, dt); fig_spring_step(&sinkK, dt);
        bx = sinkX.value; by = sinkY.value;
        if (sinkK.value < 0.72f && fabsf(bx - C) < 0.5f && fabsf(by - C) < 0.5f) { state = DONE; fig_spring_to(&doneA, 1); }
    }
    fig_spring_step(&doneA, dt);
}

static fig_color_t dimmed(fig_color_t c, float d) { return (fig_color_t){ c.r * d, c.g * d, c.b * d }; }   // toward black, still opaque

/// Seconds as "0:42.3".
static void time_text(char *b, size_t n, int cs)
{
    snprintf(b, n, "%d:%02d.%d", cs / 6000, cs / 100 % 60, cs / 10 % 10);
}

// Colours: the walls are the game's art, in the scheme's seed (a strong sky blue); the goal is a meaning, done, in the
// semantic success green; the ball warm against them, in the tertiary amber.
static void game_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float o = doneA.value, dim = 1 - 0.85f * o, k = f->k;
    float cx = FIG_X(f, C), cy = FIG_Y(f, C);
    // the goal: a hole in success green, its rim brighter when the ball is in it
    bool in = state != PLAY;
    fig_circle(f, C, C, M->r0 - WALL / 2 - 3, dimmed(in ? th->success : th->successContainer, dim), a);
    if (!in) fig_circle(f, C, C, (M->r0 - WALL / 2 - 3) * 0.45f, dimmed(th->success, dim), a);
    fig_color_t wc = dimmed(th->seed, dim);
    for (int i = 0; i < M->narc; i++) {
        const arc_t *w = &M->arc[i];
        fig_gfx_arc(cx, cy, w->r * k, WALL * k, w->a0, w->a1, wc, a);
    }
    for (int i = 0; i < M->nrad; i++) {
        const radial_t *w = &M->rad[i];
        float c0 = w->ca, s0 = w->sa;
        fig_gfx_line(FIG_X(f, C + w->r0 * c0), FIG_Y(f, C + w->r0 * s0), FIG_X(f, C + w->r1 * c0), FIG_Y(f, C + w->r1 * s0), WALL * k,   // figos-lint: allow (through XX/YY and f->k)
                 wc, a);
    }
    if (o > 0.01f) {
        char t[16], s[24];
        snprintf(s, sizeof s, "Level %d", level);
        fig_text_c(&FIG_TYPE_TITLE_MEDIUM, s, f, C, 128, th->onSurface, a * o);
        time_text(t, sizeof t, (int)(elapsed * 100 + 0.5f));
        fig_text_c(&FIG_TYPE_NUMERAL_MEDIUM, t, f, C, 170, th->tertiary, a * o);
        if (newBest) snprintf(s, sizeof s, "New best");
        else { char bt[16]; time_text(bt, sizeof bt, bestCs); snprintf(s, sizeof s, "Best %s", bt); }
        fig_text_c(&FIG_TYPE_BODY_MEDIUM, s, f, C, 262, newBest ? th->success : th->onSurfaceVariant, a * o);
    }
}

/// The ball where it shows: an eighth of a pixel, so sensor noise under that doesn't change the frame.
static float qx(void) { return roundf(bx * 8) / 8; }
static float qy(void) { return roundf(by * 8) / 8; }
static float ball_r(void) { return M->ball * (state == PLAY ? 1 : sinkK.value); }

static void game_draw_moving(const fig_xf_t *f, float a)
{
    if (state == DONE) return;
    const fig_theme_t *th = fig_theme();
    float x = qx(), y = qy(), r = ball_r();
    fig_circle(f, x, y, r, th->tertiary, a);
    fig_circle(f, x - r * 0.32f, y - r * 0.36f, r * 0.3f, th->onTertiary, a * 0.25f);
}

static bool game_moving_box(int box[4])
{
    if (state == DONE || !M->n) return false;
    float x = qx(), y = qy(), r = ball_r() + 1;
    box[0] = (int)floorf(x - r); box[1] = (int)floorf(y - r); box[2] = (int)ceilf(x + r); box[3] = (int)ceilf(y + r);
    return true;
}

static const char *game_edge(int *icon, bool *tonal)
{
    if (state != DONE || doneA.value < 0.5f) return NULL;
    *icon = -1; *tonal = false;            // the label alone (an icon beside it wouldn't fit: fig_edge_layout)
    return "Next level";
}
static void game_edge_tap(void)
{
    level++;
    save_level();
    start_level();
    fig_sfx(FIG_SFX_START);
}

static const fig_screen_t GAME = { .name = "tiltmaze", .app = &TILTMAZE_APP, .enter = game_enter,
                                   .step = game_step, .draw = game_draw, .edge_action = game_edge,
                                   .edge_tap = game_edge_tap, .top_bar = bar_now, .draw_moving = game_draw_moving,
                                   .moving_box = game_moving_box };

// ===== the app =====

static void load_level(void)
{
    char b[16];
    int l = fig_settings_get(&TILTMAZE_APP, "tmz.lvl", b, sizeof b) && atoi(b) > 0 ? atoi(b) : 1;
    int d = fig_settings_get(&TILTMAZE_APP, "tmz.dif", b, sizeof b) ? atoi(b) % 3 : DIFF_NORMAL;
    if (l != level || d != diff) { level = l; diff = d; M->n = 0; }   // set from elsewhere (the console): a new maze
}

static void on_open(void)
{
    if (!M) return;
    load_level();
    if (fig_nav_has(&GAME)) fig_nav_jump(NULL);
    fig_nav_push(&GAME, FIG_ENTER_PUSH);
}
static void on_lock(void) { if (imu >= 0) { fig_imu_stop(imu); imu = -1; have = false; } }

// the console (the scenarios'): tiltmaze level N | diff 0…2 | near (the ball into the cell by the goal's opening; prints
// the accel that rolls it in) | ball X Y | info
static void cmd(const char *a0, const char *rest0)
{
    if (!M) return;
    // the board's console splits off the first word, the host harness doesn't: read the line either way
    char line[64], a[12] = "";
    snprintf(line, sizeof line, "%s %s", a0 ? a0 : "", rest0 ? rest0 : "");
    int used = 0;
    sscanf(line, " %11s %n", a, &used);
    const char *rest = line + used;
    if (!strcmp(a, "level") && rest) { level = atoi(rest) > 0 ? atoi(rest) : 1; save_level(); start_level(); }
    else if (!strcmp(a, "diff") && rest) { diff = atoi(rest) % 3; save_level(); start_level(); }
    else if (!strcmp(a, "near")) {
        if (!M->n) start_level();
        float an = cell_a0(1, M->entrance) + PI_F / M->cnt[1], r = ring_in(1) + M->w / 2;
        bx = C + r * cosf(an); by = C + r * sinf(an); vx = vy = 0; moved = true;
        ESP_LOGI(TAG, "near the goal: accel %.3f %.3f %.3f rolls it in", 0.3f * cosf(an), -0.3f * sinf(an), 0.954f);
    }
    else if (!strcmp(a, "ball") && rest) { float x, y; if (sscanf(rest, "%f %f", &x, &y) == 2) { bx = x; by = y; vx = vy = 0; } }
    else if (!strcmp(a, "info"))
        ESP_LOGI(TAG, "level %d diff %d rings %d cells %d…%d walls %d+%d ball %.1f,%.1f v %.0f,%.0f state %d t %.2f",
               level, diff, M->n, M->cnt[1], M->cnt[M->n], M->narc, M->nrad, bx, by, vx, vy, state, elapsed);
}

static void on_start(void)
{
    M = heap_caps_calloc(1, sizeof *M, MALLOC_CAP_SPIRAM);
    if (!M) return;
    char b[16];
    load_level();
    zx = fig_settings_get(&TILTMAZE_APP, "tmz.zx", b, sizeof b) ? atoi(b) / 1000.0f : 0;
    zy = fig_settings_get(&TILTMAZE_APP, "tmz.zy", b, sizeof b) ? atoi(b) / 1000.0f : 0;
    fig_console_add("tiltmaze", cmd);
}

extern const fig_app_icon_t TILTMAZE_ICON;   // tiltmaze_icon.c (tools/gen-app-icons.py, design/round-shell/icons/tiltmaze.svg)
const fig_app_t TILTMAZE_APP = {
    .needs = FIG_HW_IMU, /* left out on a board without a motion sensor */ .icon_image = &TILTMAZE_ICON,
    .id = "tiltmaze", .name = "Tilt Maze", .icon = FIG_ICON_GRID, .seed = 0x9BC2E5,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .on_lock = on_lock,
};
