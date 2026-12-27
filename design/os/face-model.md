# The watch faces and the face model

figOS draws every watch face itself. Apps provide typed data (complications), an optional live element on one face (a
hero), and running tasks (ongoing activities); the face draws all of it in its own style, in the slots the user filled.
An app never draws on a face, except when the user makes the app itself the face, or picks a face the app draws (§9). This document is the binding spec for
`components/figos/include/fig_face.h` and the face fields of `fig_app_t` in `figos.h`; the implementation is
`components/figos/sys/face.c`. When this text and the code disagree, the code is right and this text is a bug. The model
follows Wear OS: complications, ongoing activities and tiles are separate surfaces, and a live app element is a custom
face, as Pixel's photo faces are.

## 1. The surfaces an app can use

| Surface | What it is | API | When to use it |
| --- | --- | --- | --- |
| Complication | a small typed value the app provides and the face draws in a slot the user picks | `fig_comp_provider_t`, `fig_app_t.complications` | a number, a short status or an icon worth a glance (time left, the temperature) |
| Ongoing activity | a running task the OS shows on every face, as a chip at 6 o'clock with a way back into the app | `fig_ongoing_start` | while something runs that the user started and may want to return to (a timer, a focus session) |
| Tile | a page right of the face | `fig_app_t.tile` (`fig_tile_t`, `figos.h`) | a summary with one action |
| Hero | the app's own live drawing in a clipped box on the Companion face | `fig_app_t.hero` (`fig_face_hero_t`) | a character or a live picture that is the app's identity |
| A face of the app's | the app draws the whole face; the home stays the OS's | `fig_app_t.face_draw`; an installed app's `face_draw()` | a watch face of your own |
| The app as the face | the app's screen replaces the watch face, and takes every touch | `fig_app_t.face_screen` | an app whose whole purpose is to be looked at in place of the time |

Do not use a complication or the face for connection or system status. No face shows connection text. A provider that
cannot get data returns NO_DATA ("--"), and the app explains the problem on its own screens or in one notification.

## 2. The four faces

All four draw the time from a type role of its own, the date as the day's name and its number in a tonal chip, the OS's
unread dot at 9 o'clock and the ongoing chip at 6 o'clock. None shows seconds, so a face sends nothing between minutes
unless a slot, the chip or the hero changes. The time is 12-hour without a leading zero (9:41) unless the clock is set
to 24-hour (`fig__clock_24h`). Bold pads the hour (09 over 41).

| Face | Code | Time | Slots: id, shape, centre, size, type order, default providers | Hero |
| --- | --- | --- | --- | --- |
| Modular (the default) | `md` | `FIG_TYPE_FACE_MODULAR`: 134 px, wght 540, ROND 0, one line, top at y 100; date top at y 62 | `l` circle (118, 306) d 92, RV ST SI, `sys.battery`; `b` circle (233, 306) d 92, ST SI RV, `stopwatch.time`; `r` circle (348, 306) d 92, RV ST SI, `timer.left` then `stopwatch.time` | none |
| Bold | `bd` | `FIG_TYPE_FACE_BOLD`: 172 px, wght 760, ROND 100, the hour (top y 24) over the minutes (top y 250), in the face colour's bold tone | `m` inline at y 227, at most 150 px wide, ST RV SI, `sys.battery`; it sits 22 px right of the date ("MON 12" in `FIG_TYPE_TITLE_MEDIUM`), the pair centred | none |
| Companion | `co` | `FIG_TYPE_FACE_COMPANION`: 118 px, wght 520, ROND 50, top at y 84; date top at y 58 | `l` circle (76, 300) d 88, RV ST SI, `sys.battery`; `r` circle (390, 300) d 88, RV ST SI, `timer.left` then `stopwatch.time` | box (135, 214) 196 × 146, caption at y 362 |
| Card | `cd` | `FIG_TYPE_FACE_CARD`: 104 px, wght 520, ROND 0, on a 316 × 200 card at (75, 88), corner radius 60; date top at y 102, time top at y 136 | `c` chip at (233, 262), at most 200 px wide, ST RV SI, `sys.battery`; `l` circle (140, 362) d 84, ST SI RV, `stopwatch.time`; `r` circle (326, 362) d 84, RV ST SI, `timer.left` then `stopwatch.time` | none |

Type codes: RV is RANGED_VALUE, ST is SHORT_TEXT, SI is SMALL_IMAGE.

- Modular is the default face because it has the most room: three slots and a large one-line time.
- Companion is offered in the picker only when an installed app has a hero. Installing an app never changes the face.
- A product built on figOS may name its own default provider for a slot (`fig__face_product_default`, a weak function);
  it is tried before the OS's defaults.
- On a face without a hero, filled circles in one row are laid out by how many are filled: one sits in the middle, two
  sit either side of it, three use the full row. The editor and empty slots keep the full row's places.
- With no time set, the date's place says "Time not set" in `tertiary` and a tap on the face opens the time setting.
  The digits are drawn in the dim tone until the clock is known.

### The face colour
- One face colour tints the date chip, the ranged arcs, the icons and Bold's numerals. Everything else is near-white on
  black.
- Each face has its own: `lavender` (the default), `sky`, `amber`, `coral`, `mint` or `rose`, picked in the editor from the
  dots along the glass's lower edge (a swipe, the crown, a tap: as the palettes of a face an app draws, §9) and kept as
  `fc.<face>.col`. A face with none picked shows `fc.col`.
- Each is a fixed set of HCT tones of its hue (`face.c`, `PALS`): accent, bold, chip, text on the chip, track, disc, the
  ongoing chip's disc, ink and dim. The warm ones' track and discs are plain grey: their hue reads brown at those tones.
- The system's screens (the launcher, notifications, quick settings, Settings, the power menu, dialogs of the OS's own)
  take the scheme of the face's colour, as Wear OS 6 does (`fig__face_seed`): `PALS` names a shipped seed for each; a face
  an app draws gives the palette picked for it, or without palettes its app's seed. Apps keep their own seeds. The setting
  `seed` (a hex colour) overrides it.
- Error and attention colours come from the system seed's theme (`error`, `tertiary`).

## 3. How a slot draws its data (the renderers)

The face shows, in each slot, the first type in the slot's order that the provider also gives (Wear's rule). When they
share none, the slot is empty.

| Type | Circle slot | Inline or chip slot |
| --- | --- | --- |
| `FIG_COMP_SHORT_TEXT` | a filled disc; with an icon (30 px, accent) or an image (40 % of the disc), the icon over one line of text (28 to 20 px); with a title too, a 28 px icon, the text (30 to 24 px) and the title (20 to 18 px, dim); text alone 30 to 20 px | the icon or image, then one line of text and title |
| `FIG_COMP_RANGED_VALUE` | a 300° track (8 px) open at the bottom, the progress in the accent (`error` when `tint` is error), the text inside on one line (30 to 16 px), the icon (24 px) in the gap | as SHORT_TEXT |
| `FIG_COMP_SMALL_IMAGE` | the image full-bleed in the disc | the image |
| `FIG_COMP_LONG_TEXT` | its text, shortened, as SHORT_TEXT | the image and one line, ellipsized |
| `FIG_COMP_NO_DATA` | the disc with the icon or image dimmed at 50 % as a placeholder, and "--" | "--" |
| `FIG_COMP_EMPTY` | nothing; the row closes up | nothing |

- Text in circles is `FIG_TYPE_NUMERAL_SMALL` scaled to the sizes above. Inline text is `FIG_TYPE_TITLE_SMALL` from 28 px
  (Bold) or 24 px (Card's chip) down in 2 px steps.
- Fitting happens in this order: the provider shortens numbers (99+, 12.3k, 1h15); the renderer steps the size down to
  the slot's smallest; then it ellipsizes. A slot never shows two lines of value text and never draws outside its box.
- `tint`: `FIG_TINT_NORMAL`, `FIG_TINT_ERROR` (the `error` colour, as for a battery at 15 % or less and not charging),
  `FIG_TINT_QUIET` (the dim tone, for a zero that is not news), `FIG_TINT_ATTENTION` (`tertiary`, for a hero's caption).
- Card's chip is a 44 px tall pill in the chip tone, 14 px of padding before the content and 18 px after.
- A pressed circle slot shows the ink at 10 % over it.

## 4. Providers (`fig_comp_provider_t`)

**Anatomy**
- `id`: the app's id, a dot, a name (`"timer.left"`). Settings store it.
- `name`: what the provider list shows, with the app's name under it.
- `types`: `FIG_COMP_T(type) | …`, what it can give.
- `get(type, out)`: fill `out` for that type. `out` arrives zeroed with `icon` −1. Return false for NO_DATA. Set
  `out->type = FIG_COMP_EMPTY` to hide the slot. With `text` (and an icon) set too, a slot the user chose shows them
  ("0:00") and only a default slot hides, so a neighbour never moves into the place of what was picked.
- `on_tap`: a tap on the slot when the data carries no `on_tap`. NULL: the app's `on_open`, grown out of the slot.
- List the providers in `fig_app_t.complications`, NULL-terminated. The OS keeps at most 32 providers in all and logs a
  warning past that.

**Data rules** (`fig_comp_data_t`)
- `text` holds at most 7 visible characters. The provider shortens; `fig_comp_time(text, seconds)` writes m:ss under an
  hour and 1h15 from an hour.
- A countdown sets `count_to` (a `fig_now()` time) and a count-up sets `count_from`. With `text` empty the face writes the
  time and, for a ranged value, the value from the clock in whole seconds, with no provider call. Times here are never 0,
  because 0 means none.
- `valid_from` and `valid_until` bound the data. Outside them the face shows NO_DATA with the icon or image as the
  placeholder, never an old value. At `valid_until` the face asks the provider once more before it shows "--", so a
  provider that extends its validity needs no call of its own.
- `draw_image(f, a, cx, cy, d, ctx)` draws the image inside the circle of diameter `d`, with a copy of `image_ctx`
  (16 bytes).
- `on_tap(ctx)` with `tap_ctx` (32 bytes, copied) puts the tap in the data.
- `desc` (40 bytes) is the spoken and logged description ("Battery 82%").

**When the face asks**
- When the app calls `fig_comp_changed(id)` (NULL: every provider), on the next frame.
- When the minute changes.
- Every 5 s for the face that shows and, while the picker is open, its neighbours, so a provider that never reports a
  change (the battery level) stays current.

**Motion on a change** (only on the face that shows)
- A ranged value springs from its old value on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL`.
- A short text with an image whose text changed pops from 1.25 to 1 on `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`.

**Providers that ship**
- The OS: `sys.battery` (SHORT_TEXT, RANGED_VALUE; the bolt icon while charging; EMPTY on a board with no battery; a tap
  opens the battery screen); `sys.date` (SHORT_TEXT, the day of the month with its weekday as the title; a tap opens
  Date & time).
- The OS, for every app with icon artwork (`fig_app_t.icon_image`): `<app>.app`, a SMALL_IMAGE of its icon whose tap
  opens the app (up to 8 apps).
- Timer (`apps/timer`): `timer.left` (RANGED_VALUE with `count_to`, SHORT_TEXT; EMPTY with no timer set) and
  `stopwatch.time` (SHORT_TEXT; EMPTY at zero). Both set "0:00" with EMPTY, for a slot the user chose.
- Pomodoro (`apps/pomodoro`): `pomodoro.left` and `pomodoro.today` (RANGED_VALUE, SHORT_TEXT).
- Weather (`apps/weather`): `weather.now` (SHORT_TEXT, LONG_TEXT; `valid_until` set from the last fetch, so stale data
  shows "--").

## 5. The hero (`fig_face_hero_t`)

**Use it** when the app has a live picture that is its identity and the user may want it as their face. **Do not use
it** for numbers or status; those are complications.

**Anatomy**
- `draw(f, a, x, y, w, h)`: draw inside the box (135, 214) 196 × 146. The OS clips shapes and text to it and sets the
  app's theme while it draws.
- `caption(&tint)`: one line under the box at y 362, in `FIG_TYPE_TITLE_SMALL` from 24 to 20 px, at most 280 px wide, in
  the dim tone, `tertiary` (`FIG_TINT_ATTENTION`) or `error`. NULL or "": none.
- `animating()`: true while the hero needs frames. While it returns false the face draws the hero once and sends nothing
  more; call `fig_comp_changed("<app>.hero")` when its still look changes.
- `on_tap`: NULL opens the app.
- The user picks which app's hero Companion shows (setting `fc.co.hero`: an app id or `none`; unset: the first app with a
  hero).
- No app in `apps/` has a hero, so Companion does not appear in the picker of this repository's firmware.

## 6. Ongoing activities (`fig_ongoing_t`)

**Use it** while a task the user started is running and has a clear end or state (a countdown, a focus phase). **Do not
use it** for passive state or as a notification.

**Anatomy**
- `icon` or `draw_icon(f, a, cx, cy, size)`. With neither, the app's icon artwork, else a play icon.
- `progress` 0 to 1, or below 0 for indeterminate. It is kept in ½° steps, so a slow change does not send a frame every
  frame.
- `status`: a line such as "Focus %T", where `%T` stands for a live count from `count_to` or `count_from`. The OS copies
  it (47 bytes). The faces do not draw the status line.
- `on_tap`: NULL opens the app.
- `same_as`: the provider id that shows the same thing; NULL means any of the app's providers.
- `timeout_s`: the OS drops an activity not updated for this long (0: 600 s).

**Calls**
- `fig_ongoing_start(&APP, &o)` returns a handle, or −1 when four are already running.
- `fig_ongoing_update(h, progress, status)` (status NULL keeps it) and `fig_ongoing_end(h)`. A stale handle does nothing.

**How it shows**
- The chip sits at (233, 428): a 36 px disc in the face's chip-disc tone, the icon in it, and a 4 px ring of radius 23. The
  ring shows the progress in the accent over the track, or a turning arc when indeterminate.
- A face shows the most recent activity it does not already show. It is not repeated when a slot on that face shows
  its `same_as` provider (or any of the app's providers when `same_as` is NULL), or when the face's hero belongs to the
  same app.
- The chip scales in and out on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL`. Its turning ring sends a 64 × 64 px box a
  frame.
- While an app has an ongoing activity, its `on_frame` runs once a second with the screen off (`os.c`, `background_due`).

**Reference apps.** Timer starts one while a timer runs (an hourglass and its progress). Pomodoro starts one for each
phase (`same_as = "pomodoro.left"`, status "Focus %T" or "Break %T").

## 7. Choosing a face and filling slots

- **The picker.** A long press of 0.5 s on the face opens it. Faces shrink to 0.6, lift 44 px and sit side by side, 22 px
  apart; a swipe pages them on a spring of stiffness 400, damping 1. The current face has a ring in
  `surfaceContainerHigh`, the others in `surfaceContainerLow`. The face's name is drawn over the picker in
  `FIG_TYPE_TITLE_SMALL`. A tap sets the face in the middle. The EdgeButton says Edit. The picker also lists every app
  that has a `face_screen`, drawn small, or a `face_draw`.
- **Faces apps draw are pictures in the picker** (`face.c`, `pic_make`), all but the one that shows. As the picker rests, each
  without one is drawn once, one a frame, the nearest first: its app is loaded, drawn at 0.6 and unloaded again. The app's
  icon stands there until then. The drawing needs a frame's memory for that moment (651 KB, as a transition's picture);
  without it the face in the middle is drawn live and the others keep their icons. A picture is runs of one colour, 11 to 56 KB for the faces in `wasm-apps/`. It keeps the time
  and values of that moment. It is made again after a restart, an update of the app or an edit of the face, and it goes when
  an app finds no memory while the picker is away. Drawn live, each face passed stayed loaded (about 86 KB) for 30 s, so with
  many installed the last ones, and the one chosen, found no memory. `tools/host/scenarios/p12-picker.scn`.
- **The editor.** Edit shows the current face at 0.86, lifted 18 px, with each slot outlined in dashes in `primary` (the
  hero's in `tertiary`) and its colours as dots along the lower edge ("Tap a slot" at y 412 for
  an app's face without palettes). A tap on a slot pushes the provider list.
- **The provider list.** A list screen of the providers that share a type with the slot, the current one checked, and
  "Nothing" last.
- The picker and the editor zoom on `FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL`.
- The picker is also reached from the power menu's Change face and from Settings › Face. Both work when an app is the face.

**Settings** (keys at most 15 characters)
- `face`: `md`, `bd`, `co` or `cd`.
- `fc.<face>.<slot>`: a provider id, or `none` for Nothing (for example `fc.md.l = sys.battery`). Unset: the slot's
  defaults, the first one present.
- `fs<slot>.<app id>` (the id cut to 11): the same for a slot, 0 to 2, of a face an app draws. Removing the app clears them.
- `fp.<app id>` (the id cut to 12): the palette, 0 to 7, of such a face.
- An assigned provider whose app is gone leaves its slot empty. It does not fall back to another app.
- `fc.co.hero`: the hero's app id, or `none`.
- `fc.<face>.col`: the face's colour, by name; `fc.col`: that of a face with none picked.
- `face.app`: the app that is the face, or empty.

## 8. Motion

| What | Motion | What it sends |
| --- | --- | --- |
| Minute change | each changed digit rolls: the old one rises 32 % of the size and fades out, the new one rises in, on `FIG_SPRING_WEAR_SLOW_EFFECTS`, clipped to the time's line box | the time's box |
| Wake | the time scales from 0.94 to 1; the slots scale from 0.8 to 1 and fade in at 60, 105 and 150 ms; the hero scales from 0.9 at 40 ms; all on `FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL`. The time does not fade | full frames for the wake |
| A value changes | §4 | the slot's box |
| Ongoing chip | §6 | the chip's box |
| Hero | its own motion while `animating()` | its box |
| Picker, editor | §7 | full frames while they move |

At rest a face draws nothing new: the frame loop's probe finds the frame unchanged and skips it (design/os/performance.md).

## 9. The app as the face

**A face an app draws** (`fig_app_t.face_draw`, `bool draw(f, a)`; for an installed app, the export `face_draw()`)
- It is in the picker after the OS's four, and in Settings › Apps › the app › Use as face (`face.app`, as below). It fills
  the glass, from the time and the app's state only. It gets no touches.
- The root stays the OS's home: its pages, quick settings, the long press to the picker, the wake motion. The OS draws
  the unread dot (16, 233) and the ongoing chip (233, 428) over it.
- It can have up to three circle slots: `fig_face_slot(…)` in its drawing says where each stands this frame, its default
  provider and its colours. The OS draws the value (a ranged one as ticks with a dot at the value, an app shortcut as
  its glyph in the accent), opens it on a tap where it was last drawn, and shows Edit under the face in the picker. In
  the editor an empty slot still has its place. The always-on version has none. The OS remembers the slots of the four
  such faces drawn last; the choices are in the settings. `wasm-apps/regulator`; `tools/host/scenarios/p12-regulator.scn`.
- It can have up to eight palettes: `fig_face_palette(colours, n)`, called first in both its drawings, gives a colour that
  stands for each and returns the picked one's index. The editor shows them as dots along the glass's lower edge, in place
  of "Tap a slot": a swipe or the crown goes to the next, a tap takes the nearest dot. It's saved as the editor goes. A
  swipe right before the first, a tap at the top or the top button puts the editor away. Apps' own colours don't follow.
- It can have a ring that turns at every frame: `fig_app_t.face_moving` (an installed app's export `face_moving()`) draws it
  over `face_draw`'s picture, and `fig_face_ring(r, x, y, w, h)`, called in `face_draw` every time, says what it keeps to:
  outside the circle r, and the box. On a board that shows whole frames (the CMF Watch Pro 2) a frame in which the rest
  hashes the same clears and draws that alone (`gfx_ring_next`): in the emulator Regulator's takes 22 ms instead of 51, so it
  runs at some 28 frames a second (2026-12-23; not measured on a watch). An ongoing activity's chip stands across the
  ring's edge: while one shows, whole frames. `fig_text_arc` draws a short text (a numeral) as one picture turned, so
  no glyph is rasterised for its angle. The host's `--whole` runs test it.
- Its always-on version is `fig_app_t.face_aod` (the same signature; for an installed app, the export `face_aod()`):
  drawn once a minute while the screen is off and the panel lit (`board_ambient`, the CMF Watch Pro 2 with its AOD on),
  with the theme's colours at 60 % and full alpha, so black still covers what's under it. No seconds, few lit pixels.
  Without it the OS's time and date show there. `wasm-apps/dial` has one; `tools/host/scenarios/p12-aod.scn`.
- The OS's own face (the last one picked) shows in its place while the time isn't set and when it returns false. An installed face that traps is said once ("… stopped"), is the face no more, and the picker shows
  its icon until it's updated, chosen again or the device restarts.
- An installed face is loaded when it's chosen or first drawn and stays loaded while it's the face (about 86 KB of PSRAM). When
  there's no memory for it, idle apps, the picker's pictures and the text cache give theirs back and it's tried again at once,
  then every 30 s.
- `wasm-apps/analog` is the example; `tools/host/scenarios/p12-face.scn` is the test.

**The app's screen as the face** (`fig_app_t.face_screen`; built-in apps only)

- An app sets `fig_app_t.face_screen` to the screen it shows as the face.
- The user turns it on in Settings › Apps › the app › Use as face, or picks it in the picker. The app may ask with
  `fig_face_app_request(&APP, on_answer)`: the OS shows one AlertDialog ("Use <app name> as the face?") and remembers the
  answer (setting `fa.<app id>`), so a later request gets the stored answer without a dialog.
- Its screen becomes the root of the stack: home, the top button from an app and the launcher's back go there.
  `fig_face_app()` returns the app that is the face, or NULL.
- The app's face takes every touch, including a long press. The power menu's Change face and Settings › Face are the two
  ways back to the picker that the app cannot take. Put away without a choice, the app stays the face; a watch face
  picked or edited there replaces it.
- No app in `apps/` sets `face_screen`. Timer leaves it NULL on purpose, because its screens show a task and the face
  shows the time.

## 10. Not built
- No always-on mode of figOS's own: it draws one only where the board keeps the panel lit (`board_ambient`).
- No complication types beyond the six above (Wear's MONOCHROMATIC_IMAGE, PHOTO_IMAGE, GOAL_PROGRESS and WEIGHTED_ELEMENTS
  are not in the API).
- No timeline of future data from a provider.
- No face draws an ongoing activity's status text.
