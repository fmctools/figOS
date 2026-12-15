# WAMR for the host simulator (tools/host/Makefile) and the Mac benchmark (tools/wasm/bench/host.sh): the sources of
# srcs.txt and the options of CMakeLists.txt, for macOS or Linux on arm64 or x86-64. Set WAMR_DIR (this folder) first.
# WAMR_MODE: fast (fast-interp, the board's) or classic.
WAMR_MODE ?= fast
WAMR_UNAME := $(shell uname -s)
WAMR_ARCH := $(shell uname -m)
WAMR_CORE = $(WAMR_DIR)/wamr/core
ifeq ($(WAMR_UNAME),Darwin)
WAMR_PLAT = darwin
WAMR_PLAT_DEF = BH_PLATFORM_DARWIN
else
WAMR_PLAT = linux
WAMR_PLAT_DEF = BH_PLATFORM_LINUX
endif
ifneq ($(filter arm64 aarch64,$(WAMR_ARCH)),)
WAMR_TARGET = AARCH64
WAMR_INVOKE = $(WAMR_CORE)/iwasm/common/arch/invokeNative_aarch64.s
else
WAMR_TARGET = X86_64
WAMR_INVOKE = $(WAMR_CORE)/iwasm/common/arch/invokeNative_em64.s
endif
WAMR_SRCS = $(addprefix $(WAMR_DIR)/,$(shell cat $(WAMR_DIR)/srcs.txt)) \
            $(WAMR_CORE)/shared/platform/$(WAMR_PLAT)/platform_init.c $(WAMR_CORE)/shared/platform/common/memory/mremap.c \
            $(addprefix $(WAMR_CORE)/shared/platform/common/posix/,posix_blocking_op.c posix_malloc.c posix_memmap.c posix_sleep.c posix_thread.c posix_time.c)
ifeq ($(WAMR_MODE),classic)
WAMR_SRCS += $(WAMR_CORE)/iwasm/interpreter/wasm_interp_classic.c
WAMR_FAST = 0
else
WAMR_SRCS += $(WAMR_CORE)/iwasm/interpreter/wasm_interp_fast.c
WAMR_FAST = 1
endif
WAMR_DEFS = -D$(WAMR_PLAT_DEF) -DBUILD_TARGET_$(WAMR_TARGET) -DBUILD_TARGET=\"$(WAMR_TARGET)\" -DBH_MALLOC=wasm_runtime_malloc -DBH_FREE=wasm_runtime_free \
    -DWASM_ENABLE_INTERP=1 -DWASM_ENABLE_FAST_INTERP=$(WAMR_FAST) -DWASM_ENABLE_AOT=0 -DWASM_ENABLE_JIT=0 -DWASM_ENABLE_FAST_JIT=0 \
    -DWASM_ENABLE_LIBC_BUILTIN=0 -DWASM_ENABLE_LIBC_WASI=0 -DWASM_ENABLE_MULTI_MODULE=0 -DWASM_ENABLE_MINI_LOADER=0 \
    -DWASM_ENABLE_SHARED_MEMORY=0 -DWASM_ENABLE_THREAD_MGR=0 -DWASM_ENABLE_BULK_MEMORY=1 -DWASM_ENABLE_REF_TYPES=0 \
    -DWASM_ENABLE_SIMD=0 -DWASM_ENABLE_GC=0 -DWASM_ENABLE_INSTRUCTION_METERING=$(or $(WAMR_METER),1) -DWASM_ENABLE_QUICK_AOT_ENTRY=0 \
    -DWASM_ENABLE_AOT_INTRINSICS=0 -DWASM_DISABLE_HW_BOUND_CHECK=1 -DWASM_DISABLE_STACK_HW_BOUND_CHECK=1 \
    -DWASM_DISABLE_WAKEUP_BLOCKING_OP=1 -DWASM_ENABLE_SHRUNK_MEMORY=1 -DWASM_ENABLE_WAMR_COMPILER=0 \
    -DWASM_ENABLE_LOAD_CUSTOM_SECTION=0 -DWASM_ENABLE_DUMP_CALL_STACK=0 -DWASM_ENABLE_MEMORY_PROFILING=0 \
    -DWASM_ENABLE_PERF_PROFILING=0 -DWASM_ENABLE_LIB_PTHREAD=0 -DWASM_ENABLE_LIB_WASI_THREADS=0
WAMR_INC = -I$(WAMR_CORE) -I$(WAMR_CORE)/iwasm/include -I$(WAMR_CORE)/iwasm/common -I$(WAMR_CORE)/iwasm/interpreter \
    -I$(WAMR_CORE)/shared/utils -I$(WAMR_CORE)/shared/mem-alloc -I$(WAMR_CORE)/shared/platform/$(WAMR_PLAT) \
    -I$(WAMR_CORE)/shared/platform/include
WAMR_CFLAGS = -std=gnu99 -O2 -g -ffunction-sections -fdata-sections -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-unused-but-set-variable -Wno-format $(WAMR_DEFS) $(WAMR_INC)
