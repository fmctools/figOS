// WAMR's platform functions on the CMF Watch Pro 2: installed apps run on figOS's one thread (sys/wasm_apps.c), so
// locks are no-ops and the thread is a constant; linear memory is the C heap (the arena, wp2_arena), zeroed as mmap
// gives it; WAMR's messages go to figOS's log.
#include "platform_api_vmcore.h"

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "wamr";

int bh_platform_init(void) { return 0; }
void bh_platform_destroy(void) {}

void *os_malloc(unsigned size) { return malloc(size); }
void *os_realloc(void *ptr, unsigned size) { return realloc(ptr, size); }
void os_free(void *ptr) { free(ptr); }

int os_vprintf(const char *format, va_list ap)
{
    char line[160];
    int n = vsnprintf(line, sizeof line, format, ap);
    size_t k = strlen(line);
    while (k && line[k - 1] == '\n') line[--k] = 0;
    if (k) ESP_LOGW(TAG, "%s", line);
    return n;
}
int os_printf(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int n = os_vprintf(format, ap);
    va_end(ap);
    return n;
}

uint64 os_time_get_boot_us(void) { return (uint64)esp_timer_get_time(); }
uint64 os_time_thread_cputime_us(void) { return os_time_get_boot_us(); }

korp_tid os_self_thread(void) { return 1; }
// ponytail: no native stack boundary, so WAMR skips its native stack check; the interpreter uses under 2 KB of figOS's
// 16 KB thread stack (design/os/installable-apps.md), and the operand stack (8 KB) is checked by WAMR itself
uint8 *os_thread_get_stack_boundary(void) { return NULL; }
void os_thread_jit_write_protect_np(bool enabled) { (void)enabled; }

int os_mutex_init(korp_mutex *m) { *m = 0; return BHT_OK; }
int os_recursive_mutex_init(korp_mutex *m) { *m = 0; return BHT_OK; }
int os_mutex_destroy(korp_mutex *m) { (void)m; return BHT_OK; }
int os_mutex_lock(korp_mutex *m) { (void)m; return BHT_OK; }
int os_mutex_unlock(korp_mutex *m) { (void)m; return BHT_OK; }

void *os_mmap(void *hint, size_t size, int prot, int flags, os_file_handle file)
{
    (void)hint; (void)prot; (void)flags; (void)file;
    return size ? calloc(1, size) : NULL;
}
void os_munmap(void *addr, size_t size) { (void)size; free(addr); }
int os_mprotect(void *addr, size_t size, int prot) { (void)addr; (void)size; (void)prot; return 0; }
void os_dcache_flush(void) {}
void os_icache_flush(void *start, size_t len) { (void)start; (void)len; }
