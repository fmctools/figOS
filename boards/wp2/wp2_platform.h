// Between the platform layer's own files.
#pragma once
#include <stddef.h>
#include <stdint.h>

// rtos.c: runs figOS's tasks until none is left
void wp2_rtos_run(void);
// board.c: takes pending input events into the board state, waiting up to timeout_ms for the first one
void wp2_input_poll(uint32_t timeout_ms);
// syscalls.c: bytes the C heap can still grow by
size_t wp2_heap_free(void);
