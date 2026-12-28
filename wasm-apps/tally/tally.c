// Tally: an installable figOS app (tools/wasm/figos_app.h). A count kept in the app's store: the EdgeButton adds one,
// the minus button under the number takes one back. A ring shows the count against the next ten. Its tile counts too.
// Build: tools/wasm/build.sh wasm-apps/tally/tally.c   Install: bin/figos install wasm-apps/tally/tally.wasm
#include "figos_app.h"

FIG_APP("tally", "Tally", "9BC2E5", "add");

static int count;
static int pressed;                       // the minus button held down

static void save(void) { fig_store_put(FIG_S("count"), &count, sizeof count); }

FIG_EXPORT(start) void start(void)
{
    if (fig_store_get(FIG_S("count"), &count, sizeof count) != (int)sizeof count) count = 0;
}

FIG_EXPORT(enter) void enter(void) { fig_edge_button(FIG_S("Add"), FIG_I_ADD); }

static int on_minus(float x, float y) { float dx = x - 233, dy = y - 290; return dx * dx + dy * dy <= 52 * 52; }

FIG_EXPORT(press) void press(float x, float y, int down) { pressed = down && on_minus(x, y); }

FIG_EXPORT(tap) void tap(float x, float y)
{
    if (on_minus(x, y) && count > 0) { count--; save(); }
}

FIG_EXPORT(edge_tap) void edge_tap(void) { count++; save(); }

// its tile (a page right of the watch face): the count, and Add
FIG_EXPORT(tile_draw) void tile_draw(void)
{
    char b[12];
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, b, fig_itoa(count, b), 233, 225, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    fig_edge_button(FIG_S("Add"), FIG_I_ADD);
}
FIG_EXPORT(tile_tap) void tile_tap(void) { count++; save(); }

FIG_EXPORT(draw) void draw(void)
{
    // the ring: the count against the next ten
    fig_arc(233, 233, 212, 14, 0, 360, FIG_C_TRACK, 1);
    int part = count % 10;
    if (part) fig_arc(233, 233, 212, 14, -90, -90 + 36.0f * part, FIG_C_PRIMARY, 1);
    fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Tally"), 233, 84, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    char b[12];
    int n = fig_itoa(count, b);
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, b, n, 233, 180, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    // the minus button
    fig_fill_circle(233, 290, 44, pressed ? FIG_C_SURFACE_CONTAINER_HIGH : FIG_C_SURFACE_CONTAINER, 1);
    fig_icon(FIG_I_REMOVE, 233, 290, 40, count ? FIG_C_ON_SURFACE : FIG_C_OUTLINE, 1);
}
