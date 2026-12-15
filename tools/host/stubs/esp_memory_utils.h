// ESP-IDF's esp_memory_utils.h on the host: every address counts as internal RAM (the host has no PSRAM or flash
// cache to keep a task's stack off).
#pragma once
#include <stdbool.h>
static inline bool esp_ptr_internal(const void *p) { (void)p; return true; }
static inline bool esp_ptr_external_ram(const void *p) { (void)p; return false; }
