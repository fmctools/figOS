// What figOS has and the watch does not: Wi-Fi, the HTTPS client, figOS Link (its phone and computer link over Wi-Fi),
// sounds, and the simulator's own hooks. Each answers "not here" (docs/specs/
// 2026-12-19-figos-firmware-design.md: the phone bridge for Link and weather is a later stage).
#include <stdint.h>

#include "fig_audio.h"
#include "fig_http.h"
#include "fig_link.h"
#include "figos.h"
#include "net.h"
#include "wp2.h"

// the Settings and quick-settings rows that open them (stage 3 hides those rows)
const fig_screen_t FIG_SCREEN_WIFI = { .name = "wi-fi" };
const fig_screen_t FIG_SCREEN_LINK = { .name = "link" };

// ----- Wi-Fi -----
void net_start(void) {}
bool net_up(void) { return false; }
void fig__wifi_frame(void) {}
bool fig__wifi_keep_on(void) { return false; }
void fig__wifi_lock(void) {}

// ----- HTTPS -----
bool fig_http_online(void) { return false; }
int fig_http_get(const char *url, int timeout_ms, fig_http_cb cb, void *ctx) { (void)url; (void)timeout_ms; (void)cb; (void)ctx; return -1; }
void fig_http_cancel(int id) { (void)id; }
void fig__http_frame(void) {}

// ----- figOS Link -----
void fig__link_init(void) {}
void fig__link_frame(void) {}
fig_err_t fig_link_register(const struct fig_app *app, const fig_link_app_t *cfg) { (void)app; (void)cfg; return FIG_ERR_UNSUPPORTED; }
fig_err_t fig_link_send(const struct fig_app *app, const char *path, const void *body, int len, const fig_link_send_t *opt, uint64_t *msg_id)
{
    (void)app; (void)path; (void)body; (void)len; (void)opt; (void)msg_id;
    return FIG_ERR_UNSUPPORTED;
}
fig_err_t fig_link_send_file(const struct fig_app *app, const char *path, const void *meta, int meta_len, const void *data, int len,
                             const fig_link_send_t *opt, uint64_t *msg_id)
{
    (void)app; (void)path; (void)meta; (void)meta_len; (void)data; (void)len; (void)opt; (void)msg_id;
    return FIG_ERR_UNSUPPORTED;
}
int fig_link_request(const struct fig_app *app, const char *path, const void *body, int len, const fig_link_req_t *opt,
                     fig_link_cb cb, void *ctx)
{
    (void)app; (void)path; (void)body; (void)len; (void)opt; (void)cb; (void)ctx;
    return -1;
}
void fig_link_cancel(int id) { (void)id; }
bool fig_link_has(const struct fig_app *app, const char *capability) { (void)app; (void)capability; return false; }
int fig_link_hosts(const struct fig_app *app, fig_link_host_t *out, int max) { (void)app; (void)out; (void)max; return 0; }
int fig_link_outbox(const struct fig_app *app, uint64_t *ids, int max) { (void)app; (void)ids; (void)max; return 0; }
bool fig_link_pending(const struct fig_app *app, uint64_t msg_id) { (void)app; (void)msg_id; return false; }
fig_link_perm_t fig_link_permission(const struct fig_app *app, uint32_t host) { (void)app; (void)host; return FIG_LINK_DENIED; }
void fig_link_request_permission(const struct fig_app *app, void (*answer)(bool allowed, void *ctx), void *ctx)
{
    (void)app;
    if (answer) answer(false, ctx);
}
bool fig_link_reachable(const struct fig_app *app) { (void)app; return false; }
void fig_link_retry(const struct fig_app *app) { (void)app; }
fig_link_state_t fig_link_status(const struct fig_app *app, uint32_t host, fig_link_status_t *out)
{
    (void)app; (void)host; (void)out;
    return (fig_link_state_t)0;
}
const char *link_device_name(void) { return "CMF Watch Pro 2"; }
int link_host_count(void) { return 0; }
bool link_host_up(int i) { (void)i; return false; }
bool link_host_connecting(int i) { (void)i; return false; }
int link_pair_state_i(void) { return 0; }

// ----- sounds: the speaker plays each (board.c) but the click and the armed tick, which are the motor's alone, as the
// stock's taps are; the motor buzzes every one as the stock "Weak" level does:
// 35 % duty at the stock PWM's ~31 Hz (firmwares/fmc firmware.toml weak = 350, docs/recon.md "Stock PWM frequency").
// board.c stops it once vib_until has passed
uint32_t vib_until;
void fig_sfx(fig_sfx_t kind) { fig_sfx_gain(kind, 1); }
void fig_sfx_gain(fig_sfx_t kind, float gain)
{
    // ponytail: one buzz a kind, no patterns. The PWM period is 32 ms and the motor an ERM: under ~60 ms nothing is felt
    static const uint16_t MS[FIG_SFX_COUNT] = { 60, 80, 150, 250, 80, 300, 600 };
    if (gain <= 0 || (unsigned)kind >= FIG_SFX_COUNT) return;
    extern void wp2_sfx_sound(int kind, float gain);
    if (kind != FIG_SFX_CLICK && kind != FIG_SFX_ARMED) wp2_sfx_sound(kind, gain < 0.25f ? 0.25f : gain > 2.5f ? 2.5f : gain);
    if (kind == FIG_SFX_NOTIFY || kind == FIG_SFX_ALARM) {
        // a notification or an alarm buzzes as the stock's do, at the user's Haptic level (property 0x24, the byte at
        // 0x380077F8 + 0x2C; docs/recon.md "Vibration levels"): Strong 255/255 for 700 ms, Standard 250/255 for
        // 300 ms, Off nothing. The figOS firmware drops the stock's message popup, and its buzz with it.
        uint8_t level = *(volatile uint8_t *)(0x380077F8 + 0x2C);
        if (level == 2) return;
        wp2_vibrate(level == 0 ? 1000 : 980);
        vib_until = wp2_millis() + (level == 0 ? 700 : 300) * (kind == FIG_SFX_ALARM ? 2 : 1);
        return;
    }
    wp2_vibrate(350);
    vib_until = wp2_millis() + MS[kind];
}

// ----- the simulator's hooks in figOS's sources -----
int host_realtime = 1;                                              // (os.c: the screen-off timer's default)
int host_frame_ms;
bool host_on_driver(void) { return false; }
void host_wdt_where(const char *(*where)(void)) { (void)where; }
void (host_sem_time)(bool in) { (void)in; }                         // (text.c declares it itself, past sem.h)
bool fig__wasm_cut(int step) { (void)step; return false; }         // (wasm_apps.c: the power-cut test's hook)
