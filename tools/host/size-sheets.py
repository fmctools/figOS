#!/usr/bin/env python3
"""Contact sheets of every screen at 240 px next to the same screen at 466 px (design/os/multi-size.md, phase 1).

Each screen is one cell: the 466 shot at its own pixels, the 240 shot at its own pixels, and the 240 shot doubled
(480 px, each pixel kept as a 2 x 2 block). Doubled, it is the size the 240 glass would have beside the 466 one if the
glasses are 32.4 mm and 31.4 mm across (the reading in multi-size.md section 1; neither is measured yet).

The 466 shots are the goldens (tools/host/golden, apps/*/golden); the 240 shots are the last runs at 240:
    make -C tools/host test SIZE=240                      (system scenarios: build-240/os-test/out)
    bin/figos check --quick --profile crowpanel-1.28      (apps: build-240/check)
then
    tools/host/size-sheets.py [--out DIR]

Groups: system (every system scenario but the faces'), faces, and each app; a group with more screens than a page
holds goes on several pages (NAME-01.png, NAME-02.png, ...). Films (a motion's frames on one strip) are left out.
"""
import argparse, glob, os, re, sys
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FIGOS = os.path.dirname(os.path.dirname(HERE))
FONT = os.path.join(FIGOS, 'components/figos/assets/MonaSans-Medium.ttf')
FACES = ['p2-face', 'p3-faces', 'p3-face-edit', 'p3-app-face', 'p3-face-escape']
BG, INK, DIM, WARN = (0x2A, 0x2C, 0x2F), (0xF4, 0xF5, 0xF6), (0xA8, 0xAC, 0xB0), (0xFF, 0xB4, 0x54)
GAP, PAD, LAB, HEAD = 16, 28, 34, 112
PER_ROW, ROWS = 2, 8


def shots_in_order(scn, names):
    """The shot names in the order the scenario takes them (the rest after, by name)."""
    order = []
    if os.path.isfile(scn):
        for line in open(scn):
            m = re.match(r'\s*shot\s+(\S+)', line)
            if m and m.group(1) in names and m.group(1) not in order: order.append(m.group(1))
    return order + sorted(n for n in names if n not in order)


def system_cells(out240):
    cells = {}
    gold = os.path.join(HERE, 'golden')
    for scn in sorted(glob.glob(os.path.join(HERE, 'scenarios', '*.scn'))):
        name = os.path.splitext(os.path.basename(scn))[0]
        names = [os.path.basename(p)[len(name) + 2:-4] for p in glob.glob(os.path.join(gold, f'{name}__*.png'))
                 if not p.endswith('.film.png')]     # (films: strips of a motion's frames, not one screen)
        group = 'faces' if name in FACES else 'system'
        for shot in shots_in_order(scn, names):
            cells.setdefault(group, []).append((f'{name} · {shot}', os.path.join(gold, f'{name}__{shot}.png'),
                                                os.path.join(out240, name, f'{shot}.png')))
    return cells


def app_cells(check240):
    cells = {}
    for gdir in sorted(glob.glob(os.path.join(FIGOS, 'apps', '*', 'golden', '*'))):
        app, scn = gdir.split(os.sep)[-3], os.path.basename(gdir)
        names = [os.path.basename(p)[:-4] for p in glob.glob(os.path.join(gdir, '*.png'))]
        for shot in shots_in_order(os.path.join(FIGOS, 'apps', app, 'scenarios', f'{scn}.scn'), names):
            cells.setdefault(app, []).append((f'{scn} · {shot}', os.path.join(gdir, f'{shot}.png'),
                                              os.path.join(check240, app, scn, f'{shot}.png')))
    return cells


_masks = {}
def disc(n):
    """An antialiased disc n px across: the glass (the shot's square corners are not part of the screen)."""
    if n not in _masks:
        big = Image.new('L', (n * 4, n * 4), 0)
        ImageDraw.Draw(big).ellipse((0, 0, n * 4 - 1, n * 4 - 1), fill=255)
        _masks[n] = big.resize((n, n), Image.LANCZOS)
    return _masks[n]


def page(title, cells, path, font, small):
    cw = 466 + GAP + 240 + GAP + 480
    ch = LAB + 480
    rows = (len(cells) + PER_ROW - 1) // PER_ROW
    W = PAD * 2 + PER_ROW * cw + (PER_ROW - 1) * PAD * 2
    H = HEAD + rows * (ch + PAD) + PAD
    img = Image.new('RGB', (W, H), BG)
    d = ImageDraw.Draw(img)
    d.text((PAD, 22), title, font=font, fill=INK)
    d.text((PAD, 66), '466 px at its own pixels  ·  240 px at its own pixels  ·  240 px doubled (480 px: the 240 glass beside '
                      'the 466 one if they are 32.4 mm and 31.4 mm across; not measured)', font=small, fill=DIM)
    missing = 0
    for i, (label, p466, p240) in enumerate(cells):
        x = PAD + (i % PER_ROW) * (cw + PAD * 2)
        y = HEAD + (i // PER_ROW) * (ch + PAD)
        d.text((x, y + 4), label, font=small, fill=INK)
        a = Image.open(p466).convert('RGB') if os.path.isfile(p466) else None
        b = Image.open(p240).convert('RGB') if os.path.isfile(p240) else None
        top = y + LAB
        if a: img.paste(a, (x, top + 7), disc(a.width) if a.size == (466, 466) else None)
        if b:
            img.paste(b, (x + 466 + GAP, top + 120), disc(b.width) if b.size == (240, 240) else None)
            img.paste(b.resize((480, 480), Image.NEAREST), (x + 466 + GAP + 240 + GAP, top), disc(480))
        else:
            missing += 1
            d.text((x + 466 + GAP, top + 120), 'no 240 shot', font=small, fill=WARN)
    img.save(path, optimize=True)
    return missing


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', default=os.path.join(FIGOS, 'tools/host/build/size-sheets'))
    ap.add_argument('--sys240', default=os.path.join(HERE, 'build-240/os-test/out'))
    ap.add_argument('--apps240', default=os.path.join(HERE, 'build-240/check'))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    font, small = ImageFont.truetype(FONT, 34), ImageFont.truetype(FONT, 22)
    groups = system_cells(a.sys240)
    groups.update(app_cells(a.apps240))
    per = PER_ROW * ROWS
    total = missing = 0
    for g in ['system', 'faces'] + sorted(k for k in groups if k not in ('system', 'faces')):
        cells = groups.get(g, [])
        pages = (len(cells) + per - 1) // per
        for k in range(pages):
            part = cells[k * per:(k + 1) * per]
            path = os.path.join(a.out, f'{g}-{k + 1:02d}.png')
            missing += page(f'{g}  ·  page {k + 1} of {pages}  ·  {len(cells)} screens', part, path, font, small)
            total += len(part)
            print(path)
    print(f'{total} screens; {missing} without a 240 shot')
    return 1 if missing else 0


if __name__ == '__main__':
    sys.exit(main())
