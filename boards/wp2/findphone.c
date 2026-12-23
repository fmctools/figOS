// Find my phone. With Nothing X connected, as the stock's findphone_view (view 0x43) does it: syscmd 3 of the stock's
// dispatcher 0x100E0748 with one byte, 1 ring and 0 stop; it sends BLE 0x005B/0x0001 to the phone only while the link
// flag is set. The phone's "found" (its own 0x5B, posted as message 0xD2) isn't read: as the stock, the watch stops it
// after 60 s. Static analysis of JX402 1.0.0.73 only (findphone_view 0x10089259, send_syscmd_findphone 0x10088F14).
// With FMC Companion alone: "R1F" and the same byte on its channel (companion docs/miniapp-rpc.md, "Find my phone"). It
// answers a ring with "R1F" 1, or 0 when it can't; no answer (asleep, or from before R1F): not ringing.
#include <stdbool.h>
#include <stdint.h>

#include "figos.h"
#include "board.h"
#include "wp2.h"

#define SYSCMD 0x100E0749u                                  // Thumb
#define RING_MS 60000u
#define ANSWER_MS 8000u

static bool ringing, host, answered;                        // host: over the Companion's channel
static uint32_t since;

static bool send(uint8_t s)
{
    if (host) return board_phone_rpc((uint8_t[]){ 'R', '1', 'F', s }, 4) == FIG_OK;
    ((int (*)(int, uint8_t *))SYSCMD)(3, &s);
    return true;
}

// the Companion's answer to a ring (board.c, link_poll)
void wp2_find_answer(bool on)
{
    if (!ringing || !host) return;
    answered = true;
    if (!on) { ringing = false; fig_sfx(FIG_SFX_FAILURE); }
}

// set 1: ring, 0: stop, -1: read; returns ringing now (quick settings' tile; qs.c has the weak default, -1: none)
int board_find_phone(int set)
{
    uint32_t ms = wp2_millis() - since;
    bool silent = ringing && host && !answered && ms >= ANSWER_MS;
    if (silent) fig_sfx(FIG_SFX_FAILURE);
    if (silent || (ringing && ms >= RING_MS)) { ringing = false; send(0); }
    if (set == 0) { ringing = false; send(0); }
    if (set == 1) {
        host = !wp2_phone_link();
        answered = false;
        since = wp2_millis();
        ringing = send(1);
    }
    return ringing;
}
