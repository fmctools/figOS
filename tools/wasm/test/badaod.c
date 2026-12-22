// A watch face whose always-on display breaks half drawn (tools/host/scenarios/p12-aod.scn): the OS's time in its place.
#include "figos_app.h"
FIG_APP("badaod", "Bad AOD", "E05A47", "bolt");
FIG_EXPORT(face_draw) void face_draw(void) { fig_fill_circle(233, 233, 60, FIG_C_PRIMARY, 1); }
FIG_EXPORT(face_aod) void face_aod(void) { fig_fill_circle(233, 233, 200, FIG_C_PRIMARY, 1); *(volatile int *)0x7ffffff0 = 1; }
