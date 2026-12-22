// 2048 as an installable app (tools/wasm/figos_app.h): slide the tiles, two of the same number merge into their sum.
// The game follows Gabriele Cirulli's 2048 (MIT; README Credits). It keeps the built-in one's id and settings, so its
// best score and its game carry over: t48.best; t48.game (16 hex digits, each a power of two, then the score).
// The top button: New game, asked for once more on the EdgeButton while a game is on.
// Build: tools/wasm/build.sh wasm-apps/tiles/tiles.c   Install: bin/figos install wasm-apps/tiles/tiles.wasm
#include <math.h>
#include <string.h>
#include "figos_app.h"

FIG_APP("tiles", "2048", "F3AE07", "grid");
FIG_ICON("tiles.icon");

#define N 4
#define CELL 68.0f
#define GAP 8.0f
#define BOARD (N * CELL + (N - 1) * GAP)     // 296 px: every cell inside the glass
#define X0 (233 - BOARD / 2)
#define Y0 (233 - BOARD / 2 + 12)
#define CX(c) (X0 + (c) * (CELL + GAP) + CELL / 2)
#define CY(r) (Y0 + (r) * (CELL + GAP) + CELL / 2)

typedef struct { float v, to, sp; } spring_t;
static int spring(spring_t *s, float dt, float k, float damp)    // 1 while it moves
{
    if (s->v == s->to && !s->sp) return 0;
    for (int i = 0; i < 4; i++) { s->sp += (k * (s->to - s->v) - 2 * damp * sqrtf(k) * s->sp) * dt / 4; s->v += s->sp * dt / 4; }
    if (fabsf(s->to - s->v) < 0.002f && fabsf(s->sp) < 0.05f) { s->v = s->to; s->sp = 0; }
    return 1;
}

#define MAXT 32                              // live tiles (16) and tiles merging away (16)
typedef struct { int on, dying, exp, r, c, fr, fc, wait; spring_t pop; } tile_t;
static tile_t T[MAXT];
static signed char grid[N][N];               // tile index + 1 (0: empty)
static spring_t slide = { 1, 1, 0 }, fade;   // a move 0 → 1; the result over the board
static int score, best, shown, over, won, asking, started;
static double saveAt = -1, wonAt = -10, tick;
static uint32_t seed;

static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

static void new_tile(int r, int c, int e, int grow)
{
    for (int i = 0; i < MAXT; i++) if (!T[i].on) {
        T[i] = (tile_t){ .on = 1, .exp = e, .r = r, .c = c, .fr = r, .fc = c, .wait = grow, .pop = { grow ? 0 : 1, grow ? 0 : 1, 0 } };
        grid[r][c] = (signed char)(i + 1);
        return;
    }
}
static void spawn(void)
{
    int e[N * N], n = 0;
    for (int k = 0; k < N * N; k++) if (!grid[k / N][k % N]) e[n++] = k;
    if (!n) return;
    int k = e[rnd() % (uint32_t)n];
    new_tile(k / N, k % N, rnd() % 10 == 0 ? 2 : 1, 1);            // a 4 one time in ten, as the original
}
static int exp_at(int r, int c) { return r < N && c < N && grid[r][c] ? T[grid[r][c] - 1].exp : 0; }
static int moves_left(void)
{
    for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) {
        int e = exp_at(r, c);
        if (!e || e == exp_at(r, c + 1) || e == exp_at(r + 1, c)) return 1;
    }
    return 0;
}
static void clear(void) { memset(T, 0, sizeof T); memset(grid, 0, sizeof grid); slide = (spring_t){ 1, 1, 0 }; }

static void save(void)
{
    char b[40];
    for (int k = 0; k < 16; k++) b[k] = "0123456789abcdef"[exp_at(k / N, k % N) & 15];
    b[16] = ' ';
    fig_setting_set(FIG_S("t48.game"), b, 17 + fig_itoa(score, b + 17));
    fig_setting_set(FIG_S("t48.best"), b, fig_itoa(best, b));
    saveAt = -1;
}
static int num(const char *s, int n) { int v = 0; for (int i = 0; i < n && v < 100000000; i++) if (s[i] >= '0' && s[i] <= '9') v = v * 10 + s[i] - '0'; return v; }
static int load(void)
{
    char b[48];
    int n = fig_setting_get(FIG_S("t48.best"), b, sizeof b), tiles = 0;
    best = n > 0 && n <= (int)sizeof b ? num(b, n) : 0;
    n = fig_setting_get(FIG_S("t48.game"), b, sizeof b);
    if (n < 16 || n > (int)sizeof b) return 0;
    clear();
    for (int k = 0; k < 16; k++) {
        int e = b[k] >= '0' && b[k] <= '9' ? b[k] - '0' : b[k] >= 'a' && b[k] <= 'f' ? b[k] - 'a' + 10 : 0;
        if (e) { new_tile(k / N, k % N, e, 0); tiles++; if (e >= 11) won = 1; }
    }
    score = shown = num(b + 16, n - 16);
    over = !moves_left();
    return tiles > 0;
}
static void edge(void) { if (over || asking) fig_edge_button(FIG_S("New game"), 0); else fig_edge_button("", 0, 0); }
static void new_game(void)
{
    clear();
    score = shown = over = won = asking = 0;
    spawn(); spawn();
    saveAt = fig_now();
    edge();
}

/// The move (dr, dc): every tile as far as it goes, merging once with an equal neighbour. 1 when anything moved.
static int move(int dr, int dc)
{
    for (int i = 0; i < MAXT; i++) {                                // the last move's leftovers: finished first
        if (!T[i].on) continue;
        if (T[i].dying) { T[i].on = 0; continue; }
        T[i].fr = T[i].r; T[i].fc = T[i].c;
        if (T[i].wait) { T[i].wait = 0; T[i].pop = (spring_t){ 1, 1, 0 }; }
    }
    int merged[N][N] = { 0 }, moved = 0;
    for (int k = 0; k < N; k++) for (int m = 0; m < N; m++) {       // from the side the tiles move toward
        int far = dr + dc > 0 ? N - 1 - m : m, r = dr ? far : k, c = dr ? k : far;
        if (!grid[r][c]) continue;
        int i = grid[r][c] - 1, nr = r, nc = c;
        while (nr + dr >= 0 && nr + dr < N && nc + dc >= 0 && nc + dc < N && !grid[nr + dr][nc + dc]) { nr += dr; nc += dc; }
        int tr = nr + dr, tc = nc + dc;
        if (tr >= 0 && tr < N && tc >= 0 && tc < N && !merged[tr][tc] && exp_at(tr, tc) == T[i].exp) {
            tile_t *j = &T[grid[tr][tc] - 1];                       // it slides onto the other and goes; the other doubles
            grid[r][c] = 0;
            T[i].r = tr; T[i].c = tc; T[i].dying = 1;
            j->exp++; j->wait = 1;                                  // (pops once the slide is mostly done)
            merged[tr][tc] = 1;
            score += 1 << j->exp;
            if (j->exp == 11 && !won) { won = 1; wonAt = fig_now(); }
            moved = 1;
        } else if (nr != r || nc != c) {
            grid[nr][nc] = grid[r][c]; grid[r][c] = 0;
            T[i].r = nr; T[i].c = nc;
            moved = 1;
        }
    }
    if (!moved) return 0;
    slide = (spring_t){ 0, 1, 0 };
    spawn();
    if (score > best) best = score;
    over = !moves_left();
    saveAt = fig_now() + 0.5;
    if (over) edge();
    return 1;
}

FIG_EXPORT(enter) void enter(void)
{
    if (!seed) seed = (uint32_t)(int64_t)(fig_now() * 1e6) ^ (uint32_t)(fig_clock() * 2654435761u) ^ 0x9E3779B9u;
    if (!seed) seed = 1;
    if (!started) { started = 1; if (!load()) new_game(); }
    asking = 0;
    fade = (spring_t){ over, over, 0 };
    fig_swipe_content(1);
    edge();
}

FIG_EXPORT(step) void step(float dt)
{
    if (dt > 0.05f) dt = 0.05f;
    spring(&slide, dt, 800, 0.75f);
    for (int i = 0; i < MAXT; i++) {
        tile_t *t = &T[i];
        if (!t->on) continue;
        if (t->wait && slide.v > 0.7f) { t->wait = 0; if (t->pop.v > 0.5f) t->pop.v = 1.22f; t->pop.to = 1; t->pop.sp = 0; }
        spring(&t->pop, dt, 600, 0.65f);
    }
    if (shown != score && fig_now() - tick > 0.05) { int d = score - shown; shown += d > 0 ? (d + 3) / 4 : d; tick = fig_now(); }
    fade.to = over || asking;
    spring(&fade, dt, 200, 1);
    if (saveAt >= 0 && fig_now() >= saveAt) save();
}

static void cell(float cx, float cy, float s, int c, float a) { fig_fill_rrect(cx - CELL / 2 * s, cy - CELL / 2 * s, CELL * s, CELL * s, 18 * s, c, a); }
static void tile(const tile_t *t, float x, float y, float dim)
{
    // quiet surfaces for small numbers, stronger roles as they grow: a base, another over it at an alpha, the number
    static const struct { unsigned char base, over, ink; float a; } LOOK[] = {
        { FIG_C_SURFACE_CONTAINER_HIGH, 0, FIG_C_ON_SURFACE, 0 },
        { FIG_C_SURFACE_CONTAINER_HIGH, FIG_C_ON_SURFACE, FIG_C_ON_SURFACE, 0.16f },
        { FIG_C_SURFACE_CONTAINER_HIGH, FIG_C_ON_SURFACE, FIG_C_ON_SURFACE, 0.34f },
        { FIG_C_PRIMARY_DIM, 0, FIG_C_ON_PRIMARY, 0 },
        { FIG_C_PRIMARY, 0, FIG_C_ON_PRIMARY, 0 },
        { FIG_C_PRIMARY, FIG_C_TERTIARY, FIG_C_ON_PRIMARY, 0.5f },
        { FIG_C_TERTIARY, 0, FIG_C_ON_TERTIARY, 0 },
        { FIG_C_TERTIARY, FIG_C_WARNING, FIG_C_ON_TERTIARY, 0.5f },
        { FIG_C_WARNING, 0, FIG_C_ON_PRIMARY, 0 },
        { FIG_C_WARNING, FIG_C_ON_SURFACE, FIG_C_ON_PRIMARY, 0.5f },
        { FIG_C_ON_SURFACE, 0, FIG_C_ON_PRIMARY, 0 },               // 2048 and past: the brightest
    };
    static const int TYPE[] = { FIG_T_NUMERAL_EXTRA_SMALL, FIG_T_TITLE_LARGE, FIG_T_TITLE_MEDIUM, FIG_T_LABEL_MEDIUM, FIG_T_LABEL_SMALL, FIG_T_BODY_SMALL };
    float s = t->pop.v;
    if (s < 0.02f) return;
    int k = t->exp > 11 ? 10 : t->exp - 1;
    cell(x, y, s, LOOK[k].base, dim);
    if (LOOK[k].a) cell(x, y, s, LOOK[k].over, LOOK[k].a * dim);
    char b[12];
    int n = fig_itoa(1 << t->exp, b), ty = 0;
    while (ty < 5 && fig_text_width(TYPE[ty], "00000000", n > 8 ? 8 : n) > CELL - 14) ty++;   // by its digits: 16 as 64
    if (s > 0.5f) fig_text(TYPE[ty], b, n, x, y, FIG_ALIGN_MIDDLE, LOOK[k].ink, dim * dim * (s < 1 ? 2 * s - 1 : 1));
}

FIG_EXPORT(draw) void draw(void)
{
    float dim = 1 - fade.v, p = slide.v;                            // the board gives way to the result
    char b[24];
    for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) cell(CX(c), CY(r), 1, FIG_C_SURFACE_CONTAINER_LOW, dim);
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < MAXT; i++) {   // the dying ones under the live
        const tile_t *t = &T[i];
        if (!t->on || t->dying != !pass || (t->dying && p >= 0.98f)) continue;
        tile(t, CX(t->fc) + (CX(t->c) - CX(t->fc)) * p, CY(t->fr) + (CY(t->r) - CY(t->fr)) * p, dim);
    }
    if (fade.v < 0.99f) {
        if (fig_now() - wonAt < 2.5) fig_text(FIG_T_LABEL_MEDIUM, FIG_S("2048!"), 233, 50, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1 - fade.v);
        else fig_text(FIG_T_LABEL_MEDIUM, b, fig_itoa(shown, b), 233, 50, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1 - fade.v);
    }
    if (fade.v > 0.01f) {
        if (over) fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Game over"), 233, 120, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, fade.v);
        else fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Start again?"), 233, 120, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, fade.v);
        fig_text(FIG_T_NUMERAL_MEDIUM, b, fig_itoa(score, b), 233, 164, FIG_ALIGN_CENTER, FIG_C_PRIMARY, fade.v);
        memcpy(b, "Best ", 5);
        fig_text(FIG_T_BODY_MEDIUM, b, 5 + fig_itoa(best, b + 5), 233, 256, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, fade.v);
        if (!over) fig_text(FIG_T_BODY_SMALL, FIG_S("Tap to keep playing"), 233, 296, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, fade.v);
    }
}

FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    float d = axis ? dy : dx;
    if (phase != FIG_DRAG_END || over || asking || (fabsf(d) < 36 && fabsf(v) < 400)) return 1;   // too short and slow
    int was = won;
    if (move(axis ? (d > 0 ? 1 : -1) : 0, axis ? 0 : (d > 0 ? 1 : -1)))
        fig_sfx(over ? FIG_SFX_FAILURE : won > was ? FIG_SFX_SUCCESS : FIG_SFX_CLICK);
    return 1;
}
FIG_EXPORT(tap) void tap(float x, float y) { (void)x; (void)y; if (asking) { asking = 0; edge(); } }
FIG_EXPORT(edge_tap) void edge_tap(void) { new_game(); fig_sfx(FIG_SFX_START); }
FIG_EXPORT(top_press) int top_press(void)
{
    if (over || !score) new_game();
    else { asking = !asking; edge(); }
    fig_sfx(FIG_SFX_CLICK);
    return 1;
}
