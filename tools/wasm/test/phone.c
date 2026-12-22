// What fig_phone_send refuses (tools/host/src/wasm_test.c): 1 when each of these was.
#include "../figos_app.h"
FIG_APP("phone", "Phone", "9BC2E5", "info");
FIG_EXPORT(probe) int probe(void)
{
    static char m[129] = "R1Q\1\x10";
    return fig_phone_send("R1Ibig", 6) == FIG_ERR_ARG           // saying it's another app (R1I is the OS's word)
        && fig_phone_send("R1A\1\0", 5) == FIG_ERR_ARG && fig_phone_send("R1Q", 3) == FIG_ERR_ARG
        && fig_phone_send(m, 129) == FIG_ERR_ARG
        && fig_phone_send(m, 8) == FIG_ERR_DENIED               // its screen isn't the one that shows
        && fig_phone_recv(m, sizeof m) == 0;
}
