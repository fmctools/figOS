#!/usr/bin/env python3
"""A board with no board, for the capture tools: it plays the serial reader (FIGOS_BOARD_DIR's serial.in, serial.log,
serial.pid) and the firmware's console, so bin/figos-board and `bin/figos dev --target board` run unchanged.

  tools/board/fake_board.py [--sim] [--damage N]

Alone it draws a test picture that moves with the finger. --sim: input goes to a running simulator and pictures come
from it, so an agent's loop can be tried end to end. --damage N: N rows of each picture come garbled once. --legacy: the
firmware before the shadow. Never touches
a serial port. Stop it with SIGTERM."""
import base64, importlib.util, json, os, signal, socket, sys, time, zlib

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('figos_capture', os.path.join(here, 'capture.py'))
cap = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cap)
boards = cap.boards
W = H = 466
D = os.environ['FIGOS_BOARD_DIR']                     # (required: this must never land in the real board's folder)
damage = int(sys.argv[sys.argv.index('--damage') + 1]) if '--damage' in sys.argv else 0
use_sim = '--sim' in sys.argv
legacy = '--legacy' in sys.argv        # firmware before the shadow: @R rows of RGB888, no `panel`
SOCK = os.path.expanduser(os.path.join('~', '.figos', 'sim', 'ctl.sock'))


def sim(line):
    s = boards.ctl_connect(SOCK, 30)
    s.sendall((line + '\n').encode())
    b = b''
    while not b.endswith(b'\n.\n'):
        k = s.recv(65536)
        if not k: break
        b += k
    return b.decode(errors='replace')


def encode(rows):
    """565 words from RGB rows, in literal and repeat tokens."""
    out = {}
    for y, r in enumerate(rows):
        a, b, _ = cap.edge_mask()[y]
        a &= ~1; b = (b + 1) & ~1
        if b > 466: b = 466
        v = [((r[x * 3] >> 3) << 11) | ((r[x * 3 + 1] >> 2) << 5) | (r[x * 3 + 2] >> 3) for x in range(a, b)]
        z, i, last = bytearray(), 0, 0
        while i < len(v):
            n = 0
            while i + n < len(v) and n < 64 and v[i + n] == last: n += 1
            if n: z.append(0x7F + n); i += n; continue
            z.append(0)
            z += bytes((v[i] >> 8, v[i] & 255))
            last = v[i]; i += 1
        out[y] = (a, b, bytes(z))
    return out


class Board:
    def __init__(self):
        self.finger, self.value, self.shadow, self.burst, self.max, self.snap, self.src, self.dirty = None, 0, False, [], 0, None, 'fb', 0
    def picture(self):
        if use_sim:
            p = sim('shot fake-board').split('\n')[0][3:].strip()
            return cap.read_png(p)[2]
        rows = []
        for y in range(H):
            lit = 80 if y < self.value else 20
            rows.append(bytes((lit, lit // 2, 200 if y % 40 < 20 else 40) * W))
        return cap.through_glass(rows)
    def send_rows(self, log, y0, y1):
        for y in range(y0, y1):
            a, b, z = self.snap[y]
            c = zlib.crc32(z)
            line = f'@Z {y} {a} {b} {c:08x} {base64.b64encode(z).decode()}\n'
            if self.bad and y in self.bad:
                self.bad.discard(y)
                line = line[:-8] + '!!!!!!!\n'
            log.write(line.encode())
        log.write(b'@END\n')
    def take(self, log, rows, src, at):
        self.snap, self.bad = encode(rows), set(range(100, 100 + damage))
        log.write(f'\n@FB {W} {H} z {src} {at}\n'.encode())
        self.send_rows(log, 0, H)
    def line(self, log, l):
        w = l.split()
        if not w: return
        c = w[0]
        def say(s): log.write((s + '\n').encode())
        if legacy and c == 'panel': say('@ERR unknown panel'); return
        if legacy and c == 'shot':
            log.write(f'\n@FB {W} {H}\n'.encode())
            for y, r in enumerate(self.picture()):
                log.write(f'@R {y} {zlib.crc32(r):08x} {base64.b64encode(r).decode()}\n'.encode())
            log.write(b'@END\n')
            return
        if c == 'get': say(f'@OK {w[1]} (not set)')
        elif c == 'set': say(f'@OK set {w[1]}')
        elif c == 'panel':
            if len(w) > 1 and w[1] == 'on': self.shadow = True
            if len(w) > 1 and w[1] == 'off': self.shadow = False
            say(f'@OK panel {"on" if self.shadow else "off"}')
        elif c == 'shot':
            say('@OK shot')
            if w[1:] == ['panel'] and not self.shadow: say('@ERR shot panel: panel on first')
            else: self.take(log, self.picture(), 'panel' if w[1:] == ['panel'] else 'fb', int(time.time() * 1e6))
        elif c == 'rows': self.send_rows(log, int(w[1]), int(w[2]))
        elif c == 'burst':
            if w[1] == 'status': say(f'@OK burst {len(self.burst)} of {self.max}')
            elif w[1] == 'free': self.burst = []; say('@OK burst free')
            elif w[1] == 'get':
                say('@OK burst get')
                rows, at = self.burst[int(w[2])]
                self.take(log, rows, 'burst', at)
            elif not self.shadow: say('@ERR burst: panel on first')
            else:
                self.max = int(w[1]); self.burst = []
                say(f'@OK burst {self.max}')
                for i in range(self.max):                        # (each a send, 33 ms apart)
                    self.value = (self.value + 40) % H
                    self.burst.append((self.picture(), int(time.time() * 1e6) + i * 33333))
        elif c == 'in' or c in ('tap', 'drag'):
            words = w[1:] if c == 'in' else w
            if use_sim: sim(' '.join(words))
            if words[0] in ('down', 'move'): self.value = int(words[2])
            say(f'@OK {c}')
        elif c == 'info': say('@OK info {"screen": "fake"}')
        else: say(f'@OK {c}')


def main():
    os.makedirs(D, exist_ok=True)
    inbox = boards.Inbox(f'{D}/serial.in')
    open(f'{D}/serial.port', 'w').write('fake')
    open(f'{D}/serial.pid', 'w').write(str(os.getpid()))        # (last: the tests wait for it, then everything is up)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    log = open(f'{D}/serial.log', 'ab', buffering=0)
    b, buf = Board(), b''
    try:
        while True:
            inbox.wait(0.5)
            k = inbox.read()
            if not k: continue
            buf += k
            while b'\n' in buf:
                l, buf = buf.split(b'\n', 1)
                b.line(log, l.decode())
    finally:
        try: os.remove(f'{D}/serial.pid')
        except OSError: pass


main()
