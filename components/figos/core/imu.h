// (the OS's own side of fig_imu.h)
#pragma once
#include "fig_imu.h"

// the OS's: at boot (the axes setting, the console's `imu`), and every frame before the apps' on_frame
void fig__imu_init(void);
void fig__imu_frame(double now);
void fig__imu_screen(bool on);
// the OS's: the board mapping's inverse (tools/host/src/board_host.c plays the chip with it)
void fig__imu_chip_from_screen(const float screen[3], float chip[3]);
