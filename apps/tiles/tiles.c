// 2048: slide the tiles; two of the same number merge into their sum; reach 2048. The game logic follows Gabriele
// Cirulli's 2048 (MIT; README Credits), written again here in C. figOS's reference app for a game:
//   - a 4 × 4 board with every cell whole inside the round glass and below TimeText, drawn only from state, so a
//     board at rest sends nothing
//   - swipes in all four directions: it claims left-to-right swipes (FIG_SWIPE_CONTENT), so only a swipe from the left
//     edge band is back, and takes vertical ones as its own drag (a swipe down from the top edge stays quick settings)
//   - springs: tiles slide (Wear's expressive fast spatial spring, a little overshoot), a merge pops (scaled up, then
//     back), a new tile grows in
//   - the score as the top bar's status (plain text; no clock: not a time app); the best score kept in the settings (and the game, so it carries on after a restart)
//   - the top button: New game, after an AlertDialog; game over: the board dims, the score and the best show, and New
//     game is the screen's EdgeButton
//
// Settings keys: t48.best, t48.game (the board as 16 hex digits, each a power of two, then the score).
#include "tiles.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "figos.h"
#include "esp_heap_caps.h"
#include "esp_random.h"

#define C 233.0f
#define N 4
#define CELL 68.0f
#define GAP 8.0f
#define BOARD (N * CELL + (N - 1) * GAP)              // 296 px: every cell inside the glass (bottom corners 218 px from the
                                                       // centre, the glass is 233), the top row below TimeText
#define X0 (C - BOARD / 2)
#define Y0 (C - BOARD / 2 + 12)                        // 12 px low: TimeText and the score sit above the top row (y 97)
#define CELL_X(c) (X0 + (c) * (CELL + GAP))
#define CELL_Y(r) (Y0 + (r) * (CELL + GAP))

// ===== the game =====

#define MAXT 32                                         // live tiles (16) and tiles merging away (16)
typedef struct {
    bool on, dying;                                     // dying: slides into its partner, then goes
    uint8_t exp;                                        // 1: 2, 2: 4, … 11: 2048
    int8_t r, c, fr, fc;                                // where it is, where it slid from
    fig_spring_t pop;                                       // its scale: 1 at rest (a merge pops from 1.22, a new tile grows from 0)
    bool spawnWait;                                     // a new tile: grows once the slide is mostly done
} tile_t;

static tile_t *T;                                       // MAXT of them, PSRAM (internal RAM is Wi-Fi's)
static int8_t grid[N][N];                               // tile index + 1 (0: empty)
static fig_spring_t slide;                                  // 0 → 1 over a move
static int score, best, scoreShown;
static bool over, won, keepPlaying, dirty, started;
static double saveAt;

static int new_tile(int r, int c, int exp, bool spawn)
{
    for (int i = 0; i < MAXT; i++) {
        if (T[i].on) continue;
        T[i] = (tile_t){ .on = true, .exp = (uint8_t)exp, .r = (int8_t)r, .c = (int8_t)c, .fr = (int8_t)r, .fc = (int8_t)c };
        fig_spring_init(&T[i].pop, spawn ? 0 : 1, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.002f);
        T[i].spawnWait = spawn;
        grid[r][c] = (int8_t)(i + 1);
        return i;
    }
    return -1;
}

static bool spawn_random(void)
{
    int empty[N * N], n = 0;
    for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) if (!grid[r][c]) empty[n++] = r * N + c;
    if (!n) return false;
    int k = empty[esp_random() % n];
    new_tile(k / N, k % N, esp_random() % 10 == 0 ? 2 : 1, true);   // a 4 one time in ten, as the original
    return true;
}

static bool moves_left(void)
{
    for (int r = 0; r < N; r++)
        for (int c = 0; c < N; c++) {
            if (!grid[r][c]) return true;
            int e = T[grid[r][c] - 1].exp;
            if (c + 1 < N && grid[r][c + 1] && T[grid[r][c + 1] - 1].exp == e) return true;
            if (r + 1 < N && grid[r + 1][c] && T[grid[r + 1][c] - 1].exp == e) return true;
        }
    return false;
}

static void save(void)
{
    char b[40];
    int k = 0;
    for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) {
        int e = grid[r][c] ? T[grid[r][c] - 1].exp : 0;
        b[k++] = "0123456789abcdef"[e & 15];
    }
    snprintf(b + k, sizeof b - k, " %d", score);
    fig_settings_set(&TILES_APP, "t48.game", b);
    snprintf(b, sizeof b, "%d", best);
    fig_settings_set(&TILES_APP, "t48.best", b);
    dirty = false;
}

static void clear_board(void)
{
    memset(T, 0, MAXT * sizeof *T);
    memset(grid, 0, sizeof grid);
    fig_spring_init(&slide, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.002f);
}

static void new_game(void)
{
    clear_board();
    score = scoreShown = 0; over = won = keepPlaying = false;
    spawn_random(); spawn_random();
    dirty = true; saveAt = fig_now();
}

/// The move in direction (dr, dc): every tile as far as it goes, merging once with an equal neighbour; true when
/// anything moved. Traversal from the side the tiles move toward (the original's buildTraversals).
static bool move(int dr, int dc)
{
    // the last move's leftovers: finish them first
    for (int i = 0; i < MAXT; i++) {
        if (!T[i].on) continue;
        if (T[i].dying) { T[i].on = false; continue; }
        T[i].fr = T[i].r; T[i].fc = T[i].c;
        if (T[i].spawnWait) { T[i].spawnWait = false; fig_spring_snap(&T[i].pop, 1); }
    }
    bool merged[N][N] = { 0 }, moved = false;
    for (int k = 0; k < N; k++) {
        for (int m = 0; m < N; m++) {
            int r = dr > 0 ? N - 1 - k : k, c = dc > 0 ? N - 1 - m : m;
            if (dr) { r = dr > 0 ? N - 1 - m : m; c = k; }
            if (!grid[r][c]) continue;
            int i = grid[r][c] - 1, nr = r, nc = c;
            while (nr + dr >= 0 && nr + dr < N && nc + dc >= 0 && nc + dc < N && !grid[nr + dr][nc + dc]) { nr += dr; nc += dc; }
            int tr = nr + dr, tc = nc + dc;
            if (tr >= 0 && tr < N && tc >= 0 && tc < N && grid[tr][tc] && !merged[tr][tc] && T[grid[tr][tc] - 1].exp == T[i].exp) {
                // merge: this tile slides onto the other and goes; the other doubles and pops
                int j = grid[tr][tc] - 1;
                grid[r][c] = 0;
                T[i].r = (int8_t)tr; T[i].c = (int8_t)tc; T[i].dying = true;
                T[j].exp++;
                fig_spring_init(&T[j].pop, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.002f);   // it pops when the slide lands (step)
                merged[tr][tc] = true;
                score += 1 << T[j].exp;
                if (T[j].exp == 11 && !won && !keepPlaying) won = true;
                moved = true;
            } else if (nr != r || nc != c) {
                grid[nr][nc] = grid[r][c]; grid[r][c] = 0;
                T[i].r = (int8_t)nr; T[i].c = (int8_t)nc;
                moved = true;
            }
        }
    }
    if (!moved) return false;
    // the merged ones pop once the slide is mostly done
    for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) if (merged[r][c]) T[grid[r][c] - 1].spawnWait = true;
    fig_spring_init(&slide, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.002f);
    fig_spring_to(&slide, 1);
    spawn_random();
    if (score > best) best = score;
    if (!moves_left()) over = true;
    dirty = true; saveAt = fig_now() + 1.5;
    return true;
}

static bool load(void)
{
    char b[48];
    if (!fig_settings_get(&TILES_APP, "t48.game", b, sizeof b) || strlen(b) < 16) return false;
    clear_board();
    int tiles = 0;
    for (int k = 0; k < 16; k++) {
        char ch = b[k];
        int e = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : 0;
        if (e) { new_tile(k / N, k % N, e, false); tiles++; }
    }
    score = scoreShown = atoi(b + 16);
    over = !moves_left(); won = false; keepPlaying = true;
    return tiles > 0;
}

// ===== drawing =====

/// The tile's colours, from the scheme's roles: quiet surfaces for small numbers, the primary, the tertiary and the
/// seed itself (the game's own art may carry strong colour) as they grow.
static fig_color_t mix(fig_color_t a, fig_color_t b, float t) { return (fig_color_t){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t }; }
static void tile_colours(const fig_theme_t *th, int e, fig_color_t *bg, fig_color_t *fg)
{
    switch (e) {
    case 1: *bg = th->surfaceContainerHigh; *fg = th->onSurface; break;
    case 2: *bg = mix(th->surfaceContainerHigh, th->primaryContainer, 0.6f); *fg = th->onSurface; break;
    case 3: *bg = th->primaryContainer; *fg = th->onPrimaryContainer; break;
    case 4: *bg = mix(th->primaryContainer, th->primary, 0.5f); *fg = th->onPrimary; break;
    case 5: *bg = th->primary; *fg = th->onPrimary; break;
    case 6: *bg = mix(th->primary, th->tertiary, 0.5f); *fg = th->onPrimary; break;
    case 7: *bg = th->tertiary; *fg = th->onPrimary; break;
    case 8: *bg = mix(th->tertiary, th->seed, 0.5f); *fg = th->onPrimary; break;
    case 9: *bg = th->seed; *fg = th->onPrimary; break;
    case 10: *bg = mix(th->seed, th->onSurface, 0.3f); *fg = th->onPrimary; break;
    default: *bg = th->onSurface; *fg = th->onPrimary; break;           // 2048 and past: the brightest
    }
}

static const fig_text_style_t *num_style(const char *s)
{
    // one numeral face at a few sizes (a 4-digit tile keeps the face of a 1-digit one), the largest that keeps
    // FIG_PAD_BUTTON clear above and below the digits and FIG_PAD_CHIP left and right
    static fig_text_style_t sizes[5];
    static const fig_text_style_t *roles[5];
    if (!roles[0]) {
        static const float K[5] = { 1.0f, 0.82f, 0.68f, 0.56f, 0.48f };
        for (int i = 0; i < 5; i++) { sizes[i] = fig_text_scaled(&FIG_TYPE_NUMERAL_EXTRA_SMALL, K[i]); roles[i] = &sizes[i]; }
    }
    char w[8];                                          // sized by the digit count (the widest digits), so every
    int n = (int)strlen(s);                             // tile with as many digits gets the same size
    if (n > 7) n = 7;
    memset(w, '0', n); w[n] = 0;
    return fig_text_fit(roles, 5, w, CELL, CELL, FIG_PAD_CHIP, FIG_PAD_BUTTON);
}

static fig_color_t dimmed(fig_color_t c, float d) { return (fig_color_t){ c.r * d, c.g * d, c.b * d }; }   // toward black, still opaque

static void draw_tile(const fig_xf_t *f, float a, float dim, const tile_t *t, float cx, float cy, float s)
{
    const fig_theme_t *th = fig_theme();
    if (s < 0.02f) return;
    fig_xf_t g = fig_xf_in(f, (fig_xf_t){ s, (cx - C) * (1 - s), (cy - C) * (1 - s) });   // scaled about its centre
    fig_color_t bg, fg;
    tile_colours(th, t->exp, &bg, &fg);
    bg = dimmed(bg, dim); fg = dimmed(fg, dim * dim);   // numbers fade faster than the tiles
    fig_rrect(&g, cx - CELL / 2, cy - CELL / 2, CELL, CELL, 18, bg, a);
    char v[8];
    snprintf(v, sizeof v, "%d", 1 << t->exp);
    const fig_text_style_t *st = num_style(v);
    fig_text_mid(st, v, &g, cx, cy, fg, a);
}

static void board_draw(const fig_xf_t *f, float a, float dim)
{
    const fig_theme_t *th = fig_theme();
    for (int r = 0; r < N; r++)
        for (int c = 0; c < N; c++) fig_rrect(f, CELL_X(c), CELL_Y(r), CELL, CELL, 18, dimmed(th->surfaceContainerLow, dim), a);
    float p = slide.value;
    // dying tiles under the live ones
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < MAXT; i++) {
            const tile_t *t = &T[i];
            if (!t->on || t->dying != (pass == 0)) continue;
            if (t->dying && p >= 0.98f) continue;
            float x = CELL_X(t->fc) + (CELL_X(t->c) - CELL_X(t->fc)) * p + CELL / 2;
            float y = CELL_Y(t->fr) + (CELL_Y(t->r) - CELL_Y(t->fr)) * p + CELL / 2;
            draw_tile(f, a, dim, t, x, y, t->pop.value);
        }
}

// ===== the screen =====

static const fig_screen_t GAME;
static int litExp = -1;                                  // the biggest tile the lights show (-1: to work out)
static int biggest(void);
static void lights(bool news);
static fig_spring_t overA;                                  // the game-over layer's fade
static double score_tick;

static const char *lead(void)
{
    static char b[24];
    if (over) return NULL;                              // game over: the score is the screen's hero, not the bar's
    snprintf(b, sizeof b, "%d", scoreShown);
    return b;
}

static void game_enter(void) { fig_spring_init(&overA, over ? 1 : 0, FIG_SPRING_WEAR_DEFAULT_EFFECTS, 0.002f); litExp = -1; }

static void game_step(float dt)
{
    if (litExp < 0 || biggest() != litExp) lights(false);   // (a new game, a restored one)
    fig_spring_step(&slide, dt);
    for (int i = 0; i < MAXT; i++) {
        tile_t *t = &T[i];
        if (!t->on) continue;
        if (t->spawnWait && slide.value > 0.7f) {
            t->spawnWait = false;
            if (t->pop.value < 0.5f) fig_spring_to(&t->pop, 1);                  // a new tile grows in
            else { fig_spring_snap(&t->pop, 1.22f); fig_spring_to(&t->pop, 1); }     // a merge pops
        }
        fig_spring_step(&t->pop, dt);
    }
    // the score counts up to its new value (the bar's status), a few steps a second
    if (scoreShown != score && fig_now() - score_tick > 0.05) {
        int d = score - scoreShown;
        scoreShown += d > 0 ? (d + 3) / 4 : d;
        score_tick = fig_now();
    }
    fig_spring_to(&overA, over ? 1 : 0);
    fig_spring_step(&overA, dt);
}

static void game_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float o = overA.value;
    board_draw(f, a, 1 - 0.9f * o);                     // the board recedes to 10 % behind the result
    if (o > 0.01f) {
        fig_text_c(&FIG_TYPE_TITLE_MEDIUM, "Game over", f, C, 120, th->onSurface, a * o);
        char s[24], b[24];
        snprintf(s, sizeof s, "%d", score);
        snprintf(b, sizeof b, "Best %d", best);
        fig_text_c(&FIG_TYPE_NUMERAL_MEDIUM, s, f, C, 164, th->primary, a * o);
        fig_text_c(&FIG_TYPE_BODY_MEDIUM, b, f, C, 256, th->onSurfaceVariant, a * o);
    }
}

static const char *game_edge(int *icon, bool *tonal)
{
    if (!over) return NULL;                             // while playing, the board reaches the bottom
    // the label alone: icon and label together don't fit the EdgeButton's content window (2026-10-17: the
    // icon and its spacing were cramped); the OS would drop the icon anyway (fig_edge_layout)
    *icon = -1; *tonal = false;
    return "New game";
}
static void game_edge_tap(void) { new_game(); }

// The lights (a board with LEDs, fig_hw.h): the way to 2048. The row fills with the biggest tile (2 is a sliver, 2048
// the whole row) in the game's colour, dimly, while the game shows; a new biggest tile is one pulse; so is 2048.
static int biggest(void)
{
    int e = 0;
    for (int i = 0; T && i < MAXT; i++) if (T[i].on && !T[i].dying && T[i].exp > e) e = T[i].exp;
    return e;
}
static void lights(bool news)
{
    int n = fig_leds_count();
    if (!n) return;
    int e = biggest();
    if (news && litExp > 0 && e > litExp) fig_leds_flash(&TILES_APP, 0);
    litExp = e;
    uint32_t seed = TILES_APP.seed & 0xFFFFFF, c[8];
    float fill = e / 11.0f * n;                          // 2 = 2^1 … 2048 = 2^11
    for (int i = 0; i < n && i < 8; i++) {
        float k = fill - i; k = k < 0 ? 0 : k > 1 ? 1 : k;
        k = over ? k * 0.25f : 0.08f + 0.5f * k;          // game over: the row dims
        c[i] = (uint32_t)(((seed >> 16) & 255) * k) << 16 | (uint32_t)(((seed >> 8) & 255) * k) << 8 | (uint32_t)((seed & 255) * k);
    }
    fig_leds_set(&TILES_APP, c, n);
}

static void swiped(int dr, int dc)
{
    if (over || fig_alert_up()) return;
    if (move(dr, dc)) {
        fig_sfx(FIG_SFX_CLICK);
        lights(true);
        if (won && !keepPlaying) { keepPlaying = true; fig_confirm_show(true, "2048!", &TILES_APP); fig_sfx(FIG_SFX_SUCCESS); }
        if (over) fig_sfx(FIG_SFX_FAILURE);
    }
}

static bool game_drag(int phase, int axis, float dx, float dy, float v)
{
    static int ax;
    if (phase == FIG_DRAG_BEGIN) { ax = axis; return true; }      // both axes are the board's (the OS keeps its edges)
    if (phase != FIG_DRAG_END) return true;
    float d = ax == 0 ? dx : dy;
    if (fabsf(d) < 36 && fabsf(v) < 400) return true;        // too short and too slow: not a swipe
    if (ax == 0) swiped(0, d > 0 ? 1 : -1);
    else swiped(d > 0 ? 1 : -1, 0);
    return true;
}

static void new_yes(void *ctx) { (void)ctx; new_game(); fig_sfx(FIG_SFX_START); }
static bool game_top(void)
{
    fig_sfx(FIG_SFX_CLICK);
    if (over || score == 0) { new_game(); return true; }
    static char text[64];
    snprintf(text, sizeof text, "This game's score, %d, won't be kept.", score);
    fig_alert_open(&(fig_alert_t){ .app = &TILES_APP, .icon = FIG_ICON_RESTART, .title = "New game?", .text = text,
                                   .on_confirm = new_yes });
    return true;
}

/// The top bar: the score as a status, plain text at 12 o'clock (no clock: not a time app); none once the game is over
/// (the score is the screen's hero then).
static const fig_top_bar_t *bar_now(void)
{
    static fig_top_bar_t b;
    const char *s = lead();
    if (!s) return NULL;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_STATUS, .icon = -1, .label = s, .a11y = "Score" } } };
    return &b;
}

static const fig_screen_t GAME = { .name = "2048", .app = &TILES_APP, .top_bar = bar_now, .enter = game_enter,
                                   .step = game_step, .draw = game_draw, .drag = game_drag, .top_press = game_top,
                                   .edge_action = game_edge, .edge_tap = game_edge_tap, .swipe = FIG_SWIPE_CONTENT };

// ===== the app =====

static void on_frame(float dt)
{
    (void)dt;
    if (dirty && fig_now() >= saveAt) save();          // after the moves settle (NVS writes aren't free)
}
static void on_open(void)
{
    if (!T) return;
    if (!started) { started = true; new_game(); }
    if (fig_nav_has(&GAME)) fig_nav_jump(NULL);
    fig_nav_push(&GAME, FIG_ENTER_PUSH);
}
static void on_lock(void) { if (dirty) save(); }

// the console (the scenarios'): tiles board HEX16 [SCORE] (a position); tiles new; tiles left|right|up|down
static void cmd(const char *a, const char *rest)
{
    char buf[80], w[12] = "", hex[24] = "";
    int s = 0;
    snprintf(buf, sizeof buf, "%s %s", a ? a : "", rest ? rest : "");
    sscanf(buf, "%11s %23s %d", w, hex, &s);
    started = true;
    if (!strcmp(w, "new")) new_game();
    else if (!strcmp(w, "board") && strlen(hex) == 16) {
        char g[48];
        snprintf(g, sizeof g, "%s %d", hex, s);
        fig_settings_set(&TILES_APP, "t48.game", g);
        load();
        if (score > best) best = score;
    }
    else if (!strcmp(w, "left")) swiped(0, -1);
    else if (!strcmp(w, "right")) swiped(0, 1);
    else if (!strcmp(w, "up")) swiped(-1, 0);
    else if (!strcmp(w, "down")) swiped(1, 0);
}

static void on_start(void)
{
    char b[16];
    T = heap_caps_calloc(MAXT, sizeof *T, MALLOC_CAP_SPIRAM);
    if (!T) return;
    best = fig_settings_get(&TILES_APP, "t48.best", b, sizeof b) ? atoi(b) : 0;
    started = load();                                  // no saved game: a new one when it first opens (no random numbers
    fig_console_add("tiles", cmd);                         // drawn at boot, which other apps' animations share)
}

extern const fig_app_icon_t TILES_ICON;      // tiles_icon.c (tools/gen-app-icons.py, design/round-shell/icons/tiles.svg)
const fig_app_t TILES_APP = { .icon_image = &TILES_ICON,
    .id = "tiles", .name = "2048", .icon = FIG_ICON_GRID, .seed = 0xF3AE07,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .on_lock = on_lock,
};
