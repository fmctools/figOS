// The benchmark's firmware: the wasm module (and, built with FIG_WASM_MODE=aot, the same module compiled by wamrc for
// Xtensa), each run by bench.c; then the internal RAM and PSRAM left.
#include <stdio.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
int bench_run(const uint8_t *wasm, uint32_t len, const char *mode);
extern const uint8_t wasm_start[] asm("_binary_bench_wasm_start");
extern const uint8_t wasm_end[] asm("_binary_bench_wasm_end");
extern const uint8_t aot_start[] asm("_binary_bench_xtensa_aot_start");
extern const uint8_t aot_end[] asm("_binary_bench_xtensa_aot_end");
void app_main(void)
{
    vTaskDelay(10);
    printf("@HEAP internal free %u, psram free %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#if WASM_ENABLE_FAST_INTERP
    const char *mode = WASM_ENABLE_AOT ? "fast-interp (aot build)" : "fast-interp";
#else
    const char *mode = "classic";
#endif
    bench_run(wasm_start, (uint32_t)(wasm_end - wasm_start), mode);
#if WASM_ENABLE_AOT
    bench_run(aot_start, (uint32_t)(aot_end - aot_start), "aot (xtensa)");
#endif
    printf("@END\n");
    for (;;) vTaskDelay(1000);
}
