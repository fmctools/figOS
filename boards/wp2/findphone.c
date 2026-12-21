// Find my phone, as the stock's findphone_view (view 0x43) does it: syscmd 3 of the stock's dispatcher 0x100E0748 with
// one byte, 1 ring and 0 stop; it sends BLE 0x005B/0x0001 to the phone only while the link flag is set. The phone's
// "found" (its own 0x5B, posted as message 0xD2) isn't read: as the stock, the watch stops it after 60 s.
// Static analysis of JX402 1.0.0.73 only (findphone_view 0x10089259, send_syscmd_findphone 0x10088F14).
#include <stdbool.h>
#include <stdint.h>

#include "wp2.h"

#define SYSCMD 0x100E0749u                                  // Thumb
#define RING_MS 60000u

static bool ringing;
static uint32_t since;

static void send(uint8_t s) { ((int (*)(int, uint8_t *))SYSCMD)(3, &s); }

// set 1: ring, 0: stop, -1: read; returns ringing now (quick settings' tile; qs.c has the weak default, -1: none)
int board_find_phone(int set)
{
    if (ringing && wp2_millis() - since >= RING_MS) { ringing = false; send(0); }
    if (set >= 0 && (set == 0 || wp2_phone_link())) {
        ringing = set;
        since = wp2_millis();
        send((uint8_t)set);
    }
    return ringing;
}
