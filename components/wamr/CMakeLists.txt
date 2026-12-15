# WAMR (Bytecode Alliance wasm-micro-runtime 2.4.5, Apache-2.0 WITH LLVM-exception: wamr/LICENSE), the subset figOS
# runs installed apps with (design/os/installable-apps.md). The sources are WAMR's own, unchanged; srcs.txt lists the
# ones built, and the host simulator (tools/host/Makefile) builds the same list with the same options (wamr.mk).
#
# The mode: FIG_WASM_MODE (CMake variable or environment) = fast (the default: fast-interp), classic, or aot (adds the
# AOT loader for modules compiled by wamrc for Xtensa; the interpreter stays).
if(DEFINED ENV{FIG_WASM_MODE})
  set(FIG_WASM_MODE $ENV{FIG_WASM_MODE} CACHE STRING "WAMR's mode: fast, classic or aot" FORCE)
endif()
set(FIG_WASM_MODE fast CACHE STRING "WAMR's mode: fast, classic or aot")

set(W ${CMAKE_CURRENT_LIST_DIR}/wamr/core)
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/srcs.txt core_srcs)
set(srcs "")
foreach(s ${core_srcs})
  list(APPEND srcs ${CMAKE_CURRENT_LIST_DIR}/${s})
endforeach()
list(APPEND srcs ${W}/shared/platform/esp-idf/espidf_malloc.c ${CMAKE_CURRENT_LIST_DIR}/port/espidf_memmap.c
                 ${W}/shared/platform/esp-idf/espidf_platform.c ${CMAKE_CURRENT_LIST_DIR}/port/espidf_thread.c
                 ${W}/shared/platform/esp-idf/espidf_clock.c ${W}/shared/platform/common/libc-util/libc_errno.c
                 ${W}/iwasm/common/arch/invokeNative_xtensa.s)
set(fast 1)
set(aot 0)
if(FIG_WASM_MODE STREQUAL "classic")
  set(fast 0)
  list(APPEND srcs ${W}/iwasm/interpreter/wasm_interp_classic.c)
elseif(FIG_WASM_MODE STREQUAL "aot")
  set(aot 1)
  list(APPEND srcs ${W}/iwasm/interpreter/wasm_interp_fast.c ${W}/iwasm/aot/aot_loader.c ${W}/iwasm/aot/aot_runtime.c
                   ${W}/iwasm/aot/aot_intrinsic.c ${W}/iwasm/aot/arch/aot_reloc_xtensa.c)
else()
  list(APPEND srcs ${W}/iwasm/interpreter/wasm_interp_fast.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "wamr/core/iwasm/include"
                       PRIV_INCLUDE_DIRS "wamr/core" "wamr/core/iwasm/common" "wamr/core/iwasm/interpreter" "wamr/core/iwasm/aot"
                                         "wamr/core/shared/utils" "wamr/core/shared/mem-alloc" "wamr/core/shared/platform/esp-idf"
                                         "wamr/core/shared/platform/include" "wamr/core/shared/platform/common/libc-util"
                       REQUIRES pthread lwip esp_timer esp_mm esp_hw_support)

# The options (the same in wamr.mk for the simulator): the interpreter with bounds checks in software (the ESP32-S3 has
# no MMU guard pages to trap on), instruction metering (a callback's budget), bulk memory (what clang emits for
# memcpy/memset), no WASI and no libc (an app imports figOS's API and nothing else), no threads, the full loader (it
# validates every module: the mini loader trusts it).
target_compile_definitions(${COMPONENT_LIB} PUBLIC
    BH_PLATFORM_ESP_IDF BUILD_TARGET_XTENSA BUILD_TARGET="XTENSA" BH_MALLOC=wasm_runtime_malloc BH_FREE=wasm_runtime_free
    WASM_ENABLE_INTERP=1 WASM_ENABLE_FAST_INTERP=${fast} WASM_ENABLE_AOT=${aot} WASM_ENABLE_JIT=0 WASM_ENABLE_FAST_JIT=0
    WASM_ENABLE_LIBC_BUILTIN=0 WASM_ENABLE_LIBC_WASI=0 WASM_ENABLE_MULTI_MODULE=0 WASM_ENABLE_MINI_LOADER=0
    WASM_ENABLE_SHARED_MEMORY=0 WASM_ENABLE_THREAD_MGR=0 WASM_ENABLE_BULK_MEMORY=1 WASM_ENABLE_REF_TYPES=0
    WASM_ENABLE_SIMD=0 WASM_ENABLE_GC=0 WASM_ENABLE_INSTRUCTION_METERING=1 WASM_ENABLE_QUICK_AOT_ENTRY=0
    WASM_ENABLE_AOT_INTRINSICS=${aot} WASM_DISABLE_HW_BOUND_CHECK=1 WASM_DISABLE_STACK_HW_BOUND_CHECK=1
    WASM_DISABLE_WAKEUP_BLOCKING_OP=1 WASM_ENABLE_SHRUNK_MEMORY=1 WASM_MEM_DUAL_BUS_MIRROR=1
    WASM_ENABLE_WAMR_COMPILER=0 WASM_ENABLE_LOAD_CUSTOM_SECTION=0 WASM_ENABLE_DUMP_CALL_STACK=0
    WASM_ENABLE_MEMORY_PROFILING=0 WASM_ENABLE_PERF_PROFILING=0 WASM_ENABLE_LIB_PTHREAD=0 WASM_ENABLE_LIB_WASI_THREADS=0)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -std=gnu99 -Wno-format -Wno-unused-parameter -Wno-unused-variable
                       -Wno-unused-function -Wno-unused-but-set-variable -Wno-maybe-uninitialized)
