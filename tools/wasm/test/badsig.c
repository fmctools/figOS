// A module whose enter() returns a value figos_app.h's doesn't: refused at install (tools/host/src/wasm_test.c).
#include "../figos_app.h"
FIG_APP("badsig", "Bad", "6A8F5C", "grid");
FIG_EXPORT(enter) int enter(void) { return 7; }
