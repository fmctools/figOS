// The toolkit's semantics hooks: in host builds (tools/host) each call records what was drawn where (its label, box,
// hit target), for the simulator's `expect` words and layout checks (tools/host/src/host_sem.h). On the board they are
// nothing.
#pragma once
#ifdef HOST
#include "host_sem.h"
#define FIG_SEM(...) __VA_ARGS__
#else
#define FIG_SEM(...) do { } while (0)
#endif
