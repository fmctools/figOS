// Host stand-in for FreeRTOS: tasks are cooperative (one runs at a time, a switch only when one blocks), so every
// run is deterministic. See src/rtos.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef void (*TaskFunction_t)(void *);
typedef struct host_task *TaskHandle_t;
typedef struct host_sem *SemaphoreHandle_t;
typedef struct host_queue *QueueHandle_t;

#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY 0xFFFFFFFFu
#define configTICK_RATE_HZ 1000
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define tskNO_AFFINITY 0x7FFFFFFF

int xPortGetCoreID(void);
