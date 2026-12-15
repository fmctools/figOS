#include "fig_os.h"
#include "board.h"
#include "esp_system.h"
#include "gfx.h"

#include "bsp/display.h"
#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_lcd_co5300.h"
#include "driver/spi_master.h"
#include "settings.h"
#include "console.h"
#include "qspi_io.h"
#include <string.h>
#include <math.h>
#include "esp_timer.h"
#include <stdlib.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static void pmu_longpress_on(void);
static const char *TAG = "board";

#define PWR_GPIO GPIO_NUM_3
#define BOOT_GPIO GPIO_NUM_0

static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t io;
static bool ownIo;                         // io is qspi_io.c's (not ESP-IDF's: setting "pio" "idf")
static esp_lcd_touch_handle_t tp;
static i2c_master_dev_handle_t imu, pmu;
static esp_codec_dev_handle_t spk, mic;

static esp_err_t reg_write(i2c_master_dev_handle_t d, uint8_t reg, uint8_t v)
{
    uint8_t b[2] = { reg, v };
    return i2c_master_transmit(d, b, 2, 50);
}

static esp_err_t reg_read(i2c_master_dev_handle_t d, uint8_t reg, uint8_t *out, size_t n)
{
    return i2c_master_transmit_receive(d, &reg, 1, out, n, 50);
}

static void imu_init(i2c_master_bus_handle_t bus)
{
    // QMI8658 at 0x6B (0x6A on some boards): who-am-I is 0x05
    for (uint8_t addr = 0x6B; addr >= 0x6A; addr--) {
        if (i2c_master_probe(bus, addr, 50) != ESP_OK) continue;
        i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 400000 };
        i2c_master_bus_add_device(bus, &cfg, &imu);
        uint8_t who = 0;
        reg_read(imu, 0x00, &who, 1);
        ESP_LOGI(TAG, "QMI8658 at 0x%02x, who-am-I 0x%02x", addr, who);
        if (who != 0x05) { i2c_master_bus_rm_device(imu); imu = NULL; continue; }
        reg_write(imu, 0x60, 0xB0);                   // soft reset
        vTaskDelay(pdMS_TO_TICKS(20));
        reg_write(imu, 0x02, 0x60);                   // CTRL1: register auto-increment, little-endian
        reg_write(imu, 0x03, 0x15);                   // CTRL2: ±4 g, 250 Hz
        reg_write(imu, 0x04, 0x75);                   // CTRL3: gyro ±2048 °/s, 250 Hz (a quick turn of the wrist passes
                                                      //  500 °/s: at ±512 the excess was clipped and lost)
        reg_write(imu, 0x08, 0x00);                   // CTRL7: both off until an app starts the IMU service (imu.c)
        return;
    }
    ESP_LOGW(TAG, "no QMI8658");
}

// The AXP2101, set up as the Muse SDK does it on this board (muse_pmu.c): what it holds survives a reboot while the
// battery is in, so everything is set explicitly.
static void pmu_init(i2c_master_bus_handle_t bus)
{
    if (i2c_master_probe(bus, 0x34, 50) != ESP_OK) { ESP_LOGW(TAG, "no AXP2101"); return; }
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x34, .scl_speed_hz = 400000 };
    i2c_master_bus_add_device(bus, &cfg, &pmu);
    uint8_t v = 0;
    reg_read(pmu, 0x18, &v, 1);
    reg_write(pmu, 0x18, (v & ~0x01) | 0x08);          // its watchdog off (bit 0; an earlier build set it), gauge on (bit 3)
    // The PWR key is the top button. Holding it 10 s always turns the board off (REG 22H bit 1, "PWRON > OFFLEVEL as
    // POWEROFF source"; REG 27H OFFLEVEL bits 3:2), and nothing switches that off: the PMU acts on its own, so it's the
    // way out of any hang, even one before figOS's code runs (2026-10-31; apps keep a top-button hold under 10 s: an app
    // sends at 9 s). Bits 0 and 2 of 22H (restart-instead-of-off, over-temperature off) stay as they are; ONLEVEL
    // (27H bits 1:0) too.
    reg_read(pmu, 0x27, &v, 1);
    reg_write(pmu, 0x27, (v & ~0x0C) | 0x0C);
    board_pmu_longpress(true);
    // and on again before every software restart (the PMU keeps its registers through an ESP reset): a restart that
    // then hangs before this code runs again can still be turned off by holding PWR 10 s (2026-10-25: a restart out of
    // safe mode hung after the bootloader with the long press off, and only pulling the power helped)
    esp_register_shutdown_handler(pmu_longpress_on);
    for (int i = 0; i < 3; i++) {                      // interrupts off and cleared: nothing reads them, and a pending
        reg_write(pmu, 0x40 + i, 0);                   // one holds the IRQ line low
        reg_write(pmu, 0x48 + i, 0xFF);
    }
    reg_read(pmu, 0x30, &v, 1);
    reg_write(pmu, 0x30, v | 0x01);                    // battery voltage measured
    // only DCDC1 (3.3 V) and ALDO1 (the codecs) feed anything; the schematic leaves the rest unconnected
    reg_read(pmu, 0x80, &v, 1);
    reg_write(pmu, 0x80, v & (0xE0 | 0x01));
    reg_read(pmu, 0x90, &v, 1);
    reg_write(pmu, 0x90, v & 0x01);
    reg_read(pmu, 0x91, &v, 1);
    reg_write(pmu, 0x91, v & ~0x01);
}

// The panel, set up here rather than by the BSP so its QSPI clock can be chosen: the setting "pclk" in MHz (40 by
// default, as the BSP has it; 53 and 80 are being tried). The init sequence is Waveshare's (the BSP's lcd_init_cmds):
// 0x35 turns the tearing-effect signal on, 0x2A/0x2B the window with the panel's 6-column offset.
static const co5300_lcd_init_cmd_t init_cmds[] = {
    { 0xFE, (uint8_t[]){ 0x20 }, 1, 0 }, { 0x19, (uint8_t[]){ 0x10 }, 1, 0 }, { 0x1C, (uint8_t[]){ 0xA0 }, 1, 0 },
    { 0xFE, (uint8_t[]){ 0x00 }, 1, 0 }, { 0xC4, (uint8_t[]){ 0x80 }, 1, 0 }, { 0x3A, (uint8_t[]){ 0x55 }, 1, 0 },
    { 0x35, (uint8_t[]){ 0x00 }, 1, 0 }, { 0x53, (uint8_t[]){ 0x20 }, 1, 0 }, { 0x51, (uint8_t[]){ 0xFF }, 1, 0 },
    { 0x63, (uint8_t[]){ 0xFF }, 1, 0 }, { 0x2A, (uint8_t[]){ 0x00, 0x06, 0x01, 0xD7 }, 4, 0 },
    { 0x2B, (uint8_t[]){ 0x00, 0x00, 0x01, 0xD1 }, 4, 600 }, { 0x11, NULL, 0, 600 }, { 0x29, NULL, 0, 0 },
};

int board_pclk_mhz;

// ----- the tearing-effect line -----

#define TE_GPIO GPIO_NUM_13
static volatile int64_t te_t, te_prev_t;
static volatile uint32_t te_n;
static volatile int te_period;
static volatile TaskHandle_t te_waiter;    // the task waiting on edges (the frame loop): woken by a task notification
static bool te_ready;

static IRAM_ATTR void te_isr(void *arg)
{
    int64_t t = esp_timer_get_time();
    int d = (int)(t - te_t);
    if (te_n && d > 12000 && d < 25000) te_period = te_period ? (te_period * 15 + d) / 16 : d;
    te_prev_t = te_t; te_t = t; te_n++;
    TaskHandle_t w = te_waiter;
    if (w) {
        BaseType_t hp = pdFALSE;
        vTaskNotifyGiveFromISR(w, &hp);
        if (hp) portYIELD_FROM_ISR();
    }
}

// The TE edge can come through ESP-IDF's GPIO ISR service (a handler table for every pin: ~0.5 KB of internal RAM) or
// through one raw GPIO interrupt (TE_RAW_ISR). The raw handler must clear every pending GPIO status bit of its core, not
// only GPIO 13's: the touch driver configures GPIO 11 (touch INT) with a falling-edge interrupt and no handler, and a
// bit left set re-enters the handler for ever (the interrupt watchdog then resets the board in a loop: performance.md,
// open item 2). It also turns GPIO 11's interrupt off once the touch is set up (board_init), since nothing reads it.
#ifndef TE_RAW_ISR
#define TE_RAW_ISR 0
#endif
#if TE_RAW_ISR
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
static intr_handle_t te_intr;
static IRAM_ATTR void te_raw_isr(void *arg)
{
    uint32_t core = xPortGetCoreID(), lo = 0, hi = 0;
    gpio_ll_get_intr_status(&GPIO, core, &lo);
    gpio_ll_get_intr_status_high(&GPIO, core, &hi);
    if (lo) gpio_ll_clear_intr_status(&GPIO, lo);            // every source of this core, whoever enabled it
    if (hi) gpio_ll_clear_intr_status_high(&GPIO, hi);
    if (lo & BIT(TE_GPIO)) te_isr(NULL);
}
#endif

static void te_init(void)
{
    gpio_config_t g = { .pin_bit_mask = BIT64(TE_GPIO), .mode = GPIO_MODE_INPUT, .intr_type = GPIO_INTR_POSEDGE };
#if TE_RAW_ISR
    g.intr_type = GPIO_INTR_DISABLE;                         // enabled below, once the handler is in
    gpio_config(&g);
    esp_err_t e = gpio_isr_register(te_raw_isr, NULL, ESP_INTR_FLAG_IRAM, &te_intr);   // (on core 1, where board_init runs)
    if (e != ESP_OK) { ESP_LOGW(TAG, "no GPIO interrupt: %s", esp_err_to_name(e)); return; }
    gpio_set_intr_type(TE_GPIO, GPIO_INTR_POSEDGE);
    gpio_intr_enable(TE_GPIO);
#else
    gpio_config(&g);
    esp_err_t e = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);   // (on core 1, where board_init runs)
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { ESP_LOGW(TAG, "no GPIO interrupts: %s", esp_err_to_name(e)); return; }
    gpio_isr_handler_add(TE_GPIO, te_isr, NULL);
#endif
    te_ready = true;
}

// ----- the wake sources while the screen is off (pm.c's wait) -----
// The bottom button (BOOT, GPIO 0, low when pressed), the top one (PWR through an inverter, GPIO 3, high) and the touch
// controller's INT line (GPIO 11, low while it has a report) wake the frame loop through ESP-IDF's GPIO ISR service
// (the one the TE line uses; it clears each pin's status itself, so nothing is left pending: the raw handler's hang,
// performance.md open item 2). Each is armed as a level interrupt and a light-sleep wake source while the frame loop
// waits; its handler turns its own interrupt off (a level stays active while the button is held), and the loop polls
// until it's back at rest. Not with TE_RAW_ISR (no ISR service): the loop polls every 30 ms instead.
#if !TE_RAW_ISR
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
#include "esp_sleep.h"
static const struct { gpio_num_t pin; int active; } WAKE[] = { { BOOT_GPIO, 0 }, { PWR_GPIO, 1 }, { BSP_LCD_TOUCH_INT, 0 } };
#define NWAKE (int)(sizeof WAKE / sizeof WAKE[0])
static bool wakeReady;
extern void pm__input_isr(void);
static void IRAM_ATTR wake_isr(void *arg)
{
    gpio_ll_intr_disable(&GPIO, (uint32_t)(uintptr_t)arg);        // a level: off until the loop arms it again
    pm__input_isr();
}
static void wake_init(void)
{
    if (!te_ready) return;                                       // no ISR service
    for (int i = 0; i < NWAKE; i++) {
        gpio_intr_disable(WAKE[i].pin);                          // (the touch driver left GPIO 11 a falling-edge interrupt)
        if (gpio_isr_handler_add(WAKE[i].pin, wake_isr, (void *)(uintptr_t)WAKE[i].pin) != ESP_OK) return;
    }
    // Light sleep isolates every pin that isn't a wake source (ESP-IDF's CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND, on by
    // default on the S3: inputs off, outputs and pulls released). These keep their state through it: the panel's and the touch chip's
    // resets, the panel's QSPI lines and TE, the I2C bus, the amplifier's enable and the I2S lines.
    static const gpio_num_t KEEP[] = { BSP_LCD_RST, BSP_LCD_TOUCH_RST, BSP_LCD_CS, BSP_LCD_PCLK, BSP_LCD_DATA0, BSP_LCD_DATA1,
                                       BSP_LCD_DATA2, BSP_LCD_DATA3, TE_GPIO, BSP_I2C_SCL, BSP_I2C_SDA, BSP_POWER_AMP_IO,
                                       BSP_I2S_SCLK, BSP_I2S_MCLK, BSP_I2S_LCLK, BSP_I2S_DOUT, BSP_I2S_DSIN };
    for (int i = 0; i < (int)(sizeof KEEP / sizeof KEEP[0]); i++) gpio_sleep_sel_dis(KEEP[i]);
    wakeReady = true;
}
#else
static void wake_init(void) {}
#endif

static bool injecting(void);
int board_wake_arm(void)
{
    int active = injecting() ? 1 : 0;                            // console input being played: polled
#if !TE_RAW_ISR
    if (!wakeReady) return active + 1;
    for (int i = 0; i < NWAKE; i++) {
        if (gpio_get_level(WAKE[i].pin) == WAKE[i].active) { active++; continue; }
        // (if it went active since the read, the level interrupt fires as soon as it's enabled: nothing is missed)
        gpio_wakeup_enable(WAKE[i].pin, WAKE[i].active ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL);
        gpio_intr_enable(WAKE[i].pin);
    }
    return active;
#else
    return active + 1;
#endif
}

void board_wake_disarm(void)
{
#if !TE_RAW_ISR
    if (!wakeReady) return;
    for (int i = 0; i < NWAKE; i++) { gpio_intr_disable(WAKE[i].pin); gpio_wakeup_disable(WAKE[i].pin); }
#endif
}

uint32_t board_te_count(int64_t *t_rise)
{
    uint32_t n;
    int64_t t;
    do { n = te_n; t = te_t; } while (n != te_n);
    if (t_rise) *t_rise = t;
    return n;
}

bool board_te_wait(int waiter, uint32_t n, int timeout_ms)
{
    (void)waiter;                                       // one waiter: the frame loop
    if (!te_ready) return false;
    if (!te_waiter) te_waiter = xTaskGetCurrentTaskHandle();
    int64_t until = esp_timer_get_time() + timeout_ms * 1000LL;
    while ((int32_t)(te_n - n) < 0) {
        int64_t left = until - esp_timer_get_time();
        if (left <= 0) return false;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(left / 1000 + 1));
    }
    return true;
}

int board_te_period_us(void) { return te_period; }

static void cmd_drag(const char *a, const char *b);
static void cmd_tap(const char *a, const char *b);
static void cmd_in(const char *a, const char *b);

static void display_new(void)
{
    char v[8] = "";
    board_pclk_mhz = settings_get("pclk", v, sizeof v) ? atoi(v) : 40;
    if (board_pclk_mhz < 10 || board_pclk_mhz > 80) board_pclk_mhz = 40;
    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(BSP_LCD_PCLK, BSP_LCD_DATA0, BSP_LCD_DATA1, BSP_LCD_DATA2,
                                                              BSP_LCD_DATA3, BSP_LCD_H_RES * 8 * 2);
    ESP_ERROR_CHECK(spi_bus_initialize(BSP_LCD_SPI_NUM, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t ioc = CO5300_PANEL_IO_QSPI_CONFIG(BSP_LCD_CS, NULL, NULL);
    ioc.pclk_hz = board_pclk_mhz * 1000 * 1000;
    ioc.trans_queue_depth = 10;
    co5300_vendor_config_t vc = { .init_cmds = init_cmds, .init_cmds_size = sizeof init_cmds / sizeof init_cmds[0],
                                  .flags = { .use_qspi_interface = 1 } };
    // the panel IO: qspi_io.c (the bus held, one polled transaction a command) unless the setting "pio" is "idf"
    // (ESP-IDF's) or "queue" (qspi_io queued), for measuring
    char pio[8] = "";
    settings_get("pio", pio, sizeof pio);
    if (!strcmp(pio, "idf")) ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_SPI_NUM, &ioc, &io));
    else { ESP_ERROR_CHECK(qspi_io_new(BSP_LCD_SPI_NUM, BSP_LCD_CS, ioc.pclk_hz, !strcmp(pio, "queue"), &io)); ownIo = true; }
    ESP_LOGI(TAG, "panel IO: %s", pio[0] ? pio : "polled, short commands direct");
    const esp_lcd_panel_dev_config_t pc = { .reset_gpio_num = BSP_LCD_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
                                            .bits_per_pixel = 16, .vendor_config = &vc };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(io, &pc, &panel));
    esp_lcd_panel_set_gap(panel, 0x06, 0);
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_disp_on_off(panel, true);
    if (strcmp(pio, "idf") && strcmp(pio, "queue") && strcmp(pio, "polled")) qspi_io_direct(io, true);   // "polled": without
    ESP_LOGI(TAG, "panel QSPI at %d MHz", board_pclk_mhz);
}

/// The first thing at every boot (fig_run's first line): the AXP2101's 10 s PWR power-off on, before NVS, the store,
/// the core dump, the display or any app, so a hang anywhere after any reset can be turned off by holding the top
/// button. Its own probe and registers only; pmu_init (board_init) repeats it and keeps the handle.
void board_pmu_guard(void)
{
    if (bsp_i2c_init() != ESP_OK) { ESP_LOGE(TAG, "PMU guard: no I2C"); return; }
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (i2c_master_probe(bus, 0x34, 50) != ESP_OK) { ESP_LOGW(TAG, "PMU guard: no AXP2101"); return; }
    i2c_master_dev_handle_t d;
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x34, .scl_speed_hz = 400000 };
    if (i2c_master_bus_add_device(bus, &cfg, &d) != ESP_OK) return;
    uint8_t v = 0, now = 0;
    reg_read(d, 0x27, &v, 1); reg_write(d, 0x27, (v & ~0x0C) | 0x0C);     // OFFLEVEL 10 s
    reg_read(d, 0x22, &v, 1); reg_write(d, 0x22, v | 0x02);                // PWRON > OFFLEVEL powers off
    reg_read(d, 0x22, &now, 1);
    i2c_master_bus_rm_device(d);
    ESP_LOGI(TAG, "PMU guard: the 10 s power-off %s at boot (REG 22H 0x%02x -> 0x%02x)", now & 0x02 ? "on" : "NOT on", v, now);
}

void board_init(void)
{
    ESP_ERROR_CHECK(bsp_i2c_init());
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();

    // The BSP's draw buffers live in PSRAM and each flush from them needs a 46 KB internal bounce buffer, which can't
    // be had once Wi-Fi is up (Muse SDK). So only the panel comes from the BSP; gfx.c sends from its own small
    // internal bands.
    display_new();
    board_brightness(100);
    te_init();

    const bsp_display_cfg_t tcfg = { .touch_flags = { .mirror_x = 1, .mirror_y = 1 } };
    if (bsp_touch_new(&tcfg, &tp) != ESP_OK) { ESP_LOGW(TAG, "no touch"); tp = NULL; }
#if TE_RAW_ISR
    gpio_intr_disable(BSP_LCD_TOUCH_INT);                    // its interrupt has no reader (touch is polled)
    gpio_set_intr_type(BSP_LCD_TOUCH_INT, GPIO_INTR_DISABLE);
#endif

    gpio_config_t g = { .pin_bit_mask = BIT64(PWR_GPIO) | BIT64(BOOT_GPIO), .mode = GPIO_MODE_INPUT };
    gpio_config(&g);
    gpio_set_pull_mode(BOOT_GPIO, GPIO_PULLUP_ONLY);

    wake_init();
    imu_init(bus);
    pmu_init(bus);
    fig_console_add("drag", cmd_drag);
    fig_console_add("tap", cmd_tap);
    fig_console_add("in", cmd_in);
    extern void perf_register(void);
    perf_register();

    spk = bsp_audio_codec_speaker_init();
    mic = bsp_audio_codec_microphone_init();
    if (!spk || !mic) ESP_LOGE(TAG, "audio codecs missing");
}

static void pmu_longpress_on(void) { board_pmu_longpress(true); }
void board_pmu_longpress(bool on)
{
    uint8_t v = 0, now = 0xFF;
    if (!pmu || reg_read(pmu, 0x22, &v, 1) != ESP_OK) return;
    reg_write(pmu, 0x22, on ? (v | 0x02) : (v & ~0x02));
    reg_read(pmu, 0x22, &now, 1);
    ESP_LOGI(TAG, "AXP2101 PWR long-press (10 s) power-off %s (REG 22H 0x%02x -> 0x%02x)", now & 0x02 ? "on" : "off", v, now);
}

void board_power_off(void)
{
    ESP_LOGW(TAG, "power off (AXP2101)");
    vTaskDelay(pdMS_TO_TICKS(50));                     // the log line out first
    if (pmu) {
        uint8_t v = 0;
        if (reg_read(pmu, 0x10, &v, 1) == ESP_OK) reg_write(pmu, 0x10, v | 0x01);   // REG 10H bit 0: software power-off
        else ESP_LOGE(TAG, "power off: REG 10H unreadable, nothing written");
    }
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGW(TAG, "still on after the power-off (USB power holds the rails up?)");
}

esp_lcd_panel_handle_t board_lcd(void) { return panel; }
void board_lcd_sync(void) { esp_lcd_panel_io_tx_param(io, (0x02 << 24) | (0x00 << 8), NULL, 0); }   // a QSPI NOP
void *board_i2c(void) { return bsp_i2c_get_handle(); }
const char *board_name(void) { return "Waveshare ESP32-S3 Touch AMOLED 1.75\""; }
uint32_t board_caps(void)
{
    uint32_t c = BOARD_CAP_TOUCH | BOARD_CAP_TOP | BOARD_CAP_BOTTOM | BOARD_CAP_TE | BOARD_CAP_EMISSIVE;
    if (imu) c |= BOARD_CAP_IMU;
    if (spk) c |= BOARD_CAP_SPEAKER;
    if (mic) c |= BOARD_CAP_MIC;
    if (pmu) c |= BOARD_CAP_BATTERY | BOARD_CAP_POWER_OFF;
    return c;
}
int board_knob_take(void) { return 0; }
bool board_knob_pressed(void) { return false; }
int board_led_count(void) { return 0; }
void board_leds(const uint8_t *rgb, int n) { (void)rgb; (void)n; }
esp_lcd_panel_io_handle_t board_lcd_io(void) { return io; }

void board_brightness(int pct)
{
    uint8_t level = pct * 255 / 100;
    esp_lcd_panel_io_tx_param(io, (0x02 << 24) | (0x51 << 8), &level, 1);   // CO5300 "write display brightness"
}

void board_screen(bool on)
{
    // plain SLPIN/SLPOUT: the driver's own sleep also enters deep standby, whose wake pulses the reset line it
    // shares with touch (Muse SDK). Asleep, the SPI bus is let go (holding it holds the APB clock: no light sleep) and
    // the TE line's interrupt is off (no refresh edges to wake the frame loop for).
    if (on && ownIo) qspi_io_hold(io, true);
    esp_lcd_panel_io_tx_param(io, (0x02 << 24) | ((on ? 0x11 : 0x10) << 8), NULL, 0);
    if (!on && ownIo) qspi_io_hold(io, false);
    if (te_ready) { if (on) gpio_intr_enable(TE_GPIO); else gpio_intr_disable(TE_GPIO); }
}

// Input played from the console (the developer kit's board driver: `bin/figos dev --target board …`; real input is
// untouched and wins nothing over it). Panel pixels, seconds. The vocabulary is the simulator's (tools/host):
//   in tap X Y [S]             a finger for S (0.1)          in hold X Y [S]     the same, 1 s by default
//   in drag X0 Y0 X1 Y1 S      a finger moving, resting 50 ms at the end, then lifted
//   in swipe up|down|left|right|back                        across the middle in 0.25 s (back: from the left edge)
//   in down X Y, in move X Y, in up                         a finger by hand
//   in button top|bottom down|up|press|hold|double          press 80 ms; hold 800 ms; double: two presses 120 ms apart
// The old "tap x y" and "drag x0 y0 x1 y1 secs" stay (perf measurements use them).
static volatile int64_t inj_t0, inj_us;
static volatile int inj_xy[4];
static volatile bool inj_held;                // in down/move: the finger stays until in up
static volatile bool inj_wait;                // a gesture queued: its clock starts at the frame that first reads it
static void inj_touch(int x0, int y0, int x1, int y1, float secs)
{
    inj_held = false;
    inj_xy[0] = x0; inj_xy[1] = y0; inj_xy[2] = x1; inj_xy[3] = y1;
    inj_us = (int64_t)(secs * 1e6f); inj_t0 = 0; inj_wait = true;
}
static void cmd_drag(const char *a, const char *b)
{
    int x0, y0, x1, y1; float secs = 0.3f;
    if (!a || !b || sscanf(b, "%d %d %d %f", &y0, &x1, &y1, &secs) < 3) { printf("@ERR drag x0 y0 x1 y1 [secs]\n"); return; }
    x0 = atoi(a);
    inj_touch(x0, y0, x1, y1, secs);
    printf("@OK drag\n");
}
static void cmd_tap(const char *a, const char *b)
{
    if (!a || !b) { printf("@ERR tap x y\n"); return; }
    inj_touch(atoi(a), atoi(b), atoi(a), atoi(b), 0.06f);
    printf("@OK tap\n");
}

// buttons: up to three scripted presses each (start, end in us)
static volatile int64_t btn_iv[2][3][2];
static bool inj_button(int b)
{
    int64_t t = esp_timer_get_time();
    for (int i = 0; i < 3; i++) if (btn_iv[b][i][1] && t >= btn_iv[b][i][0] && t < btn_iv[b][i][1]) return true;
    return false;
}
static volatile bool btn_down[2];             // in button X down: held until in button X up

/// Console input queued or being played (the frame loop polls rather than waits for a line to go active).
static bool injecting(void)
{
    if (inj_held || inj_wait || inj_t0 || btn_down[0] || btn_down[1]) return true;
    int64_t t = esp_timer_get_time();
    for (int b = 0; b < 2; b++) for (int i = 0; i < 3; i++) if (btn_iv[b][i][1] && t < btn_iv[b][i][1]) return true;
    return false;
}

/// Coordinates to the panel (0…465) and seconds to 0…60; false for anything not finite.
static bool in_ok(float *f, int n, int secs_at)
{
    for (int i = 0; i < n; i++) {
        if (!isfinite(f[i])) return false;
        float hi = i == secs_at ? 60 : FIG_W - 1;
        if (f[i] < 0) f[i] = 0;
        if (f[i] > hi) f[i] = hi;
    }
    return true;
}

static void cmd_in(const char *a, const char *rest)
{
    char w[4][16] = { "", "", "", "" };
    float f[5] = { 0 };
    const char *r = rest ? rest : "";
    if (!a) { printf("@ERR in tap|hold|drag|swipe|down|move|up|button …\n"); return; }
    if (!strcmp(a, "tap") || !strcmp(a, "hold")) {
        int n = sscanf(r, "%f %f %f", &f[0], &f[1], &f[2]);
        if (n < 2 || !in_ok(f, n, 2)) { printf("@ERR in %s X Y [S]\n", a); return; }
        inj_touch((int)f[0], (int)f[1], (int)f[0], (int)f[1], n == 3 ? f[2] : a[0] == 't' ? 0.1f : 1.0f);
    } else if (!strcmp(a, "drag")) {
        if (sscanf(r, "%f %f %f %f %f", &f[0], &f[1], &f[2], &f[3], &f[4]) != 5 || !in_ok(f, 5, 4)) { printf("@ERR in drag X0 Y0 X1 Y1 S\n"); return; }
        inj_touch((int)f[0], (int)f[1], (int)f[2], (int)f[3], f[4]);
    } else if (!strcmp(a, "swipe")) {
        static const struct { const char *d; int x0, y0, x1, y1; } S[] = {
            { "up", 233, 380, 233, 100 }, { "down", 233, 100, 233, 380 }, { "left", 380, 233, 100, 233 },
            { "right", 100, 233, 380, 233 }, { "back", 12, 233, 400, 233 } };
        sscanf(r, "%15s", w[0]);
        int k = -1;
        for (int i = 0; i < 5; i++) if (!strcmp(w[0], S[i].d)) k = i;
        if (k < 0) { printf("@ERR in swipe up|down|left|right|back\n"); return; }
        inj_touch(S[k].x0, S[k].y0, S[k].x1, S[k].y1, 0.25f);
    } else if (!strcmp(a, "down") || !strcmp(a, "move")) {
        if (sscanf(r, "%f %f", &f[0], &f[1]) != 2 || !in_ok(f, 2, -1)) { printf("@ERR in %s X Y\n", a); return; }
        inj_xy[0] = inj_xy[2] = (int)f[0]; inj_xy[1] = inj_xy[3] = (int)f[1];
        inj_held = true; inj_wait = false; inj_t0 = esp_timer_get_time(); inj_us = 0;
    } else if (!strcmp(a, "up")) {
        inj_held = false; inj_t0 = 0; inj_wait = false;
    } else if (!strcmp(a, "button")) {
        sscanf(r, "%15s %15s", w[0], w[1]);
        int b = !strcmp(w[0], "top") ? 0 : !strcmp(w[0], "bottom") ? 1 : -1;
        if (b < 0 || !w[1][0]) { printf("@ERR in button top|bottom down|up|press|hold|double\n"); return; }
        int64_t t = esp_timer_get_time() + 20000;
        memset((void *)btn_iv[b], 0, sizeof btn_iv[b]);
        if (!strcmp(w[1], "down")) btn_down[b] = true;
        else if (!strcmp(w[1], "up")) btn_down[b] = false;
        else if (!strcmp(w[1], "press")) { btn_iv[b][0][0] = t; btn_iv[b][0][1] = t + 80000; }
        else if (!strcmp(w[1], "hold")) { btn_iv[b][0][0] = t; btn_iv[b][0][1] = t + 800000; }
        else if (!strcmp(w[1], "double")) { btn_iv[b][0][0] = t; btn_iv[b][0][1] = t + 80000; btn_iv[b][1][0] = t + 200000; btn_iv[b][1][1] = t + 280000; }
        else { printf("@ERR in button top|bottom down|up|press|hold|double\n"); return; }
    } else { printf("@ERR in: unknown %s\n", a); return; }
    printf("@OK in %s\n", a);
}

bool board_touch(int *x, int *y)
{
    if (inj_held) { *x = inj_xy[0]; *y = inj_xy[1]; return true; }
    // a queued gesture starts where the frame loop first sees it, so its first sample is its start point (it used to
    // start when the command arrived: on a slow frame the first sample was already part-way and a swipe fell short)
    if (inj_wait) { inj_wait = false; inj_t0 = esp_timer_get_time(); *x = inj_xy[0]; *y = inj_xy[1]; return true; }
    if (inj_t0) {
        int64_t t = esp_timer_get_time() - inj_t0;
        bool moves = inj_xy[0] != inj_xy[2] || inj_xy[1] != inj_xy[3];
        // a tap or hold rests 50 ms at the end; a swipe lifts while moving, as a finger does (its fling counts)
        if (t <= inj_us + (moves ? 0 : 50000)) {
            float k = inj_us ? (float)(t < inj_us ? t : inj_us) / inj_us : 1;
            *x = inj_xy[0] + (int)((inj_xy[2] - inj_xy[0]) * k); *y = inj_xy[1] + (int)((inj_xy[3] - inj_xy[1]) * k);
            return true;
        }
        inj_t0 = 0;
        return false;
    }
    if (!tp) return false;
    esp_lcd_touch_read_data(tp);
    esp_lcd_touch_point_data_t p[1];
    uint8_t n = 0;
    if (esp_lcd_touch_get_data(tp, p, &n, 1) != ESP_OK || n == 0) return false;
    *x = p[0].x; *y = p[0].y;
    return true;
}

bool board_top(void)
{
    // held from switching the board on: not a press until it has been let go once (Muse SDK)
    static bool armed;
    bool down = gpio_get_level(PWR_GPIO) == 1;
    if (!down) armed = true;
    return (armed && down) || btn_down[0] || inj_button(0);
}
bool board_bottom(void) { return gpio_get_level(BOOT_GPIO) == 0 || btn_down[1] || inj_button(1); }

bool board_accel(float *ax, float *ay, float *az)
{
    if (!imu) return false;
    uint8_t b[6];
    if (reg_read(imu, 0x35, b, 6) != ESP_OK) return false;
    const float k = 4.0f / 32768.0f;
    *ax = (int16_t)(b[0] | b[1] << 8) * k;
    *ay = (int16_t)(b[2] | b[3] << 8) * k;
    *az = (int16_t)(b[4] | b[5] << 8) * k;
    return true;
}

bool board_imu_read(float a[3], float g[3])
{
    if (!imu) return false;
    uint8_t b[12];
    if (reg_read(imu, 0x35, b, 12) != ESP_OK) return false;
    const float ka = 4.0f / 32768.0f, kg = 2048.0f / 32768.0f;
    for (int i = 0; i < 3; i++) {
        a[i] = (int16_t)(b[2 * i] | b[2 * i + 1] << 8) * ka;
        g[i] = (int16_t)(b[6 + 2 * i] | b[7 + 2 * i] << 8) * kg;
    }
    return true;
}

void board_imu_power(bool on)
{
    if (!imu) return;
    // CTRL5: the chip's own low-pass filters on (mode 3: 13.37 % of the ODR) for both; CTRL7: accel + gyro on, or off
    if (on) reg_write(imu, 0x06, 0x77);
    reg_write(imu, 0x08, on ? 0x03 : 0x00);
}

bool board_imu_present(void) { return imu != NULL; }

int board_battery(bool *usb, bool *charging)
{
    if (charging) *charging = false;
    if (!pmu) { if (usb) *usb = true; return -1; }
    uint8_t st = 0, st2 = 0, pct = 0;
    reg_read(pmu, 0x00, &st, 1);
    reg_read(pmu, 0x01, &st2, 1);
    if (usb) *usb = st & 0x20;                        // VBUS good
    if (charging) *charging = (st & 0x08) && ((st2 >> 5) & 3) == 1;
    if (!(st & 0x08)) return -1;                      // no battery
    reg_read(pmu, 0xA4, &pct, 1);
    return pct <= 100 ? pct : -1;
}

int board_battery_mv(void)
{
    uint8_t b[2];
    if (!pmu || reg_read(pmu, 0x34, b, 2) != ESP_OK) return 0;   // REG 34H/35H: VBAT, 14 bits, 1 mV a step
    return ((b[0] & 0x3F) << 8) | b[1];
}

esp_codec_dev_handle_t board_speaker(void) { return spk; }
esp_codec_dev_handle_t board_mic(void) { return mic; }
