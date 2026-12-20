// figOS's board on the Watch Pro 2: the panel is view 16's surface, touch, crown and the button come as events from
// the stock bridge (firmware/shell), time and battery from the stock. What the watch lacks (LEDs, speaker, mics, a second button) reads
// as absent. The phone's Bluetooth link and its notifications come from the stock as well.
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
#include "fig_console.h"
#include "fig_wasm.h"
#include "fig_gfx.h"
#include "fig_notify.h"
#include "figos.h"
#include "freertos/task.h"
#include "gfx.h"
#include "pm.h"
#include "secret.h"
#include "settings.h"
#include "wp2.h"
#include "wp2_platform.h"

// ----- the CPU clock: the stock's DVFS keeps the core at 64-86 MHz on the face (levels 20/30); figOS draws on the CPU,
// so while it's on screen it holds the top level, 60 (128 MHz, docs/recon.md "figOS firmware, DVFS"). JX402 1.0.0.73.
static uint32_t drew_at;   // the last frame sent: the top level is held only while figOS draws (board_lcd_frame)
static void boost(bool on)
{
    static bool held;
    if (on == held) return;
    held = on;
    ((int (*)(int, const char *))(on ? 0x10121D91 : 0x10121DB9))(60, "figos");   // soc_dvfs_set_level / unset_level
}

// ----- input: the bridge's events turned into the state figOS polls once a frame -----
static struct {
    bool down, up_pending;          // a release figOS has not seen pressed yet still reads as pressed once
    int x, y;
    int x0, y0;                     // the down point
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

static void touch_at(int x, int y)
{
    int dx = x - in.x0, dy = y - in.y0;
    if (!in.drag && dx * dx + dy * dy > TAP_ZONE * TAP_ZONE) in.drag = true;
    in.x = in.drag ? x : in.x0;
    in.y = in.drag ? y : in.y0;
}

// ----- the phone: its notifications as figOS's own, from the stock's message list (ANCS or the phone app fill it).
// The stock opens no popup for them in the figOS firmware (firmware.toml no_message_popup): figOS wakes the screen and
// buzzes itself, not under the stock's do-not-disturb. Never logged: notification contents are personal data -----
#define NOTE_POLL_MS 250
#define WAKE_MS 5000
#define HEALTH 0x29                 // the stock's own health reminders: their popup stays the stock's
// s cut to under n bytes at a character's start, a sequence the stock cut short dropped too: figOS shows a broken one
// as U+FFFD, and its card keeps 47 bytes of a title and 119 of a text (Cyrillic is 2 bytes a letter, emoji 4)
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

static void post(uint8_t *e, bool live)
{
    // the stock's app types (docs/recon-cinder-stage3.md "App types"); ponytail: the common ones, the rest unnamed
    static const struct { uint8_t type; const char *name; } APPS[] = {
        { 0, "Messages" }, { 8, "WhatsApp" }, { 0x0C, "Telegram" }, { 0x0D, "Messenger" }, { 0x11, "Facebook" },
        { 0x12, "Instagram" }, { 0x15, "Discord" }, { 0x1B, "Gmail" }, { 0x1D, "Outlook" }, { 0xFD, "Phone" } };
    const char *app = NULL;
    for (size_t i = 0; i < sizeof APPS / sizeof APPS[0]; i++) if (APPS[i].type == e[1]) app = APPS[i].name;
    e[0x43] = e[251] = 0;
    char *title = (char *)e + 8, *text = (char *)e + 0x44;
    utf8_cut(title, 0x3C);
    utf8_cut(text, 208);
    char t[48];
    if (app) snprintf(t, sizeof t, title[0] ? "%s \xC2\xB7 %s" : "%s", app, title);
    else snprintf(t, sizeof t, "%s", title[0] ? title : "Notification");
    utf8_cut(t, sizeof t);
    utf8_cut(text, 120);
    if (live) { extern void fig__wake_now(void); fig__wake_now(); fig_notify(NULL, t, text, NULL, NULL); }   // (figOS's own screen-off too)
    else fig_note_keep(t, text, (time_t)(e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24));   // (UTC seconds)
}

// true when it posted a card (the frame loop should draw it)
static bool notes_poll(void)
{
    static uint32_t at;
    static bool started, pending;
    static uint32_t woke;                               // when the wake lock was taken (| 1), 0: none held
    static uint8_t e[252];
    // the lock goes once the card is up, or after WAKE_MS whatever happened (a stock view on top): never held for good
    if (woke && (!in.paused || wp2_millis() - woke > WAKE_MS)) { woke = 0; ((void (*)(uint32_t))0x100C1859)(0x105); }
    if (pending && !in.paused) { pending = false; post(e, true); return true; }   // the screen is back: the card
    if (wp2_millis() - at < NOTE_POLL_MS) return false;
    at = wp2_millis();
    if (!started) {                                     // what came before figOS: in the list, oldest first, quietly
        started = true;
        for (int r = 10; r >= 1; r--) if (wp2_message(r, e) && e[1] != HEALTH) post(e, false);
    }
    if (pending || !wp2_note(e) || e[1] == HEALTH) return false;
    uint32_t dnd = 0;
    ((int (*)(uint32_t *))0x100E16A1)(&dnd);            // ux2sys 9: do-not-disturb now (all day or its hours)
    if (dnd) { post(e, false); return false; }
    // the panel on: a full wake lock under the message box's id 0x105 (0x101B59A8, as wp2_keep_screen_on;
    // its release 0x100C1858 restarts the auto-sleep time), the stock's late-resume then RESUMEs figOS
    ((void (*)(uint32_t))0x101B59A9)(0x105);
    woke = wp2_millis() | 1;
    pending = true;                                     // posted once figOS runs again (now, or at the wake's RESUME)
    return notes_poll();
}
bool board_phone_link(void) { return wp2_phone_link(); }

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
static bool link_poll(void)
{
    char line[129];
    bool any = false;
    int n;
    while ((n = wp2_link_recv(line, sizeof line - 1)) > 0) {
        line[n] = 0;
        any = true;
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

// ----- the time zone: the phone's (its time sync sets the stock's offset), handed to figOS as a computer on USB hands
// its own (the console's `clock EPOCH POSIX NAME`: kept as tz and tz.id, so Settings shows "UTC+3"). Only when the
// phone's offset changed since it was last seen (setting wp2.zone), and only when figOS's zone reads otherwise now: a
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
static void zone_poll(void)
{
    static uint32_t at;
    static int32_t seen = INT32_MIN;
    if (at && wp2_millis() - at < ZONE_POLL_MS) return;
    at = wp2_millis() | 1;
    fig_console_fn clock = NULL;                            // (registered by figOS's clock, after the first polls)
    for (int i = 0; i < ncmds; i++) if (!strcmp(cmds[i].name, "clock")) clock = cmds[i].fn;
    int32_t z = wp2_zone();
    if (!clock || z == INT32_MIN || z == seen || wp2_unix_time() < 0) return;
    seen = z;
    char was[16];
    settings_get("wp2.zone", was, sizeof was);
    if (was[0] && atoi(was) == z) return;
    snprintf(was, sizeof was, "%ld", (long)z);
    settings_set("wp2.zone", was);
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

void wp2_input_poll(uint32_t timeout_ms)
{
    struct wp2_event ev;
    extern uint32_t vib_until;                  // stubs.c fig_sfx
    // ponytail: a second without a frame gives the clock back to the stock's DVFS (the face at rest, a still screen);
    // held all the time it is the one thing that differed from the AOD, where an OTA went through
    if (drew_at && wp2_millis() - drew_at > 1000) { drew_at = 0; boost(false); }
    // ponytail: paused (a stock popup on top, the screen off) every figOS task waits here till RESUME; a figOS
    // timer due meanwhile runs late. Drawing on into a dropped frame took the CPU from the stock popup.
    // The wait is cut into NOTE_POLL_MS steps so a notification shows within a step, paused too.
    uint32_t until = wp2_millis() + timeout_ms;
    for (;;) {
        if (vib_until && (int32_t)(wp2_millis() - vib_until) >= 0) { vib_until = 0; wp2_vibrate(0); }
        zone_poll();
        pkg_poll();
        if (notes_poll() | link_poll()) break;
        int32_t left = (int32_t)(until - wp2_millis());
        extern int64_t wp2_waited_us;
        int64_t t0 = esp_timer_get_time();
        bool paused = in.paused && !link_awake();
        bool got = wp2_event(paused || left > NOTE_POLL_MS ? NOTE_POLL_MS : left < 0 ? 0 : (uint32_t)left, &ev);
        wp2_waited_us += esp_timer_get_time() - t0;
        if (!got) {
            if (paused || left > NOTE_POLL_MS) continue;
            break;
        }
        until = wp2_millis();                           // one came: the rest without waiting
        switch (ev.kind) {
        case WP2_TOUCH_DOWN:
            in.x0 = ev.x;
            in.y0 = ev.y;
            in.drag = false;
            /* fallthrough */
        case WP2_TOUCH_MOVE:
            in.down = true;
            in.up_pending = false;
            touch_at(ev.x, ev.y);
            break;
        case WP2_TOUCH_UP:
            // the lift's point the stock reports is not where the finger was (a tap at 233,400 lifted at 205,353: a
            // 56 px swipe to figOS); the bridge sends the last down or move point, and that stands here anyway
            in.up_pending = in.down;
            in.down = false;
            break;
        // ponytail: the crown sends several steps a notch; KNOB_DIV of them make one figOS detent (watch-tuned guess)
        case WP2_CROWN: in.crown += ev.delta; in.knob += in.crown / KNOB_DIV; in.crown %= KNOB_DIV; break;
        case WP2_BUTTON: in.button_until = wp2_millis() + BUTTON_HOLD_MS; break;
        case WP2_PAUSE: in.paused = true; boost(false); break;
        // the stock drew over the panel meanwhile (or LVGL refreshed the view): every pixel again, nothing kept
        case WP2_RESUME: in.paused = false; boost(true); gfx_invalidate(); break;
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
bool host_pace(double t_start)
{
    (void)t_start;
    extern uint32_t wp2_frames, vib_until;
    static uint32_t seen;
    bool still = wp2_frames == seen;
    seen = wp2_frames;
    if (!still || in.down || in.up_pending || board_top() || vib_until) return false;
    wp2_input_poll(IDLE_MS);
    return false;
}

bool board_touch(int *x, int *y)
{
    if (!in.down && !in.up_pending) return false;
    in.up_pending = false;
    *x = in.x;
    *y = in.y;
    return true;
}
int board_knob_take(void) { int n = in.knob; in.knob = 0; return n; }
bool board_knob_pressed(void) { return false; }
bool board_top(void) { return (int32_t)(in.button_until - wp2_millis()) > 0; }
bool board_bottom(void) { return false; }

// ----- the board -----
int board_pclk_mhz = 40;
int64_t qspi_us_issue, qspi_us_wait;                                 // (gfx.c's frame log reads them)
uint32_t board_caps(void) { return BOARD_CAP_TOUCH | BOARD_CAP_KNOB | BOARD_CAP_TOP | BOARD_CAP_BATTERY | BOARD_CAP_EMISSIVE; }
const char *board_name(void) { return "CMF Watch Pro 2"; }
void board_init(void) { boost(true); fig_console_add("pkg", pkg_cmd); }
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
void board_screen(bool on) { wp2_keep_screen_on(on); }
uint32_t board_te_count(int64_t *t_rise) { if (t_rise) *t_rise = 0; return 0; }
bool board_te_wait(int waiter, uint32_t n, int timeout_ms) { (void)waiter; (void)n; (void)timeout_ms; return false; }
int board_te_period_us(void) { return 0; }
void board_pmu_longpress(bool on) { (void)on; }
// the AOD: figOS locks and draws its ambient face; the CPU back to the stock's clock meanwhile
bool board_ambient(void)
{
    bool a = wp2_ambient();
    if (a || in.paused) boost(false);   // (the next frame takes it again: board_lcd_frame)
    return a;
}
void board_pmu_guard(void) {}
void board_power_off(void) {}
bool board_accel(float *ax, float *ay, float *az) { *ax = *ay = 0; *az = 1; return false; }
bool board_imu_read(float a[3], float g[3]) { (void)a; (void)g; return false; }
void board_imu_power(bool on) { (void)on; }
bool board_imu_present(void) { return false; }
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
    drew_at = wp2_millis() | 1;
    if (!in.paused) boost(true);
    int rc;
    while ((rc = wp2_present_rgb(f, x0, y0, x1 - 1, y1 - 1)) == 1) vTaskDelay(1);
    while (rc == 0 && wp2_rgb_busy()) vTaskDelay(1);
    return true;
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
bool pm_wait(int ms) { wp2_input_poll(ms < 0 || ms > 1000 ? 1000 : ms < 1 ? 1 : ms); return false; }
void pm_kick(void) {}
int64_t pm_woken_at(void) { return 0; }
void pm_sleep_stats(int64_t *us, uint32_t *n) { if (us) *us = 0; if (n) *n = 0; }
void pm_log(char what, float a, float b) { (void)what; (void)a; (void)b; }
int64_t pm_log_due(void) { return INT64_MAX; }

// ----- audio: the watch has a motor, no speaker or microphone a figOS app can use (yet) -----
void audio_init(void) {}
void audio_volume(int pct) { (void)pct; }
void audio_rec_start(bool chime) { (void)chime; }
const int16_t *audio_rec_stop(size_t *n) { *n = 0; return NULL; }
bool audio_recording(void) { return false; }
void audio_play(const int16_t *s, size_t n) { (void)s; (void)n; }
void audio_play_end(void) {}
float audio_level(void) { return -1; }
bool audio_speaking(void) { return false; }
void audio_tone(void) {}

// ----- settings: in memory, kept in figOS's stored blob (wp2_save, 4 KB: "key\0value\0" pairs) -----
#define NKV 64
static struct { char k[32], v[64]; } kv[NKV];
static void kv_load(void)
{
    static bool loaded;
    if (loaded) return;
    loaded = true;
    static char b[4096];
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
static void kv_save(void)
{
    static char b[4096];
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
    snprintf(kv[f].k, sizeof kv[f].k, "%s", key);
    snprintf(kv[f].v, sizeof kv[f].v, "%s", value ? value : "");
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
// figOS keeps Link and Wi-Fi keys there; the watch has neither
int secret_get(const char *key, void *buf, size_t cap) { (void)key; (void)buf; (void)cap; return -1; }
bool secret_set(const char *key, const void *buf, size_t n) { (void)key; (void)buf; (void)n; return false; }
bool secret_erase(const char *key) { (void)key; return true; }

// ----- the console (figOS's USB serial commands): over BLE instead (link_poll, above) -----
volatile bool console_want_shot, console_poked, console_want_tone;
volatile int console_want_rows[2];
void console_start(void) {}
void console_secret(const char *key) { (void)key; }
int console_secret_count(void) { return 0; }
const char *console_secret_at(int i) { (void)i; return NULL; }

// ----- the wall clock: the stock's (the phone sets it); before that, figOS's own fallback date plus the uptime.
// figOS may set it by hand (Settings > Date and time): from then on it counts from what was set. -----
static bool wall_set;
static time_t wall_base;
static int64_t wall_at;
void host_wall_set(time_t t) { wall_base = t; wall_at = esp_timer_get_time(); wall_set = true; }
time_t host_time(time_t *out)
{
    int64_t up = esp_timer_get_time() / 1000000;
    int64_t stock = wp2_unix_time();
    time_t t = wall_set ? wall_base + (time_t)(up - wall_at / 1000000) : stock >= 0 ? (time_t)stock : (time_t)(1792251420LL + up);
    if (out) *out = t;
    return t;
}
