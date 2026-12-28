#!/usr/bin/env python3
"""App icon artwork for figOS (ui/app_icon.h, the flat form of API 1.7): an SVG → the disc's colour and two coverage
masks (A8) in C, at five disc sizes (128 px: the launcher grid, up to 125 px on the sphere; 92: the launcher list's 80;
66 and 48: the sphere's rims, a notification's 48; 36: the notification list, a tile's title, the ongoing chip,
complications). The OS draws the disc itself (an analytic circle at the exact size) and resamples the masks bilinearly
from the smallest size at or above the one it draws (never more than 1.4× smaller).

The SVG (192 × 192, design/round-shell/icons/README.md): <circle id="disc" … fill="#RRGGBB"/>, then either
- the flat form (API 1.7): <g id="glyph" fill="#RRGGBB"> and an optional <g id="accent" fill="#RRGGBB"> (drawn over the
  glyph), each flat in its one colour: two A8 masks;
- or the colour form (API 1.8), anything else: layers, gradients, translucency, an <image> (a path relative to the
  SVG). Rendered without the disc, clipped one pixel inside it, flattened over the disc's colour and quantised to one
  palette of up to 256 colours (index 0: the disc), stored as 8-bit indices.
Rendered with resvg (brew install resvg; Windows: MSYS2, bin/figos doctor), the type from figOS's own fonts.

Two forms: NAME.svg is for every panel; NAME.hd.svg beside it, when there is one, is for panels HD_W (400) px wide or
wider. Both go into the one .c file under #if FIG_W >= HD_W, so each board compiles only its own (the flat form reads on
the CrowPanel's 240 px, the glass one is for the Waveshare's 466 px AMOLED; design/round-shell/icons/README.md).

  tools/gen-app-icons.py                     every figOS icon (the reference apps and Settings), into their folders
  tools/gen-app-icons.py NAME --svg S --out C [--symbol SYM]   one icon (a product's app writes its own)
  tools/gen-app-icons.py NAME --svg S --out NAME.icon          an installable app's, for FIG_ICON (tools/wasm/figos_app.h)
  tools/gen-app-icons.py --check             fail when a generated file is older than its SVG (make test runs it)

The outputs are committed (a build needs no resvg); each records its SVG's hash, which --check compares.
"""
import argparse, hashlib, io, os, re, shutil, struct, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ICONS = os.path.join(ROOT, 'design', 'round-shell', 'icons')
FONT = os.path.join(ROOT, 'components', 'figos', 'assets', 'fonts', 'GoogleSansFlex-w780-wd110-op50-tnum.ttf')
SIZES = (128, 92, 66, 48, 36)
# resvg: on PATH (brew install resvg), or on Windows MSYS2's clang64 (pacman -S mingw-w64-clang-x86_64-resvg)
RESVG = shutil.which('resvg') or shutil.which('resvg', path=os.path.join(os.environ.get('MSYS2_ROOT') or r'C:\msys64', 'clang64', 'bin')) or 'resvg'
VERSION = 3                                   # bump when the output's format changes (2: the flat form, 3: + colour)
# figOS's own: NAME → (output, symbol)
OWN = {
    'timer': ('apps/timer/timer_icon.c', 'TIMER_ICON'),
    'pomodoro': ('apps/pomodoro/pomodoro_icon.c', 'POMODORO_ICON'),
    'tiles': ('apps/tiles/tiles_icon.c', 'TILES_ICON'),
    'level': ('apps/level/level_icon.c', 'LEVEL_ICON'),
    'heart': ('apps/heart/heart_icon.c', 'HEART_ICON'),
    'activity': ('apps/activity/activity_icon.c', 'ACTIVITY_ICON'),
    'stress': ('apps/stress/stress_icon.c', 'STRESS_ICON'),
    'oxygen': ('apps/oxygen/oxygen_icon.c', 'OXYGEN_ICON'),
    'player': ('apps/player/player_icon.c', 'PLAYER_ICON'),
    'sleep': ('apps/sleep/sleep_icon.c', 'SLEEP_ICON'),
    'workout': ('apps/workout/workout_icon.c', 'WORKOUT_ICON'),
    'weather': ('apps/weather/weather_icon.c', 'WEATHER_ICON'),
    'settings': ('components/figos/sys/settings_icon.c', 'FIG_SETTINGS_ICON'),
    'controller': ('apps/controller/controller_icon.c', 'CONTROLLER_ICON'),
    'lamp': ('apps/lamp/lamp_icon.c', 'LAMP_ICON'),
    'notes': ('apps/notes/notes_icon.c', 'NOTES_ICON'),
    'orbit': ('apps/orbit/orbit_icon.c', 'ORBIT_ICON'),
    'playground': ('apps/playground/playground_icon.c', 'PLAYGROUND_ICON'),
    'tiltmaze': ('apps/tiltmaze/tiltmaze_icon.c', 'TILTMAZE_ICON'),
}
# the installable apps' (wasm-apps/): NAME → its .icon
WASM = {
    'agenda': 'wasm-apps/agenda/agenda.icon',
    'california': 'wasm-apps/california/california.icon',
    'dial': 'wasm-apps/dial/dial.icon',
    'flux': 'wasm-apps/flux/flux.icon',
    'orbit': 'wasm-apps/orbit-rim/orbit-rim.icon',
    'pomodoro': 'wasm-apps/pomodoro/pomodoro.icon',
    'rings': 'wasm-apps/rings/rings.icon',
    'tiles': 'wasm-apps/tiles/tiles.icon',
    'tiltmaze': 'wasm-apps/tiltmaze/tiltmaze.icon',
    'weather': 'wasm-apps/forecast/forecast.icon',
    'notes': 'wasm-apps/voicenotes/voicenotes.icon',
}


def digest(svg):
    with open(svg, 'rb') as f: data = f.read()
    h = hashlib.sha256(data + b'v%d' % VERSION + repr(SIZES).encode())
    for ref in re.findall(rb'<image[^>]*href="([^"#:]+)"', data):     # the bitmaps it draws, too
        with open(os.path.join(os.path.dirname(svg), ref.decode()), 'rb') as f: h.update(f.read())
    return h.hexdigest()[:16]


def is_colour(svg):
    return not re.search(r'<g id="glyph" fill="#', open(svg).read())


def render_rgba(svgtext, size, resdir):
    """An SVG at size × size px as a PIL RGBA image."""
    from PIL import Image
    with tempfile.TemporaryDirectory() as d:
        src, png = os.path.join(d, 'i.svg'), os.path.join(d, 'o.png')
        open(src, 'w').write(svgtext)
        subprocess.run([RESVG, '--use-font-file', FONT, '--resources-dir', resdir, '-w', str(size), '-h', str(size), src, png],
                       check=True)
        im = Image.open(png).convert('RGBA')
        im.load()
    return im


def colour_generate(name, svg, out, symbol, blob=None):
    """The colour form: per size the art over the disc's colour, as indices into one palette (0: the disc). blob: a
    bytearray that gets the same as the module section figos_icon (sys/wasm_apps.c art_read)."""
    from PIL import Image
    src = open(svg).read()
    disc = re.search(r'<circle[^>]*id="disc"[^>]*fill="#([0-9a-fA-F]{6})"', src) or re.search(r'<circle[^>]*fill="#([0-9a-fA-F]{6})"[^>]*id="disc"', src)
    if not disc: sys.exit(f'{svg}: no <circle id="disc" fill="#RRGGBB"> (README.md)')
    dc = int(disc.group(1), 16)
    dark_disc_check(svg, dc)
    drgb = (dc >> 16 & 255, dc >> 8 & 255, dc & 255)
    bare = re.sub(r'<circle[^>]*id="disc"[^>]*/>', '', src)
    flats, boxes = [], []
    for s in SIZES:
        inset = 96 - 1.25 * 192 / s                  # the art stops 1.25 px inside the disc: its edge stays the OS's
        o = re.search(r'<svg[^>]*>', bare).end()
        clipped = (bare[:o] + f'<clipPath id="__disc"><circle cx="96" cy="96" r="{inset:.3f}"/></clipPath><g clip-path="url(#__disc)">'
                   + bare[o:].replace('</svg>', '</g></svg>'))
        im = render_rgba(clipped, s, os.path.dirname(svg))
        bg = Image.new('RGBA', (s, s), drgb + (255,))
        flat = Image.alpha_composite(bg, im).convert('RGB')
        # what the art changes: drawn (alpha) and not the disc's own colour (a bitmap's black on a black disc is the disc)
        fb, ab = flat.tobytes(), im.getchannel('A').tobytes()
        seen = bytes(255 if ab[i] and max(abs(fb[3 * i] - drgb[0]), abs(fb[3 * i + 1] - drgb[1]), abs(fb[3 * i + 2] - drgb[2])) > 2
                     else 0 for i in range(s * s))
        im.putalpha(Image.frombytes('L', (s, s), seen))
        c = crop(seen, s)
        if not c: sys.exit(f'{svg}: nothing drawn at {s} px')
        x, y, w, h, _ = c
        flats.append(flat.crop((x, y, x + w, y + h))); boxes.append((s, x, y, w, h, im.getchannel('A').crop((x, y, x + w, y + h))))
    # one palette for every size: all the crops in one image, quantised together (no dithering: bilinear smooths)
    H = sum(f.height for f in flats); W = max(f.width for f in flats)
    sheet = Image.new('RGB', (W, H), drgb)
    yy = 0
    for f in flats: sheet.paste(f, (0, yy)); yy += f.height
    q = sheet.quantize(colors=255, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    qp = q.getpalette()[:3 * 255]
    pal = [dc] + [qp[3 * i] << 16 | qp[3 * i + 1] << 8 | qp[3 * i + 2] for i in range(len(qp) // 3)]
    used = sorted(set(q.tobytes()))
    remap = {old: i + 1 for i, old in enumerate(used)}
    pal = [dc] + [pal[1 + old] for old in used]
    lines = [f'static const uint32_t PAL[{len(pal)}] = {{']
    for i in range(0, len(pal), 8): lines.append('    ' + ','.join(f'0x{v:06x}' for v in pal[i:i + 8]) + ',')
    lines.append('};')
    total, entries, yy = len(pal) * 4, [], 0
    if blob is not None: blob += struct.pack(f'<BBH{len(pal)}I', 1, len(SIZES), len(pal), *pal)
    for (s, x, y, w, h, alpha), f in zip(boxes, flats):
        idx = q.crop((0, yy, w, yy + h)).tobytes(); yy += h
        a = alpha.tobytes()
        px = bytes(0 if a[i] == 0 else remap[idx[i]] for i in range(w * h))   # untouched by the art: the disc itself
        total += len(px)
        if blob is not None: blob += bytes((s, x, y, w, h)) + px
        sym = f'C{s}'
        lines.append(f'static const uint8_t {sym}[{len(px)}] = {{   // {w} x {h} at ({x}, {y})')
        for i in range(0, len(px), 24): lines.append('    ' + ','.join(f'0x{v:02x}' for v in px[i:i + 24]) + ',')
        lines.append('};')
        entries.append(f'{{ {s}, {{ {x}, {y}, {w}, {h}, {sym} }} }}')
    lines += ['', f'const fig_app_icon_t {symbol} = {{ .n = 0, .disc = 0x{dc:06x}, '
              f'.pal = PAL, .npal = {len(pal)}, .nc = {len(SIZES)},',
              '    .img = { ' + ',\n             '.join(entries) + ' } };']
    return lines, total, f'colour, {len(pal)} colours'


def layers(svg):
    """The disc's colour, and per layer (glyph, accent) its colour and an SVG with only that layer."""
    src = open(svg).read()
    disc = re.search(r'<circle[^>]*id="disc"[^>]*fill="#([0-9a-fA-F]{6})"', src) or re.search(r'<circle[^>]*fill="#([0-9a-fA-F]{6})"[^>]*id="disc"', src)
    if not disc: sys.exit(f'{svg}: no <circle id="disc" fill="#RRGGBB"> (the flat form: README.md)')
    dark_disc_check(svg, int(disc.group(1), 16))
    bare = re.sub(r'<circle[^>]*id="disc"[^>]*/>', '', src)
    groups = {k: re.search(rf'<g id="{k}" fill="#([0-9a-fA-F]{{6}})"[^>]*>.*?</g>', bare, re.S) for k in ('glyph', 'accent')}
    if not groups['glyph']: sys.exit(f'{svg}: no <g id="glyph" fill="#RRGGBB">')
    out = {}
    for k, m in groups.items():
        if not m: continue
        only = bare
        for k2, m2 in groups.items():
            if m2 and k2 != k: only = only.replace(m2.group(0), '')
        out[k] = (int(m.group(1), 16), only)
    return int(disc.group(1), 16), out


def dark_disc_check(svg, rgb):
    """An icon's disc is never black or near-black: on the black launcher it vanishes and the icon reads as loose art."""
    r, g, b = rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255
    if max(r, g, b) < 0x24:
        sys.exit(f'{svg}: the disc #{rgb:06x} is black or near-black; it disappears on the launcher (use a dark grey such as #2B2930 or lighter)')


def render(svgtext, size):
    """The alpha of an SVG at size × size px: bytes, row after row."""
    from PIL import Image
    with tempfile.TemporaryDirectory() as d:
        src, png = os.path.join(d, 'i.svg'), os.path.join(d, 'o.png')
        open(src, 'w').write(svgtext)
        subprocess.run([RESVG, '--use-font-file', FONT, '-w', str(size), '-h', str(size), src, png], check=True)
        im = Image.open(png).convert('RGBA')
        im.load()
    return im.getchannel('A').tobytes()


def crop(alpha, size):
    """The box of the non-zero pixels, grown by one transparent pixel each side: (x, y, w, h, bytes)."""
    xs, ys = [], []
    for y in range(size):
        row = alpha[y * size:(y + 1) * size]
        if any(row):
            ys.append(y)
            xs += [i for i, v in enumerate(row) if v][:1] + [max(i for i, v in enumerate(row) if v)]
    if not ys: return None
    x0, x1, y0, y1 = max(min(xs) - 1, 0), min(max(xs) + 2, size), max(min(ys) - 1, 0), min(max(ys) + 2, size)
    return x0, y0, x1 - x0, y1 - y0, b''.join(alpha[y * size + x0:y * size + x1] for y in range(y0, y1))


def body(name, svg, symbol):
    """One form's C (its arrays and the fig_app_icon_t), its flash in bytes, and what it is."""
    if is_colour(svg): return colour_generate(name, svg, None, symbol)
    disc, ls = layers(svg)
    lines, total, entries = [], 0, []
    for s in SIZES:
        e = {}
        for k in ('glyph', 'accent'):
            if k not in ls: continue
            c = crop(render(ls[k][1], s), s)
            if not c: continue
            x, y, w, h, px = c
            total += len(px)
            sym = f'{k[0].upper()}{s}'
            lines.append(f'static const uint8_t {sym}[{len(px)}] = {{   // {w} x {h} at ({x}, {y})')
            for i in range(0, len(px), 24): lines.append('    ' + ','.join(f'0x{v:02x}' for v in px[i:i + 24]) + ',')
            lines.append('};')
            e[k] = f'{{ {x}, {y}, {w}, {h}, {sym} }}'
        entries.append(f'{{ {s}, {e.get("glyph", "{ 0 }")}, {e.get("accent", "{ 0 }")} }}')
    col = lambda k: f'0x{ls[k][0]:06x}' if k in ls else '0'
    lines += ['', f'const fig_app_icon_t {symbol} = {{ .n = 0, .disc = 0x{disc:06x}, '
              f'.glyph = {col("glyph")}, .accent = {col("accent")}, .nm = {len(SIZES)},',
              '    .mask = { ' + ',\n              '.join(entries) + ' } };']
    return lines, total, 'flat'


HD_W = 400                                    # panels this wide or wider get NAME.hd.svg when there is one


def hd_of(svg):
    """The icon's detailed form for dense panels (NAME.hd.svg beside NAME.svg), or None."""
    hd = svg[:-4] + '.hd.svg'
    return hd if os.path.exists(hd) else None


def stamp(svg):
    """What the first line records: the SVG's digest, and the detailed form's when there is one (--check compares)."""
    hd = hd_of(svg)
    return f'(svg {digest(svg)})' + (f' (hd svg {digest(hd)})' if hd else '')


def generate(name, svg, out, symbol):
    """NAME.svg for every panel; with NAME.hd.svg beside it, that one on panels HD_W px wide or wider (FIG_W, a build
    parameter: only one form is compiled). The flat form reads on a small, low-density panel (the CrowPanel's 240 px),
    where a glass icon's detail turns to mush; the detailed one is for the dense AMOLED."""
    rel = lambda p: os.path.relpath(p, ROOT) if p.startswith(ROOT) else os.path.basename(p)
    hd = hd_of(svg)
    lines = [f'// generated by tools/gen-app-icons.py from {rel(svg)}' + (f' and {os.path.basename(hd)}' if hd else '')
             + f' {stamp(svg)}: do not edit; run the tool again', '#include "figos.h"', '']
    base, total, kind = body(name, svg, symbol)
    if hd:
        hl, ht, hk = body(name, hd, symbol)
        lines += [f'#if FIG_W >= {HD_W}   // a dense panel: {os.path.basename(hd)}'] + hl + ['#else   // ' + os.path.basename(svg)] + base + ['#endif', '']
        what = f'{hk} {ht / 1024:.1f} KB on panels >= {HD_W} px, {kind} {total / 1024:.1f} KB below'
        total = max(total, ht)
    else:
        lines += base + ['']
        what = f'{kind}, {total / 1024:.1f} KB of flash'
    with open(out, 'w') as f: f.write('\n'.join(lines))
    print(f'{name}: {rel(out)}  {symbol}  {what}')
    return total


def generate_wasm(name, svg, out):
    """NAME.icon for FIG_ICON: one form (a module runs on every board), the detailed one when there is one. Ends with its
    SVG's digest (--check; the OS doesn't read it)."""
    svg = hd_of(svg) or svg
    if not is_colour(svg): sys.exit(f'{svg}: an installable app\'s icon is the colour form (no <g id="glyph" fill=...>)')
    blob = bytearray()
    colour_generate(name, svg, None, '', blob)
    with open(out, 'wb') as f: f.write(blob + digest(svg).encode())
    print(f'{name}: {out}  {len(blob) / 1024:.1f} KB')


def check():
    bad = 0
    for name, out in WASM.items():
        p, svg = os.path.join(ROOT, out), os.path.join(ICONS, name + '.svg')
        if not os.path.exists(p) or open(p, 'rb').read()[-16:].decode('latin-1') != digest(hd_of(svg) or svg):
            print(f'gen-app-icons: {out} is not made from the current {name}.svg: run tools/gen-app-icons.py, then tools/wasm/build.sh'); bad += 1
    for name, (out, sym) in OWN.items():
        p, svg = os.path.join(ROOT, out), os.path.join(ICONS, name + '.svg')
        head = open(p).readline() if os.path.exists(p) else ''
        if stamp(svg) not in head:
            print(f'gen-app-icons: {out} is not made from the current {name}.svg: run tools/gen-app-icons.py'); bad += 1
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('name', nargs='?')
    ap.add_argument('--svg'); ap.add_argument('--out'); ap.add_argument('--symbol')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    if a.check: sys.exit(1 if check() else 0)
    if a.name and a.name not in OWN or a.out:
        if not (a.svg and a.out): sys.exit('a product icon needs --svg and --out')
        if a.out.endswith('.icon'): return generate_wasm(a.name, os.path.abspath(a.svg), os.path.abspath(a.out))
        generate(a.name, os.path.abspath(a.svg), os.path.abspath(a.out), a.symbol or a.name.upper() + '_ICON')
        return
    total = 0
    for name, (out, sym) in OWN.items():
        if a.name and name != a.name: continue
        total += generate(name, os.path.join(ICONS, name + '.svg'), os.path.join(ROOT, out), sym)
    for name, out in WASM.items():
        if not a.name or name == a.name: generate_wasm(name, os.path.join(ICONS, name + '.svg'), os.path.join(ROOT, out))
    print(f'total {total / 1024:.1f} KB')


if __name__ == '__main__':
    main()
