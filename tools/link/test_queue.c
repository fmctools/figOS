// The device's durable delivery (components/figos/link/lk_queue.c) over the store on memory flash, against a scripted
// host: messages sent in order and kept until acknowledged, sent again after a restart, LATEST, TTL (and a restart with
// no valid clock), files in chunks with their meta, messages from a host delivered once and acknowledged only after
// their mark is on flash (and not while writing is held), a revoke.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lk_proto.h"
#include "lk_queue.h"

#define SIZE (64 * LKS_SECTOR)
static uint8_t flash[SIZE];
static bool f_read(void *c, uint32_t a, void *b, size_t n) { (void)c; memcpy(b, flash + a, n); return true; }
static bool f_write(void *c, uint32_t a, const void *b, size_t n) { (void)c; for (size_t i = 0; i < n; i++) flash[a + i] &= ((const uint8_t *)b)[i]; return true; }
static bool f_erase(void *c, uint32_t a) { (void)c; memset(flash + a, 0xff, LKS_SECTOR); return true; }
static const lks_flash_t F = { .read = f_read, .write = f_write, .erase = f_erase, .size = SIZE };

static double up;
static uint32_t utc;
static unsigned seed = 9;
typedef struct { uint8_t type, flags; uint32_t id; uint16_t ref; uint8_t p[LK_PAYLOAD_MAX]; int len; } fr_t;
static fr_t out[256];
static int nout;
static struct { uint64_t id; int code; char path[48]; } dn[64];
static int ndone;
static struct { uint64_t id; char path[48]; char body[64]; } dl[16];
static int ndel;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static bool io_send(void *c, const uint8_t *h, const char *app, uint8_t type, uint8_t flags, uint32_t id, uint16_t ref, const uint8_t *p, int len)
{
    (void)c; (void)h; (void)app;
    if (nout >= 256) return false;
    out[nout] = (fr_t){ .type = type, .flags = flags, .id = id, .ref = ref, .len = len };
    memcpy(out[nout].p, p, (size_t)len);
    nout++;
    return true;
}
static int io_room(void *c, const uint8_t *h) { (void)c; (void)h; return 4; }
static void io_done(void *c, const char *app, const uint8_t *h, uint64_t id, const char *path, int code)
{
    (void)c; (void)app; (void)h;
    if (ndone >= 64) { ndone++; return; }
    dn[ndone].id = id; dn[ndone].code = code; snprintf(dn[ndone].path, 48, "%s", path); ndone++;
}
static int io_deliver(void *c, const char *app, const uint8_t *h, uint64_t id, uint8_t kind, const char *path, const uint8_t *b, int len, double dl_)
{
    (void)c; (void)app; (void)h; (void)kind; (void)dl_;
    dl[ndel].id = id; snprintf(dl[ndel].path, 48, "%s", path); snprintf(dl[ndel].body, 64, "%.*s", len, (const char *)b); ndel++;
    return LK_E_OK;
}
static uint32_t io_utc(void *c) { (void)c; return utc; }
static double io_up(void *c) { (void)c; return up; }
static void io_rand(void *c, void *b, int n) { (void)c; for (int i = 0; i < n; i++) ((uint8_t *)b)[i] = (uint8_t)((seed = seed * 1103515245u + 12345u) >> 16); }
static const lkq_io_t IO = { io_send, io_room, io_done, io_deliver, io_utc, io_up, io_rand, NULL };

static const uint8_t HOST[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
static lks_t *S;
static lkq_t *Q;
static uint32_t boot = 1;
static void reboot(void) { S = lks_open(&F); Q = lkq_open(S, &IO, ++boot); up = 0; nout = 0; }
static void steps(int n, bool w) { for (int i = 0; i < n; i++) lkq_step(Q, w); }
static int durable_frames(void) { int n = 0; for (int i = 0; i < nout; i++) n += out[i].type == LK_MSG; return n; }
static lk_durable_t dec(int i) { lk_durable_t d; lk_durable_decode(out[i].p, (size_t)out[i].len, out[i].flags & LK_FLAG_FILE, &d); return d; }
static void ack(uint32_t stream, uint32_t seq, uint16_t ref) { uint8_t b[4] = { stream >> 24, stream >> 16, stream >> 8, (uint8_t)stream }; lkq_on_ack(Q, HOST, "notes", seq, ref, b, 4); }
static int host_msg(uint32_t stream, uint32_t seq, const char *path, const char *body, uint32_t left)
{
    uint8_t p[LK_PAYLOAD_MAX];
    lk_durable_t d = { .stream = stream, .kind = LK_KIND_QUEUE, .left = left, .body = (const uint8_t *)body, .blen = strlen(body) };
    snprintf(d.path, sizeof d.path, "%s", path);
    int n = lk_durable_encode(&d, p, sizeof p);
    return lkq_on_msg(Q, HOST, "notes", LK_FLAG_DURABLE, seq, p, n);
}

int main(void)
{
    memset(flash, 0xff, sizeof flash);
    S = lks_open(&F);
    Q = lkq_open(S, &IO, boot);
    uint64_t a, b, c;
    // ----- in order, kept until acknowledged, sent again after a restart -----
    CHECK(lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "one", 3, 65536, &a) == 0, "send");
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "two", 3, 65536, &b);
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "three", 5, 65536, &c);
    CHECK(lkq_pending(Q, "notes", a) && lkq_list(Q, "notes", NULL, 0) == 3, "pending in memory");
    steps(1, false);
    CHECK(!lkq_wants(Q, HOST), "nothing on flash yet: nothing to send");
    steps(2, true);
    CHECK(lkq_wants(Q, HOST), "on flash: wants a session");
    lkq_up(Q, HOST);
    steps(1, true);
    CHECK(durable_frames() == 3, "three sent, got %d", durable_frames());
    lk_durable_t d0 = dec(0);
    CHECK(out[0].id == 1 && d0.left == LK_NEVER && !strcmp(d0.path, "note/add") && d0.blen == 3 && (uint64_t)d0.stream << 32 == (a & ~0xffffffffull), "first frame");
    steps(3, true);
    CHECK(durable_frames() == 3, "not sent twice in a session");
    ack(d0.stream, 2, 0);
    CHECK(ndone == 2 && dn[0].id == a && dn[1].id == b && !dn[0].code, "acknowledged up to 2");
    CHECK(!lkq_pending(Q, "notes", b) && lkq_pending(Q, "notes", c), "pending after the ACK");
    steps(1, true);
    lks_close(S); free(Q);
    reboot();
    CHECK(lkq_pending(Q, "notes", c) && !lkq_pending(Q, "notes", a), "after a restart: 3 still pending, 1 not");
    lkq_up(Q, HOST);
    steps(1, true);
    CHECK(durable_frames() == 1 && out[0].id == 3, "3 sent again after the restart");
    ack(d0.stream, 3, 0);
    CHECK(ndone == 3 && dn[2].id == c, "3 acknowledged");
    // a new message goes on counting in the same stream
    uint64_t d;
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "four", 4, 65536, &d);
    CHECK(d >> 32 == a >> 32 && (uint32_t)d == 4, "numbers go on (%u)", (uint32_t)d);
    // ----- LATEST: only the newest per path goes -----
    nout = 0;
    uint64_t l1, l2;
    lkq_send(Q, "notes", HOST, LK_KIND_LATEST, 60, "status", "A", 1, 65536, &l1);
    steps(1, true);
    lkq_down(Q, HOST);
    lkq_send(Q, "notes", HOST, LK_KIND_LATEST, 60, "status", "B", 1, 65536, &l2);
    CHECK(!lkq_pending(Q, "notes", l1) && lkq_pending(Q, "notes", l2), "A replaced by B");
    steps(2, true);
    lkq_up(Q, HOST);
    nout = 0;
    steps(2, true);
    int sawA = 0, sawB = 0;
    for (int i = 0; i < nout; i++) if (out[i].type == LK_MSG) { lk_durable_t x = dec(i); if (!strcmp(x.path, "status")) { sawA += x.body[0] == 'A'; sawB += x.body[0] == 'B'; CHECK(x.kind == LK_KIND_LATEST && x.left > 50 && x.left <= 60, "LATEST's left %u", x.left); } }
    CHECK(!sawA && sawB == 1, "only B was sent (A %d, B %d)", sawA, sawB);
    ack(d0.stream, (uint32_t)l2, 0);
    // ----- TTL -----
    ndone = 0;
    uint64_t t1;
    lkq_down(Q, HOST);
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, 5, "x", "x", 1, 65536, &t1);
    steps(2, true);
    up += 6;
    steps(2, true);
    CHECK(ndone == 1 && dn[0].id == t1 && dn[0].code == LK_E_EXPIRED, "expired (never sent): %d", ndone ? dn[0].code : -1);
    // sent, then expired: the outcome is unknown
    ndone = 0;
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, 5, "y", "y", 1, 65536, &t1);
    steps(2, true);
    lkq_up(Q, HOST);
    steps(1, true);
    up += 6;
    steps(2, true);
    CHECK(ndone == 1 && dn[0].code == LK_E_TIMEOUT, "sent then expired: unknown (%d)", ndone ? dn[0].code : -1);
    // a restart without a valid clock: a message with a TTL from the earlier boot is given up
    ndone = 0;
    lkq_down(Q, HOST);
    utc = 0;
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, 3600, "z", "z", 1, 65536, &t1);
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "keep", "k", 1, 65536, &d);
    steps(3, true);
    lks_close(S); free(Q);
    reboot();
    steps(3, true);
    CHECK(ndone == 1 && dn[0].id == t1 && dn[0].code == LK_E_TIMEOUT, "TTL after a clockless restart: given up, outcome unknown (it may have gone before the restart) (%d)", ndone);
    CHECK(lkq_pending(Q, "notes", d), "no expiry: kept");
    // with a valid clock before and after: kept, with its left worked out from UTC
    ndone = 0;
    utc = 1800000000;
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, 3600, "w", "w", 1, 65536, &t1);
    steps(3, true);
    lks_close(S); free(Q);
    reboot();
    utc = 1800000000 + 600;
    lkq_up(Q, HOST);
    steps(2, true);
    bool sawW = false;
    for (int i = 0; i < nout; i++) if (out[i].type == LK_MSG) { lk_durable_t x = dec(i); if (!strcmp(x.path, "w")) { sawW = true; CHECK(x.left == 3000 && x.expires == 1800003600, "left from UTC: %u %u", x.left, x.expires); } }
    CHECK(sawW && !ndone, "kept across the restart");
    // a restart with a UTC deadline and the clock not valid yet: held, neither sent nor dropped, then sent when it is
    lks_close(S); free(Q);
    reboot();
    utc = 0;
    lkq_up(Q, HOST);
    steps(3, true);
    bool w_out = false;
    for (int i = 0; i < nout; i++) if (out[i].type == LK_MSG && !strcmp(dec(i).path, "w")) w_out = true;
    CHECK(!w_out && !ndone, "held while the clock isn't valid");
    utc = 1800000000 + 700;
    steps(2, true);
    for (int i = 0; i < nout; i++) if (out[i].type == LK_MSG && !strcmp(dec(i).path, "w")) w_out = true;
    CHECK(w_out, "sent once the clock is valid");
    // acknowledge everything so far
    for (int i = 0; i < nout; i++) if (out[i].type == LK_MSG) ack(dec(i).stream, out[i].id, 0);
    // ----- a file: chunks, its meta, then whole again after a drop -----
    static uint8_t data[10000], got[10000];
    for (int i = 0; i < 10000; i++) data[i] = (uint8_t)(i * 31 + 7);
    uint64_t fid;
    CHECK(lkq_send_file(Q, "notes", HOST, -1, "note/voice", "{\"ms\":900}", 10, data, 10000, 65536, &fid) == 0, "file");
    lkq_down(Q, HOST);
    steps(6, true);
    CHECK(lkq_pending(Q, "notes", fid) && lkq_wants(Q, HOST), "file on flash");
    for (int round = 0; round < 2; round++) {
        nout = 0;
        lkq_up(Q, HOST);
        steps(4, true);
        uint32_t have = 0;
        bool meta_ok = false;
        for (int i = 0; i < nout; i++) {
            if (out[i].type != LK_MSG || !(out[i].flags & LK_FLAG_FILE)) continue;
            lk_durable_t x = dec(i);
            CHECK(x.offset == have && x.total == 10000 && out[i].id == (uint32_t)fid, "chunk at %u", x.offset);
            if (x.offset == 0) meta_ok = x.mlen == 10 && !memcmp(x.meta, "{\"ms\":900}", 10);
            memcpy(got + x.offset, x.body, x.blen);
            have += (uint32_t)x.blen;
        }
        CHECK(have == 10000 && !memcmp(got, data, 10000) && meta_ok, "the file whole, with its meta (round %d, %u bytes)", round, have);
        if (round == 0) lkq_down(Q, HOST);
    }
    ndone = 0;
    ack((uint32_t)(fid >> 32), (uint32_t)fid, 0);
    CHECK(ndone == 1 && dn[0].id == fid, "file acknowledged");
    lkq_down(Q, HOST);
    // an ACK past what went out in this session deletes nothing that's still waiting
    {
        uint64_t ids[10];
        for (int i = 0; i < 10; i++) { lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "over", "x", 1, 1 << 20, &ids[i]); steps(2, true); }
        ndone = 0;
        ack((uint32_t)(ids[9] >> 32), (uint32_t)ids[9], 0);        // no session: nothing went out
        CHECK(ndone == 0 && lkq_pending(Q, "notes", ids[0]), "an ACK with nothing sent is ignored");
        lkq_up(Q, HOST);
        steps(2, true);                                             // the window: 8 of the 10
        ack((uint32_t)(ids[9] >> 32), (uint32_t)ids[9], 0);
        CHECK(ndone >= 1 && ndone <= 8 && lkq_pending(Q, "notes", ids[9]), "only what went out is acknowledged (%d)", ndone);
        for (int r = 0; r < 4; r++) { steps(2, true); ack((uint32_t)(ids[9] >> 32), (uint32_t)ids[9], 0); }
        CHECK(ndone == 10 && !lkq_pending(Q, "notes", ids[9]), "and the rest as they go out (%d)", ndone);
        lkq_down(Q, HOST);
    }
    // ----- from the host: delivered once, acknowledged after its mark is on flash -----
    nout = 0;
    CHECK(host_msg(0xABC, 1, "note/saved", "{\"id\":\"n1\"}", LK_NEVER), "host msg");
    CHECK(ndel == 1 && !strcmp(dl[0].body, "{\"id\":\"n1\"}") && dl[0].id == ((uint64_t)0xABC << 32 | 1), "delivered");
    CHECK(nout == 1 && out[0].type == LK_ACK && out[0].id == 1 && !out[0].ref, "acknowledged");
    host_msg(0xABC, 1, "note/saved", "{\"id\":\"n1\"}", LK_NEVER);
    CHECK(ndel == 1 && nout == 2 && out[1].id == 1, "a resend: acknowledged again, not delivered");
    host_msg(0xABC, 2, "x", "{}", 0);
    CHECK(ndel == 1 && out[2].ref == LK_E_EXPIRED, "no time left: not delivered");
    // writing held (the mic records): delivered now, acknowledged once the mark is written
    steps(1, false);
    nout = 0;
    host_msg(0xABC, 3, "note/saved", "{\"id\":\"n3\"}", LK_NEVER);
    CHECK(ndel == 2 && nout == 0, "held: delivered, not yet acknowledged");
    steps(1, true);
    CHECK(nout >= 1 && out[0].type == LK_ACK && out[0].id == 3, "acknowledged once written");
    lks_close(S); free(Q);
    reboot();
    host_msg(0xABC, 3, "note/saved", "{\"id\":\"n3\"}", LK_NEVER);
    CHECK(ndel == 2, "after a restart the resend isn't delivered again");
    // a file from a host: refused (this device takes none)
    {
        uint8_t p[LK_PAYLOAD_MAX];
        lk_durable_t x = { .stream = 0xABC, .kind = 1, .left = LK_NEVER, .body = (const uint8_t *)"abc", .blen = 3, .file = true, .total = 3 };
        strcpy(x.path, "f");
        int n = lk_durable_encode(&x, p, sizeof p);
        nout = 0;
        lkq_on_msg(Q, HOST, "notes", LK_FLAG_DURABLE | LK_FLAG_FILE, 4, p, n);
        steps(1, true);
        CHECK(nout >= 1 && out[0].ref == LK_E_TOO_BIG, "a file from the host: TOO_BIG");
    }
    // ----- revoke: dropped, a new stream after -----
    ndone = 0;
    uint64_t r1, r2;
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "r", 1, 65536, &r1);
    steps(2, true);
    lkq_revoke(Q, "notes", HOST);
    CHECK(ndone == 1 && dn[0].id == r1 && dn[0].code == LK_E_DENIED && !lkq_pending(Q, "notes", r1), "revoked: dropped (%d)", ndone);
    steps(2, true);
    lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "r2", 2, 65536, &r2);
    CHECK(r2 >> 32 != r1 >> 32 && (uint32_t)r2 == 1, "a new stream from 1");
    steps(2, true);
    lks_close(S); free(Q);
    reboot();
    CHECK(lkq_pending(Q, "notes", r2) && !lkq_pending(Q, "notes", r1), "after a restart: the new stream's, not the old");
    // quota
    static uint8_t big[3800];
    int full = 0;
    for (int i = 0; i < 40; i++) full += lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "q", big, 3800, 16384, NULL) == LK_E_FULL;
    CHECK(full > 30, "the quota holds (%d refused)", full);
    // ----- edge cases -----
    // the index doesn't fill with what's acknowledged: 700 messages sent and acknowledged one by one, then one more
    {
        nout = 0; ndone = 0;
        lkq_up(Q, HOST);
        int refused = 0;
        for (int i = 0; i < 700; i++) {
            uint64_t id;
            if (lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "many", "x", 1, 1 << 20, &id)) { refused++; continue; }
            nout = 0;                    // (what the test keeps of the frames is bounded)
            steps(2, true);
            ack((uint32_t)(id >> 32), (uint32_t)id, 0);
            steps(1, true);
        }
        CHECK(!refused && ndone >= 700, "700 messages through, one at a time (refused %d, done %d)", refused, ndone);
    }
    // a file whose TTL runs out while it's going out goes to its end; nothing else of the app comes between its chunks
    {
        lkq_down(Q, HOST);
        ndone = 0;
        static uint8_t big[60000];
        uint64_t fid2, after;
        lkq_send_file(Q, "notes", HOST, 10, "note/voice", "{}", 2, big, sizeof big, 1 << 20, &fid2);
        lkq_send(Q, "notes", HOST, LK_KIND_QUEUE, -1, "note/add", "after", 5, 1 << 20, &after);
        steps(30, true);
        nout = 0;
        lkq_up(Q, HOST);
        steps(1, true);                  // its first chunks
        up += 11;                        // its TTL passes mid-file
        steps(40, true);
        uint32_t have = 0;
        bool between = false, file_done = false;
        for (int i = 0; i < nout; i++) {
            if (out[i].type != LK_MSG) continue;
            if (out[i].flags & LK_FLAG_FILE) { lk_durable_t x = dec(i); have = x.offset + (uint32_t)x.blen; file_done = have == sizeof big; }
            else if (!file_done) between = true;
        }
        CHECK(file_done && !between, "the file went whole (%u bytes), nothing between its chunks (%d)", have, between);
    }
    if (fails) { printf("queue: %d FAILED\n", fails); return 1; }
    printf("ok   the queue: order, ACKs, restarts, LATEST, TTL and the clock, files, the host's messages, holds, revoke, quota\n");
    return 0;
}
