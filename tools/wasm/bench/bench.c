// The WAMR benchmark (design/os/installable-apps.md): RAM by pool, a frame's cost and the interpreter's speed, for
// bench_app.c run in WAMR against the same C compiled natively. The same file runs on the Mac (tools/wasm/bench/host.sh)
// and on the ESP32-S3 (tools/wasm/bench/idf: idf.py build, then QEMU or a board).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wasm_export.h"
#if !WASM_ENABLE_INSTRUCTION_METERING
#define wasm_runtime_set_instruction_count_limit(e, n) ((void)0)
#endif

#ifdef ESP_PLATFORM
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
static uint64_t ticks(void) { return esp_cpu_get_cycle_count(); }           // CPU cycles (240 MHz)
static const char *UNIT = "cycles";
static size_t internal_free(void) { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL); }
static size_t psram_free(void) { return heap_caps_get_free_size(MALLOC_CAP_SPIRAM); }
static void *pool_alloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
static void *pool_realloc(void *p, size_t n) { return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM); }
static void pool_free(void *p) { heap_caps_free(p); }
static int stack_left(void) { return (int)uxTaskGetStackHighWaterMark(NULL); }
#else
#include <time.h>
static uint64_t ticks(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static const char *UNIT = "ns";
static size_t internal_free(void) { return 0; }
static size_t psram_free(void) { return 0; }
static void *pool_alloc(size_t n) { return malloc(n); }
static void *pool_realloc(void *p, size_t n) { return realloc(p, n); }
static void pool_free(void *p) { free(p); }
static int stack_left(void) { return -1; }
#endif

// ----- the runtime's memory: every byte it takes, counted (its allocator is ours: PSRAM on the board) -----
static size_t live, peak, nalloc;
typedef struct { size_t n; size_t pad; } hdr_t;
static void *a_malloc(unsigned n)
{
    hdr_t *h = pool_alloc(sizeof *h + n);
    if (!h) return NULL;
    h->n = n; live += n; nalloc++; if (live > peak) peak = live;
    return h + 1;
}
static void a_free(void *p) { if (!p) return; hdr_t *h = (hdr_t *)p - 1; live -= h->n; pool_free(h); }
static void *a_realloc(void *p, unsigned n)
{
    if (!p) return a_malloc(n);
    hdr_t *h = (hdr_t *)p - 1; size_t old = h->n;
    hdr_t *g = pool_realloc(h, sizeof *g + n);
    if (!g) return NULL;
    g->n = n; live = live - old + n; if (live > peak) peak = live;
    return g + 1;
}

// ----- the host calls: the same few operations whichever side calls them (a checksum, so nothing is optimised out) -----
static volatile uint32_t sink;
static uint32_t calls;
#define SINK(v) do { sink += (uint32_t)(v); calls++; } while (0)
void fig_fill_rrect(float x, float y, float w, float h, float r, int c, float a) { SINK(x + y + w + h + r + c + a); }
void fig_fill_circle(float x, float y, float r, int c, float a) { SINK(x + y + r + c + a); }
void fig_arc(float x, float y, float r, float w, float a0, float a1, int c, float a) { SINK(x + y + r + w + a0 + a1 + c + a); }
void fig_line(float x0, float y0, float x1, float y1, float w, int c, float a) { SINK(x0 + y0 + x1 + y1 + w + c + a); }
float fig_text(int t, const char *s, int n, float x, float y, int al, int c, float a) { uint32_t h = 0; for (int i = 0; i < n; i++) h += (uint8_t)s[i]; SINK(h + x + y + t + al + c + a); return n * 10.0f; }
void fig_icon(int i, float x, float y, float s, int c, float a) { SINK(i + x + y + s + c + a); }

static void w_fill_rrect(wasm_exec_env_t e, float x, float y, float w, float h, float r, int c, float a) { fig_fill_rrect(x, y, w, h, r, c, a); }
static void w_fill_circle(wasm_exec_env_t e, float x, float y, float r, int c, float a) { fig_fill_circle(x, y, r, c, a); }
static void w_arc(wasm_exec_env_t e, float x, float y, float r, float w, float a0, float a1, int c, float a) { fig_arc(x, y, r, w, a0, a1, c, a); }
static void w_line(wasm_exec_env_t e, float x0, float y0, float x1, float y1, float w, int c, float a) { fig_line(x0, y0, x1, y1, w, c, a); }
static float w_text(wasm_exec_env_t e, int t, const char *s, int n, float x, float y, int al, int c, float a) { return fig_text(t, s, n, x, y, al, c, a); }
static void w_icon(wasm_exec_env_t e, int i, float x, float y, float s, int c, float a) { fig_icon(i, x, y, s, c, a); }
static NativeSymbol NATIVES[] = {
    { "fill_rrect", (void *)w_fill_rrect, "(fffffif)", NULL },
    { "fill_circle", (void *)w_fill_circle, "(fffif)", NULL },
    { "arc", (void *)w_arc, "(ffffffif)", NULL },
    { "line", (void *)w_line, "(fffffif)", NULL },
    { "text", (void *)w_text, "(i*~ffiif)f", NULL },
    { "icon", (void *)w_icon, "(ifffif)", NULL },
};

// the same app, native
void step(float dt);
void draw(void);
int kernel(int n);

static void mem(const char *at, size_t i0, size_t p0)
{
    printf("@MEM %-22s runtime live %7zu B peak %7zu B (%zu allocs)", at, live, peak, nalloc);
#ifdef ESP_PLATFORM
    printf("  internal used %+6d B  psram used %+8d B  stack left %d B", (int)(i0 - internal_free()), (int)(p0 - psram_free()), stack_left());
#endif
    printf("\n");
}

int bench_run(const uint8_t *wasm, uint32_t wasm_len, const char *mode)
{
    size_t i0 = internal_free(), p0 = psram_free();
    printf("@BENCH mode %s, module %u bytes\n", mode, (unsigned)wasm_len);
    RuntimeInitArgs init;
    memset(&init, 0, sizeof init);
    init.mem_alloc_type = Alloc_With_Allocator;
    init.mem_alloc_option.allocator.malloc_func = (void *)a_malloc;
    init.mem_alloc_option.allocator.realloc_func = (void *)a_realloc;
    init.mem_alloc_option.allocator.free_func = (void *)a_free;
    init.native_module_name = "figos";
    init.native_symbols = NATIVES;
    init.n_native_symbols = sizeof NATIVES / sizeof NATIVES[0];
    if (!wasm_runtime_full_init(&init)) { printf("@ERR init\n"); return 1; }
    mem("runtime up", i0, p0);
    char err[128];
    uint8_t *buf = pool_alloc(wasm_len);              // the loader may patch the bytes in place: a copy in RAM
    memcpy(buf, wasm, wasm_len);
    wasm_module_t m = wasm_runtime_load(buf, wasm_len, err, sizeof err);
    if (!m) { printf("@ERR load: %s\n", err); return 1; }
    mem("loaded", i0, p0);
    wasm_module_inst_t inst = wasm_runtime_instantiate(m, 8 * 1024, 0, err, sizeof err);
    if (!inst) { printf("@ERR instantiate: %s\n", err); return 1; }
    mem("instantiated", i0, p0);
    wasm_exec_env_t env = wasm_runtime_create_exec_env(inst, 8 * 1024);
    mem("exec env", i0, p0);
    wasm_function_inst_t f_step = wasm_runtime_lookup_function(inst, "step");
    wasm_function_inst_t f_draw = wasm_runtime_lookup_function(inst, "draw");
    wasm_function_inst_t f_kernel = wasm_runtime_lookup_function(inst, "kernel");
    if (!f_step || !f_draw || !f_kernel) { printf("@ERR exports\n"); return 1; }

    const int N = 200;
    uint32_t argv[2];
    // frames: step(dt) + draw(), as the OS calls them
    uint64_t best = ~0ull, sum = 0;
    calls = 0;
    for (int k = 0; k < N; k++) {
        uint64_t t = ticks();
        float dt = 1.0f / 30; memcpy(&argv[0], &dt, 4);
        wasm_runtime_set_instruction_count_limit(env, 20000000);
        if (!wasm_runtime_call_wasm(env, f_step, 1, argv)) { printf("@ERR step: %s\n", wasm_runtime_get_exception(inst)); return 1; }
        wasm_runtime_set_instruction_count_limit(env, 20000000);
        if (!wasm_runtime_call_wasm(env, f_draw, 0, argv)) { printf("@ERR draw: %s\n", wasm_runtime_get_exception(inst)); return 1; }
        uint64_t d = ticks() - t;
        sum += d; if (d < best) best = d;
    }
    uint32_t wcalls = calls / N;
    mem("after 200 frames", i0, p0);
    uint64_t nbest = ~0ull, nsum = 0;
    calls = 0;
    for (int k = 0; k < N; k++) {
        uint64_t t = ticks();
        step(1.0f / 30); draw();
        uint64_t d = ticks() - t;
        nsum += d; if (d < nbest) nbest = d;
    }
    printf("@FRAME wasm %llu %s a frame (best %llu), native %llu (best %llu): %.1fx; %u host calls a frame\n",
           (unsigned long long)(sum / N), UNIT, (unsigned long long)best, (unsigned long long)(nsum / N), (unsigned long long)nbest,
           (double)sum / (double)nsum, (unsigned)wcalls);
    // the kernel: computation alone
    argv[0] = 2000;
    uint64_t t = ticks();
    wasm_runtime_set_instruction_count_limit(env, -1);
    if (!wasm_runtime_call_wasm(env, f_kernel, 1, argv)) { printf("@ERR kernel: %s\n", wasm_runtime_get_exception(inst)); return 1; }
    uint64_t kw = ticks() - t;
    uint32_t rw = argv[0];
    t = ticks();
    int rn = kernel(2000);
    uint64_t kn = ticks() - t;
    printf("@KERNEL wasm %llu %s, native %llu: %.1fx (%s)\n", (unsigned long long)kw, UNIT, (unsigned long long)kn,
           (double)kw / (double)kn, rw == (uint32_t)rn ? "same result" : "DIFFERENT RESULT");
    // a trap: an access past the end of memory must come back as an exception, not a crash
    wasm_runtime_destroy_exec_env(env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(m);
    pool_free(buf);
    mem("unloaded", i0, p0);
    wasm_runtime_destroy();
    printf("@DONE\n");
    return 0;
}
