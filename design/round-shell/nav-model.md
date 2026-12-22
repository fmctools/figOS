# Navigation: buttons, gestures and the launcher

This document is figOS's interaction contract. It says what each button and gesture does on every screen, which of
them the OS keeps and which an app may take, how one drag is read, and how the system surfaces (the watch face, the
launcher, quick settings, notifications, tiles) are reached and left. AGENTS.md ("Buttons and gestures"), the app
template and the gesture tour follow it. The code is `components/figos/sys/os.c` (buttons), `sys/nav.c` (the gesture
recogniser and the transitions), `sys/home.c` (the face's pager) and `sys/launcher.c`. The top bar's own rules are in
`top-bar-pattern.md`.

## 1. The principle

1. The OS guarantees access and escape. Quick settings on the system's screens, back from the left edge, the launcher,
   lock and the power menu always work, on every screen, `.raw` screens included.
2. Apps control interaction inside those limits. When a gesture belongs to the OS in one place and to the app in
   another, a written context rule below decides it. The order in which handlers happen to run never decides it.
3. Inside an app, vertical is the top bar's layer. Everything that opens from the top bar comes down as a blind, keeps
   its handle at every height, and goes back up the same way: a swipe up from the handle (or from anywhere once its
   list can't scroll further up), back (which folds it upward), a tap below it, or the top button.
4. Horizontal is the navigation stack. Pages pushed from a screen's content come in from the side and leave with a
   swipe right. The top bar never pushes a page. A blind's deeper levels (Settings, a value) are submenus that replace
   its rows in place, with "‹ Back" at the top. A swipe right inside a submenu goes up one level.
5. A setting that needs a whole screen is opened from the app's content. It is never opened from the top bar.

Do: put an app's choices and Settings in its one blind, and push pages only from rows and buttons in the content.
Don't: push a page from the top bar, add a back button, or read the left edge, the top edge or the buttons' system
roles in your own code.

## 2. Buttons

The Waveshare board has a top button and a bottom button. Times are measured from the press, except the double press,
which is measured from the first release.

| Input | What it does | Owner |
| --- | --- | --- |
| Top button, press | A running transition ends first, where it was going. Over the power menu, quick settings, a dialog or an open blind it puts that away and goes no further. Otherwise the screen's `.top_press`, else the app's `.on_top_press`. Not taken: on the face (and its notifications and tiles pages) it opens the launcher; on the launcher it shows the face; on an app's screen or a system setting it shows the face. | the app, then the OS |
| Top button, hold (360 ms) | The screen's `.top_hold`, else the app's `.on_hold`, with `FIG_HOLD_DOWN` and later `FIG_HOLD_UP`. Not taken, it does nothing. It never reaches an app on the face, the launcher, quick settings, the power menu or under an open blind. | the app |
| Bottom button, one press | The launcher, 250 ms after the release (the wait for a second press), from every screen. It is a shell switch. The stack becomes the face plus the launcher, so back from the launcher is the face and never the app that was left. Dialogs close on the way. If the launcher already shows, it stays. | the OS |
| Bottom button, two presses | Lock. A second press that goes down within 250 ms of the first's release turns the screen off at once. The launcher never shows. | the OS |
| Bottom button, hold (500 ms) | The power menu: Change face, Restart, Turn off, and Cancel as the EdgeButton. No launcher or lock follows it. On a board without power off (the CrowPanel) Turn off is Lock. | the OS |
| Any single press of either button, or a tap, while locked | Wakes the screen on the watch face. Dialogs and menus are put away and the stack goes down to its root, then the face's wake motion plays. If an app is the face, its screen shows. The press or tap does nothing else. | the OS |

"Home" means the launcher, where the apps are. The code names the two operations `show_launcher()` and `show_face()`
(`fig_nav_launcher()` and `fig_nav_home()` in the API).

Why 250 ms: Android's multi-press timeout is 300 ms (`ViewConfiguration`). A deliberate double press of a device
button comes back down in about 100 to 200 ms, and a shorter wait makes the launcher appear sooner. The holds are
Wear's: 500 ms for the system button, and 360 ms for the app's.

### 2.1 Boards whose one button is the knob

On the CrowPanel the knob is the only reachable button (design/os/crowpanel.md). Its press is home, as a Wear crown's
is. An app gets the knob's turn (`.rotary`) and its hold (`.on_hold`, 360 ms), never its press: `.top_press` and
`.on_top_press` are not called for an app's screen there. The system's screens still take the press (the launcher
opens the app in focus, the face's picker puts itself away). Held 0.8 s without an app taking the hold, the knob opens
the power menu. The BOOT button on the board's back acts as the bottom button.

### 2.2 The way out when an app is the face

An app made the watch face (`fig_app_t.face_screen`) is the root of the stack and takes every touch on it, its long
press included, so the face's long press can't open the picker there. Two ways back exist that no app can take:

- The power menu's **Change face** (hold the bottom button). It works on every screen, whatever the app does with touch.
- **Settings › Face**. Its row shows the current face, a face's name or the app's.

Both close any dialog, go home and open the face picker on the current entry. While the picker shows, the system face
stands in as the root. Put away without a choice (the top button, a swipe right, a tap off the face), the app is the
face again. A watch face picked there, or opened in Edit, replaces the app (the setting `face.app` is cleared). Another
app picked becomes the face. Settings › Apps › the app › Use as face also turns it off. A long press on the app face's
top band and a second hold length on the bottom button were both rejected: the top band's pull is the app's blind,
and two meanings for one button by duration can't be discovered. Scenario: `tools/host/scenarios/p3-face-escape.scn`.

## 3. Gestures

| Gesture | What it does | Owner |
| --- | --- | --- |
| Swipe down from the top edge (the top 56 px; 80 px for a finger already moving down at 1200 px/s or faster when first seen), within 55° of vertical | On the system's screens (the face, where a pull down from anywhere also works, its notifications and tiles, the launcher) it brings quick settings. Quick settings take touch and the top button while open; the bottom button stays the OS's. Closed, they restore the exact screen under them. Inside an app the pull is the app's (rule 3.1). | the OS's screens: the OS; apps: the app |
| On quick settings, a stroke up within 55° of vertical, from anywhere on them | Puts them away. | the OS |
| Swipe right from the left edge band (32 px in from the round edge; 56 px for a fast entry) | Back, on every screen with somewhere to go back to, also on screens whose content takes horizontal swipes. | the OS, always |
| Swipe left to right elsewhere | Back under `.swipe = FIG_SWIPE_BACK` (the default), except from where the screen's `.swipe_claim` says the drag is its own (a slider in a row, a dial). The screen's own under `FIG_SWIPE_CONTENT` (a pager, a map, a character you drag). On quick settings it does nothing. | the OS by default; the screen may take it |
| Swipe up | The screen's own `.drag` (lists scroll; the OS's slide-up sheet, `fig_sheet.h`). On the face and on a tile, the launcher. | the app |
| On the face, swipe right / left | The notifications list / the tiles, pages of the home with a page indicator. | the OS |

### 3.1 The pull down inside an app

A pull down within 55° of vertical inside an app is read in this order:

1. From a blind button of the top bar (anywhere on its target, which is the band grown inward to 96 px from the glass
   and at least 96 px along the rim), that button's blind follows the finger.
2. From anywhere else in the top band, when the bar has exactly one blind and the finger is not on a status, that
   blind follows the finger. With two or more blinds the OS does not guess.
3. Else, from the top band, quick settings come down only when the app sets `fig_app_t.quick_settings = true` and the
   screen has no blind. The OS refuses quick settings over a screen with a blind.
4. Else the drag is the screen's own.

The blind leads the finger 1.3× and opens past 30 % of its travel or on a fling of 600 px/s. On a `.raw` screen the OS
reads the pull first and the screen gets `raw(false)` with `fig_nav_raw_cancel()` true. A finger on a blind button is
that button's at the press (its pressed state). Lifted within the slop it is a tap. Past the slop in any other direction
it is read as any other drag. While a blind is open the top button's hold goes nowhere.

### 3.2 Inside an open blind

An open blind is a layer over the screen and takes every touch while it shows. A swipe up closes it (from its handle,
or from anywhere once its rows can't scroll further up). A swipe right is its back (up a level in a submenu, else it
folds). A tap below it closes it. The top button closes it before anything else. The bottom button's press closes it
with the dialogs on the way to the launcher.

## 4. The gesture recogniser

One recogniser reads every drag on every screen, `.raw` ones included (`sys/nav.c`). A `.raw` screen still sees every
sample while the gesture is pending, so a hold-to-talk screen keeps its timing, but it can't keep the OS from its
gestures. When the OS takes one, the `.raw` screen gets `raw(false)` with `fig_nav_raw_cancel()` true and no more
samples.

When the finger goes down, the OS records which zones it landed in (the top band, the left band, the rim band) and
sends the press to the screen, or to its bottom action or a top-bar slot. Past the 16 px slop it decides, in this order:

1. A start in the top zone moving down within 55° of vertical: the app's blind (rule 3.1), else quick settings where
   they may come.
2. On quick settings, a stroke up within 55° of vertical from anywhere on them: they go away.
3. A start in the left zone moving right within 45° of horizontal (35° in the top-left corner, where rule 1 wins): back.
4. Otherwise the axis locks once one component is 1.4 times the other. Between those cones the gesture stays pending
   until 32 px of travel, then the larger component wins. A finger that landed within 24 px of the round edge always
   waits for 32 px, because its first samples are skewed by the panel's edge. A horizontal lock to the right is back
   under `FIG_SWIPE_BACK` when there is somewhere to go back to and `.swipe_claim` doesn't keep it. Everything else is
   the screen's: its `.drag` gets `FIG_DRAG_BEGIN` with the axis.

Once owned, a gesture keeps one owner until the finger lifts. The axis never switches and the gesture is never handed
over as the finger curves. Reversing moves the progress back. Every callback of a gesture goes to the screen the finger
went down on. A lift without movement is a tap (or the bottom action's tap).

The OS's own gestures settle as follows:

- Sheets and risers follow the finger over 80 % of the screen's height. Back follows it over the width.
- On lift, the gesture commits past 50 %, or on a fling of 800 px/s or more toward its end after at least 24 px of
  travel. A fling of 800 px/s the other way cancels it even past 50 %. Velocity is a line through the last 100 ms of
  timestamped samples, clamped to 4000 px/s, and it is handed to the spring.
- A finger landing on a sheet or riser that is still settling catches it where it is. Within 5 % of its end, the
  motion ends at once and the touch is the screen's. A catch that doesn't move gives the sheet back to where it was
  going.
- A finger landing during a push or an open from an icon ends the motion at once, and the touch goes to the new screen.
  A finger landing during a back or the home motion is ignored for the whole gesture, but for its last 5 %: the motion
  ends there and the touch is the screen's.
- A finger landing on a gliding list or the launcher's grid stops it. Over 100 px/s its lift isn't a tap; a drag is one.
- A cancel (the screen locks; a dialog, a notification or the tour takes the finger; the stack changes under it through
  `show_face`, `show_launcher` or a jump) springs the gesture back to where it started and ignores the rest of the
  touch. A cancel never commits.

| Constant (`sys/nav.c`) | Value |
| --- | --- |
| `SLOP` | 16 px |
| `LOCK_RATIO` | 1.4 |
| `AMBIGUOUS` | 32 px |
| `TAN55` | 1.428 (tan 55°) |
| `TOP_BAND` / `TOP_FAST` | 56 px / 80 px |
| `LEFT_BAND` / `LEFT_FAST` | 32 px / 56 px |
| `RIM_BAND` | 24 px |
| `FAST_ENTRY` | 1200 px/s |
| `TRAVEL_MIN` | 24 px |
| `VFLING`, `HFLING` | 800 px/s |
| `VMAX` | 4000 px/s |

Touch is read once a frame, every 17 to 33 ms. A quick swipe from the bezel is therefore first seen 20 to 50 px in,
which is why the top band is 56 px and why a finger already moving fast is judged from where it was heading. The
simulator injects the exact start point, so a scenario can pass where a real finger fails: test edge swipes on the
board, or with `finger on` in a scenario.

Diagnostics: `trace on` (in a scenario, `bin/figos dev`, or `bin/figos dev --target board`) prints every touch sample
as `@T t event on x y owner=… top=… k=… p=…`. The owner is one of press, pending, os:sheet, os:back, os:rise,
screen:v, screen:h, raw. A `.raw` screen's `.edge_action` is drawn but not tapped, because `.raw` screens read their
own taps.

## 5. The bottom of the screen

A button at the bottom edge is always an EdgeButton, the bowl concentric with the glass. It keeps one geometry under
every transform (a push's scale, a sheet's slide, a page's offset, a dialog's shrink) and in every state, and it is
hit-tested from the same outline grown 12 px. Use the screen's `.edge_action` and `.edge_tap` (the OS draws, presses and
hit-tests it, Small, `FIG_EDGE_ACTION_H` 112 px), or a list's `fig_list_footer`. A pill as wide as a button in the last
50 px of a screen at rest is logged as an error at run time, so `figos check` fails on it. A list's ordinary last row
needn't be an EdgeButton. Its action is the footer. The content rules are in AGENTS.md ("Buttons and gestures").

## 6. The map

```
                          Quick settings
                (swipe down from the top edge; on the face, from anywhere)
                                ▲
  Notifications  ◀──────   WATCH FACE   ──────▶  Tiles (one per app with a tile)
  (swipe right)            (home, root)          (swipe left, again for the next)
                                │ swipe up
                                ▼
                       Apps (the launcher grid)
                                │ tap an icon
                                ▼
                   App ──▶ its pushed pages; its own swipe up (the slide-up sheet)
   Everywhere: left edge = back · bottom ×1 = launcher · bottom ×2 = lock · bottom hold = power menu ·
   top = the app's (on the system's surfaces: face ⇄ launcher)
```

| Surface | Reach it | Leave it | Motion |
| --- | --- | --- | --- |
| Watch face (root) | top press on the launcher, in an app that doesn't take it, on a system setting; back from the launcher | (none) | home: the screen above shrinks and fades, the face zooms in from 1.08 |
| Launcher (grid or list) | swipe up on the face or a tile; bottom ×1 from anywhere; top press on the face, notifications or tiles | swipe right (to the face); a pull down from inside the grid at its top; top press | rises from the bottom over the face |
| App | tap an icon, a tile, a complication or a notification | swipe right (from an icon it shrinks back into it); bottom ×1; top press if the app doesn't take it | from something on screen: grows out of it; from a row or a card: Wear OS 6 push |
| App's slide-up sheet (`fig_sheet.h`) | the app's swipe up | a pull down at its top; swipe right; bottom ×1 | rises like the launcher |
| Quick settings | swipe down from the top edge on the system's screens (in an app only by rule 3.1) | a stroke up from anywhere on them; swipe right from the left edge; top press; bottom ×1 | comes down from the top |
| Notifications | swipe right on the face | swipe left; top press (the launcher); bottom ×1; by itself after Clear all | a page left of the face |
| Tiles | swipe left on the face | swipe right; bottom ×1 | pages right of the face |
| Power menu | bottom hold | Cancel; swipe right; bottom ×1; top press | a dialog growing from the centre; the screen under dims |
| Screen off | bottom ×2, or the screen-off timer | any single press or tap: the watch face | fades to black |

The notifications list keeps the last 20, as Wear cards. A swipe right on a card dismisses it. "Clear all" is the list's
footer EdgeButton. Empty, it shows a bell and "No notifications". A notification arriving while the list shows keeps
the card you are looking at in place.

## 7. The launcher

The launcher is the Wear OS 6 app grid, with a list view as the alternative. Entries are every registered app in
registration order, then Settings.

### 7.1 Grid (the default)

1. Icons are circles with no names and no title. Each is the app's icon artwork (`icons/README.md`), drawn at its exact
   fractional size and position every frame.
2. Three icons a row, in aligned columns. The last row's remainder is centred (ten entries make 3 + 3 + 3 + 1).
3. At the centre an icon is 118 px on a 130 px column pitch, and rows are 128 px apart along the curve. These were
   measured on a Wear OS 6 grid at 456 px and scaled by 466/456.
4. The grid lies on a sphere with the screen's radius, 233 px. A row at distance d along the sphere from the centre
   sits at θ = d / 233, at y = 233 + 233 · sin θ. Its icons' size and column spacing are multiplied by cos θ. Rows past
   θ ≈ 89° are hidden.
5. Rows dim toward the rims by a multiply toward black, never by alpha. The brightness is clamp(0.58 + 0.42 · (cos θ −
   0.45) / 0.41, 0, 1): full at cos θ ≥ 0.86 and 58 % at the rim row, where cos θ is 0.45.
6. Scrolling drags 1:1 along the curve, flings with Android's spline, and overscrolls with a rubber band of at most
   120 px that springs back on {300, 0.82} (stiffness, damping). The grid opens with the first row one step above the
   centre, so a full row of three sits on the centre line. At the end the last row sits at the centre with the "List
   view" EdgeButton under it.
7. "List view" is a Medium EdgeButton (`FIG_EDGE_M`, 140 px) with its label above a three-bar icon, revealed by the
   space under the last row. It switches to the list. The choice is kept in the setting `launcher` (`grid` or `list`).
8. A running app's icon gets a progress ring (`fig_app_t.progress`), and a count badge comes from `fig_app_t.badge`.
9. A press draws the 10 % state layer on the circle. A tap grows the app out of its icon from its current radius
   (`fig_nav_open_from`), and the swipe back shrinks it into the icon.

### 7.2 List

Each row is an icon and the app's name, with no container, sorted A to Z. A "Grid view" EdgeButton sits at the end and
switches back.

### 7.3 The knob

On a board with a knob, the launcher moves a focus ring from app to app with each detent, shows the app's name under
it, and opens it on the knob's press. On the face the knob pages as a bezel does: clockwise to the tiles, anticlockwise
to the notifications.

## 8. Knowing where you are

1. Each surface enters from the side its gesture comes from. The launcher rises from the bottom, quick settings come
   down, notifications sit left, tiles sit right, and app pages push from the right. The finger always goes back the
   same way. An app that grew out of an icon shrinks back toward it.
2. Home is a different motion from back. The screen shrinks and fades, and the face zooms in from 1.08. It is a zoom
   and never a sideways move.
3. Predictive back shows the screen underneath while the finger drags, so the user sees where back goes before letting
   go.
4. A page indicator shows at 6 o'clock while the user pages between notifications, the face and the tiles, and for
   0.6 s after. It never shows on a jump. The face's bottom arc fades out while it shows.
5. The face shows a tertiary dot at 9 o'clock while notifications are unread (they are to its left).
6. A press always does something visible. Going home while already on the face nudges the face from 0.94 to 1.
7. TimeText shows on the system's screens. In apps it shows only in time-related apps (`top-bar-pattern.md`).
8. The gesture tour runs on first start and from Settings › Gestures. It draws only on the rim: each step is one line
   of curved text in a `primary` capsule at 12 o'clock, in the top bar's band, with a ghost finger for a gesture or a
   pulsing arc on the rim beside the button. The tour moves on only after the user does it, and ends on the face. Skip
   is a tonal EdgeButton, shown only on the face and the launcher. The knob board has its own shorter tour
   (`sys/tour.c`).
9. No permanent edge hints or peeking slivers are drawn. Wear and One UI don't draw them, and they would cost pixels on
   every frame.

## 9. Motion

Springs are written {stiffness, damping}, the order of `fig_spring_spec_t`.

| Transition | Spec |
| --- | --- |
| Push (pushed pages; an app from a notification, a tile or quick settings) | The new screen comes in from +W/2 on {300, 0.8}, scales 0.8 → 1 on {500, 1}, alpha on {1500, 1}. The old one scales to 0.85 on {150, 1}, moves to −W/2 on {200, 0.8}, fades to 0.6 on {1400, 1}. |
| Back | Linear in progress. The top screen moves right and shrinks to 0.8. The one under comes from −W/2 at 0.8 and 50 % alpha. From code: a 300 ms tween. From the finger: it follows, and on release settles on {1500, 1}. |
| Open from an icon | `fig_nav_open_from`, then a push. Progress on {400, 1}. Scale from the icon's radius to 1, centre from the icon to the screen's centre, clipped to the circle. The app is invisible while small: alpha 0 → 1 over progress 0.15 to 0.45. The screen under grows to 1.06 and dims to 10 % by a multiply. |
| Back into the icon | Following the finger, the app's centre moves back toward the icon and it shrinks toward the icon's radius. Released, it settles on {1500, 1}. From code, the open plays reversed on {260, 1}. |
| Home | {260, 1}. The top screen scales by 1 − 0.3p and fades out by p = 0.4. The face, drawn under it, comes up from p = 0.3 and settles from 1.08 to 1. Nothing is blended and no frame is fully black. |
| Sheet (quick settings) | In on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` {350, 0.75}, out on `FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL` {500, 1}. The screen under dims by half. |
| Rise (launcher, an app's slide-up sheet) | In on {350, 0.75}, out on {500, 1}. The screen under shrinks to 0.92 and dims by 60 %. |
| Face pager | Follows the finger with rubber-banding past the ends. Release on {400, 1}. A fling over 600 px/s goes one page. |
| Lists | Android's spline fling, overscroll stretch, the TransformingLazyColumn's per-item scale and alpha. |

Full-screen motion costs a whole frame on every frame, about 30 fps on the board (design/os/performance.md). No
transition uses blur or a full-screen alpha blend. Two screens are drawn opaque, one dimmed by a multiply.

## 10. For an app

- Leave the buttons' system roles, the top edge on the system's screens and the left edge to the OS. Take the top
  button with `.top_press` / `.on_top_press` and `.top_hold` / `.on_hold`, returning true only when you used it.
- Use `FIG_SWIPE_CONTENT` only when the screen's content moves sideways (a pager, a map). The left edge band is still
  back there.
- Give a horizontal control on a `FIG_SWIPE_BACK` screen a `.swipe_claim` for its own area.
- Put every bottom button in `.edge_action` or `fig_list_footer`.
- Don't try to keep the user in the app. There is no talking or acting "from anywhere": the top button is the app's only
  while one of its screens is on top and nothing covers it.

## 11. Reference apps and scenarios

- `apps/pomodoro`: the top bar's one blind button with TimeText, the top button and its hold.
- `apps/tiles` (2048): `FIG_SWIPE_CONTENT` with vertical drags, an AlertDialog on the top button.
- `apps/notes`: a pull down that opens a tool blind; the top button that opens it and closes it.
- `apps/timer`: three pages of one screen, a tile that opens the app with `fig_nav_open_from`.
- Scenarios: `tools/host/scenarios/p2-buttons.scn` (hold lengths of 450 and 550 ms, presses 200 and 300 ms apart,
  waking), `p2-gestures.scn`, `p2-home.scn`, `p2-launcher.scn`, `p2-tour.scn`, `p3-face-escape.scn`.

## Sources

- Wear OS design: [Apps](https://developer.android.com/design/ui/wear/guides/surfaces/apps) ("avoid hierarchies deeper
  than two levels"), [Navigation](https://developer.android.com/design/ui/wear/guides/m2-5/behaviors-and-patterns/navigation)
  (swipe to close, a left-edge threshold), [Physical buttons](https://developer.android.com/design/ui/wear/guides/m2-5/behaviors-and-patterns/physical-buttons)
  (press and hold is 500 ms or longer).
- Wear OS development: [UI overview](https://developer.android.com/training/wearables/ui) (the launcher's grid and
  list), [Physical buttons](https://developer.android.com/training/wearables/user-input/physical-buttons).
- androidx Wear Compose Material3 (motion, the TransformingLazyColumn, EdgeButton, indicators): `wear-m3-spec.md`.
