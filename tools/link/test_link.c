// The C device side (components/figos/link/lk_proto.c) against Link's own vectors (link/vectors/*.json, written by the
// TypeScript library's test/gen-vectors.ts): it must produce every device record byte for byte, accept every host
// record, derive the same code, and refuse the malformed frames and paths.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "lk_crypto.h"
#include "lk_proto.h"
#include "tl_util.h"
#include "lk_queue.h"

static uint8_t sent[16][LK_RECORD_MAX];
static size_t sentn[16];
static int nsent;
static bool capture(void *ctx, const uint8_t *r, size_t n) { (void)ctx; if (nsent < 16) { memcpy(sent[nsent], r, n); sentn[nsent++] = n; } return true; }

// the device's records the vectors expect next (from index *i), checked against what was sent since
static int expect_device(const cJSON *recs, int *i, const char *what)
{
    int k = 0;
    for (;;) {
        const cJSON *r = cJSON_GetArrayItem(recs, *i);
        if (!r || strcmp(jstr(r, "from"), "device") || k == nsent) break;
        uint8_t want[LK_RECORD_MAX];
        size_t wn = fig_hex(jstr(r, "hex"), want, sizeof want);
        if (sentn[k] != wn || memcmp(sent[k], want, wn)) { printf("FAIL %s: %s differs\n", what, jstr(r, "note")); return 1; }
        k++; (*i)++;
    }
    if (k == 0 && nsent == 0) { printf("FAIL %s: the device sent nothing\n", what); return 1; }
    if (k != nsent) { printf("FAIL %s: the device sent %d records, the vectors %d\n", what, nsent, k); return 1; }
    nsent = 0;
    return 0;
}

static int pairing(const cJSON *v)
{
    static lk_pair_t p;
    uint8_t ws[32];
    fig_hex(jstr(v, "device_static"), ws, 32);
    uint8_t fe[32], fnw[16];
    fig_hex(jstr(v, "device_ephemeral"), fe, 32);
    fig_hex(jstr(v, "nw"), fnw, 16);
    lk_pair_init(&p, ws, jstr(v, "device_info"), capture, NULL);
    lk_pair_test_fix(&p, fe, fnw);
    const cJSON *recs = cJSON_GetObjectItem(v, "records");
    int i = 0, n = cJSON_GetArraySize(recs);
    nsent = 0;
    while (i < n) {
        const cJSON *r = cJSON_GetArrayItem(recs, i);
        if (!strcmp(jstr(r, "from"), "device")) {
            // the only device record not answering a host record: its CONFIRM, sent when the user taps Allow
            if (p.state == LK_PAIR_DECIDE) {
                if (strcmp(p.code, jstr(v, "code"))) return fail("pairing", "the code differs");
                if (strcmp(p.host_name, "Hello host") || strcmp(p.computer, "Test Mac") || p.napps != 2 ||
                    p.host_port != 49152 || strcmp(p.apps[0].id, "hello") || strcmp(p.apps[0].caps, "hello.ping") || strcmp(p.apps[1].id, "notes"))
                    return fail("pairing", "the host's request was read wrong");
                const char *g[] = { "hello" };
                lk_pair_allow(&p, g, 1);
            }
            if (expect_device(recs, &i, "pairing")) return 1;
            continue;
        }
        uint8_t b[LK_RECORD_MAX];
        size_t bn = fig_hex(jstr(r, "hex"), b, sizeof b);
        lk_pair_state_t st = lk_pair_input(&p, b, bn);
        if (st == LK_PAIR_FAILED) { printf("FAIL pairing: refused %s (%d)\n", jstr(r, "note"), p.fail); return 1; }
        if (st == LK_PAIR_STORE) lk_pair_stored(&p);
        i++;
        if (nsent && expect_device(recs, &i, "pairing")) return 1;
    }
    uint8_t hp[32], want[32];
    fig_hex(jstr(v, "host_static"), hp, 32);
    lk_x25519_public(want, hp);
    if (p.state != LK_PAIR_PAIRED || memcmp(p.host_pub, want, 32)) return fail("pairing", "not paired with the host's key");
    // the derived values on their own
    uint8_t h[32], nm[16], nw[16], kc[32], m[32], w[32];
    char code[7];
    fig_hex(jstr(v, "handshake_hash"), h, 32); fig_hex(jstr(v, "nm"), nm, 16); fig_hex(jstr(v, "nw"), nw, 16); fig_hex(jstr(v, "confirm_key"), kc, 32);
    lk_pair_commit(h, nw, m); fig_hex(jstr(v, "commitment"), w, 32);
    if (memcmp(m, w, 32)) return fail("pairing", "commitment");
    lk_pair_code(h, nm, nw, code);
    if (strcmp(code, jstr(v, "code"))) return fail("pairing", "code");
    lk_pair_mac(kc, 'H', h, code, m); fig_hex(jstr(v, "mac_host"), w, 32);
    if (memcmp(m, w, 32)) return fail("pairing", "host MAC");
    printf("ok   pairing: %d records, code %s\n", n, code);
    return 0;
}

// a tampered host record at each step must fail the pairing (and never reach PAIRED)
static int pairing_tamper(const cJSON *v)
{
    const cJSON *recs = cJSON_GetObjectItem(v, "records");
    int n = cJSON_GetArraySize(recs), hostRecs = 0;
    for (int t = 1; t < n; t++) {
        const cJSON *tr = cJSON_GetArrayItem(recs, t);
        if (strcmp(jstr(tr, "from"), "host")) continue;
        static lk_pair_t p;
        uint8_t ws[32];
        fig_hex(jstr(v, "device_static"), ws, 32);
        uint8_t fe[32], fnw[16];
        fig_hex(jstr(v, "device_ephemeral"), fe, 32);
        fig_hex(jstr(v, "nw"), fnw, 16);
        lk_pair_init(&p, ws, jstr(v, "device_info"), capture, NULL);
        lk_pair_test_fix(&p, fe, fnw);
        nsent = 0;
        bool failed = false;
        for (int i = 0; i < n && !failed; i++) {
            const cJSON *r = cJSON_GetArrayItem(recs, i);
            if (strcmp(jstr(r, "from"), "host")) { if (p.state == LK_PAIR_DECIDE) { const char *g[] = { "hello" }; lk_pair_allow(&p, g, 1); } continue; }
            uint8_t b[LK_RECORD_MAX];
            size_t bn = fig_hex(jstr(r, "hex"), b, sizeof b);
            if (i == t) b[bn / 2] ^= 0x40;
            lk_pair_state_t st = lk_pair_input(&p, b, bn);
            if (st == LK_PAIR_STORE) lk_pair_stored(&p);
            failed = st == LK_PAIR_FAILED;
        }
        nsent = 0;
        if (!failed || p.state == LK_PAIR_PAIRED) { printf("FAIL pairing: a tampered %s was accepted\n", jstr(tr, "note")); return 1; }
        hostRecs++;
    }
    printf("ok   pairing: a tampered byte in each of %d host records fails it\n", hostRecs);
    return 0;
}

static int frames_seen;
static void on_frame(void *ctx, const lk_frame_t *f) { (void)ctx; (void)f; frames_seen++; }

static int session(const cJSON *v)
{
    static lk_sess_t s;
    uint8_t ws[32], hp[32], we[32];
    fig_hex(jstr(v, "device_static"), ws, 32); fig_hex(jstr(v, "host_public"), hp, 32); fig_hex(jstr(v, "device_ephemeral"), we, 32);
    const cJSON *recs = cJSON_GetObjectItem(v, "records"), *frames = cJSON_GetObjectItem(v, "frames");
    nsent = 0;
    if (!lk_sess_start_fixed(&s, ws, hp, capture, NULL, we)) return fail("session", "start");
    int i = 0, n = cJSON_GetArraySize(recs), fi = 0;
    if (expect_device(recs, &i, "session")) return 1;
    while (i < n) {
        const cJSON *r = cJSON_GetArrayItem(recs, i);
        if (!strcmp(jstr(r, "from"), "device")) {
            // the frame the vectors say the device sends next
            const cJSON *fr = NULL;
            for (; fi < cJSON_GetArraySize(frames); fi++) { fr = cJSON_GetArrayItem(frames, fi); if (!strcmp(jstr(fr, "from"), "device")) break; fr = NULL; }
            if (!fr) return fail("session", "no frame");
            const cJSON *o = cJSON_GetObjectItem(fr, "frame");
            uint8_t pl[LK_PAYLOAD_MAX];
            lk_frame_t f = { .type = (uint8_t)cJSON_GetObjectItem(o, "type")->valueint, .flags = (uint8_t)cJSON_GetObjectItem(o, "flags")->valueint,
                             .app = (uint8_t)cJSON_GetObjectItem(o, "app")->valueint, .id = (uint32_t)cJSON_GetObjectItem(o, "id")->valuedouble,
                             .ref = (uint16_t)cJSON_GetObjectItem(o, "ref")->valueint, .payload = pl };
            f.len = (uint16_t)fig_hex(jstr(o, "payload"), pl, sizeof pl);
            fi++;
            if (!lk_sess_send(&s, &f)) { printf("FAIL session: couldn't send %s\n", jstr(r, "note")); return 1; }
            if (expect_device(recs, &i, "session")) return 1;
            continue;
        }
        uint8_t b[LK_RECORD_MAX];
        size_t bn = fig_hex(jstr(r, "hex"), b, sizeof b);
        if (!lk_sess_input(&s, b, bn, on_frame, NULL)) { printf("FAIL session: refused %s (%d)\n", jstr(r, "note"), s.error); return 1; }
        i++;
        for (; fi < cJSON_GetArraySize(frames); fi++) if (!strcmp(jstr(cJSON_GetArrayItem(frames, fi), "from"), "device")) break; else if (i > 3) { fi++; break; }
    }
    if (s.state != LK_SESS_OPEN || frames_seen != 4) { printf("FAIL session: state %d, %d host frames\n", s.state, frames_seen); return 1; }
    printf("ok   session: %d records, %d host frames read\n", n, frames_seen);
    return 0;
}

static int frames(const cJSON *v)
{
    const cJSON *f;
    int n = 0;
    cJSON_ArrayForEach(f, cJSON_GetObjectItem(v, "frames")) {
        uint8_t pl[LK_PAYLOAD_MAX], out[LK_FRAME_HDR + LK_PAYLOAD_MAX], want[LK_FRAME_HDR + LK_PAYLOAD_MAX];
        lk_frame_t fr = { .type = (uint8_t)cJSON_GetObjectItem(f, "type")->valueint, .flags = (uint8_t)cJSON_GetObjectItem(f, "flags")->valueint,
                          .app = (uint8_t)cJSON_GetObjectItem(f, "app")->valueint, .id = (uint32_t)cJSON_GetObjectItem(f, "id")->valuedouble,
                          .ref = (uint16_t)cJSON_GetObjectItem(f, "ref")->valueint, .payload = pl };
        fr.len = (uint16_t)fig_hex(jstr(f, "payload"), pl, sizeof pl);
        int on = lk_frame_encode(&fr, out, sizeof out);
        size_t wn = fig_hex(jstr(f, "hex"), want, sizeof want);
        if (on != (int)wn || memcmp(out, want, wn)) return fail("frames", "encoding differs");
        lk_frame_t back;
        if (lk_frame_decode(want, wn, &back) || back.id != fr.id || back.ref != fr.ref || back.len != fr.len) return fail("frames", "decode");
        n++;
    }
    cJSON_ArrayForEach(f, cJSON_GetObjectItem(v, "refuse")) {
        uint8_t b[64];
        size_t bn = fig_hex(jstr(f, "hex"), b, sizeof b);
        lk_frame_t back;
        if (lk_frame_decode(b, bn, &back) == 0) return fail("frames: accepted", jstr(f, "why"));
        n++;
    }
    cJSON_ArrayForEach(f, cJSON_GetObjectItem(v, "refuse_paths")) { if (lk_path_ok(f->valuestring)) return fail("paths: accepted", f->valuestring); n++; }
    const cJSON *rk = cJSON_GetObjectItem(v, "rekey");
    lk_cipher_t c = { .has_k = true };
    uint8_t want[32];
    fig_hex(jstr(rk, "key"), c.k, 32); fig_hex(jstr(rk, "rekeyed"), want, 32);
    lk_cipher_rekey(&c);
    if (memcmp(c.k, want, 32)) return fail("frames", "rekey");
    printf("ok   frames: %d checks and Rekey\n", n + 1);
    return 0;
}

// durable.json (§5.8): every frame decodes to its fields and encodes back to its bytes; ACKs; the receiver's runs
static int durable(const cJSON *v)
{
    int bad = 0;
    const cJSON *e;
    static uint8_t b[LK_RECORD_MAX], out[LK_RECORD_MAX], want[LK_RECORD_MAX];
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(v, "frames")) {
        size_t n = fig_hex(jstr(e, "hex"), b, sizeof b);
        lk_frame_t f;
        lk_durable_t d;
        const cJSON *fl = cJSON_GetObjectItem(e, "fields");
        if (lk_frame_decode(b, n, &f) || lk_durable_decode(f.payload, f.len, f.flags & LK_FLAG_FILE, &d)) { bad += fail(jstr(e, "note"), "doesn't decode"); continue; }
        size_t bl = fig_hex(jstr(fl, "body"), want, sizeof want);
        if (d.stream != (uint32_t)cJSON_GetObjectItem(fl, "stream")->valuedouble || d.kind != cJSON_GetObjectItem(fl, "kind")->valueint ||
            d.expires != (uint32_t)cJSON_GetObjectItem(fl, "expires")->valuedouble || d.left != (uint32_t)cJSON_GetObjectItem(fl, "left")->valuedouble ||
            strcmp(d.path, jstr(fl, "path")) || d.blen != bl || memcmp(d.body, want, bl)) { bad += fail(jstr(e, "note"), "fields"); continue; }
        if (d.file && (d.total != (uint32_t)cJSON_GetObjectItem(fl, "total")->valuedouble || d.offset != (uint32_t)cJSON_GetObjectItem(fl, "offset")->valuedouble)) { bad += fail(jstr(e, "note"), "file fields"); continue; }
        uint8_t pl[LK_PAYLOAD_MAX];
        int pn = lk_durable_encode(&d, pl, sizeof pl);
        lk_frame_t g = f; g.payload = pl; g.len = (uint16_t)pn;
        int m = pn < 0 ? -1 : lk_frame_encode(&g, out, sizeof out);
        if (m != (int)n || memcmp(out, b, n)) bad += fail(jstr(e, "note"), "doesn't encode back");
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(v, "acks")) {
        uint8_t pl[4], sb[4];
        uint32_t st = (uint32_t)cJSON_GetObjectItem(e, "stream")->valuedouble;
        pl[0] = st >> 24; pl[1] = st >> 16; pl[2] = st >> 8; pl[3] = (uint8_t)st;
        (void)sb;
        lk_frame_t f = { .type = LK_ACK, .app = (uint8_t)cJSON_GetObjectItem(e, "app")->valueint, .id = (uint32_t)cJSON_GetObjectItem(e, "id")->valuedouble,
                         .ref = (uint16_t)cJSON_GetObjectItem(e, "ref")->valueint, .payload = pl, .len = 4 };
        int m = lk_frame_encode(&f, out, sizeof out);
        size_t n = fig_hex(jstr(e, "hex"), b, sizeof b);
        if (m != (int)n || memcmp(out, b, n)) bad += fail(jstr(e, "note"), "ACK");
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(v, "receiver")) {
        uint32_t S = (uint32_t)cJSON_GetObjectItem(cJSON_GetObjectItem(e, "start"), "S")->valuedouble;
        uint32_t H = (uint32_t)cJSON_GetObjectItem(cJSON_GetObjectItem(e, "start"), "H")->valuedouble;
        uint32_t now = cJSON_IsTrue(cJSON_GetObjectItem(e, "clock_valid")) ? (uint32_t)cJSON_GetObjectItem(e, "now")->valuedouble : 0;
        char got[2048] = "", exp[2048] = "";
        const cJSON *fr, *x;
        cJSON_ArrayForEach(fr, cJSON_GetObjectItem(e, "frames")) {
            size_t n = fig_hex(fr->valuestring, b, sizeof b);
            lk_frame_t f; lk_durable_t d;
            if (lk_frame_decode(b, n, &f) || lk_durable_decode(f.payload, f.len, f.flags & LK_FLAG_FILE, &d)) { bad += fail(jstr(e, "note"), "a frame"); break; }
            uint32_t S2, H2;
            int dec = lkq_rx_decide(S, H, d.stream, f.id, d.left, d.expires, now, &S2, &H2);
            size_t at = strlen(got);
            if (dec == 0) { if (!d.file || d.offset == 0) snprintf(got + at, sizeof got - at, "ack %u 0;", H2); S = S2; H = H2; continue; }
            if (d.file && d.offset + d.blen < d.total) continue;            // (whole files: the last chunk decides here)
            S = S2; H = f.id;
            if (dec == 1) snprintf(got + at, sizeof got - at, "ack %u %d;", f.id, LK_E_EXPIRED);
            else snprintf(got + at, sizeof got - at, "deliver %s;ack %u 0;", d.path, f.id);
        }
        cJSON_ArrayForEach(x, cJSON_GetObjectItem(e, "expect")) {
            size_t at = strlen(exp);
            const cJSON *dv = cJSON_GetObjectItem(x, "deliver"), *ak = cJSON_GetObjectItem(x, "ack");
            if (dv) snprintf(exp + at, sizeof exp - at, "deliver %s;", jstr(dv, "path"));
            else snprintf(exp + at, sizeof exp - at, "ack %u %d;", (uint32_t)cJSON_GetObjectItem(ak, "id")->valuedouble, cJSON_GetObjectItem(ak, "ref")->valueint);
        }
        const cJSON *end = cJSON_GetObjectItem(e, "end");
        if (strcmp(got, exp) || S != (uint32_t)cJSON_GetObjectItem(end, "S")->valuedouble || H != (uint32_t)cJSON_GetObjectItem(end, "H")->valuedouble) {
            printf("  got  %s\n  want %s\n", got, exp);
            bad += fail(jstr(e, "note"), "the receiver's run");
        }
    }
    if (!bad) printf("ok   durable: frames, ACKs, receiver runs\n");
    return bad;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "../../link/vectors";
    char p[512];
    int bad = 0;
    snprintf(p, sizeof p, "%s/pairing.json", dir); cJSON *pv = load_json(p);
    bad += pairing(pv); bad += pairing_tamper(pv);
    snprintf(p, sizeof p, "%s/session.json", dir); bad += session(load_json(p));
    snprintf(p, sizeof p, "%s/frames.json", dir); bad += frames(load_json(p));
    snprintf(p, sizeof p, "%s/durable.json", dir); bad += durable(load_json(p));
    printf(bad ? "Link vectors: %d FAILED\n" : "Link vectors pass\n", bad);
    return bad ? 1 : 0;
}
