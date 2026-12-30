// The Waveshare ESP32-S3-Touch-AMOLED-1.75C: round 466 px CO5300 AMOLED, CST9217 touch, ES8311 speaker and ES7210
// two mics, QMI8658 motion sensor, AXP2101 battery chip. The top button (PWR) reaches GPIO3 through an inverter; the
// bottom one is BOOT (GPIO0). Pins and drivers come from Waveshare's BSP; what Meta's Muse Gadget SDK learnt on this
// board (board_waveshare_s3_175c.c, Apache-2.0) is noted where it's used.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_codec_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_types.h"

void board_init(void);

/// What the board has (design/os/multi-size.md section 3.6): BOARD_CAP_* bits, known once board_init has run. A
/// missing part is a normal state, never an error.
enum {
    BOARD_CAP_TOUCH = 1 << 0, BOARD_CAP_TOP = 1 << 1, BOARD_CAP_BOTTOM = 1 << 2, BOARD_CAP_KNOB = 1 << 3,
    BOARD_CAP_IMU = 1 << 4, BOARD_CAP_SPEAKER = 1 << 5, BOARD_CAP_MIC = 1 << 6, BOARD_CAP_BATTERY = 1 << 7,
    BOARD_CAP_POWER_OFF = 1 << 8, BOARD_CAP_LEDS = 1 << 9, BOARD_CAP_TE = 1 << 10,
    BOARD_CAP_EMISSIVE = 1 << 11,   // black pixels are off (AMOLED); an LCD's backlight lights black too
    // a watch's own system (boards/wp2, the stock firmware): the board_hr_*, _gps_*, _health, _media*, _weather and
    // _vibrate calls below
    BOARD_CAP_HEART = 1 << 12, BOARD_CAP_GPS = 1 << 13, BOARD_CAP_HEALTH = 1 << 14, BOARD_CAP_PHONE = 1 << 15,
    BOARD_CAP_VIBRATE = 1 << 16,
};
uint32_t board_caps(void);
/// Where the side buttons sit round the glass, degrees clockwise from 12 o'clock (the 1.75C, measured on the board):
/// the tour's hint arcs and the simulator's bezel draw them there. A board whose one button is the knob has none.
#define BOARD_BTN_TOP_DEG 48.0f
#define BOARD_BTN_BOTTOM_DEG 128.0f
/// The board's name, as Settings › About shows it.
const char *board_name(void);
/// How the last run ended and how fast frames go, for a photo of Settings › About (default, weak: none, no row)
bool board_diag(char *out, int n);
/// The knob (a rotary encoder): detents turned since the last call, clockwise positive; 0 without one.
int board_knob_take(void);
/// The knob's own press (the CrowPanel's knob is also a button; the OS reads it as the top button: board_top).
bool board_knob_pressed(void);
/// The LEDs (the CrowPanel's ring of WS2812 under the glass): how many, and their colours (n × RGB, 8 bits each).
int board_led_count(void);
void board_leds(const uint8_t *rgb, int n);
/// The board's I2C bus (an i2c_master_bus_handle_t; the console's `i2c` scan)
void *board_i2c(void);
/// Wait until everything sent to the panel has gone (gfx.c's last band).
void board_lcd_sync(void);
/// The panel's QSPI clock in MHz (setting "pclk").
extern int board_pclk_mhz;

esp_lcd_panel_handle_t board_lcd(void);
/// A panel in memory (a frame buffer the board shows, not a QSPI wire): where row y's pixels x0..x1 go, as native
/// (not byte-swapped) RGB565, or NULL for "send it as bands" (the default, weak in gfx.c). Rows are asked top to bottom
/// within a send; board_lcd_sync ends it.
uint16_t *board_lcd_row(int x0, int x1, int y);
/// true when board_lcd_row can answer: the conversion tables are then built unswapped.
bool board_lcd_direct(void);
/// A board that shows the RGB888 frame itself: rectangle [x0, x1) × [y0, y1) of frame f (FIG_W wide), returning
/// once f may be written again. false: it doesn't (rows go through board_lcd_row or draw_bitmap). Weak default false.
bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1);
/// A board whose display moves pictures by itself (the CMF Watch Pro 2's composer) shows a screen transition from two
/// still frames, at its panel's rate, while figOS draws nothing: `top` slides out (or in) over `under`, which is dimmed
/// while covered, or (BOARD_MOVE_ZOOM_*) `top`, the old screen, goes through the dark into `under`, the new one. out: how
/// far top is gone, 0…1; speed: its change a second, for the refreshes before the next call. Called each pass of the
/// frame loop; the frame given to board_lcd_frame next ends it. Weak default: board_moves false.
typedef enum { BOARD_MOVE_RIGHT, BOARD_MOVE_UP, BOARD_MOVE_DOWN, BOARD_MOVE_ZOOM_IN, BOARD_MOVE_ZOOM_OUT } board_move_t;
bool board_moves(void);
void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed);
/// Such a board also takes whole frames one after another without waiting for the display to be done with the last (a
/// list that moves): returns once the frame before f may be written again; f stays with the display until the next one.
/// Weak default: false, it doesn't.
bool board_live_frame(const uint8_t *f);
/// A board whose hardware scales pictures: sw × sh px to w × h at px (RGB888, pitch bytes a row) over black, at
/// alpha 0…255. A moving list's rows go through it (ui/list.c). Weak default: false, it doesn't.
bool board_picture(uint8_t *px, int pitch, int w, int h, const uint8_t *src, int sw, int sh, int alpha);
/// The panel stays lit while the screen is off (an always-on display the board's system keeps): the OS locks while it
/// holds, draws the ambient face there once a minute, and wakes when it ends. Default (weak in os.c): never.
bool board_ambient(void);
esp_lcd_panel_io_handle_t board_lcd_io(void);
void board_brightness(int pct);
/// The panel asleep (dark, touch still answering) or awake.
void board_screen(bool on);

/// The panel's tearing-effect line (GPIO 13 on this board, found by probing: high for ~0.6 ms of vertical blanking at
/// the start of each refresh, every ~16.8 ms). The count of rising edges so far, and the time of the last (us).
uint32_t board_te_count(int64_t *t_rise);
/// Wait until the count reaches n (one waiter: the frame loop, woken by a task notification); false after timeout_ms
/// (the panel asleep).
bool board_te_wait(int waiter, uint32_t n, int timeout_ms);
/// The refresh period measured from the edges (us), 0 until known.
int board_te_period_us(void);

/// The AXP2101's 10 s PWR-hold power-off (REG 22H bit 1): on during boot, off once the OS runs (the PWR key is the
/// top button, the apps').
void board_pmu_longpress(bool on);
/// fig_run's first line: the PMU's 10 s power-off on, before anything else of the boot (board.c).
void board_pmu_guard(void);
/// Everything off through the AXP2101 (its software power-off, REG 10H bit 0); the PWR key turns the board back on.
void board_power_off(void);

/// One finger, in pixels; false when nothing touches.
bool board_touch(int *x, int *y);
/// Seconds since the finger did what board_touch just said, on a board that knows better than "now". Weak default 0.
float board_touch_age(void);

/// The top button (talk) and the bottom one, held now.
bool board_top(void);
bool board_bottom(void);

/// Acceleration in g, gravity included (the chip's axes; on only while the IMU service runs: imu.h).
bool board_accel(float *ax, float *ay, float *az);
/// The QMI8658's acceleration (g) and rotation (°/s), the chip's axes; false when it can't be read.
bool board_imu_read(float a[3], float g[3]);
/// Accelerometer and gyro powered on (the chip's low-pass filters on) or off (imu.c: off while no app uses them).
void board_imu_power(bool on);
bool board_imu_present(void);

/// Battery percent (-1 when unknown), whether USB power is in, and whether it's charging.
int board_battery(bool *usb, bool *charging);
/// The battery's voltage in mV (the AXP2101's ADC; 0 when unknown).
int board_battery_mv(void);

/// The screen off: the buttons' and the touch controller's lines armed as wake sources (a level interrupt each, and a
/// light-sleep wake), each calling pm.c's pm__input_isr. Returns how many were left unarmed because they're active
/// now (held), plus one while console input is being played: then the caller polls.
int board_wake_arm(void);
void board_wake_disarm(void);

esp_codec_dev_handle_t board_speaker(void);
esp_codec_dev_handle_t board_mic(void);

// ----- a watch's own system (BOARD_CAP_HEART … _VIBRATE; core/watch.c serves them to apps, and its weak defaults are
// "none"). Called on the frame loop. -----
#include "fig_gps.h"
#include "fig_health.h"
#include "fig_phone.h"
/// The heart-rate sensor measuring or not.
void board_hr_power(bool on);
/// The latest bpm (0: none yet, or off the wrist); *worn: on the wrist.
int board_hr_read(bool *worn);
void board_gps_power(bool on);
/// The receiver's state: false when it can't be read (out->fix false: still looking).
bool board_gps_read(fig_gps_t *out);
/// Today's records and the last night's sleep (either may be NULL); false: none kept.
bool board_health(fig_health_day_t *day, fig_sleep_t *sleep);
/// A measurement of what, started or stopped; read once a second meanwhile: its value, or 0 none yet, −1 it gave up,
/// −2 off the wrist.
void board_measure(fig_measure_t what, bool on);
int board_measure_read(fig_measure_t what);
/// The phone: connected, its player, a command to it (false: no phone or nothing to control), its forecast.
bool board_phone_link(void);
/// Bluetooth off (0), on (1), read (-1): on or off now; -1 on a board that can't. Off lasts until a restart.
int board_bt(int set);
bool board_bt_peer(char *name, int cap);   // a device connected, its name ("" when it has none)
void board_bt_disconnect(void);
/// A message to the phone's services (FMC Companion; R1I, R1Q): FIG_OK (on its way), FIG_ERR_OFFLINE (nothing listens),
/// FIG_ERR_BUSY (try again in a moment), FIG_ERR_UNSUPPORTED. Its replies: fig__wasm_phone.
int board_phone_rpc(const void *msg, int n);
bool board_media(fig_media_t *out);
bool board_media_cmd(fig_media_cmd_t cmd);
bool board_weather(fig_weather_t *out);
/// The motor at strength 0…1 for ms, then off by itself (the board turns it off, even with figOS paused).
void board_vibrate(float strength, int ms);
/// The system's raise to wake (a watch's own: the panel lights when the wrist turns up, and figOS wakes with it): set
/// < 0 reads it, 0 or 1 sets it; −1 when the board has none. Weak default −1.
int board_raise_wake(int set);
/// The always-on display: set 0 or 1 (-1: leave it), answers 0 or 1; -1: the board has none to choose.
int board_aod(int set);
/// Whether figOS shows its own charging screen (sys/charge.c).
bool board_charge_screen(void);
/// The system's own do-not-disturb, all day (a watch's: it also turns raise to wake off while on): set < 0 reads it,
/// 0 or 1 sets it, −2 reads whether it is on now (its hours too); −1 when the board has none, and figOS keeps its own.
/// Weak default −1.
int board_dnd(int set);
