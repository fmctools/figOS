#pragma once
#include "freertos/FreeRTOS.h"
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core);
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out);
void vTaskDelay(TickType_t ticks);
void vTaskDelete(TaskHandle_t t);
TickType_t xTaskGetTickCount(void);
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio);
UBaseType_t uxTaskPriorityGet(TaskHandle_t t);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
char *pcTaskGetName(TaskHandle_t t);
BaseType_t host_task_create_caps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                 TaskHandle_t *out, BaseType_t core, uint32_t caps);
#define xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, out, core, caps) host_task_create_caps(fn, name, stack, arg, prio, out, core, caps)
