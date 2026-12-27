// The ESP-IDF runtime on the Mac, as far as the drawing code needs it: FreeRTOS tasks, semaphores and queues, a fake
// clock, heap_caps, esp_random, logs.
//
// Tasks are pthreads, but only one ever runs (a baton: the global mutex plus "cur"). A task gives the baton away only
// when it blocks, delays, ends, or makes a higher-priority task ready (FreeRTOS preemption): so the frame loop's
// xQueueSend to gfx's sender runs the send right there. Every run is the same, frame for frame.
//
// The clock moves only when no task can run: it jumps to the earliest wake-up (a vTaskDelay or a timed take).
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "host.h"

typedef enum { B_NONE, B_SEM, B_QRECV, B_QSEND, B_DELAY, B_DEAD } blk_t;
struct host_sem { int count, max; };
struct host_queue { int cap, item, n, head; uint8_t *buf; };
struct host_task {
    pthread_t th;
    pthread_cond_t cv;
    TaskFunction_t fn;
    void *arg;
    char name[16];
    int id, core, prio;
    blk_t blk;
    void *on;
    int64_t wake;          // µs; -1: no timeout
    // its stack: the size it asked for on the board × the host's scale, mapped here, filled with a pattern (the
    // high-water mark), with an unmapped guard page under it (an overflow is a named crash, not a silent write)
    uint32_t asked;
    uint8_t *stack, *guard;
    size_t stackN, guardN;
    // the task watchdog (esp_task_wdt_*): watched, and when it was last fed (the fake clock and the Mac's, µs)
    bool wdt;
    int64_t fed, fedWall;
};

#define MAXT 32
static pthread_mutex_t M = PTHREAD_MUTEX_INITIALIZER;
static struct host_task *tasks[MAXT];
static int ntasks;
static struct host_task *cur;
static int64_t clock_us;
static void wdt_check_fake(void);

// Real time (the simulator, host_realtime): the clock follows the Mac's monotonic clock from the start, so drawing
// takes the time it takes and waits are real sleeps. Off (the tests): the fake clock above, frame for frame the same.
int host_realtime;
static int64_t wall0 = -1;
static int64_t wall_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t w = (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
    if (wall0 < 0) wall0 = w;
    return w - wall0;
}
static inline void follow_wall(void) { if (host_realtime) { int64_t w = wall_us(); if (w > clock_us) clock_us = w; } }
int64_t esp_timer_get_time(void) { follow_wall(); return clock_us; }
void host_clock_add(double s) { clock_us += (int64_t)(s * 1e6); }
double host_now(void) { follow_wall(); return clock_us / 1e6; }
int xPortGetCoreID(void) { return cur ? cur->core : 0; }
TickType_t xTaskGetTickCount(void) { return (TickType_t)(clock_us / 1000); }

static bool ready(struct host_task *t)
{
    switch (t->blk) {
    case B_NONE: return true;
    case B_DEAD: return false;
    case B_SEM: if (((struct host_sem *)t->on)->count > 0) return true; break;
    case B_QRECV: if (((struct host_queue *)t->on)->n > 0) return true; break;
    case B_QSEND: { struct host_queue *q = t->on; if (q->n < q->cap) return true; break; }
    case B_DELAY: break;
    }
    return t->wake >= 0 && clock_us >= t->wake;
}

static void dump_tasks(void)
{
    static const char *bn[] = { "running", "sem", "queue recv", "queue send", "delay", "ended" };
    for (int i = 0; i < ntasks; i++)
        fprintf(stderr, "  task %-8s prio %d core %d: %s%s\n", tasks[i]->name, tasks[i]->prio, tasks[i]->core,
                bn[tasks[i]->blk], tasks[i]->wake >= 0 ? " (timed)" : "");
}

/// The next task to run: the highest-priority ready one, round robin among equals, starting after the current one.
static struct host_task *pick(void)
{
    struct host_task *best = NULL;
    int start = cur ? cur->id + 1 : 0;
    for (int k = 0; k < ntasks; k++) {
        struct host_task *t = tasks[(start + k) % ntasks];
        if (ready(t) && (!best || t->prio > best->prio)) best = t;
    }
    return best;
}

static struct host_task *next_or_advance(void)
{
    for (;;) {
        struct host_task *t = pick();
        if (t) return t;
        int64_t w = -1;
        for (int i = 0; i < ntasks; i++)
            if (tasks[i]->blk != B_DEAD && tasks[i]->wake >= 0 && (w < 0 || tasks[i]->wake < w)) w = tasks[i]->wake;
        if (w < 0) {
            fprintf(stderr, "host: every task waits for ever (deadlock) at t=%.3f\n", host_now());
            dump_tasks();
            exit(3);
        }
        if (host_realtime) {
            int64_t r = wall_us();
            if (w > r) usleep((useconds_t)(w - r));          // nothing to run until then: sleep for real
            follow_wall();
        }
        if (w > clock_us) clock_us = w;
        wdt_check_fake();
    }
}

static void switch_to(struct host_task *t)
{
    struct host_task *me = cur;
    if (t == me) return;
    cur = t;
    pthread_cond_signal(&t->cv);
    while (cur != me) pthread_cond_wait(&me->cv, &M);
}

/// The current task blocked (or yields): run whoever's next until it's this one's turn again.
static void schedule(void) { switch_to(next_or_advance()); }

/// Something became ready: a higher-priority task takes over now (FreeRTOS preemption).
static void maybe_preempt(void)
{
    struct host_task *t = pick();
    if (t && t != cur && t->prio > cur->prio) switch_to(t);
}

static void die(void)
{
    struct host_task *me = cur;
    me->blk = B_DEAD;
    struct host_task *t = next_or_advance();
    cur = t;
    pthread_cond_signal(&t->cv);
    pthread_mutex_unlock(&M);
    pthread_exit(NULL);
}

static void *entry(void *arg)
{
    struct host_task *me = arg;
#ifndef _WIN32
    {   // the stack-overflow handler runs on a stack of its own (the task's is the one that ran out)
        stack_t ss = { .ss_size = 64 << 10 };
        ss.ss_sp = malloc(ss.ss_size);
        sigaltstack(&ss, NULL);
    }
#endif
    pthread_mutex_lock(&M);
    while (cur != me) pthread_cond_wait(&me->cv, &M);
    me->fn(me->arg);
    die();
    return NULL;
}

static struct host_task *new_task(const char *name, int prio, int core)
{
    if (ntasks >= MAXT) { fprintf(stderr, "host: too many tasks\n"); exit(3); }
    struct host_task *t = calloc(1, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->id = ntasks; t->prio = prio; t->core = core < 0 || core > 1 ? 0 : core; t->wake = -1;
    pthread_cond_init(&t->cv, NULL);
    tasks[ntasks++] = t;
    return t;
}

void host_rtos_init(void)
{
    pthread_mutex_lock(&M);                // held by whoever runs, for the whole program
    cur = new_task("driver", 0, 0);        // the scenario driver: below everything, runs when all else waits
}

// ----- task stacks: the size each task asks for -----
//
// A task gets the stack it asked for on the board times FIGOS_HOST_STACK_SCALE (default 2: arm64 frames and the
// Mac's libc take more than the ESP32-S3's), rounded up to whole pages, with an unmapped guard page under it. The
// stack is filled with a pattern, so its deepest use is known (uxTaskGetStackHighWaterMark, host_stack_report); a task
// that runs past its stack hits the guard and the run stops with the task's name. On the board the same overflow is
// "stack overflow in task X" or memory corruption.
// On Windows (MinGW: no mmap, guard pages or SIGSEGV handler, and winpthreads' own stacks) a task gets a stack of the
// same size from pthread_attr_setstacksize, with no guard and no deepest-use count: the stack checks run on macOS and Linux.
#define STACK_FILL 0xA5
static double stack_scale(void)
{
    static double s;
    if (!s) { const char *e = getenv("FIGOS_HOST_STACK_SCALE"); s = e && atof(e) > 0 ? atof(e) : 2; }
    return s;
}
#ifdef _WIN32
static size_t stack_size(uint32_t asked)
{
    size_t n = (size_t)(asked * stack_scale());
    return n < 65536 ? 65536 : n;
}
static void stack_map(struct host_task *t, uint32_t asked) { t->asked = asked; t->stackN = stack_size(asked); }
static size_t stack_used(const struct host_task *t) { (void)t; return 0; }
static void stack_fault_handler(void) {}
#else
static void stack_map(struct host_task *t, uint32_t asked)
{
    size_t pg = (size_t)getpagesize();
    t->asked = asked;
    size_t n = (size_t)(asked * stack_scale());
    if (n < 16384) n = 16384;                      // (PTHREAD_STACK_MIN on macOS)
    n = (n + pg - 1) / pg * pg;
    uint8_t *m = mmap(NULL, n + pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) { perror("host: a task's stack"); exit(3); }
    mprotect(m, pg, PROT_NONE);                    // stacks grow down: the guard is the lowest page
    t->guard = m; t->guardN = pg; t->stack = m + pg; t->stackN = n;
    memset(t->stack, STACK_FILL, n);
}
/// Bytes of the task's stack ever used (the deepest write below its top).
static size_t stack_used(const struct host_task *t)
{
    if (!t->stack) return 0;
    size_t i = 0;
    while (i < t->stackN && t->stack[i] == STACK_FILL) i++;
    return t->stackN - i;
}
// A fault in a guard page: the task that ran out of stack (this runs on the signal's own stack).
static void stack_fault(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    uint8_t *a = si->si_addr;
    for (int i = 0; i < ntasks; i++) {
        struct host_task *t = tasks[i];
        if (t->guard && a >= t->guard && a < t->guard + t->guardN) {
            char m[320];
            int k = snprintf(m, sizeof m, "host: stack overflow in task \"%s\": it asked for %u bytes on the board (%zu here, x%.1f); "
                             "give it a larger stack (xTaskCreate's size) or move big locals to the heap\n", t->name,
                             (unsigned)t->asked, t->stackN, stack_scale());
            if (write(2, m, (size_t)k) < 0) {}
            _exit(7);
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}
static void stack_fault_handler(void)
{
    static bool on;
    if (on) return;
    on = true;
    struct sigaction sa = { .sa_sigaction = stack_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}
#endif

// a task's stack comes out of internal RAM on the board (xTaskCreate*), or the pool its caps say (…WithCaps); a stack
// that doesn't fit is a failed create, as on the board
static uint32_t next_caps = MALLOC_CAP_INTERNAL;
BaseType_t host_task_create_caps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                 TaskHandle_t *out, BaseType_t core, uint32_t caps)
{
    next_caps = caps & MALLOC_CAP_SPIRAM ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL;
    BaseType_t r = xTaskCreatePinnedToCore(fn, name, stack, arg, prio, out, core);
    next_caps = MALLOC_CAP_INTERNAL;
    return r;
}
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core)
{
    if (stack && ntasks) {                         // (the stack's bytes, in their pool: a marker block stands for them)
        void *mark = heap_caps_malloc(stack, next_caps);
        if (!mark) { host_log('E', "task", "no room for task %s's %u-byte stack", name, (unsigned)stack); return pdFAIL; }
    }
    struct host_task *t = new_task(name, (int)prio, core == tskNO_AFFINITY ? 0 : core);
    t->fn = fn; t->arg = arg;
    stack_map(t, stack ? stack : 16384);           // (0: the board's main task, CONFIG_ESP_MAIN_TASK_STACK_SIZE)
    stack_fault_handler();
    pthread_attr_t at;
    pthread_attr_init(&at);
#ifdef _WIN32
    pthread_attr_setstacksize(&at, t->stackN);
#else
    pthread_attr_setstack(&at, t->stack, t->stackN);
#endif
    pthread_create(&t->th, &at, entry, t);
    pthread_attr_destroy(&at);
    if (out) *out = t;
    maybe_preempt();
    return pdPASS;
}

/// Every task's deepest stack use against what it asked for (× the scale); returns how many ran over.
int host_stack_report(FILE *f, bool print)
{
    int over = 0;
    for (int i = 0; i < ntasks; i++) {
        struct host_task *t = tasks[i];
        if (!t->stack) continue;
        size_t u = stack_used(t), lim = (size_t)(t->asked * stack_scale());
        bool bad = u > lim;
        over += bad;
        if (print && (bad || host_verbose)) fprintf(f, "  stack %-10s used %zu of %u bytes asked (x%.1f: %zu)%s\n", t->name, u,
                                                  (unsigned)t->asked, stack_scale(), lim, bad ? ": OVER" : "");
    }
    return over;
}
double host_stack_scale(void) { return stack_scale(); }

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    return xTaskCreatePinnedToCore(fn, name, stack, arg, prio, out, 0);
}

void host_task_start(TaskFunction_t fn, const char *name, int prio, void *arg)
{
    xTaskCreatePinnedToCore(fn, name, 0, arg, prio, NULL, 0);
}

void vTaskDelete(TaskHandle_t t)
{
    if (!t || t == cur) die();
    t->blk = B_DEAD;                       // another task: it just never runs again
}

void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio)
{
    (t ? t : cur)->prio = (int)prio;
    maybe_preempt();
}
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { return (UBaseType_t)(t ? t : cur)->prio; }
// the stack left at its lowest, in the board's bytes (what the host has left under its scaled size, over the scale)
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t)
{
    struct host_task *k = t ? t : cur;
    size_t u = stack_used(k), lim = (size_t)(k->asked * stack_scale());
    return (UBaseType_t)(u >= lim ? 0 : (lim - u) / stack_scale());
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return cur; }
char *pcTaskGetName(TaskHandle_t t) { struct host_task *k = t ? t : cur; return k ? k->name : "?"; }
/// The scenario driver (host.c, sim.c): it runs only while every firmware task waits, i.e. between frames.
bool host_on_driver(void) { return !cur || cur->id == 0; }

// ----- the task watchdog (esp_task_wdt_*): a watched task that isn't fed for 3 s of the fake clock (it blocked: a
// wait, a delay) or 5 s of the Mac's (it spins: an endless loop) stops the run with where it was (host_wdt_where) -----
#define WDT_FAKE_US 3000000
#define WDT_WALL_US 5000000
static const char *(*wdt_where)(void);
void host_wdt_where(const char *(*fn)(void)) { wdt_where = fn; }
static void wdt_bite(struct host_task *t, const char *why)
{
    fprintf(stderr, "host: watchdog: task \"%s\" not fed for %s; the frame loop was in: %s (on the board: a task-watchdog reset, "
                    "blamed on the app whose callback it was)\n", t->name, why, wdt_where ? wdt_where() : "?");
    fflush(stderr);
    _exit(6);
}
static int64_t wall_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000; }
static void *wdt_thread(void *arg)
{
    (void)arg;
    for (;;) {
        usleep(250000);
        struct host_task *t = cur;                 // (read without the lock: a stale read only delays a bite)
        if (t && t->wdt && t->blk == B_NONE && wall_now() - t->fedWall > WDT_WALL_US) wdt_bite(t, "5 s of the Mac's time while running");
    }
    return NULL;
}
static void wdt_check_fake(void)
{
    for (int i = 0; i < ntasks; i++)
        if (tasks[i]->wdt && tasks[i]->blk != B_DEAD && clock_us - tasks[i]->fed > WDT_FAKE_US) wdt_bite(tasks[i], "3 s of the device's time");
}
esp_err_t esp_task_wdt_add(TaskHandle_t t)
{
    static bool started;
    if (!started) { started = true; pthread_t th; pthread_create(&th, NULL, wdt_thread, NULL); pthread_detach(th); }
    struct host_task *k = t ? t : cur;
    k->wdt = true; k->fed = clock_us; k->fedWall = wall_now();
    return 0;
}
esp_err_t esp_task_wdt_reset(void) { if (cur) { cur->fed = clock_us; cur->fedWall = wall_now(); } return 0; }
esp_err_t esp_task_wdt_delete(TaskHandle_t t) { (t ? t : cur)->wdt = false; return 0; }

void vTaskDelay(TickType_t ticks)
{
    cur->blk = B_DELAY;
    cur->wake = clock_us + (int64_t)ticks * 1000;
    schedule();
    cur->blk = B_NONE; cur->wake = -1;
}

void host_sleep_until(double t)
{
    int64_t w = (int64_t)(t * 1e6 + 0.5);
    while (clock_us < w) {
        cur->blk = B_DELAY; cur->wake = w;
        schedule();
        cur->blk = B_NONE; cur->wake = -1;
    }
}

// ----- semaphores and queues -----

SemaphoreHandle_t xSemaphoreCreateBinary(void) { struct host_sem *s = calloc(1, sizeof *s); s->max = 1; return s; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { struct host_sem *s = calloc(1, sizeof *s); s->max = 1; s->count = 1; return s; }

static bool wait_for(blk_t kind, void *on, int64_t deadline, bool (*ok)(void *))
{
    while (!ok(on)) {
        if (deadline >= 0 && clock_us >= deadline) return false;
        cur->blk = kind; cur->on = on; cur->wake = deadline;
        schedule();
        cur->blk = B_NONE; cur->wake = -1;
    }
    return true;
}
static int64_t deadline_of(TickType_t wait) { return wait == portMAX_DELAY ? -1 : clock_us + (int64_t)wait * 1000; }
static bool sem_ok(void *p) { return ((struct host_sem *)p)->count > 0; }
static bool q_has(void *p) { return ((struct host_queue *)p)->n > 0; }
static bool q_room(void *p) { struct host_queue *q = p; return q->n < q->cap; }

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    if (!wait_for(B_SEM, s, deadline_of(wait), sem_ok)) return pdFALSE;
    s->count--;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (s->count >= s->max) return pdFALSE;
    s->count++;
    maybe_preempt();
    return pdTRUE;
}

QueueHandle_t xQueueCreate(UBaseType_t len, UBaseType_t item)
{
    struct host_queue *q = calloc(1, sizeof *q);
    q->cap = (int)len; q->item = (int)item; q->buf = calloc(len, item);
    return q;
}

void vQueueDelete(QueueHandle_t q) { if (q) { free(q->buf); free(q); } }

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    if (!wait_for(B_QSEND, q, deadline_of(wait), q_room)) return pdFALSE;
    memcpy(q->buf + ((q->head + q->n) % q->cap) * q->item, item, q->item);
    q->n++;
    maybe_preempt();
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait)
{
    if (!wait_for(B_QRECV, q, deadline_of(wait), q_has)) return pdFALSE;
    memcpy(item, q->buf + q->head * q->item, q->item);
    q->head = (q->head + 1) % q->cap; q->n--;
    maybe_preempt();
    return pdTRUE;
}

BaseType_t xQueuePeek(QueueHandle_t q, void *item, TickType_t wait)
{
    if (!wait_for(B_QRECV, q, deadline_of(wait), q_has)) return pdFALSE;
    memcpy(item, q->buf + q->head * q->item, q->item);
    return pdTRUE;
}

UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q) { return (UBaseType_t)(q->cap - q->n); }
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return (UBaseType_t)q->n; }

// ----- the rest of ESP-IDF that the drawing code touches -----

// Every heap_caps block is kept in a table (pointer → size, pool), so a run knows what's live in each pool, and its
// peak: internal RAM (anything not asked for in PSRAM: on the board that's the scarce one) and PSRAM.
//
// The pools are finite from the end of boot (host_heap_pools, at the first frame): what was live then plus the free
// space the board has then with a large app loaded and Wi-Fi up (the profile's internal_free_kb 30, psram_free_kb 4270,
// dma_largest_kb 28: design/os/performance.md and the board's log). Past it an allocation returns NULL, as on the
// board; heap_caps_get_free_size, _minimum_free_size and _largest_free_block say what's left (the OS's 5 s line and
// its floor warning read them). MALLOC_CAP_DMA is internal RAM, its largest block capped. `alloc fail POOL N` in a
// scenario makes the next N allocations from that pool fail (allocation-failure injection).
static size_t heap_used[2], heap_live[2], heap_peak[2];
static size_t heap_cap[2] = { (size_t)-1, (size_t)-1 }, heap_low[2] = { (size_t)-1, (size_t)-1 }, dma_cap = (size_t)-1;
static int fail_next[2];
#define HOST_CAP_MALLOC (1u << 30)                 // (probe_malloc's own: plain malloc's placement)
int host_alloc_fails;
char host_alloc_fail_first[160];
void host_heap_pools(double internal_kb, double psram_kb, double dma_kb)
{
    heap_cap[0] = heap_live[0] + (size_t)(internal_kb * 1024); heap_cap[1] = heap_live[1] + (size_t)(psram_kb * 1024);
    heap_low[0] = heap_cap[0] - heap_live[0]; heap_low[1] = heap_cap[1] - heap_live[1];
    dma_cap = (size_t)(dma_kb * 1024);
}
/// After the run: the harness's own work (sheets, films) isn't the firmware's: no limits, no injected failures
void host_heap_pools_off(void) { heap_cap[0] = heap_cap[1] = dma_cap = (size_t)-1; fail_next[0] = fail_next[1] = 0; }
/// PSRAM left from now, in KB (`alloc room KB`)
void host_heap_room(int kb) { heap_cap[1] = heap_live[1] + ((size_t)kb << 10); }
void host_alloc_fail(int pool, int n) { if (pool < 0) fail_next[0] = fail_next[1] = n; else fail_next[pool & 1] = n; }
static size_t pool_free(int p) { return heap_cap[p] == (size_t)-1 ? (p ? 8u << 20 : 200u << 10) : heap_cap[p] > heap_live[p] ? heap_cap[p] - heap_live[p] : 0; }
static int pool_of(uint32_t caps, size_t n)
{
    if (caps & MALLOC_CAP_SPIRAM) return 1;
    if (caps & HOST_CAP_MALLOC) return n <= 32 ? 0 : 1;   // plain malloc: CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=32
    return 0;                                      // any other heap_caps call: internal RAM (heap_caps prefers it)
}
/// Whether an allocation of n bytes from caps fits (and isn't injected to fail); a refusal is counted and named.
static bool heap_fits(size_t n, uint32_t caps)
{
    int p = pool_of(caps, n);
    bool ok = n <= pool_free(p) && !((caps & MALLOC_CAP_DMA) && n > dma_cap);
    if (fail_next[p] > 0) { fail_next[p]--; ok = false; }
    if (!ok) {
        if (!host_alloc_fails++)
            snprintf(host_alloc_fail_first, sizeof host_alloc_fail_first, "%zu bytes of %s (%zu free), task %s, t=%.3f", n,
                     p ? "PSRAM" : (caps & MALLOC_CAP_DMA) ? "DMA-capable internal RAM" : "internal RAM", pool_free(p), cur ? cur->name : "?", host_now());
        host_log('W', "heap", "allocation failed: %zu bytes of %s, %zu free", n, p ? "PSRAM" : "internal RAM", pool_free(p));
    }
    return ok;
}
#define HMAP (1 << 16)
static struct { void *p; size_t n; uint8_t pool; } hmap[HMAP];
static size_t hslot(void *p) { return ((uintptr_t)p >> 4) * 0x9E3779B1u & (HMAP - 1); }
static void heap_note(void *p, size_t n, uint32_t caps)
{
    int pool = pool_of(caps, n);
    heap_used[pool] += n;
    heap_live[pool] += n;
    if (heap_live[pool] > heap_peak[pool]) heap_peak[pool] = heap_live[pool];
    if (pool_free(pool) < heap_low[pool]) heap_low[pool] = pool_free(pool);
    for (size_t i = hslot(p), k = 0; k < HMAP; k++, i = (i + 1) & (HMAP - 1))
        if (!hmap[i].p || hmap[i].p == (void *)1) { hmap[i].p = p; hmap[i].n = n; hmap[i].pool = (uint8_t)pool; return; }
}
void *heap_caps_malloc(size_t n, uint32_t caps) { if (!heap_fits(n, caps)) return NULL; void *p = malloc(n ? n : 1); heap_note(p, n, caps); return p; }
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) { if (!heap_fits(n * size, caps)) return NULL; void *p = calloc(n ? n : 1, size ? size : 1); heap_note(p, n * size, caps); return p; }
void *heap_caps_realloc(void *old, size_t n, uint32_t caps)
{
    if (!old) return heap_caps_malloc(n, caps);
    void *q = heap_caps_malloc(n, caps);
    if (!q) return NULL;
    size_t had = 0;
    for (size_t i = hslot(old), k = 0; k < HMAP && hmap[i].p; k++, i = (i + 1) & (HMAP - 1)) if (hmap[i].p == old) { had = hmap[i].n; break; }
    memcpy(q, old, had && had < n ? had : n);      // (an untracked block: its size isn't known; the caller's n)
    heap_caps_free(old);
    return q;
}
// app code's plain malloc (probe.h, one-app builds): counted in the pool the board's malloc would use
void *probe_malloc(size_t n) { return heap_caps_malloc(n, HOST_CAP_MALLOC); }
void *probe_calloc(size_t n, size_t s) { return heap_caps_calloc(n, s, HOST_CAP_MALLOC); }
void *probe_realloc(void *p, size_t n) { return heap_caps_realloc(p, n, HOST_CAP_MALLOC); }
void probe_free(void *p) { heap_caps_free(p); }
void heap_caps_free(void *p)
{
    if (!p) return;
    for (size_t i = hslot(p), k = 0; k < HMAP && hmap[i].p; k++, i = (i + 1) & (HMAP - 1))
        if (hmap[i].p == p) { heap_live[hmap[i].pool] -= hmap[i].n; hmap[i].p = (void *)1; break; }   // 1: a tombstone
    free(p);
}
size_t host_heap_live(bool psram) { return heap_live[psram]; }
size_t host_heap_peak(bool psram) { return heap_peak[psram]; }
void host_heap_peak_reset(void) { heap_peak[0] = heap_live[0]; heap_peak[1] = heap_live[1]; }
size_t heap_caps_get_free_size(uint32_t caps) { return pool_free((caps & MALLOC_CAP_SPIRAM) ? 1 : 0); }
size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    size_t f = heap_caps_get_free_size(caps);
    return (caps & MALLOC_CAP_DMA) && dma_cap < f ? dma_cap : f;
}
size_t heap_caps_get_minimum_free_size(uint32_t caps) { int p = (caps & MALLOC_CAP_SPIRAM) ? 1 : 0; return heap_low[p] == (size_t)-1 ? pool_free(p) : heap_low[p]; }
size_t host_heap_used(bool psram) { return heap_used[psram]; }

static uint64_t rng = 0x9E3779B97F4A7C15ull;
void host_seed(uint64_t s) { rng = s * 0x9E3779B97F4A7C15ull + 0x2545F4914F6CDD1Dull; if (!rng) rng = 1; }
uint32_t esp_random(void)
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}

int host_verbose;
int host_errors;
char host_log_ring[HOST_LOG_RING][HOST_LOG_LINE];
int host_log_n;
void host_log(char level, const char *tag, const char *fmt, ...)
{
    if (level == 'E') host_errors++;
    {   // every line also goes to a ring the simulator's "log" command reads
        va_list aq;
        va_start(aq, fmt);
        char *line = host_log_ring[host_log_n % HOST_LOG_RING];
        int k = snprintf(line, HOST_LOG_LINE, "[%8.3f %c %s] ", host_now(), level, tag);
        if (k > 0 && k < HOST_LOG_LINE) vsnprintf(line + k, HOST_LOG_LINE - k, fmt, aq);
        host_log_n++;
        va_end(aq);
    }
    if (level != 'E' && !host_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%8.3f %c %s] ", host_now(), level, tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }

int host_frame_ms;                 // a scenario's `frame-ms N`

void esp_restart(void)
{
    fprintf(stderr, "host: esp_restart() at t=%.3f (on the board: a reboot)\n", host_now());
    exit(4);
}

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    crc = ~crc;
    while (len--) { crc ^= *buf++; for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1)); }
    return ~crc;
}

int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = (slen + 2) / 3 * 4;
    *olen = need;
    if (dlen < need + 1) return -0x2A;
    size_t o = 0;
    for (size_t i = 0; i < slen; i += 3) {
        uint32_t v = src[i] << 16 | (i + 1 < slen ? src[i + 1] << 8 : 0) | (i + 2 < slen ? src[i + 2] : 0);
        dst[o++] = T[v >> 18 & 63]; dst[o++] = T[v >> 12 & 63];
        dst[o++] = i + 1 < slen ? T[v >> 6 & 63] : '=';
        dst[o++] = i + 2 < slen ? T[v & 63] : '=';
    }
    dst[o] = 0;
    return 0;
}
