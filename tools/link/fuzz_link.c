// Malformed input for the device's Link code: random and mutated records into the pairing and the session at
// every state, and random bytes into the frame and payload decoders. Built with AddressSanitizer and UBSan; any
// crash, overflow or acceptance of garbage after a handshake fails. Usage: fuzz_link [ITERATIONS]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lk_crypto.h"
#include "lk_proto.h"

static uint64_t rng = 88172645463325252ull;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)rng; }
static void fill(uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) b[i] = (uint8_t)rnd(); }
static bool sink(void *ctx, const uint8_t *r, size_t n) { (void)ctx; (void)r; (void)n; return true; }
static int frames;
static void on_frame(void *ctx, const lk_frame_t *f) { (void)ctx; (void)f; frames++; }

int main(int argc, char **argv)
{
    int iters = argc > 1 ? atoi(argv[1]) : 10000;
    static uint8_t buf[LK_RECORD_MAX + 64];
    uint8_t key[32], hostpub[32];
    fill(key, 32); fill(hostpub, 32);
    static lk_pair_t p;
    static lk_sess_t s;
    int accepted = 0;
    for (int it = 0; it < iters; it++) {
        size_t n = rnd() % 3 == 0 ? rnd() % 64 : rnd() % sizeof buf;
        fill(buf, n);
        // the pairing: the right preamble (so the handshake is reached), then garbage
        lk_pair_init(&p, key, "{}", sink, NULL);
        static const uint8_t pre[13] = { 'f','i','g','l','i','n','k','-','p','a','i','r', 1 };
        if (rnd() & 1) lk_pair_input(&p, pre, sizeof pre);
        lk_pair_state_t st = lk_pair_input(&p, buf, n);
        if (st > LK_PAIR_MSG3 && st != LK_PAIR_FAILED) accepted++;   // a bare e (msg 1) is valid by design; nothing past it
        lk_pair_input(&p, buf, n / 2);
        // a session: garbage as the host's answer, and as a frame
        lk_sess_start(&s, key, hostpub, sink, NULL);
        if (lk_sess_input(&s, buf, n, on_frame, NULL)) accepted++;
        // the decoders
        lk_frame_t f;
        if (lk_frame_decode(buf, n, &f) == 0) {
            uint32_t a; char path[LK_PATH_MAX + 1]; const uint8_t *b; size_t bl;
            if (lk_msg_decode(f.payload, f.len, &a, path, &b, &bl) == 0 && !lk_path_ok(path)) { printf("FAIL: a bad path decoded\n"); return 1; }
            uint64_t op; lk_req_decode(f.payload, f.len, &a, &op, path, &b, &bl);
        }
    }
    // garbage must never complete a pairing's handshake or a session's (64-byte e plus a tag can't be guessed)
    if (accepted || frames) { printf("FAIL fuzz: %d garbage records accepted, %d frames\n", accepted, frames); return 1; }
    printf("ok   fuzz: %d malformed inputs refused, no crash\n", iters);
    return 0;
}
