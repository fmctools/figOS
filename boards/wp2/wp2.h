// What the Rust side of the figOS image (shell/src/main.rs) gives the platform layer: the loader's services through
// the SDK, as plain C calls. Everything here runs on the app thread.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// event kinds: cmf_wp2_app's constants
enum { WP2_TOUCH_DOWN = 1, WP2_TOUCH_UP = 2, WP2_CROWN = 3, WP2_BUTTON = 4, WP2_PAUSE = 5, WP2_RESUME = 6,
       WP2_TOUCH_MOVE = 12, WP2_MOTION = 13 };
struct wp2_event { uint8_t kind, pad; int16_t x, y, delta; };

uint32_t wp2_millis(void);
// waits up to timeout_ms for the next input event; false on a timeout
bool wp2_event(uint32_t timeout_ms, struct wp2_event *ev);
// seconds since 1970 UTC, or -1 before the phone set the clock
int64_t wp2_unix_time(void);
// percent, or -1 when unknown
int wp2_battery(bool *charger, bool *charging);
// the motor at duty_permille (0 stops it)
void wp2_vibrate(uint16_t duty_permille);
// the direct display's back buffer, 466 × 466 RGB565 in row order; NULL while the display is paused (covered, dark)
uint16_t *wp2_frame(void);
// shows the frame wp2_frame gave
void wp2_present(void);
// figOS's RGB888 frame posted as is (area inclusive): 0 posted, 1 the last one still on its way, < 0 not shown
int wp2_present_rgb(const uint8_t *px, int x0, int y0, int x1, int y1);
// the frame wp2_present_rgb posted is still being read
bool wp2_rgb_busy(void);
// the memory the C heap lives in: one arena from the loader's memory service, taken once
void *wp2_arena(size_t *bytes);
// keeps the panel lit while on
void wp2_keep_screen_on(bool on);
// the screen sleeps into the always-on display figOS draws (the AOD setting on, figOS on top)
bool wp2_ambient(void);
// the app's stored blob (Api::load/save): its length (0: none), < 0 an error; save replaces it
int wp2_load(char *buf, int n);
int wp2_save(const char *data, int n);
// the phone connected over Bluetooth (the stock's link flag)
bool wp2_phone_link(void);
// the stock's newest notification (its message list entry, 252 B: +1 app type, +8 title, +0x44 text) when it arrived
// since the last call; the first call only notes the newest
bool wp2_note(uint8_t entry[252]);
// the stock's message list entry of this recency (1 the newest … 10), false when none
bool wp2_message(int rank, uint8_t entry[252]);
