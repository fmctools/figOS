// figOS's board on the Watch Pro 2: the panel is view 16's surface, touch, crown and the button come as events from
// the stock bridge (firmware/shell), time and battery from the stock. What the watch lacks (LEDs, speaker, mics, a second button) reads
// as absent. The phone's Bluetooth link and its notifications come from the stock as well.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include <string.h>
#include <time.h>

#include "audio.h"
#include "board.h"
#include "console.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "fig_clock.h"
#include "fig_console.h"
#include "fig_wasm.h"
#include "fig_gfx.h"
#include "fig_notify.h"
#include "phone_apps.h"
#include "phone_names.h"
#include "fig_store_int.h"
#include "figos.h"
#include "freertos/task.h"
#include "gfx.h"
#include "pm.h"
#include "secret.h"
#include "settings.h"
#include "store.h"
#include "wp2.h"
#include "wp2_platform.h"
#include "text.h"

// ----- the CPU clock: the stock's DVFS keeps the core at 94 MHz on the face (level 30); figOS draws on the CPU, so it
// takes the top level, 60 (187 MHz on the watch, 128 in the emulator), once and never gives it back. Each step down
// retimes the PSRAM (clock, delay chain, 0x38000000) while the CPU runs from it, and on the watch one now and then goes
// wrong: figOS gave the level back after a second without a frame, three steps each time, and crashed there at random
// (pc 0x44C = 1100, the new voltage in mV; lr 0x38000061). With 60 held no one's request moves the clock.
// ponytail: costs battery with the screen off (deep sleep stops the clocks anyway); if it shows, give it back only there.
// While the stock has the levels locked the call does nothing and answers 0 as if it had: the next frame asks again.
#define DVFS_LOCKED (*(volatile const uint8_t *)0x380530FBu)
static void hold_clock(void)
{
    static bool held;
    if (held || DVFS_LOCKED) return;
    held = true;
    ((int (*)(int, const char *))0x10121D91)(60, "figos");   // soc_dvfs_set_level
}

volatile uint32_t wp2_pauses;   // PAUSEs seen (a stall that spans one isn't one: board.c stall_check)

// ----- input: the bridge's events turned into the state figOS polls once a frame -----
static struct {
    // what the finger did, one entry a frame (board_touch), moves merged into one: a lift and the next touch within one
    // slow frame read as the finger jumping there, a scroll where a tap was
    struct { int16_t x, y; bool on, start; uint16_t ms; } q[16];
    int qn;
    bool on, cancel;                // what figOS saw last; a pause took the finger, its lift never comes
    int x0, y0;                     // the down point
    uint32_t t0; int far;           // when, and how far from it the finger went (px)
    bool drag;                      // the finger left TAP_ZONE: points pass as they come
    int knob, crown;                // detents for figOS; crown steps not yet a detent
    uint32_t button_until;          // the button press reads as held until then (the stock sends presses, not holds)
    bool paused;
} in;

#define BUTTON_HOLD_MS 120
#define KNOB_DIV 3
// ponytail: the CST820 drifts 10-20 px under a resting finger and on lift; figOS's slop is 16 px, so a tap read as a
// small scroll. Till the finger leaves this zone figOS sees the down point. A drag starts with a TAP_ZONE jump.
#define TAP_ZONE 24

static bool finger(void) { return in.qn ? in.q[in.qn - 1].on : in.on; }   // down, as the stock last said
static uint16_t touch_ms;       // when the event being read happened (wp2_millis' low half)
static void touch_push(bool on, bool start, int x, int y)
{
    if (on && !start && in.qn && in.q[in.qn - 1].on && !in.q[in.qn - 1].start) in.qn--;
    if (in.qn == 16) memmove(in.q, in.q + 1, sizeof in.q[0] * --in.qn);
    in.q[in.qn].x = (int16_t)x; in.q[in.qn].y = (int16_t)y; in.q[in.qn].on = on; in.q[in.qn].ms = touch_ms; in.q[in.qn++].start = start;
}
// the last touches, ms down / px away (Diagnostics): what TAP_ZONE is tuned by
static struct { uint16_t ms, px; } touches[6];
static void touch_at(int x, int y)
{
    int dx = x - in.x0, dy = y - in.y0;
    int d = (int)sqrtf((float)(dx * dx + dy * dy));
    if (d > in.far) in.far = d;
    if (d > TAP_ZONE) in.drag = true;
    if (in.drag) touch_push(true, false, x, y);
}

// `drag X0 Y0 X1 Y1 MS`: a finger of the console's, for a measurement with nobody at the watch
static struct { int x0, y0, x1, y1; uint32_t t0, ms; bool on; } dragging;
static void drag_cmd(const char *a, const char *rest)
{
    int v[5];
    if (!a || !rest || sscanf(rest, "%d %d %d %d", v + 1, v + 2, v + 3, v + 4) != 4 || v[4] < 1 || finger()) { printf("@ERR drag X0 Y0 X1 Y1 MS\n"); return; }
    dragging = (typeof(dragging)){ in.x0 = atoi(a), in.y0 = v[1], v[2], v[3], wp2_millis(), (uint32_t)v[4], true };
    in.drag = false; in.far = 0;
    touch_ms = (uint16_t)dragging.t0;
    touch_push(true, true, in.x0, in.y0);
}
static void drag_step(void)
{
    if (!dragging.on) return;
    uint32_t now = wp2_millis(), t = now - dragging.t0;
    int k = t < dragging.ms ? (int)t : (int)dragging.ms, n = (int)dragging.ms;
    touch_ms = (uint16_t)(dragging.t0 + k);
    touch_at(dragging.x0 + (dragging.x1 - dragging.x0) * k / n, dragging.y0 + (dragging.y1 - dragging.y0) * k / n);
    if (t >= dragging.ms) { dragging.on = false; touch_push(false, false, 0, 0); }
}

// ----- the phone: its notifications as figOS's own, from the stock's message list (ANCS or the phone app fill it).
// The stock opens no popup for them in the figOS firmware (firmware.toml no_message_popup): figOS wakes the screen and
// buzzes itself, not under the stock's do-not-disturb. Never logged: notification contents are personal data -----
#define NOTE_POLL_MS 250
#define AUDIO_POLL_MS 10   // while sound plays or the mic records: the shell's rings hold ~190 ms and ~250 ms
#define WAKE_MS 5000
#define HEALTH 0x29                 // the stock's own health reminders: their popup stays the stock's
// s cut to under n bytes at a character's start, a sequence the stock cut short dropped too: figOS shows a broken one
// as U+FFFD (Cyrillic is 2 bytes a letter, emoji 4)
static void utf8_cut(char *s, size_t n)
{
    size_t k = strlen(s);
    if (k >= n) k = n - 1;
    size_t i = k;
    while (i > 0 && ((uint8_t)s[i - 1] & 0xC0) == 0x80) i--;         // back over continuation bytes
    if (i > 0 && (uint8_t)s[i - 1] >= 0xC0) {                         // a lead byte: is its sequence whole?
        uint8_t c = (uint8_t)s[i - 1];
        size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        if (k - (i - 1) < need) k = i - 1;
    }
    s[k] = 0;
}

// The app a message came from. One the stock doesn't know (type 0xFF) carries its bundle id at its end, e[3] bytes up to
// e[251] (firmware/stub message()): it gets that app's name, with the bell. The notifications keep the pointer.
// ponytail: 32 names in one run, the apps after them are "Notification"; reuse the ones no notification has if it fills
static const fig_app_t *note_app(const uint8_t *e)
{
    static fig_app_t named[32];
    static char names[32][24];
    const fig_app_t *app = phone_app(e[1]);
    char id[64], name[24];
    if (e[1] != 0xFF || !e[3] || e[3] >= sizeof id) return app;
    memcpy(id, e + 251 - e[3], e[3]);
    id[e[3]] = 0;
    phone_name(id, name, sizeof name);
    if (!name[0]) return app;
    for (int i = 0; i < 32; i++) {
        if (!names[i][0]) { strcpy(names[i], name); named[i] = *app; named[i].name = names[i]; }
        if (!strcmp(names[i], name)) return &named[i];
    }
    return app;
}

static void post(uint8_t *e, bool live)
{
    e[0x43] = e[251] = 0;
    char *title = (char *)e + 8, *text = (char *)e + 0x44;
    utf8_cut(title, 0x3C);
    utf8_cut(text, sizeof ((fig_note_t *)0)->text);
    const fig_app_t *app = e[0] ? note_app(e) : NULL;   // (a goal's, goal_note: the watch's own)
    if (!title[0]) snprintf(title, 0x3C, "%s", app ? app->name : "Notification");
    if (live) { extern void fig__wake_now(void); fig__wake_now(); fig_notify(app, title, text, NULL, NULL); }   // (figOS's own screen-off too)
    else fig_note_keep(app, title, text, (time_t)(e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24));   // (UTC seconds)
}

// A daily goal met: the stock's goal check (0x100C9BD4) opens no popup in this firmware (pack.py GOAL_POPUPS); it
// still sets the goal's byte in 0x38048D0E ([0] steps, [2] calories, [3] the third goal, [4] stand hours: 1 once met
// today) and fills 0x38019D54 (u8 kind, u32 goal at +4, u32 value at +8). A byte gone 0 → 1 becomes an entry for
// notes_poll, as a phone message is; the first look only notes them.
static bool goal_note(uint8_t *e)
{
    static const char *const WHAT[5] = { "%u steps", NULL, "%u kcal", "Activity goal: %u", "Stood %u hours" };
    static uint8_t was[5];
    static bool started;
    const volatile uint8_t *f = (const volatile uint8_t *)0x38048D0E;
    int hit = -1;
    for (int i = 0; i < 5; i++) {
        if (WHAT[i] && f[i] && !was[i] && started) hit = i;
        was[i] = f[i];
    }
    started = true;
    if (hit < 0) return false;
    uint32_t goal;
    memcpy(&goal, (const void *)(0x38019D54 + 4), 4);
    memset(e, 0, 252);
    int64_t now = wp2_unix_time();
    memcpy(e + 4, &now, 4);
    snprintf((char *)e + 8, 0x3C, "Goal reached");
    snprintf((char *)e + 0x44, 120, WHAT[hit], (unsigned)goal);
    return true;
}

// The stock drops an app's notifications unless its type's bit is set in this mask (user block 0 + 0xA24: Nothing X's
// switches; the default is only the apps the stock doesn't know). figOS shows every app's: what the phone sends is chosen
// on the phone. Set at each poll: the phone app writes the mask whole when it connects.
static void filter_open(void)
{
    volatile uint8_t *mask = (volatile uint8_t *)0x3800821C;
    for (int i = 0; i < 32; i++) if (mask[i] != 0xFF) mask[i] = 0xFF;
}

// The panel on: a full wake lock under the message box's id 0x105 (0x101B59A8, as wp2_keep_screen_on; its release
// 0x100C1858 restarts the auto-sleep time), the stock's late-resume then RESUMEs figOS. notes_poll lets it go
static uint32_t woke;                                   // when it was taken (| 1), 0: not held
static void panel_wake(void) { ((void (*)(uint32_t))0x101B59A9)(0x105); woke = wp2_millis() | 1; }

static bool charger_poll(void);
// true when it posted a card (the frame loop should draw it)
static bool notes_poll(void)
{
    static uint32_t at;
    static bool started, pending;
    static uint8_t e[252];
    // the lock goes once the card is up, or after WAKE_MS whatever happened (a stock view on top): never held for good
    // From the AOD figOS isn't paused: it waits for the wake as well (late-resume clears the AOD flag). Posted before
    // it, the lock went at once and the buzz went to a motor the sleeping system didn't run.
    bool awake = !in.paused && !wp2_ambient();
    if (woke && (awake || wp2_millis() - woke > WAKE_MS)) { woke = 0; ((void (*)(uint32_t))0x100C1859)(0x105); }
    if (pending && !in.paused && (awake || !woke)) { pending = false; post(e, true); return true; }   // the card
    if (wp2_millis() - at < NOTE_POLL_MS) return false;
    at = wp2_millis();
    filter_open();
    if (!started) {                                     // what came before figOS: in the list, oldest first, quietly
        started = true;
        for (int r = 10; r >= 1; r--) if (wp2_message(r, e) && e[1] != HEALTH) post(e, false);
    }
    if (pending || !((wp2_note(e) && e[1] != HEALTH) || goal_note(e))) return false;
    extern bool fig__dnd_now(void);
    if (fig__dnd_now()) { post(e, false); return false; }
    panel_wake();
    pending = true;                                     // posted once figOS runs again (now, or at the wake's RESUME)
    return notes_poll();
}
// Nothing X (the stock's link flag) or FMC Companion; the music goes over the stock's own protocol and needs the first
bool board_phone_link(void) { return !wp2_bt_off() && (wp2_phone_link() || wp2_host_link()); }
int board_phone_rpc(const void *msg, int n)
{
    int r = wp2_link_send(msg, (uint32_t)n);
    return r == 0 ? FIG_OK : r == -11 ? FIG_ERR_BUSY : FIG_ERR_OFFLINE;   // (-107: no host listens)
}

// ----- the console over BLE: each host message (MSG) is one line of figOS's console (fig_console_add's commands:
// `app begin SIZE CRC [VERSION]`, `app data OFFSET BASE64`, `app end`, `app remove ID`, `app list`), run on figOS's thread; the
// answers are the console's "@…" lines, sent back as EVENTs (syscalls.c _write). ponytail: a line is one message
// (128 bytes), no continuation -----
#define CMD_MAX 48                  // figOS and the watch's apps register ~35
static struct { const char *name; fig_console_fn fn; } cmds[CMD_MAX];
static int ncmds;
void fig_console_add(const char *name, fig_console_fn fn)
{
    for (int i = 0; i < ncmds; i++) if (!strcmp(cmds[i].name, name)) { cmds[i].fn = fn; return; }
    if (ncmds < CMD_MAX) { cmds[ncmds].name = name; cmds[ncmds].fn = fn; ncmds++; }
    else ESP_LOGW("console", "no room for %s", name);
}
// true when a line came (the frame loop should run: an install waits for it, fig__wasm_frame). For LINK_AWAKE_MS after
// a line, figOS paused (the screen off) still runs its tasks (wp2_input_poll): the console's request is done on the
// frame loop, which a paused wait never let run (the answer to `app list` with the screen off never came)
#define LINK_AWAKE_MS 2000
static uint32_t link_until;
static bool link_awake(void) { return (int32_t)(link_until - wp2_millis()) > 0; }
static void phone_time(const uint8_t *m);
static bool link_poll(void)
{
    wp2_bt_tick();
    char line[129];
    bool any = false;
    int n;
    while ((n = wp2_link_recv(line, sizeof line - 1)) > 0) {
        line[n] = 0;
        any = true;
        if (n >= 2 && line[0] == 'R' && line[1] == '1') {   // the phone's services answering an app: no console line
            if (n == 11 && line[2] == 'T') phone_time((const uint8_t *)line + 3);
            else if (n == 4 && line[2] == 'F') wp2_find_answer(line[3]);
            else fig__wasm_phone(line, n);
            link_until = wp2_millis() + LINK_AWAKE_MS;
            continue;
        }
        char *cmd = strtok(line, " "), *a = strtok(NULL, " "), *b = strtok(NULL, "");
        int i = 0;
        for (; cmd && i < ncmds; i++) if (!strcmp(cmd, cmds[i].name)) { cmds[i].fn(a, b); break; }
        if (cmd && i == ncmds) printf("@ERR %s: no such command\n", cmd);
        fflush(stdout);
        link_until = wp2_millis() + LINK_AWAKE_MS;
    }
    return any;
}

// ----- a figOS app from the phone's store: the stub keeps its package (KIND_WASM: a WP2A header, then the module;
// cmf-watch-sdk docs/figos-apps.md) in W.pkg and says `pkg` on the console; the module is installed as the console's
// `app end` does (its @APP line goes to the host) and the file deleted. Looked for at the start too: one that came
// while figOS didn't run -----
#define PKG_PATH "/NAND:/wp2apps/W.pkg"
#define PKG_HEAD 64
static bool pkg_due = true;
static void pkg_cmd(const char *a, const char *rest) { (void)a; (void)rest; pkg_due = true; }

// ----- the console's sramtest and fps (firmware/wasm.py console …): is figOS's drawing slowed by its code being in
// PSRAM, fetched through the cache the frame also streams through? One blend loop, as a span fill does over a whole
// frame, timed from the image and from a copy in the UI thread's stack (firmware/shell/src/bench.rs) -----
struct bench { uint8_t *px; uint32_t n; uint32_t reps; };
#define BENCH_COPY 512                     // bytes of bench_blend copied: its code and literal pool (arm-none-eabi-nm -S)
// no calls out (it runs from a copy, where a bl would land elsewhere): no memset/memcpy made of its loops
__attribute__((noinline, used, section(".text.wp2bench"), optimize("no-tree-loop-distribute-patterns")))
static void bench_blend(const struct bench *b)
{
    for (uint32_t r = 0; r < b->reps; r++) {
        uint8_t *p = b->px, *e = b->px + b->n;
        uint32_t a = 96 + r, ia = 256 - a;
        for (; p < e; p += 3) {
            p[0] = (uint8_t)((p[0] * ia + 0xD9 * a) >> 8);
            p[1] = (uint8_t)((p[1] * ia + 0x77 * a) >> 8);
            p[2] = (uint8_t)((p[2] * ia + 0x57 * a) >> 8);
        }
    }
}
static void sramtest_cmd(const char *a, const char *rest)
{
    (void)rest;
    static struct bench b;
    b.reps = a && atoi(a) > 0 ? (uint32_t)atoi(a) : 4;
    b.n = FIG_W * FIG_H * 3;                                       // a whole frame: more than any cache holds
    b.px = heap_caps_malloc(b.n, MALLOC_CAP_SPIRAM);
    if (!b.px) { printf("@ERR sramtest: no memory for a frame\n"); return; }
    memset(b.px, 0x40, b.n);
    uint32_t r[3];
    if (!wp2_bench_start((uint32_t)(uintptr_t)bench_blend, BENCH_COPY, (uint32_t)(uintptr_t)&b)) {
        printf("@ERR sramtest: busy\n");
    } else {
        // ponytail: figOS's frame loop waits here (a test command; the UI thread is blocked while it runs anyway)
        uint32_t until = wp2_millis() + 30000;
        while (!wp2_bench_result(r) && (int32_t)(until - wp2_millis()) > 0) vTaskDelay(10);
        if ((int32_t)(until - wp2_millis()) <= 0) printf("@ERR sramtest: no answer from the UI thread\n");
        else printf("@SRAM image %lu ms, copy %lu ms (copy at 0x%08lx; %lu passes over %lu KB)\n", (unsigned long)r[0],
                    (unsigned long)r[1], (unsigned long)r[2], (unsigned long)b.reps, (unsigned long)(b.n / 1024));
    }
    heap_caps_free(b.px);
}
#include "shapes.h"
// ----- the console's detest [W [H [N]]]: a rectangle inside a frame-wide RGB888 buffer filled N times by the stock's
// Display Engine and N times by a loop here. Answers: does the engine take RGB888 as its target (the bytes read back,
// nothing written outside the rectangle), and what a fill costs against the loop -----
static void detest_cmd(const char *a, const char *rest)
{
    int w = FIG_W, h = FIG_H, n = 20;                      // N ≤ 100: figOS waits here, and 20 s of silence is a hang (main.rs)
    if (a && atoi(a) > 0) w = atoi(a);
    if (rest) sscanf(rest, "%d %d", &h, &n);
    if (w < 2 || w > FIG_W || h < 1 || h > FIG_H || n < 1 || n > 100) { printf("@ERR detest [W 2..%d [H 1..%d [N 1..100]]]\n", FIG_W, FIG_H); return; }
    uint32_t pitch = FIG_W * 3, rows = (uint32_t)h + 2, x0 = (uint32_t)(FIG_W - w) / 2;   // a row above and below as guards
    uint8_t *px = heap_caps_malloc(pitch * rows, MALLOC_CAP_SPIRAM);
    if (!px) { printf("@ERR detest: no memory\n"); return; }
    memset(px, 0x40, pitch * rows);
    uint8_t *at = px + pitch + x0 * 3;
    int32_t o[8];
    wp2_de_fill(at, pitch, (uint32_t)w, (uint32_t)h, 0xFF112233u, (uint32_t)n, o);      // r 11, g 22, b 33
    uint32_t in = 0, out = 0;                              // pixels of the rectangle not all three bytes of the colour; bytes changed outside it
    for (uint32_t y = 0; y < rows; y++)
        for (uint32_t x = 0; x < (uint32_t)FIG_W; x++) {
            const uint8_t *p = px + y * pitch + x * 3;
            bool inside = y >= 1 && y <= (uint32_t)h && x >= x0 && x < x0 + (uint32_t)w;
            if (!inside) out += (p[0] != 0x40) + (p[1] != 0x40) + (p[2] != 0x40);
            else if (!(p[1] == 0x22 && ((p[0] == 0x11 && p[2] == 0x33) || (p[0] == 0x33 && p[2] == 0x11)))) in++;
        }
    printf("@DE formats 0x%lx%s, state 0x%lx, open %ld, fill %ld, poll %ld\n", (unsigned long)o[0], o[0] & 1 ? " (RGB888)" : "",
           (unsigned long)o[1], (long)o[2], (long)o[3], (long)o[4]);
    printf("@DE %dx%d: bytes %02x %02x %02x (%s), %lu px wrong, %lu bytes outside\n", w, h, at[0], at[1], at[2],
           at[0] == 0x11 ? "R G B" : at[0] == 0x33 ? "B G R" : "not the colour", (unsigned long)in, (unsigned long)out);
    // the same N times as the renderer does it, its loop (shapes.c fill_rgb) and memset (the frame's clear), and as it
    // would call the engine: an instance opened, the rows' cache synced, the fill waited for
    uint32_t t = wp2_millis();
    for (int i = 0; i < n; i++)
        for (int y = 0; y < h; y++) shape__fill_px(at + (uint32_t)y * pitch, w, (uint8_t)i, 0x22, 0x33);
    uint32_t soft = wp2_millis() - t;
    t = wp2_millis();
    for (int i = 0; i < n; i++)
        for (int y = 0; y < h; y++) memset(at + (uint32_t)y * pitch, i & 1, (size_t)w * 3);
    uint32_t set = wp2_millis() - t;
    int32_t bad = 0;
    t = wp2_millis();
    for (int i = 0; i < n; i++) {
        at[0] = (uint8_t)i;                                // (a dirty line in the cache, as after drawing)
        bad += wp2_de_rect(at, pitch, (uint32_t)w, (uint32_t)h, 0xFF112233u, false) != 0;
    }
    uint32_t call = wp2_millis() - t;
    printf("@DE %d fills: engine %ld ms (%.2f each, slowest %ld); one cache sync %ld ms\n", n, (long)o[5], (double)o[5] / n, (long)o[6], (long)o[7]);
    printf("@DE each: a call of the engine %.2f ms (%ld refused), the shapes' loop %.2f, memset %.2f\n", (double)call / n, (long)bad,
           (double)soft / n, (double)set / n);
    heap_caps_free(px);
}
// ----- the console's deblend [W [H [N]]]: the engine's blends in place against the loops they would replace, on a grey
// rectangle inside a frame-wide buffer. A colour at half alpha against the shapes' blend_run; an A8 mask in a colour
// against gfx_cov_row's loop, the mask once like text (6 px of gap, an edge, 2 px full, an edge) and once all edges.
// For each: the engine's bytes and the loop's for the same pixels (the worst difference of a channel), then the times -----
static void deblend_cmd(const char *a, const char *rest)
{
    int w = FIG_W, h = FIG_H, n = 10;
    if (a && atoi(a) > 0) w = atoi(a);
    if (rest) sscanf(rest, "%d %d", &h, &n);
    if (w < 16 || w > FIG_W || h < 2 || h > FIG_H || n < 1 || n > 50) { printf("@ERR deblend [W 16..%d [H 2..%d [N 1..50]]]\n", FIG_W, FIG_H); return; }
    uint32_t pitch = FIG_W * 3, x0 = (uint32_t)(FIG_W - w) / 2;
    uint8_t *px = heap_caps_malloc(pitch * (uint32_t)h, MALLOC_CAP_SPIRAM), *mask = heap_caps_malloc((size_t)w * h, MALLOC_CAP_SPIRAM);
    static uint8_t row[FIG_W * 3], cov[2][FIG_W];           // (one command at a time; .bss is PSRAM here)
    if (!px || !mask) { printf("@ERR deblend: no memory\n"); heap_caps_free(px); heap_caps_free(mask); return; }
    uint8_t *at = px + x0 * 3;
    static const uint8_t like_text[10] = { 0, 0, 0, 0, 0, 0, 96, 255, 255, 160 };
    for (int x = 0; x < w; x++) { cov[0][x] = like_text[x % 10]; cov[1][x] = (uint8_t)(1 + x * 253 / (w - 1)); }
    const uint32_t rgb = 0xFF8000;                          // r FF, g 80, b 00
    for (int k = 0; k < 3; k++) {                           // 0 the colour at alpha 128; 1 the text-like mask; 2 the mask of edges
        if (k) for (int y = 0; y < h; y++) memcpy(mask + (size_t)y * w, cov[k - 1], (size_t)w);
        // once each on the same grey: are the engine's pixels the loop's?
        memset(px, 0x40, pitch * (uint32_t)h);
        int32_t e = wp2_de_blend(at, pitch, (uint32_t)w, (uint32_t)h, (k ? 0xFF000000u : 0x80000000u) | rgb, k ? mask : NULL, (uint32_t)w);
        memset(row, 0x40, sizeof row);
        if (k) gfx__cov_px(row, cov[k - 1], w, rgb, 256);
        else shape__blend_px(row, w, 0xFF, 0x80, 0x00, 128);
        int worst = 0, rows = 0, mid = k == 1 ? 7 : w / 2;  // (a pixel to show: under a full part of the text-like mask)
        for (int i = 0; i < w * 3; i++) { int d = abs(at[i] - row[i]); if (d > worst) worst = d; }
        for (int y = 1; y < h; y++) rows += memcmp(at, at + (uint32_t)y * pitch, (size_t)w * 3) != 0;
        printf("@DEB %s %dx%d: answer %ld, engine %02x %02x %02x, loop %02x %02x %02x, worst difference %d, %d rows differ from the first\n",
               k == 0 ? "alpha" : k == 1 ? "text" : "edges", w, h, (long)e, at[mid * 3], at[mid * 3 + 1], at[mid * 3 + 2],
               row[mid * 3], row[mid * 3 + 1], row[mid * 3 + 2], worst, rows);
        // N times each: the grey again before each pass, outside the time (a blend's cost doesn't depend on what's under it, but the
        // shapes' loop stores without blending over black, and a blend repeated ends as the colour)
        uint32_t eng = 0, loop = 0;
        int32_t bad = 0;
        for (int i = 0; i < n; i++) {
            memset(px, 0x40 + i, pitch * (uint32_t)h);
            uint32_t t = wp2_millis();
            bad += wp2_de_blend(at, pitch, (uint32_t)w, (uint32_t)h, (k ? 0xFF000000u : 0x80000000u) | rgb, k ? mask : NULL, (uint32_t)w) != 0;
            eng += wp2_millis() - t;
            memset(px, 0x40 + i, pitch * (uint32_t)h);
            t = wp2_millis();
            for (int y = 0; y < h; y++) {
                if (k) gfx__cov_px(at + (uint32_t)y * pitch, mask + (size_t)y * w, w, rgb, 256);
                else shape__blend_px(at + (uint32_t)y * pitch, w, 0xFF, 0x80, 0x00, 128);
            }
            loop += wp2_millis() - t;
        }
        printf("@DEB %s each: engine %.2f ms (%ld refused), loop %.2f ms\n", k == 0 ? "alpha" : k == 1 ? "text" : "edges",
               (double)eng / n, (long)bad, (double)loop / n);
    }
    heap_caps_free(px);
    heap_caps_free(mask);
}
// ----- the console's awake S: the panel kept on for S seconds (0: let go), so a measurement can run with nobody at the
// watch: asleep on a table the stock deletes the face's view, and the console has nobody to answer -----
static bool screen_want;
static uint32_t awake_until;
static void screen_apply(void)
{
    if (awake_until && (int32_t)(awake_until - wp2_millis()) <= 0) awake_until = 0;
    wp2_keep_screen_on(screen_want || awake_until);
}
static void awake_cmd(const char *a, const char *rest)
{
    (void)rest;
    int s = a ? atoi(a) : 0;
    awake_until = s > 0 ? (wp2_millis() + (uint32_t)(s > 900 ? 900 : s) * 1000) | 1 : 0;
    screen_apply();
    printf("@AWAKE %d s\n", s > 900 ? 900 : s > 0 ? s : 0);
}
// ----- cached text layers blended by the Display Engine, a call a layer (gfx_hw_cov; design/os/performance.md). The
// console's `de on|off`; `de`: what it took since the last `de`. On at boot, with a guard, since it has not been measured
// in real frames yet: the setting de.try counts the boots that used it and did not stay up 5 minutes (a crash or a
// hang in the engine restarts the watch), and after two of them it stays off until `de on`. Off in safe mode -----
#define DE_HEALTHY_MS 300000u
bool fig_safe_mode(void);                   // (sys/recovery.h)
static bool de_on;
static int8_t de_state = -1;                 // −1 not decided this boot, 0 off, 1 on and counted, 2 on and proved
static uint32_t de_calls, de_px, de_refused;
static void de_tick(void)                    // the event loop: up long enough, the count is cleared
{
    if (de_state == 1 && de_on && wp2_millis() > DE_HEALTHY_MS) { settings_set("de.try", "0"); de_state = 2; }
}
static bool de_cov(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha)
{
    if (de_state < 0) {
        char v[4] = "";
        settings_get("de.try", v, sizeof v);
        const int tries = atoi(v);
        de_on = !fig_safe_mode() && tries < 2;
        if (de_on) { v[0] = (char)('1' + tries); v[1] = 0; settings_set("de.try", v); }
        de_state = de_on;
    }
    if (!de_on) return false;
    // ponytail: only what deblend proved on the watch: an even width, the mask's address a multiple of 4. A text layer of
    // an odd width (most are) stays the loop's until deblend runs odd widths and offset masks on a watch
    if ((w & 1) || ((uintptr_t)cov & 3)) return false;
    const uint32_t a = alpha >= 256 ? 255 : (uint32_t)alpha;
    if (wp2_de_blend(px, FIG_W * 3, (uint32_t)w, (uint32_t)h, a << 24 | rgb, (uint8_t *)(uintptr_t)cov, (uint32_t)w)) { de_refused++; return false; }
    de_calls++;
    de_px += (uint32_t)(w * h);
    return true;
}
static void de_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && (!strcmp(a, "on") || !strcmp(a, "off"))) {
        de_on = a[1] == 'n';
        de_state = de_on ? 2 : 0;
        if (de_on) settings_set("de.try", "0");
    }
    printf("@DE %s: %lu layers, %lu px, %lu refused\n", de_on ? "on" : "off", (unsigned long)de_calls, (unsigned long)de_px, (unsigned long)de_refused);
    de_calls = de_px = de_refused = 0;
}
// ----- temporary (-DFIG_SPAN_PROF): the console's `spans on`, a motion, `spans`: the time in the span loops by span length
// against the frame loop's work. The core's cycle counter is turned on by the command, not at boot -----
#ifdef FIG_SPAN_PROF
static void spans_cmd(const char *a, const char *rest)
{
    (void)rest;
    extern uint32_t wp2_frames, fig__work_ms;
    static uint32_t f0, w0, per_ms;
    if (a && !strcmp(a, "on")) {
        *(volatile uint32_t *)0xE000EDFC |= 1u << 24;       // DEMCR.TRCENA
        *(volatile uint32_t *)0xE0001000 |= 1;              // DWT_CTRL.CYCCNTENA
        uint32_t t = wp2_millis(), c;
        while (wp2_millis() == t) {}                        // a ms edge, then the cycles of 20 ms
        t = wp2_millis(); c = SPAN_NOW();
        while (wp2_millis() - t < 20) {}
        per_ms = (SPAN_NOW() - c) / 20;
        if (!per_ms) { printf("@ERR spans: no cycle counter\n"); return; }
        memset(fig__span, 0, sizeof fig__span);
        f0 = wp2_frames; w0 = fig__work_ms; fig__span_on = true;
        printf("@SPANS on, %lu cycles a ms\n", (unsigned long)per_ms);
        return;
    }
    if (!fig__span_on) { printf("@ERR spans on first\n"); return; }
    static const char *const kind[4] = { "fill", "blend", "mask", "image" }, *const len[5] = { "<=8", "<=32", "<=128", "<=300", ">300" };
    double sum[4] = { 0 };
    for (int k = 0; k < 4; k++) for (int b = 0; b < 5; b++) {
        const fig_span_t *s = &fig__span[k][b];
        if (!s->calls) continue;
        double ms = (double)s->cycles / per_ms;
        sum[k] += ms;
        printf("@SPAN %s %s: %lu calls, %lu px, %.1f ms\n", kind[k], len[b], (unsigned long)s->calls, (unsigned long)s->px, ms);
    }
    printf("@SPANS %lu frames, work %lu ms: fill %.0f, blend %.0f, mask %.0f, image %.0f\n", (unsigned long)(wp2_frames - f0),
           (unsigned long)(fig__work_ms - w0), sum[0], sum[1], sum[2], sum[3]);
    memset(fig__span, 0, sizeof fig__span);
    f0 = wp2_frames; w0 = fig__work_ms;
    if (a && !strcmp(a, "off")) fig__span_on = false;
}
#endif
// ----- how the last run ended (Settings › About › Diagnostics, console `diag`). The stock's reboot reason 0x10148D74:
// type 0 a restart asked for (reason 70: figOS hung, main.rs hang_tick; 71: figOS asked, its Restart), 1 and 3 a key or power, 4 none of the known, a
// watchdog among them, 5 the power controller's. And its coredump partition, written by its fatal error handler and
// overwritten by the next one: 'C' 'D', u16 version, u32 size; at 0x1000 Zephyr's dump: 'Z' 'E' (12 bytes, reason at +8),
// blocks 'A' (u16 version, u16 size; r0-r3 r12 lr pc xpsr sp) and 'M' (u16 version, u32 start, u32 end, bytes: the
// thread, name +0x78; its stack; and the stock's own record of the first fault, FAULT_REC: the thread's name +0x80, pc
// and call chain +0xA0, right even when its handler faulted again, which the registers then tell). Shown are code addresses alone: the rest of a stack may hold personal data.
// Stock addresses are app.bin's, F+ ones the figOS image's (figos-shell ELF), if it loaded where it was then -----
extern int32_t figos_view(uint32_t, uint32_t, void *);
#define FAULT_REC 0x3801E460u
#define IMAGE_MAX 0x110000u
#define IMAGE_BASE ((uint32_t)(uintptr_t)figos_view & ~1u)
static bool code_at(uint32_t a) { return (a >= 0x10000200u && a < 0x10270000u) || (a >= IMAGE_BASE + 4 && a < IMAGE_BASE + 0x100000u); }
static bool return_addr(uint32_t w)                 // follows a bl or a blx
{
    if (!(w & 1) || !code_at(w & ~1u)) return false;
    const uint16_t *p = (const uint16_t *)(uintptr_t)(w & ~1u);
    return ((p[-2] & 0xF800) == 0xF000 && (p[-1] & 0xD000) == 0xD000) || (p[-1] & 0xFF87) == 0x4780;
}
static int put_addr(char *out, int n, uint32_t a)
{
    bool own = a >= IMAGE_BASE && a < IMAGE_BASE + IMAGE_MAX;
    return snprintf(out, n, own ? " F+%lx" : " %lx", (unsigned long)(own ? a - IMAGE_BASE : a));
}
// figOS's tasks run on stacks of their own, which the stock's dump doesn't have: before a fault of its own making
// (abort, syscalls.c) the calls that led there go to the low end of the thread's stack, after the thread itself (_kernel
// 0x380445B0 current +8, k_thread 0x118), which it does have
#define TRAIL 0x4C415254u
#define TRAIL_MAX 14
void wp2_abort_trail(const uint32_t *sp)
{
    uint32_t t = *(volatile uint32_t *)0x380445B8u, n = 0;
    if (t < IMAGE_BASE || t >= IMAGE_BASE + IMAGE_MAX) return;       // not figOS's thread
    uint32_t *to = (uint32_t *)(uintptr_t)(t + 0x118);
    for (int i = 0; i < 400 && n < TRAIL_MAX; i++) if (return_addr(sp[i])) to[2 + n++] = sp[i] & ~1u;
    to[0] = TRAIL; to[1] = n;
}
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
/// The dump d of n bytes as a line; false: not a dump
static uint8_t peek8(uint32_t a);
static bool dump_line(const uint8_t *d, uint32_t n, char *out, int cap)
{
    if (n < 12 || d[0] != 'Z' || d[1] != 'E') return false;
    uint32_t r[9] = { 0 };
    char name[17] = "?";
    const uint8_t *stack = NULL, *end = NULL, *rec = NULL, *trail = NULL;
    for (uint32_t at = 12; at + 5 <= n;) {
        if (d[at] == 'A') {
            uint32_t len = d[at + 3] | d[at + 4] << 8;
            if (len < sizeof r || at + 5 + len > n) break;
            memcpy(r, d + at + 5, sizeof r);
            at += 5 + len;
        } else if (d[at] == 'M' && at + 11 <= n) {
            uint32_t a = rd32(d + at + 3), b = rd32(d + at + 7);
            const uint8_t *m = d + at + 11;
            if (b < a || b - a > n - at - 11) break;
            if (a == FAULT_REC && b - a >= 0xC4) rec = m;
            else if (b - a >= 0x88 && b - a < 0x200) {                        // the thread
                int i = 0;
                for (; i < 16 && m[0x78 + i] >= 32 && m[0x78 + i] < 127; i++) name[i] = (char)m[0x78 + i];
                name[i] = 0;
                if (!i) snprintf(name, sizeof name, a >= IMAGE_BASE && a < IMAGE_BASE + IMAGE_MAX ? "figOS" : "%08lx", (unsigned long)a);
            } else if (b - a >= 8 + 4 * TRAIL_MAX && rd32(m) == TRAIL && rd32(m + 4) <= TRAIL_MAX) trail = m;
            else if (!stack || (r[8] >= a && r[8] < b)) {              // its stack: from sp, or all (a fault in an interrupt)
                stack = m + (r[8] >= a && r[8] < b ? r[8] - a : 0);
                end = m + (b - a);
            }
            at += 11 + (b - a);
        } else break;
    }
    int k = snprintf(out, cap, "Crash %lu in %s:", (unsigned long)rd32(d + 8), name);
    int found = 0;
    if (trail) {
        k += snprintf(out + k, k < cap ? cap - k : 0, " gave up");
        for (uint32_t i = 0; i < rd32(trail + 4) && k < cap - 14; i++) k += put_addr(out + k, cap - k, rd32(trail + 8 + 4 * i));
        return true;
    }
    if (rec && rd32(rec + 0xA0)) {
        for (int i = 0; i < 9 && k < cap - 14 && rd32(rec + 0xA0 + i * 4); i++) k += put_addr(out + k, cap - k, rd32(rec + 0xA0 + i * 4));
        return true;
    }
    if (k < cap) k += put_addr(out + k, cap - k, r[6]);
    if (k < cap) k += put_addr(out + k, cap - k, r[5] & ~1u);
    for (; stack && stack + 4 <= end && found < 16 && k < cap - 14; stack += 4) {
        if (!return_addr(rd32(stack))) continue;
        k += put_addr(out + k, cap - k, rd32(stack) & ~1u);
        found++;
    }
    return true;
}
static int power_line(char *out, int n);
bool board_diag(char *out, int n)
{
    uint16_t type = 0;
    uint8_t reason = 0, h[16];
    ((void (*)(uint16_t *, uint8_t *))0x10148D75)(&type, &reason);
    // the clock now (state 0x3802A24C: the level's index +0x18, the table +0x20, 14 bytes a level, CPU MHz at +2), and
    // what it gives: a million turns of a loop, 256 KB copied in PSRAM
    uint32_t mhz = 0;
    memcpy(&mhz, (const uint8_t *)(uintptr_t)rd32((const uint8_t *)0x3802A24C + 0x20) + 14 * peek8(0x3802A24C + 0x18) + 2, 2);
    uint32_t t0 = wp2_millis(), turns = 1000000;
    __asm volatile("1: subs %0, #1\n bne 1b" : "+l"(turns) : : "cc");
    uint32_t t1 = wp2_millis();
    uint8_t *m = heap_caps_malloc(0x20000, MALLOC_CAP_SPIRAM);
    if (m) for (int i = 0; i < 4; i++) { memcpy(m, m + 0x10000, 0x10000); __asm volatile("" : : "r"(m) : "memory"); }
    uint32_t t2 = wp2_millis();
    heap_caps_free(m);
    int k = snprintf(out, n, "%s. CPU %lu MHz%s, loop %lu, copy %lu. Restart %u/%u. ", gfx_speed[0] ? gfx_speed : "No frames timed yet",
                     (unsigned long)mhz, DVFS_LOCKED ? " locked" : "", (unsigned long)(t1 - t0), (unsigned long)(t2 - t1), type, reason);
    if (k < n) k += power_line(out + k, n - k);
    // the heap figOS shares with the stock (ResFbHeap 0x38043824: free +8, the lowest since boot +0xC): at 0 the watch resets
    if (k < n) k += snprintf(out + k, n - k, "Stock memory %lu KB, lowest %lu. ", (unsigned long)rd32((const uint8_t *)0x3804382C) / 1024,
                             (unsigned long)rd32((const uint8_t *)0x38043830) / 1024);
    extern uint32_t wp2_frames_lost(void);
    if (k < n) k += snprintf(out + k, n - k, "Frames lost %lu. Touches", (unsigned long)wp2_frames_lost());
    for (int i = 0; i < 6 && k < n; i++) k += snprintf(out + k, n - k, " %u/%u", touches[i].ms, touches[i].px);
    if (k < n) k += snprintf(out + k, n - k, ". ");
    if (k >= n) return true;
    int (*const read)(uint32_t, void *, uint32_t, void *, void *) = (int (*)(uint32_t, void *, uint32_t, void *, void *))0x10106B2D;
    uint8_t *d = NULL;
    uint32_t size = 0;
    if (!read(0, h, sizeof h, NULL, NULL) && h[0] == 'C' && h[1] == 'D') size = rd32(h + 4);
    if (size && size <= 0x13000 && (d = heap_caps_malloc(size, MALLOC_CAP_SPIRAM)) && read(0x1000, d, size, NULL, NULL)) size = 0;
    if (!d || !size || !dump_line(d, size, out + k, n - k)) snprintf(out + k, n - k, "No crash kept");
    heap_caps_free(d);
    return true;
}
static void diag_cmd(const char *a, const char *rest)
{
    (void)a; (void)rest;
    char s[520];
    board_diag(s, sizeof s);
    for (size_t i = 0, n = strlen(s); i < n; i += 100) printf("@DIAG %.100s\n", s + i);   // (a console message is 128 bytes)
}
// `fps` twice: the frames figOS sent between the two (swipe, open the launcher meanwhile)
static void fps_cmd(const char *a, const char *rest)
{
    (void)a; (void)rest;
    extern uint32_t wp2_frames;
    static uint32_t f0, t0;
    uint32_t f = wp2_frames, t = wp2_millis();
    extern uint32_t fig__fast_frames;                // (os.c: loop rounds at the doubled rate, small frames)
    static uint32_t q0;
    if (t0 && t != t0) printf("@FPS %.1f (%lu frames in %.1f s; %lu loops at %d Hz)\n", (f - f0) * 1000.0 / (t - t0), (unsigned long)(f - f0),
                              (t - t0) / 1000.0, (unsigned long)(fig__fast_frames - q0), 2 * FIG_FRAME_HZ);
    else printf("@FPS counting: send fps again\n");
    q0 = fig__fast_frames;
    extern void wp2_surface_stats(uint32_t out[5]);
    uint32_t s[5];
    wp2_surface_stats(s);
    if (t0 && s[0]) printf("@SEND per frame ms: queued %.1f, cache sync %.1f, post %.1f, composer %.1f (%lu posts)\n",
                           (double)s[1] / s[0], (double)s[2] / s[0], (double)(s[3] - s[2]) / s[0], (double)s[4] / s[0],
                           (unsigned long)s[0]);
    uint32_t m[3];                                   // transitions the composer ran: frames, ms, the longest gap
    wp2_move_stats(m);
    if (t0 && m[1]) printf("@MOVE %.1f fps (%lu frames in %lu ms, longest gap %lu ms)\n", m[0] * 1000.0 / m[1], (unsigned long)m[0],
                           (unsigned long)m[1], (unsigned long)m[2]);
    extern uint32_t fig__work_ms;                    // (os.c: ms of figOS's work in its frame loop, the waits for a buffer left out)
    static uint32_t w0;
    if (t0 && f != f0) printf("@WORK %.1f ms a frame sent\n", (double)(fig__work_ms - w0) / (f - f0));
    w0 = fig__work_ms;
    f0 = f; t0 = t;
}
static void pkg_poll(void)
{
    if (!pkg_due) return;
    uint8_t h[PKG_HEAD];
    uint32_t size = 0;
    if (wp2_file_io(PKG_PATH, 0, h, sizeof h, false) != (int)sizeof h) { pkg_due = false; return; }
    memcpy(&size, h + 0x24, 4);
    uint32_t version;                                                         // the store's build number
    memcpy(&version, h + 0x20, 4);
    if (!memcmp(h, "WP2A", 4) && h[6] == 3 && size && size <= 0x20000) {      // (the stub checked its CRCs)
        uint8_t *m = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
        if (!m) return;                                                       // no memory now: next time
        if (wp2_file_io(PKG_PATH, PKG_HEAD, m, size, false) != (int)size) { heap_caps_free(m); return; }
        if (!fig__wasm_take(m, size, version)) { heap_caps_free(m); return; }          // a console request under way: next time
    } else {
        ESP_LOGW("apps", "W.pkg isn't a figOS app's package");
    }
    wp2_file_remove(PKG_PATH);
    pkg_due = false;
}

// ----- the time zone: the phone's (Nothing X's time sync sets the stock's offset; FMC Companion says it in its R1T),
// handed to figOS as a computer on USB hands
// its own (the console's `clock EPOCH POSIX NAME`: kept as tz and tz.id, so Settings shows "UTC+3"). Only when the
// phone's offset changed since it was last seen (settings wp2.zone and wp2.kzone, one for each app: the stock's stays
// at an old offset while only the Companion syncs), and only when figOS's zone reads otherwise now: a
// zone the user chose that agrees (Berlin's, with its summer time) stays, and so does one chosen while the phone's
// stood still. ponytail: a fixed offset; across a summer-time change the phone's next sync brings the new one -----
#define ZONE_POLL_MS 5000
static int local_offset(time_t t)
{
    struct tm l, g;
    localtime_r(&t, &l);
    gmtime_r(&t, &g);
    int days = l.tm_year != g.tm_year ? (l.tm_year > g.tm_year ? 1 : -1) : l.tm_yday - g.tm_yday;
    return days * 86400 + (l.tm_hour - g.tm_hour) * 3600 + (l.tm_min - g.tm_min) * 60;
}
static fig_console_fn clock_cmd(void)                       // registered by figOS's clock, after the first polls
{
    for (int i = 0; i < ncmds; i++) if (!strcmp(cmds[i].name, "clock")) return cmds[i].fn;
    return NULL;
}
static void zone_from_phone(const char *key, int32_t z)
{
    fig_console_fn clock = clock_cmd();
    char was[16] = "";
    settings_get(key, was, sizeof was);
    if (!clock || (was[0] && atoi(was) == z)) return;
    snprintf(was, sizeof was, "%ld", (long)z);
    settings_set(key, was);
    time_t now = time(NULL);
    if (local_offset(now) == z) return;
    int a = z < 0 ? -z : z;
    char hm[8] = "", rule[24], id[16], epoch[24];
    if (a % 3600) snprintf(hm, sizeof hm, ":%02d", a % 3600 / 60);
    if (z) snprintf(rule, sizeof rule, "STD%c%d%s", z < 0 ? '+' : '-', a / 3600, hm);   // POSIX: west is positive
    else snprintf(rule, sizeof rule, "UTC0");
    if (z) snprintf(id, sizeof id, "UTC%c%d%s", z < 0 ? '-' : '+', a / 3600, hm);
    else snprintf(id, sizeof id, "UTC");
    snprintf(epoch, sizeof epoch, "%lld", (long long)now);
    char arg[48];
    snprintf(arg, sizeof arg, "%s %s", rule, id);
    clock(epoch, arg);
    ESP_LOGI("clock", "the phone's zone: %s", id);
}
static void zone_poll(void)
{
    static uint32_t at;
    static int32_t seen = INT32_MIN;
    if (at && wp2_millis() - at < ZONE_POLL_MS) return;
    at = wp2_millis() | 1;
    int32_t z = wp2_zone();
    if (!clock_cmd() || z == INT32_MIN || z == seen || wp2_unix_time() < 0) return;
    seen = z;
    zone_from_phone("wp2.zone", z);
}

// ----- the time from FMC Companion: "R1T", u32 UTC seconds, i32 seconds east of UTC (little-endian; companion
// docs/miniapp-rpc.md, "The time"). Not the stock's own time sync (0x8004): a watch more than 2 min ahead answers that
// one with a factory recovery. The stock's clock stays as it is, figOS keeps the difference (host_time) -----
static bool wall_phone;
static void phone_time(const uint8_t *m)
{
    uint32_t t = m[0] | m[1] << 8 | m[2] << 16 | (uint32_t)m[3] << 24;
    int32_t z = (int32_t)(m[4] | m[5] << 8 | m[6] << 16 | (uint32_t)m[7] << 24);
    // ponytail: one that comes in the second before figOS's clock starts is lost; the Companion's next one sets it
    if (!clock_cmd() || t < FIG_CLOCK_MIN || z < -14 * 3600 || z > 14 * 3600) return;
    long long off = (long long)t - (long long)time(NULL);
    if (off > 1 || off < -1) {
        fig__clock_set((time_t)t, FIG_CLOCK_WIFI);          // ("From the phone over Bluetooth")
        wall_phone = true;
        ESP_LOGI("clock", "the phone's time: %lld s off", off);
    }
    zone_from_phone("wp2.kzone", z);
}

// ----- the panel off: the time slept added to figOS's clock, the watch asked to wake for the next alarm (fig_wake_at) or
// not any more, and where the battery goes (console `power`, Diagnostics) -----
static struct { bool on; int64_t t0, seen, lit; int pct0; } pw;     // lit: ms with the panel on
static void sleep_tick(bool off)
{
    extern double fig__next_wake(void);
    static double armed = INFINITY;
    wp2_clock_sync();
    int64_t t = esp_timer_get_time() / 1000;
    if (!pw.on) { bool a, b; pw.on = true; pw.t0 = pw.seen = t; pw.pct0 = wp2_battery(&a, &b); }
    if (!off) pw.lit += t - pw.seen;
    pw.seen = t;
    double at = off ? fig__next_wake() : INFINITY;
    if (at == armed || fabs(at - armed) < 2) return;                 // (an alarm's is made of whole seconds: it wavers by one)
    armed = at;
    double ms = (at - fig_now()) * 1000;
    wp2_wake_in(isinf(at) ? 0 : ms < 1 ? 1 : ms > 2e9 ? 2000000000u : (uint32_t)ms);
}
static int power_line(char *out, int n)
{
    extern int64_t wp2_slept_ms;
    bool a, b;
    int64_t up = pw.seen - pw.t0;
    if (up < 1) up = 1;
    return snprintf(out, (size_t)n, "Up %.1f h: deep sleep %d%%, screen on %d%%, battery %d to %d%%. ", (double)up / 3.6e6,
                    (int)(wp2_slept_ms * 100 / up), (int)(pw.lit * 100 / up), pw.pct0, wp2_battery(&a, &b));
}
static void power_cmd(const char *a, const char *rest) { (void)a; (void)rest; char s[120]; power_line(s, sizeof s); printf("@POWER %s\n", s); }

static void audio_pump(void);
static bool audio_busy(void);
static uint32_t rtw_pauses, rtw_resumes, rtw_resumed_at;   // console rtw
void wp2_input_poll(uint32_t timeout_ms)
{
    struct wp2_event ev;
    extern uint32_t vib_until;                  // stubs.c fig_sfx
    // Paused (a stock popup on top, the screen off) every figOS task waits here till RESUME, or till an app's time comes
    // (fig__due: an alarm, a timer, a workout's second). Drawing on into a dropped frame took the CPU from the stock popup.
    // The wait is cut into NOTE_POLL_MS steps so a notification shows within a step, paused too.
    uint32_t until = wp2_millis() + timeout_ms;
    for (;;) {
        if (vib_until && (int32_t)(wp2_millis() - vib_until) >= 0) { vib_until = 0; wp2_vibrate(0); }
        drag_step();
        audio_pump();
        zone_poll();
        pkg_poll();
        if (awake_until) screen_apply();
        de_tick();
        sleep_tick(in.paused || wp2_ambient());
        if (notes_poll() | link_poll() | charger_poll()) break;
        extern bool fig__due(void);
        int32_t left = (int32_t)(until - wp2_millis());
        extern int64_t wp2_waited_us;
        int64_t t0 = esp_timer_get_time();
        bool paused = in.paused && !link_awake();
        int32_t step = audio_busy() ? AUDIO_POLL_MS : NOTE_POLL_MS;
        bool got = wp2_event(paused || left > step ? (uint32_t)step : left < 0 ? 0 : (uint32_t)left, &ev);
        wp2_waited_us += esp_timer_get_time() - t0;
        if (!got) {
            if (paused ? !fig__due() : left > step) continue;
            break;
        }
        until = wp2_millis();                           // one came: the rest without waiting
        touch_ms = (uint16_t)ev.delta;                  // (the touch's kinds)
        switch (ev.kind) {
        case WP2_TOUCH_DOWN:
            if (finger()) touch_push(false, false, 0, 0);           // its lift was lost
            in.x0 = ev.x;
            in.y0 = ev.y;
            in.drag = false;
            in.t0 = wp2_millis(); in.far = 0;
            touch_push(true, true, ev.x, ev.y);
            break;
        case WP2_TOUCH_MOVE:
            if (finger()) touch_at(ev.x, ev.y);                     // (else the rest of a touch the stock used: a wake's)
            break;
        case WP2_TOUCH_UP:
            // (the lift's point the stock reports is not where the finger was: a tap at 233,400 lifted at 205,353)
            if (!finger()) break;
            touch_push(false, false, 0, 0);
            memmove(touches, touches + 1, sizeof touches - sizeof touches[0]);
            touches[5].ms = (uint16_t)(wp2_millis() - in.t0); touches[5].px = (uint16_t)in.far;
            break;
        // ponytail: the crown sends several steps a notch; KNOB_DIV of them make one figOS detent (watch-tuned guess)
        case WP2_CROWN: in.crown += ev.delta; in.knob += in.crown / KNOB_DIV; in.crown %= KNOB_DIV; break;
        case WP2_BUTTON: in.button_until = wp2_millis() + BUTTON_HOLD_MS; break;
        case WP2_COVER: { extern void fig__lock_now(void); fig__lock_now(); } break;
        case WP2_REPAINT: gfx_invalidate(); break;
        case WP2_PAUSE: in.paused = true; in.cancel = in.on; in.qn = 0; in.on = false; wp2_pauses++; rtw_pauses++; break;
        // the stock drew over the panel meanwhile (or LVGL refreshed the view): every pixel again, nothing kept
        // the panel on again: a raise of the wrist (with the AOD on, figOS wakes as the AOD ends), a tap or the button
        // the stock read, a popup gone; figOS's own lock ends with it, or the stock's lit panel shows its black
        // (unlocked, the stock asleep without the AOD: the screen-off timer counts from now, not from before it slept)
        case WP2_RESUME: { extern void fig__wake_glance(void); extern void fig__screen_timer_reset(double);
                           fig__wake_glance(); fig__screen_timer_reset(fig_now()); } rtw_resumes++; rtw_resumed_at = wp2_millis(); in.paused = false; gfx_invalidate(); { extern void fig__wake_now(void); fig__wake_now(); } break;
        }
    }
}

// The frame loop's wait between passes (os.c calls it where the simulator paces). A pass that sent nothing (its probe
// matched the panel: a still screen) waits for the next input event or notification, IDLE_MS at most, instead of the
// 33 ms to the next pass: figOS's thread asleep, the stock's threads (BLE, the UI, an OTA) get the CPU. It answers
// false: os.c's own wait follows (1 ms, the pass took longer than a frame), so figOS's other tasks get their turn.
// ponytail: what changes with time alone (a minute, a timer on screen) shows up to IDLE_MS late; os.c's next due
// time handed down here would make it exact
#define IDLE_MS 1000
static int8_t wrist_on;        // (the wrist turned away, below: part of the stock's raise to wake)
// ----- where the CPU goes: the stock's Zephyr threads (docs/recon.md "Thread list", JX402 1.0.0.73: _kernel
// 0x380445B0, list head +0x2C, k_thread next +0x74, name +0x78, s8 prio +0xE, u64 run time +0xC0). Read only; shares
// of the run time between two samples, so its unit doesn't matter. Console `threads` (since the last `threads`) and
// `mem`; a figOS loop that didn't come round for STALL_MS with the screen on logs the threads that ran meanwhile -----
#include <malloc.h>
#define THR_MAX 64
#define STALL_MS 1500
typedef struct { int n; uint32_t at; uint32_t t[THR_MAX]; uint64_t rt[THR_MAX]; } thr_snap_t;
static bool thr_ok(uint32_t p) { return p >= 0x2F000000u && p < 0x3A000000u && !(p & 3); }
static void thr_sample(thr_snap_t *s)
{
    s->n = 0;
    s->at = wp2_millis();
    uint32_t p = *(volatile uint32_t *)(0x380445B0u + 0x2C);
    while (thr_ok(p) && s->n < THR_MAX) {                 // (bounded: a thread ending under us can't loop it)
        s->t[s->n] = p;
        s->rt[s->n++] = *(volatile uint64_t *)(p + 0xC0);
        p = *(volatile uint32_t *)(p + 0x74);
    }
}
static void thr_name(uint32_t p, char out[17])
{
    int i = 0;
    for (; i < 16; i++) { char c = *(volatile char *)(p + 0x78 + i); if (c < 32 || c > 126) break; out[i] = c; }
    out[i] = 0;
    if (!i) snprintf(out, 17, "%08lx", (unsigned long)p);
}
// the top `top` threads by their share of the run time from a to b: "@THR" lines (console) or the log
static void thr_report(const thr_snap_t *a, const thr_snap_t *b, int top, bool console)
{
    uint64_t d[THR_MAX], sum = 0;
    for (int i = 0; i < b->n; i++) {
        d[i] = 0;
        for (int j = 0; j < a->n; j++)
            if (a->t[j] == b->t[i] && b->rt[i] >= a->rt[j]) { d[i] = b->rt[i] - a->rt[j]; break; }
        sum += d[i];
    }
    if (!sum) { if (console) printf("@THR no run time counted\n"); return; }
    if (console) printf("@THR %d threads, %lu ms\n", b->n, (unsigned long)(b->at - a->at));
    for (int k = 0; k < top; k++) {
        int m = -1;
        for (int i = 0; i < b->n; i++) if (d[i] && (m < 0 || d[i] > d[m])) m = i;
        if (m < 0) break;
        char nm[17];
        thr_name(b->t[m], nm);
        int prio = *(volatile int8_t *)(b->t[m] + 0xE);
        float pct = 100.0f * (float)d[m] / (float)sum;
        if (console) printf("@THR %5.1f%% %s (prio %d)\n", pct, nm, prio);
        else ESP_LOGW("cpu", "  %5.1f%% %s (prio %d)", pct, nm, prio);
        d[m] = 0;
    }
}
static thr_snap_t *thr_cmd_last, *thr_loop[2];
static void threads_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (!thr_cmd_last && !(thr_cmd_last = heap_caps_calloc(1, sizeof *thr_cmd_last, MALLOC_CAP_SPIRAM))) {
        printf("@ERR threads: no memory\n");
        return;
    }
    thr_snap_t now;
    thr_sample(&now);
    if (!thr_cmd_last->n) printf("@THR counting: send threads again\n");
    else thr_report(thr_cmd_last, &now, a ? atoi(a) : 12, true);
    *thr_cmd_last = now;
}
// `mem`: the heap's totals
static void mem_cmd(const char *a, const char *rest)
{
    (void)a; (void)rest;
    extern size_t wp2_heap_free(void);
    struct mallinfo mi = mallinfo();
    printf("@MEM heap %lu KB: in use %lu KB, free inside %lu KB; never claimed %lu KB\n", (unsigned long)mi.arena / 1024,
           (unsigned long)mi.uordblks / 1024, (unsigned long)mi.fordblks / 1024, (unsigned long)wp2_heap_free() / 1024);
}
// every loop round: a gap over STALL_MS with the screen on at both ends is a stall; log it and who ran
static void stall_check(void)
{
    static bool was_locked = true;
    bool locked = fig_locked();
    if (!thr_loop[0]) {
        thr_snap_t *p = heap_caps_calloc(2, sizeof *p, MALLOC_CAP_SPIRAM);
        if (!p) return;
        thr_loop[0] = p; thr_loop[1] = p + 1;
    }
    thr_sample(thr_loop[1]);
    uint32_t gap = thr_loop[1]->at - thr_loop[0]->at;
    static uint32_t pauses_seen;
    bool paused_between = pauses_seen != wp2_pauses;
    pauses_seen = wp2_pauses;
    if (!locked && !was_locked && !paused_between && !in.paused && thr_loop[0]->n && gap > STALL_MS) {
        ESP_LOGW("cpu", "stall: figOS's loop away %lu ms; the CPU meanwhile:", (unsigned long)gap);
        thr_report(thr_loop[0], thr_loop[1], 5, false);
    }
    thr_snap_t *t = thr_loop[0]; thr_loop[0] = thr_loop[1]; thr_loop[1] = t;
    was_locked = locked;
}

bool host_pace(double t_start)
{
    (void)t_start;
    stall_check();
    extern uint32_t wp2_frames, vib_until;
    static uint32_t seen;
    bool still = wp2_frames == seen;
    seen = wp2_frames;
    // (a frame drawn but not sent yet, the panel still reading the one before, isn't a still screen: asleep here, no
    // task of figOS's runs, and an animation froze till the next touch, a second at most)
    if (!still || in.on || in.qn || board_top() || vib_until || !gfx_wait_idle(0)) return false;
    wp2_input_poll(wrist_on > 0 ? 150 : IDLE_MS);   // (the wrist is read between frames)
    return false;
}

static uint16_t touch_age;
float board_touch_age(void) { return touch_age / 1000.0f; }

// ----- the wrist turned away: the screen off, the other half of raise to wake (on with it). No gyroscope, and the stock
// only has the raise. The pose the watch is read in is taken as it lights; turned 40 degrees from it with the face
// lower, for 300 ms, it sleeps. A pose that isn't face-up never arms it, so looking up at it in bed is left be.
// Console `wrist`: the reading (flat, face up: z near +1); `wrist log`: every reading, on and off -----
#define WRIST_SETTLE_MS 500
#define WRIST_AWAY_MS 300
static bool wrist_log;
static void wrist_tick(bool finger_on)
{
    static float ref[3];
    static uint32_t lit, away, last, asked;
    static bool have;
    extern bool fig__may_sleep(void);
    const uint32_t now = wp2_millis();
    if (now - last < 100) return;
    if (now - last > 2000) lit = 0;              // figOS wasn't running: a new look
    last = now;
    if (!asked || now - asked > 2000) {          // Raise to wake's own switch (off with it, and under Do not disturb)
        extern int board_raise_wake(int set), board_dnd(int set);
        wrist_on = board_raise_wake(-1) > 0 && board_dnd(-1) <= 0;
        asked = now | 1;
    }
    if (!wrist_on || in.paused || wp2_ambient() || !fig__may_sleep()) { lit = 0; return; }
    if (!lit) { lit = now | 1; have = false; away = 0; return; }
    float a[3];
    if (!board_accel(&a[0], &a[1], &a[2])) { if (wrist_log) printf("@WRIST no reading\n"); return; }
    const float m = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (wrist_log) printf("@WRIST x %.2f y %.2f z %.2f seen z %.2f\n", a[0], a[1], a[2], have ? ref[2] : 0.0f);
    if (m < 0.7f || m > 1.3f) return;            // swinging: gravity can't be told from the movement
    for (int i = 0; i < 3; i++) a[i] /= m;
    if (now - lit < WRIST_SETTLE_MS) return;
    // ref is the pose it's being looked at in: the most face-up one seen, following only small, slow changes, so
    // a gentle turn away isn't taken for the new way of looking at it
    if (!have || finger_on || a[2] > ref[2] + 0.1f) { memcpy(ref, a, sizeof ref); have = true; away = 0; return; }
    const float like = a[0] * ref[0] + a[1] * ref[1] + a[2] * ref[2];
    if (like < 0.77f && ref[2] > 0.3f && ref[2] - a[2] > 0.3f) {      // turned 40 degrees, the face now lower
        if (!away) away = now | 1;
        else if (now - away >= WRIST_AWAY_MS) {
            extern void fig__lock_now(void);
            if (wrist_log) printf("@WRIST off\n");
            fig__lock_now();
            wp2_sleep_now();
            lit = 0;
        }
    } else {
        away = 0;
        if (like > 0.94f) for (int i = 0; i < 3; i++) ref[i] += (a[i] - ref[i]) * 0.03f;
    }
}
static void wrist_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && !strcmp(a, "log")) { wrist_log = !wrist_log; printf("@WRIST log %s\n", wrist_log ? "on" : "off"); return; }
    float x = 0, y = 0, z = 0;
    const bool ok = board_accel(&x, &y, &z);
    printf("@WRIST %s x %.2f y %.2f z %.2f (%s)\n", wrist_on ? "on" : "off", x, y, z, ok ? "read" : "no reading");
}
bool board_touch(int *x, int *y)
{
    static int16_t lx, ly;
    touch_age = 0;
    if (in.cancel) { in.cancel = false; fig_nav_touch_cancel(); }
    if (in.qn) {
        in.on = in.q[0].on;
        if (in.on) { lx = in.q[0].x; ly = in.q[0].y; }
        touch_age = (uint16_t)(wp2_millis() - in.q[0].ms);
        memmove(in.q, in.q + 1, sizeof in.q[0] * --in.qn);
    }
    if (in.on) { *x = lx; *y = ly; }
    wrist_tick(in.on);
    return in.on;
}
int board_knob_take(void) { int n = in.knob; in.knob = 0; return n; }
bool board_knob_pressed(void) { return false; }
bool board_top(void) { return (int32_t)(in.button_until - wp2_millis()) > 0; }
bool board_bottom(void) { return false; }

// ----- the board -----
int board_pclk_mhz = 40;
int64_t qspi_us_issue, qspi_us_wait;                                 // (gfx.c's frame log reads them)
uint32_t board_caps(void)
{
    return BOARD_CAP_TOUCH | BOARD_CAP_KNOB | BOARD_CAP_TOP | BOARD_CAP_BATTERY | BOARD_CAP_EMISSIVE | BOARD_CAP_IMU |
           BOARD_CAP_HEART | BOARD_CAP_GPS | BOARD_CAP_HEALTH | BOARD_CAP_PHONE | BOARD_CAP_VIBRATE |
           BOARD_CAP_SPEAKER | BOARD_CAP_MIC;
}
const char *board_name(void) { return "CMF Watch Pro 2"; }
// ----- emoji: the stock's emoji font, or the pack installed over it (cmf-watch-sdk docs/emoji.md: /NAND:/wp2apps/M.new
// or M.pkg, else the stock 52 in /NAND:C/emoji28.font): the same art figOS's text draws for what its fonts lack. The index stays in
// PSRAM; a glyph's pixels are read when figOS rasterises it (its glyph cache keeps it). Header u32 0, u32 count, 8 zero;
// entries {u32 cp, u16 w, u16 h, u32 offset, u16 advance, u16 y}; 30 x 30 pixels of 3 bytes, little-endian
// alpha << 18 | red << 12 | green << 6 | blue, 6 bits each -----
#define EMOJI_SIDE 30
#define EMOJI_MAX 1024
static const char *emoji_path;
static struct emoji_at { uint32_t cp, off; } *emoji_ix;
static int emoji_n;
static int emoji_find(uint32_t cp)
{
    int lo = 0, hi = emoji_n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (emoji_ix[m].cp == cp) return m;
        if (emoji_ix[m].cp < cp) lo = m + 1; else hi = m - 1;
    }
    return -1;
}
static bool emoji_has(uint32_t cp) { return emoji_find(cp) >= 0; }
static bool emoji_pixels(uint32_t cp, uint32_t *argb)
{
    static uint8_t raw[EMOJI_SIDE * EMOJI_SIDE * 3];
    int i = emoji_find(cp);
    if (i < 0) return false;
    if (wp2_file_io(emoji_path, emoji_ix[i].off, raw, sizeof raw, false) != (int)sizeof raw) {
        // the stock's emoji open renamed M.new to M.pkg meanwhile: the same pack, under its other name
        if (strcmp(emoji_path, "/NAND:/wp2apps/M.new")) return false;
        emoji_path = "/NAND:/wp2apps/M.pkg";
        if (wp2_file_io(emoji_path, emoji_ix[i].off, raw, sizeof raw, false) != (int)sizeof raw) return false;
    }
    for (int k = 0; k < EMOJI_SIDE * EMOJI_SIDE; k++) {
        uint32_t v = raw[k * 3] | raw[k * 3 + 1] << 8 | (uint32_t)raw[k * 3 + 2] << 16;
#define C6(x) ((((x) & 63) << 2) | (((x) & 63) >> 4))
        argb[k] = C6(v >> 18) << 24 | C6(v >> 12) << 16 | C6(v >> 6) << 8 | C6(v);
#undef C6
    }
    return true;
}
static void emoji_load(void)
{
    // M.new first: the stub leaves a checked pack there (an empty one: removed) and only the stock's own emoji font open
    // renames it to M.pkg, which under figOS may never come (the stock draws no text): figOS reads what was installed
    static const char *const PATHS[] = { "/NAND:/wp2apps/M.new", "/NAND:/wp2apps/M.pkg", "/NAND:C/emoji28.font" };
    for (size_t p = 0; p < sizeof PATHS / sizeof PATHS[0] && !emoji_ix; p++) {
        uint32_t head[4];
        int rc = wp2_file_io(PATHS[p], 0, head, sizeof head, false);
        if (p == 0 && rc == 0) p++;                     // an empty M.new: the pack removed, the stock's again
        if (rc != (int)sizeof head) continue;
        uint32_t n = head[1];
        if (head[0] || !n || n > EMOJI_MAX) { ESP_LOGW("emoji", "%s: not an emoji font", PATHS[p]); continue; }
        uint8_t *ix = heap_caps_malloc(n * 16, MALLOC_CAP_SPIRAM);
        emoji_ix = heap_caps_malloc(n * sizeof *emoji_ix, MALLOC_CAP_SPIRAM);
        bool ok = ix && emoji_ix && wp2_file_io(PATHS[p], 16, ix, n * 16, false) == (int)(n * 16);
        emoji_n = 0;
        for (uint32_t i = 0; ok && i < n; i++) {
            const uint8_t *e = ix + i * 16;
            uint32_t cp = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
            uint32_t off = e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24;
            bool sq = (e[4] | e[5] << 8) == EMOJI_SIDE && (e[6] | e[7] << 8) == EMOJI_SIDE;
            ok = sq && (!emoji_n || cp > emoji_ix[emoji_n - 1].cp);          // ascending, as the stub checks a pack
            if (ok) emoji_ix[emoji_n++] = (struct emoji_at){ cp, off };
        }
        heap_caps_free(ix);
        if (!ok) { ESP_LOGW("emoji", "%s: bad index", PATHS[p]); heap_caps_free(emoji_ix); emoji_ix = NULL; emoji_n = 0; continue; }
        emoji_path = PATHS[p];
        ESP_LOGI("emoji", "%d from %s", emoji_n, emoji_path);
    }
    static const text_emoji_t SRC = { EMOJI_SIDE, emoji_has, emoji_pixels };
    if (emoji_ix) text_emoji_source(&SRC);
}

void board_init(void)
{
    hold_clock();
    emoji_load();
    fig_console_add("pkg", pkg_cmd);
    fig_console_add("sramtest", sramtest_cmd);
    fig_console_add("fps", fps_cmd);
    fig_console_add("detest", detest_cmd);
    fig_console_add("deblend", deblend_cmd);
    fig_console_add("awake", awake_cmd);
    fig_console_add("drag", drag_cmd);
    fig_console_add("de", de_cmd);
    fig_console_add("wrist", wrist_cmd);
    gfx_hw_cov = de_cov;
#ifdef FIG_SPAN_PROF
    fig_console_add("spans", spans_cmd);
#endif
    fig_console_add("diag", diag_cmd);
    fig_console_add("power", power_cmd);
    { extern void rtw_cmd(const char *, const char *); fig_console_add("rtw", rtw_cmd); }
    fig_console_add("threads", threads_cmd);
    fig_console_add("mem", mem_cmd);
}
int board_led_count(void) { return 0; }
void board_leds(const uint8_t *rgb, int n) { (void)rgb; (void)n; }
void *board_i2c(void) { return NULL; }
// The stock's brightness: its five levels 0…4 (setting 0x1A; bit 0x100 is auto) through ux2sys_set_brightness
// (0x100E0C24: the level's panel value to the display driver, 0x101017D4). With save (0x101B9A84, the setting's
// handler, as the stock's brightness screen sets it) the level is the stock's setting too (its power-on level, the
// AOD's). figOS's own level (1…8) is saved; its dim before the screen goes off (40 % of it) only shown.
void board_brightness(int pct)
{
    extern int fig_brightness(void);
    int level = ((pct * 8 + 50) / 100 - 1) * 4 / 7;    // figOS 1…8 → 0 0 1 1 2 2 3 4 (rounded down: 8 alone is the brightest)
    uint32_t v = (uint32_t)(level < 0 ? 0 : level > 4 ? 4 : level);
    bool save = pct == fig_brightness() * 100 / 8;
    ((int (*)(uint32_t *))(save ? 0x101B9A85 : 0x101B9A8B))(&v);
}
void board_screen(bool on)
{
    screen_want = on;
    screen_apply();
    if (on && (in.paused || wp2_ambient())) panel_wake();   // figOS's own wish (an alarm) with the panel off
}
uint32_t board_te_count(int64_t *t_rise) { if (t_rise) *t_rise = 0; return 0; }
bool board_te_wait(int waiter, uint32_t n, int timeout_ms) { (void)waiter; (void)n; (void)timeout_ms; return false; }
int board_te_period_us(void) { return 0; }
void board_pmu_longpress(bool on) { (void)on; }
// the AOD: figOS locks and draws its ambient face
bool board_ambient(void)
{
    bool a = wp2_ambient();
    static bool was;
    if (was && !a) { extern void fig__wake_glance(void); fig__wake_glance(); }   // the AOD ended: a raise, or a touch (its input ends the glance)
    was = a;
    return a;
}
void board_pmu_guard(void) {}
void board_power_off(void) {}
int board_battery(bool *usb, bool *charging)
{
    bool charger = false, chg = false;
    int pct = wp2_battery(&charger, &chg);
    if (usb) *usb = charger;
    if (charging) *charging = chg;
    return pct;
}
int board_battery_mv(void) { return 0; }
int board_wake_arm(void) { return 0; }
void board_wake_disarm(void) {}
esp_codec_dev_handle_t board_speaker(void) { return NULL; }
esp_codec_dev_handle_t board_mic(void) { return NULL; }

// ----- the stock's sensors, records and phone (cmf-watch-sdk wp2-core stock.rs and the loader's hr.rs, gps.rs,
// motion.rs, media; docs/recon.md "Heart rate", "GPS", "Motion", "Watch 3 Pro faces"; docs/abi-1.4.md "Music";
// docs/recon-cinder-stage3.md "Weather"). JX402 1.0.0.73 addresses. ux2sys is read and set from figOS's thread, as
// notes_poll's do-not-disturb read does; ponytail: the loader did its sets from the UI tick, move them there (the
// shell's tick) if one ever races the stock -----
#define UX2SYS_SET 0x100E07B9               // (prop, const u32 *in)
#define UX2SYS_GET 0x100E082D               // (prop, out): by value, or a pointer as its first u32
static void prop_set(uint32_t id, uint32_t v) { ((int (*)(uint32_t, const uint32_t *))UX2SYS_SET)(id, &v); }
static uint32_t prop_u32(uint32_t id);
// the stock's raise to wake: ux2sys 0x77 (setter 0x100E1838: user block +0x35, the "handup" algorithm on or off)
int board_raise_wake(int set)
{
    if (set >= 0) prop_set(0x77, set ? 1 : 0);
    return prop_u32(0x77) ? 1 : 0;
}
// the stock's always-on display: ux2sys 0x6D is its mode (0 off; 1 between 0x6F and 0x70, all day when they are the
// same), 0x6E what the stub reads at suspend (no setter)
int board_aod(int set)
{
    if (set == 0) prop_set(0x6D, 0);
    else if (set > 0 && !prop_u32(0x6D)) { prop_set(0x6F, 0); prop_set(0x70, 0); prop_set(0x6D, 1); }
    return prop_u32(0x6D) ? 1 : 0;
}
bool board_charge_screen(void) { return true; }
// the charger going on or off: the frame loop looks, also with the screen off
static bool charger_poll(void)
{
    static uint32_t at;
    static int was = -1;
    if (wp2_millis() - at < NOTE_POLL_MS) return false;
    at = wp2_millis();
    bool charger = false, chg = false;
    if (wp2_battery(&charger, &chg) < 0) return false;
    bool changed = was >= 0 && charger != was;
    was = charger;
    return changed;
}
// the stock's do-not-disturb all day: ux2sys 0x1C (setter 0x100E13FC: user block 0 + 0xEC; on, it turns raise to
// wake's algorithm off; off, it applies raise to wake's setting again), read where it is kept
int board_dnd(int set)
{
    if (set >= 0) prop_set(0x1C, set ? 1 : 0);
    uint32_t now = 0;
    if (set == -2) ((int (*)(uint32_t *))0x100E16A1)(&now);   // ux2sys 9: on now (all day or its hours)
    return now || *(volatile const uint32_t *)(0x380077F8 + 0xEC) ? 1 : 0;
}
static void prop_get(uint32_t id, void *out) { ((uint32_t (*)(uint32_t, void *))UX2SYS_GET)(id, out); }
static uint32_t prop_u32(uint32_t id) { uint32_t v[2] = { 0, 0 }; prop_get(id, v); return v[0]; }
static uint8_t peek8(uint32_t a) { return *(volatile const uint8_t *)a; }
static void peek(uint32_t a, void *out, size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t *)out)[i] = peek8(a + (uint32_t)i); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
// console `rtw [on|off]`: raise to wake's state as the stock holds it. User block 0 (0x380077F8): +0x35 the setting,
// +0x34 what 0x100C7550 last applied (algorithm 9 on/off), +0x1C a flag that forces it off; i8 0x38048D16 + 9 the
// algorithm's request count (docs/recon.md "Heart rate": per-id counts); PAUSE/RESUME as figOS saw them
void rtw_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && (!strcmp(a, "on") || !strcmp(a, "off"))) board_raise_wake(!strcmp(a, "on"));
    printf("@RTW prop77=%lu set35=%u applied34=%u force1c=%u algo9=%d ambient=%d paused=%d pauses=%lu resumes=%lu last_resume=%lums ago\n",
           (unsigned long)prop_u32(0x77), peek8(0x380077F8 + 0x35), peek8(0x380077F8 + 0x34), peek8(0x380077F8 + 0x1C),
           (int)(int8_t)peek8(0x38048D16 + 9), wp2_ambient(), in.paused, (unsigned long)rtw_pauses,
           (unsigned long)rtw_resumes, (unsigned long)(rtw_resumes ? wp2_millis() - rtw_resumed_at : 0));
    // do-not-disturb, which forces it off (setter 0x100E1838, the window check 0x100E0FF0): all day at +0xEC, the
    // timer at +0xF0, its window +0xF4:+0xF8 to +0xFC:+0x100 (u32 hours, minutes); ux2sys 9 the stock's "DND now"
    extern uint32_t wp2_keys(uint32_t *out, uint32_t n);
    uint32_t k[8]; uint32_t nk = wp2_keys(k, 8);
    printf("@RTW keys (newest first):");
    for (uint32_t i = 0; i < nk; i++) printf(" %08lx", (unsigned long)k[i]);
    printf("\n");
    uint8_t b[0x18]; peek(0x380077F8 + 0xEC, b, sizeof b);
    uint32_t dnd = 0; ((int (*)(uint32_t *))0x100E16A1)(&dnd);
    printf("@RTW dnd_now=%lu all_day=%lu timer=%lu window=%02lu:%02lu-%02lu:%02lu\n", (unsigned long)dnd,
           (unsigned long)le32(b), (unsigned long)le32(b + 4), (unsigned long)le32(b + 8), (unsigned long)le32(b + 12),
           (unsigned long)le32(b + 16), (unsigned long)le32(b + 20));
}

// Motion: the STK8321's batches the stock takes five times a second from boot (it counts steps with them), read where
// its driver leaves them; figOS starts and stops nothing. The newest sample, as the stock converts it: 12 bits
// left-aligned, 4096 a g; the axes Android's (the SDK's motion-probe rolls right on a Watch 3 Pro; not yet checked on a
// Pro 2: Level's bubble, AGENTS.md "Sensors"). No gyroscope on this model.
#define MOTION_DESC 0x380110E8              // u32 header 0x00280100, u16 sample size, u16 count, u32 samples, u32, u32 ms
bool board_imu_present(void) { return true; }
void board_imu_power(bool on) { (void)on; }
bool board_imu_read(float a[3], float g[3])
{
    for (int tries = 0; tries < 3; tries++) {   // the driver fills the other half meanwhile: a descriptor that moved is read again
        uint8_t d[20], d2[20], s[6];
        peek(MOTION_DESC, d, sizeof d);
        uint32_t ptr = le32(d + 8), size = d[4] | d[5] << 8, count = d[6] | d[7] << 8;
        if (le32(d) != 0x00280100 || size != 6 || count < 1 || count > 5 || ptr < 0x2FF00000 || ptr >= 0x38800000) return false;
        peek(ptr + (count - 1) * 6, s, sizeof s);
        peek(MOTION_DESC, d2, sizeof d2);
        if (memcmp(d, d2, sizeof d)) continue;
        float r[3];
        for (int i = 0; i < 3; i++) r[i] = (float)((int16_t)(s[2 * i] | s[2 * i + 1] << 8) & ~0xF) / 4096.0f;   // g
        const float screen[3] = { r[1], r[0], -r[2] };
        extern void fig__imu_chip_from_screen(const float screen[3], float chip[3]);
        fig__imu_chip_from_screen(screen, a);            // imu.c maps it back to the screen's axes
        g[0] = g[1] = g[2] = 0;
        return true;
    }
    return false;
}
bool board_accel(float *ax, float *ay, float *az)
{
    float a[3], g[3];
    if (!board_imu_read(a, g)) { *ax = *ay = 0; *az = 1; return false; }
    *ax = a[0]; *ay = a[1]; *az = a[2];
    return true;
}

// Heart rate: ux2sys 2 (change_hr_mode) as the stock heart view sets it. The stock counts starts and stops, so one of
// each per hold; a measurement the stock already runs (its heart view, a workout: the owner byte) is only read.
#define PROP_HR_MODE 0x02
#define HR_WEAR 0x3804B30C                  // u8: on the wrist
#define HR_OWNER 0x3804B30F                 // u8: 0 none, 1 the heart view or an app, 2 a workout
#define HR_BPM 0x3804B310                   // u8: the latest bpm, 0 none
static bool hrHeld;
void board_hr_power(bool on)
{
    if (on && !hrHeld && !peek8(HR_OWNER)) { *(volatile uint8_t *)HR_BPM = 0; prop_set(PROP_HR_MODE, 1); hrHeld = true; }
    else if (!on && hrHeld) { prop_set(PROP_HR_MODE, 0); hrHeld = false; }
}
int board_hr_read(bool *worn) { *worn = peek8(HR_WEAR) != 0; return *worn ? peek8(HR_BPM) : 0; }

// GPS: ux2sys 0x63 = 1, the workouts' mode; the stock keeps no count (last writer wins), so one it runs is only read.
// The NMEA parser's block: f64 lat +0x38, lon +0x40, f32 altitude +0x48, u32 fix quality +0x4C, satellites +0x50,
// cleared and refilled at each GGA: read until two copies agree. Never logged.
#define PROP_GPS_MODE 0x63
#define GPS_STATE 0x380443F4                // u8 [1]: the mode in force (0 off)
#define GPS_INFO 0x38016C40
static bool gpsHeld;
void board_gps_power(bool on)
{
    if (on && !gpsHeld && !peek8(GPS_STATE + 1)) { prop_set(PROP_GPS_MODE, 1); gpsHeld = true; }
    else if (!on && gpsHeld) { prop_set(PROP_GPS_MODE, 0); gpsHeld = false; }
}
bool board_gps_read(fig_gps_t *out)
{
    uint8_t a[0x58], b[0x58];
    peek(GPS_INFO, a, sizeof a);
    for (int i = 0; i < 3; i++) { peek(GPS_INFO, b, sizeof b); if (!memcmp(a, b, sizeof a)) break; memcpy(a, b, sizeof a); }
    double lat, lon;
    float alt;
    memcpy(&lat, a + 0x38, 8); memcpy(&lon, a + 0x40, 8); memcpy(&alt, a + 0x48, 4);
    uint32_t fix = le32(a + 0x4C), sats = le32(a + 0x50);
    *out = (fig_gps_t){ .fix = fix != 0 && lat == lat && lon == lon, .lat = lat, .lon = lon, .alt_m = alt == alt ? alt : 0,
                        .sats = sats > 99 ? 99 : (int)sats };
    return true;
}

// The day's records, as the stock's own views and DataPulse's panels read them (wp2-core wfproc.rs): ux2sys 0x15 the
// day's totals (steps +0, exercise minutes +0x198, kcal +0x1A4, metres +0x1A8, u8 stand hours +0x1B0; each hour from
// +0x18, 16 B: steps, kcal, metres, u8 minutes, u8 stand: the steps view 0x10082E80, the calories view 0x1008186A, the
// exercise view 0x10083434, the stand view 0x100827E4, the hour's sums 0x100E69F8) and 0x33 the goals (steps +0, kcal
// +8, minutes +0xC, u8 stand +0x18: the rings 0x10081AA4; the goal check 0x100C9BD4 compares each with its total), by
// value; by pointer 0x0D heart rate (4 B an hour from +0x120: two half hours, max then min; the day's max +0x180, min
// +0x181), 0x17 SpO2 and 0x80 stress (2 B an hour, max then min, from +0x30 and +0x31), 0x16 sleep (valid +0x5E, start and end +0x64, +0x68, stages {u8 kind, u32 s}
// 8 B each from +0x6C, count +0x1FC). Hour h is h:00 local.
static const uint8_t *history(uint32_t id) { uint32_t p = prop_u32(id); return p >= 0x30000000 && p < 0x38800000 ? (const uint8_t *)p : NULL; }
static uint8_t lo_of(uint8_t a, uint8_t b) { return !a ? b : !b ? a : a < b ? a : b; }
bool board_health(fig_health_day_t *day, fig_sleep_t *sleep)
{
    if (day) {
        static uint32_t buf[0x1F4 / 4];   // (figOS's thread only)
        memset(day, 0, sizeof *day);
        prop_get(0x33, buf); day->steps_goal = (int)buf[0]; day->kcal_goal = (int)buf[2];
        day->active_goal = (int)buf[3]; day->stand_goal = (int)(buf[6] & 0xFF);
        prop_get(0x15, buf); day->kcal = (int)buf[0x1A4 / 4];
        day->steps = (int)buf[0]; day->dist_m = (int)buf[0x1A8 / 4];
        day->active_min = (int)buf[0x198 / 4]; day->stand = (int)(buf[0x1B0 / 4] & 0xFF);
        for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
            const uint32_t *v = buf + 6 + 4 * i;
            day->steps_h[i] = (uint16_t)(v[0] < 0xFFFF ? v[0] : 0xFFFF); day->kcal_h[i] = (uint16_t)(v[1] < 0xFFFF ? v[1] : 0xFFFF);
            day->active_h[i] = (uint8_t)v[3]; day->stand_h[i] = (uint8_t)(v[3] >> 8);
        }
        const uint8_t *h = history(0x0D);
        if (h) {
            day->hr_max = h[0x180]; day->hr_min = h[0x181];
            day->hr_last = h[0x183];      // the latest: the heart view's callback writes it (0x100E3372) and the 5-minute background one (0x100E63C8)
            for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
                const uint8_t *v = h + 0x120 + 4 * i;
                day->hr_hi[i] = v[0] > v[2] ? v[0] : v[2];
                day->hr_lo[i] = lo_of(v[1], v[3]);
            }
        }
        if ((h = history(0x17))) {
            int n = h[0x6C] | h[0x6D] << 8;            // half hours so far: the newest is the latest reading
            day->spo2_last = n >= 1 && n <= 48 ? h[n - 1] : 0;
            for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
                day->spo2_hi[i] = h[0x30 + 2 * i]; day->spo2_lo[i] = lo_of(h[0x31 + 2 * i], h[0x30 + 2 * i]);
                for (int k = 2 * i; k < 2 * i + 2; k++) {     // the half hours' latest: all a background test writes (0x100E70F8)
                    if (h[k] > day->spo2_hi[i]) day->spo2_hi[i] = h[k];
                    day->spo2_lo[i] = lo_of(day->spo2_lo[i], h[k]);
                }
            }
        }
        if ((h = history(0x80))) {
            uint32_t last = le32(h + 0x68);            // (the stock's own screen reads it, 0x101B30EA)
            day->stress_last = last <= 99 ? (int)last : 0;
            for (int i = 0; i < FIG_HEALTH_HOURS; i++) { day->stress_hi[i] = h[0x31 + 2 * i]; day->stress_lo[i] = lo_of(h[0x32 + 2 * i], h[0x31 + 2 * i]); }
        }
    }
    if (sleep) {
        memset(sleep, 0, sizeof *sleep);
        const uint8_t *d = history(0x16);
        int n = d ? (d[0x1FC] | d[0x1FD] << 8) : 0;
        if (d && d[0x5E] && n > 0 && n <= FIG_SLEEP_STAGES && le32(d + 0x68) > le32(d + 0x64)) {
            sleep->valid = true; sleep->start = le32(d + 0x64); sleep->end = le32(d + 0x68); sleep->n = n;
            for (int i = 0; i < n; i++) { sleep->stage[i].kind = d[0x6C + 8 * i]; sleep->stage[i].seconds = le32(d + 0x70 + 8 * i); }
        }
    }
    return true;
}

// A measurement, as the stock's own screens run it. Oxygen: ux2sys 4 = 1 clears the last value and starts algorithm 100,
// 0 stops it (0x100E2558); the value comes to the record's +0x68. Stress: 0x81 = 1 (once), 0x7F = 1 (0x100ADBE4), both 0
// after; u32 0x3801D32C turns 1 with a result, u8 0x2FFB481C is the test running: it ends on every outcome (0x100EDC8C).
#define PROP_SPO2 0x04
#define PROP_STRESS 0x7F
#define PROP_STRESS_ONCE 0x81
#define STRESS_OK 0x3801D32C
#define STRESS_RUN 0x2FFB481C
void board_measure(fig_measure_t what, bool on)
{
    if (what == FIG_MEASURE_SPO2) { prop_set(PROP_SPO2, on); return; }
    if (on) { *(volatile uint32_t *)STRESS_OK = 0; prop_set(PROP_STRESS_ONCE, 1); prop_set(PROP_STRESS, 1); }
    else { prop_set(PROP_STRESS, 0); prop_set(PROP_STRESS_ONCE, 0); }
}
int board_measure_read(fig_measure_t what)
{
    const uint8_t *h = history(what == FIG_MEASURE_SPO2 ? 0x17 : 0x80);
    if (!h) return -1;
    int v = (int)le32(h + 0x68);
    if (what == FIG_MEASURE_SPO2 ? v > 0 && v <= 100 : *(volatile uint32_t *)STRESS_OK == 1 && v > 0 && v <= 99) return v;
    if (!peek8(HR_WEAR)) return -2;
    return what == FIG_MEASURE_STRESS && !peek8(STRESS_RUN) ? -1 : 0;
}

// The phone's music: ux2sys 0x31 linked, 0x4C media available, 0x4D playing, 0x4F title [0..0x40] and artist
// [0x41..0x81]; 0x4E a command (1 play, 2 pause, 3 previous, 4 next, 5 and 6 the phone's volume), sent only when
// linked with media, as the stock's music view does.
bool board_media(fig_media_t *out)
{
    if (!wp2_phone_link() || !prop_u32(0x4C)) return false;
    static char info[0x82];               // (figOS's thread only)
    memset(info, 0, sizeof info);
    prop_get(0x4F, info);
    info[0x40] = info[0x81] = 0;
    *out = (fig_media_t){ .available = true, .playing = prop_u32(0x4D) != 0 };
    snprintf(out->title, sizeof out->title, "%s", info);
    snprintf(out->artist, sizeof out->artist, "%s", info + 0x41);
    utf8_cut(out->title, sizeof out->title);
    utf8_cut(out->artist, sizeof out->artist);
    return true;
}
bool board_media_cmd(fig_media_cmd_t cmd)
{
    if (!wp2_phone_link() || !prop_u32(0x4C)) return false;
    prop_set(0x4E, (uint32_t)cmd);        // (fig_media_cmd_t's values are the stock's)
    return true;
}

// The phone's forecast: ux2sys 0x14, a 0x1B0 B copy. Per day d (0 today) at 0x14·d: the code +0x0C, now +0x10 and two
// more temperatures +0x14, +0x18 (i32 °C; which is the high isn't known: the larger is); 24 hours from +0x98 of
// {i32 °C, u8 code} (0xFF: none), the first one the hour after reception (+2); the city +0x158 (32 B, empty: none);
// sunrise and sunset +0x178, +0x17C (UTC). Zeroed at midnight until the phone sends again.
bool board_weather(fig_weather_t *out)
{
    static uint8_t d[0x1B0];              // (figOS's thread only)
    prop_get(0x14, d);
    if (!d[0x158]) return false;
    memset(out, 0, sizeof *out);
    memcpy(out->city, d + 0x158, 32);
    out->city[32] = 0;
    utf8_cut(out->city, sizeof out->city);
    out->temp_c = (int32_t)le32(d + 0x10);
    out->code = d[0x0C] <= 0x1A ? d[0x0C] : 0;
    out->first_hour = (d[2] + 1) % 24;
    for (int i = 0; i < FIG_WEATHER_HOURS; i++) {
        int32_t t = (int32_t)le32(d + 0x98 + 8 * i);
        out->hour[i].temp_c = t == 0xFF ? FIG_WEATHER_NONE : t;
        out->hour[i].code = d[0x9C + 8 * i] <= 0x1A ? d[0x9C + 8 * i] : 0;
    }
    for (int k = 0; k < FIG_WEATHER_DAYS; k++) {
        const uint8_t *r = d + 0x14 * k;
        int32_t a = (int32_t)le32(r + 0x14), b = (int32_t)le32(r + 0x18);
        bool none = !r[0x0C];
        out->day[k].lo_c = none ? FIG_WEATHER_NONE : a < b ? a : b;
        out->day[k].hi_c = none ? FIG_WEATHER_NONE : a < b ? b : a;
        out->day[k].code = r[0x0C] <= 0x1A ? r[0x0C] : 0;
    }
    out->sunrise = le32(d + 0x178);
    out->sunset = le32(d + 0x17C);
    return true;
}

// The motor: duty at the stock PWM (~31 Hz); wp2_input_poll turns it off at vib_until, figOS paused or not
void board_vibrate(float strength, int ms)
{
    extern uint32_t vib_until;
    wp2_vibrate((uint16_t)(strength * 1000));
    vib_until = wp2_millis() + (uint32_t)ms;
    if (!vib_until) vib_until = 1;
}

// ----- the panel: view 16's surface. figOS's RGB888 frame goes to the panel as is (the LCDC converts it), so there is
// no RGB565 path, no band and no copy here. -----
static struct host_panel { int dummy; } the_panel;
static struct host_panel_io { int dummy; } the_io;

esp_lcd_panel_handle_t board_lcd(void) { return &the_panel; }
esp_lcd_panel_io_handle_t board_lcd_io(void) { return &the_io; }
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int cmd, const void *param, size_t size)
{
    (void)io; (void)cmd; (void)param; (void)size;
    return ESP_OK;
}

// returns once the frame may be written again; paused, it is dropped (the resume repaints)
bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1)
{
    extern uint32_t wp2_frames;
    wp2_frames++;
    hold_clock();
    int rc;
    while ((rc = wp2_present_rgb(f, x0, y0, x1 - 1, y1 - 1)) == 1) vTaskDelay(1);
    while (rc == 0 && wp2_rgb_busy()) vTaskDelay(1);
    return true;
}

// a transition: the composer moves the two pictures at each vsync (firmware/motion.rs, stub/src/fx.rs)
bool board_moves(void) { return true; }
void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed)
{
    hold_clock();
    wp2_move(top, under, how, (int32_t)(out * 65536), (int32_t)(speed * 65536));
}

// frames one after another (the same hooks). The waits end by themselves when a popup takes the glass; 300 ms: the panel off
bool board_live_frame(const uint8_t *f)
{
    extern uint32_t wp2_frames;
    uint32_t t = wp2_millis();
    hold_clock();
    while (wp2_live_due() && wp2_millis() - t < 300) vTaskDelay(1);
    if (!wp2_live_frame(f)) return false;
    wp2_frames++;
    while (wp2_live_read() && wp2_millis() - t < 300) vTaskDelay(1);
    return true;
}

// a moving list's row, its picture scaled by the Display Engine as the stock's own (firmware/shell/src/de.rs)
bool board_picture(uint8_t *px, int pitch, int w, int h, const uint8_t *src, int sw, int sh, int alpha)
{
    return !wp2_de_picture(px, (uint32_t)pitch, (uint32_t)w, (uint32_t)h, src, (uint32_t)sw, (uint32_t)sh, (uint32_t)alpha);
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0, int x1, int y1, const void *data)
{
    (void)p; (void)x0; (void)y0; (void)x1; (void)y1; (void)data;
    return ESP_OK;
}

void board_lcd_sync(void) {}

// ----- power: the stock owns sleep and the panel; figOS's frame loop just waits -----
void pm_init(void) {}
bool pm_enabled(void) { return true; }   // os.c sleep_locked: waits for the next due time or an input event
void pm_screen(bool on) { (void)on; }
void pm_busy(pm_busy_t what, bool on) { (void)what; (void)on; }
bool pm_awake(void) { return true; }
// blocks on the bridge's events up to ms (-1: none due; a second at most, then the loop looks again)
bool pm_wait(int ms) { wp2_input_poll(in.qn ? 1 : ms < 0 || ms > 1000 ? 1000 : ms < 1 ? 1 : ms); return false; }
void pm_kick(void) {}
int64_t pm_woken_at(void) { return 0; }
void pm_sleep_stats(int64_t *us, uint32_t *n) { if (us) *us = 0; if (n) *n = 0; }
void pm_log(char what, float a, float b) { (void)what; (void)a; (void)b; }
int64_t pm_log_due(void) { return INT64_MAX; }

// ----- audio: the speaker and the mic through the shell (firmware/shell/src/audio.rs). Nothing here blocks: what
// plays waits in OUT and audio_pump, on figOS's thread in wp2_input_poll, hands it on as the shell's ring takes it;
// what's recorded is taken from the shell's ring the same way. -----
#define OUT_MAX (AUDIO_RATE * 2)                // 2 s of sound or speech waiting (PSRAM)
#define REC_MAX (AUDIO_RATE * 30)               // as the reference board: 30 s; 15 with less memory
static size_t recMax = REC_MAX;
#define OUT_IDLE_MS 1500                         // the track closed this long after the last sound
// ponytail: a clip lives this long after its stop (fig_mic_stop's callers here read it at once); kept till the restart
// it held 480 KB of figOS's heap, and with five apps in there an install had no 28 KB left (2026-12-22)
#define REC_KEEP_MS 10000
static int16_t *out, *rec;
static size_t outN, outAt, recN;
static uint32_t outLast, recAt, recRaw, recEnd;
static bool trackOpen, speechOn, recOn, micPending;
static int recStereo = -1;                       // the recorder's channels, found by its rate: −1 not yet
static float liveLevel = -1;

static float level(const int16_t *s, size_t n)  // (core/audio.c's: speech's −45…−10 dBFS as 0…1)
{
    float sum = 0;
    for (size_t i = 0; i < n; i++) sum += (float)s[i] * s[i];
    float v = (20 * log10f(sqrtf(sum / (n ? n : 1)) / 32768.0f + 1e-6f) + 45) / 35;
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

static bool out_room(size_t n)                   // OUT taken back when played out; false: no room
{
    if (!out && !(out = heap_caps_malloc(OUT_MAX * sizeof *out, MALLOC_CAP_SPIRAM))) return false;
    if (outAt == outN) outAt = outN = 0;
    return outN + n <= OUT_MAX;
}

// core/audio.c's sounds: each note a sine with an 8 ms attack and an exponential decay, 30 ms between notes
static const struct { float f, d; } NOTES[FIG_SFX_COUNT][3] = {
    [FIG_SFX_CLICK] = { { 1400, 0.025f } }, [FIG_SFX_START] = { { 660, 0.05f }, { 990, 0.07f } },
    [FIG_SFX_SUCCESS] = { { 740, 0.06f }, { 1110, 0.10f } }, [FIG_SFX_FAILURE] = { { 300, 0.09f }, { 220, 0.12f } },
    [FIG_SFX_ARMED] = { { 1800, 0.02f } }, [FIG_SFX_NOTIFY] = { { 880, 0.07f }, { 880, 0.07f } },
    [FIG_SFX_ALARM] = { { 1046, 0.08f }, { 1319, 0.08f }, { 1568, 0.16f } },
};
// The volume is figOS's own, in the samples: the stock's track volume (AUDIO_TRACK_SET_VOLUME) left the sound as loud
// at every setting on the watch, so the track runs at full and each sample is scaled, on a square law (10 % ≈ -40 dB)
static float outGain = 0.49f;                   // (70 %, the default)
void audio_volume(int pct)
{
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    outGain = (pct / 100.0f) * (pct / 100.0f);
    wp2_audio_volume(pct ? 100 : 0);
}
void wp2_sfx_sound(int kind, float gain)        // (stubs.c fig_sfx: the motor too)
{
    if (recOn || speechOn || (unsigned)kind >= FIG_SFX_COUNT || !out_room(0)) return;
    outAt = outN = 0;                            // a new sound cuts what's left of the last
    const float peak = 0.12f * 32767 * gain * outGain, k = logf(0.0001f / 0.12f);
    for (int n = 0; n < 3 && NOTES[kind][n].f > 0; n++) {
        float f = NOTES[kind][n].f, d = NOTES[kind][n].d;
        int len = (int)(d * AUDIO_RATE), total = (int)((d + 0.03f) * AUDIO_RATE);
        if (!out_room(total)) break;
        for (int j = 0; j < total; j++) {
            float t = (float)j / AUDIO_RATE;
            float env = t < 0.008f ? expf(k * (1 - t / 0.008f)) : expf(k * (t - 0.008f) / (d - 0.008f));
            out[outN++] = j < len ? (int16_t)(sinf(2 * FIG_PI * f * t) * peak * env) : 0;
        }
    }
}

static void rec_take(void)
{
    if (recN >= recMax) return;
    int k = wp2_mic_read(rec + recN, (recMax - recN) * 2);
    if (k < 0) { ESP_LOGW("audio", "the mic could not start"); recOn = false; liveLevel = -1; return; }
    size_t n = (size_t)k / 2;
    recRaw += (uint32_t)k;
    if (recStereo < 0 && wp2_millis() - recAt >= 1000) {
        // ponytail: mono is 32000 B/s, two channels 64000; the factory test keeps channel 0, so do we
        recStereo = recRaw * 1000u / (wp2_millis() - recAt) > 48000;
        if (recStereo) { recN /= 2; for (size_t i = 0; i < recN; i++) rec[i] = rec[2 * i]; }
    }
    if (recStereo == 1) { n /= 2; for (size_t i = 0; i < n; i++) rec[recN + i] = rec[recN + 2 * i]; }
    if (n) liveLevel = level(rec + recN, n);
    recN += n;
}

static void audio_pump(void)
{
    uint32_t now = wp2_millis();
    if (rec && !recOn && now - recEnd > REC_KEEP_MS) { heap_caps_free(rec); rec = NULL; recN = 0; }
    if (micPending && outAt == outN && !wp2_audio_queued()) { micPending = false; wp2_mic(true); recAt = now; }
    if (recOn && !micPending) rec_take();
    if (outAt < outN) {
        int k = wp2_audio_write(out + outAt, (outN - outAt) * 2);
        if (k < 0) { ESP_LOGW("audio", "the speaker could not start"); outAt = outN; wp2_audio_close(); return; }
        if (speechOn && k) liveLevel = level(out + outAt, k / 2);
        outAt += k / 2;
        trackOpen = true;
        outLast = now;
    } else if (trackOpen && !speechOn && !wp2_audio_queued() && now - outLast > OUT_IDLE_MS) {
        trackOpen = false;
        wp2_audio_close();
        heap_caps_free(out);                     // (64 KB, made again at the next sound)
        out = NULL; outAt = outN = 0;
    }
}
static bool audio_busy(void) { return outAt < outN || recOn || (trackOpen && wp2_audio_queued()); }

void audio_init(void) {}
void audio_rec_start(bool chime)
{
    if (recOn) return;
    // (from the stock's heap first: figOS's own is the apps')
    if (!rec && !(rec = wp2_res_alloc((recMax = REC_MAX) * sizeof *rec)) &&
        !(rec = wp2_res_alloc((recMax = REC_MAX / 2) * sizeof *rec)) &&
        !(rec = heap_caps_malloc(recMax * sizeof *rec, MALLOC_CAP_SPIRAM))) {
        ESP_LOGW("audio", "no memory for a recording");
        return;
    }
    speechOn = false;
    if (chime) wp2_sfx_sound(FIG_SFX_START, 1);
    recN = recRaw = 0; recStereo = -1; recOn = true;
    micPending = true;                           // the mic opens once what plays has played (the start sound)
    recAt = wp2_millis();
}
const int16_t *audio_rec_stop(size_t *n)
{
    if (recOn && !micPending) {
        rec_take();
        uint32_t ms = wp2_millis() - recAt;
        if (recStereo < 0 && ms >= 200 && recRaw * 1000u / ms > 48000) {
            recN /= 2;
            for (size_t i = 0; i < recN; i++) rec[i] = rec[2 * i];
        }
    }
    if (recOn) { wp2_mic(false); recEnd = wp2_millis(); }
    recOn = micPending = false;
    liveLevel = -1;
    *n = recN;
    return rec;
}
const int16_t *audio_rec_peek(size_t *n)
{
    if (rec && !recOn) recEnd = wp2_millis();        // still read: kept REC_KEEP_MS from here
    // (whether it's one channel or two is known after a second: until then the samples may still be halved)
    *n = !rec || (recOn && recStereo < 0) ? 0 : recN;
    return rec;
}
bool audio_recording(void) { return recOn; }
void audio_play(const int16_t *s, size_t n)
{
    if (recOn) return;
    if (!speechOn) outAt = outN = 0;             // speech cuts a sound
    speechOn = true;
    if (!out_room(0)) return;
    if (n > OUT_MAX - outN) n = OUT_MAX - outN;  // ponytail: past 2 s waiting the rest is dropped; a stream that
    for (size_t i = 0; i < n; i++) out[outN + i] = (int16_t)(s[i] * outGain);   // long would need audio_play to wait
    outN += n;                                                                // on audio_pump
}
void audio_play_end(void) { speechOn = false; liveLevel = -1; }
float audio_level(void) { return liveLevel; }
bool audio_speaking(void) { return speechOn || outAt < outN; }
void audio_tone(void)                            // the speaker check: 660 then 880 Hz, 250 ms each
{
    static bool booted;                          // not at start (os.c calls it once there): a watch chiming at every
    if (!booted) { booted = true; return; }      // boot sounds like a notification; the console's `tone` still plays
    if (recOn || !out_room(0)) return;
    outAt = outN = 0;
    for (int k = 0; k < 2 && out_room(AUDIO_RATE / 4); k++)
        for (int i = 0; i < AUDIO_RATE / 4; i++) {
            float t = (float)i / AUDIO_RATE, env = fminf(1, t * 50) * fminf(1, (0.25f - t) * 20);
            out[outN++] = (int16_t)(sinf(2 * FIG_PI * (k ? 880 : 660) * t) * 9000 * env);
        }
}

// ----- settings: in memory, kept in figOS's stored blob (wp2_save, 4 KB: "key\0value\0" pairs) -----
#define NKV 128                     // the system's and up to 48 apps'
#define KV_BYTES 4096               // the blob, at most (wp2-core chan.rs STORE_MAX)
static struct { char k[32], v[64]; } kv[NKV];
static void kv_load(void)
{
    static bool loaded;
    if (loaded) return;
    loaded = true;
    static char b[KV_BYTES];
    int n = wp2_load(b, sizeof b);
    for (int o = 0, i = 0; o < n && i < NKV; i++) {
        const char *k = b + o, *v = memchr(k, 0, n - o);
        if (!v || ++v >= b + n) break;
        const char *e = memchr(v, 0, b + n - v);
        if (!e) break;
        snprintf(kv[i].k, sizeof kv[i].k, "%s", k);
        snprintf(kv[i].v, sizeof kv[i].v, "%s", v);
        o = (int)(e + 1 - b);
    }
}
static int kv_bytes(void)
{
    int o = 0;
    for (int i = 0; i < NKV; i++) if (kv[i].k[0]) o += (int)(strlen(kv[i].k) + strlen(kv[i].v)) + 2;
    return o;
}
static void kv_save(void)
{
    static char b[KV_BYTES];
    int o = 0;
    for (int i = 0; i < NKV; i++) {
        if (!kv[i].k[0]) continue;
        int kl = (int)strlen(kv[i].k) + 1, vl = (int)strlen(kv[i].v) + 1;
        if (o + kl + vl > (int)sizeof b) break;
        memcpy(b + o, kv[i].k, kl); memcpy(b + o + kl, kv[i].v, vl);
        o += kl + vl;
    }
    int rc = wp2_save(b, o);
    if (rc < 0) ESP_LOGW("settings", "save: %d", rc);
}
bool settings_init(void) { kv_load(); return true; }
const char *settings_failure(void) { return ""; }
void settings_namespace(const char *ns) { (void)ns; }
void settings_close(void) {}
bool settings_get(const char *key, char *out, size_t n)
{
    kv_load();
    for (int i = 0; i < NKV; i++)
        if (kv[i].k[0] && !strcmp(kv[i].k, key)) { snprintf(out, n, "%s", kv[i].v); return out[0] != 0; }
    if (n) out[0] = 0;
    return false;
}
bool settings_set(const char *key, const char *value)
{
    kv_load();
    int f = -1;
    for (int i = 0; i < NKV; i++) {
        if (kv[i].k[0] && !strcmp(kv[i].k, key)) { f = i; break; }
        if (!kv[i].k[0] && f < 0) f = i;
    }
    if (f < 0) return false;
    if (kv[f].k[0] && !strcmp(kv[f].v, value ? value : "")) return true;   // unchanged: no NAND write
    char was[2][64];                          // the entry before, put back when the blob has no room for the new one
    memcpy(was[0], kv[f].k, sizeof kv[f].k); memcpy(was[1], kv[f].v, sizeof kv[f].v);
    snprintf(kv[f].k, sizeof kv[f].k, "%s", key);
    snprintf(kv[f].v, sizeof kv[f].v, "%s", value ? value : "");
    if (kv_bytes() > KV_BYTES) {
        memcpy(kv[f].k, was[0], sizeof kv[f].k); memcpy(kv[f].v, was[1], sizeof kv[f].v);
        ESP_LOGW("settings", "%s: no room", key);
        return false;
    }
    kv_save();
    return true;
}
bool settings_get_in(const char *ns, const char *key, char *out, size_t n)
{
    char k[32];
    snprintf(k, sizeof k, "%s/%s", ns, key);
    return settings_get(k, out, n);
}
bool settings_set_in(const char *ns, const char *key, const char *value)
{
    char k[32];
    snprintf(k, sizeof k, "%s/%s", ns, key);
    return settings_set(k, value);
}
bool settings_erase_apps(void)
{
    kv_load();
    for (int i = 0; i < NKV; i++) if (!strncmp(kv[i].k, "a.", 2)) kv[i].k[0] = kv[i].v[0] = 0;
    kv_save();
    return true;
}
int settings_keys(void (*each)(const char *key, void *ctx), void *ctx)
{
    int n = 0;
    for (int i = 0; i < NKV; i++) if (kv[i].k[0] && kv[i].v[0]) { if (each) each(kv[i].k, ctx); n++; }
    return n;
}
bool settings_erase_namespace(const char *ns)
{
    size_t l = strlen(ns);
    kv_load();
    for (int i = 0; i < NKV; i++) if (!strncmp(kv[i].k, ns, l) && kv[i].k[l] == '/') kv[i].k[0] = kv[i].v[0] = 0;
    kv_save();
    return true;
}
int settings_count_namespace(const char *ns)
{
    size_t l = strlen(ns);
    int n = 0;
    for (int i = 0; i < NKV; i++) n += kv[i].k[0] && kv[i].v[0] && !strncmp(kv[i].k, ns, l) && kv[i].k[l] == '/';
    return n;
}
// the secret store (secret.h; on the watch only permission answers, perm.c): in the apps' store under an owner no
// installed app can be, out of reach of the settings and the console's `set`. Reset app data clears it with the installed apps
#define SECRETS "figos.secret"
#define SECRETS_QUOTA (16 * 1024)
int secret_get(const char *key, void *buf, size_t cap)
{
    int n = fstore_get(fig__store(), SECRETS, key, buf, (int)cap);
    return n >= 0 && n <= (int)cap ? n : -1;
}
bool secret_set(const char *key, const void *buf, size_t n)
{
    fstore_op_t op = { FSTORE_PUT, key, buf, (uint32_t)n };
    return fstore_commit(fig__store(), SECRETS, SECRETS_QUOTA, &op, 1) == FIG_OK;
}
bool secret_erase(const char *key)
{
    fstore_op_t op = { FSTORE_DEL, key, NULL, 0 };
    return fstore_get(fig__store(), SECRETS, key, NULL, 0) == FIG_ERR_NOT_FOUND
        || fstore_commit(fig__store(), SECRETS, SECRETS_QUOTA, &op, 1) == FIG_OK;
}

// ----- the console (figOS's USB serial commands): over BLE instead (link_poll, above) -----
volatile bool console_want_shot, console_poked, console_want_tone;
volatile int console_want_rows[2];
void console_start(void) {}
void console_secret(const char *key) { (void)key; }
int console_secret_count(void) { return 0; }
const char *console_secret_at(int i) { (void)i; return NULL; }

// ----- the wall clock: the stock's (the phone sets it); before that, figOS's own fallback date plus the uptime.
// Set by hand (Settings > Date and time) or by FMC Companion (phone_time), it is kept as a difference to that clock,
// which runs through deep sleep. Nothing X's time sync (the link flag comes up with it) sets the stock's clock right: a
// difference that came from the Companion goes then; one set by hand stays till a restart. -----
static bool wall_linked;
static int64_t wall_add;
static int64_t wall_clock(void)
{
    int64_t stock = wp2_unix_time();
    return stock >= 0 ? stock : 1792251420LL + esp_timer_get_time() / 1000000;
}
void host_wall_set(time_t t) { wall_add = (int64_t)t - wall_clock(); wall_phone = false; wall_linked = wp2_phone_link(); }
time_t host_time(time_t *out)
{
    bool linked = wp2_phone_link();
    if (linked && !wall_linked && wall_phone) { wall_add = 0; wall_phone = false; }
    wall_linked = linked;
    time_t t = (time_t)(wall_clock() + wall_add);
    if (out) *out = t;
    return t;
}
