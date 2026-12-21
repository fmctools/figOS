// newlib's system calls: the C heap grows inside the bridge's arena (wp2_arena); there are no files, no console and
// no processes.
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#include "wp2.h"
#include "wp2_platform.h"

static uint8_t *brk, *end;

void *_sbrk(ptrdiff_t n)
{
    if (!brk) {
        size_t bytes = 0;
        brk = wp2_arena(&bytes);
        if (!brk) { errno = ENOMEM; return (void *)-1; }
        end = brk + bytes;
    }
    if (n > end - brk || brk + n < (uint8_t *)0) { errno = ENOMEM; return (void *)-1; }
    void *old = brk;
    brk += n;
    return old;
}

// ----- who holds the heap: malloc, calloc, realloc and free wrapped at the link (shell/build.rs --wrap), each live block
// kept with its caller (heap_caps_* pass their own caller: rtos.c). Console `mem top` (board.c). newlib's own calls
// to _malloc_r (stdio's buffers) aren't seen. ponytail: an open-addressed table of MT_N blocks, ~72 KB; past it a
// block goes untracked (counted), and a race with another thread's malloc can lose an entry: a measurement, not a ledger
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
#define MT_N 6144
typedef struct { void *p; uint32_t at, n; } mt_t;
static mt_t *mt;
static uint32_t mt_lost;
static uint32_t mt_slot(void *p) { return ((uint32_t)(uintptr_t)p >> 3) * 2654435761u % MT_N; }
static void mt_put(void *p, size_t n, void *at)
{
    if (!p) return;
    if (!mt && !(mt = __real_calloc(MT_N, sizeof *mt))) { mt_lost++; return; }
    for (uint32_t i = mt_slot(p), k = 0; k < 64; k++, i = (i + 1) % MT_N)
        if (!mt[i].p || mt[i].p == p) { mt[i] = (mt_t){ p, (uint32_t)(uintptr_t)at & ~1u, (uint32_t)n }; return; }
    mt_lost++;
}
static void mt_drop(void *p)
{
    if (!p || !mt) return;
    for (uint32_t i = mt_slot(p), k = 0; k < 64; k++, i = (i + 1) % MT_N)
        if (mt[i].p == p) {
            // backward-shift delete keeps the probe chains whole
            uint32_t j = i;
            for (;;) {
                mt[i].p = NULL;
                for (;;) {
                    j = (j + 1) % MT_N;
                    if (!mt[j].p) return;
                    uint32_t h = mt_slot(mt[j].p);
                    if (i <= j ? (i < h && h <= j) : (i < h || h <= j)) continue;
                    break;
                }
                mt[i] = mt[j];
                i = j;
            }
        }
}
void *wp2_malloc_at(size_t n, void *at) { void *p = __real_malloc(n); mt_put(p, n, at); return p; }
void *wp2_calloc_at(size_t n, size_t s, void *at) { void *p = __real_calloc(n, s); mt_put(p, n * s, at); return p; }
void *wp2_realloc_at(void *o, size_t n, void *at)
{
    void *p = __real_realloc(o, n);
    if (p || !n) mt_drop(o);
    mt_put(p, n, at);
    return p;
}
void *__wrap_malloc(size_t n) { return wp2_malloc_at(n, __builtin_return_address(0)); }
void *__wrap_calloc(size_t n, size_t s) { return wp2_calloc_at(n, s, __builtin_return_address(0)); }
void *__wrap_realloc(void *p, size_t n) { return wp2_realloc_at(p, n, __builtin_return_address(0)); }
void __wrap_free(void *p) { mt_drop(p); __real_free(p); }
// the live blocks summed by caller, biggest first: up to `max` of them into at/bytes/count; returns how many; *lost:
// blocks the table had no room for
int wp2_mem_top(uint32_t *at, uint32_t *bytes, uint32_t *count, int max, uint32_t *lost)
{
    *lost = mt_lost;
    if (!mt) return 0;
    enum { G = 512 };
    uint32_t *ga = __real_calloc(G * 3, sizeof *ga);
    if (!ga) return -1;
    uint32_t *gb = ga + G, *gc = ga + 2 * G;
    int ng = 0;
    for (int i = 0; i < MT_N; i++) {
        if (!mt[i].p) continue;
        int g = 0;
        while (g < ng && ga[g] != mt[i].at) g++;
        if (g == ng) { if (ng == G) continue; ga[ng++] = mt[i].at; }
        gb[g] += mt[i].n; gc[g]++;
    }
    int n = 0;
    for (; n < max; n++) {
        int m = -1;
        for (int g = 0; g < ng; g++) if (gb[g] && (m < 0 || gb[g] > gb[m])) m = g;
        if (m < 0) break;
        at[n] = ga[m]; bytes[n] = gb[m]; count[n] = gc[m];
        gb[m] = 0;
    }
    __real_free(ga);
    return n;
}

// ponytail: the arena not yet claimed by malloc, not what malloc holds free; enough for figOS's "low memory" checks
size_t wp2_heap_free(void) { return brk ? (size_t)(end - brk) : 0; }

int _close(int fd) { (void)fd; errno = EBADF; return -1; }
int _fstat(int fd, struct stat *st) { (void)fd; st->st_mode = S_IFCHR; return 0; }
int _isatty(int fd) { (void)fd; return 1; }
int _lseek(int fd, int off, int how) { (void)fd; (void)off; (void)how; errno = ESPIPE; return -1; }
int _open(const char *path, int flags, int mode) { (void)path; (void)flags; (void)mode; errno = ENOENT; return -1; }
int _read(int fd, char *buf, int n) { (void)fd; (void)buf; (void)n; return 0; }
// stdout's "@…" lines (the console's answers: @OK, @ERR, @APP) go to the BLE host, one message a line, cut at 128
// bytes; everything else goes nowhere. Not "@OK app data": one a piece, they filled the outbox (4 messages) and the
// next command's answers were lost (`app end` says if all came). A full outbox is waited out (up to 2 s a line: `logs
// 80` sent 3 of its lines before), a host that isn't listening drops the line.
int _write(int fd, const char *buf, int n)
{
    static char line[128];
    static int len;
    static bool drop;
    (void)fd;
    for (int i = 0; i < n; i++) {
        if (buf[i] == '\n') {
            if (len && line[0] == '@' && !(len > 12 && !memcmp(line, "@OK app data", 12)))
                for (int t = 0; wp2_link_send(line, (uint32_t)len) == -11 && t < 400; t++) wp2_sleep(5);   // -11: full
            len = 0;
            drop = false;
        } else if (len < (int)sizeof line && !drop) line[len++] = buf[i];
        else drop = true;
    }
    return n;
}
int _getpid(void) { return 1; }
int _kill(int pid, int sig) { (void)pid; (void)sig; errno = EINVAL; return -1; }
int _gettimeofday(void *tv, void *tz) { (void)tv; (void)tz; errno = ENOSYS; return -1; }
extern void wp2_exit(int code) __attribute__((noreturn));
void _exit(int code) { wp2_exit(code); }
