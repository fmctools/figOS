#!/bin/sh
# Runs a benchmark build in Espressif's QEMU (idf_tools.py install qemu-xtensa): qemu.sh build-fast. With -icount
# shift=2 every instruction takes 4 ns of the machine's time, about one cycle at 240 MHz: the cycle counts it prints are
# instructions executed (IPC 1), not the board's time (caches and PSRAM make the board slower: measure there).
set -e
b=${1:-build-fast}
cd "$(dirname "$0")/$b"
esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o qemu_flash.bin @flash_args >/dev/null
[ -f qemu_efuse.bin ] || head -c 1024 /dev/zero > qemu_efuse.bin
q=$(ls -d "$HOME"/.espressif/tools/qemu-xtensa/*/qemu/bin | tail -1)/qemu-system-xtensa
( "$q" -M esp32s3 -m 32M -icount shift=2 -nographic -drive file=qemu_flash.bin,if=mtd,format=raw \
    -drive file=qemu_efuse.bin,if=none,format=raw,id=efuse -global driver=nvram.esp32s3.efuse,property=drive,value=efuse \
    -global driver=timer.esp32s3.timg,property=wdt_disable,value=true -global driver=ssi_psram,property=is_octal,value=true \
    -serial mon:stdio & echo $! > qemu.pid ) | while IFS= read -r l; do
    case "$l" in @*|*Guru*|*abort*|*Backtrace*|*EXCVADDR*|*PC*|*Backtrace*) echo "$l";; esac
    case "$l" in @END*|*Backtrace*) kill "$(cat qemu.pid)" 2>/dev/null; break;; esac
done
