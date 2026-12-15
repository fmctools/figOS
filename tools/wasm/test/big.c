// A module of several store chunks (~21 KB) for the install path's power-cut test (tools/host/src/wasm_test.c).
// VERSION picks one of two builds, so a reinstall can be told from the first.
#include "../figos_app.h"
#ifndef VERSION
#define VERSION 1
#endif
FIG_APP("big", "Big", "6A8F5C", "grid");
static const unsigned char pad[20480] = {
#include "big_pad.h"
};
FIG_EXPORT(draw) void draw(void) { fig_fill_circle(233, 233, 40 + pad[(unsigned)fig_now() % sizeof pad] / 8, FIG_C_PRIMARY, 1); }
FIG_EXPORT(version) int version(void) { return VERSION * 100 + pad[(unsigned)fig_now() % 4]; }
