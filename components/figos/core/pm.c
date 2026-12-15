// The power service (pm.h). The board's half: esp_pm, Wi-Fi's power save, the frame loop's wait, the power log.
#include "fig_os.h"
#include "pm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "console.h"
#include "settings.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_private/esp_clk.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "pm";

static bool enabled = true, ready;
static esp_pm_lock_handle_t cpuLock, awakeLock, usbLock;
static bool usbHeld;
static bool fakeBattery;                     // the console's `power battery`: USB power ignored, as on battery (a test)
static SemaphoreHandle_t mu;                 // apply() from the frame loop, the sound tasks and the console
static bool screenOn = true, held;
static uint32_t busy;
static int psNow = -1, psLow = WIFI_PS_MIN_MODEM;

// ----- the locks and the radio -----

static void apply(void)
{
    if (!ready) return;
    xSemaphoreTake(mu, portMAX_DELAY);
    bool want = !enabled || screenOn || busy;
    if (want != held) {
        if (want) { esp_pm_lock_acquire(cpuLock); esp_pm_lock_acquire(awakeLock); }
        else { esp_pm_lock_release(awakeLock); esp_pm_lock_release(cpuLock); }
        held = want;
    }
    int ps = want ? WIFI_PS_NONE : psLow;
    // (Wi-Fi not set up, or not started yet: tried again at the next change)
    if (ps != psNow && esp_wifi_set_ps((wifi_ps_type_t)ps) == ESP_OK) psNow = ps;
    xSemaphoreGive(mu);
}

/// USB power in (the AXP2101's VBUS): no light sleep. ESP-IDF's own guard (CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION) reads
/// the USB's start-of-frame packets from the tick hook, and with tickless idle it took the cable for gone now and then
/// and let the chip sleep: the USB serial died there until a reset (seen on the board, 2026-10-24). Checked at each
/// lock and wake and each minute of the power log: a cable put in while it sleeps holds it within a minute.
static void usb_check(void)
{
    if (!ready || !usbLock) return;
    bool usb = false;
    board_battery(&usb, NULL);
    if (fakeBattery) usb = false;
    if (usb == usbHeld) return;
    usbHeld = usb;
    if (usb) esp_pm_lock_acquire(usbLock); else esp_pm_lock_release(usbLock);
    ESP_LOGI(TAG, "USB power %s: light sleep %s", usb ? "in" : "out", usb ? "off" : "allowed");
}

bool pm_enabled(void) { return enabled; }
bool pm_awake(void) { return !ready || held; }
void pm_screen(bool on) { screenOn = on; usb_check(); apply(); }

void pm_busy(pm_busy_t what, bool on)
{
    if (!ready) { busy = on ? busy | what : busy & ~what; return; }   // (before pm_init: kept for when it applies)
    xSemaphoreTake(mu, portMAX_DELAY);
    uint32_t was = busy;
    busy = on ? busy | what : busy & ~what;
    xSemaphoreGive(mu);
    if ((was != 0) != (busy != 0)) apply();
}

// ----- the frame loop's wait -----

static TaskHandle_t waiter;
static volatile int64_t wokeAt;
static volatile bool waiting;

/// board.c's wake ISR (a button or the touch line went active; its interrupt is already off): the frame loop runs.
void IRAM_ATTR pm__input_isr(void)
{
    if (!wokeAt) wokeAt = esp_timer_get_time();
    TaskHandle_t w = waiter;
    if (!w) return;
    BaseType_t hp = pdFALSE;
    vTaskNotifyGiveFromISR(w, &hp);
    if (hp) portYIELD_FROM_ISR();
}

void pm_kick(void)
{
    if (waiting && !wokeAt) wokeAt = esp_timer_get_time();
    TaskHandle_t w = waiter;
    if (w) xTaskNotifyGive(w);
}

bool pm_wait(int ms)
{
    waiter = xTaskGetCurrentTaskHandle();
    wokeAt = 0;
    waiting = true;
    int active = board_wake_arm();             // the lines at rest are armed; one active now: poll (something is held)
    if (active && (ms < 0 || ms > 30)) ms = 30;
    // a kick or an edge since the last wait is a notification already given: this returns at once (nothing is lost)
    bool got = ulTaskNotifyTake(pdTRUE, ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(ms > 0 ? ms : 1)) > 0;
    board_wake_disarm();
    waiting = false;
    return got && wokeAt;
}

int64_t pm_woken_at(void) { return wokeAt; }

// ----- light sleep, counted as it happens -----

static volatile int64_t sleptUs;
static volatile uint32_t sleeps;
// (called after every idle pass that could have slept, also when it didn't: only real sleeps are counted)
static IRAM_ATTR __attribute__((unused)) esp_err_t slept(int64_t us, void *arg) { if (us > 0) { sleptUs += us; sleeps++; } return ESP_OK; }
void pm_sleep_stats(int64_t *us, uint32_t *n) { if (us) *us = sleptUs; if (n) *n = sleeps; }

// ----- the power log -----

typedef struct {
    uint32_t t;                  // s since boot
    uint16_t mv;                 // battery, mV (0: unknown)
    int8_t pct;                  // the AXP2101's gauge (−1: unknown)
    char what;                   // 'm' a minute, 'l' locked, 'w' woke, 'b' boot
    uint8_t flags;               // 1 screen off, 2 USB power, 4 charging, 8 pm off
    uint8_t boot;                // which boot since the log was cleared (its lines' t restart at each)
    uint16_t sleepPm;            // light sleep since the line before, per mille of the time between
    uint16_t panelMs10, frameMs10;   // a wake: input → panel on, → first frame queued (0.1 ms); a boot: the reset reason
} pm_line_t;
// In RTC memory, not initialised at boot: it outlives a restart (the cable going back in resets the chip: the USB
// serial's reset, rst 0x15; a crash or the watchdog), not a power-off. 16 B a line, 4 KB: 4 hours of minutes.
#define LOG_N 256
#define LOG_MAGIC (0x504D4C00u | sizeof(pm_line_t))
static RTC_NOINIT_ATTR pm_line_t logv[LOG_N];
static RTC_NOINIT_ATTR uint32_t logMagic, logN, logHead, logBoot;
static int64_t logLastUs, logLastSlept, logNextUs;
static int bootReason;

void pm_log(char what, float panel_ms, float frame_ms)
{
    int64_t t = esp_timer_get_time(), s = sleptUs;
    bool usb = false, chg = false;
    int pct = board_battery(&usb, &chg);
    pm_line_t *e = &logv[logHead];
    memset(e, 0, sizeof *e);
    e->t = (uint32_t)(t / 1000000);
    e->mv = (uint16_t)board_battery_mv();
    e->pct = (int8_t)pct;
    e->what = what;
    e->boot = (uint8_t)logBoot;
    e->flags = (screenOn ? 0 : 1) | (usb ? 2 : 0) | (chg ? 4 : 0) | (enabled ? 0 : 8);
    int64_t span = t - logLastUs;
    e->sleepPm = span > 0 ? (uint16_t)((s - logLastSlept) * 1000 / span) : 0;
    e->panelMs10 = (uint16_t)(panel_ms * 10 + 0.5f);
    e->frameMs10 = (uint16_t)(frame_ms * 10 + 0.5f);
    logHead = (logHead + 1) % LOG_N;
    if (logN < LOG_N) logN++;
    logLastUs = t; logLastSlept = s;
    logNextUs = t + 60 * 1000000LL;
    usb_check();
}

int64_t pm_log_due(void) { return logNextUs; }

static const char *ps_name(int ps) { return ps == WIFI_PS_NONE ? "none" : ps == WIFI_PS_MIN_MODEM ? "min modem" : ps == WIFI_PS_MAX_MODEM ? "max modem" : "?"; }

// power: the state now · power log [clear]: the lines · power locks: esp_pm's locks and the time in each mode ·
// power hold on|off: held awake (as if busy) from the console
static void cmd_power(const char *a, const char *b)
{
    if (a && !strcmp(a, "log")) {
        if (b && !strcmp(b, "clear")) { logN = 0; logHead = 0; logBoot = 0; printf("@OK power log cleared\n"); return; }
        printf("@OK power log: %u lines (boot, t s since it, what, battery mV, %%, flags off/usb/chg/pmoff, light sleep %% since the line before, wake ms panel/frame; b: reset reason)\n", (unsigned)logN);
        for (int i = 0; i < (int)logN; i++) {
            const pm_line_t *e = &logv[(logHead - logN + i + LOG_N) % LOG_N];
            printf("power %2u %6u %c %4u mV %3d %% %s%s%s%s sleep %5.1f %%", e->boot, (unsigned)e->t, e->what, e->mv, e->pct, e->flags & 1 ? "off" : "on ",
                   e->flags & 2 ? " usb" : "", e->flags & 4 ? " chg" : "", e->flags & 8 ? " pmoff" : "", e->sleepPm / 10.0f);
            if (e->what == 'w') printf(" wake %.1f / %.1f ms", e->panelMs10 / 10.0f, e->frameMs10 / 10.0f);
            if (e->what == 'b') printf(" reset %u", e->panelMs10);
            printf("\n");
        }
        return;
    }
    if (a && !strcmp(a, "locks")) { printf("@OK power locks\n"); esp_pm_dump_locks(stdout); return; }
    if (a && !strcmp(a, "battery")) {     // light sleep as on battery while on USB (the USB console may stop while it sleeps)
        fakeBattery = !(b && !strcmp(b, "off"));
        printf("@OK power battery %s\n", fakeBattery ? "on (USB power ignored)" : "off");
        usb_check();
        return;
    }
    if (a && !strcmp(a, "hold")) { pm_busy(PM_DEV, !(b && !strcmp(b, "off"))); printf("@OK power hold %s\n", busy & PM_DEV ? "on" : "off"); return; }
    int64_t s = sleptUs, t = esp_timer_get_time();
    bool usb = false, chg = false;
    int pct = board_battery(&usb, &chg);
    printf("@OK power: pm %s, screen %s, busy 0x%x, locks %s, CPU %d MHz, Wi-Fi power save %s; light sleep %.1f s of %.1f s since boot (%.1f %%, %u sleeps); battery %d mV %d %%%s%s\n",
           enabled ? "on" : "off", screenOn ? "on" : "off", (unsigned)busy, held ? "held" : "released", esp_clk_cpu_freq() / 1000000,
           ps_name(psNow), s / 1e6, t / 1e6, t ? s * 100.0 / t : 0, (unsigned)sleeps, board_battery_mv(), pct, usb ? ", USB power" : "", chg ? ", charging" : "");
}

void pm_init(void)
{
    char v[8] = "";
    if (settings_get("pm", v, sizeof v) && !strcmp(v, "off")) enabled = false;
    if (settings_get("pm.ps", v, sizeof v) && !strcmp(v, "max")) psLow = WIFI_PS_MAX_MODEM;
    // "none": the radio stays awake with the screen off (the CPU still slows and sleeps between frames' work). Some
    // access points (a Quantum Fiber mesh node, 2026-11-15) don't hold a sleeping device's frames: in modem sleep it
    // heard nothing, every connection died while the screen was off, and each wake started with seconds of reconnecting
    if (settings_get("pm.ps", v, sizeof v) && !strcmp(v, "none")) psLow = WIFI_PS_NONE;
    mu = xSemaphoreCreateMutex();
    if (logMagic != LOG_MAGIC || logN > LOG_N || logHead >= LOG_N) { logMagic = LOG_MAGIC; logN = 0; logHead = 0; logBoot = 0; }
    else logBoot++;
    bootReason = esp_reset_reason();
    fig_console_add("power", cmd_power);
    esp_err_t e = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "screen-cpu", &cpuLock);
    if (e == ESP_OK) e = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "screen-awake", &awakeLock);
    if (e == ESP_OK) e = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "usb-power", &usbLock);
    if (e != ESP_OK) { ESP_LOGW(TAG, "no power management (%s): the CPU stays at its boot speed", esp_err_to_name(e)); pm_log('b', (float)bootReason / 10, 0); return; }
    esp_pm_lock_acquire(cpuLock); esp_pm_lock_acquire(awakeLock);
    held = true;
    ready = true;
    if (enabled) {
        esp_pm_config_t c = { .max_freq_mhz = 240, .min_freq_mhz = 80, .light_sleep_enable = true };
        e = esp_pm_configure(&c);
        if (e != ESP_OK) ESP_LOGW(TAG, "esp_pm_configure: %s", esp_err_to_name(e));
        esp_sleep_enable_gpio_wakeup();
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
        esp_pm_light_sleep_register_cbs(&(esp_pm_sleep_cbs_register_config_t){ .exit_cb = slept });
#else
        ESP_LOGW(TAG, "CONFIG_PM_LIGHT_SLEEP_CALLBACKS is off: light sleep isn't counted");
#endif
    }
    usb_check();
    apply();
    ESP_LOGI(TAG, "power management %s: CPU %s, Wi-Fi power save %s with the screen off", enabled ? "on" : "off (setting pm)",
             enabled ? "80-240 MHz, light sleep when idle" : "240 MHz", enabled ? ps_name(psLow) : "none");
    pm_log('b', (float)bootReason / 10, 0);
}
