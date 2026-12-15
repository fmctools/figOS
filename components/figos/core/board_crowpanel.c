// The Elecrow CrowPanel 1.28" HMI ESP32 Rotary Display (FIGOS_BOARD=crowpanel-1.28): an ESP32-S3R8, a round 240 px
// GC9A01 IPS panel on SPI, a CST816D touch controller, a knob (a 15-pulse quadrature encoder, and the whole knob a push
// button) and five WS2812 LEDs. No motion sensor, speaker, mics, battery chip or RTC (Elecrow's schematic, V1.0).
//
// Pins and the panel's setup are Elecrow's factory sketch (RotaryScreen_1_28.ino) and schematic:
//   GPIO1  high: the LCD-3.3 rail (the panel, its backlight, the touch chip's pull-ups) — before anything else
//   GPIO2  high: 5 V to the external UART/I2C headers (left off: nothing of figOS's is there)
//   GPIO40 the green power LED, lit when low (off: the ring of LEDs is the device's light)
//   GC9A01 SPI2: SCLK 10, MOSI 11, DC 3, CS 9, RST 14; MADCTL BGR, colours inverted; backlight GPIO46 (high: on, PWM)
//   CST816D I2C 0x15 on SDA 6, SCL 7; INT 5, RST 13
//   knob A 45, B 42 (external pull-ups); its press GPIO41 (low); BOOT GPIO0 (low); LEDs GPIO48, GRB
#include "fig_os.h"
#include "board.h"
#include "gfx.h"
#include "settings.h"
#include "console.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/pulse_cnt.h"
#include "driver/spi_master.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_sleep.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
#include "led_strip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "board";

#define PIN_RAIL_LCD GPIO_NUM_1
#define PIN_PWR_LED GPIO_NUM_40
#define PIN_SCLK GPIO_NUM_10
#define PIN_MOSI GPIO_NUM_11
#define PIN_DC GPIO_NUM_3
#define PIN_CS GPIO_NUM_9
#define PIN_RST GPIO_NUM_14
#define PIN_BL GPIO_NUM_46
#define PIN_TP_SDA GPIO_NUM_6
#define PIN_TP_SCL GPIO_NUM_7
#define PIN_TP_INT GPIO_NUM_5
#define PIN_TP_RST GPIO_NUM_13
#define PIN_KNOB_A GPIO_NUM_45
#define PIN_KNOB_B GPIO_NUM_42
#define PIN_KNOB_SW GPIO_NUM_41
#define PIN_BOOT GPIO_NUM_0
#define PIN_LEDS GPIO_NUM_48
#define NLEDS 5

int board_pclk_mhz;
int64_t qspi_us_issue, qspi_us_wait;     // (gfx.c's frame log reads them: the Waveshare panel link's counters)

static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t io;
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t tp;
static pcnt_unit_handle_t knob;
static led_strip_handle_t strip;
static int knobCpd = 4;                  // quadrature edges a detent: 4 on the units seen (Elecrow's sketch too; 2 made every
                                         // click two steps), and checked on the hardware as it's used (knob_learn)
static bool knobCpdSet;                  // the setting "knob.cpd" says it: not learnt
static int knobDir = 1;                  // +1: clockwise is positive (setting "knob.dir" -1 turns it round)
static int knobLast;                     // the count already handed out as detents
static bool tpMx, tpMy;                  // the touch mirrored (settings tp.mx, tp.my)

// ----- the panel -----

static void panel_new(void)
{
    char v[8] = "";
    board_pclk_mhz = settings_get("pclk", v, sizeof v) ? atoi(v) : 80;
    if (board_pclk_mhz < 10 || board_pclk_mhz > 80) board_pclk_mhz = 80;
    const spi_bus_config_t bc = { .sclk_io_num = PIN_SCLK, .mosi_io_num = PIN_MOSI, .miso_io_num = -1,
                                  .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = FIG_W * 8 * 2 + 16 };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bc, SPI_DMA_CH_AUTO));
    const esp_lcd_panel_io_spi_config_t ioc = { .dc_gpio_num = PIN_DC, .cs_gpio_num = PIN_CS,
                                                .pclk_hz = board_pclk_mhz * 1000 * 1000, .lcd_cmd_bits = 8,
                                                .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 10 };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &ioc, &io));
    const esp_lcd_panel_dev_config_t pc = { .reset_gpio_num = PIN_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
                                            .bits_per_pixel = 16 };
    ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(io, &pc, &panel));
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_invert_color(panel, true);
    // the glass shows the panel's memory mirrored left to right with MADCTL 0x08 (seen on the board, 2026-11-08: text
    // read backwards): MX on. Setting "lcd.mx" 0 turns it off for a panel that differs.
    char mv[4] = "";
    bool mx = !(settings_get("lcd.mx", mv, sizeof mv) && mv[0] == '0');
    esp_lcd_panel_mirror(panel, mx, false);
    esp_lcd_panel_swap_xy(panel, false);
    // black before the backlight comes on (the panel's memory holds noise after power-up)
    static uint16_t row[FIG_W];
    memset(row, 0, sizeof row);
    for (int y = 0; y < FIG_H; y++) esp_lcd_panel_draw_bitmap(panel, 0, y, FIG_W, y + 1, row);
    board_lcd_sync();
    esp_lcd_panel_disp_on_off(panel, true);
    ESP_LOGI(TAG, "GC9A01 on SPI at %d MHz", board_pclk_mhz);
}

static void backlight_init(void)
{
    const ledc_timer_config_t t = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                                    .timer_num = LEDC_TIMER_0, .freq_hz = 20000, .clk_cfg = LEDC_AUTO_CLK };
    ledc_timer_config(&t);
    const ledc_channel_config_t c = { .gpio_num = PIN_BL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
                                      .timer_sel = LEDC_TIMER_0, .duty = 0, .hpoint = 0 };
    ledc_channel_config(&c);
}

static int blPct = 100;
static bool screenOn = true;
static void backlight_apply(void)
{
    // perceived brightness: a gamma of 2.2 on the duty, never quite off while the screen is on
    float k = screenOn ? powf(blPct / 100.0f, 2.2f) : 0;
    int duty = screenOn ? (int)(k * 1023 + 0.5f) : 0;
    if (screenOn && duty < 6) duty = 6;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

esp_lcd_panel_handle_t board_lcd(void) { return panel; }
esp_lcd_panel_io_handle_t board_lcd_io(void) { return io; }
// a plain command waits for every queued colour transfer before it goes (esp_lcd's SPI IO): the last band has gone
void board_lcd_sync(void) { esp_lcd_panel_io_tx_param(io, 0x00, NULL, 0); }
void board_brightness(int pct) { blPct = pct < 1 ? 1 : pct > 100 ? 100 : pct; backlight_apply(); }
void board_screen(bool on)
{
    if (on == screenOn) return;
    // dark first, then the panel to sleep (and awake, then the light): no flash of the old frame
    if (!on) { screenOn = false; backlight_apply(); }
    esp_lcd_panel_io_tx_param(io, on ? 0x11 : 0x10, NULL, 0);
    if (on) { vTaskDelay(pdMS_TO_TICKS(5)); screenOn = true; backlight_apply(); }
}

// no tearing-effect line on this board: the frame loop runs on its own clock (os.c)
uint32_t board_te_count(int64_t *t_rise) { if (t_rise) *t_rise = 0; return 0; }
bool board_te_wait(int waiter, uint32_t n, int timeout_ms) { (void)waiter; (void)n; (void)timeout_ms; return false; }
int board_te_period_us(void) { return 0; }

// ----- touch: the CST816D -----

static void touch_init(void)
{
    const i2c_master_bus_config_t bc = { .i2c_port = I2C_NUM_0, .sda_io_num = PIN_TP_SDA, .scl_io_num = PIN_TP_SCL,
                                         .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                         .flags.enable_internal_pullup = true };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &bus));
    // Elecrow's begin(): INT pulsed as an output, then the reset, 300 ms, and auto-sleep off (0xFE = 0xFF)
    gpio_config_t g = { .pin_bit_mask = BIT64(PIN_TP_INT) | BIT64(PIN_TP_RST), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&g);
    gpio_set_level(PIN_TP_INT, 1); vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_level(PIN_TP_INT, 0); vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_level(PIN_TP_RST, 0); vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_TP_RST, 1); vTaskDelay(pdMS_TO_TICKS(300));
    gpio_config_t in = { .pin_bit_mask = BIT64(PIN_TP_INT), .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&in);
    char v[4] = "";
    tpMx = settings_get("tp.mx", v, sizeof v) && v[0] == '1';
    tpMy = settings_get("tp.my", v, sizeof v) && v[0] == '1';
    if (i2c_master_probe(bus, 0x15, 50) != ESP_OK) { ESP_LOGW(TAG, "no CST816D at 0x15"); return; }
    const i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x15, .scl_speed_hz = 400000 };
    i2c_master_bus_add_device(bus, &dc, &tp);
    uint8_t m[2] = { 0xFE, 0xFF };
    i2c_master_transmit(tp, m, 2, 50);
    uint8_t reg = 0xA7, id = 0;
    i2c_master_transmit_receive(tp, &reg, 1, &id, 1, 50);
    ESP_LOGI(TAG, "CST816D at 0x15, chip id 0x%02x", id);
}

static bool touch_read(int *x, int *y)
{
    if (!tp) return false;
    uint8_t reg = 0x02, d[5];
    if (i2c_master_transmit_receive(tp, &reg, 1, d, 5, 20) != ESP_OK) return false;
    if ((d[0] & 0x0F) == 0) return false;
    int tx = ((d[1] & 0x0F) << 8) | d[2], ty = ((d[3] & 0x0F) << 8) | d[4];
    if (tx >= FIG_W) tx = FIG_W - 1;
    if (ty >= FIG_H) ty = FIG_H - 1;
    if (tpMx) tx = FIG_W - 1 - tx;                  // settings "tp.mx" / "tp.my" 1: the touch mirrored to match the glass
    if (tpMy) ty = FIG_H - 1 - ty;
    *x = tx; *y = ty;
    return true;
}

// ----- the knob: PCNT in full quadrature (4 edges a cycle), glitch-filtered -----

static void knob_init(void)
{
    char v[8] = "";
    if (settings_get("knob.cpd", v, sizeof v) && atoi(v) >= 1 && atoi(v) <= 8) { knobCpd = atoi(v); knobCpdSet = true; }
    if (settings_get("knob.dir", v, sizeof v) && atoi(v) == -1) knobDir = -1;
    const pcnt_unit_config_t uc = { .high_limit = 30000, .low_limit = -30000, .flags.accum_count = 1 };
    if (pcnt_new_unit(&uc, &knob) != ESP_OK) { ESP_LOGW(TAG, "no PCNT unit for the knob"); knob = NULL; return; }
    const pcnt_glitch_filter_config_t fc = { .max_glitch_ns = 1000 };
    pcnt_unit_set_glitch_filter(knob, &fc);
    pcnt_channel_handle_t a, b;
    const pcnt_chan_config_t ca = { .edge_gpio_num = PIN_KNOB_A, .level_gpio_num = PIN_KNOB_B };
    const pcnt_chan_config_t cb = { .edge_gpio_num = PIN_KNOB_B, .level_gpio_num = PIN_KNOB_A };
    pcnt_new_channel(knob, &ca, &a);
    pcnt_new_channel(knob, &cb, &b);
    pcnt_channel_set_edge_action(a, PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(a, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_channel_set_edge_action(b, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(b, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_unit_add_watch_point(knob, 30000);
    pcnt_unit_add_watch_point(knob, -30000);
    pcnt_unit_enable(knob);
    pcnt_unit_clear_count(knob);
    pcnt_unit_start(knob);
    // (pulse_cnt's GPIO setup leaves the inputs as they are: the board's 10k pull-ups hold them)
    gpio_config_t g = { .pin_bit_mask = BIT64(PIN_KNOB_SW) | BIT64(PIN_BOOT), .mode = GPIO_MODE_INPUT,
                        .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&g);
}

static int knob_count(void)
{
    int c = 0;
    if (knob) pcnt_unit_get_count(knob, &c);
    return c;
}

// knob.raw: the console's `knob` prints the count (finding counts per detent and the direction on a new board)
static volatile int injKnob;
// The edges a detent, learnt from where the knob comes to rest: a detented encoder always rests at the same place in
// its 4-edge cycle when a click is 4 edges, and at two places half a cycle apart, about as often each, when it's 2.
// After 12 rests it knows, says so in the log and keeps it (setting "knob.cpd"), so another batch of the part needs no
// setting. A finger can hold a 4-edge knob between two clicks (a slow turn in Orbit): one such rest in four once made
// it decide 2 and every click two steps (2026-11-08), so 2 needs the two places a third of the rests each at least.
static void knob_learn(int c)
{
    static int last = 0x7fffffff, rests, at[2];
    static int64_t since;
    int64_t t = esp_timer_get_time();
    if (c != last) { last = c; since = t; return; }
    if (t - since < 300000 || since < 0) return;          // at rest 0.3 s: once
    since = -1;
    int r = ((c % 4) + 4) % 4;
    if (r & 1) return;                                    // (between edges of a cycle: not a detent)
    at[r / 2]++; rests++;
    if (knobCpdSet || rests < 12) return;
    int fewer = at[0] < at[1] ? at[0] : at[1];
    int want = fewer * 3 >= rests ? 2 : fewer * 6 <= rests ? 4 : 0;
    if (!want) return;                                    // (unclear: more rests)
    knobCpdSet = true;
    if (want != knobCpd) {
        knobCpd = want; knobLast = c;
        char v[4]; snprintf(v, sizeof v, "%d", want); settings_set("knob.cpd", v);
    }
    ESP_LOGI(TAG, "knob: %d edges a detent (learnt from %d rests)", knobCpd, rests);
}

int board_knob_take(void)
{
    int c = knob_count(), d = 0;
    knob_learn(c);
    // whole detents only, rounded toward the rest position (half a detent of play before it counts)
    int diff = c - knobLast;
    if (diff >= knobCpd - knobCpd / 4 || diff <= -(knobCpd - knobCpd / 4)) {
        d = (diff + (diff > 0 ? knobCpd / 2 : -knobCpd / 2)) / knobCpd;
        knobLast += d * knobCpd;
    }
    int inj = injKnob;
    if (inj) { injKnob = 0; d += inj; }
    return d * knobDir;
}

static volatile int64_t injPressUntil;
static volatile bool injDown;
bool board_knob_pressed(void)
{
    return gpio_get_level(PIN_KNOB_SW) == 0 || injDown || esp_timer_get_time() < injPressUntil;
}

// ----- the LEDs -----

static void leds_init(void)
{
    const led_strip_config_t sc = { .strip_gpio_num = PIN_LEDS, .max_leds = NLEDS, .led_model = LED_MODEL_WS2812,
                                    .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB };
    const led_strip_rmt_config_t rc = { .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10 * 1000 * 1000,
                                        .mem_block_symbols = 144, .flags.with_dma = false };
    // 144 symbols (three of the RMT's 48-symbol blocks): the whole frame (5 × 24 bits + the reset) in the channel's memory
    // at once. With 48 the driver refilled it from an interrupt mid-frame; Wi-Fi or a flash write delayed that, the bits
    // came out wrong and the lights showed colours nobody sent (blinking, one stuck blue: 2026-11-09)
    if (led_strip_new_rmt_device(&sc, &rc, &strip) != ESP_OK) { ESP_LOGW(TAG, "no LEDs"); strip = NULL; return; }
    led_strip_clear(strip);
}

int board_led_count(void) { return strip ? NLEDS : 0; }
static uint8_t last[3 * NLEDS];
static bool sent;
// leds: what the five LEDs show now (RGB, as sent)
static void cmd_leds(const char *a, const char *b)
{
    printf("@OK leds");
    for (int i = 0; i < NLEDS; i++) printf(" %02x%02x%02x", last[3 * i], last[3 * i + 1], last[3 * i + 2]);
    printf("\n");
}
void board_leds(const uint8_t *rgb, int n)
{
    if (!strip) return;
    if (n > NLEDS) n = NLEDS;
    if (sent && !memcmp(last, rgb, 3 * n)) return;          // unchanged: nothing on the wire
    for (int i = 0; i < n; i++) led_strip_set_pixel(strip, i, rgb[3 * i], rgb[3 * i + 1], rgb[3 * i + 2]);
    led_strip_refresh(strip);
    memcpy(last, rgb, 3 * n); sent = true;
}

// ----- the console: `knob` (the raw count), `in knob +N|press|hold|down|up` -----

static void cmd_knob(const char *a, const char *b)
{
    printf("@OK knob count %d, %d edges a detent, direction %+d\n", knob_count(), knobCpd, knobDir);
}

// Console input (the developer kit: bin/figos dev --target board …), the Waveshare board's vocabulary: in tap X Y [S],
// in hold, in drag X0 Y0 X1 Y1 S, in swipe DIR, in down/move/up, in button top|bottom …, and in knob +N|-N|press|…
// Coordinates are panel pixels (0…239).
static volatile int64_t inj_t0, inj_us;
static volatile int inj_xy[4];
static volatile bool inj_held, inj_wait;
static volatile int64_t btnIv[2][3][2];
static volatile bool btnDown[2];
static void inj_touch(int x0, int y0, int x1, int y1, float secs)
{
    inj_held = false;
    inj_xy[0] = x0; inj_xy[1] = y0; inj_xy[2] = x1; inj_xy[3] = y1;
    inj_us = (int64_t)(secs * 1e6f); inj_t0 = 0; inj_wait = true;
}
static bool inj_button(int b)
{
    int64_t t = esp_timer_get_time();
    for (int i = 0; i < 3; i++) if (btnIv[b][i][1] && t >= btnIv[b][i][0] && t < btnIv[b][i][1]) return true;
    return false;
}
static bool injecting(void)
{
    if (inj_held || inj_wait || inj_t0 || btnDown[0] || btnDown[1] || injDown) return true;
    int64_t t = esp_timer_get_time();
    if (t < injPressUntil) return true;
    for (int b = 0; b < 2; b++) for (int i = 0; i < 3; i++) if (btnIv[b][i][1] && t < btnIv[b][i][1]) return true;
    return false;
}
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
    char w[2][16] = { "", "" };
    float f[5] = { 0 };
    const char *r = rest ? rest : "";
    if (!a) { printf("@ERR in tap|hold|drag|swipe|down|move|up|button|knob …\n"); return; }
    if (!strcmp(a, "tap") || !strcmp(a, "hold")) {
        int n = sscanf(r, "%f %f %f", &f[0], &f[1], &f[2]);
        if (n < 2 || !in_ok(f, n, 2)) { printf("@ERR in %s X Y [S]\n", a); return; }
        inj_touch((int)f[0], (int)f[1], (int)f[0], (int)f[1], n == 3 ? f[2] : a[0] == 't' ? 0.1f : 1.0f);
    } else if (!strcmp(a, "drag")) {
        if (sscanf(r, "%f %f %f %f %f", &f[0], &f[1], &f[2], &f[3], &f[4]) != 5 || !in_ok(f, 5, 4)) { printf("@ERR in drag X0 Y0 X1 Y1 S\n"); return; }
        inj_touch((int)f[0], (int)f[1], (int)f[2], (int)f[3], f[4]);
    } else if (!strcmp(a, "swipe")) {
        // across the middle, as the simulator's (466 numbers × 240 / 466)
        static const struct { const char *d; int x0, y0, x1, y1; } S[] = {
            { "up", 120, 196, 120, 52 }, { "down", 120, 52, 120, 196 }, { "left", 196, 120, 52, 120 },
            { "right", 52, 120, 196, 120 }, { "back", 6, 120, 206, 120 } };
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
        memset((void *)btnIv[b], 0, sizeof btnIv[b]);
        if (!strcmp(w[1], "down")) btnDown[b] = true;
        else if (!strcmp(w[1], "up")) btnDown[b] = false;
        else if (!strcmp(w[1], "press")) { btnIv[b][0][0] = t; btnIv[b][0][1] = t + 80000; }
        else if (!strcmp(w[1], "hold")) { btnIv[b][0][0] = t; btnIv[b][0][1] = t + 800000; }
        else if (!strcmp(w[1], "double")) { btnIv[b][0][0] = t; btnIv[b][0][1] = t + 80000; btnIv[b][1][0] = t + 200000; btnIv[b][1][1] = t + 280000; }
        else { printf("@ERR in button top|bottom down|up|press|hold|double\n"); return; }
    } else if (!strcmp(a, "knob")) {
        sscanf(r, "%15s %15s", w[0], w[1]);
        if (w[0][0] == '+' || w[0][0] == '-' || (w[0][0] >= '0' && w[0][0] <= '9')) injKnob += atoi(w[0]) * knobDir;
        else if (!strcmp(w[0], "press")) injPressUntil = esp_timer_get_time() + 80000;
        else if (!strcmp(w[0], "hold")) injPressUntil = esp_timer_get_time() + (int64_t)((w[1][0] ? atof(w[1]) : 0.8) * 1e6);
        else if (!strcmp(w[0], "down")) injDown = true;
        else if (!strcmp(w[0], "up")) injDown = false;
        else { printf("@ERR in knob +N|-N|press|hold [S]|down|up\n"); return; }
    } else { printf("@ERR in: unknown %s\n", a); return; }
    printf("@OK in %s\n", a);
}
static void cmd_tap(const char *a, const char *b)
{
    if (!a || !b) { printf("@ERR tap x y\n"); return; }
    inj_touch(atoi(a), atoi(b), atoi(a), atoi(b), 0.06f);
    printf("@OK tap\n");
}

bool board_touch(int *x, int *y)
{
    if (inj_held) { *x = inj_xy[0]; *y = inj_xy[1]; return true; }
    if (inj_wait) { inj_wait = false; inj_t0 = esp_timer_get_time(); *x = inj_xy[0]; *y = inj_xy[1]; return true; }
    if (inj_t0) {
        int64_t t = esp_timer_get_time() - inj_t0;
        bool moves = inj_xy[0] != inj_xy[2] || inj_xy[1] != inj_xy[3];
        if (t <= inj_us + (moves ? 0 : 50000)) {
            float k = inj_us ? (float)(t < inj_us ? t : inj_us) / inj_us : 1;
            *x = inj_xy[0] + (int)((inj_xy[2] - inj_xy[0]) * k); *y = inj_xy[1] + (int)((inj_xy[3] - inj_xy[1]) * k);
            return true;
        }
        inj_t0 = 0;
        return false;
    }
    return touch_read(x, y);
}

// The input map (design/os/multi-size.md D2): the knob's press is the top button (home and its hold; an app never gets
// .on_top_press on a knob board, sys/os.c); BOOT, on the back, is the bottom button (the launcher, its hold the power menu).
bool board_top(void) { return board_knob_pressed() || btnDown[0] || inj_button(0); }
bool board_bottom(void) { return gpio_get_level(PIN_BOOT) == 0 || btnDown[1] || inj_button(1); }

// ----- what isn't on this board -----

void board_pmu_longpress(bool on) { (void)on; }
void board_pmu_guard(void) {}
void board_power_off(void) { ESP_LOGW(TAG, "power off: no power switch on this board (it runs while it has 5 V)"); }
bool board_accel(float *ax, float *ay, float *az) { (void)ax; (void)ay; (void)az; return false; }
bool board_imu_read(float a[3], float g[3]) { (void)a; (void)g; return false; }
void board_imu_power(bool on) { (void)on; }
bool board_imu_present(void) { return false; }
int board_battery(bool *usb, bool *charging) { if (usb) *usb = true; if (charging) *charging = false; return -1; }
int board_battery_mv(void) { return 0; }
esp_codec_dev_handle_t board_speaker(void) { return NULL; }
esp_codec_dev_handle_t board_mic(void) { return NULL; }
void *board_i2c(void) { return bus; }
const char *board_name(void) { return "Elecrow CrowPanel 1.28\" Rotary Display"; }
uint32_t board_caps(void)
{
    uint32_t c = BOARD_CAP_KNOB | BOARD_CAP_BOTTOM;
    if (tp) c |= BOARD_CAP_TOUCH;
    if (strip) c |= BOARD_CAP_LEDS;
    return c;
}

// ----- the screen off: what wakes the frame loop (pm.c) -----
// The knob's press, BOOT, the touch chip's INT (low while it has a report) and the knob's A line (a turn): each a level
// interrupt and a light-sleep wake source while the loop waits; its handler turns itself off (pm.c polls until rest).

extern void pm__input_isr(void);
static void IRAM_ATTR wake_isr(void *arg)
{
    gpio_ll_intr_disable(&GPIO, (uint32_t)(uintptr_t)arg);
    pm__input_isr();
}
static struct { gpio_num_t pin; int active; } WAKE[] = { { PIN_KNOB_SW, 0 }, { PIN_BOOT, 0 }, { PIN_TP_INT, 0 }, { PIN_KNOB_A, 0 } };
#define NWAKE (int)(sizeof WAKE / sizeof WAKE[0])
static bool wakeReady;
static void wake_init(void)
{
    esp_err_t e = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { ESP_LOGW(TAG, "no GPIO interrupts: %s", esp_err_to_name(e)); return; }
    for (int i = 0; i < NWAKE; i++) {
        gpio_intr_disable(WAKE[i].pin);
        if (gpio_isr_handler_add(WAKE[i].pin, wake_isr, (void *)(uintptr_t)WAKE[i].pin) != ESP_OK) return;
    }
    static const gpio_num_t KEEP[] = { PIN_RAIL_LCD, PIN_PWR_LED, PIN_RST, PIN_TP_RST, PIN_CS, PIN_SCLK, PIN_MOSI, PIN_DC,
                                       PIN_BL, PIN_TP_SDA, PIN_TP_SCL, PIN_LEDS, PIN_KNOB_B };
    for (int i = 0; i < (int)(sizeof KEEP / sizeof KEEP[0]); i++) gpio_sleep_sel_dis(KEEP[i]);
    wakeReady = true;
}

int board_wake_arm(void)
{
    int active = injecting() ? 1 : 0;
    if (!wakeReady) return active + 1;
    for (int i = 0; i < NWAKE; i++) {
        int lv = gpio_get_level(WAKE[i].pin);
        if (WAKE[i].pin == PIN_KNOB_A) WAKE[i].active = !lv;     // a turn: the A line leaving where it rests now
        else if (lv == WAKE[i].active) { active++; continue; }
        gpio_wakeup_enable(WAKE[i].pin, WAKE[i].active ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL);
        gpio_intr_enable(WAKE[i].pin);
    }
    return active;
}

void board_wake_disarm(void)
{
    if (!wakeReady) return;
    for (int i = 0; i < NWAKE; i++) { gpio_intr_disable(WAKE[i].pin); gpio_wakeup_disable(WAKE[i].pin); }
}

void board_init(void)
{
    // the LCD-3.3 rail first: the panel, its backlight and the touch chip's I2C pull-ups are on it
    gpio_config_t g = { .pin_bit_mask = BIT64(PIN_RAIL_LCD) | BIT64(PIN_PWR_LED), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&g);
    gpio_set_level(PIN_RAIL_LCD, 1);
    gpio_set_level(PIN_PWR_LED, 1);                       // the green power LED off
    vTaskDelay(pdMS_TO_TICKS(20));
    leds_init();
    backlight_init();
    panel_new();
    touch_init();
    knob_init();
    board_brightness(100);
    wake_init();
    fig_console_add("in", cmd_in);
    fig_console_add("tap", cmd_tap);
    fig_console_add("knob", cmd_knob);
    fig_console_add("leds", cmd_leds);
    extern void perf_register(void);
    perf_register();
}
