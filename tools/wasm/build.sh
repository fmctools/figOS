#!/bin/sh
# Builds an installable figOS app (tools/wasm/figos_app.h) to WebAssembly with wasi-sdk: build.sh app.c [out.wasm] [cflags…]
# wasi-sdk: $WASI_SDK, else ~/.figos-cache/wasi/wasi-sdk-*; tools/wasm/get-wasi-sdk.sh installs it (an official release).
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=$1; [ -n "$src" ] || { echo "usage: build.sh app.c [out.wasm] [cflags…]" >&2; exit 2; }
out=${2:-${src%.c}.wasm}
[ $# -ge 2 ] && shift 2 || shift 1
sdk=${WASI_SDK:-$(ls -d "$HOME"/.figos-cache/wasi/wasi-sdk-* 2>/dev/null | tail -1)}
[ -x "$sdk/bin/clang" ] || { echo "no wasi-sdk: run tools/wasm/get-wasi-sdk.sh (or set WASI_SDK)" >&2; exit 1; }
# no start function, no WASI calls (the target gives math.h and string.h): the exports are the callbacks; an 8 KB stack and 64 KB of memory to start (one page);
# __heap_base and __data_end exported: WAMR then gives the app only what it uses of that page (its statics and stack: no malloc);
# libc's pure parts (memcpy, sinf) come from wasi-libc without its I/O
"$sdk/bin/clang" --target=wasm32-wasip1 -O2 -nostdlib -I"$here" -I"$(dirname "$src")" \
    -Wl,--no-entry -Wl,--strip-debug -Wl,-z,stack-size=8192 -Wl,--initial-memory=65536 -Wl,--max-memory=262144 \
    -Wl,--export=__heap_base -Wl,--export=__data_end \
    -o "$out" "$src" "$@" -L"$sdk/share/wasi-sysroot/lib/wasm32-wasip1" -lc
echo "$out: $(wc -c < "$out" | tr -d ' ') bytes"
