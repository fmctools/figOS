// newlib's system calls: the C heap grows inside the bridge's arena (wp2_arena); there are no files, no console and
// no processes.
#include <errno.h>
#include <stdint.h>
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

// ponytail: the arena not yet claimed by malloc, not what malloc holds free; enough for figOS's "low memory" checks
size_t wp2_heap_free(void) { return brk ? (size_t)(end - brk) : 0; }

int _close(int fd) { (void)fd; errno = EBADF; return -1; }
int _fstat(int fd, struct stat *st) { (void)fd; st->st_mode = S_IFCHR; return 0; }
int _isatty(int fd) { (void)fd; return 1; }
int _lseek(int fd, int off, int how) { (void)fd; (void)off; (void)how; errno = ESPIPE; return -1; }
int _open(const char *path, int flags, int mode) { (void)path; (void)flags; (void)mode; errno = ENOENT; return -1; }
int _read(int fd, char *buf, int n) { (void)fd; (void)buf; (void)n; return 0; }
int _write(int fd, const char *buf, int n) { (void)fd; (void)buf; return n; }
int _getpid(void) { return 1; }
int _kill(int pid, int sig) { (void)pid; (void)sig; errno = EINVAL; return -1; }
int _gettimeofday(void *tv, void *tz) { (void)tv; (void)tz; errno = ENOSYS; return -1; }
extern void wp2_exit(int code) __attribute__((noreturn));
void _exit(int code) { wp2_exit(code); }
