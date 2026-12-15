#!/usr/bin/env python3
"""Pictures from the board, in the same form as the simulator's: PNGs through the round glass, RGB565 expanded the same
way, so a board shot compares with a golden. Used by bin/figos-board and bin/figos dev. Standard library only, and
never imports pyserial: everything goes through the serial reader's FIFO and log (tools/board/serial.py).

What a picture is (design/os/device-capture.md; none of these is the light from the glass):
  panel   what was sent to the panel, kept by the firmware's shadow (`panel on`). No frame is drawn for the shot, so
          retained and damage-limited frames show as they went out, stale pixels and all. Costs 434 KB of PSRAM.
  fb      a whole frame drawn for the shot. It shows what the OS would draw now: it can hide what `panel` shows.
  burst   `panel` after each send of a gesture or a transition, kept on the board and read afterwards.
"""
import base64, importlib.util, math, os, struct, sys, time, zlib

W = H = 466
_here = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location('figos_boards', os.path.join(_here, 'boards.py'))
boards = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(boards)


class Picture:
    """rows: H rows of W * 3 RGB bytes. source: panel, fb, burst. at: the board's clock (us), or None."""
    def __init__(self, rows, source='fb', at=None): self.rows, self.source, self.at = rows, source, at
    def bytes(self): return b''.join(self.rows)


# ----- rows as the firmware sends them (components/figos/core/shot_codec.h) -----

def decode_row(data, x0, x1, above, ax0, ax1):
    """One row's tokens; above: the row 4 up as RGB565 values (or None), with its span. Returns x1 − x0 values."""
    out, i, x, last, n = [], 0, x0, 0, len(data)
    while i < n and x < x1:
        t = data[i]; i += 1
        if t < 0x80:
            c = t + 1
            for k in range(c):
                last = data[i] << 8 | data[i + 1]; i += 2
                out.append(last)
            x += c
        elif t < 0xC0:
            c = t - 0x7F
            out += [last] * c
            x += c
        else:
            c = t - 0xBF
            for k in range(c):
                last = above[x - ax0] if above is not None and ax0 <= x < ax1 else 0
                out.append(last); x += 1
    if x != x1 or i != n: raise ValueError('a row that does not add up')
    return out


_lut = None
def rgb_of(v):
    r, g, b = v >> 11, (v >> 5) & 63, v & 31
    return bytes(((r << 3 | r >> 2), (g << 2 | g >> 4), (b << 3 | b >> 2)))


_mask, _mask_size = None, None
def edge_mask():
    """{y: [(x, m)]} for pixels the glass cuts, and each row's first and last whole pixels: tools/host/src/png.c's disc."""
    global _mask, _mask_size
    if _mask is None or _mask_size != (W, H):                # (made for this panel's size: 466, or the CrowPanel's 240)
        _mask, _mask_size = [], (W, H)
        R = W / 2
        for y in range(H):
            part, a, b = [], W, 0
            for x in range(W):
                c = R + 0.5 - math.hypot(x + 0.5 - R, y + 0.5 - R)
                if c <= 0: continue
                a, b = min(a, x), max(b, x + 1)
                if c < 1: part.append((x, int(c * 255 + 0.5)))
            _mask.append((a, b, part))
    return _mask


def through_glass(rows):
    """The disc of tools/host/src/png.c over RGB rows: what a simulator PNG shows."""
    out = []
    for y, r in enumerate(rows):
        a, b, part = edge_mask()[y]
        if a >= b: out.append(bytes(W * 3)); continue
        p = bytearray(r)
        p[:a * 3] = bytes(a * 3)
        p[b * 3:] = bytes((W - b) * 3)
        for x, m in part:
            for c in range(3): p[x * 3 + c] = p[x * 3 + c] * m // 255
        out.append(bytes(p))
    return out


def rows_from_z(z):
    """{y: (x0, x1, data)} → RGB rows."""
    global _lut
    if _lut is None: _lut = [rgb_of(v) for v in range(65536)]
    vals, out = {}, []
    for y in range(H):
        x0, x1, data = z[y]
        ax0, ax1 = (z[y - 4][0], z[y - 4][1]) if y >= 4 else (0, 0)
        v = decode_row(data, x0, x1, vals.get(y - 4), ax0, ax1)
        vals[y] = v
        out.append(bytes(x0 * 3) + b''.join(map(_lut.__getitem__, v)) + bytes((W - x1) * 3))
    return out


def parse(lines, st):
    """Reads lines into st (w, h, source, at, z, raw, ended). A damaged line is left out, to be asked for again."""
    for line in lines:
        if line.startswith('@FB '):
            global W, H
            f = line.split()
            st['w'], st['h'] = int(f[1]), int(f[2])
            if 64 <= st['w'] <= 1024 and 64 <= st['h'] <= 1024: W, H = st['w'], st['h']   # the panel's size (240 on the CrowPanel)
            if len(f) >= 6: st['source'], st['at'] = f[4], int(f[5])
        elif line.startswith('@Z '):
            f = line.split(' ', 5)
            if len(f) < 5: continue
            try:
                y, a, b, crc = int(f[1]), int(f[2]), int(f[3]), int(f[4], 16)
                data = base64.b64decode(f[5] if len(f) > 5 else '', validate=True)
            except (ValueError, IndexError): continue
            if zlib.crc32(data) == crc and 0 <= y < H: st['z'][y] = (a, b, data)
        elif line.startswith('@R '):                       # (firmware before the shadow: RGB888, whole rows)
            f = line.split(' ', 3)
            try:
                y, crc, data = int(f[1]), int(f[2], 16), base64.b64decode(f[3], validate=True)
            except (ValueError, IndexError): continue
            if zlib.crc32(data) == crc: st['raw'][y] = data
        elif line == '@END': st['ended'] = True
        elif line.startswith(('@ERR shot', '@ERR burst')): raise boards.BoardError(line[5:])


def _feed(log, mark):
    """New whole lines since mark, and the new mark."""
    with open(log, 'rb') as f:
        f.seek(mark)
        b = f.read()
    end = b.rfind(b'\n') + 1
    return [l.strip() for l in b[:end].decode('utf-8', 'replace').split('\n')], mark + end


def collect(d, command, timeout=30.0):
    """Sends a command that answers with a picture and reads it, asking again for rows that came damaged."""
    log, fifo = os.path.join(d, 'serial.log'), os.path.join(d, 'serial.in')
    mark = os.path.getsize(log) if os.path.exists(log) else 0
    boards.fifo_write(fifo, command + '\n')
    st = {'w': 0, 'h': 0, 'source': 'fb', 'at': None, 'z': {}, 'raw': {}, 'ended': False}
    t0, tries = time.time(), 0
    while time.time() - t0 < timeout:
        new, mark = _feed(log, mark)
        parse(new, st)
        if st['ended']:
            have = st['z'] or st['raw']
            miss = [y for y in range(H) if y not in have]
            if not miss: break
            tries += 1
            if tries > 6: raise boards.BoardError(f'{len(miss)} rows never came through')
            st['ended'] = False
            runs, a = [], miss[0]
            for p, q in zip(miss, miss[1:] + [None]):
                if q != p + 1: runs.append((a, p + 1)); a = q
            boards.fifo_write(fifo, ''.join(f'rows {p} {q}\n' for p, q in runs))
        else: time.sleep(0.01)
    else:
        raise boards.BoardError(f'no picture from the board in {timeout:.0f} s (is it on? bin/figos-board log shows what it printed)')
    if st['z']: rows = rows_from_z(st['z'])
    else: rows = through_glass([st['raw'][y] for y in range(H)])
    return Picture(through_glass(rows) if st['z'] else rows, st['source'], st['at'])


def shot(d, source='panel', timeout=30.0):
    """A picture. source panel: turns the shadow on when it's off (it then sends every pixel once). Firmware without it
    gives the frame buffer, and Picture.source says so."""
    if source != 'panel': return collect(d, 'shot', timeout)
    state = boards.exchange(d, 'panel status', want=lambda l: l.startswith(('@OK panel', '@ERR unknown')))
    if state.startswith('@ERR'): return collect(d, 'shot', timeout)
    if state.endswith('off'):
        boards.exchange(d, 'panel on', want=lambda l: l.startswith(('@OK panel', '@ERR panel')))
        time.sleep(0.25)                                   # (the frame that fills it)
    return collect(d, 'shot panel', timeout)


def burst(d, n, every=1, during=None, timeout=20.0):
    """n sends kept on the board as they went out while during() runs, then read back: [Picture]."""
    boards.exchange(d, 'panel on', want=lambda l: l.startswith(('@OK panel', '@ERR')))
    r = boards.exchange(d, f'burst {n} {every}', want=lambda l: l.startswith(('@OK burst', '@ERR')))
    if r.startswith('@ERR'): raise boards.BoardError(r[5:])
    if during: during()
    t0 = time.time()
    got = 0
    while time.time() - t0 < timeout:
        r = boards.exchange(d, 'burst status', want=lambda l: l.startswith('@OK burst'))
        got = int(r.split()[2])
        if 'running' not in r: break
        time.sleep(0.05)
    pics = [collect(d, f'burst get {i}') for i in range(got)]
    boards.exchange(d, 'burst free', want=lambda l: l.startswith('@OK burst'))
    return pics


# ----- PNG -----

def write_png(path, rows, w=None, h=None):
    if w is None: w = len(rows[0]) // 3 if rows else W
    if h is None: h = len(rows)
    raw = b''.join(b'\0' + r for r in rows)
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f: f.write(data)
    os.replace(tmp, path)


def read_png(path):
    """8-bit RGB or RGBA, filters 0–4, no interlace → (w, h, rows of RGB)."""
    b = open(path, 'rb').read()
    if b[:8] != b'\x89PNG\r\n\x1a\n': raise ValueError(f'{path} is not a PNG')
    i, idat, w, h, ct = 8, [], 0, 0, 2
    while i < len(b):
        n, t = struct.unpack('>I4s', b[i:i + 8])
        d = b[i + 8:i + 8 + n]
        if t == b'IHDR':
            w, h, depth, ct, _, _, lace = struct.unpack('>IIBBBBB', d)
            if depth != 8 or ct not in (2, 6) or lace: raise ValueError(f'{path}: only 8-bit RGB')
        elif t == b'IDAT': idat.append(d)
        i += 12 + n
    px = 4 if ct == 6 else 3
    raw, stride, prev, rows = zlib.decompress(b''.join(idat)), w * px, bytes(w * px), []
    for y in range(h):
        f, s = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:
            for k in range(px, stride): s[k] = (s[k] + s[k - px]) & 255
        elif f == 2:
            for k in range(stride): s[k] = (s[k] + prev[k]) & 255
        elif f == 3:
            for k in range(stride): s[k] = (s[k] + ((s[k - px] if k >= px else 0) + prev[k]) // 2) & 255
        elif f == 4:
            for k in range(stride):
                a, u, c = s[k - px] if k >= px else 0, prev[k], prev[k - px] if k >= px else 0
                p = a + u - c; pa, pb, pc = abs(p - a), abs(p - u), abs(p - c)
                s[k] = (s[k] + (a if pa <= pb and pa <= pc else u if pb <= pc else c)) & 255
        prev = bytes(s)
        if px == 4:
            s2 = bytearray(w * 3); s2[0::3], s2[1::3], s2[2::3] = s[0::4], s[1::4], s[2::4]
            rows.append(bytes(s2))
        else: rows.append(prev)
    return w, h, rows


# ----- comparing, as tools/host/test.sh does: a pixel differs when a channel is off by more than TOL -----

def compare(a, b, tol=8, limit=0.1, diff=None):
    """Two lists of H RGB rows. Returns {differ, percent, worst, box, ok}; limit: the percent that still passes (test.sh's
    0.1 %). diff: a PNG path: red over the tolerance, amber under it, the rest dimmed."""
    if len(a) != len(b) or len(a[0]) != len(b[0]): raise ValueError('pictures of different sizes')
    h, w = len(a), len(a[0]) // 3
    n = worst = 0
    x0, y0, x1, y1 = w, h, 0, 0
    out = []
    for y in range(h):
        ra, rb = a[y], b[y]
        if ra == rb:
            if diff: out.append(bytes(v // 3 for v in ra))
            continue
        d = bytearray(v // 3 for v in ra) if diff else None
        for x in range(w):
            i = x * 3
            if ra[i:i + 3] == rb[i:i + 3]: continue
            m = max(abs(ra[i] - rb[i]), abs(ra[i + 1] - rb[i + 1]), abs(ra[i + 2] - rb[i + 2]))
            if m > worst: worst = m
            if m > tol:
                n += 1
                x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x + 1), max(y1, y + 1)
            if d is not None: d[i:i + 3] = (255, 40, 40) if m > tol else (255, 170, 0)
        if diff: out.append(bytes(d))
    if diff: write_png(diff, out, w, h)
    pct = 100.0 * n / (w * h)
    return {'differ': n, 'percent': round(pct, 4), 'worst': worst, 'box': [x0, y0, x1, y1] if n else None, 'ok': pct <= limit}


# ----- sheets -----

_DIGITS = ['111 101 101 101 111', '010 110 010 010 111', '111 001 111 100 111', '111 001 111 001 111', '101 101 111 001 001',
           '111 100 111 001 111', '111 100 111 101 111', '111 001 010 010 010', '111 101 111 101 111', '111 101 111 001 111']


def sheet(path, frames, cols=4):
    """A contact sheet of pictures at half size, each stamped with its number."""
    tw, gap = W // 2, 8
    cols = min(cols, len(frames)) or 1
    nrows = (len(frames) + cols - 1) // cols
    sw, sh = cols * tw + (cols + 1) * gap, nrows * tw + (nrows + 1) * gap
    grid = [bytearray(sw * 3) for _ in range(sh)]
    for k, rows in enumerate(frames):
        ox, oy = gap + (k % cols) * (tw + gap), gap + (k // cols) * (tw + gap)
        for y in range(tw):
            s, t = rows[y * 2], bytearray(tw * 3)
            t[0::3], t[1::3], t[2::3] = s[0::6][:tw], s[1::6][:tw], s[2::6][:tw]
            grid[oy + y][ox * 3:(ox + tw) * 3] = t
        cx = ox
        for ch in str(k):
            for ry, line in enumerate(_DIGITS[int(ch)].split()):
                for rx, on in enumerate(line):
                    if on == '1':
                        for py in range(3):
                            for px in range(3):
                                grid[oy + ry * 3 + py][(cx + rx * 3 + px) * 3:(cx + rx * 3 + px) * 3 + 3] = b'\xff\xff\xff'
            cx += 12
    write_png(path, [bytes(r) for r in grid], sw, sh)
