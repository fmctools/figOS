// Host: the fake clock (src/rtos.c), in microseconds. It moves only when every task waits.
#pragma once
#include <stdint.h>
int64_t esp_timer_get_time(void);
