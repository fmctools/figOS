// Measuring the scan-out's pieces on the board (console "pbench"; "pvar N" picks the conversion gfx uses). Runs on
// core 1 beside the sender, so the numbers include the other core drawing, as in use. Device only.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "fig_os.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_async_memcpy.h"
#include "esp_cache.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "soc/extmem_reg.h"
#include "soc/soc.h"
#include "console.h"
#include "driver/gpio.h"
#include "gfx.h"
#include "shapes.h"

static SemaphoreHandle_t dma_done;
static IRAM_ATTR bool on_dma(async_memcpy_handle_t h, async_memcpy_event_t *e, void *arg)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(dma_done, &hp);
    return hp == pdTRUE;
}

static double us_per(int64_t t0, int n) { return (esp_timer_get_time() - t0) / (double)n; }

static void bench(void *arg)
{
    const int W = FIG_W, H = FIG_H;
    uint8_t *f = heap_caps_malloc(W * H * 3, MALLOC_CAP_SPIRAM);
    uint16_t *band = heap_caps_malloc(W * 8 * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    uint8_t *row = heap_caps_malloc(W * 3 + 16, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!f || !band || !row) { printf("@BENCH no memory\n"); goto out; }
    for (int i = 0; i < W * H * 3; i++) f[i] = (uint8_t)(i * 7 + (i >> 9));
    printf("@BENCH dcache autoload ctrl 0x%08lx\n", (unsigned long)REG_READ(EXTMEM_DCACHE_AUTOLOAD_CTRL_REG));

    // the disc's rows, as the sender converts them (each row's own chord here)
    int px = 0;
    for (int y = 0; y < H; y++) { int a, b; shape_round_inset(y, &a, &b); a &= ~1; b = (b + 1) & ~1; if (b > W) b = W; if (b > a) px += b - a; }

    for (int v = 0; v < 3; v += 2) {
        gfx_conv_variant = v;
        for (int rep = 0; rep < 2; rep++) {
            int64_t t0 = esp_timer_get_time();
            for (int y = 0; y < H; y++) {
                int a, b; shape_round_inset(y, &a, &b); a &= ~1; b = (b + 1) & ~1; if (b > W) b = W;
                if (b > a) gfx__conv_row(f + (y * W + a) * 3, band + (y & 7) * W, b - a, a, y);
            }
            double t = esp_timer_get_time() - t0;
            printf("@BENCH conv v%d from PSRAM: %.0f us, %.1f ns/px (%d px)\n", v, t, t * 1000 / px, px);
        }
        // the same pixels from an internal row (compute only)
        memcpy(row, f + 233 * W * 3, W * 3);
        int64_t t0 = esp_timer_get_time();
        for (int y = 0; y < H; y++) {
            int a, b; shape_round_inset(y, &a, &b); a &= ~1; b = (b + 1) & ~1; if (b > W) b = W;
            if (b > a) gfx__conv_row(row + a * 3, band + (y & 7) * W, b - a, a, y);
        }
        double t = esp_timer_get_time() - t0;
        printf("@BENCH conv v%d from internal: %.1f ns/px\n", v, t * 1000 / px);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    gfx_conv_variant = 0;

    vTaskDelay(pdMS_TO_TICKS(60));
    // PSRAM read bandwidth through the cache: words, the whole frame
    {
        volatile uint32_t sum = 0;
        const uint32_t *p = (const uint32_t *)f;
        int64_t t0 = esp_timer_get_time();
        uint32_t s = 0;
        for (int i = 0; i < W * H * 3 / 4; i += 4) s += p[i] + p[i + 1] + p[i + 2] + p[i + 3];
        sum = s;
        double t = esp_timer_get_time() - t0;
        printf("@BENCH PSRAM read (cache, words): %.1f MB/s\n", W * H * 3 / t);
        (void)sum;
    }
    vTaskDelay(pdMS_TO_TICKS(60));
    // memset bandwidth (write-allocate)
    {
        int64_t t0 = esp_timer_get_time();
        for (int y = 0; y < H; y++) memset(f + y * W * 3, 0, W * 3);
        double t = esp_timer_get_time() - t0;
        printf("@BENCH PSRAM memset (cache): %.1f MB/s\n", W * H * 3 / t);
        for (int i = 0; i < W * H * 3; i++) f[i] = (uint8_t)(i * 7 + (i >> 9));
    }
    vTaskDelay(pdMS_TO_TICKS(60));
    // memcpy PSRAM -> internal row by the CPU
    {
        int64_t t0 = esp_timer_get_time();
        for (int y = 0; y < H; y++) memcpy(row, f + y * W * 3, W * 3);
        double t = esp_timer_get_time() - t0;
        printf("@BENCH memcpy PSRAM->internal (CPU): %.1f MB/s\n", W * H * 3 / t);
    }
    vTaskDelay(pdMS_TO_TICKS(60));
    // the same by GDMA (async memcpy), one row at a time
    {
        async_memcpy_config_t cfg = ASYNC_MEMCPY_DEFAULT_CONFIG();
        cfg.backlog = 4;
        async_memcpy_handle_t h = NULL;
        if (!dma_done) dma_done = xSemaphoreCreateBinary();
        if (esp_async_memcpy_install_gdma_ahb(&cfg, &h) == ESP_OK) {
            // DMA reads PSRAM directly: what the CPU wrote must be in PSRAM first
            esp_cache_msync(f, W * H * 3, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
            int64_t t0 = esp_timer_get_time();
            int ok = 0;
            for (int y = 0; y < H; y++) {
                if (esp_async_memcpy(h, row, f + y * W * 3, W * 3 - 2, on_dma, NULL) == ESP_OK) {
                    xSemaphoreTake(dma_done, portMAX_DELAY); ok++;
                }
            }
            double t = esp_timer_get_time() - t0;
            printf("@BENCH memcpy PSRAM->internal (GDMA, row at a time, %d ok): %.1f MB/s\n", ok, ok * (W * 3 - 2) / t);
            esp_async_memcpy_uninstall(h);
        } else printf("@BENCH no async memcpy\n");
    }
out:
    free(f); free(band); free(row);
    printf("@BENCH done\n");
    fflush(stdout);
    vTaskDelete(NULL);
}

static void cmd_pbench(const char *a, const char *b)
{
    gfx_invalidate();
    // on core 1, above the tube's worker and below the sender (6): the frame loop keeps going, slower
    xTaskCreatePinnedToCore(bench, "pbench", 4096, NULL, 20, NULL, 1);
}

static void cmd_pvar(const char *a, const char *b)
{
    gfx_invalidate();
    gfx_conv_variant = a ? atoi(a) : 0;
    printf("@OK pvar %d\n", gfx_conv_variant);
}

// (The tearing-effect line was found here by reading the free pins as inputs: GPIO 13 toggles at 59.4 Hz, high for
// 624 us. board.c owns it now.)

// "pwin MS": the panel's and the loop's numbers over the next MS milliseconds only (after a drag, say)
static void pwin(void *arg)
{
    int ms = (int)(intptr_t)arg;
    gfx_stats_hold = true;
    gfx_log_stats_quiet();
    vTaskDelay(pdMS_TO_TICKS(ms));
    printf("@PWIN %d ms\n", ms);
    gfx_log_stats_now();
    gfx_stats_hold = false;
    printf("@PWIN done\n");
    vTaskDelete(NULL);
}
static void cmd_pwin(const char *a, const char *b) { gfx_invalidate(); xTaskCreatePinnedToCore(pwin, "pwin", 3072, (void *)(intptr_t)(a ? atoi(a) : 1000), 2, NULL, 0); }

// (The data cache's autoload over the two frames was tried here: no gain in conversion or drawing at sizes 0 and 1,
// and at size 2 the console stopped answering until a reset. ESP-IDF leaves it off; so do we.)

void perf_register(void)
{
    fig_console_add("pwin", cmd_pwin);
    fig_console_add("pbench", cmd_pbench);
    fig_console_add("pvar", cmd_pvar);
}
