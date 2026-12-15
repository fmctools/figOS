// Improv Wi-Fi over serial on the USB console (improv.c; design/os/wifi-setup.md).
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// A byte read from USB. −1: Improv took it. 0: not Improv's, the console's as usual. N > 0: not a packet after all:
/// the console takes the N bytes at *replay instead (this one is the last of them).
int improv_feed(uint8_t c, const uint8_t **replay);
/// Each turn of the console's loop: a join's outcome sent.
void improv_poll(void);
/// A packet half-read or a join running (the console keeps polling quickly).
bool improv_busy(void);
