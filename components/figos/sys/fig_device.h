// The device's own settings the system UI changes: volume (0…10) and brightness (1…8), kept in settings ("vol",
// "bright") and applied at boot.
#pragma once
#include <stdbool.h>

void fig_device_apply(void);
int fig_volume(void);
void fig_volume_set(int v);
/// The same without storing it (a slider being dragged: it stores on release).
void fig_volume_preview(int v);
void fig_mute_toggle(void);
/// Do not disturb ("dnd", quick settings): a notification goes into the list only, no card, sound or buzz (alarms
/// and timers still ring, as Wear's), and the motor rests: no taps, no fig_vibrate. fig_dnd is the switch;
/// fig__dnd_now is what counts, the hours set on a watch's phone too.
bool fig_dnd(void);
bool fig__dnd_now(void);
void fig_dnd_set(bool on);
/// Vibration (Settings › Vibration, "vib"): 0 off, 1 weak, 2 standard (the default), 3 strong; fig__vib_buzz buzzes a
/// notification at it (times: 2 for an alarm). A board's fig_sfx calls it.
int fig__vib(void);
void fig__vib_set(int v);
void fig__vib_buzz(int times);
void fig__vibrate(int ms, float strength);   // fig_vibrate, do not disturb or not (core/watch.c)
int fig_brightness(void);
void fig_brightness_set(int v);
void fig_brightness_preview(int v);
/// The screen-off timer (Settings › Display › Screen off after): seconds with no touch or press before the screen
/// locks (10, 15, 30, 60, 300; 15 by default, as Wear; 0: never, the harness's scenarios unless they set "scr.off").
int fig_screen_off_after(void);
void fig_screen_off_after_set(int s);

// the power menu (power.c) and the lock (os.c), for the OS's own code
bool fig_power_menu_up(void);
void fig_power_menu_close(void);
void fig_power_step(void);
