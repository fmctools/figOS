#!/bin/sh
# wasi-sdk 34 (WebAssembly/wasi-sdk's official release, its SHA-256 pinned here) into ~/.figos-cache/wasi: the compiler
# tools/wasm/build.sh builds installable apps with. Only for building apps: the simulator and the board don't need it.
set -e
V=34
case "$(uname -s)-$(uname -m)" in
  Darwin-arm64) A=arm64-macos; S=9c59398106b417f8f14913380fdf0097a8cc0ff4af9eb3ce0065a859e88d49e9 ;;
  Darwin-x86_64) A=x86_64-macos; S=87d27fa8adc68dee59bfbf2e22a6d34ef717c34d6bf1d8af2a56fc929d9ce0eb ;;
  Linux-x86_64) A=x86_64-linux; S=b761e3a0721dbae9c09a0059e5fdb2bf917d1b4a8a7b430fb3b5aafb0984b2c4 ;;
  Linux-aarch64|Linux-arm64) A=arm64-linux; S=f7e243dff54d60bcc576e94d6166b69f410f2500ae4a9ceef34315be10e77971 ;;
  *) echo "no wasi-sdk $V for $(uname -s) $(uname -m) here: get one from https://github.com/WebAssembly/wasi-sdk/releases and set WASI_SDK" >&2; exit 1 ;;
esac
D="$HOME/.figos-cache/wasi"
[ -x "$D/wasi-sdk-$V.0-$A/bin/clang" ] && { echo "$D/wasi-sdk-$V.0-$A"; exit 0; }
mkdir -p "$D/dl"
F="$D/dl/wasi-sdk-$V.0-$A.tar.gz"
curl -fL -o "$F" "https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-$V/wasi-sdk-$V.0-$A.tar.gz"
got=$(shasum -a 256 "$F" 2>/dev/null || sha256sum "$F"); got=${got%% *}
[ "$got" = "$S" ] || { rm -f "$F"; echo "the download's SHA-256 is $got, not $S: not installed" >&2; exit 1; }
tar xzf "$F" -C "$D"
echo "$D/wasi-sdk-$V.0-$A"
