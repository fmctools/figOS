// The C Noise state machine (components/figos/link/noise.c) against the published vectors (link/vectors/noise,
// from cacophony): every handshake message, the handshake hash, and the transport messages after the split.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "noise.h"
#include "tl_util.h"

static int run(const cJSON *v)
{
    const char *name = cJSON_GetObjectItem(v, "protocol_name")->valuestring;
    lk_pattern_t p = strstr(name, "_IK_") ? LK_IK : strstr(name, "XXpsk3") ? LK_XXPSK3 : LK_XX;
    uint8_t ipro[256], rpro[256], is[32], ie[32], rs[32], re[32], irs[32], psk[32], rspub[32];
    size_t ipl = fig_hex(jstr(v, "init_prologue"), ipro, sizeof ipro), rpl = fig_hex(jstr(v, "resp_prologue"), rpro, sizeof rpro);
    fig_hex(jstr(v, "init_static"), is, 32); fig_hex(jstr(v, "init_ephemeral"), ie, 32);
    fig_hex(jstr(v, "resp_static"), rs, 32); fig_hex(jstr(v, "resp_ephemeral"), re, 32);
    const uint8_t *ipsk = NULL;
    if (p == LK_XXPSK3) { fig_hex(cJSON_GetArrayItem(cJSON_GetObjectItem(v, "init_psks"), 0)->valuestring, psk, 32); ipsk = psk; }
    const uint8_t *remote = NULL;
    if (cJSON_GetObjectItem(v, "init_remote_static")) { fig_hex(jstr(v, "init_remote_static"), irs, 32); remote = irs; }
    lk_handshake_t I, R;
    if (lk_hs_init(&I, p, true, ipro, ipl, is, remote, ipsk) || lk_hs_init(&R, p, false, rpro, rpl, rs, NULL, ipsk)) return fail(name, "init");
    lk_hs_fixed_ephemeral(&I, ie); lk_hs_fixed_ephemeral(&R, re);
    (void)rspub;
    lk_cipher_t ic1, ic2, rc1, rc2;
    const cJSON *m;
    int i = 0;
    bool split = false;
    cJSON_ArrayForEach(m, cJSON_GetObjectItem(v, "messages")) {
        uint8_t pl[1024], ct[2048], out[2048], back[1024];
        size_t pn = fig_hex(jstr(m, "payload"), pl, sizeof pl), cn = fig_hex(jstr(m, "ciphertext"), ct, sizeof ct), on, bn;
        bool fromI = i % 2 == 0;
        if (!split) {
            lk_handshake_t *w = fromI ? &I : &R, *r = fromI ? &R : &I;
            if (lk_hs_write(w, pl, pn, out, sizeof out, &on)) return fail(name, "write");
            if (on != cn || memcmp(out, ct, cn)) return fail(name, "ciphertext differs");
            if (lk_hs_read(r, out, on, back, sizeof back, &bn) || bn != pn || memcmp(back, pl, pn)) return fail(name, "read");
            if (lk_hs_done(&I) && lk_hs_done(&R)) {
                uint8_t hh[32];
                fig_hex(jstr(v, "handshake_hash"), hh, 32);
                if (memcmp(lk_hs_hash(&I), hh, 32) || memcmp(lk_hs_hash(&R), hh, 32)) return fail(name, "handshake hash");
                lk_hs_split(&I, &ic1, &ic2, NULL); lk_hs_split(&R, &rc1, &rc2, NULL);
                split = true;
            }
        } else {
            lk_cipher_t *w = fromI ? &ic1 : &rc2, *r = fromI ? &rc1 : &ic2;
            if (lk_cipher_encrypt(w, pl, pn, out, sizeof out, &on)) return fail(name, "encrypt");
            if (on != cn || memcmp(out, ct, cn)) return fail(name, "transport ciphertext differs");
            if (lk_cipher_decrypt(r, out, on, back, sizeof back, &bn) || bn != pn || memcmp(back, pl, pn)) return fail(name, "decrypt");
        }
        i++;
    }
    printf("ok   %s (%d messages)\n", name, i);
    return 0;
}

int main(int argc, char **argv)
{
    cJSON *d = load_json(argc > 1 ? argv[1] : "../../link/vectors/noise/cacophony.json");
    int bad = 0, n = 0;
    const cJSON *v;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(d, "vectors")) { bad += run(v) != 0; n++; }
    printf("%d of %d Noise vectors pass\n", n - bad, n);
    return bad ? 1 : 0;
}
