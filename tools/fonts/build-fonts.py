# /// script
# requires-python = ">=3.11"
# dependencies = ["fonttools==4.67.0", "uharfbuzz==0.56.3"]
# ///
"""The round shell's fonts: static Google Sans Flex instances, one for each Wear type role, small enough to embed.

    uv run tools/fonts/build-fonts.py            # from the figOS repository

What it does, and why:
- Downloads Google Sans Flex (OFL, no Reserved Font Name) from google/fonts at a pinned commit and checks its sha256.
- Makes a static instance for every distinct (wght, wdth, opsz) the type roles use, with ROND and slnt pinned too
  (fontTools varLib.instancer, every axis given, so nothing falls back to a default).
  opsz = the role's size in sp: Android sets opsz to the text size automatically for variable fonts (auto optical
  sizing). That Wear does exactly this on the watch is unverified; it is the font's intended use.
- Numeral roles get tabular figures baked in (the digits' cmap points at the .tf glyphs), so a clock doesn't jitter;
  stb_truetype has no GSUB.
- Kerning: stb_truetype reads the legacy 'kern' table (and only simple GPOS PairPos with XAdvance, no extension
  lookups; Google Sans Flex's kern lookups are wrapped in extensions). So pair kerning is measured by shaping every
  pair of the subset's characters with HarfBuzz (kern on, ligatures off) and written as a compact class table
  ('CKRN', see kern_table: ~10 KB a font, against ~36 KB as a legacy 'kern' pair list) that text.c reads itself;
  GPOS/GSUB/GDEF are dropped, so stb_truetype adds nothing of its own. Pairs smaller than KERN_MIN_PX at the role's
  own size are left out.
- Subset to Latin, Latin-1 and the UI punctuation; hinting dropped (stb_truetype doesn't hint); glyph names dropped.
  The name table keeps the copyright and licence records (OFL §2).
- Writes components/figos/assets/fonts/*.ttf, OFL.txt, TRADEMARKS.md, fonts.cmake (the EMBED_FILES list),
  MANIFEST.txt (every output's size and sha256), and components/figos/core/text_fonts.{h,c} (the font registry and the type
  role constants, generated from ROLES below so the scale lives in one place).

Run it twice: the outputs are byte-identical (timestamps are pinned to the source font's).
"""
import hashlib
import io
import os
import struct
import sys
import urllib.request
from pathlib import Path

import uharfbuzz as hb
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.DefaultTable import DefaultTable
from fontTools.varLib import instancer

# ---- upstream, pinned ----
COMMIT = "bd8f81ddb5c74d5c8897b36ad88b440266245103"   # google/fonts, "Adding latest GSF v5.000 (#11097)", 2026-10-09
BASE = f"https://raw.githubusercontent.com/google/fonts/{COMMIT}/ofl/googlesansflex/"
SOURCES = {
    "GoogleSansFlex[ROND,opsz,slnt,wdth,wght].ttf":
        ("GoogleSansFlex%5BROND%2Copsz%2Cslnt%2Cwdth%2Cwght%5D.ttf",
         "a9ac770798857d5e8ac593ced42b22e40a7c08cec98319f92b0eccc2783a77ba"),
    "OFL.txt": ("OFL.txt", "fc13d69f63e36d284b6e383d4d1463d8ad404f0aa065e57cf961252d51063137"),
    "TRADEMARKS.md": ("TRADEMARKS.md", "5cad381c0828db656f32a787a1eff76db3303c74ec4f94668ae9fc2873ffe42f"),
}

# ---- choices ----
ROND = 100          # the rounded axis, 0–100. Wear OS 6 brought "more rounded fonts"; the exact value is a choice.
SLNT = 0
KERN_MIN_PX = 0.2   # kerning pairs smaller than this at the role's size are dropped
PX_PER_SP = 2       # the shell's grid: 466 px = 233 dp

# The Wear Material 3 type scale (design/round-shell/wear-m3-spec.md §3.1, from TypeScaleTokens.kt):
# role, size sp, line height sp, wght, wdth, tracking sp (arc roles: top, bottom), tabular figures
ROLES = [
    ("ARC_LARGE",            18, 22, 599, 100, (0.4, 1.6), False),
    ("ARC_MEDIUM",           15, 18, 599, 100, (0.6, 1.4), False),
    ("ARC_SMALL",            14, 16, 560, 100, (0.6, 1.4), False),
    ("DISPLAY_LARGE",        40, 44, 500, 110, 0.2, False),
    ("DISPLAY_MEDIUM",       30, 34, 520, 110, 0.2, False),
    ("DISPLAY_SMALL",        24, 26, 550, 110, 0.2, False),
    ("TITLE_LARGE",          18, 20, 500, 110, 0.2, False),
    ("TITLE_MEDIUM",         16, 18, 550, 110, 0.4, False),
    ("TITLE_SMALL",          14, 16, 550, 110, 0.4, False),
    ("LABEL_LARGE",          20, 22, 500, 110, 0.4, False),
    ("LABEL_MEDIUM",         15, 18, 500, 110, 0.4, False),
    ("LABEL_SMALL",          13, 16, 500, 110, 0.4, False),
    ("BODY_LARGE",           16, 18, 450, 110, 0.4, False),
    ("BODY_LARGE_PROMINENT", 16, 18, 650, 110, 0.4, False),
    ("BODY_MEDIUM",          14, 16, 450, 110, 0.4, False),
    ("BODY_MEDIUM_PROMINENT", 14, 16, 650, 110, 0.4, False),
    ("BODY_SMALL",           12, 14, 500, 110, 0.4, False),
    ("BODY_SMALL_PROMINENT", 12, 14, 700, 110, 0.4, False),
    ("BODY_EXTRA_SMALL",     10, 12, 500, 104, 0.2, False),
    ("BODY_EXTRA_SMALL_PROMINENT", 10, 12, 700, 104, 0.2, False),
    ("NUMERAL_EXTRA_LARGE",  60, 60, 560, 110, 0.0, True),
    ("NUMERAL_EXTRA_LARGE_PROMINENT", 60, 60, 760, 110, 0.0, True),
    ("NUMERAL_LARGE",        50, 50, 580, 110, 0.0, True),
    ("NUMERAL_LARGE_PROMINENT", 50, 50, 780, 110, 0.0, True),
    ("NUMERAL_MEDIUM",       40, 40, 580, 100, 0.0, True),
    ("NUMERAL_MEDIUM_PROMINENT", 40, 40, 780, 100, 0.0, True),
    ("NUMERAL_SMALL",        30, 30, 550, 100, 0.0, True),
    ("NUMERAL_SMALL_PROMINENT", 30, 30, 750, 100, 0.0, True),
    ("NUMERAL_EXTRA_SMALL",  24, 24, 550, 100, 0.0, True),
    ("NUMERAL_EXTRA_SMALL_PROMINENT", 24, 24, 750, 100, 0.0, True),
    # the circular controls' large numerals (design/round-shell/circular): proportional figures at the normal width, the
    # optical size of their pixel size (96, not 48), so "21" sits tight
    ("NUMERAL_DISPLAY",      48, 48, 580, 100, 0.0, False),
]
OPSZ_PX = {"NUMERAL_DISPLAY"}   # roles whose opsz is their size in px (the prototype's), not in sp

# The watch faces' times (design/os/face-model.md §2, the prototype's faces.js makeTime): a role each, its own ROND,
# subset to what a time is made of (digits, the colon, the hyphen of "--:--"), so each costs a few KB of flash, not 30.
# role, size sp, line height sp, wght, wdth, tracking sp, tabular figures, ROND
FACE_ROLES = [
    ("FACE_MODULAR",   67, 67, 540, 100, -0.5, True, 0),     # 134 px, Pixel Watch 4 "Modular"
    ("FACE_BOLD",      86, 86, 760, 100, -2.0, True, 100),   # 172 px, "Bold": rounded, heavy
    ("FACE_COMPANION", 59, 59, 520, 100, -0.5, True, 50),    # 118 px, the Companion face
    ("FACE_CARD",      52, 52, 520, 100, -0.5, True, 0),     # 104 px, "Reveal" (on the card)
]
FACE_CHARS = sorted({ord(c) for c in "0123456789:-"} | {0x20})

# Latin, Latin-1, the UI's punctuation (… “ ” ‘ ’ – — • · × are in it; ✓ is not in Google Sans Flex: text.c falls
# back to Monaspace Neon for it)
UNICODES = sorted(set(range(0x20, 0x7F)) | set(range(0xA0, 0x100)) |
                  {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x2713})

# Fonts the firmware embeds as they are (not built here): the code face (Monaspace Neon), and Mona Sans (kept so a
# brand face instead of Google Sans Flex stays a one-line change, and the host harness's sheets have a label face).
EXTERNAL = [
    ("MONO", "assets/MonaspaceNeon-Medium.otf"),
    ("MONA_MEDIUM", "assets/MonaSans-Medium.ttf"),
    ("MONA_SEMIBOLD", "assets/MonaSans-SemiBold.ttf"),
]


def sha256(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def fetch(cache: Path) -> dict:
    cache.mkdir(parents=True, exist_ok=True)
    out = {}
    for name, (quoted, digest) in SOURCES.items():
        p = cache / name
        if not p.exists():
            print(f"  downloading {name}")
            with urllib.request.urlopen(BASE + quoted) as r:
                p.write_bytes(r.read())
        data = p.read_bytes()
        if sha256(data) != digest:
            sys.exit(f"{name}: sha256 {sha256(data)} != pinned {digest} (delete {p} to download it again)")
        out[name] = data
    return out


def instance_key(role):
    name, size, _, wght, wdth, _, tnum = role[:7]
    if name in OPSZ_PX:
        size = size * PX_PER_SP
    rond = role[7] if len(role) > 7 else ROND
    digits = len(role) > 7                                   # the face roles: digits only
    return (wght, wdth, size, tnum, rond, digits)


def _suffix(key):
    wght, wdth, opsz, tnum, rond, digits = key
    return (f"-r{rond}" if rond != ROND else "") + ("-digits" if digits else "")


def instance_name(key):
    wght, wdth, opsz, tnum, rond, digits = key
    return f"GoogleSansFlex-w{wght}-wd{wdth}-op{opsz}{'-tnum' if tnum else ''}{_suffix(key)}.ttf"


def c_id(key):
    wght, wdth, opsz, tnum, rond, digits = key
    return f"TF_GSF_W{wght}_WD{wdth}_OP{opsz}{'_TNUM' if tnum else ''}{_suffix(key).replace('-', '_').upper()}"


def symbol(filename):
    return "_binary_" + "".join(ch if ch.isalnum() else "_" for ch in filename) + "_start"


def bake_tnum(font: TTFont):
    """Point the digits at the tabular glyphs (what the 'tnum' feature would substitute)."""
    tf = {}
    for fr in font["GSUB"].table.FeatureList.FeatureRecord:
        if fr.FeatureTag != "tnum":
            continue
        for li in fr.Feature.LookupListIndex:
            lk = font["GSUB"].table.LookupList.Lookup[li]
            for st in lk.SubTable:
                if lk.LookupType == 7:
                    st = st.ExtSubTable
                tf.update(getattr(st, "mapping", {}) or {})
    for table in font["cmap"].tables:
        if not table.isUnicode():
            continue
        for cp in range(0x30, 0x3A):
            g = table.cmap.get(cp)
            if g in tf:
                table.cmap[cp] = tf[g]


def measure_kerning(font: TTFont, size_px: float, unicodes=None):
    """Pair kerning in font units, by shaping each pair of the subset's characters (kern on, ligatures off)."""
    buf = io.BytesIO()
    font.save(buf)
    face = hb.Face(buf.getvalue())
    hbf = hb.Font(face)
    upem = font["head"].unitsPerEm
    cmap = font.getBestCmap()
    hmtx = font["hmtx"]
    chars = [cp for cp in (unicodes or UNICODES) if cp in cmap and cp > 0x20 and cp != 0xA0]
    feats = {"kern": True, "liga": False, "clig": False, "calt": False, "dlig": False, "ccmp": False}
    pairs = {}
    min_units = KERN_MIN_PX * upem / size_px
    for a in chars:
        ga, adv_a = cmap[a], hmtx[cmap[a]][0]
        for b in chars:
            buf = hb.Buffer()
            buf.add_codepoints([a, b])
            buf.guess_segment_properties()
            hb.shape(hbf, buf, feats)
            info, pos = buf.glyph_infos, buf.glyph_positions
            if len(info) != 2:
                continue
            k = pos[0].x_advance - adv_a + pos[1].x_offset
            if abs(k) >= min_units:
                pairs[(ga, cmap[b])] = int(round(k))
    return pairs


def kern_table(nglyphs: int, pairs: dict) -> DefaultTable:
    """Class kerning, as text.c reads it ('CKRN', big-endian):
        u16 version (1), u16 glyphs, u16 left classes L, u16 right classes R, u8 shift, u8 0,
        u8 left_class[glyphs], u8 right_class[glyphs], i8 value[L × R]   (font units = value << shift)
    Glyphs whose kerning rows (columns) are equal once quantised share a class; class 0 kerns nothing. The shift is
    the smallest that fits the largest pair in an int8 (the error is at most half a step: ≤ 0.002 em here)."""
    big = max((abs(v) for v in pairs.values()), default=0)
    shift = 0
    while (big >> shift) > 127 or (big + (1 << shift >> 1)) >> shift > 127:
        shift += 1
    q = {p: int(round(v / (1 << shift))) for p, v in pairs.items()}
    q = {p: v for p, v in q.items() if v}
    lefts = sorted({a for a, _ in q})
    rights = sorted({b for _, b in q})
    rows, lclass = {(0,) * len(rights): 0}, [0] * nglyphs
    for a in lefts:
        lclass[a] = rows.setdefault(tuple(q.get((a, b), 0) for b in rights), len(rows))
    rclass = [0] * nglyphs
    row_list = sorted(rows, key=rows.get)
    cols = {}
    for j, b in enumerate(rights):
        rclass[b] = cols.setdefault(tuple(r[j] for r in row_list), len(cols) + 1)
    L, R = len(rows), len(cols) + 1
    if L > 255 or R > 255:
        sys.exit(f"kerning: {L} × {R} classes don't fit a byte")
    matrix = bytearray(L * R)
    col_of = {c: col for col, c in cols.items()}
    for li, r in enumerate(row_list):
        for rc in range(1, R):
            v = col_of[rc][li]
            matrix[li * R + rc] = v & 0xFF
    t = DefaultTable("CKRN")
    t.data = (struct.pack(">HHHHBB", 1, nglyphs, L, R, shift, 0) + bytes(lclass) + bytes(rclass) + bytes(matrix))
    return t


def build_instance(vf_bytes: bytes, key, out: Path):
    wght, wdth, opsz, tnum, rond, digits = key
    unicodes = FACE_CHARS if digits else UNICODES
    vf = TTFont(io.BytesIO(vf_bytes))
    created = vf["head"].created
    font = instancer.instantiateVariableFont(
        vf, {"wght": wght, "wdth": wdth, "opsz": opsz, "ROND": rond, "slnt": SLNT}, inplace=False)
    if tnum:
        bake_tnum(font)
    pairs = measure_kerning(font, opsz * PX_PER_SP, unicodes)

    opts = subset.Options()
    opts.layout_features = []
    opts.hinting = False
    opts.glyph_names = False
    opts.notdef_outline = True
    opts.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    opts.name_languages = [0x409]
    opts.drop_tables += ["GSUB", "GPOS", "GDEF", "BASE", "STAT", "gasp", "prep", "fpgm", "cvt ", "hdmx", "VDMX",
                         "LTSH", "DSIG", "meta"]
    sub = subset.Subsetter(opts)
    sub.populate(unicodes=unicodes)
    sub.subset(font)
    order = font.getGlyphOrder()
    gid = {n: i for i, n in enumerate(order)}
    font["CKRN"] = kern_table(len(order), {(gid[a], gid[b]): v for (a, b), v in pairs.items() if a in gid and b in gid})
    npairs = sum(1 for (a, b) in pairs if a in gid and b in gid)

    font["head"].created = created
    font["head"].modified = created
    font.recalcTimestamp = False
    font.save(out, reorderTables=True)
    return npairs, len(order)


def write_registry(main: Path, instances, roles):
    h = ["// Generated by tools/fonts/build-fonts.py: do not edit. The fonts text.c knows, and the Wear type roles.",
         "#pragma once", "#include <stdint.h>", "#include <stddef.h>", "", "typedef enum {"]
    for key in instances:
        wght, wdth, opsz, tnum, rond, digits = key
        h.append(f"    {c_id(key)},   // Google Sans Flex wght {wght} wdth {wdth} opsz {opsz} ROND {rond} slnt {SLNT}"
                 f"{' tabular figures' if tnum else ''}{' (digits, colon, hyphen only)' if digits else ''}")
    for name, path in EXTERNAL:
        h.append(f"    TF_{name},   // {Path(path).name}")
    h += ["    TF_COUNT", "} text_font_id;", "",
          "typedef struct { const char *name; const uint8_t *data; } text_font_info;",
          "/// Each font's name and data (embedded in flash).", "extern const text_font_info text_fonts[TF_COUNT];",
          "", f"#define TEXT_GSF_ROND {ROND}", "", "// the font of each type role"]
    for r in roles:
        h.append(f"#define TF_{r[0]} {c_id(instance_key(r))}")
    (main / "text_fonts.h").write_text("\n".join(h) + "\n")

    c = ["// Generated by tools/fonts/build-fonts.py: do not edit.", '#include "text.h"',
         '#include "fig_gfx.h"   // FIG_W: the panel size picks the small roles', ""]
    for key in instances:
        c.append(f'extern const uint8_t {c_id(key).lower()}[] asm("{symbol(instance_name(key))}");')
    for name, path in EXTERNAL:
        c.append(f'extern const uint8_t tf_{name.lower()}[] asm("{symbol(Path(path).name)}");')
    c += ["", "const text_font_info text_fonts[TF_COUNT] = {"]
    for key in instances:
        c.append(f'    [{c_id(key)}] = {{ "{instance_name(key)[:-4]}", {c_id(key).lower()} }},')
    for name, path in EXTERNAL:
        c.append(f'    [TF_{name}] = {{ "{Path(path).stem}", tf_{name.lower()} }},')
    c += ["};", "", f"// The Wear type scale at {PX_PER_SP} px per sp: font, size (em) px, line height px, tracking px."]
    for role in roles:
        name, size, line, wght, wdth, tr, tnum = role[:7]
        k = PX_PER_SP
        if isinstance(tr, tuple):
            c.append(f"const fig_text_style_t FIG_TYPE_{name} = {{ TF_{name}, {size * k}, {line * k}, {tr[0] * k:.1f}f }};")
            c.append(f"const fig_text_style_t FIG_TYPE_{name}_BOTTOM = {{ TF_{name}, {size * k}, {line * k}, {tr[1] * k:.1f}f }};")
        elif name in SMALL_PANEL:
            # a small panel (the CrowPanel's 240 px, drawn at 0.515 of the 466 reference): the smallest roles a step
            # larger, so none lands under 12 panel px (design/os/multi-size.md section 3.3)
            ss, sl, st = SMALL_PANEL[name]
            c.append("#if FIG_W < 300")
            c.append(f"const fig_text_style_t FIG_TYPE_{name} = {{ TF_{name}, {ss}, {sl}, {st:.1f}f }};")
            c.append("#else")
            c.append(f"const fig_text_style_t FIG_TYPE_{name} = {{ TF_{name}, {size * k}, {line * k}, {tr * k:.1f}f }};")
            c.append("#endif")
        else:
            c.append(f"const fig_text_style_t FIG_TYPE_{name} = {{ TF_{name}, {size * k}, {line * k}, {tr * k:.1f}f }};")
    (main / "text_fonts.c").write_text("\n".join(c) + "\n")


# The small panel's sizes (px, line px, tracking px) for the roles that would land under 12 panel px at 240
SMALL_PANEL = {
    "LABEL_SMALL": (27, 32, 0.6),
    "BODY_SMALL": (26, 30, 0.6), "BODY_SMALL_PROMINENT": (26, 30, 0.6),
    "BODY_EXTRA_SMALL": (24, 28, 0.4), "BODY_EXTRA_SMALL_PROMINENT": (24, 28, 0.4),
}


def main():
    root = Path(__file__).resolve().parents[2]            # this repository
    os_dir = Path(os.environ.get("FIGOS_OS", root / "components" / "figos"))   # the OS component embeds the fonts
    main_dir = os_dir / "core"                            # text_fonts.{h,c} live with text.c
    out_dir = os_dir / "assets" / "fonts"
    out_dir.mkdir(parents=True, exist_ok=True)
    src = fetch(Path(__file__).resolve().parent / ".cache")
    vf = src["GoogleSansFlex[ROND,opsz,slnt,wdth,wght].ttf"]

    instances = []
    for r in ROLES + FACE_ROLES:
        k = instance_key(r)
        if k not in instances:
            instances.append(k)
    for old in out_dir.glob("GoogleSansFlex-*.ttf"):
        if old.name not in {instance_name(k) for k in instances}:
            old.unlink()

    manifest = [f"# Google Sans Flex from google/fonts@{COMMIT}",
                f"# source sha256 {SOURCES['GoogleSansFlex[ROND,opsz,slnt,wdth,wght].ttf'][1]}",
                f"# ROND {ROND}, slnt {SLNT}, kerning pairs >= {KERN_MIN_PX} px at the role's size",
                "# file  bytes  glyphs  kern-pairs  sha256"]
    total = 0
    for k in instances:
        out = out_dir / instance_name(k)
        npairs, nglyphs = build_instance(vf, k, out)
        data = out.read_bytes()
        total += len(data)
        manifest.append(f"{out.name}  {len(data)}  {nglyphs}  {npairs}  {sha256(data)}")
        print(f"  {out.name}: {len(data)} bytes, {nglyphs} glyphs, {npairs} kerning pairs")
    manifest.append(f"# total {total} bytes in {len(instances)} instances")
    (out_dir / "OFL.txt").write_bytes(src["OFL.txt"])
    (out_dir / "TRADEMARKS.md").write_bytes(src["TRADEMARKS.md"])
    (out_dir / "MANIFEST.txt").write_text("\n".join(manifest) + "\n")
    files = [f'"assets/fonts/{instance_name(k)}"' for k in instances] + [f'"{p}"' for _, p in EXTERNAL]
    (out_dir / "fonts.cmake").write_text(
        "# Generated by tools/fonts/build-fonts.py: the fonts components/figos/CMakeLists.txt embeds.\n"
        "set(FIGOS_FONT_FILES\n    " + "\n    ".join(files) + ")\n")
    write_registry(main_dir, instances, ROLES + FACE_ROLES)
    print(f"{len(instances)} instances, {total} bytes, in {out_dir}")


if __name__ == "__main__":
    main()
