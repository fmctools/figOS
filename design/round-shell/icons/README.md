# App icons

Every figOS app has an icon: a full-bleed disc with artwork on it. This folder holds the reference apps' icon sources,
one SVG per app (and an optional detailed form beside it), and this page says how to draw your own and turn it into C
with `tools/gen-app-icons.py`. The OS draws the icon in the launcher's grid and list, on notification cards and in the
notifications list, in the app's tile title, in Settings › Apps, on the ongoing-activity chip (when the activity has no
icon of its own), and as an "App shortcut" complication it adds for every app with artwork (`<id>.app`). The API is
`components/figos/include/fig_app_icon.h`.

## 1. The look

The icons follow the Material 3 Expressive product icons of the Pixel Watch launcher.

1. The disc is one flat colour, drawn by the OS. Pick it from your app's own screens: the colour of its seed, its field
   or its main art. Saturated primaries read as toys next to the rest of the set.
2. The glyph is bold and rounded and fills about 60 to 70 % of the disc. It says what the app is: the reference Timer is
   a dial, Tilt Maze is its own round maze, 2048 is a 2 × 2 board of its tiles.
3. Use two or three tones of the app's palette in overlapping planes. A detailed form may use soft gradients and
   translucent glass planes.
4. Each shape is opaque where it overlaps another. One shape never shows through another (the reference Weather's
   cloud is opaque, with the sun behind it).
5. The icon must read at 36 px on black, its smallest size.

Do: keep the art off the disc's edge. The generator clips it 1.25 px inside the disc, so the OS's antialiased circle
is the only edge.
Don't: use specular highlights, sphere shading, drop shadows, vignettes, sheens, halos, glows, extra rings round
things, outlines, hand-drawn strokes or texture.
Don't: make the disc black or near-black. On the black launcher it disappears and the icon reads as loose art. The
generator refuses a disc whose brightest channel is below `0x24`. For a dark icon use a dark grey such as `#2B2930` or
lighter.

## 2. The SVG

Draw on a 192 × 192 viewBox (Material's product-icon grid: 400 % of 48 dp). The disc is a circle with the id `disc`
and one flat fill. The generator reads its colour and never rasterises it.

```xml
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 192 192" width="192" height="192">
  <circle id="disc" cx="96" cy="96" r="96" fill="#RRGGBB"/>
  <!-- the colour form: anything else (paths, linear and radial gradients, opacity, <image href="relative.png">) -->
</svg>
```

There are two kinds of content.

- **The colour form** (every reference app uses it). Anything goes after the disc. The generator renders the art with
  resvg without the disc, flattens it over the disc's colour, and stores it as 8-bit indices into one palette of up to
  256 colours (index 0 is the disc).
- **The flat form.** Instead of free art, a `<g id="glyph" fill="#RRGGBB">` and an optional
  `<g id="accent" fill="#RRGGBB">` drawn over it, each in its one flat colour. Holes in the glyph show the disc. The
  generator stores two A8 coverage masks.

Rules for the SVG:

- Keyline shapes help the set read as one family: a 176 px circle, a 152 px square, 176 × 128 rectangles. A Material
  Symbols glyph (FILL 1) scaled to the 152 px square fills 66 % of the disc.
- Text renders in figOS's own font (Google Sans Flex). For any other font, outline the text first:
  `usvg --use-font-file FONT in.svg out.svg`.
- Keep gradients vertical where you can. A vertical gradient keeps neighbouring palette indices equal along a row, so
  the OS's blit takes its cheapest path.
- An `<image>` path is relative to the SVG.

## 3. Two forms per app

An icon has a flat form, `NAME.svg`, and may have a detailed one beside it, `NAME.hd.svg`.

| File | Panels | Content |
| --- | --- | --- |
| `NAME.svg` | every panel (required) | solid fills, no gradients. A small, low-density panel such as the CrowPanel's 240 px shows this one, and fine detail is unreadable there. |
| `NAME.hd.svg` | 400 px wide and wider (optional) | the same picture, palette and disc, finished with glass planes and gradients. Without it the flat form shows everywhere. |

Both keep the disc flat and draw the same idea in the same place. Only the finish changes. The generator writes both
into the app's one `.c` file under `#if FIG_W >= 400`, so each board compiles only its own.

## 4. Making it

Put the SVG in `design/round-shell/icons/NAME.svg` (and `NAME.hd.svg` if you have one), then run:

```bash
python3 tools/gen-app-icons.py NAME --svg design/round-shell/icons/NAME.svg --out apps/NAME/NAME_icon.c --symbol NAME_ICON
```

- It needs resvg (`brew install resvg`; on Windows MSYS2's, see `bin/figos doctor`) and Pillow.
- It finds `NAME.hd.svg` beside `NAME.svg` by itself.
- It renders each form at 128, 92, 66, 48 and 36 px, crops to the art, and writes const tables in flash. The output
  records the SVG's hash.
- `--symbol` defaults to `NAME_ICON` in capitals.
- Run with no arguments, it regenerates figOS's own icons into their folders. `--check` fails when one of figOS's own
  outputs is older than its SVG or the bitmaps it draws; `make test` runs it.

The generated file is committed, so a build needs no resvg. Then wire it into the app:

1. Add `NAME_icon.c` to the `SRCS` in `apps/NAME/CMakeLists.txt`.
2. Declare `extern const fig_app_icon_t NAME_ICON;` and set `.icon_image = &NAME_ICON` in the `fig_app_t`.
3. Keep `.icon` (an OS glyph, `FIG_ICON_*`) as the fallback.

To draw the icon yourself, call `fig_app_icon(f, a, &APP, cx, cy, d)`, or `fig_app_icon_dim` with a dim factor.

## 5. How the OS draws it

- The disc is the OS's analytic antialiased circle at the exact fractional centre and diameter, drawn every frame, so a
  moving, shrinking icon has a smooth edge at every size.
- The art is the smallest made size at or above the size drawn, resampled bilinearly in fixed point at the exact
  fractional offset. Nothing steps while the launcher's sphere scales an icon, an app grows out of its icon, or the
  swipe back shrinks it in.
- At alpha below 1 each pixel moves toward the faded disc by the same amount, which is exactly the icon at that alpha.
  The launcher's rim dimming is a multiply toward black.

## 6. The reference set

Each reference app's icon is in this folder as `NAME.svg` and `NAME.hd.svg`. Open them as worked examples.

| App | Disc | Art |
| --- | --- | --- |
| Clock (`timer`) | navy `#283C6B` | a cream dial, 12 ticks, two dark hands, an amber timer sector |
| Pomodoro | tomato `#D24A3D` | a pale pink ring (25 minutes left) on a rose track, "25", a sage star calyx |
| 2048 (`tiles`) | ochre `#EBA431` | the 2 × 2 tiles 2 0 4 8 in cream, the 8 in brown |
| Level | cream `#F4E8CC` | a vial close up: cream liquid, the orange bubble, two brown marks |
| Weather | blue `#4C90DA` | a soft gold sun behind an opaque white cloud |
| Calendar (`agenda`) | red `#B5402C` | a month's page with two rings, today marked |
| Tilt Maze (`tiltmaze`) | blue `#2B4C80` | the round maze: pale-blue walls, a green goal, an amber ball |
| Orbit | navy `#223B70` | the field's ring, a pale paddle on the rim, a light-blue ball and its trail |
| Controller | coral `#E35E3D` | the 2 × 2 deck: play lit in cream; fast-forward, bolt and record on rose keys |
| Notes | honey `#E9B743` | a cream speech bubble with a voice in it |
| Sample UI (`playground`) | graphite `#383D4F` | a switch, a button and a slider |
| Lamp | graphite `#35343E` | the ring of 24 hues around a white light |
| Settings | slate grey `#596377` | Material Symbols' gear |

The discs come from each app's own scheme (`core/theme.c`) and fields (`ui/circ.c`). Neighbours in the launcher differ
in hue.

## Sources

- Wear OS iconography (Material's principles): https://developer.android.com/design/ui/wear/guides/m2-5/styles/icons
- Wear OS app quality (a 48 dp launcher icon on a black splash): https://developer.android.com/docs/quality-guidelines/wear-app-quality
- Adaptive icons (108 dp layers, a 72 dp viewport, a 66 dp safe zone, no shadows): https://developer.android.com/develop/ui/views/launch/icon_design_adaptive
- Material product icons (the 192 grid, keylines of a 176 circle, a 152 square, 176 × 128): https://m2.material.io/design/iconography
- Material Symbols (a 24-unit grid, the FILL axis, Apache-2.0): https://m3.material.io/styles/icons/designing-icons, https://github.com/google/material-design-icons
- Material 3 Expressive Wear OS app icons: https://9to5google.com/2025/10/03/material-3-expressive-wear-os-google-apps/
