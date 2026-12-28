// A tile that breaks when it's drawn (tools/host/scenarios/p12-tile.scn): said once, and the page says so.
#include "figos_app.h"
FIG_APP("badtile", "Bad tile", "E05A47", "bolt");
FIG_EXPORT(draw) void draw(void) { fig_text(FIG_T_BODY_MEDIUM, FIG_S("Still opens"), 233, 233, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1); }
FIG_EXPORT(tile_draw) void tile_draw(void) { *(volatile int *)0x7ffffff0 = 1; }
