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
// abort(), a failed assert, the runtime giving up: a fault, not a quiet restart, so the stock keeps a dump of it with the
// calls that led here (Diagnostics, board.c dump_line)
extern void wp2_abort_trail(const uint32_t *sp);
void abort(void) { wp2_abort_trail(__builtin_frame_address(0)); __asm volatile("udf #0"); __builtin_unreachable(); }
void _exit(int code) { (void)code; abort(); }
