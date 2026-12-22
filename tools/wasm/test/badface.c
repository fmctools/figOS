// A watch face that breaks when it's drawn (tools/host/scenarios/p12-face.scn): the OS's face must be back.
#include "figos_app.h"
FIG_APP("badface", "Bad face", "E05A47", "bolt");
FIG_EXPORT(face_draw) void face_draw(void) { *(volatile int *)0x7ffffff0 = 1; }
