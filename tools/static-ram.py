#!/usr/bin/env python3
"""Static internal RAM: what the OS's own .data/.bss take, where on the board that is internal RAM.

  tools/static-ram.py host OBJ_DIR [--budget KB]    the host harness's OS objects (tools/host/build/…/os/*.o): .data, .bss
                                                    and common per object; FAIL past the budget (make test runs it)
  tools/static-ram.py elf FIRMWARE.elf [--top N]    a board build: DIRAM taken by .data, .bss and IRAM code (internal RAM
                                                    the heap never gets), and the largest objects in it (figos check)

On the ESP32-S3 every static of the OS's (a buffer at file scope, a `static` array in a function) sits in internal RAM,
which is the network's (Wi-Fi, TLS) and the panel's DMA bands; the 2026-10-18 icon rounds put 4.6 KB of working buffers
there and the board's lowest free internal RAM fell under its 30 KB floor. Host objects are 64-bit (pointers take 8
bytes, not 4), so the host budget is in host bytes.
"""
import glob, os, re, shutil, struct, subprocess, sys


def object_static_bytes(o):
    """A host object's .data + .bss (+ common): Apple's `size -m` on the Mac (Mach-O sections), `llvm-size -A` or GNU
    `size -A` elsewhere (ELF on Linux, COFF on Windows: .data*, .bss*; commons land in .bss there)."""
    if sys.platform == 'darwin':
        out = subprocess.run(['size', '-m', o], capture_output=True, text=True).stdout
        return sum(int(m.group(1)) for sec in ('__data', '__bss', '__common')
                   for m in re.finditer(rf'Section \(__DATA, {sec}\): (\d+)', out))
    msys = os.path.join(os.environ.get('MSYS2_ROOT') or r'C:\msys64', 'clang64', 'bin')     # (Windows, outside MSYS2)
    tool = shutil.which('llvm-size') or shutil.which('size') or (shutil.which('llvm-size', path=msys) if sys.platform == 'win32' else None)
    if not tool: raise SystemExit('static RAM: no llvm-size or size on PATH (Windows: MSYS2 clang64; Linux: binutils)')
    out = subprocess.run([tool, '-A', o], capture_output=True, text=True).stdout
    n = 0
    for l in out.splitlines():
        w = l.split()
        if len(w) >= 2 and re.match(r'\.(data|bss)(\.|$)', w[0]) and w[1].isdigit(): n += int(w[1])
    return n


def host(objdir, budget_kb):
    rows = []
    for o in sorted(glob.glob(os.path.join(objdir, '*.o'))):
        rows.append((object_static_bytes(o), os.path.basename(o)))
    if not rows:
        print(f'  FAIL OS static RAM: no objects in {objdir}'); return 1
    total = sum(n for n, _ in rows)
    top = ', '.join(f'{name[:-2]} {n / 1024:.1f}' for n, name in sorted(rows, reverse=True)[:5])
    ok = budget_kb is None or total <= budget_kb * 1024
    lim = f' (budget {budget_kb} KB)' if budget_kb is not None else ''
    print(f'{"ok  " if ok else "FAIL"} OS static RAM: {total / 1024:.1f} KB of .data/.bss on the host{lim}; largest: {top} KB')
    if not ok:
        print('     on the board these are internal RAM: put working buffers in PSRAM (heap_caps_calloc(…, MALLOC_CAP_SPIRAM)'
              ' at first use), or raise the budget in tools/host/Makefile with the board measured (lowest free internal ≥ 30 KB)')
    return 0 if ok else 1


# the S3's internal SRAM as the data bus (DRAM) and the instruction bus (IRAM) see it; code in IRAM takes the same SRAM
DRAM = (0x3FC88000, 0x3FD00000)
IRAM = (0x40370000, 0x403E0000)
DIRAM_TOTAL = 341760          # what idf.py size calls DIRAM on the ESP32-S3


def elf(path, topn):
    b = open(path, 'rb').read()
    if b[:4] != b'\x7fELF' or b[4] != 1: sys.exit(f'{path}: not a 32-bit ELF')
    shoff, = struct.unpack_from('<I', b, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', b, 0x2E)
    secs = [struct.unpack_from('<IIIIIIIIII', b, shoff + i * shentsize) for i in range(shnum)]
    strtab = secs[shstrndx]
    name = lambda off, tab: b[tab[4] + off:b.index(b'\0', tab[4] + off)].decode()
    data = bss = iram = 0
    for s in secs:
        nm, typ, flags, addr, off, size = s[0], s[1], s[2], s[3], s[4], s[5]
        if not (flags & 2) or size == 0: continue          # SHF_ALLOC
        if name(nm, strtab).endswith('.dummy'): continue    # .dram0.dummy: the IRAM code's span as the data bus sees it
        if DRAM[0] <= addr < DRAM[1]:
            if typ == 8: bss += size                        # SHT_NOBITS
            else: data += size
        elif IRAM[0] <= addr < IRAM[1]: iram += size
    total = data + bss + iram
    print(f'  static DIRAM {total / 1024:.1f} KB of {DIRAM_TOTAL / 1024:.0f}: .data {data / 1024:.1f}, .bss {bss / 1024:.1f}, '
          f'IRAM code {iram / 1024:.1f} ({os.path.relpath(path)})')
    sym = next((s for s in secs if s[1] == 2), None)        # SHT_SYMTAB
    if sym and topn:
        st = secs[sym[6]]
        objs = []
        for i in range(sym[5] // 16):
            st_name, value, size, info = struct.unpack_from('<IIIB', b, sym[4] + i * 16)
            if (info & 15) == 1 and size >= 256 and DRAM[0] <= value < DRAM[1]:     # STT_OBJECT
                objs.append((size, name(st_name, st)))
        objs.sort(reverse=True)
        print('  largest: ' + ', '.join(f'{n} {s}' for s, n in objs[:topn]))
    return 0


def main():
    a = sys.argv[1:]
    if len(a) < 2 or a[0] not in ('host', 'elf'): print(__doc__); sys.exit(2)
    opt = lambda k, d=None: a[a.index(k) + 1] if k in a else d
    if a[0] == 'host':
        bud = opt('--budget')
        sys.exit(host(a[1], float(bud) if bud else None))
    sys.exit(elf(a[1], int(opt('--top', 8))))


if __name__ == '__main__':
    main()
