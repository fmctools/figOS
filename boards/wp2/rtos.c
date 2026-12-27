#include <stdarg.h>
#include <stdio.h>
// The FreeRTOS calls figOS makes, on the one thread the stock bridge starts (firmware/shell): each task is a coroutine with its
// own stack, and only one runs at a time (as in figOS's simulator, tools/host/src/rtos.c). A task gives the thread away only
// when it blocks, delays, ends, or wakes a task of higher priority. When no task can run the scheduler waits for the
// next input event or the earliest wake-up, whichever comes first.
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "logring.h"
#include "mbedtls/base64.h"
#include "wp2.h"
#include "wp2_platform.h"

enum { READY, BLOCKED, DEAD };
struct host_task {
    uint32_t *sp;
    uint8_t *stack;
    uint32_t size;
    TaskFunction_t fn;
    void *arg;
    char name[16];
    int prio, state;
    const void *on;        // what it waits for (a semaphore, a queue), NULL for a delay
    int64_t wake;          // µs, -1: no timeout
    bool timed_out;
};
struct host_sem { int count, max; };
struct host_queue { int cap, item, n, head; uint8_t *buf; };

#define MAXT 16
static struct host_task *tasks[MAXT];
static struct host_task *cur;          // NULL: the scheduler itself
static uint32_t *sched_sp;
static int last;

// Saves r4-r11, lr and the callee-saved FPU registers on this stack, stores sp in *save, switches to `load` and
// restores the same from there. A new task's stack holds such a frame whose lr is task_start.
__attribute__((naked)) static void ctx_switch(uint32_t **save, uint32_t *load)
{
    __asm volatile("push {r4-r11, lr}\n"
                   "vpush {s16-s31}\n"
                   "mov r2, sp\n"
                   "str r2, [r0]\n"
                   "mov sp, r1\n"
                   "vpop {s16-s31}\n"
                   "pop {r4-r11, pc}\n");
}

static void to_scheduler(void) { ctx_switch(&cur->sp, sched_sp); }

static void task_start(void)
{
    cur->fn(cur->arg);
    vTaskDelete(NULL);
}

// The stock's tick stands still in deep sleep (cmf-watch-sdk docs/recon.md, "Why only with heart rate"); its PMU's clock
// (8 Hz) goes on. What the tick missed is added here, so a timer that ran through the night is over in the morning.
int64_t wp2_slept_ms;
void wp2_clock_sync(void)
{
    static bool started;
    static int64_t base;                                            // the clock ahead of the tick
    int64_t d = (int64_t)(wp2_clock() - (uint64_t)wp2_millis());
    if (!started || d < base) { started = true; base = d; }         // (the tick a little fast: no time to add)
    else if (d - base > 400) { wp2_slept_ms += d - base; base = d; }
}

int64_t esp_timer_get_time(void)
{
    // ponytail: wp2_millis wraps after 49 days; figOS's times are deltas, a wrap is one odd frame
    static uint32_t prev;
    static int64_t hi;
    uint32_t now = wp2_millis();
    if (now < prev) hi += 1LL << 32;
    prev = now;
    return (hi + now + wp2_slept_ms) * 1000;
}

TickType_t xTaskGetTickCount(void) { return (TickType_t)(esp_timer_get_time() / 1000); }

static BaseType_t create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    int slot = -1;
    for (int i = 0; i < MAXT; i++) if (!tasks[i]) { slot = i; break; }
    struct host_task *t = slot < 0 ? NULL : calloc(1, sizeof *t);
    if (t) t->stack = malloc(stack);
    if (!t || !t->stack) { free(t); ESP_LOGE("rtos", "no room for task %s", name); return pdFAIL; }
    t->size = stack;
    t->fn = fn;
    t->arg = arg;
    t->prio = (int)prio;
    t->wake = -1;
    strncpy(t->name, name, sizeof t->name - 1);
    memset(t->stack, 0xA5, stack);                                  // the high-water mark's pattern
    uint32_t *top = (uint32_t *)(((uintptr_t)t->stack + stack) & ~(uintptr_t)7);
    t->sp = top - 25;                                               // s16-s31, r4-r11, pc: popped back to `top`
    memset(t->sp, 0, 24 * sizeof *t->sp);
    t->sp[24] = (uint32_t)(uintptr_t)task_start | 1;
    tasks[slot] = t;
    if (out) *out = t;
    return pdPASS;
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    return create(fn, name, stack, arg, prio, out);
}
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core)
{
    (void)core;
    return create(fn, name, stack, arg, prio, out);
}
BaseType_t host_task_create_caps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                 TaskHandle_t *out, BaseType_t core, uint32_t caps)
{
    (void)core; (void)caps;
    return create(fn, name, stack, arg, prio, out);
}

void vTaskDelete(TaskHandle_t t)
{
    if (!t) t = cur;
    t->state = DEAD;                                                // the scheduler frees it (not on its own stack)
    if (t == cur) to_scheduler();
}

// blocks the running task on `on` for up to `ms` (portMAX_DELAY: forever); false when it timed out
static bool block(const void *on, TickType_t ms)
{
    cur->state = BLOCKED;
    cur->on = on;
    cur->wake = ms == portMAX_DELAY ? -1 : esp_timer_get_time() + (int64_t)ms * 1000;
    cur->timed_out = false;
    to_scheduler();
    return !cur->timed_out;
}

// makes every task waiting on `on` ready; a woken task above the running one runs now
static void wake(const void *on)
{
    bool higher = false;
    for (int i = 0; i < MAXT; i++) {
        struct host_task *t = tasks[i];
        if (t && t->state == BLOCKED && t->on == on && on) {
            t->state = READY;
            higher |= cur && t->prio > cur->prio;
        }
    }
    if (higher) { cur->state = READY; to_scheduler(); }
}

void vTaskDelay(TickType_t ticks)
{
    if (ticks == 0) { cur->state = READY; to_scheduler(); return; }
    block(NULL, ticks);
}

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return cur; }
char *pcTaskGetName(TaskHandle_t t) { return (t ? t : cur)->name; }
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio) { (t ? t : cur)->prio = (int)prio; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { return (UBaseType_t)(t ? t : cur)->prio; }
int xPortGetCoreID(void) { return 0; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t)
{
    if (!t) t = cur;
    uint32_t n = 0;
    while (n < t->size && t->stack[n] == 0xA5) n++;
    return n;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    struct host_sem *s = calloc(1, sizeof *s);
    if (s) s->max = 1;
    return s;
}
SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    struct host_sem *s = xSemaphoreCreateBinary();
    if (s) s->count = 1;
    return s;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    while (s->count == 0) {
        if (wait == 0 || !block(s, wait)) return pdFALSE;
    }
    s->count--;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (s->count >= s->max) return pdFALSE;
    s->count++;
    wake(s);
    return pdTRUE;
}

QueueHandle_t xQueueCreate(UBaseType_t len, UBaseType_t item)
{
    struct host_queue *q = calloc(1, sizeof *q);
    if (q) q->buf = malloc(len * item);
    if (q && !q->buf) { free(q); return NULL; }
    if (q) { q->cap = (int)len; q->item = (int)item; }
    return q;
}
void vQueueDelete(QueueHandle_t q) { if (q) { free(q->buf); free(q); } }
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    while (q->n == q->cap) {
        if (wait == 0 || !block(q, wait)) return pdFALSE;
    }
    memcpy(q->buf + ((q->head + q->n) % q->cap) * q->item, item, (size_t)q->item);
    q->n++;
    wake(q);
    return pdTRUE;
}
static BaseType_t receive(QueueHandle_t q, void *item, TickType_t wait, bool take)
{
    while (q->n == 0) {
        if (wait == 0 || !block(q, wait)) return pdFALSE;
    }
    memcpy(item, q->buf + q->head * q->item, (size_t)q->item);
    if (take) {
        q->head = (q->head + 1) % q->cap;
        q->n--;
        wake(q);
    }
    return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait) { return receive(q, item, wait, true); }
BaseType_t xQueuePeek(QueueHandle_t q, void *item, TickType_t wait) { return receive(q, item, wait, false); }
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q) { return (UBaseType_t)(q->cap - q->n); }
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return (UBaseType_t)q->n; }

// figOS's share of the CPU, logged every 2 s while it sends frames (into the log ring: `logs`; to the UART with
// FIGOS_LOG=1): the time its thread was not waiting for an event (board.c wp2_waited_us; preemption by the stock
// counts as busy), task switches, frames sent
uint32_t wp2_frames;
int64_t wp2_waited_us;
static void cpu_log(bool switched)
{
    static int64_t since, waited;
    static uint32_t switches, frames;
    int64_t now = esp_timer_get_time(), span = now - since;
    switches += switched;
    if (!since) { since = now; waited = wp2_waited_us; frames = wp2_frames; return; }
    if (span < 2000000) return;
    int64_t busy = span - (wp2_waited_us - waited);
    if (wp2_frames != frames) host_log('I', "cpu", "busy %d.%d%% switches %u frames %u in %d ms", (int)(busy * 100 / span),
             (int)(busy * 1000 / span % 10), (unsigned)switches, (unsigned)(wp2_frames - frames), (int)(span / 1000));
    since = now;
    waited = wp2_waited_us;
    switches = 0;
    frames = wp2_frames;
}

// Runs the tasks until none is left. Called once, from the app's entry, after the first task was created.
void wp2_rtos_run(void)
{
    int64_t slept = 0;
    for (;;) {
        cpu_log(false);
        // ponytail: figOS drawing nonstop starved the stock's lower-priority threads: the BLE link dropped within
        // seconds and an OTA began only with the screen off. 3 ms asleep every 30 ms (~10 % of the frame rate)
        int64_t t = esp_timer_get_time();
        if (t - slept > 30000) { wp2_input_poll(3); slept = t; } else wp2_input_poll(0);
        int64_t now = esp_timer_get_time(), next = -1;
        struct host_task *pick = NULL;
        int alive = 0;
        for (int k = 0; k < MAXT; k++) {
            int i = (last + 1 + k) % MAXT;                          // round robin among equals
            struct host_task *t = tasks[i];
            if (!t) continue;
            if (t->state == DEAD) { free(t->stack); free(t); tasks[i] = NULL; continue; }
            alive++;
            if (t->state == BLOCKED && t->wake >= 0 && t->wake <= now) { t->state = READY; t->timed_out = true; }
            if (t->state == BLOCKED && t->wake >= 0 && (next < 0 || t->wake < next)) next = t->wake;
            if (t->state == READY && (!pick || t->prio > pick->prio)) { pick = t; last = i; }
        }
        if (!alive) return;
        if (!pick) {
            // nothing can run: sleep until an input event or the next wake-up
            wp2_input_poll(next < 0 ? 1000 : (uint32_t)((next - now + 999) / 1000));
            slept = esp_timer_get_time();
            continue;
        }
        cur = pick;
        ctx_switch(&sched_sp, pick->sp);
        cur = NULL;
        cpu_log(true);
    }
}

// ----- the rest of ESP-IDF that figOS calls -----

esp_err_t esp_task_wdt_add(TaskHandle_t t) { (void)t; return ESP_OK; }
esp_err_t esp_task_wdt_reset(void) { return ESP_OK; }
esp_err_t esp_task_wdt_delete(TaskHandle_t t) { (void)t; return ESP_OK; }
const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }

// figOS's log: info, warnings and errors into its log ring (PSRAM; the console's `logs N` reads it, over BLE too:
// firmware/wasm.py console "logs 60"), and to the stock printk (0x101BA194 in JX402 1.0.0.73, the call in the thread
// switch hook, the UART) warnings and errors, its info lines (the frame log every 5 s) too with FIGOS_LOG=1
void host_log(char level, const char *tag, const char *fmt, ...)
{
    if (level == 'D' || level == 'V') return;
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    char ring_line[232];
    int k = snprintf(ring_line, sizeof ring_line, "%u %c %s: %s", (unsigned)wp2_millis(), level, tag, line);
    if (n > 0 && k > 0) logring_add(ring_line, k < (int)sizeof ring_line ? (size_t)k : sizeof ring_line - 1);
#ifndef WP2_LOG_INFO
    if (level != 'W' && level != 'E') return;
#endif
    ((void (*)(const char *, ...))0x101BA195)("[figos %c %s] %s\n", level, tag, line);
}

uint32_t esp_random(void)
{
    // xorshift seeded from the clock: figOS uses it for jitter and ids, not for secrets (no Link on the watch)
    static uint32_t s;
    if (!s) s = wp2_millis() * 2654435761u | 1;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    crc = ~crc;
    while (len--) {
        crc ^= *buf++;
        for (int k = 0; k < 8; k++) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = (slen + 2) / 3 * 4;
    *olen = need + 1;
    if (dlen < need + 1) return -0x002A;                            // MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL
    size_t o = 0;
    for (size_t i = 0; i < slen; i += 3) {
        uint32_t v = (uint32_t)src[i] << 16 | (i + 1 < slen ? (uint32_t)src[i + 1] << 8 : 0) | (i + 2 < slen ? src[i + 2] : 0);
        dst[o++] = a[v >> 18 & 63];
        dst[o++] = a[v >> 12 & 63];
        dst[o++] = i + 1 < slen ? a[v >> 6 & 63] : '=';
        dst[o++] = i + 2 < slen ? a[v & 63] : '=';
    }
    dst[o] = 0;
    *olen = o;
    return 0;
}

void esp_restart(void)
{
    // ponytail: figOS restarts only from recovery and Settings > Restart; ending the app returns to the stub, which
    // starts figOS again (stage 3)
    extern void wp2_exit(int code) __attribute__((noreturn));
    wp2_exit(0);
}

// ----- heap_caps: one heap (the C heap on the bridge's arena, syscalls.c); PSRAM is the only memory an app gets -----
// (a buffer of RES_MIN or more that doesn't fit there: the stock's heap, wp2_res_alloc. Bigger than an installed app's
// memory, so heap_caps_realloc never meets one)
#define RES_MIN (400 * 1024)
void *heap_caps_malloc(size_t n, uint32_t caps) { (void)caps; void *p = malloc(n); return p || n < RES_MIN ? p : wp2_res_alloc(n); }
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    (void)caps;
    void *p = calloc(n, size);
    if (p || n * size < RES_MIN) return p;
    return (p = wp2_res_alloc(n * size)) ? memset(p, 0, n * size) : NULL;
}
void heap_caps_free(void *p) { if (!wp2_res_free(p)) free(p); }
void *heap_caps_realloc(void *p, size_t n, uint32_t caps) { (void)caps; return realloc(p, n); }
size_t heap_caps_get_free_size(uint32_t caps) { (void)caps; return wp2_heap_free(); }
size_t heap_caps_get_largest_free_block(uint32_t caps) { (void)caps; return wp2_heap_free(); }
size_t heap_caps_get_minimum_free_size(uint32_t caps) { (void)caps; return wp2_heap_free(); }
