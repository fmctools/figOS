// WAMR's platform on the CMF Watch Pro 2 (boards/wp2/wamr/wamr_wp2.c): one thread (figOS's), newlib, no files, no
// sockets. Only what WAMR's core needs with figOS's options (components/wamr/wamr.mk: no WASI, no threads).
#ifndef _PLATFORM_INTERNAL_H
#define _PLATFORM_INTERNAL_H

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef BH_PLATFORM_WP2
#define BH_PLATFORM_WP2
#endif

typedef uintptr_t korp_tid;
typedef int korp_mutex;
typedef int korp_cond;
typedef uintptr_t korp_thread;
typedef int korp_rwlock;
typedef unsigned int korp_sem;

#define OS_THREAD_MUTEX_INITIALIZER 0
#define BH_APPLET_PRESERVED_STACK_SIZE (2 * BH_KB)
#define BH_THREAD_DEFAULT_PRIORITY 0

static inline int os_getpagesize(void) { return 4096; }

typedef int os_file_handle;
typedef void *os_dir_stream;
typedef int os_raw_file_handle;
static inline os_file_handle os_get_invalid_handle(void) { return -1; }

#endif
