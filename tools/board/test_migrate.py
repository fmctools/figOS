#!/usr/bin/env python3
"""The migration's plan (bin/figos-board plan()): layout 1 → 2 erases only the new partitions and never nvs or figstore;
a second run (or a board a plain flash already moved) erases nothing. Run: python3 tools/board/test_migrate.py"""
import importlib.machinery, importlib.util, os, sys

here = os.path.dirname(os.path.abspath(__file__))
loader = importlib.machinery.SourceFileLoader('figos_board', os.path.join(here, '..', '..', 'bin', 'figos-board'))
spec = importlib.util.spec_from_loader('figos_board', loader)
fb = importlib.util.module_from_spec(spec)
loader.exec_module(fb)


def table(csv):
    out = {}
    for line in open(csv):
        line = line.split('#')[0].strip()
        if not line: continue
        name, t, st, off, size = [x.strip() for x in line.split(',')[:5]]
        types = {'app': 0, 'data': 1}
        subs = {'nvs': 2, 'ota': 0, 'phy': 1, 'nvs_keys': 4, 'coredump': 3, 'ota_0': 0x10, 'ota_1': 0x11, 'spiffs': 0x82}
        out[name] = (types[t], subs.get(st, int(st, 0) if st.startswith('0x') else 0), int(off, 0), int(size, 0))
    return out


L1 = {'nvs': (1, 2, 0x9000, 0x6000), 'otadata': (1, 0, 0xf000, 0x2000), 'phy_init': (1, 1, 0x11000, 0x1000),
      'ota_0': (0, 0x10, 0x20000, 0x800000), 'ota_1': (0, 0x11, 0x820000, 0x800000),
      'assets': (1, 0x82, 0x1020000, 0xde0000), 'figstore': (1, 0x40, 0x1e00000, 0x200000)}
L2 = table(os.path.join(here, '..', '..', 'partitions.csv'))
fails = 0

moves, erase = fb.plan(L1, L2)
names = [e[0] for e in erase]
ok = 'nvs' not in names and 'figstore' not in names and set(names) >= {'sysrec', 'storage', 'coredump', 'ota_1'}
ok = ok and all(m[4] for m in moves) and {m[0] for m in moves} == {'nvs', 'figstore'}
for nm, off, size in erase:                       # nothing erased overlaps nvs or figstore
    for keep in ('nvs', 'figstore'):
        k = L2[keep]
        if off < k[2] + k[3] and k[2] < off + size: ok = False
print('layout 1 -> 2:', 'ok' if ok else 'FAIL', names); fails += not ok

moves, erase = fb.plan(L2, L2)
print('layout 2 -> 2 (a second run):', 'ok' if not erase else 'FAIL', erase); fails += bool(erase)

# ----- the whole migration on a board in memory, cut at every step, then run again -----

import random, struct, tempfile


class Cut(Exception): pass


class MemBoard:
    """32 MiB of NOR flash: writes only clear bits, erases set them. cut: the op number the power goes at (that op half
    done: half the bytes written, half the region erased)."""
    def __init__(self, img, cut=None): self.img, self.cut, self.ops = img, cut, 0
    def _op(self):
        self.ops += 1
        return self.cut is not None and self.ops - 1 == self.cut
    def read(self, off, size): return bytes(self.img[off:off + size])
    def write(self, off, data):
        """esptool write_flash: the sectors it covers erased, then written."""
        cut = self._op()
        lo, hi = off // 4096 * 4096, (off + len(data) + 4095) // 4096 * 4096
        self.img[lo:hi] = b'\xff' * (hi - lo)
        n = len(data) // 2 if cut else len(data)
        for i in range(n): self.img[off + i] &= data[i]
        if cut: raise Cut()
    def erase(self, off, size):
        if self._op(): self.img[off:off + size // 2] = b'\xff' * (size // 2); raise Cut()
        self.img[off:off + size] = b'\xff' * size
    def write_files(self, args, files):
        for i in range(0, len(files), 2): self.write(int(files[i], 16), open(files[i + 1], 'rb').read())


def table_bin(t):
    out = b''
    for name, (ty, st, off, size) in t.items():
        out += b'\xaa\x50' + bytes([ty, st]) + struct.pack('<II', off, size) + name.encode().ljust(16, b'\0') + b'\0' * 4
    return out + b'\xff' * (0xC00 - len(out))


rnd = random.Random(7)
def noise(n): return bytes(rnd.getrandbits(8) for _ in range(n)) if n <= 4096 else (bytes(rnd.getrandbits(8) for _ in range(4096)) * (n // 4096))

base = bytearray(b'\xff' * 0x2000000)
base[0x8000:0x8C00] = table_bin(L1)
for name, (ty, st, off, size) in L1.items():          # every layout 1 partition full of something
    base[off:off + size] = noise(size)
tmp = tempfile.mkdtemp()
files = []
for off, name, n in ((0x0, 'bootloader.bin', 0x5000), (0x8000, 'table.bin', 0xC00), (0xf000, 'otadata.bin', 0x2000), (0x20000, 'fw.bin', 0x80000)):
    data = table_bin(L2) if name == 'table.bin' else noise(n)
    open(f'{tmp}/{name}', 'wb').write(data)
    files += [hex(off), f'{tmp}/{name}']


def backup(board, bk, stamp):
    os.makedirs(bk, exist_ok=True)
    old = fb.parse_table(board.read(0x8000, 0xC00))
    man = {'when': stamp, 'old': old, 'new': L2, 'parts': {}}
    for name in ('nvs', 'otadata', 'phy_init', 'figstore'):
        if name not in old: continue
        t, st, off, size = old[name]
        data = board.read(off, size)
        open(f'{bk}/{name}.bin', 'wb').write(data)
        man['parts'][name] = {'offset': off, 'size': size, 'type': t, 'subtype': st, 'sha256': fb.sha(data)}
    return man


def run(board, bks):
    """What `figos-board migrate` does on the board: resume from the record, or back up and start."""
    phase, stamp = fb.phase_parse(board.read(fb.PHASE_AT, 32))
    resume = phase == fb.PH_RUNNING
    if resume: man = bks[stamp]
    else:
        stamp = f'run{len(bks)}'
        man = backup(board, f'{tmp}/{stamp}', stamp); bks[stamp] = man
    fb.migrate_flash(board, f'{tmp}/{stamp}', man, L2, [], files, resume)


def migrated(img):
    """The board on layout 2: the table, nvs and figstore as they were, every new data partition and ota_1 erased, the record done."""
    bad = []
    if bytes(img[0x8000:0x8C00]) != table_bin(L2): bad.append('table')
    for name in ('nvs', 'figstore'):
        o = L1[name]
        if img[o[2]:o[2] + o[3]] != base[o[2]:o[2] + o[3]]: bad.append(name)
    for name, (ty, st, off, size) in L2.items():
        if (ty == 1 and name not in ('nvs', 'figstore', 'otadata', 'phy_init')) or name == 'ota_1':
            if img[off:off + size] != b'\xff' * size: bad.append(f'{name} not erased')
    if fb.phase_parse(bytes(img[fb.PHASE_AT:fb.PHASE_AT + 32]))[0] != fb.PH_DONE: bad.append('record')
    return bad

board = MemBoard(bytearray(base))
run(board, {})
total = board.ops
bad = migrated(board.img)
print('a migration, uncut:', 'ok' if not bad else f'FAIL {bad}', f'({total} flash operations)'); fails += bool(bad)
nbad = 0
for cut in range(total):
    board = MemBoard(bytearray(base), cut)
    bks = {}
    try: run(board, bks); nbad += 1; print(f'  cut {cut}: no cut happened?')
    except Cut: pass
    board.cut = None
    for again in range(2):                          # run again (and once more: a second run after it is done changes nothing)
        run(board, bks)
    bad = migrated(board.img)
    if bad: nbad += 1; print(f'  FAIL a cut at operation {cut}, then a run: {bad}')
print(f'a cut at each of {total} flash operations, then a run again:', 'ok' if not nbad else f'FAIL ({nbad})'); fails += bool(nbad)

# the new table written, then the cut (FIGOS_MIGRATE_CUT=table), then a plain run
board = MemBoard(bytearray(base))
os.environ['FIGOS_MIGRATE_CUT'] = 'table'
bks = {}
try: run(board, bks)
except SystemExit as e: pass
del os.environ['FIGOS_MIGRATE_CUT']
storage = L2['storage']
had_old = board.img[storage[2]:storage[2] + 4096] != b'\xff' * 4096
run(board, bks)
bad = migrated(board.img)
print('cut right after the new table, then a run:', 'ok' if had_old and not bad else f'FAIL {bad} (old bytes there after the cut: {had_old})'); fails += bool(bad) or not had_old

# ----- restore: every hash and the board's partitions checked before the first erase -----

def restore_try(man, bk, img):
    board = MemBoard(img)
    try: fb.restore_flash(board, bk, man, fb.parse_table(board.read(0x8000, 0xC00))); return board.ops, None
    except SystemExit as e: return board.ops, str(e)

img = bytearray(base); img[0x8000:0x8C00] = table_bin(L2)
bk = f'{tmp}/good'; man = backup(MemBoard(bytearray(base)), bk, 'good')
ops, err = restore_try(man, bk, bytearray(img))
print('restore of a good backup:', 'ok' if not err and ops > 0 else f'FAIL {err}'); fails += bool(err)
bk2 = f'{tmp}/bad'; man2 = backup(MemBoard(bytearray(base)), bk2, 'bad')
d = bytearray(open(f'{bk2}/figstore.bin', 'rb').read()); d[1000] ^= 1; open(f'{bk2}/figstore.bin', 'wb').write(d)
ops, err = restore_try(man2, bk2, bytearray(img))
print('restore of a backup with one bit flipped:', 'ok (refused, nothing written)' if err and ops == 0 else f'FAIL ({ops} operations, {err})'); fails += not (err and ops == 0)
small = dict(L2); small['nvs'] = (1, 2, 0x9000, 0x5000)
img3 = bytearray(base); img3[0x8000:0x8C00] = table_bin(small)
ops, err = restore_try(man, bk, img3)
print('restore onto a board whose nvs is another size:', 'ok (refused, nothing written)' if err and ops == 0 else f'FAIL ({ops}, {err})'); fails += not (err and ops == 0)
sys.exit(1 if fails else 0)
