# The top bar pattern

Every app follows this one pattern. No app has an exception.

## The two axes
- **Vertical is the top bar's layer.** Everything that opens from the top bar comes down as a blind, and goes back up
  the same way: swipe up, back, a tap below it, or the top button. Nothing that opens from the top bar ever leaves
  sideways.
- **Horizontal is the navigation stack.** Pages pushed from the screen's content (a row, a button in the content) come
  in from the side and leave by swiping right. The top bar never pushes a page.

## What a top bar slot can be (only two kinds, plus the clock)
1. **Blind button.** A capsule with a label (and an avatar or icon if the app has one) and no chevron, because the capsule itself shows it can be pressed. Tap it
   or pull down: its blind comes down out of it, one continuous shape. An app has **one** blind button, and its blind
   holds everything: the choices (places, Macs, modes, levels) and, last and set apart, Settings. **No "⋯" button**. The button's label is the current choice ("Level 3",
   "San Francisco", "MacBook Pro"), or the app's state when there is nothing to choose ("No Mac", "figOS").
2. **Status.** Plain curved text in onSurfaceVariant, no capsule, no icon, no chevron: it can't be mistaken for a
   button and does nothing when tapped. Use it only for a state the user needs at a glance ("No Mac", "Offline"). An
   app that needs an icon there is asking for a button: make it a blind button.
3. **The clock** (TimeText), **only in time-related apps**: Timer/Stopwatch and Pomodoro. Every other app screen shows no clock (`.time` is false
   unless the app opts in). The system's screens keep it, and an app's screen that is the clock face gets it from the OS.
At most three slots (one blind button, a status, the clock). An app with nothing to say at the top shows nothing there (a time app: only the clock).

## Blinds
- **Every blind has its handle**, at every height, including a blind that fills the screen. The handle is how you
  know it goes back up. A full-height blind still shows the handle at its bottom edge (the bottom strip, above the
  glass), and its list stops above it.
- **Height:** as tall as its content; when the content needs more than fits, it goes all the way down (the handle
  stays). An app may ask for full height or a cap; the handle stays in every case.
- **Closing:** swipe up from the handle, or from anywhere in the blind when its list is at its top; back; a tap below
  the blind; the top button. Never sideways.
- **Inside a blind:** rows act in place (choices, switches) or open a second level that comes down within the same
  blind (a submenu replaces the rows, with a "‹ Back" row at the top); it never pushes a page sideways. A setting that
  needs a whole screen is opened from the app's content, not from the top bar.
- A blind with one row is an error (`figos check`): make that slot a different thing.

## A tool blind (API 1.14)
- A capsule's blind may hold **a single tool instead of rows**: Notes' "Quick note", whose blind is the recording (the
  talk bar's ×, the level and ✓, the time). It is still a blind: it comes down out of its capsule, keeps its handle at
  its bottom edge and goes back up the same ways (a swipe up, a tap below it, back, the top button). Never sideways.
- Its label is the action ("Quick note"), its icon the tool's (the mic). The app declares it (`fig_menu_t.tool`, a
  `fig_blind_tool_t`: its height, what it draws, its taps, and `.closed`, called once whichever way it goes up). What
  closing means is the app's: Notes saves the recording on every way up, and its × deletes it (with Undo).
- With a tool blind the app's settings are not in the top bar: they are the last row of its main list, set apart,
  pushed from the content (the horizontal axis), as Notes does.
- `figos check` accepts a declared tool blind with no rows (a one-row blind of rows is still an error), and still
  requires its handle.

## How the reference apps follow it
- **Notes:** the one button is "Quick note", a tool blind (above). Settings is the last row of its list.
- **No "⋯" anywhere.** Each app's settings are the last row of its one blind.
- **Full blinds** (Pomodoro, Level) show the handle at their bottom edge.
- **Controller:** one blind button: "MacBook Pro" (the Macs, the deck, Settings) or "No Mac" (Pair a Mac,
  Settings).

## Enforcement
- The capsule is the only button style at the top, and it always opens its blind; status is plain text. The toolkit has no top-bar "action" kind any more (an old app's action slot is drawn as a blind button whose blind
  is built from its action, and logs a warning).
- `figos check` fails: a top-bar status slot drawn with a capsule or an icon; a top-bar slot that
  pushes a page; a blind without a handle; a one-row blind (a declared tool blind is not one: above).
