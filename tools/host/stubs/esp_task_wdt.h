#pragma once
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
// The task watchdog on the Mac (src/rtos.c): a watched task not fed for 3 s of the fake clock, or 5 s of the Mac's
// while it runs, stops the run with where the frame loop was.
esp_err_t esp_task_wdt_add(TaskHandle_t t);
esp_err_t esp_task_wdt_reset(void);
esp_err_t esp_task_wdt_delete(TaskHandle_t t);
