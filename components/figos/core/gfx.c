#include "fig_os.h"
#include "gfx.h"
#include "shapes.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "board.h"
#include "settings.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "mbedtls/base64.h"
#include "esp_rom_crc.h"
#include "console.h"
#include "shot_codec.h"

// The frame is 8 bits a channel (651 KB of PSRAM), so blending and gradients keep their precision; it becomes the
// panel's 16 bits only on the way out, with an ordered dither, so the tube's long gradients don't band. There are two:
// one is drawn while the other goes to the panel, from the second core.
typedef struct { int x0, y0, x1, y1; } rect_t;
static uint8_t *fbs[2], *fb;
static int cur;                          // the frame being drawn
// The board shows whole frames itself (board_lcd_frame), and may read all of one: it isn't cleared once sent but when it's
// drawn again, and a retained frame is drawn over what the panel shows (keep), so what's posted is always whole.
static bool board_frames;               // (set by the first send: known from the third frame on, see gfx_retain_ok)
static bool keep_next, keep;
static rect_t last_r;                   // what the last frame changed on the panel
static int begun;                       // frames, to 2
static rect_t drawn[2];                  // what each frame has drawn on it (cleared before it's drawn again)
static rect_t now;
#define RAW_N 8
static rect_t raw[RAW_N];                // what writers touched outside the frame clip (gfx_retain clears it): a few boxes
static int nraw;
static bool fc_on;                       // gfx_frame_clip: every writer is clipped to fc
static rect_t fc;
static bool retain;                      // gfx_retain: this frame redraws only fc; the panel keeps the rest
volatile bool gfx_want_snap;            // the next gfx_end copies the frame for a screenshot                       // drawn on this frame so far
static bool all = true;
static int cov_y0 = 0, cov_y1 = FIG_H;   // gfx_cov_clip (panel px)
#if GFX_SCALED
static int cov_ry0 = 0, cov_ry1 = FIG_REF_H;   // what was asked for (reference px), for gfx_cov_clip_get
static rect_t fc_req;                    // the frame clip asked for (reference px), for gfx_frame_clip_get
#endif
static SemaphoreHandle_t idle[2];        // given when a frame has been sent and can be drawn again
static QueueHandle_t to_send;

#define BAND_LINES 8
static uint16_t *band[2];
static uint16_t *volatile shadow;        // `panel on`: every pixel sent, where it landed (PSRAM; the panel's memory as we wrote it)
// `burst`: the shadow copied after each EVERYth send, each with its time; the sender's, until `burst free`
static struct { uint16_t *frames; uint32_t *off; size_t cap, used; int64_t *at; int max, every, skip; volatile int n; volatile bool on; } bs;

/// `burst` keeps one whole frame, the newest, and for each frame before it what the next one changed: the frames differ in
/// a thin band, and whole frames left room for 2 with Wi-Fi up (dither makes them poor at run-length coding too). bs.frames
/// is the newest frame, then the changes: [index high, index low, count, count old pixels]. False: no room left.
#define BURST_PX (FIG_W * FIG_H)
static bool burst_keep(const uint16_t *p)
{
    uint16_t *cur = bs.frames;
    if (bs.n == 0) { memcpy(cur, p, BURST_PX * 2); bs.used = BURST_PX; bs.off[0] = BURST_PX; return true; }
    size_t o = bs.used;
    bs.off[bs.n] = (uint32_t)o;
    for (uint32_t i = 0; i < BURST_PX;) {
        if (p[i] == cur[i]) { i++; continue; }
        uint32_t e = i + 1;                       // a run, to the next 8 unchanged pixels (a new header costs 3)
        for (uint32_t same = 0; e < BURST_PX && e - i < 65535; e++) {
            if (p[e] == cur[e]) { if (++same >= 8) { e -= 7; break; } } else same = 0;
        }
        uint32_t n = e - i;
        if (o + 3 + n > bs.cap) {                 // full: this frame is dropped, and the newest frame must be the last one kept
            for (size_t q = bs.used; q < o;) {
                uint32_t qi = (uint32_t)bs.frames[q] << 16 | bs.frames[q + 1], qn = bs.frames[q + 2];
                memcpy(cur + qi, bs.frames + q + 3, qn * 2);
                q += 3 + qn;
            }
            return false;
        }
        bs.frames[o++] = (uint16_t)(i >> 16); bs.frames[o++] = (uint16_t)i; bs.frames[o++] = (uint16_t)n;
        memcpy(bs.frames + o, cur + i, n * 2); memcpy(cur + i, p + i, n * 2);
        o += n; i = e;
    }
    bs.used = o;
    return true;
}
static void burst_read(int k, uint16_t *out)
{
    memcpy(out, bs.frames, BURST_PX * 2);
    for (int j = bs.n - 1; j > k; j--) {          // back from the newest to frame k
        uint32_t o = bs.off[j], end = j + 1 < bs.n ? bs.off[j + 1] : (uint32_t)bs.used;
        while (o < end) {
            uint32_t i = (uint32_t)bs.frames[o] << 16 | bs.frames[o + 1], n = bs.frames[o + 2];
            memcpy(out + i, bs.frames + o + 3, n * 2);
            o += 3 + n;
        }
    }
}

#define GFX_REGIONS 12
typedef struct { int which; rect_t r; int64_t mark; int8_t nr; bool both, live; rect_t rs[GFX_REGIONS]; } send_t;   // nr > 0: send rs, not r; both: the other frame is free after it too
static rect_t *regs;                     // gfx_frame_region: this retained frame's regions, [GFX_REGIONS] (PSRAM)
static int nreg;
volatile int64_t gfx_mark_t0;            // set by the frame loop when a touch begins: that frame's send is logged
volatile int64_t gfx_send_us, gfx_send_px; volatile int gfx_sends;   // for the frame log: time in send_frame, pixels sent

// Where a send's time goes (the frame log, every 5 s): converting, clearing, in draw_bitmap (which first waits for the
// band before to go), the last wait; per band, and the time between sends finishing (what the eye sees as cadence).
typedef struct {
    int64_t conv, clear, draw, tail, wire_px; int bands, sends;
    int band_h[32];          // band totals, 25 us buckets
    int gap_h[64];           // between sends finishing, 1 ms buckets
    int64_t gap_sum, gap_sq; int gap_n, gap_max;
    int64_t begin_wait, ldraw, ldraw_max, px; int frames;
    int ahead, behind, te_missed;                          // sends started at once / after waiting for their window / untimed
} gfx_stats_t;
static int64_t t_begin, mark_queued;
volatile int64_t gfx_begin_wait_us;      // the last gfx_begin's wait for a free frame
bool gfx_stats_quiet_slow;
static gfx_stats_t *stp;                // in PSRAM: internal RAM is the scarce kind
#define st (*stp)
static int64_t last_start;

// Each band goes out by DMA while the next is filled. The panel driver sends a band's window (CASET/RASET) only after
// the band before it has gone, so once band n+1 is issued, band n's buffer is free; a no-op command at the end waits
// for the last one. (Counting the driver's on_color_trans_done instead lost one now and then, and the loop waited for
// ever.)
// RGB888 → RGB565 through tables with the dither built in: index = value + a centred offset (−4…+3 for red and blue's
// 8-step buckets, −2…+1 for green's 4-step ones), out = the 5/6-bit level already shifted into place and byte-swapped
// for the panel. Three lookups and two ORs a pixel (it was conversion, not the panel clock, that set the send time:
// 215 ns a pixel at 40 MHz and at 80). Centred, so black stays black (the old offsets were all positive and lifted it).
static uint16_t TR[264], TG[264], TB[264];             // index v + 4
static const uint8_t bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static void tables_init(void)
{
    for (int i = 0; i < 264; i++) {
        int v = i - 4;
        int r = v < 0 ? 0 : v > 255 ? 255 : v;
        uint16_t pr = (r >> 3) << 11, pg = (r >> 2) << 5, pb = r >> 3;
        if (board_lcd_direct()) { TR[i] = pr; TG[i] = pg; TB[i] = pb; continue; }   // a panel in memory: native order
        TR[i] = (pr >> 8) | (pr << 8); TG[i] = (pg >> 8) | (pg << 8); TB[i] = (pb >> 8) | (pb << 8);
    }
}


// One row of the frame (RGB888 at src, absolute column x, row y) into w panel pixels at out.
volatile int gfx_conv_variant;           // which conversion: 0 the four-column loop; 2 by column (faster alone, slower in use: see performance.md)
static inline __attribute__((always_inline)) void conv_row_bytes(const uint8_t *src, uint16_t *out, int w, int x, int y)
{
    const uint8_t *bl = bayer[y & 3];
    // this row's offsets for the four columns of the pattern, as table bases (+4 centres the index)
    const uint16_t *tr[4], *tg[4], *tb[4];
    for (int c = 0; c < 4; c++) {
        int d = gfx_trunc ? 8 : bl[(x + c) & 3];        // (a frame with its dither in it already: 8 is no offset)
        tr[c] = TR + (d >> 1); tg[c] = TG + 2 + (d >> 2); tb[c] = TB + (d >> 1);
    }
    int i = 0;
    for (; i + 4 <= w; i += 4, src += 12) {
        out[0] = tr[0][src[0]] | tg[0][src[1]] | tb[0][src[2]];
        out[1] = tr[1][src[3]] | tg[1][src[4]] | tb[1][src[5]];
        out[2] = tr[2][src[6]] | tg[2][src[7]] | tb[2][src[8]];
        out[3] = tr[3][src[9]] | tg[3][src[10]] | tb[3][src[11]];
        out += 4;
    }
    for (; i < w; i++, src += 3) { int c = i & 3; *out++ = tr[c][src[0]] | tg[c][src[1]] | tb[c][src[2]]; }
}

// The same, one column of the 4 × 4 pattern at a time: each pass needs only its three table bases (the four-column
// loop had twelve, more than the registers, so the compiler kept reloading them), two pixels an iteration.
static inline __attribute__((always_inline)) void conv_row_cols(const uint8_t *src, uint16_t *out, int w, int x, int y)
{
    const uint8_t *bl = bayer[y & 3];
    for (int c = 0; c < 4 && c < w; c++) {
        int d = bl[(x + c) & 3];
        const uint16_t *tr = TR + (d >> 1), *tg = TG + 2 + (d >> 2), *tb = TB + (d >> 1);
        const uint8_t *s = src + 3 * c;
        uint16_t *o = out + c;
        int n = (w - c + 3) >> 2;               // pixels c, c + 4, c + 8, … below w
        for (; n >= 2; n -= 2, s += 24, o += 8) {
            o[0] = tr[s[0]] | tg[s[1]] | tb[s[2]];
            o[4] = tr[s[12]] | tg[s[13]] | tb[s[14]];
        }
        if (n) o[0] = tr[s[0]] | tg[s[1]] | tb[s[2]];
    }
}

void gfx__conv_row(const uint8_t *src, uint16_t *out, int w, int x, int y)
{
    if (gfx_conv_variant == 2) conv_row_cols(src, out, w, x, y);
    else conv_row_bytes(src, out, w, x, y);
}

__attribute__((weak)) uint16_t *board_lcd_row(int x0, int x1, int y) { (void)x0; (void)x1; (void)y; return NULL; }
__attribute__((weak)) bool board_lcd_direct(void) { return false; }
__attribute__((weak)) bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1) { (void)f; (void)x0; (void)y0; (void)x1; (void)y1; return false; }

static void send_frame(uint8_t *f, rect_t r)
{
    int x0 = r.x0 & ~1, y0 = r.y0 & ~1, x1 = (r.x1 + 1) & ~1, y1 = (r.y1 + 1) & ~1;   // the CO5300: even windows
    if (x1 > FIG_W) x1 = FIG_W & ~1;
    if (y1 > FIG_H) y1 = FIG_H & ~1;
    if (x0 >= x1 || y0 >= y1) return;
    int64_t tf = esp_timer_get_time();
    // (as it is: what changed is known before drawing, gfx_damage. Hashing the rows here to trim them cost the watch
    // ~16 ms of every full frame)
    if (board_lcd_frame(f, x0, y0, x1, y1)) {
        board_frames = true;                             // the board shows the frame as it is (gfx_begin clears it)
        st.draw += esp_timer_get_time() - tf; st.bands++; st.wire_px += (x1 - x0) * (y1 - y0);
        return;
    }
    int k = 0;
    const int rx0 = x0, rx1 = x1;
    for (int y = y0; y < y1;) {
        // bands on fixed 8-row boundaries (the first one cut short), so a row is sent with the same chord whatever
        // rectangle it's part of: what lands outside the glass is then the same as in a full send
        int yb = y & ~(BAND_LINES - 1), h = yb + BAND_LINES - y;
        if (h > y1 - y) h = y1 - y;
        // only the part of the band inside the round glass: the widest of its rows' chords (even-aligned), cut to the
        // rectangle being sent. A full frame is 21% fewer bytes
        int cx0 = FIG_W, cx1 = 0;
        for (int j = 0; j < BAND_LINES && yb + j < FIG_H; j++) { int a, b; shape_round_inset(yb + j, &a, &b); if (a < cx0) cx0 = a; if (b > cx1) cx1 = b; }
        x0 = (cx0 > rx0 ? cx0 : rx0) & ~1; x1 = ((cx1 < rx1 ? cx1 : rx1) + 1) & ~1;
        if (x1 > FIG_W) x1 = FIG_W & ~1;
        if (x0 >= x1) {                     // nothing of it inside the glass: cleared, not sent
            for (int j = 0; j < h; j++) memset(f + ((y + j) * FIG_W + rx0) * 3, 0, (rx1 - rx0) * 3);
            y += h;
            continue;
        }
        int w = x1 - x0;
        int64_t tb0 = esp_timer_get_time();
        uint16_t *out = band[k];
        bool direct = false;
        for (int j = 0; j < h; j++) {
            // a panel in memory takes the row where it's shown: no band, no copy
            uint16_t *to = board_lcd_row(x0, x1, y + j);
            if (to) direct = true; else to = out;
            gfx__conv_row(f + ((y + j) * FIG_W + x0) * 3, to, w, x0, y + j);
            if (shadow) memcpy(shadow + (y + j) * FIG_W + x0, to, w * 2);   // (`panel on`: what the wire carries)
            out += w;
            int64_t tc = esp_timer_get_time();
            // sent: this row of the frame goes back to black now, while it's in the cache (no separate clear pass)
            memset(f + ((y + j) * FIG_W + rx0) * 3, 0, (rx1 - rx0) * 3);   // the whole rectangle, outside the glass too
            int64_t td = esp_timer_get_time();
            st.clear += td - tc; st.conv -= td - tc;
        }
        int64_t tb1 = esp_timer_get_time();
        st.conv += tb1 - tb0;
        esp_err_t e = direct ? ESP_OK : esp_lcd_panel_draw_bitmap(board_lcd(), x0, y, x1, y + h, band[k]);
        if (e != ESP_OK) ESP_LOGE("gfx", "draw_bitmap %d,%d %d,%d: %s", x0, y, x1, y + h, esp_err_to_name(e));
        int64_t tb2 = esp_timer_get_time();
        st.draw += tb2 - tb1; st.bands++; st.wire_px += w * h;
        int hb = (int)((tb2 - tb0) / 25); st.band_h[hb > 31 ? 31 : hb]++;
        k ^= 1;
        y += h;
    }
    int64_t tn = esp_timer_get_time();
    board_lcd_sync();                                                    // returns once all is sent
    st.tail += esp_timer_get_time() - tn;
}

static int hist_pct(const int *h, int n, int total, float p)
{
    int want = (int)(total * p + 0.999f), c = 0;
    for (int i = 0; i < n; i++) { c += h[i]; if (c >= want) return i; }
    return n - 1;
}

volatile bool gfx_stats_hold;          // a measuring window (perf.c "pwin") is open: the periodic log leaves the counts alone
void gfx_log_stats_quiet(void) { memset(&st, 0, sizeof st); }

void gfx_log_stats(void) { if (!gfx_stats_hold) gfx_log_stats_now(); }

char gfx_speed[96];
#ifndef gfx_trunc
bool gfx_trunc;
#endif
void gfx_log_stats_now(void)
{
    gfx_stats_t s = st;
    memset(&st, 0, sizeof st);
    if (!s.sends) return;
    float n = s.sends;
    if (s.frames) ESP_LOGI("gfx", "loop: %d frames, drawing %.2f ms (max %.1f), waiting for a buffer %.2f ms, %.0fk px damaged a frame",
                           s.frames, s.ldraw / 1000.0 / s.frames, s.ldraw_max / 1000.0, s.begin_wait / 1000.0 / s.frames, s.px / 1000.0 / s.frames);
    ESP_LOGI("gfx", "send split per send: conv %.2f clear %.2f draw_bitmap %.2f tail %.2f ms; %d bands, %.0fk px on the wire",
             s.conv / n / 1000, s.clear / n / 1000, s.draw / n / 1000, s.tail / n / 1000, (int)(s.bands / n), s.wire_px / n / 1000);
    extern int64_t qspi_us_issue, qspi_us_wait;
    ESP_LOGI("gfx", "qspi per send: queueing %.2f ms, waiting %.2f ms", qspi_us_issue / n / 1000, qspi_us_wait / n / 1000);
    qspi_us_issue = qspi_us_wait = 0;
    ESP_LOGI("gfx", "band us p50 %d p95 %d max<%d", hist_pct(s.band_h, 32, s.bands, 0.5f) * 25 + 25,
             hist_pct(s.band_h, 32, s.bands, 0.95f) * 25 + 25, hist_pct(s.band_h, 32, s.bands, 1.0f) * 25 + 25);
    if (s.gap_n > 1) {
        double m = (double)s.gap_sum / s.gap_n, sd = sqrt((double)s.gap_sq / s.gap_n - m * m);
        if (s.ahead + s.behind + s.te_missed) ESP_LOGI("gfx", "refresh-timed sends: %d at once, %d waited for their window, %d with no window or no refresh edges", s.ahead, s.behind, s.te_missed);
        ESP_LOGI("gfx", "present interval ms: mean %.2f sd %.2f p50 %d p95 %d p99 %d max %.1f (n %d)", m / 1000, sd / 1000,
                 hist_pct(s.gap_h, 64, s.gap_n, 0.5f) + 1, hist_pct(s.gap_h, 64, s.gap_n, 0.95f) + 1,
                 hist_pct(s.gap_h, 64, s.gap_n, 0.99f) + 1, s.gap_max / 1000.0, s.gap_n);
        if (s.gap_n >= 20 && s.frames)
            snprintf(gfx_speed, sizeof gfx_speed, "A frame in %d ms (p95 %d), draw %d (max %d), send %d, n %d",
                     hist_pct(s.gap_h, 64, s.gap_n, 0.5f) + 1, hist_pct(s.gap_h, 64, s.gap_n, 0.95f) + 1,
                     (int)(s.ldraw / 1000 / s.frames), (int)(s.ldraw_max / 1000), (int)(s.draw / n / 1000), s.gap_n);
    }
}

// Sends are timed against the panel's refresh (its tearing-effect line, board.c), so a frame never lands half over the
// last one. Each refresh blanks for ~0.6 ms after its edge, then scans the rows top to bottom in the rest of the
// ~16.8 ms period. Writing rows y0…y1 in S (predicted from the last sends, with margin) is tear-free when, for some
// refresh k, the writes stay behind refresh k − 1's scan (it shows all of the old frame) and ahead of refresh k's (it
// shows all of the new): rows are written at an even rate, so it's enough to check the first and last row. The send
// starts at the earliest such moment: right away when it fits (a fast send just after an edge, or a slow one once
// the scan has passed its first row), otherwise when the next window opens. "te" 0 (setting) sends at once, as before.
volatile int gfx_te_mode = 1;
volatile int64_t gfx_send_occ_us;        // the last send, from taking the frame to its end (the frame loop paces by it)
static float ns_px = 100;                // what a pixel of the damaged rectangle has been costing (predicts sends)
#ifndef HOST
// the send timer wakes the sender with a task notification (a semaphore cost ~90 B of internal RAM)
static TaskHandle_t sender_task;
static esp_timer_handle_t at_timer;
static void at_fire(void *arg) { xTaskNotifyGive(sender_task); }
static void wait_until(int64_t t)
{
    int64_t d = t - esp_timer_get_time();
    if (d < 50) return;
    esp_timer_stop(at_timer);                // (still armed if the last wait timed out)
    ulTaskNotifyTake(pdTRUE, 0);             // a stale wake from a wait that timed out
    esp_timer_start_once(at_timer, d);
    // a wake can come early (a stale notification): wait until the time is reached
    for (int i = 0; i < 4 && esp_timer_get_time() < t - 50; i++) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS((t - esp_timer_get_time()) / 1000 + 2));
}
#endif

__attribute__((weak)) bool board_live_frame(const uint8_t *f) { (void)f; return false; }

static void sender(void *arg)
{
    send_t job;
    int held = -1;                           // the live frame the display keeps
#ifndef HOST
    sender_task = xTaskGetCurrentTaskHandle();
    const esp_timer_create_args_t ta = { .callback = at_fire, .name = "send-at" };
    esp_timer_create(&ta, &at_timer);
#endif
    for (;;) {
        xQueueReceive(to_send, &job, portMAX_DELAY);
        int px = (job.r.x1 - job.r.x0) * (job.r.y1 - job.r.y0);
        int64_t edge = 0;
        int64_t got = esp_timer_get_time();
#ifndef HOST
        if (gfx_te_mode && px > 0) {
            int64_t e;
            board_te_count(&e);
            int P = board_te_period_us();
            if (P > 0 && got - e < 3 * P) {
                const int blank = 620, scan = P - blank, margin = 200;
                int64_t S = (int64_t)(ns_px * px * 1.15f / 1000) + 300;
                int64_t r0 = blank + (int64_t)job.r.y0 * scan / FIG_H, r1 = blank + (int64_t)job.r.y1 * scan / FIG_H;
                int64_t start = -1;
                for (int k = 0; k < 4 && start < 0; k++) {
                    int64_t ek = e + (int64_t)k * P;
                    int64_t lo = got, v;
                    if ((v = ek - P + r0) > lo) lo = v;           // behind refresh k − 1 at the first row
                    if ((v = ek - P + r1 - S) > lo) lo = v;       // … and at the last
                    int64_t hi = ek + r0;                         // ahead of refresh k at the first row
                    if ((v = ek + r1 - S) < hi) hi = v;           // … and at the last
                    if (lo + margin <= hi - margin) start = lo + margin;
                }
                if (start < 0) { start = got; st.te_missed++; }  // longer than any window: as soon as possible
                else if (start - got > 300) st.behind++; else st.ahead++;
                wait_until(start);
                edge = e;
            } else st.te_missed++;
        }
#endif
        int64_t t0 = esp_timer_get_time();
        if (last_start && t0 - last_start < 1000000) {
            int g = (int)(t0 - last_start);
            st.gap_sum += g; st.gap_sq += (int64_t)g * g; st.gap_n++; if (g > st.gap_max) st.gap_max = g;
            st.gap_h[g / 1000 > 63 ? 63 : g / 1000]++;
        }
        last_start = t0;
        bool keeps = job.live && board_live_frame(fbs[job.which]);
        if (keeps) { }
        else if (job.nr > 0) for (int k = 0; k < job.nr; k++) send_frame(fbs[job.which], job.rs[k]);   // a frame of regions
        else send_frame(fbs[job.which], job.r);
        int64_t t1 = esp_timer_get_time();
        gfx_send_us += t1 - t0;
        gfx_send_px += px;
        gfx_sends++;
        if (px > 20000) ns_px = ns_px * 0.8f + 0.2f * (t1 - t0) * 1000.0f / px;
        gfx_send_occ_us = t1 - got;
        if (job.mark) {
            // the frame drawn from the touch's first sample: when it was queued, when its send started (at or after the
            // refresh edge), and when the scan shows its first changed row (ahead: as the row is written; behind: one
            // period after the scan passed it)
            int P = 16825;
#ifndef HOST
            if (board_te_period_us() > 0) P = board_te_period_us();
#endif
            const int blank = 620, scan = P - blank;
            int64_t row = edge ? edge + blank + (int64_t)job.r.y0 * scan / FIG_H : t0;
            while (edge && row < t0) row += P;
            ESP_LOGI("gfx", "touch to photon: sampled +0, queued +%.1f, send starts +%.1f, its first row on the glass ~+%.1f ms (rect y %d-%d)",
                     (mark_queued - job.mark) / 1000.0, (t0 - job.mark) / 1000.0, (row - job.mark) / 1000.0, job.r.y0, job.r.y1);
        }
        st.sends++;
        if (bs.on && job.r.x0 < job.r.x1 && ++bs.skip >= bs.every) {
            bs.skip = 0;
            if (!burst_keep(shadow)) bs.on = false;      // full: it ends with what it has
            else {
                bs.at[bs.n] = esp_timer_get_time();
                if (bs.n + 1 >= bs.max) bs.on = false;
                bs.n++;
            }
        }
        if (!keeps) xSemaphoreGive(idle[job.which]);
        if (held >= 0 && held != job.which) xSemaphoreGive(idle[held]);
        held = keeps ? job.which : -1;
        if (job.both) xSemaphoreGive(idle[job.which ^ 1]);
    }
}

// What changed, by tiles (gfx.h, gfx_op): the frame's hash again for each of TN × TN tiles, each of only the calls whose
// box reaches it. Two frames' tiles compared say where they differ, and only that is drawn and sent (gfx_damage).
#define TN GFX_DAMAGE_MAX
typedef struct { uint32_t t[TN * TN], wide; } tiles_t;   // wide: what was hashed with no box, so it may be anywhere
static tiles_t *tiles;                   // [2], PSRAM: the panel's frame's (tl_panel) and this pass's
static int tl_panel;
static bool tl_valid;                    // the panel's tiles describe what it shows
static bool panel_valid;                 // panel_hash describes the panel
static bool tl_no;                       // this pass drew part of itself under a clip of its own (nav's rows): no tiles

void gfx_init(void)
{
    for (int i = 0; i < 2; i++) {
        fbs[i] = heap_caps_calloc(FIG_W * FIG_H, 3, MALLOC_CAP_SPIRAM);
        band[i] = heap_caps_malloc(FIG_W * BAND_LINES * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        idle[i] = xSemaphoreCreateBinary();
        xSemaphoreGive(idle[i]);
        drawn[i] = (rect_t){ 0, 0, 0, 0 };
    }
    fb = fbs[0];
    stp = heap_caps_calloc(1, sizeof *stp, MALLOC_CAP_SPIRAM);
    if (!stp) stp = calloc(1, sizeof *stp);
    tables_init();
    tiles = heap_caps_calloc(2, sizeof *tiles, MALLOC_CAP_SPIRAM);   // (no room: whole frames)
#ifndef HOST
    char tv[4] = "";
    if (settings_get("te", tv, sizeof tv) && tv[0] == '0') gfx_te_mode = 0;
#endif
    to_send = xQueueCreate(1, sizeof(send_t));
    // above the tube's strips on the second core: it wakes for each band and keeps the panel's DMA fed
    xTaskCreatePinnedToCore(sender, "send", 4096, NULL, 6, NULL, 1);
    { extern void gfx_capture_init(void); gfx_capture_init(); }
}

uint8_t *gfx_rgb(void) { return fb; }
uint8_t *gfx__frame(int i) { return fbs[i & 1]; }

void gfx_invalidate(void) { all = true; }

// ----- a transition the board shows (gfx.h gfx_move) -----
__attribute__((weak)) bool board_moves(void) { return false; }
__attribute__((weak)) void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed) { (void)top; (void)under; (void)how; (void)out; (void)speed; }
static bool move_next, moving;           // fbs[cur] kept back by gfx_end, fbs[cur ^ 1] the panel's; both idle taken
void gfx_move_next(void) { gfx_live_end(); move_next = true; }
bool gfx_moving(void) { return moving; }
void gfx_move(int how, bool fresh_top, float out, float speed) { board_move(fbs[fresh_top ? cur : cur ^ 1], fbs[fresh_top ? cur ^ 1 : cur], (board_move_t)how, out, speed); }
void gfx_move_end(bool landed)
{
    if (!moving) return;
    moving = false;
    const rect_t whole = { 0, 0, FIG_W, FIG_H };
    // whole: the panel shows the two wherever they were
    send_t job = { .which = landed ? cur : cur ^ 1, .r = whole, .both = true };
    xQueueSend(to_send, &job, portMAX_DELAY);
    last_r = whole;
    if (landed) cur ^= 1;
    else { all = true; panel_valid = tl_valid = false; }        // (the hash and the tiles are the kept frame's)
}
// ----- frames one after another (gfx.h gfx_live_next) -----
static bool live_next, live;             // fbs[cur ^ 1] stays with the display
void gfx_live_next(bool on) { live_next = on; }
bool gfx_live(void) { return live; }
void gfx_live_end(void)
{
    if (!live) return;
    live = false;
    last_r = (rect_t){ 0, 0, FIG_W, FIG_H };
    send_t job = { .which = cur ^ 1, .r = last_r };
    xQueueSend(to_send, &job, portMAX_DELAY);
}

/// The round glass's corners go black: a zoom out shows them.
static void corners_black(uint8_t *f)
{
    for (int y = 0; y < FIG_H; y++) {
        int a, b; shape_round_inset(y, &a, &b);
        memset(f + y * FIG_W * 3, 0, a * 3); memset(f + (y * FIG_W + b) * 3, 0, (FIG_W - b) * 3);
    }
}

// ----- retained frames (gfx.h: a screen's moving part, API 1.9) -----

void gfx_frame_clip(int x0, int y0, int x1, int y1)
{
#if GFX_SCALED
    fc_req = (rect_t){ x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0, x1 > FIG_REF_W ? FIG_REF_W : x1, y1 > FIG_REF_H ? FIG_REF_H : y1 };
    x0 = (int)floorf(gfx_px(x0)); y0 = (int)floorf(gfx_px(y0)); x1 = (int)ceilf(gfx_px(x1)); y1 = (int)ceilf(gfx_px(y1));
#endif
    gfx__frame_clip_set_px(x0, y0, x1, y1);
}
void gfx__frame_clip_set_px(int x0, int y0, int x1, int y1)
{
    // on even pixels, as the panel takes its windows (send_frame): everything sent is drawn
    x0 &= ~1; y0 &= ~1; x1 = (x1 + 1) & ~1; y1 = (y1 + 1) & ~1;
    fc = (rect_t){ x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0, x1 > FIG_W ? FIG_W : x1, y1 > FIG_H ? FIG_H : y1 };
    if (fc.x1 < fc.x0) fc.x1 = fc.x0;
    if (fc.y1 < fc.y0) fc.y1 = fc.y0;
    fc_on = tl_no = true;
    shape__clip_apply();
}
void gfx_frame_clip_off(void) { fc_on = false; shape__clip_apply(); }
bool gfx__frame_clip_px(int *x0, int *y0, int *x1, int *y1)
{
    if (!fc_on) return false;
    *x0 = fc.x0; *y0 = fc.y0; *x1 = fc.x1; *y1 = fc.y1;
    return true;
}
bool gfx_frame_clip_get(int *x0, int *y0, int *x1, int *y1)
{
#if GFX_SCALED
    if (!fc_on) return false;
    *x0 = fc_req.x0; *y0 = fc_req.y0; *x1 = fc_req.x1; *y1 = fc_req.y1;
    return true;
#else
    return gfx__frame_clip_px(x0, y0, x1, y1);
#endif
}
void gfx_retain(void) { if (fc_on || nreg) retain = true; }
void gfx_retain_next(void) { keep_next = true; }
static int ring_r, ring_box[4];          // gfx_ring_next: the next frame's (0: none)
bool gfx_ring_ok(void) { return board_frames && !GFX_SCALED; }
void gfx_ring_next(int r, const int box[4]) { keep_next = true; ring_r = r; memcpy(ring_box, box, sizeof ring_box); }
static void clear_part(int x0, int y, int x1) { memset(fb + (y * FIG_W + x0) * 3, 0, (x1 - x0) * 3); }
static void dither_part(int x0, int y, int x1) { gfx__dither(fb, x0, y, x1, y + 1); }
/// What a ring's frame redraws, a row at a time: outside the circle, and the box.
static void ring_rows(void (*part)(int x0, int y, int x1))
{
    const int bx0 = ring_box[0] < 0 ? 0 : ring_box[0], bx1 = ring_box[2] > FIG_W ? FIG_W : ring_box[2];
    for (int y = 0; y < FIG_H; y++) {
        const int dy = 2 * y + 1 - FIG_H, q = 4 * ring_r * ring_r - dy * dy;     // (in half pixels, to the row's middle)
        const int in = q > 0 ? (int)(sqrtf((float)q) / 2) : 0;                   // how far each side of the middle it keeps
        part(0, y, FIG_W / 2 - in);
        part(FIG_W / 2 + in, y, FIG_W);
        if (y >= ring_box[1] && y < ring_box[3] && bx0 < bx1) part(bx0, y, bx1);
    }
}
static void clear_rect(rect_t r);
/// The frame clip now is one of this retained frame's regions (os.c: a screen's moving parts, .moving_boxes): each is
/// drawn under its own clip, after this, and gfx_end sends each on its own (the panel keeps what's between them).
void gfx_frame_region(void)
{
    if (!regs) regs = heap_caps_calloc(GFX_REGIONS, sizeof(rect_t), MALLOC_CAP_SPIRAM);
    if (regs && fc_on && nreg < GFX_REGIONS) regs[nreg++] = fc;
    if (keep) clear_rect(fc);
}

// ----- the frame's hash (gfx.h, "unchanged frames are not drawn or sent") -----

static uint32_t hz;                      // the running hash of what this pass draws
static bool hz_dirty;                    // something drew that the hash can't describe
static bool probing;
static uint32_t panel_hash;              // the hash of the frame last sent (what the panel shows)
static bool last_stable;                 // the last frame drawn equalled the one before it
volatile int gfx_skipped;
bool gfx_skip_off;

static bool hz_hold;                     // gfx_hash_hold: a token stands for what's drawn now

static bool tl_commit;                   // the frame being drawn is a gfx_damage's: its hash and tiles are its probe's
static uint32_t probe_hz;
static bool op_any;                      // this pass had one
static bool op_on;                       // between gfx_op and gfx_op_skip
static rect_t op_r;                      // its box
static uint32_t op_h, st_h[GFX_STATES];  // its hash; the clips' it's drawn under
static int st_on = -1;

static inline uint32_t mix(uint32_t h, uint32_t w) { h = (h ^ w) * 16777619u; return h ^ h >> 15; }
static inline void hz_word(uint32_t w)
{
    if (op_on) { op_h = mix(op_h, w); return; }
    hz = mix(hz, w);
    if (st_on >= 0) st_h[st_on] = mix(st_h[st_on], w);
    else if (tiles) { uint32_t *q = &tiles[tl_panel ^ 1].wide; *q = mix(*q, w); }
}
void gfx_state(int which)
{
    if (hz_hold) return;
    st_on = which;
    if (st_on >= 0) st_h[st_on] = 0;
}
void gfx_op(float x0, float y0, float x1, float y1)
{
    // three pixels more each side: antialiasing, and what rounds outward (NaN: that side's edge)
    const float lo = -8, hx = FIG_W + 8, hy = FIG_H + 8;
    op_r.x0 = (int)(x0 > lo ? x0 < hx ? x0 : hx : lo) - 3; op_r.y0 = (int)(y0 > lo ? y0 < hy ? y0 : hy : lo) - 3;
    op_r.x1 = (int)(x1 < hx ? x1 > lo ? x1 : lo : hx) + 4; op_r.y1 = (int)(y1 < hy ? y1 > lo ? y1 : lo : hy) + 4;
    op_h = 2166136261u;
    op_on = op_any = true;
}
bool gfx_op_skip(void)
{
    if (!op_on) return probing;
    op_on = false;
    if (!hz_hold) {
        uint32_t h = op_h;
        hz = mix(hz, h);
        if (tiles) {
            for (int i = 0; i < GFX_STATES; i++) h = mix(h, st_h[i]);
            int x0 = op_r.x0 < 0 ? 0 : op_r.x0, y0 = op_r.y0 < 0 ? 0 : op_r.y0;
            int x1 = op_r.x1 > FIG_W ? FIG_W : op_r.x1, y1 = op_r.y1 > FIG_H ? FIG_H : op_r.y1;
            if (x0 < x1 && y0 < y1) {
                x0 = x0 * TN / FIG_W; x1 = (x1 - 1) * TN / FIG_W; y0 = y0 * TN / FIG_H; y1 = (y1 - 1) * TN / FIG_H;
                for (int y = y0; y <= y1; y++) {
                    uint32_t *q = tiles[tl_panel ^ 1].t + y * TN;
                    for (int x = x0; x <= x1; x++) q[x] = mix(q[x], h);
                }
            }
        }
    }
    return probing || (fc_on && (op_r.x1 <= fc.x0 || op_r.x0 >= fc.x1 || op_r.y1 <= fc.y0 || op_r.y0 >= fc.y1));
}

// ----- pictures of what moves (gfx.h gfx_sprite) -----
__attribute__((weak)) bool board_picture(uint8_t *px, int pitch, int w, int h, const uint8_t *src, int sw, int sh, int alpha) { (void)px; (void)pitch; (void)w; (void)h; (void)src; (void)sw; (void)sh; (void)alpha; return false; }
#define SPRITES 24
#define SPRITE_ROOM ((size_t)414 * 104 * 8 * 3)     // bytes at most: what the glass holds of a list's rows, and one more
static struct { uint32_t id; int w, h, seen; uint8_t *px; } sprs[SPRITES];     // (px NULL: none); seen: the frame it was last in
static size_t spr_sum;
static int spr_frame;                               // the frame being drawn (gfx_begin)
static const void *spr_of;                          // whose
static bool spr_no;                                 // the board can't: drawn, this motion
static void spr_free(int k) { if (sprs[k].px) { heap_caps_free(sprs[k].px); spr_sum -= (size_t)sprs[k].w * sprs[k].h * 3; } sprs[k].px = NULL; sprs[k].seen = 0; }
void gfx_sprites_drop(void)
{
    if (!spr_of) return;
    for (int k = 0; k < SPRITES; k++) spr_free(k);
    spr_of = NULL; spr_no = false;
}
/// A place for a picture of n bytes: the one longest out of sight goes while there is no room. -1: all are in sight.
static int spr_new(size_t n)
{
    for (;;) {
        int k = 0;
        for (int j = 1; j < SPRITES; j++) if (sprs[j].seen < sprs[k].seen) k = j;
        if (!sprs[k].px && spr_sum + n <= SPRITE_ROOM && (sprs[k].px = heap_caps_malloc(n, MALLOC_CAP_SPIRAM))) { spr_sum += n; return k; }
        for (int j = 0; j < SPRITES; j++) if (sprs[j].px && (!sprs[k].px || sprs[j].seen < sprs[k].seen)) k = j;
        if (!sprs[k].px || sprs[k].seen >= spr_frame - 1) return -1;
        spr_free(k);
    }
}
/// What draw puts into w × h px at the middle of the frame, into out; the frame is left as it was.
static void sprite_take(int w, int h, uint8_t *out, void (*draw)(void *ctx, int x, int y), void *ctx)
{
    const int x = (FIG_W - w) / 2 & ~1, y = (FIG_H - h) / 2 & ~1, row = w * 3;
    uint8_t *at = fb + (y * FIG_W + x) * 3;
    for (int j = 0; j < h; j++) { memcpy(out + j * row, at + j * FIG_W * 3, row); memset(at + j * FIG_W * 3, 0, row); }
    const int c0 = cov_y0, c1 = cov_y1;
    shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
    gfx__frame_clip_set_px(x, y, x + w, y + h);
    hz_hold = true;
    draw(ctx, x, y);
    hz_hold = false;
    gfx_frame_clip_off();
    shape_clip_reset(); cov_y0 = c0; cov_y1 = c1;
    for (int j = 0; j < h; j++) for (int i = 0; i < row; i++) {         // the two change places
        uint8_t *p = at + j * FIG_W * 3 + i, *q = out + j * row + i, t = *p;
        *p = *q; *q = t;
    }
}
bool gfx_blank(void) { return !op_any && !hz_dirty; }
bool gfx_sprite(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx,
                float fx, float fy, float fw, float fh, int y0, int y1, float a)
{
    if (!live_next || fc_on || GFX_SCALED || sw < 2 || sh < 2 || sw > FIG_W || sh > FIG_H) return false;
    if (spr_of != of) { gfx_sprites_drop(); spr_of = of; }
    if (spr_no) return false;
    const int x = (int)floorf(fx + 0.5f), y = (int)floorf(fy + 0.5f), w = (int)(fw + 0.5f), h = (int)(fh + 0.5f);
    if (w < 2 || h < 2 || x < 0 || x + w > FIG_W) return false;
    int k = 0;
    while (k < SPRITES && !(sprs[k].px && sprs[k].id == id && sprs[k].w == sw && sprs[k].h == sh)) k++;
    if (k == SPRITES) {
        if (probing || (k = spr_new((size_t)sw * sh * 3)) < 0) return false;
        sprs[k].id = id; sprs[k].w = sw; sprs[k].h = sh;
        sprite_take(sw, sh, sprs[k].px, draw, ctx);
    }
    if (!probing) sprs[k].seen = spr_frame;
    const uint8_t *px = sprs[k].px;
    const float v[5] = { (float)x, (float)y, (float)w, (float)h, a };
    gfx_op(x, y, x + w, y + h); gfx_hash_f(201, v, 5); gfx_hash_bytes(&px, sizeof px); gfx_hash_bytes(&id, sizeof id);
    if (gfx_op_skip()) return true;
    if (y0 < 0) y0 = 0;
    if (y1 > FIG_H) y1 = FIG_H;
    // cut at the glass's end: whole rows of the picture, so the cut edge may sit half a row off (at the rim, moving)
    int s0 = 0, s1 = sh, d0 = y, d1 = y + h;
    if (d0 < y0) { s0 = (y0 - y) * sh / h; d0 = y0; }
    if (d1 > y1) { s1 = (y1 - y) * sh / h; d1 = y1; }
    const int alpha = (int)(a * 255 + 0.5f);
    if (d1 - d0 < 2 || s1 - s0 < 2 || alpha <= 0) return true;
    if (!board_picture(fb + (d0 * FIG_W + x) * 3, FIG_W * 3, w, d1 - d0, px + s0 * sw * 3, sw, s1 - s0, alpha > 255 ? 255 : alpha)) { spr_no = true; return false; }
    gfx_touch(x, d0, x + w, d1);
    return true;
}
static void pass_begin(void)             // a pass of drawing, probe or not, hashes from nothing
{
    hz = 2166136261u; hz_dirty = tl_no = op_on = op_any = false; st_on = -1;
    memset(st_h, 0, sizeof st_h);
    if (tiles) memset(&tiles[tl_panel ^ 1], 0, sizeof *tiles);
}
void gfx_hash_hold(bool on) { hz_hold = on; }
void gfx_hash_f(int tag, const float *v, int n)
{
    if (hz_hold) return;
    hz_word(0x9E370000u | (uint32_t)tag);
    for (int i = 0; i < n; i++) { uint32_t w; memcpy(&w, &v[i], 4); hz_word(w); }
}
void gfx_hash_bytes(const void *p, size_t n)
{
    if (hz_hold) return;
    const uint8_t *b = p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    hz_word(h ^ (uint32_t)n);
}
void gfx_hash_dirty(void) { if (!hz_hold) hz_dirty = true; }
bool gfx_probing(void) { return probing; }
bool gfx_probe_worth(void) { return !gfx_skip_off && last_stable && panel_valid && !all && !gfx_want_snap; }
bool gfx_retain_ok(void) { return !gfx_skip_off && panel_valid && !all && !gfx_want_snap && begun >= 2; }
uint32_t gfx_probe_hash(bool *dirty)
{
    probing = false;
    if (dirty) *dirty = hz_dirty;
    return hz;
}
static void clip_reset(void)   // every pass starts unclipped
{
    shape_clip_reset(); cov_y0 = 0; cov_y1 = FIG_H;
#if GFX_SCALED
    cov_ry0 = 0; cov_ry1 = FIG_REF_H;
#endif
}
void gfx_probe_begin(void) { probing = true; clip_reset(); pass_begin(); }
bool gfx_probe_end(void)
{
    probing = false;
    bool same = !hz_dirty && panel_valid && hz == panel_hash;
    if (!same) last_stable = false;
    return same;
}
bool gfx_damage_worth(void) { return tiles && tl_valid && gfx_retain_ok(); }
int gfx_damage(int r[GFX_DAMAGE_MAX][4])
{
    probing = false;
    const tiles_t *was = &tiles[tl_panel], *is = &tiles[tl_panel ^ 1];
    if (hz_dirty || tl_no || was->wide != is->wide) return -1;
    #define EDGE(i, size) (((i) * (size) + TN - 1) / TN)      // the tile's first pixel (gfx_op_skip's x · TN / FIG_W)
    int n = 0;
    for (int y = 0; y < TN; y++) {
        int a = TN, b = -1;
        for (int x = 0; x < TN; x++) if (was->t[y * TN + x] != is->t[y * TN + x]) { if (x < a) a = x; b = x; }
        if (b < 0) continue;
        r[n][0] = (int)floorf(gfx_ref(EDGE(a, FIG_W))); r[n][2] = (int)ceilf(gfx_ref(EDGE(b + 1, FIG_W)));
        r[n][1] = (int)floorf(gfx_ref(EDGE(y, FIG_H))); r[n][3] = (int)ceilf(gfx_ref(EDGE(y + 1, FIG_H)));
        n++;
    }
    #undef EDGE
    probe_hz = hz;
    if (!n) { last_stable = hz == panel_hash; panel_hash = hz; tl_panel ^= 1; }   // (not stable: something moves, unseen)
    return n;
}
void gfx_damage_commit(void) { tl_commit = true; tl_panel ^= 1; }
void gfx_skip(void) { gfx_skipped++; }
bool gfx_wait_idle(int ms)
{
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        if (xSemaphoreTake(idle[i], pdMS_TO_TICKS(ms)) == pdTRUE) xSemaphoreGive(idle[i]);
        else ok = false;
    }
    return ok;
}

void gfx_frame_clip_end_clean(void)
{
    // what writers that don't clip drew outside the clip goes back to black now (another layer draws there next)
    if (!probing && fc_on)
        for (int k = 0; k < nraw; k++) {
            rect_t q = raw[k];
            for (int y = q.y0; y < q.y1; y++) {
                uint8_t *row = fb + y * FIG_W * 3;
                if (y < fc.y0 || y >= fc.y1) { memset(row + q.x0 * 3, 0, (q.x1 - q.x0) * 3); continue; }
                if (q.x0 < fc.x0) memset(row + q.x0 * 3, 0, ((q.x1 < fc.x0 ? q.x1 : fc.x0) - q.x0) * 3);
                if (q.x1 > fc.x1) { int a = q.x0 > fc.x1 ? q.x0 : fc.x1; memset(row + a * 3, 0, (q.x1 - a) * 3); }
            }
        }
    nraw = 0;
    gfx_frame_clip_off();
}

// ----- a layer kept as a picture (gfx.h gfx_snap_*): a screen that doesn't change while it moves (nav's screen under an
// opening app, or leaving one) is drawn once into a frame of its own, then each frame copied transformed and dimmed, only
// where the other layer leaves room: drawing the launcher (45 ms) and painting the app's disc black (13–25 ms) every
// frame made opening an app 11 fps on the board (2026-11-05) -----
static uint8_t *lsnap;                    // FIG_W × FIG_H × 3, PSRAM, on first use
static int16_t *lsnap_x;                  // each row's drawn extent [x0, x1) in the picture (2 × FIG_H; x0 ≥ x1: none)
static bool lsnap_on;
static uint8_t *lsnap_saved_fb;
static bool lsnap_saved_fc;
static void lsnap_mark(int x0, int y0, int x1, int y1)
{
    for (int y = y0; y < y1; y++) {
        if (x0 < lsnap_x[2 * y]) lsnap_x[2 * y] = (int16_t)x0;
        if (x1 > lsnap_x[2 * y + 1]) lsnap_x[2 * y + 1] = (int16_t)x1;
    }
}
bool gfx_snap_begin(void)
{
    if (probing) return false;
    if (!lsnap) lsnap = heap_caps_calloc(1, FIG_W * FIG_H * 3 + 16, MALLOC_CAP_SPIRAM);     // (black; snap_run reads ahead)
    if (!lsnap_x) lsnap_x = heap_caps_calloc(2 * FIG_H, sizeof(int16_t), MALLOC_CAP_SPIRAM);  // (0, 0: empty rows)
    if (!lsnap || !lsnap_x) return false;
    // only the rows the last picture drew need clearing; then every row starts empty
    for (int y = 0; y < FIG_H; y++) {
        int a = lsnap_x[2 * y], b = lsnap_x[2 * y + 1];
        if (a < b) memset(lsnap + (y * FIG_W + a) * 3, 0, (b - a) * 3);
        lsnap_x[2 * y] = FIG_W; lsnap_x[2 * y + 1] = 0;
    }
    lsnap_on = true;
    lsnap_saved_fb = fb; lsnap_saved_fc = fc_on;
    fb = lsnap; fc_on = false;
    clip_reset(); shape__clip_apply();
    hz_hold = true;
    return true;
}
void gfx_snap_end(void)
{
    hz_hold = false; lsnap_on = false;
    fb = lsnap_saved_fb; fc_on = lsnap_saved_fc;
    nraw = 0;
    clip_reset(); shape__clip_apply();
}
void gfx_snap_release(void)              // the transition is over: its picture (a whole frame) goes back to the heap
{
    heap_caps_free(lsnap); lsnap = NULL;
    heap_caps_free(lsnap_x); lsnap_x = NULL;
}
// The screen is drawn a strip at a time (clipped to it, as a retained frame is), each shrunk before the next: a whole
// frame is 650 KB in one block, which the watch usually can't spare with apps loaded. The picture is kept packed: n + 1
// row offsets, then each row as runs of (length, r, g, b). A screen is mostly black and flat colour, so that is a small
// part of the n × n × 3 it shows.
#define THUMB_MAX 256
uint8_t *gfx_thumb_take(int n, void (*draw)(void *ctx), void *ctx)
{
    if (probing || lsnap_on || n <= 0 || n > FIG_H || n > THUMB_MAX) return NULL;
    size_t cap = 16 * 1024, len = (size_t)(n + 1) * 4;
    uint8_t *px = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!px) return NULL;
    bool full = false;                               // no memory for more of it: given up
    int rows = 128;                                  // a strip's height: less when memory is short
    uint8_t *strip = NULL;
    for (; !strip && rows >= 16; rows /= 2) {
        strip = heap_caps_malloc((size_t)FIG_W * (rows + 4) * 3 + 16, MALLOC_CAP_SPIRAM);
        if (strip) break;
    }
    if (!strip) { heap_caps_free(px); return NULL; }
    uint8_t *was = fb;
    const bool wasFc = fc_on, wasHold = hz_hold, wasNo = tl_no, wasRetain = retain;
    const rect_t wasClip = fc;
    hz_hold = true;
    for (int j = 0, end; j < n; j = end) {           // the thumbnail's rows j … end − 1 come from one strip
        const int from = j * FIG_H / n & ~1;
        for (end = j + 1; end < n && (end + 1) * FIG_H / n - from <= rows; end++) {}
        const int to = (end * FIG_H / n + 1) & ~1;
        memset(strip, 0, (size_t)FIG_W * (to - from) * 3);
        fb = strip - (size_t)from * FIG_W * 3;       // (only rows from … to are written: the frame clip)
        gfx__frame_clip_set_px(0, from, FIG_W, to);
        draw(ctx);
        for (int v = j; v < end && !full; v++) {
            uint8_t line[THUMB_MAX * 3];
            const int y0 = v * FIG_H / n, y1 = (v + 1) * FIG_H / n > y0 ? (v + 1) * FIG_H / n : y0 + 1;
            for (int i = 0; i < n; i++) {
                const int x0 = i * FIG_W / n, x1 = (i + 1) * FIG_W / n > x0 ? (i + 1) * FIG_W / n : x0 + 1;
                unsigned r = 0, g = 0, b = 0, k = 0;
                for (int y = y0; y < y1; y++)
                    for (const uint8_t *p = strip + ((y - from) * FIG_W + x0) * 3, *e = p + (x1 - x0) * 3; p < e; p += 3, k++) { r += p[0]; g += p[1]; b += p[2]; }
                uint8_t *q = line + i * 3;
                q[0] = (uint8_t)(r / k); q[1] = (uint8_t)(g / k); q[2] = (uint8_t)(b / k);
            }
            if (cap - len < (size_t)n * 4) {             // (a row's worst: every pixel its own run)
                uint8_t *more = heap_caps_realloc(px, cap * 2, MALLOC_CAP_SPIRAM);
                if (!more) { full = true; break; }
                px = more; cap *= 2;
            }
            ((uint32_t *)px)[v] = (uint32_t)len;
            for (int i = 0, run; i < n; i += run) {
                for (run = 1; i + run < n && run < 255 && !memcmp(line + i * 3, line + (i + run) * 3, 3); run++) {}
                px[len++] = (uint8_t)run;
                memcpy(px + len, line + i * 3, 3);
                len += 3;
            }
        }
    }
    fb = was; fc_on = wasFc; fc = wasClip; hz_hold = wasHold; tl_no = wasNo; retain = wasRetain;
    nraw = 0;
    clip_reset(); shape__clip_apply();
    heap_caps_free(strip);
    if (full) { heap_caps_free(px); return NULL; }
    ((uint32_t *)px)[n] = (uint32_t)len;
    uint8_t *fit = heap_caps_realloc(px, len, MALLOC_CAP_SPIRAM);
    return fit ? fit : px;
}

// The disc out of the picture, nearest pixel: a card's size at rest is the picture's own, so it is a plain copy there, and a
// moving frame pays little more
void gfx_thumb_blit(const uint8_t *px, int n, uint32_t id, float cx, float cy, float r, float a)
{
    cx = gfx_px(cx); cy = gfx_px(cy); r = gfx_px(r);
    int A = (int)(a * 256 + 0.5f); if (A > 256) A = 256;
    if (!px || A <= 0 || r < 1) return;
    gfx_op(cx - r, cy - r, cx + r, cy + r);
    { float v[4] = { cx, cy, r, a }; gfx_hash_f(202, v, 4); gfx_hash_bytes(&id, sizeof id); }
    if (gfx_op_skip()) return;
    int y0 = (int)floorf(cy - r), y1 = (int)ceilf(cy + r);
    if (y0 < cov_y0) y0 = cov_y0;
    if (y1 > cov_y1) y1 = cov_y1;
    if (fc_on) { if (y0 < fc.y0) y0 = fc.y0; if (y1 > fc.y1) y1 = fc.y1; }
    const int32_t step = (int32_t)(65536.0f * n / (2 * r)), top = (n << 16) - 1;
    uint8_t line[THUMB_MAX * 3];                             // the picture's row last unpacked
    int have = -1;
    for (int y = y0; y < y1; y++) {
        const float dy = y + 0.5f - cy, h2 = (r + 0.5f) * (r + 0.5f) - dy * dy;
        if (h2 <= 0) continue;
        const float h = sqrtf(h2);
        int x0 = (int)floorf(cx - h), x1 = (int)ceilf(cx + h), gx0, gx1;
        shape_round_inset(y, &gx0, &gx1);                    // the glass
        if (x0 < gx0) x0 = gx0;
        if (x1 > gx1) x1 = gx1;
        if (fc_on) { if (x0 < fc.x0) x0 = fc.x0; if (x1 > fc.x1) x1 = fc.x1; }
        if (x0 >= x1) continue;
        gfx_touch(x0, y, x1, y + 1);
        int32_t fy = (int32_t)((dy + r) * step);
        fy = fy < 0 ? 0 : fy > top ? top : fy;
        if (have != fy >> 16) {
            have = fy >> 16;
            const uint32_t *at = (const uint32_t *)px;
            uint8_t *q = line;
            for (const uint8_t *s = px + at[have], *e = px + at[have + 1]; s < e; s += 4)
                for (int k = s[0]; k > 0; k--, q += 3) { q[0] = s[1]; q[1] = s[2]; q[2] = s[3]; }
        }
        const uint8_t *row = line;
        const int32_t fx0 = (int32_t)((x0 + 0.5f - cx + r) * step);
        // fully inside between in0 and in1: only the edge's pixels pay a square root
        const float hin2 = (r - 0.5f) * (r - 0.5f) - dy * dy, hin = hin2 > 0 ? sqrtf(hin2) : 0;
        int in0 = (int)ceilf(cx - hin - 0.5f), in1 = (int)floorf(cx + hin - 0.5f) + 1;
        if (in0 < x0) in0 = x0;
        if (in1 > x1) in1 = x1;
        if (in1 < in0) in1 = in0 = x1;
        for (int x = x0; x < x1; x++) {
            if (x == in0 && in1 > in0) {                     // the inside, as a run
                int32_t fx = fx0 + (x - x0) * step;
                uint8_t *d = fb + (y * FIG_W + x) * 3;
                int len = in1 - in0;
                if (A == 256 && step > 65280 && step < 65792 && fx >= 0 && (fx >> 16) + len <= n)
                    memcpy(d, row + (fx >> 16) * 3, (size_t)len * 3);
                else for (; len > 0; len--, d += 3, fx += step) {
                    const uint8_t *s = row + (fx < 0 ? 0 : fx > top ? top >> 16 : fx >> 16) * 3;
                    if (A == 256) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; }
                    else for (int k = 0; k < 3; k++) d[k] = (uint8_t)(d[k] + (((s[k] - d[k]) * A) >> 8));
                }
                x = in1 - 1;
                continue;
            }
            const float dx = x + 0.5f - cx, cov = r + 0.5f - sqrtf(dx * dx + dy * dy);
            if (cov <= 0) continue;
            const int w = cov < 1 ? (int)(A * cov) : A;
            const int32_t fx = fx0 + (x - x0) * step;
            const uint8_t *s = row + (fx < 0 ? 0 : fx > top ? top >> 16 : fx >> 16) * 3;
            uint8_t *d = fb + (y * FIG_W + x) * 3;
            for (int k = 0; k < 3; k++) d[k] = (uint8_t)(d[k] + (((s[k] - d[k]) * w) >> 8));
        }
    }
}

// pixels x0…x1 of a frame row from the picture's row srow, at weight w (0…256): sx is x0's source x (16.16), step a pixel's.
// Only the drawn part [ex0, ex1) is read, and nothing is written where it's black (the frame is)
static void snap_run(uint8_t *drow, int x0, int x1, const uint8_t *srow, int32_t sx, int32_t step, int ex0, int ex1, uint32_t w)
{
    if (w == 0 || x1 <= x0) return;
    int32_t lo = ex0 << 16, hi = ex1 << 16;
    if (sx < lo) { int n = (lo - sx + step - 1) / step; x0 += n; sx += n * step; }
    if (sx >= hi) return;
    int n = (hi - sx + step - 1) / step;
    if (n > x1 - x0) n = x1 - x0;
    const bool four = step <= 81920;                               // 4 frame pixels take 5 of the picture's at most
    for (uint8_t *d = drow + x0 * 3; n > 0; n--, sx += step, d += 3) {
        const uint8_t *p = srow + (sx >> 16) * 3;
        uint32_t v; memcpy(&v, p, 4);
        if (!(v & 0xFFFFFF)) {
            uint32_t q[3];
            while (four && n > 4 && (memcpy(q, p + 3, 12), !(q[0] | q[1] | q[2]))) { n -= 4; d += 12; sx += 4 * step; p = srow + (sx >> 16) * 3; }
            memcpy(&v, p, 4);
            if (!(v & 0xFFFFFF)) continue;
        }
        if (w < 256) v = (((v & 0xFF00FF) * w >> 8) & 0xFF00FF) | (((v & 0xFF00) * w >> 8) & 0xFF00);
        d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16);
    }
}
void gfx_snap_blit(float k, float tx, float ty, float a, float dcx, float dcy, float dr, float da)
{
    if (probing) { float v[8] = { k, tx, ty, a, dcx, dcy, dr, da }; gfx_hash_f(200, v, 8); hz_dirty = true; return; }
    if (!lsnap || a <= 0.004f || k <= 0.01f) return;
    gfx_hash_dirty();
#if GFX_SCALED
    tx = gfx_px(tx); ty = gfx_px(ty); dcx = gfx_px(dcx); dcy = gfx_px(dcy); dr = gfx_px(dr);
#endif
    int A = (int)(a * 256 + 0.5f); if (A > 256) A = 256;
    int B = (int)(A * (1 - da) + 0.5f); if (B < 0) B = 0;           // under the disc
    const float c = FIG_W / 2.0f;
    int32_t step = (int32_t)(65536.0f / k);                       // source px a destination px, 16.16
    for (int y = 0; y < FIG_H; y++) {
        if (y < cov_y0 || y >= cov_y1 || (fc_on && (y < fc.y0 || y >= fc.y1))) continue;
        int sy = (int)floorf(c + (y + 0.5f - c - ty) / k);
        if (sy < 0 || sy >= FIG_H) continue;
        int ex0 = lsnap_x[2 * sy], ex1 = lsnap_x[2 * sy + 1];          // the picture's drawn part of that row
        if (ex0 >= ex1) continue;
        int x0, x1; shape_round_inset(y, &x0, &x1);                    // the glass
        if (fc_on) { if (x0 < fc.x0) x0 = fc.x0; if (x1 > fc.x1) x1 = fc.x1; }
        // left of the disc, the pixel its edge crosses, under it, its other edge, right of it
        int end[5] = { x1, x1, x1, x1, x1 }, w[5] = { A, A, B, A, A };
        float dy = y + 0.5f - dcy;
        if (dr > 0 && fabsf(dy) < dr) {
            float h = sqrtf(dr * dr - dy * dy), el = dcx - h, er = dcx + h;
            int l = (int)floorf(el), r = (int)ceilf(er);
            end[0] = l; end[1] = l + 1; end[2] = r - 1; end[3] = r;
            w[1] = B + (int)((A - B) * (el - l)); w[3] = B + (int)((A - B) * (r - er));
        }
        for (int q = 0; q < 5 && x0 < x1; q++) {
            int e = end[q] < x1 ? end[q] : x1;
            if (e <= x0) continue;
            snap_run(fb + y * FIG_W * 3, x0, e, lsnap + sy * FIG_W * 3, (int32_t)((c + (x0 + 0.5f - c - tx) / k) * 65536.0f), step, ex0, ex1, w[q]);
            if (w[q]) gfx_touch(x0, y, e, y + 1);
            x0 = e;
        }
    }
}

static void clear_rect(rect_t r)
{
    for (int y = r.y0; y < r.y1 && r.x0 < r.x1; y++) memset(fb + (y * FIG_W + r.x0) * 3, 0, (r.x1 - r.x0) * 3);
}

void gfx_begin(void)
{
    // sent, so it can be drawn again (never more than a few ms; if the panel ever stops answering, say so and draw on)
    static int late;
    gfx_move_end(false);                             // (a frame of its own in the middle of a transition)
    int64_t tw = esp_timer_get_time();
    if (xSemaphoreTake(idle[cur], pdMS_TO_TICKS(500)) != pdTRUE) {
        // a board that shows whole frames shares its display (the watch's stock firmware): a frame waits there while the
        // screen is off or something covers figOS, and that is no fault. Restarted here, the watch froze and rebooted
        if (board_frames) ESP_LOGW("gfx", "frame %d still with the display after 500 ms", cur);
        else {
            ESP_LOGE("gfx", "frame %d not sent after 500 ms", cur);
            if (++late >= 3) esp_restart();             // the panel stopped answering: start over
        }
    } else late = 0;
    t_begin = esp_timer_get_time();
    st.begin_wait += t_begin - tw;
    gfx_begin_wait_us = t_begin - tw;
    fb = fbs[cur];
    spr_frame++;
    // nothing to clear: the sender zeroed every row it sent, and what this buffer drew is inside what it sent
    keep = keep_next && board_frames; keep_next = false;
    static bool ring_was;                                // (between two ring frames only the ring changed, and it's redrawn)
    if (keep && !(ring_r && ring_was)) {                 // the frame before last, brought up to the last
        for (int y = last_r.y0; y < last_r.y1; y++) {
            size_t o = (y * FIG_W + last_r.x0) * 3;
            memcpy(fb + o, fbs[cur ^ 1] + o, (last_r.x1 - last_r.x0) * 3);
        }
    } else if (board_frames && !keep) clear_rect(drawn[cur]);
    if (!keep) ring_r = 0;
    if (ring_r) ring_rows(clear_part);
    ring_was = ring_r;
    now = (rect_t){ FIG_W, FIG_H, 0, 0 };
    nraw = 0;
    fc_on = retain = false;
    clip_reset();
    pass_begin();
}

void gfx_touch(int x0, int y0, int x1, int y1)
{
    if (probing) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (y1 > FIG_H) y1 = FIG_H;
    if (x0 >= x1 || y0 >= y1) return;
    if (lsnap_on) lsnap_mark(x0, y0, x1, y1);
    if (fc_on) {
        if (x0 < fc.x0 || y0 < fc.y0 || x1 > fc.x1 || y1 > fc.y1) {
            // a writer that doesn't clip (a bitmap blit): keep its box to clear at gfx_end; past RAW_N, merged into the
            // nearest one
            rect_t b = { x0, y0, x1, y1 };
            if (nraw < RAW_N) raw[nraw++] = b;
            else {
                int best = 0; long ba = -1;
                for (int i = 0; i < RAW_N; i++) {
                    rect_t u = { raw[i].x0 < b.x0 ? raw[i].x0 : b.x0, raw[i].y0 < b.y0 ? raw[i].y0 : b.y0,
                                 raw[i].x1 > b.x1 ? raw[i].x1 : b.x1, raw[i].y1 > b.y1 ? raw[i].y1 : b.y1 };
                    long ar = (long)(u.x1 - u.x0) * (u.y1 - u.y0);
                    if (ba < 0 || ar < ba) { ba = ar; best = i; }
                }
                rect_t *r = &raw[best];
                if (b.x0 < r->x0) r->x0 = b.x0;
                if (b.y0 < r->y0) r->y0 = b.y0;
                if (b.x1 > r->x1) r->x1 = b.x1;
                if (b.y1 > r->y1) r->y1 = b.y1;
            }
        }
        if (x0 < fc.x0) x0 = fc.x0;
        if (y0 < fc.y0) y0 = fc.y0;
        if (x1 > fc.x1) x1 = fc.x1;
        if (y1 > fc.y1) y1 = fc.y1;
        if (x0 >= x1 || y0 >= y1) return;
    }
    if (x0 < now.x0) now.x0 = x0;
    if (y0 < now.y0) now.y0 = y0;
    if (x1 > now.x1) now.x1 = x1;
    if (y1 > now.y1) now.y1 = y1;
}

static void snap_take(void);

/// gfx_trunc's dither, in the frame itself: every channel to 5 bits with one threshold for all three, so a grey is made of
/// two greys the panel has, never of a green or a red. A level the panel has (l << 3 | l >> 2) stays as it is: flat
/// colours at rest have no grain (theme.c), and a pixel kept from an earlier frame may pass twice.
static inline uint32_t dither4(uint32_t v, uint32_t off)       // four channels at once
{
    uint32_t h = (v - (v >> 5 & 0x07070707) + off) & 0xF8F8F8F8;
    return h | (h >> 5 & 0x07070707);
}
void gfx__dither(uint8_t *f, int x0, int y0, int x1, int y1)
{
    for (int y = y0; y < y1; y++) {
        int xa, xb;                                                        // the row's part inside the round glass
        shape_round_inset(y, &xa, &xb);
        xa = (xa > x0 ? xa : x0) & ~3; xb = ((xb < x1 ? xb : x1) + 3) & ~3;
        if (xb > FIG_W) xb = FIG_W;
        uint8_t o[12];
        for (int i = 0; i < 12; i++) o[i] = bayer[y & 3][i / 3] >> 1;      // 0…7
        uint32_t o0, o1, o2, a = 0, b = 0, c = 0, na = 0, nb = 0, nc = 0;
        memcpy(&o0, o, 4); memcpy(&o1, o + 4, 4); memcpy(&o2, o + 8, 4);
        uint8_t *p = f + (y * FIG_W + xa) * 3, *end = f + (y * FIG_W + xb) * 3;
        for (; p + 12 <= end; p += 12) {                                   // 4 px, the pattern's width
            uint32_t u, v, w;
            memcpy(&u, p, 4); memcpy(&v, p + 4, 4); memcpy(&w, p + 8, 4);
            if (!(u | v | w)) continue;
            if (u != a || v != b || w != c) {                              // (most are like the 4 before them)
                a = u; b = v; c = w;
                na = dither4(u, o0); nb = dither4(v, o1); nc = dither4(w, o2);
            }
            if (u == na && v == nb && w == nc) continue;
            memcpy(p, &na, 4); memcpy(p + 4, &nb, 4); memcpy(p + 8, &nc, 4);
        }
        for (int i = 0; p < end; p++, i++) *p = (uint8_t)dither4(*p, o[i]);
    }
}

void gfx_end(void)
{
    if (now.x0 >= now.x1) now = (rect_t){ 0, 0, 0, 0 };
    // what changed on the panel: this frame's drawing and the last one's (now cleared)
    rect_t prev = drawn[cur ^ 1], r;
    // (asked for while a retained frame was drawn, as a watch waking does: it drew its clip alone, so the next frame's)
    bool inval = all && !retain;
    if (retain && nreg) {                    // several regions: their union is what this frame touched
        fc = regs[0];
        for (int k = 1; k < nreg; k++) {
            if (regs[k].x0 < fc.x0) fc.x0 = regs[k].x0;
            if (regs[k].y0 < fc.y0) fc.y0 = regs[k].y0;
            if (regs[k].x1 > fc.x1) fc.x1 = regs[k].x1;
            if (regs[k].y1 > fc.y1) fc.y1 = regs[k].y1;
        }
    }
    if (retain) {
        // a retained frame (gfx_retain): it redrew its clip alone; that is what's sent, and the panel keeps the rest. A
        // writer that can't clip (a bitmap blit) may have drawn past it: those pixels are cleared here, unsent (the
        // panel already shows them as they are)
        for (int k = 0; k < nraw && !keep; k++) {
            rect_t q = raw[k];
            for (int y = q.y0; y < q.y1; y++) {
                uint8_t *row = fb + y * FIG_W * 3;
                if (y < fc.y0 || y >= fc.y1) { memset(row + q.x0 * 3, 0, (q.x1 - q.x0) * 3); continue; }
                if (q.x0 < fc.x0) memset(row + q.x0 * 3, 0, ((q.x1 < fc.x0 ? q.x1 : fc.x0) - q.x0) * 3);
                if (q.x1 > fc.x1) { int a = q.x0 > fc.x1 ? q.x0 : fc.x1; memset(row + a * 3, 0, (q.x1 - a) * 3); }
            }
        }
        r = fc;
        // what the panel shows outside it is still the last frames' drawing: the next full frame must clear all of it
        now = (rect_t){ fc.x0 < prev.x0 ? fc.x0 : prev.x0, fc.y0 < prev.y0 ? fc.y0 : prev.y0,
                        fc.x1 > prev.x1 ? fc.x1 : prev.x1, fc.y1 > prev.y1 ? fc.y1 : prev.y1 };
        if (prev.x0 >= prev.x1) now = fc;
    }
    else if (all) { r = (rect_t){ 0, 0, FIG_W, FIG_H }; all = false; }
    else if (prev.x0 >= prev.x1) r = now;
    else if (now.x0 >= now.x1) r = prev;
    else r = (rect_t){ now.x0 < prev.x0 ? now.x0 : prev.x0, now.y0 < prev.y0 ? now.y0 : prev.y0,
                       now.x1 > prev.x1 ? now.x1 : prev.x1, now.y1 > prev.y1 ? now.y1 : prev.y1 };
    drawn[cur] = now;
    last_r = r;
    if (live_next) { }                                           // (in motion nobody sees it: a quarter of the frame's time)
    else if (gfx_trunc && ring_r) ring_rows(dither_part);             // (the rest was, when it was drawn)
    else if (gfx_trunc) gfx__dither(fb, r.x0, r.y0, r.x1, r.y1);
    ring_r = 0;
    if (begun < 2) begun++;
    // what the panel will show: stable when it's the frame it showed already (then the next frames are probed first)
    if (tl_commit) { hz = probe_hz; tl_valid = !hz_dirty; }      // (drawn a region at a time: the probe saw all of it)
    else { tl_valid = !hz_dirty && !tl_no; if (tiles) tl_panel ^= 1; }
    tl_commit = false;
    last_stable = !hz_dirty && panel_valid && hz == panel_hash && !inval;
    panel_hash = hz; panel_valid = !hz_dirty;
    { extern volatile int64_t text_raster_us; extern volatile int text_raster_n;
      int64_t d = esp_timer_get_time() - t_begin;
      extern char *nav_prof;
      if (d > 40000 && !gfx_stats_quiet_slow) ESP_LOGW("gfx", "slow frame: drawing %.1f ms, of it %d glyphs rasterised in %.1f ms; %s", d / 1000.0,
                                text_raster_n, text_raster_us / 1000.0, nav_prof ? nav_prof : "");
      text_raster_us = 0; text_raster_n = 0;
      st.ldraw += d; if (d > st.ldraw_max) st.ldraw_max = d; st.frames++;
      st.px += (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); }
    if (gfx_want_snap) { gfx_want_snap = false; snap_take(); }
    send_t job = { cur, r, gfx_mark_t0, 0 };
    if (retain && nreg && !board_frames && r.x0 == fc.x0 && r.y0 == fc.y0 && r.x1 == fc.x1 && r.y1 == fc.y1) {   // (a retained frame of regions)
        job.nr = (int8_t)nreg;
        memcpy(job.rs, regs, sizeof regs[0] * nreg);
        int64_t px = 0;
        for (int k = 0; k < nreg; k++) px += (int64_t)(regs[k].x1 - regs[k].x0) * (regs[k].y1 - regs[k].y0);
        st.px += px - (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0);   // (the frame log counts what's sent)
    }
    nreg = 0;
    if (gfx_mark_t0) { job.mark = gfx_mark_t0; gfx_mark_t0 = 0; mark_queued = esp_timer_get_time(); }
    retain = fc_on = false;
    if (move_next) {                         // kept back; the panel's own frame is with the board until gfx_move_end
        move_next = false; moving = true;
        if (xSemaphoreTake(idle[cur ^ 1], pdMS_TO_TICKS(500)) != pdTRUE) ESP_LOGW("gfx", "frame %d still with the display after 500 ms", cur ^ 1);
        corners_black(fbs[0]); corners_black(fbs[1]);
        return;
    }
    if (live_next || live) { job.nr = 0; job.r = last_r = (rect_t){ 0, 0, FIG_W, FIG_H }; }
    job.live = live = live_next; live_next = false;
    xQueueSend(to_send, &job, portMAX_DELAY);
    cur ^= 1;
}

// ----- shapes: spans with integer coverage and blending, in shapes.c -----

void gfx_over(int x, int y, float r, float g, float b, float a)
{
    if ((unsigned)x >= FIG_W || (unsigned)y >= FIG_H || !(a > 0)) return;
    { float v[6] = { (float)x, (float)y, r, g, b, a }; gfx_op(x, y, x, y); gfx_hash_f(2, v, 6); }
    if (gfx_op_skip() || (fc_on && (x < fc.x0 || x >= fc.x1 || y < fc.y0 || y >= fc.y1))) return;
    shape_over_px(fb + (y * FIG_W + x) * 3, shape_u8(r), shape_u8(g), shape_u8(b), shape_u8(a));
}

void gfx_blend(int x, int y, fig_color_t c, float a)
{
    if ((unsigned)x >= FIG_W || (unsigned)y >= FIG_H || !(a > 0)) return;
    { float v[6] = { (float)x, (float)y, c.r, c.g, c.b, a }; gfx_op(x, y, x, y); gfx_hash_f(3, v, 6); }
    if (gfx_op_skip() || (fc_on && (x < fc.x0 || x >= fc.x1 || y < fc.y0 || y >= fc.y1))) return;
    shape_blend_px(fb + (y * FIG_W + x) * 3, shape_u8(c.r), shape_u8(c.g), shape_u8(c.b), shape_u8(a));
}


void gfx_cov_clip(int y0, int y1)
{
    { float v[2] = { (float)y0, (float)y1 }; gfx_state(GFX_STATE_COV); gfx_hash_f(4, v, 2); gfx_state(-1); }
#if GFX_SCALED
    cov_ry0 = y0 < 0 ? 0 : y0; cov_ry1 = y1 > FIG_REF_H ? FIG_REF_H : y1;
    y0 = (int)floorf(gfx_px(y0)); y1 = (int)ceilf(gfx_px(y1));
#endif
    cov_y0 = y0 < 0 ? 0 : y0;
    cov_y1 = y1 > FIG_H ? FIG_H : y1;
}
void gfx__cov_clip_px(int *y0, int *y1) { *y0 = cov_y0; *y1 = cov_y1; }
void gfx__cov_clip_set_px(int y0, int y1)
{
    { float v[2] = { (float)y0, (float)y1 }; gfx_state(GFX_STATE_COV); gfx_hash_f(4, v, 2); gfx_state(-1); }
    cov_y0 = y0 < 0 ? 0 : y0;
    cov_y1 = y1 > FIG_H ? FIG_H : y1;
}
#if GFX_SCALED
void gfx_cov_clip_get(int *y0, int *y1) { *y0 = cov_ry0; *y1 = cov_ry1; }
#else
void gfx_cov_clip_get(int *y0, int *y1) { *y0 = cov_y0; *y1 = cov_y1; }
#endif

void gfx__cov_px(uint8_t *p, const uint8_t *cov, int n, uint32_t rgb, int alpha)
{
    SPAN_IN(n);
    const uint32_t cr = (rgb >> 16) & 255, cg = (rgb >> 8) & 255, cb = rgb & 255, crb = cr | cb << 16;
    for (int i = 0; i < n; i++, p += 3) {
        uint32_t v = cov[i];
        if (!v) {                                         // (glyphs are mostly gaps: four at a time)
            uint32_t w;
            while (i + 5 <= n && (memcpy(&w, cov + i + 1, 4), !w)) { i += 4; p += 12; }
            continue;
        }
        uint32_t k = ((v + (v >> 7)) * (uint32_t)alpha) >> 8;     // 0…256 (255 at full alpha is 256: the colour exactly)
        if (k >= 256) { p[0] = cr; p[1] = cg; p[2] = cb; continue; }
        uint32_t ik = 256 - k, rb = ((p[0] | (uint32_t)p[2] << 16) * ik + crb * k + 0x800080) >> 8;   // red and blue in one
        p[1] = (p[1] * ik + cg * k + 128) >> 8;
        p[0] = rb; p[2] = rb >> 16;
    }
    SPAN_OUT(2);
}
#ifdef FIG_SPAN_PROF
fig_span_t fig__span[4][5];
bool fig__span_on;
#endif

void gfx_cov_row(int x, int y, const uint8_t *cov, int n, uint32_t rgb, int alpha)
{
    if (probing) { hz_dirty = true; return; }     // (text.c hashes before it gets here; any other caller can't be hashed)
    if (y < cov_y0 || y >= cov_y1 || alpha <= 0 || n <= 0) return;
    if (alpha > 256) alpha = 256;
    if (x < 0) { cov -= x; n += x; x = 0; }
    if (x + n > FIG_W) n = FIG_W - x;
    if (fc_on) {
        if (y < fc.y0 || y >= fc.y1) return;
        if (x < fc.x0) { cov += fc.x0 - x; n -= fc.x0 - x; x = fc.x0; }
        if (x + n > fc.x1) n = fc.x1 - x;
    }
    if (n <= 0) return;
    if (lsnap_on) lsnap_mark(x, y, x + n, y + 1);
    gfx__cov_px(fb + (y * FIG_W + x) * 3, cov, n, rgb, alpha);
}

bool (*gfx_hw_cov)(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha);
#ifdef GFX_HW_COV_SELFTEST   // the host plays the board: the bench's frame hashes must stay what they are without it
static bool cov_selftest(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha)
{
    for (int j = 0; j < h; j++) gfx__cov_px(px + j * FIG_W * 3, cov + j * w, w, rgb, alpha);
    return true;
}
__attribute__((constructor)) static void cov_selftest_on(void) { gfx_hw_cov = cov_selftest; }
#endif

void gfx_cov_rect(int x, int y, const uint8_t *cov, int w, int h, uint32_t rgb, int alpha)
{
    // the board's blend takes a mask whose rows are w apart: so only one uncut across (rows may be cut), and large
    // enough to pay for the call
    if (gfx_hw_cov && !probing && alpha > 0 && x >= 0 && x + w <= FIG_W && (!fc_on || (x >= fc.x0 && x + w <= fc.x1))) {
        int y0 = y < cov_y0 ? cov_y0 : y, y1 = y + h > cov_y1 ? cov_y1 : y + h;
        if (fc_on) { if (y0 < fc.y0) y0 = fc.y0; if (y1 > fc.y1) y1 = fc.y1; }
        if (y1 > y0 && w * (y1 - y0) >= GFX_HW_COV_MIN
            && gfx_hw_cov(fb + (y0 * FIG_W + x) * 3, w, y1 - y0, cov + (y0 - y) * w, rgb, alpha > 256 ? 256 : alpha)) {
            if (lsnap_on) lsnap_mark(x, y0, x + w, y1);
            return;
        }
    }
    for (int j = 0; j < h; j++) gfx_cov_row(x, y + j, cov + j * w, w, rgb, alpha);
}

void gfx_rgba_row(int x, int y, const uint8_t *px, int n, int alpha)
{
    if (probing) { hz_dirty = true; return; }     // (text.c hashes the string before it gets here)
    if (y < cov_y0 || y >= cov_y1 || alpha <= 0 || n <= 0) return;
    if (alpha > 256) alpha = 256;
    if (x < 0) { px -= x * 4; n += x; x = 0; }
    if (x + n > FIG_W) n = FIG_W - x;
    if (fc_on) {
        if (y < fc.y0 || y >= fc.y1) return;
        if (x < fc.x0) { px += (fc.x0 - x) * 4; n -= fc.x0 - x; x = fc.x0; }
        if (x + n > fc.x1) n = fc.x1 - x;
    }
    if (n <= 0) return;
    if (lsnap_on) lsnap_mark(x, y, x + n, y + 1);
    SPAN_IN(n);
    uint8_t *p = fb + (y * FIG_W + x) * 3;
    for (int i = 0; i < n; i++, p += 3, px += 4) {
        int a = px[3];
        if (!a) continue;
        int k = ((a + (a >> 7)) * alpha) >> 8, ik = 256 - k;   // what's under it keeps 1 − a·alpha
        p[0] = (uint8_t)((p[0] * ik + px[0] * alpha + 128) >> 8);
        p[1] = (uint8_t)((p[1] * ik + px[1] * alpha + 128) >> 8);
        p[2] = (uint8_t)((p[2] * ik + px[2] * alpha + 128) >> 8);
    }
    SPAN_OUT(3);
}

void gfx_scale_row(int y, int x0, int x1, int k)
{
    if ((unsigned)y >= FIG_H || k >= 256) return;
    { float v[4] = { (float)y, (float)x0, (float)x1, (float)k }; gfx_op(x0, y, x1, y); gfx_hash_f(1, v, 4); }
    if (gfx_op_skip()) return;
    if (x0 < 0) x0 = 0;
    if (x1 > FIG_W) x1 = FIG_W;
    if (fc_on) {
        if (y < fc.y0 || y >= fc.y1) return;
        if (x0 < fc.x0) x0 = fc.x0;
        if (x1 > fc.x1) x1 = fc.x1;
    }
    if (x0 >= x1) return;
    uint8_t *p = fb + (y * FIG_W + x0) * 3;
    int n = (x1 - x0) * 3;
    if (k <= 0) { memset(p, 0, n); return; }
    // (v·k + 128) >> 8 for every byte (0 stays 0), four bytes a word: two bytes a multiply in 16-bit lanes, so a
    // full-screen fade is a quarter of the multiplies and no per-byte branch (it was 40 ms of a frame in PSRAM)
    while (n && ((uintptr_t)p & 3)) { *p = (uint8_t)((*p * k + 128) >> 8); p++; n--; }
    uint32_t *w = (uint32_t *)p;
    for (; n >= 4; n -= 4, w++) {
        uint32_t v = *w;
        if (!v) continue;
        uint32_t lo = ((v & 0x00FF00FF) * k + 0x00800080) >> 8 & 0x00FF00FF;
        uint32_t hi = (((v >> 8) & 0x00FF00FF) * k + 0x00800080) & 0xFF00FF00;
        *w = lo | hi;
    }
    p = (uint8_t *)w;
    for (; n; n--, p++) *p = (uint8_t)((*p * k + 128) >> 8);
}

void gfx_scale_rect(int x0, int y0, int x1, int y1, int k)
{
    if (y0 < 0) y0 = 0;
    if (y1 > FIG_H) y1 = FIG_H;
    for (int y = y0; y < y1; y++) gfx_scale_row(y, x0, x1, k);
}

#if GFX_SCALED
// the app-facing calls take reference px (fig_gfx.h): mapped to the panel here
#define P gfx_px
// (GCC can't see that scaled_xy fills buf before it's read when n ≤ cap)
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
static float *scaled_xy(const float *xy, int n, float *buf, int cap)
{
    float *o = n <= cap ? buf : heap_caps_malloc(sizeof(float) * 2 * n, MALLOC_CAP_SPIRAM);
    if (o) for (int i = 0; i < 2 * n; i++) o[i] = P(xy[i]);
    return o;
}
void fig_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a)
{
    int x0 = (int)lroundf(P(x)), y0 = (int)lroundf(P(y)), x1 = (int)lroundf(P(x + w)), y1 = (int)lroundf(P(y + h));
    shapes_fill_rect_f(x0, y0, x1 - x0, y1 - y0, c, a);
}
void fig_gfx_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a) { shapes_fill_ellipse_f(P(cx), P(cy), P(rx), P(ry), c, a); }
void fig_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a) { shapes_fill_ellipse_f(P(cx), P(cy), P(r), P(r), c, a); }
void fig_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a) { shapes_fill_rrect_f(P(x), P(y), P(w), P(h), P(r), c, a); }
void fig_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a) { shapes_arc_f(P(cx), P(cy), P(r), P(w), a0, a1, c, a); }
void fig_gfx_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[4] = { P(x0), P(y0), P(x1), P(y1) };
    shapes_stroke_f(xy, 2, P(w), c, a);
}
void fig_gfx_polyline(const float *xy, int n, float w, fig_color_t c, float a)
{
    float buf[2 * 64], *q = scaled_xy(xy, n, buf, 64);
    if (!q) return;
    shapes_stroke_f(q, n, P(w), c, a);
    if (q != buf) heap_caps_free(q);
}
void fig_gfx_fill_poly(const float *xy, int n, fig_color_t c, float a)
{
    float buf[2 * 64], *q = scaled_xy(xy, n, buf, 64);
    if (!q) return;
    shapes_fill_poly_f(q, n, c, a);
    if (q != buf) heap_caps_free(q);
}
void fig_gfx_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[2 * 13];
    for (int i = 0; i <= 12; i++) {
        float t = i / 12.0f, u = 1 - t;
        xy[2 * i] = P(u * u * x0 + 2 * u * t * cx + t * t * x1);
        xy[2 * i + 1] = P(u * u * y0 + 2 * u * t * cy + t * t * y1);
    }
    shapes_stroke_f(xy, 13, P(w), c, a);
}
#undef P
#else
void fig_gfx_fill_rect(int x, int y, int w, int h, fig_color_t c, float a) { shapes_fill_rect_f(x, y, w, h, c, a); }
void fig_gfx_fill_ellipse(float cx, float cy, float rx, float ry, fig_color_t c, float a) { shapes_fill_ellipse_f(cx, cy, rx, ry, c, a); }
void fig_gfx_fill_circle(float cx, float cy, float r, fig_color_t c, float a) { shapes_fill_ellipse_f(cx, cy, r, r, c, a); }
void fig_gfx_fill_rrect(float x, float y, float w, float h, float r, fig_color_t c, float a) { shapes_fill_rrect_f(x, y, w, h, r, c, a); }
void fig_gfx_arc(float cx, float cy, float r, float w, float a0, float a1, fig_color_t c, float a) { shapes_arc_f(cx, cy, r, w, a0, a1, c, a); }

void fig_gfx_line(float x0, float y0, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[4] = { x0, y0, x1, y1 };
    shapes_stroke_f(xy, 2, w, c, a);
}

void fig_gfx_polyline(const float *xy, int n, float w, fig_color_t c, float a) { shapes_stroke_f(xy, n, w, c, a); }

void fig_gfx_quad(float x0, float y0, float cx, float cy, float x1, float y1, float w, fig_color_t c, float a)
{
    float xy[2 * 13];
    for (int i = 0; i <= 12; i++) {
        float t = i / 12.0f, u = 1 - t;
        xy[2 * i] = u * u * x0 + 2 * u * t * cx + t * t * x1;
        xy[2 * i + 1] = u * u * y0 + 2 * u * t * cy + t * t * y1;
    }
    shapes_stroke_f(xy, 13, w, c, a);
}

void fig_gfx_fill_poly(const float *xy, int n, fig_color_t c, float a) { shapes_fill_poly_f(xy, n, c, a); }

#endif

// ----- the display (fig_gfx.h, multi-size.md §3.2) -----
#ifndef FIG_PX_PER_DP
#define FIG_PX_PER_DP (FIG_W >= 450 ? 2.0f : FIG_W / 192.0f)   // 2 px a dp at 466; 1.25 at 240 (D1's proposal, not decided)
#endif
const fig_display_t *fig_display(void)
{
    static const fig_display_t d = { FIG_W, FIG_H, FIG_CX, FIG_CY, FIG_W / 2.0f, FIG_PX_PER_DP, FIG_W / FIG_PX_PER_DP,
                                     FIG_W / FIG_PX_PER_DP < 225 ? FIG_SCREEN_SMALL : FIG_SCREEN_LARGE, FIG_REF_K };
    return &d;
}

// ----- the frame over the console -----

// Rows as shot_codec.h has them, in base64 through the console (which drops what the Mac doesn't read in time; damaged
// rows are asked for again from the same picture). Three pictures, tools/board/capture.py says which it got:
//   `shot`        the frame buffer of a whole frame drawn for the purpose: gfx_want_snap turns off retained and skipped
//                 frames. It shows what the OS would draw now, which can differ from what the panel holds
//   `shot panel`  the shadow after `panel on`: every pixel that went down the wire, with no frame redrawn for it
//   `burst get I` the shadow as it was after a send, from a `burst`
// Neither is the glass: the panel's memory and optics aren't read (design/os/device-capture.md).
static inline void esp_task_wdt_reset_user_safe(void) { esp_task_wdt_reset(); }   // (the frame loop runs dumps)
static volatile bool snap_ready;
volatile bool gfx_want_panel;           // `shot panel`
static volatile int want_burst = -1;    // `burst get I`
static uint16_t *snap;                  // the picture being sent: panel pixels, kept so damaged rows can be sent again
static int64_t snap_at;
static const char *snap_src = "fb";
static uint8_t *zb;                     // a row, encoded, then in base64 (PSRAM)

static bool send(const char *b, size_t n)
{
    bool ok = fwrite(b, 1, n, stdout) == n;
    fflush(stdout);
    return ok;
}

// the span of row y that is ever sent: its band's widest chord, even-aligned, as send_frame
static void row_span(int y, int *a, int *b)
{
    int yb = y & ~(BAND_LINES - 1), c0 = FIG_W, c1 = 0;
    for (int j = 0; j < BAND_LINES && yb + j < FIG_H; j++) { int p, q; shape_round_inset(yb + j, &p, &q); if (p < c0) c0 = p; if (q > c1) c1 = q; }
    *a = c0 & ~1; *b = (c1 + 1) & ~1;
    if (*b > FIG_W) *b = FIG_W & ~1;
    if (*a > *b) *a = *b;
}

#define ZRAW SHOT_ROW_MAX(FIG_W)
#define ZB64 (ZRAW * 4 / 3 + 48)
void gfx_dump_rows(int y0, int y1)
{
    if (!snap) return;
    if (!zb) zb = heap_caps_malloc(ZRAW + ZB64, MALLOC_CAP_SPIRAM);
    if (!zb) { send("@ERR shot: no memory\n", 21); return; }
    char *out = (char *)zb + ZRAW;
    if (y0 < 0) y0 = 0;
    fflush(stdout);
    for (int y = y0; y < y1 && y < FIG_H; y++) {
        int a, b, ua = 0, ub = 0;
        row_span(y, &a, &b);
        if (y >= 4) row_span(y - 4, &ua, &ub);
        int n = shot_encode_row(snap, FIG_W, y, a, b, ua, ub, zb);
        int h = snprintf(out, ZB64, "@Z %d %d %d %08lx ", y, a, b, (unsigned long)esp_rom_crc32_le(0, zb, n));
        size_t m = 0;
        mbedtls_base64_encode((unsigned char *)out + h, ZB64 - h - 2, &m, zb, n);
        out[h + m] = '\n';
        if (!send(out, h + m + 1)) return;
        if ((y & 31) == 0) esp_task_wdt_reset_user_safe();
    }
    send("@END\n", 5);
}

static void snap_alloc(void) { if (!snap) snap = heap_caps_malloc(FIG_W * FIG_H * 2, MALLOC_CAP_SPIRAM); }

// A whole frame for `shot`, in the panel's pixels: the same dither as the send, so it compares with `shot panel`.
static void snap_take(void)
{
    snap_alloc();
    if (snap) for (int y = 0; y < FIG_H; y++) gfx__conv_row(fb + y * FIG_W * 3, snap + y * FIG_W, FIG_W, 0, y);
    snap_src = "fb";
    snap_at = esp_timer_get_time();
    snap_ready = true;
}

// The shadow with no send under way: both frames idle (the frame loop is the only one that queues them).
static void shadow_take(void)
{
    gfx_live_end();
    snap_alloc();
    if (!snap || !shadow) { send("@ERR shot panel: panel on first\n", 32); return; }
    for (int i = 0; i < 2; i++) xSemaphoreTake(idle[i], portMAX_DELAY);
    memcpy(snap, shadow, FIG_W * FIG_H * 2);
    for (int i = 0; i < 2; i++) xSemaphoreGive(idle[i]);
    snap_src = "panel";
    snap_at = esp_timer_get_time();
    snap_ready = true;
}

void gfx_dump(void)
{
    if (gfx_want_panel) { gfx_want_panel = false; shadow_take(); }
    int k = want_burst;
    if (k >= 0) {
        want_burst = -1;
        snap_alloc();
        if (snap && !bs.on && bs.frames && k < bs.n) {
            burst_read(k, (uint16_t *)snap);
            snap_src = "burst"; snap_at = bs.at[k]; snap_ready = true;
        } else send("@ERR burst get\n", 15);
    }
    if (!snap_ready) return;                              // gfx_end takes the picture before the sender clears it
    snap_ready = false;
    char head[64];
    int n = snprintf(head, sizeof head, "\n@FB %d %d z %s %lld\n", FIG_W, FIG_H, snap_src, (long long)snap_at);
    fflush(stdout);
    if (send(head, n)) gfx_dump_rows(0, FIG_H);
}

// panel on|off|status: the shadow, off until asked for and never kept: 434 KB of PSRAM, and a copy per band on the
// sender. On, every pixel is sent once so the shadow is whole.
static void cmd_panel(const char *a, const char *b)
{
    if (a && !strcmp(a, "on")) {
        if (!shadow) {
            uint16_t *p = heap_caps_calloc(FIG_W * FIG_H, 2, MALLOC_CAP_SPIRAM);
            if (!p) { printf("@ERR panel: no memory\n"); return; }
            shadow = p;
            gfx_invalidate();
        }
    } else if (a && !strcmp(a, "off")) {
        uint16_t *p = shadow;
        if (bs.frames) { printf("@ERR panel: burst free first\n"); return; }
        shadow = NULL;
        gfx_live_end();
        for (int i = 0; i < 2; i++) xSemaphoreTake(idle[i], portMAX_DELAY);    // (the sender is past it)
        for (int i = 0; i < 2; i++) xSemaphoreGive(idle[i]);
        heap_caps_free(p);
    }
    printf("@OK panel %s\n", shadow ? "on" : "off");
}

// burst N [EVERY]: the next N sends (every EVERYth) kept as they went out; burst get I; burst status; burst free
static void cmd_burst(const char *a, const char *b)
{
    if (!a) { printf("@ERR burst N [EVERY] | get I | status | free\n"); return; }
    if (!strcmp(a, "status")) { printf("@OK burst %d of %d%s\n", bs.n, bs.max, bs.on ? " running" : ""); return; }
    if (!strcmp(a, "get") && b) { want_burst = atoi(b); console_poked = true; printf("@OK burst get\n"); return; }
    bool anew = strcmp(a, "free");
    if (bs.on) bs.on = false;
    gfx_live_end();
    for (int i = 0; i < 2; i++) xSemaphoreTake(idle[i], portMAX_DELAY);
    for (int i = 0; i < 2; i++) xSemaphoreGive(idle[i]);
    heap_caps_free(bs.frames); heap_caps_free(bs.at); heap_caps_free(bs.off);
    bs.frames = NULL; bs.at = NULL; bs.off = NULL; bs.n = bs.max = 0; bs.used = 0;
    if (!anew) { printf("@OK burst free\n"); return; }
    if (!shadow) { printf("@ERR burst: panel on first\n"); return; }
    int want = atoi(a), every = 1;
    if (b) every = atoi(b);
    if (want < 1) want = 1;
    if (want > 240) want = 240;
    size_t room = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), keep = 512 * 1024;
    size_t bytes = room > keep ? room - keep : 0;
    if (bytes < BURST_PX * 2 + 64 * 1024) { printf("@ERR burst: no room\n"); return; }
    if (bytes > 1536 * 1024) bytes = 1536 * 1024;   // (Wi-Fi and TLS want PSRAM too)
    bs.frames = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    bs.at = heap_caps_malloc(want * sizeof(int64_t), MALLOC_CAP_SPIRAM);
    bs.off = heap_caps_malloc(want * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    if (!bs.frames || !bs.at || !bs.off) {
        heap_caps_free(bs.frames); heap_caps_free(bs.at); heap_caps_free(bs.off);
        bs.frames = NULL; bs.at = NULL; bs.off = NULL;
        printf("@ERR burst: no room\n");
        return;
    }
    bs.cap = bytes / 2; bs.used = 0;
    bs.max = want; bs.every = every < 1 ? 1 : every; bs.skip = 0; bs.n = 0; bs.on = true;
    printf("@OK burst %d\n", want);
}

void gfx_capture_init(void) { fig_console_add("panel", cmd_panel); fig_console_add("burst", cmd_burst); }
uint16_t *gfx__shadow(void) { return shadow; }
int gfx__burst_count(void) { return bs.n; }
