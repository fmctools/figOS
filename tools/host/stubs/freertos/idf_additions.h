// IDF's task creation with the stack in a chosen memory: on the Mac, an ordinary task (stubs/freertos/task.h defines
// xTaskCreatePinnedToCoreWithCaps as a macro over xTaskCreatePinnedToCore; this header only has to exist).
#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#define xQueueCreateWithCaps(n, size, caps) xQueueCreate(n, size)
