# Components

This page has one block for each public component of figOS. Each block says what the component is for, when to use
something else, its parts with the tokens they use, how it draws each state, the call, and where to see it running.
[AGENTS.md](../AGENTS.md) is the full API reference, and [patterns.md](patterns.md) has the rules for putting components
together into an app.

Every number here was read from the header or the code in `components/figos/` (the headers in `include/`, the code in
`ui/` and `sys/`). When this page and the code disagree, the code is right and this page has a bug. Sizes are px in the
466 × 466 reference space (2 px a dp). Type sizes are the 466 panel's.

Two things hold for every component:

- **Nothing has a disabled state.** No toolkit call takes a disabled flag. `FIG_STATE_DISABLED` (0.38) is used in one
  place in the OS, the text view's Undo and Delete. To show that something can't be used now, draw its content at
  `a * FIG_STATE_DISABLED` yourself and ignore its taps. Better still, leave it out until it can be used. Notes shows its
  edit tools only with a cursor or a selection.
- **Pressed is a state layer.** A pressed container gets its content colour over it at `FIG_STATE_PRESSED` (0.10).
  Components that take a `pressed` argument draw it. Your own containers draw it with
  `fig_rrect(f, x, y, w, h, r, on, a * FIG_STATE_PRESSED)`.

Sample UI (`apps/playground`) shows every component live. `console playground PAGE` in a scenario, or
`bin/figos dev console playground PAGE`, opens a page at once. The pages are named in each block below.

## Contents

- Buttons: [Button (list row)](#button-a-list-row), [EdgeButton](#edgebutton), [Stacked EdgeButton](#stacked-edgebutton),
  [CompactButton](#compactbutton)
- Lists: [List](#list), [ListHeader and ListSubHeader](#listheader-and-listsubheader), [List footer](#list-footer)
- Layers: [Top bar](#top-bar), [Blind](#blind), [Tool blind](#tool-blind), [Slide-up sheet](#slide-up-sheet),
  [AlertDialog](#alertdialog), [AlertDialog with its own buttons](#alertdialog-with-its-own-buttons),
  [ConfirmationDialog](#confirmationdialog), [Notification](#notification), [Talk bar](#talk-bar),
  [Link status](#link-status)
- Sliders: [Pill slider](#pill-slider), [Rim slider](#rim-slider), [Split card](#split-card)
- Circular controls: [Carousel](#carousel), [Dot dial](#dot-dial), [Twin wheels](#twin-wheels),
  [Mode dial](#mode-dial), [Thermostat](#thermostat), [Completing ring](#completing-ring),
  [Slice chart](#slice-chart), [Cross pad](#cross-pad)
- Text: [Text and text layers](#text-and-text-layers), [Curved text](#curved-text), [TimeText](#timetext),
  [Text view](#text-view)
- Small parts: [Indicators](#indicators), [Loading indicator](#loading-indicator), [Switch](#switch),
  [Segmented slider (earlier style)](#segmented-slider-earlier-style), [Stepper (earlier style)](#stepper-earlier-style),
  [Divider and scrim](#divider-and-scrim)
- The face and the launcher: [Tile](#tile), [Complications](#complications), [Ongoing activity](#ongoing-activity),
  [App icon](#app-icon)

---

## Buttons

### Button (a list row)

**For.** A row in a list or a blind: an action, a choice, a switch or a check. It is Wear's Button: a stadium with an
icon or avatar, a label and a secondary label.

**Not for.** A button at the bottom of the screen. That is always the [EdgeButton](#edgebutton). A wide
`fig_button_draw` whose bottom reaches y 416 fails `figos check`. Don't use it for a fact that can't be tapped either.
Use `FIG_BTN_PLAIN`, which draws no container (a blind's `FIG_MENU_INFO` row).

**Anatomy.**
- The box is `FIG_ROW_W` (414) wide in a list, with corner radius `FIG_RADIUS_L` (52) as the list item's `r0`.
- Its height is `fig_button_height(&b, FIG_ROW_W)`: the text's height plus 12 px above and below (16 with a switch), and
  104 at least.
- The sides are 28 px. An icon is 52 px with 12 px after it. An avatar (`.draw_avatar`) is 72 px.
- The label is `FIG_TYPE_LABEL_MEDIUM`, up to 3 lines. The secondary label (`.sub`) is `FIG_TYPE_LABEL_SMALL`, up to 2
  lines, 2 px under the label.
- Trailing: `FIG_TRAIL_CHECK` (a 40 px check), `FIG_TRAIL_SWITCH_OFF/ON` (the [switch](#switch)),
  `FIG_TRAIL_RADIO_OFF/ON` (a ring of radius 13 and stroke 3.5, with a 7 px dot when on), `FIG_TRAIL_EXPAND` (a 40 px ▾;
  blinds draw no chevrons).
- Colours by `.kind`:

| Kind | Container | Content |
| --- | --- | --- |
| `FIG_BTN_CONTAINER` | `surfaceContainer` | `onSurface`; the secondary label `onSurfaceVariant` |
| `FIG_BTN_TONAL` | `primaryContainer` | `onPrimaryContainer`; the secondary label the same at 80 % |
| `FIG_BTN_FILLED` | `primary` | `onPrimary`; the secondary label the same at 80 % |
| `FIG_BTN_PLAIN` | none | as `CONTAINER` |

- `.sub_role` recolours the secondary label: 1 is `tertiary` (needs you), 2 is `error`.

**States.**
- Rest: as above.
- Pressed: the content colour over the container at `FIG_STATE_PRESSED`. `FIG_BTN_PLAIN` draws no pressed layer.
- Selected (a radio row): `FIG_BTN_TONAL` with `FIG_TRAIL_RADIO_ON`. The rest of the rows are `FIG_BTN_CONTAINER` with
  `FIG_TRAIL_RADIO_OFF`.
- Disabled: none in code.

**Rule.** The whole row is one target. `fig_list_hit` returns the row, and there is no hit test for the trailing control
alone. Two controls in one row are not allowed.

```c
static fig_button_t b;
b = (fig_button_t){ .icon = FIG_ICON_WIFI, .label = "Wi-Fi", .sub = "Home", .kind = FIG_BTN_CONTAINER,
                    .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
L->h[i] = (int16_t)fig_button_height(&b, FIG_ROW_W); L->w[i] = FIG_ROW_W; L->r0[i] = FIG_RADIUS_L;
// in the list's item callback:
fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
```

**Reference.** Sample UI, `console playground rows` (radio, switch, check, action) and `console playground sections`
(secondary labels in `tertiary` and `error`). The template's home list.

### EdgeButton

**For.** The one action at the bottom of a screen: Start, Done, Pair, Retry. Its bowl is concentric with the glass.

**Not for.** More than one action. A screen has at most one EdgeButton. Don't use it for an app's settings or choices
either. Those go in the top bar's blind.

**Anatomy.**
- Small is 112 px tall (`FIG_EDGE_ACTION_H`), the size the OS draws for `.edge_action` and for a list's footer. Medium
  is 140 (`FIG_EDGE_M`). The bowl stops 6 px from the glass.
- Filled: `primary` with `onPrimary`. Tonal (`tonal = true`): `surfaceContainer` with `onSurface`.
- Content, by Wear's rules (`fig_edge_layout`): an icon alone at `FIG_ICON_SIZE_XL` (64), or a label alone in
  `FIG_TYPE_LABEL_MEDIUM` on one line, or the icon at `FIG_ICON_SIZE_L` (48), `FIG_SPACE_S` and the label, only when the
  three fit the content window. The window is 189 px for Small and 204 for Medium, about 11 characters.
- When the pair doesn't fit, the OS drops the icon. A label that doesn't fit alone is cut with an ellipsis and logged as
  an error, so `figos check` fails. The lint fails a label literal over 11 characters.
- The touch target is the same outline grown 12 px (`fig_edge_button_hit`).

**States.**
- Rest: as above.
- Pressed: the content colour over the bowl at `FIG_STATE_PRESSED`.
- Revealed (a list's footer growing in): the content fades in while the height goes from 50 to 100 px.
- Hidden: `.edge_action` returns NULL, and the screen has no EdgeButton. There is no disabled look. Return NULL instead.
- The bowl keeps its shape under every transform: a push, a sheet, a page, a dialog.

**Rule.** Pick one form (icon, label, or both) and keep it in every state. A Start/Pause/Resume button uses labels
alone, because "Resume" and its icon don't fit together.

```c
static const char *edge(int *icon, bool *tonal) { *icon = -1; *tonal = false; return running ? "Pause" : "Start"; }
static void edge_tap(void) { start_pause(); }          // the OS has made the click
static const fig_screen_t MAIN = { …, .edge_action = edge, .edge_tap = edge_tap };
```

By hand, only for what `.edge_action` and a list footer can't do:
`fig_edge_button(f, a, FIG_EDGE_ACTION_H, icon, "Label", tonal, pressed)` with `fig_edge_button_hit(FIG_EDGE_ACTION_H, x, y)`.

**Reference.** `apps/pomodoro` (Start/Pause), the template's session screen (Pause/Resume), `apps/controller` (Pair,
Allow, Retry from Link's status). Sample UI, `console playground edge`.

### Stacked EdgeButton

**For.** An EdgeButton with its label above its icon, the launcher's "List view" and "Grid view".

**Not for.** An ordinary bottom action. Use the [EdgeButton](#edgebutton).

**Anatomy.** Medium, `FIG_EDGE_M` (140). The label is `FIG_TYPE_TITLE_MEDIUM` 26 px below the bowl's top, and the icon
is 40 px under it. Colours as the EdgeButton. The content fades in while the height goes from 60 to 120 px.

**States.** Rest, pressed (`FIG_STATE_PRESSED`). No disabled state.

```c
fig_edge_button_stacked(f, a, FIG_EDGE_M, FIG_ICON_LIST, "List view", false, pressed);
// a list's footer in this form: fig_list_footer_stacked(L, icon, "Label", tonal)
```

**Reference.** The launcher (`sys/launcher.c`). Sample UI, `console playground stacked`.

### CompactButton

**For.** A small secondary action inside content, such as two choices side by side on a card.

**Not for.** The screen's main action (the [EdgeButton](#edgebutton)) or a row in a list (a [Button](#button-a-list-row)).

**Anatomy.** 64 px tall (32 dp), a stadium (`FIG_RADIUS_FULL(64)`). 24 px of side padding, an optional 40 px icon with
8 px after it, and the label in `FIG_TYPE_LABEL_SMALL`. Tonal: `surfaceContainerHigh`. Outlined: a 2 px `outline` ring
round `surfaceContainer`, and the icon in `primary`. The label is `onSurface`. The touch target is the box grown to
96 px tall about its middle. The call returns its width, so you can lay out two in a row.

**States.** Rest, pressed (`onSurface` at `FIG_STATE_PRESSED`). No disabled state.

```c
float w = fig_compact_button(f, a, x, y, FIG_ICON_ADD, "Add", true /* outlined */, pressed);
```

**Reference.** Sample UI, `console playground small`. No shipped app uses it.

---

## Lists

### List

**For.** Every vertical list: a menu of actions, a list of records, a settings page. It is Wear's TransformingLazyColumn
in chord mode. Items shrink to 0.6 and fade to 0.5 toward the top and bottom, and their inner corner stays inside a
circle 207 px round the centre.

**Not for.** A few large items picked by picture (the [carousel](#carousel)), or text to read (the [text view](#text-view)).

**Anatomy.**
- `fig_list_alloc()` returns a list in PSRAM. It holds at most `FIG_LIST_MAX` (64) items.
- You set `L->n`, and for each item its natural height `L->h[i]`, width `L->w[i]` (`FIG_ROW_W` for a row) and corner
  radius `L->r0[i]` (`FIG_RADIUS_L` for a row, 0 for no shape), and `L->draw`.
- `fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false)` lays it out. The pads are 62 (the first item starts
  below TimeText) and 48.
- Item 0 is usually the [ListHeader](#listheader-and-listsubheader).
- The curved scroll indicator shows while the list moves and for 2 s after.
- `L->clip_top`, `L->clip_bottom` and `L->view_bottom` cut the rows for a layer that moves (a sheet, a blind).

**States.**
- Rest and scrolling (drag, Android's fling, overscroll).
- Pressed: `L->pressed` is the item a finger is on. Your item callback gets `pressed` and draws the layer. To keep a
  header from lighting up, set `L->pressed = -1` in `.press` when the pressed item isn't a target (the template's
  `home_press`).
- Knob and LEDs: the list takes the knob and lights the LEDs with no app code.
- ScrollAway: `fig_list_step` reports the first item's offset, and TimeText scrolls away with the list.

**Rules.**
- Call `fig_list_reset` again when the number of rows or a row's height changes.
- Rebuild rows only when what they show changes. Keep a version counter (`apps/controller`'s `deck_version`, Notes'
  `N.ver`).
- Draw and hit-test from the same numbers.

```c
static fig_list_t *L;
static void item(fig_list_t *l, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "Places", w / 2, 32); return; }
    fig_button_draw(f, a, &rows[i - 1], 0, 0, w, h, r, 1, pressed);
}
static void enter(void)
{
    if (!L) L = fig_list_alloc();
    if (!L) return;
    L->n = n + 1; L->draw = item;
    L->h[0] = FIG_LIST_HEADER_H; L->w[0] = FIG_LIST_HEADER_W; L->r0[0] = 0;
    for (int i = 1; i < L->n; i++) { L->h[i] = (int16_t)fig_button_height(&rows[i - 1], FIG_ROW_W); L->w[i] = FIG_ROW_W; L->r0[i] = FIG_RADIUS_L; }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
// forward: .step fig_list_step, .draw fig_list_draw, .press fig_list_press, .drag fig_list_drag(L, p, ax, dy),
// .tap: int i = fig_list_hit(L, x, y); if (i >= 1) { fig_sfx(FIG_SFX_CLICK); … }
```

**Reference.** The template's home screen, `apps/notes` (the notes, a Link card, the empty row, Settings set apart),
`apps/controller` (the deck). Sample UI, `console playground rows` and `console playground sections`.

### ListHeader and ListSubHeader

**For.** The list's title as its first item, and a section's name inside a list.

**Not for.** A screen's title outside a list. There, centre a line in `FIG_TYPE_TITLE_MEDIUM` yourself (`fig_text_c` or
`fig_circ_text`).

**Anatomy.** The ListHeader is `FIG_TYPE_TITLE_MEDIUM`, centred, in `onBackground`. Its item is `FIG_LIST_HEADER_W`
(320) × `FIG_LIST_HEADER_H` (92) with `r0` 0, and the text's top at 32. The ListSubHeader is `FIG_TYPE_TITLE_SMALL`, left
aligned, in `onSurface`. Sample UI's sub-header items are 64 px tall and `FIG_ROW_W` wide, with the text at x 28.

**States.** Rest only. Neither is a target. Keep `L->pressed` at −1 on them.

```c
fig_list_header(f, a, "Sections", w / 2, 32);
fig_list_subheader(f, a, "Today", 28, 20);
```

**Reference.** Sample UI, `console playground sections`.

### List footer

**For.** The list's one action, at its end: "Clear", "Clear all", "Add". The list reveals it as an EdgeButton (Small,
112 px) as it reaches its end.

**Not for.** An app's settings. Don't draw the list's action as its last row either. The footer is the list's action.
A last row that opens a page, such as Notes' Settings, stays an ordinary row.

**Anatomy.** As the [EdgeButton](#edgebutton). The list adds room for it under the last item (8 + 112 + 36 px). Its
height follows the list's end while it moves and eases in after.

**States.** Hidden until the end comes into view, revealed, pressed (`L->pressed == FIG_LIST_FOOTER`). No disabled state:
`fig_list_footer_off(L)` removes it.

```c
fig_list_footer(L, FIG_ICON_ADD, "Add", false);        // before fig_list_reset
// in .tap:
if (fig_list_hit(L, x, y) == FIG_LIST_FOOTER) { fig_sfx(FIG_SFX_CLICK); add(); }
```

**Reference.** The template's "Clear", the notifications list's "Clear all", Sample UI `console playground sections`.

---

## Layers

### Top bar

**For.** The things an app shows on the top arc of its screen: its one blind button, a status, and the clock in
time-related apps. It takes no rows from the content. design/round-shell/top-bar-pattern.md is the binding pattern.

**Not for.** Navigation. The top bar never pushes a page. Don't use it for an action button. There is no action slot.

**Anatomy.**
- A band 44 px thick whose outer edge is 4 px in from the glass. Slots are packed left to right, `FIG_SPACE_L` apart
  along the band.
- `FIG_SLOT_BLIND`: the capsule in `surfaceContainerHigh`, an icon or a 32 px avatar, and a label in
  `FIG_TYPE_ARC_SMALL` that sweeps 62° at most. With no label the button is a 44 px circle and needs `.a11y`. A count
  (`.count`) is a 26 px `tertiary` disc with the number in `FIG_TYPE_LABEL_SMALL`, `onTertiary`.
- `FIG_SLOT_STATUS`: plain curved text, `onSurfaceVariant`. `.tone` makes it `tertiary` (`FIG_TONE_NEEDS_YOU`) or
  `error` (`FIG_TONE_ERROR`). No capsule, no icon, not a target.
- `FIG_SLOT_TIME`: [TimeText](#timetext), beside the button on its right.
- Buttons stay within ±56° of 12 o'clock and TimeText within ±62°. The button's target is its band grown inward to 96 px
  from the glass and to 96 px or more along the rim.
- On a colour field the capsule takes the field's `bar` and `barInk`.

**States.**
- Rest.
- Pressed: `onSurface` over the capsule at 0.12. This is the one pressed layer in the toolkit that doesn't use
  `FIG_STATE_PRESSED`.
- Open: its blind is down, and the other slots and TimeText fade.
- Hidden: `.hidden` (0…1) fades the bar, and TimeText comes back with it.

**Errors** (logged when the bar is built, so `figos check` fails): two blind buttons, a status with an icon or a tap, a
slot or a blind's Settings that pushes a page, a blind with fewer than two rows.

```c
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_LOCATION, .label = place, .menu = &PLACES } } };
    return &b;
}
static const fig_screen_t MAIN = { …, .top_bar = bar };
```

**Reference.** `apps/pomodoro` is the reference bar (the phase as the button, TimeText beside it). `apps/weather` (the
place), `apps/controller` ("Studio Mac" or "No Mac"), `apps/tiles` (the score as a status). Sample UI,
`console playground bar`.

### Blind

**For.** Everything that opens from the top bar's button: the app's choices and, last and set apart, its Settings. It
comes down out of the capsule and goes back up.

**Not for.** A page. A blind never leaves sideways. A setting that needs a whole screen is pushed from the content.

**Anatomy.**
- Rows are the menu's (`fig_menu_t`), drawn as [Buttons](#button-a-list-row) `FIG_ROW_W` wide with `FIG_RADIUS_L`.
- Row kinds: `FIG_MENU_CHOICE` (radio), `FIG_MENU_SWITCH`, `FIG_MENU_ACTION`, `FIG_MENU_SUBMENU` (its rows replace these
  within the blind, with "‹ Back" at the top), `FIG_MENU_INFO` (a fact, no container).
- `.apart` sets a row 16 px apart. `.settings_menu` adds Settings as the last row, set apart, as a submenu.
- The handle is a 48 × 6 px pill in `onSurfaceVariant` at 70 %, in a 44 px strip at the blind's bottom edge, at every
  height. The rows stop above it.
- Height: `FIG_BLIND_FIT` (0) is as tall as the rows plus the strip, and the whole screen past y `FIG_BLIND_FIT_CAP`
  (372). `FIG_BLIND_FULL` is the whole screen. A positive number is a cap in px.
- The screen behind dims to 35 %.
- Motion: it comes down on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` and folds back up on
  `FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL`.

**States.**
- Opening, open, closing.
- A row pressed: `FIG_STATE_PRESSED`.
- A choice picked: its check shows for 250 ms, then the blind folds (in a submenu, it goes back up a level).
- A switch: toggles in place, and the blind stays.
- An action: the blind folds, then `.pick` runs.
- The OS makes the click for every row tap, the handle tap and the tap below the blind.
- No disabled rows. Leave out a row that can't be used, or show why in its `.sub`.

**Closing.** A swipe up from the handle, or from anywhere once its list can't scroll further up; back; a tap below it;
the top button; the bottom button's press.

```c
static void item(int i, fig_menu_item_t *o) { o->label = fig_place_at(i)->name; o->checked = i == cur; o->icon = FIG_ICON_LOCATION; }
static const fig_menu_t SETTINGS_M = { .app = &APP, .title = "Settings", .count = set_count, .item = set_item, .pick = set_pick };
static const fig_menu_t PLACES = { .app = &APP, .title = "Places", .count = count, .item = item, .pick = pick,
                                   .settings_menu = &SETTINGS_M };
```

**Reference.** `apps/pomodoro` (a full blind, Settings with a submenu per length), `apps/weather` (the places, then
Settings with a switch, an action and a fact), `apps/level` (actions set apart from the modes). Sample UI,
`console playground bar`.

### Tool blind

**For.** A blind that holds one live tool instead of rows. Notes' "Quick note" blind is the recording.

**Not for.** Choices or settings. A tool blind has no rows. An app with a tool blind puts its Settings as the last row
of its main list, set apart, pushed from the content.

**Anatomy.** `fig_menu_t.tool = &TOOL`, a `fig_blind_tool_t`. `.height` is the blind's bottom edge in px, and the handle
sits in its last 44 px. `.draw` draws the content through `f`, in screen px. `.draw_moving` and `.moving_box` send only
a part that moves (a level). The capsule's label is the action ("Quick note"), and its icon is the tool's.

**States.**
- `.opened` runs once it commits to coming down.
- `.closed` runs once, whichever way it goes up. What closing means is the app's. Notes saves on every way up, and its ×
  sets "drop it" and calls `fig_menu_close()`.
- `.press` and `.tap` get touches on the content above the handle's strip.

```c
static const fig_blind_tool_t TOOL = { .height = 404, .opened = start, .closed = finish, .draw = draw,
                                       .draw_moving = level, .moving_box = level_box, .press = press, .tap = tap };
static const fig_menu_t QUICK = { .app = &APP, .title = "Quick note", .tool = &TOOL };
// open it from code (the top button, a permission answered): fig_top_bar_open(bar(), 0)
```

**Reference.** `apps/notes`. Sample UI, `console playground tool`.

### Slide-up sheet

**For.** A list of the app's that rises from the bottom over one of its screens and follows the finger. It holds more
of what the screen shows.

**Not for.** The app's settings or choices. Those are the blind. The sheet is never the place for Settings
(AGENTS.md, The app menu).

**Anatomy.**
- On the host screen, a handle 56 × 8 px at y 436 in `onSurfaceVariant` at 70 %. Its touch target is 136 × 61 px.
- The sheet is a screen with a list. Its top handle is 56 × 8 px at y 82, with a target from y 66 to 140 and
  |x − 233| < 150. The list is cut under it with `L->clip_top = FIG_SHEET_CLIP` (118).
- It rises with `FIG_ENTER_RISE`.

**States.** Closed with the handle shown, following the finger, open. A pull down at the top of its list puts it away. A
pull down that began on its top handle puts it away from any scroll position. Past half way or with a fling it goes,
and otherwise it springs back. A tap on the top handle, back, and the bottom button's press also put it away. `fig_sheet_open` and
`fig_sheet_tap` make the click.

```c
// host:  draw: fig_sheet_handle(f, a);  tap: if (fig_sheet_handle_hit(x, y)) fig_sheet_open(&SHEET);
//        drag: return fig_sheet_host_drag(&SHEET, phase, axis, dx, dy);
// sheet: enter: L->clip_top = FIG_SHEET_CLIP;  draw: fig_list_draw(L, f, a); fig_sheet_top_handle(f, a);
//        press: fig_sheet_press(x, y, d);  tap: if (fig_sheet_tap(&SHEET, x, y)) return; …
//        drag: return fig_sheet_drag(&SHEET, L, phase, axis, dy);
```

**Reference.** Sample UI, `console playground sheet`. No shipped app uses it.

### AlertDialog

**For.** A question before something happens ("Clear today?", "New game?") and an error the user must read before going
on ("Didn't hear back from your Mac").

**Not for.** The result of an action that went through (a [ConfirmationDialog](#confirmationdialog)), an event while the
user is elsewhere (a [notification](#notification)), or a choice between more than two answers (its
[own-buttons form](#alertdialog-with-its-own-buttons)).

**Anatomy.**
- The icon: an OS icon at 48 px in `primary`, or the app's drawing in a 58 px box (`.draw_icon`), or none (`FIG_ICON_NONE`
  or −1).
- The title in `FIG_TYPE_TITLE_MEDIUM`, 302 px wide, up to 3 lines. The text in `FIG_TYPE_BODY_MEDIUM`, 374 px wide, up to
  4 lines, 16 px under the title. Both `onBackground`. The OS copies up to 191 bytes of title and 447 of text.
- The pair pinned to the bottom: dismiss is a 120 × 120 square at (108, 298) with `FIG_RADIUS_M`, `surfaceContainer`, a
  56 px ×. Confirm is a stadium in `primary` turned −45° about (305, 357), with a 56 px ✓ in `onPrimary`.
- `.dismiss_only = true` drops the confirm button and shows a tonal "Cancel" EdgeButton (112 px, ×).
- Motion: it scales from 1.25 to 1 on a spring of stiffness 1125 and damping 1, and fades in on (3150, 1) and out on
  (1400, 1). The screens behind shrink to 0.85.

**States.**
- Opening, open, closing.
- Pressed: the pressed button gets its content colour at `FIG_STATE_PRESSED`.
- Swiping: a swipe right shrinks it into a circle. Past half the width or a fling over 1600 px/s it goes, and
  `.on_swiped` runs (nothing answered).
- The knob does nothing while a dialog is up. A turn never confirms or dismisses.
- Answered: it closes itself after `.on_confirm` or `.on_dismiss` returns, unless the callback opened another alert or a
  ConfirmationDialog.
- The OS makes no click for an answer. Play the outcome's sound in your callback (`FIG_SFX_SUCCESS`, `FIG_SFX_START`).

```c
static void yes(void *ctx) { clear(); fig_sfx(FIG_SFX_SUCCESS); fig_confirm_show(true, "Cleared", &APP); }
fig_alert_open(&(fig_alert_t){ .app = &APP, .icon = FIG_ICON_CLOSE, .title = "Clear today?",
                               .text = "3 finished sessions will be removed.", .on_confirm = yes });
```

`fig_alert_put_away()` closes it unanswered (its `.on_swiped` runs). `fig_alert_close()` closes it with no callback.

**Reference.** The template ("Clear today?", "End this session?"), `apps/tiles` ("New game?" on the top button),
`apps/controller` (a confirm before a dangerous action; "Not done" and "Didn't hear back" as dismiss-only errors).
Sample UI, the Layers page's AlertDialog row (it opens over the list; there is no console page).

### AlertDialog with its own buttons

**For.** A dialog whose answers are more than yes and no: the power menu, a choice of three sizes.

**Not for.** A yes or no question. Use the standard [AlertDialog](#alertdialog).

**Anatomy.** `.dismiss_only = true` (a "Cancel" EdgeButton alone), `.draw_content` drawing a block from x 39 to 427,
`.content_h` tall (it fits a 184 px slot), and `.on_content_tap(x, y, ctx)`. With `.scroll_max > 0` a vertical drag
scrolls the block. Draw the block's buttons as [Buttons](#button-a-list-row).

**States.** As the AlertDialog. `fig_alert_pressed(&x, &y)` says where a finger is down on the block, for its pressed
states. A tap on the block leaves the dialog open unless your callback closes it.

```c
fig_alert_open(&(fig_alert_t){ .app = &APP, .icon = -1, .content_h = 3 * 76 + 2 * 8, .draw_content = sizes,
                               .dismiss_only = true, .on_content_tap = size_tap });
```

**Reference.** The power menu (`sys/power.c`). Sample UI, the Layers page's "Dialog, own buttons" row.

### ConfirmationDialog

**For.** The result of the action the user just took, shown for a moment: "Cleared", "Zero set", "Opened on Mac", and
its failure form, "No reading", "Not opened".

**Not for.** A question (an [AlertDialog](#alertdialog)), an error the user must read and act on (a dismiss-only
AlertDialog), or an event the user didn't cause (a [notification](#notification)).

**Anatomy.** Success: a disc in `primaryDim` with a 104 px ✓ in `onPrimary`. Failure (`success = false`): a 250 px
rounded square in `errorDim` with a 104 px × in `onError`, which shakes. The text runs along the bottom arc in
`FIG_TYPE_ARC_LARGE_BOTTOM`, `onBackground`. The OS keeps 31 bytes of it.

**States.** Showing for 4 s, or until a tap. It replaces an open alert.

```c
fig_confirm_show(true, "Zero set", &APP);
```

**Reference.** `apps/level` ("Zero set", "No reading"), the template ("Cleared", "Session done"). Sample UI, the Layers
page's Confirmation row.

### Notification

**For.** An event the user should know about when they aren't looking at that part of the app: a timer ran out, a phase
ended. The card slides down for 4 s, and the last 20 are kept in the notifications list (a swipe right on the face).

**Not for.** The result of something the user just did on screen (a [ConfirmationDialog](#confirmationdialog)), or a
state that lasts (the top bar's status, a complication).

**Anatomy.** A card at x 39, 388 px wide, radius 52, `surfaceContainerHigh`, its top at y 60 when down. The app's icon at
48 px. The title in `FIG_TYPE_TITLE_SMALL`, `tertiary`, one line. The text in `FIG_TYPE_BODY_MEDIUM`, up to 2 lines. The
OS copies up to 47 bytes of title and 119 of text. It slides on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` and plays
`FIG_SFX_NOTIFY` itself.

**States.** Sliding in, shown, put away (4 s, a swipe up), opened (a tap runs `on_tap`). A new notification replaces the
one showing. Opening one removes it from the list.

```c
fig_notify_with(&APP, "Timer", "Time's up", open_main, NULL, 0);   // copies up to 32 bytes of data for on_tap
// opened from the list, fig_nav_depth() == 1: push your screen in on_tap
```

**Reference.** `apps/timer`, `apps/pomodoro`, the template. Sample UI, the Layers page's Notification row.

### Talk bar

**For.** The bar at the top of the screen while the user speaks: × on the left cancels, 11 bars move with the voice, ✓
on the right sends.

**Not for.** Recording that the user doesn't watch. Don't use it as a general progress bar.

**Anatomy.** × at (131, 124) and ✓ at (335, 124), each a 32 px radius disc. × is `surfaceContainerHigh` with
`onSurface`, and `errorContainer` with `onErrorContainer` when armed. ✓ is `primary` with `onPrimary`. A finger sliding
toward one grows it by 20 %, and past 0.75 of the way it is armed, with `FIG_SFX_ARMED`. After the talk, a 40 px ring
round ✓ fills during the grace before sending (`fig_talkbar_grace`). It fades on `FIG_SPRING_WEAR_FAST_EFFECTS` and
slides on `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`.

**States.** Hidden, talking, sliding toward ×, armed on ×, armed on ✓, grace (sending), fading out.

```c
static fig_talkbar_t bar;
// talk starts: fig_talkbar_begin(&bar); step: fig_talkbar_step(&bar, dt);
// draw_moving: fig_talkbar_draw(&bar, f, a, fig_theme(), voice, fig_now());
// a finger's slide: fig_talkbar_slide(&bar, dx); on release: bool drop = fig_talkbar_cancel_armed(&bar); fig_talkbar_end(&bar);
```

**Reference.** Notes' Quick note blind. Sample UI, `console playground talk`.

### Link status

**For.** Saying what is wrong with an app's figOS Link connection, in the OS's words, with its one fix: "Notes Host isn't
running on MacBook Pro", "MacBook Pro may be asleep".

**Not for.** Your own wording. Never write "Mac not connected" yourself. Don't use it for an app with no host.

**Anatomy.**
- As a screen (`fig_link_status_draw(f, a, &st, cy)`): a 32 px radius disc at (233, cy) with a 36 px icon,
  `primaryContainer` with `onPrimaryContainer`, or `warningContainer` with `onWarningContainer` when it's something the
  user can fix. The title in `FIG_TYPE_TITLE_MEDIUM`, 372 px wide, up to 3 lines, `onSurface`. The body in
  `FIG_TYPE_BODY_SMALL`, `onSurfaceVariant`. `cy` 120 leaves room for the EdgeButton.
- As a list row (`fig_link_status_card`, `fig_link_status_card_h(&st, FIG_ROW_W)` for its height): a 72 px icon column,
  `FIG_PAD_SCREEN` padding, the title in `FIG_TYPE_TITLE_SMALL`, the body in `FIG_TYPE_BODY_SMALL` up to 4 lines, and a
  line in `FIG_TYPE_LABEL_SMALL` saying what a tap does. Container `warningContainer` for a problem, else
  `surfaceContainer`.

**States.** One per cause (`FIG_LINK_ST_*`). While it connects or wakes the Mac (`fig_link_status_busy`), the disc is
the [Loading indicator](#loading-indicator), contained: give the screen `.draw_moving` calling
`fig_link_status_moving(f, a, &st, cy)` and `.moving_box` returning `fig_link_status_box(&st, cy, b)`.
`fig_link_status_problem` says whether to show it. The fix is `st.action`
("Retry", "Wake", "Pair", "Allow", or NULL), done by `fig_link_status_act`. The card row is one target with a pressed
layer.

```c
fig_link_status(&APP, host, &st);                       // a few times a second, not every frame
// a screen: draw fig_link_status_draw(f, a, &st, 120); .edge_action returns st.action; .edge_tap calls
// fig_link_status_act(&APP, &st, answer, ctx)
```

**Reference.** `apps/controller` (a whole screen per state), `apps/notes` (a card above the list). Sample UI,
`console playground link`.

---

## Sliders

design/round-shell/slider.md describes the family in full.

### Pill slider

**For.** Setting one value from 0 to 1, continuous or in stops: volume, brightness, a timer's length.

**Not for.** A value on a circular scale (the [dot dial](#dot-dial)), a value whose last setting matters (the
[thermostat](#thermostat)), or a display of progress.

**Anatomy.**
- A capsule, or a disc, cut by a domed edge into the fill and the rest with a gap. The value rides the edge in the rest
  and hops into the fill when the rest runs out. The icon stays at the fill's root.
- Sizes:

| Size | Vertical | Horizontal | Use |
| --- | --- | --- | --- |
| `FIG_PILL_S` | 64 × 216 | 236 × 64 | inline; its target grows to 96 px |
| `FIG_PILL_M` | 104 × 268 | 414 × 104 | a list row |
| `FIG_PILL_L` | 150 × 300 | none | beside content |
| `FIG_PILL_HALF_L`, `_HALF_R` | the disc's halves | none | two sliders on a page |
| `FIG_PILL_DISC` | the whole screen | none | a page of its own |

- Colours: the fill is `primary` with `onPrimary` (`.tonal`: `primaryContainer` with `onPrimaryContainer`). The rest is
  `pillRest` with `onPillRest`. `.tone` picks a pair: `FIG_PILL_TONE_NEUTRAL` and `_QUIET` for two side by side in the
  app's colours, `_INFO`, `_WARNING`, `_SUCCESS` when the colour means something.
- Stops (`.stops`, `.n`) must be at least `FIG_PILL_STOP_MIN` (24 px) apart, or the OS logs an error.
- Motion: the value on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL`, the edge's bend on
  `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL`, the press on `FIG_SPRING_WEAR_FAST_EFFECTS`.

**States.**
- Rest.
- Pressed: the gap narrows by 25 %.
- Dragged: the fill stays on the finger, and the value steps and clicks at each stop. On release it springs to the stop.
- Ends: the edge closes at 0 (no fill) and at 1 (no rest). `.no_fold` keeps both at their least.
- A tap sets the value on S, M and L. On a disc or a half a tap moves one stop (or 1/16) toward the finger, and a tap in
  the first 300 ms does nothing. `.tap_sets` makes it set.
- The knob steps it, and it lights the LEDs while it changes.
- No disabled state.

**Rule.** The drag axis is perpendicular to the way the surface leaves. A page pushed from content leaves sideways, so a
full-screen slider is vertical. A disc or a half on a `FIG_SWIPE_CONTENT` screen is an error at run time. A horizontal
pill in a row keeps its drags with `fig_pill_swipe_claim` as the screen's `.swipe_claim`.

```c
static float level = 0.6f;
static fig_pill_t P;
static void enter(void) { P = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &level, .icon = FIG_ICON_VOLUME,
                                            .icon_off = FIG_ICON_VOLUME_OFF, .format = fmt, .changed = changed }; fig_pill_init(&P); }
// step: fig_pill_step(&P, dt); draw_moving: fig_pill_draw(f, a, &P); moving_box: fig_pill_moving_box(&P, b);
// press, tap, drag: fig_pill_press, fig_pill_tap, fig_pill_drag
```

`fig_pill_level(f, a, x, y, w, h, r, level, c)` draws a level as a tonal band behind an icon in a capsule (quick
settings' tiles).

**Reference.** `apps/timer` (the setting page over an EdgeButton: `.floor`, `.tonal`, `.center_value`),
`apps/controller` (the sound page: two halves), Settings › Display (an M row). Sample UI, `console playground disc`,
`halves`, `row`, `inline`. The golden tour is `tools/host/scenarios/p6-pills.scn`.

### Rim slider

**For.** A value set along the rim of the glass, around content in the middle.

**Not for.** A full-page value (the disc [pill](#pill-slider)).

**Anatomy.** The pill's split on a circle: fill, gap, dot, gap, rest. `.r` and `.width` set the ring (to the stroke's
middle), `.a0` and `.a1` the range in degrees clockwise from 12 o'clock, `.dot` the dot's radius, `.gap` the gap each side
in degrees. Colours as the pill, with `.tone`. Its hit area reaches 60 px in from the arc.

**States.** Rest. Pressed: the gap widens by 35 % and the dot grows by 30 %. A drag round it is relative. A tap sets. The
value springs on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL`. No disabled state.

```c
static fig_rim_slider_t R;             // apps/controller's dial: 296° from 7 o'clock round the top
R = (fig_rim_slider_t){ .r = 160, .width = 18, .a0 = 212, .a1 = 508, .dot = 13, .gap = 10.5f, .value = &v, .changed = changed };
// enter: fig_rim_slider_init(&R); forward _step, _draw (in .draw_moving), _moving_box, _press, _tap, _drag;
// .swipe_claim: return fig_rim_slider_hit(&R, x, y);
```

**Reference.** `apps/controller` (the dial). Sample UI, `console playground rim`.

### Split card

**For.** A screen split by the fill's domed shape: a card over black with content below it (a picture above, controls
below).

**Not for.** A card in a list. Use a list row.

**Anatomy.** `.edge` is the y the card's edge reaches in the middle (240 to 290). `.from` is `FIG_SPLIT_TOP` or
`_BOTTOM`. The card is `surfaceContainer` (or `.tone`'s container) and runs to 6 px from the glass. `.draw_card` draws on
it with shapes clipped to it. Text isn't clipped, so keep it inside the card, and give text on art its own scrim. Below the card,
inside the chord, nothing goes in the last 50 px but an EdgeButton or a rim slider. The top bar sits on the card.

**States.** None of its own.

```c
fig_split(f, a, &(fig_split_t){ .edge = 276, .from = FIG_SPLIT_TOP, .draw_card = card });
```

**Reference.** Sample UI, `console playground split`.

---

## Circular controls

design/round-shell/circular/circular.md describes each control. Every control is used the
same way: set its fields and call `_init` in `.enter`, `_step` in `.step`, `_draw` in `.draw_moving` with `_moving_box`
as the screen's `.moving_box`, forward `.press`, `.tap` and `.drag`, and return `_claim` from `.swipe_claim` when it takes
horizontal drags. The value is yours, through a pointer.

What they share:
- A detent plays `FIG_SFX_CLICK`, at most one every 40 ms. The OS makes this click.
- The finger drives the value 1:1. On release it springs to the detent on `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL`,
  and a flick projects with Android's fling. A long projected move uses `FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL`. Press
  and hold highlights use `FIG_SPRING_WEAR_FAST_EFFECTS`.
- Every control except the cross pad takes the knob and lights the LEDs.
- Colours come from the theme's seed tones (`toneBand`, `toneKnob`, `toneKnobHi`, `toneGhost`, `toneTick`, `vivid`) on
  black, or from `fig_field(id)` when the screen has a colour field. Set the control's `.field` to the screen's `.field`.
- Big numerals are `FIG_TYPE_NUMERAL_DISPLAY` (96 px) scaled. `fig_circ_text` sets one line centred on (x, y).
- None has a disabled state.
- The golden tour is `tools/host/scenarios/p8-circular.scn`.

### Carousel

**For.** Picking one of a short set of items that are each best shown as a picture or a big number: timer presets,
scenes.

**Not for.** A long or text-only list (use a [list](#list)), or a screen whose horizontal swipe must stay back
everywhere.

**Anatomy.** A circle on the glass's centre (`.cy` 233) of radius 110 (`.r0`), its neighbours easing to radius 62
(`.r1`) and dimmed, 194 px apart (`.pitch`). Your `.draw_item` draws each item. The name above it (`.name`) is
`FIG_TYPE_TITLE_MEDIUM` at y 72.

**States.** Rest. Pressed on the middle: it shrinks by 4 %. Dragged sideways. A tap on a side item brings it in. A tap on
the middle calls `.picked` (grow the next screen out of it with `fig_nav_open_from`).

```c
static fig_carousel_t K = { .n = 5, .value = &cur, .draw_item = item, .name = name, .picked = picked };
```

**Reference.** `apps/timer` (the presets). Sample UI, `console playground carousel`.

### Dot dial

**For.** One value on a circular scale where the position is the meaning: minutes on a clock dial, a heading.

**Not for.** A scale whose marks the user must see, or a percentage (use the [completing ring](#completing-ring)).

**Anatomy.** A dot of radius 20 (`.dot`) on an invisible circle of radius 160 (`.r`), grabbed anywhere on the band from
r 104 to 200. The range is `.a0` to `.a1` (330° by default), `.steps` degrees a detent. The value's two lines in the
middle come from `.text`. `.disc_r` adds a disc in the field's `disc` colour (black in `FIG_FIELD_DOT`).

**States.** Rest. Held: the dot grows by 20 % and a hairline shows the track. At an end the dot squashes. A tap on the
band moves one detent toward the finger, and a tap within 4° of the dot does nothing.

```c
static fig_dot_dial_t D = { .value = &deg, .steps = 6, .text = text, .changed = changed };
```

**Reference.** `apps/timer` (Custom). Sample UI, `console playground dot`.

### Twin wheels

**For.** Setting two linked numbers at once: hours and minutes, day and month, two units of a converter.

**Not for.** One value (the dot dial or a list), or values longer than three characters.

**Anatomy.** Two wheels whose centres are off the glass, each row on a circle of radius 272, 15° apart. The box between
them is a lens. Rows inside it are drawn at the chosen size and cut by its edge. Values increase downward. `.link` drives
one wheel from the other. `FIG_FIELD_LIGHT` gives the light page. `.top_fade` (70 by default, 96 under a capsule) and
`.bottom_fade` (366) fade the rows.

**States.** Rest. Dragged: vertical, one wheel per half. Flicked and snapped. `.changed` runs on release or a tap.

```c
static fig_wheels_t W = { .w = { { .n = 24, .cyclic = true, .value = &hh }, { .n = 60, .cyclic = true, .value = &mm } },
                          .label = label, .changed = changed };
```

**Reference.** `apps/timer` (the Alarm page). Sample UI, `console playground wheels`.

### Mode dial

**For.** Choosing one of 3 to 8 named modes, each with an icon, applied by a separate action.

**Not for.** An action that should happen as soon as it is chosen, or more items than fit in ±62°.

**Anatomy.** Items are 60 px discs on a circle of radius 150, 28° apart, in `toneKnobHi`. The one at 12 o'clock opens into
a capsule with its name, and the middle says what it does (`.desc`). The screen's EdgeButton applies the choice.

**States.** Rest and turning. It has no pressed look. A press only gives it the knob's focus.

```c
static const fig_mode_item_t MODES[] = { { FIG_ICON_SUNNY, "Morning", "Kitchen on, blinds open" }, … };
static fig_mode_dial_t M = { .items = MODES, .n = 4, .value = &mode, .changed = changed };
```

**Reference.** Sample UI, `console playground mode`.

### Thermostat

**For.** One fine value on a linear scale where the change from the last value matters: a temperature, a weight.

**Not for.** A value with no meaningful previous value, or a screen that also needs horizontal swipes.

**Anatomy.** The value with the previous one ghosted behind it, a tick ruler on a big arc under one indicator, and a flat
kidney-shaped knob. `.min`, `.max`, `.inc`, `.tick` default to 10, 30, 0.5, 0.1. Draw it on `FIG_FIELD_HEAT`.

**States.** Rest. Held: the knob turns from the field's `knob` to `knobHi`. A horizontal drag moves the ruler. A tap on a
half of the knob is one step. `.changed` runs on release or a tap, with `*previous` updated.

```c
static fig_thermo_t T = { .value = &target, .previous = &was, .field = FIG_FIELD_HEAT, .changed = changed };
```

**Reference.** Sample UI, `console playground thermo`.

### Completing ring

**For.** One to four 0-to-1 values of the same thing: a light's brightness and warmth, a goal the user sets.

**Not for.** A value with units on a long scale (the thermostat), or a display of progress.

**Anatomy.** A thick ring whose filled part is one flat piece with round ends, full width at every value. The centre is a
button that moves to the next parameter (`.params`, 1 to 4). Draw it on `FIG_FIELD_RING`. `.complete_sound` plays
`FIG_SFX_SUCCESS` when it closes.

**States.** Rest. The centre pressed: a dark disc lifts in it. Dragged round, or tapped to set. A tap on the centre
switches the parameter (the name rises in, and the ring springs to its value).

```c
static const fig_ring_param_t PARAMS[] = { { "Brightness", &bright, pct }, { "Warmth", &warm, pct } };
static fig_ring_t R = { .params = PARAMS, .n = 2, .cur = &param, .field = FIG_FIELD_RING, .changed = changed };
```

**Reference.** Sample UI, `console playground ring`.

### Slice chart

**For.** Setting several shares of one whole where each share is seen against the others: time across activities, a mix.

**Not for.** One value, or more than eight items (`FIG_SLICES_MAX`).

**Anatomy.** Each slice is a slider along its radius. The fill is the slice's own shape with its outer edge brought in,
and every corner keeps its radius at every value. Labels sit wholly in the rest or wholly in the fill. `.total` keeps a
sum, and the other slices give way.

**States.** Rest. Held: the held slice is highlighted (on `FIG_SPRING_WEAR_DEFAULT_EFFECTS`). Dragged along its radius.

```c
static const fig_slice_t S[] = { { "Work", &w }, { "Rest", &r }, { "Play", &p } };
static fig_slices_t C = { .items = S, .n = 3, .total = 1, .changed = changed };
```

**Reference.** Sample UI, `console playground slices`.

### Cross pad

**For.** Picking or showing a point in two dimensions: bright and warm, a tilt.

**Not for.** One axis (use a slider).

**Anatomy.** Two clean lines and one solid dot on a field, the pad's radius 182 (`.r`). `.labels` names the four ends.
Modes: `FIG_XYPAD_PICKER` (drag the dot; `.magnet` snaps near an axis with a click), `FIG_XYPAD_RETURNS` (springs back to the
middle), `FIG_XYPAD_DRIVEN` (the app moves it with `fig_pad_drive`, and touch is the screen's). Draw it on `FIG_FIELD_PAD`.

**States.** Rest. Held: the dot grows by 18 %. Driven: no touch states.

```c
static fig_pad_t P = { .mode = FIG_XYPAD_DRIVEN, .x = &px, .y = &py, .field = FIG_FIELD_PAD };
// each step: fig_pad_drive(&P, x, y, angle, vline);
```

**Reference.** `apps/level`. Sample UI, `console playground pad`.

---

## Text

### Text and text layers

**For.** Every line and block of text an app draws, in a type role.

**Not for.** Text along the rim ([curved text](#curved-text)) or text the user edits ([text view](#text-view)).

**Anatomy.**
- Roles (`fig_text.h`; sizes on the 466 panel): `FIG_TYPE_DISPLAY_*` (80, 60, 48), `FIG_TYPE_TITLE_*` (36, 32, 28),
  `FIG_TYPE_LABEL_*` (40, 30, 26), `FIG_TYPE_BODY_*` (32, 28, 24, and `EXTRA_SMALL` 20, each with a `_PROMINENT` form),
  `FIG_TYPE_NUMERAL_*` (120, 100, 80, 60, 48), `FIG_TYPE_NUMERAL_DISPLAY` (96, proportional figures), `FIG_TYPE_ARC_*`
  (36, 30, 28, with `_BOTTOM` forms).
- `fig_text(st, s, f, x, top, c, a)` draws one line from x. `fig_text_c` centres it on cx. Neither wraps or cuts.
- `fig_text_layer(st, s, wrap_w, max_lines, align)` wraps to a width in at most `max_lines`, the last ending in …, and
  `fig_layer(l, f, x, top, c, a)` draws it. Use this for any text that varies.
- `fig_text_fit(roles, n, s, w, h, pad_x, pad_y)` picks the largest role that fits a container with its padding clear.
  `fig_text_mid(st, s, f, cx, cy, c, a)` centres a line on its cap height.

**States.** None. Draw dimmed text with the alpha or a quieter role (`onSurfaceVariant`).

```c
fig_text_c(&FIG_TYPE_NUMERAL_LARGE, "4:32", f, FIG_REF_C, 124, th->onSurface, a);
fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, body, 340, 4, FIG_TEXT_CENTER), f, FIG_REF_C - 170, 238, th->onSurfaceVariant, a);
```

**Reference.** `apps/tiles` (`fig_text_fit` sizes each tile's number), `apps/weather`. Sample UI, `console playground type`.

### Curved text

**For.** Text along the top or bottom edge of the glass, as Wear draws TimeText and curved labels.

**Not for.** Text inside the glass. Use [text](#text-and-text-layers).

**Anatomy.** `fig_curved_top(&FIG_TYPE_ARC_MEDIUM)` and `fig_curved_bottom(&FIG_TYPE_ARC_MEDIUM_BOTTOM)` give a style 4 px
from the edge with a 70° limit. Longer text is cut and ends in …. At the top the text runs clockwise with its tops toward
the edge. At the bottom it runs anticlockwise with its feet toward the edge.

**Rule.** `fig_curved_draw` takes no transform. Through a screen's transform, set the style's centre to
`FIG_X(f, FIG_REF_C)`, `FIG_Y(f, FIG_REF_C)` and multiply `.radius` and `.px` by `f->k` yourself.

**States.** None.

```c
fig_curved_style_t st = fig_curved_bottom(&FIG_TYPE_ARC_MEDIUM_BOTTOM);
st.cx = FIG_X(f, FIG_REF_C); st.cy = FIG_Y(f, FIG_REF_C); st.radius *= f->k; st.px *= f->k;
fig_curved_draw(&st, "and the bottom", th->onSurfaceVariant, a);
```

**Reference.** Sample UI, `console playground curved`.

### TimeText

**For.** The time on the top arc, in time-related apps only (Timer with its Stopwatch, and Pomodoro).

**Not for.** Any other app. Notes, Controller, Weather, Level, Tilt Maze and 2048 show no clock.

**Anatomy.** `FIG_TYPE_ARC_MEDIUM` in `timeText`, 70° at most. A lead (`.lead`, a short status before the time) is in
`primary`, and alternatives split by `\n` give the first that fits. A new lead fades in over 250 ms. With no time set it
reads "Time not set", and beside a top bar button "--:--".

**States.** Shown, scrolled away (over 72 px of scroll it shrinks to 0.5, fades and rises 48 px), faded
(`.time_alpha`).

```c
static const fig_screen_t MAIN = { …, .time = true, .top_bar = bar };   // the bar has { .kind = FIG_SLOT_TIME }
```

**Reference.** `apps/pomodoro`, `apps/timer`.

### Text view

**For.** Text the user reads and edits on the round glass: a note opened full, with a cursor, selection, handles, the
loupe, undo, delete and dictation.

**Not for.** A short label or a list of records.

**Anatomy.** The first paragraph (`.title_first_line`) in `FIG_TYPE_TITLE_MEDIUM`, centred and wrapped to the glass's
chord. `.meta` under it. The rest in `FIG_TYPE_BODY_LARGE` in a column from x 64 to 402. Lines near the glass shrink and
fade and never reflow. Lines are 42 px apart, and 50 while editing. The cursor is 3 px in `primary`, blinking. The
selection is `primary` at 34 %. The handles are teardrops with 96 px targets. The loupe is 212 × 72 at 1.6×. Its springs
are `FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL` for the line spacing and scrolling, and
`FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` for the edit tools.

**States.**
- Read only (`.editable = false`): a tap calls `.on_readonly_tap` ("Edit it on your Mac").
- Editing: a cursor or a selection, with the edit tools (undo, the mic as an EdgeButton, delete) shown.
- Disabled tools: Undo with nothing to undo and Delete with nothing to delete are drawn at `FIG_STATE_DISABLED`. This is
  the only disabled state in the OS.
- Dictation pending: a pill at the cursor with the level, then three dots or a label.
- While editing, a swipe right from anywhere ends the editing, and a second one is back. The left edge band is always
  back.

```c
static fig_textview_t *tv;            // tv = fig_textview_alloc(&APP) in enter; ≤ FIG_TEXT_MAX (16 KB)
// screen (not const): .raw → fig_textview_touch, .step → fig_textview_step + NOTE.swipe = fig_textview_swipe(tv),
// .draw → fig_textview_draw, .draw_moving/.moving_box → fig_textview_draw_moving/_moving_box,
// .top_press → fig_textview_end_editing
```

**Reference.** `apps/notes`. Sample UI, `console playground text` (read only) and `console playground edit`.
design/round-shell/notes.md is the spec.

---

## Small parts

### Indicators

**For.** The scroll indicator shows where a list or scrolling content is. The page indicator shows pages side by side.
The level indicator shows a level such as the volume.

**Not for.** A list's own scroll position. `fig_list` draws its own scroll indicator.

**Anatomy.**
- Scroll indicator: an arc at 3 o'clock on a circle of radius 223, 100 px long, `FIG_STROKE_INDICATOR` (12) wide, the
  track in `track` and the thumb in `timeText`. `pos` and `size` are 0 to 1 of the track.
- Page indicator: n dots of radius 6, 20 px apart, at 6 o'clock on the same circle, on a black band at 85 %. The dots are
  white at 30 % and the selected one is white. `pos` is fractional while paging, and paging lights the LEDs.
- Level indicator: 72° on the left edge, 12 px wide, `surfaceContainer` with the level in `secondaryDim` from the bottom.

**States.** None. Fade them with the alpha.

```c
fig_scroll_indicator(f, a, pos, size);
fig_page_indicator(f, a, 3, page);           // page: a float while it moves
fig_level_indicator(f, a, volume);
```

**Reference.** Sample UI, `console playground indicators`.

### Loading indicator

**For.** A wait whose length isn't known and lasts more than about half a second: a network being joined, a host app
being reached, a first fetch with nothing to show yet. It is Material 3 Expressive's LoadingIndicator, as Wear OS 6
draws it.

**Not for.** A wait whose progress is known (show that progress: a ring, a bar). A refresh with data already on screen
(keep the data, and say "Updating" where the status lives). A wait under half a second (show nothing).

**Anatomy.** One shape that morphs through seven (soft burst, 9-sided cookie, pentagon, pill, sunny, 4-sided cookie,
oval) every 0.65 s on a spring, and turns slowly. Sizes: `FIG_LOADING_S` (48 px, beside or under one line of text),
`FIG_LOADING_M` (96 px, a screen's one wait), `FIG_LOADING_L` (144 px, a whole screen given to one wait). Plain, it is
`primary` on the screen. Contained, it sits in a `primaryContainer` disc in `onPrimaryContainer`: use that where an icon
disc would be (it takes the disc's place while the wait lasts). A line of text near it says what is being waited for
("Joining Home", "Getting the weather"), never "Loading".

**States.** None: it is drawn from the clock, so it needs no state or step. It moves every frame, so it is the screen's
moving part: `.draw_moving` draws it and `.moving_box` returns `fig_loading_box`, and the OS sends only that box. Never
draw it in `.draw`: the OS hashes the still frame without the moving part to find that nothing else changed, and a
shape that changes every frame there makes every frame a full one. (`.draw_moving` runs on full frames too.)

```c
static void moving(const fig_xf_t *f, float a) { if (waiting) fig_loading(f, a, FIG_REF_C, 200, FIG_LOADING_M, false); }
static bool box(int b[4]) { return waiting && fig_loading_box(FIG_REF_C, 200, FIG_LOADING_M, b); }
// in the fig_screen_t: .draw_moving = moving, .moving_box = box
```

**Reference.** Settings › Wi-Fi › Use your phone (`sys/wifi_ui.c`, M, between the steps), the [Link status](#link-status)
screen while it connects (contained, in the icon's disc), `apps/controller` (contained, getting the deck),
`apps/weather` (S, the first fetch).

### Switch

**For.** The on/off control. In a list it is a [Button](#button-a-list-row)'s trailing `FIG_TRAIL_SWITCH_*`, and in a
blind a `FIG_MENU_SWITCH` row.

**Not for.** A switch on its own outside a row. The row is the target.

**Anatomy.** A 64 × 44 px track (radius 22) and a thumb that grows from 24 to 36 px. On: the track `primary`, the thumb
`primaryContainer` with a 24 px check in `primary`. Off: an `outline` ring round `surfaceContainer`, the thumb `outline`.
`on` is a float from 0 to 1, so it animates.

**States.** Off, on, and between while it moves. No pressed layer of its own (the row has one). No disabled state.

```c
fig_switch(f, a, x, y, sw.value);            // sw: a spring on FIG_SPRING_WEAR_FAST_EFFECTS
```

**Reference.** Sample UI, `console playground small` and `console playground rows`.

### Segmented slider (earlier style)

`fig_slider` and `fig_slider_hit` are the earlier style of slider (AGENTS.md, Toolkit). **For new work use the
[pill slider](#pill-slider)**: `FIG_PILL_M` horizontal in a list row, or `FIG_PILL_S` inline.

**Anatomy.** A 414 × 104 px pill (`FIG_RADIUS_L`, `surfaceContainer`) at top y, with − at x 82 and + at x 384 (48 px icons)
and n segments between them, the filled ones 24 px tall in `primary`.

**States.** Rest. Pressed: a 48 px radius disc of `onSurface` at `FIG_STATE_PRESSED` behind − or + (`pressed` −1 or +1).
No disabled state.

**Reference.** Sample UI, `console playground small`. No shipped app uses it.

### Stepper (earlier style)

`fig_stepper` and `fig_stepper_hit` sit in the same AGENTS.md row as the earlier-style slider. No shipped app uses it.
For a new value with a few steps, prefer a vertical [pill](#pill-slider) with `.stops`.

**Anatomy.** A fixed full-screen layout: + in a 120 × 96 px button at y 52 and − in one at y 318 (radius 48,
`surfaceContainer`, 48 px icons), the label in `FIG_TYPE_TITLE_SMALL` (`onSurfaceVariant`) with an optional 36 px icon at
y 164, and the value in `FIG_TYPE_NUMERAL_LARGE` at y 204.

**States.** Rest. Pressed: the pressed button gets `onSurface` at `FIG_STATE_PRESSED`. No disabled state. It doesn't take
the knob by itself: Sample UI's page offers it with `fig_rotary_offer` and lights the LEDs with `fig_rotary_level`.

**Reference.** Sample UI, `console playground stepper`.

### Divider and scrim

**For.** `fig_divider(f, a, x, y, w)` draws a `FIG_STROKE_HAIRLINE` (2 px) line in `outlineVariant` at 60 %, between a
reading and a forecast. `fig_scrim(f, a, y_black, y_clear)` fades what is already drawn to black toward a screen edge,
under something that floats over scrolling content.

**Not for.** Separating list rows. The list's 8 px gap does that.

**Reference.** `apps/weather` (the divider at y 287), `apps/notes` (the scrim under its toast).

---

## The face and the launcher

design/os/face-model.md describes the faces and what an app can put on them.

### Tile

**For.** A summary of the app with one action, on a page right of the watch face.

**Not for.** The app's whole screen. The tile is a glance with one button.

**Anatomy.** The OS draws Wear's primary layout: the title slot (the app's 40 px icon and the title in
`FIG_TYPE_TITLE_SMALL`, under TimeText) and an EdgeButton (Small) at the bottom. The app draws the main slot, y 110 to 340,
in its own colours. `.button` returns the EdgeButton's label and icon, or NULL for none.

**States.** Drawn from state only: a tile that doesn't change sends nothing. The EdgeButton's states are the EdgeButton's.
`.tap` and `.on_button` make their own click. The OS makes the click only for its defaults (`on_open`).

```c
static const char *tile_button(int *icon) { *icon = -1; return running ? "Pause" : "Start"; }
static void tile_tap(float x, float y) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120); fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void tile_start(void) { start_pause(); fig_sfx(FIG_SFX_CLICK); }
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap, .button = tile_button, .on_button = tile_start };
```

**Reference.** `apps/timer`, `apps/pomodoro`, `apps/weather` (no button).

### Complications

**For.** A small typed value the face draws in a slot the user picks: time left, the temperature, a count.

**Not for.** Connection or system status. A provider that can't get data returns NO_DATA ("--"), and the app explains the
problem on its own screens.

**Anatomy.** A provider (`fig_comp_provider_t`) has an id (`"app.name"`), a name, the types it gives and `.get`. Types:
`FIG_COMP_SHORT_TEXT` (7 visible characters at most, an icon, an optional title), `FIG_COMP_RANGED_VALUE` (value, min,
max, text, icon; a 300° ring in circles), `FIG_COMP_SMALL_IMAGE`, `FIG_COMP_LONG_TEXT`, `FIG_COMP_NO_DATA`,
`FIG_COMP_EMPTY`. The face draws it in its own style. `.tint` is `FIG_TINT_ERROR` (low battery) or `FIG_TINT_QUIET` (a zero
that isn't news).

**States.** A value; a countdown or count-up (`count_to`, `count_from`: the face writes it each second with no call);
stale (`valid_until` passed: the face shows "--"); no data (`.get` returns false); empty (`FIG_COMP_EMPTY`: the slot
disappears).

```c
static bool get(fig_comp_type_t type, fig_comp_data_t *d)
{
    if (!have) return false;                                   // "--"
    snprintf(d->text, sizeof d->text, "%d°", temp); d->icon = FIG_ICON_SUNNY;
    d->valid_until = fetchedAt + 7200;                         // past it, "--"
    return true;
}
static const fig_comp_provider_t NOW = { .id = "weather.now", .name = "Now",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT) | FIG_COMP_T(FIG_COMP_LONG_TEXT), .get = get };
// when the data changes: fig_comp_changed("weather.now")
```

**Reference.** `apps/weather` (`weather.now`, `valid_until`), `apps/timer` (`timer.left`, a countdown; `stopwatch.time`, a
count-up), the OS's `sys.battery`.

### Ongoing activity

**For.** A task the user started and may want to return to while it runs: a timer, a focus session. The OS shows a chip
with a ring at 6 o'clock on every face that doesn't already show the app.

**Not for.** Something that runs without the user starting it, or a state that never ends.

**Anatomy.** `fig_ongoing_t`: an icon (or `.draw_icon`), `.progress` from 0 to 1 (below 0, a turning arc), `.status`
(`%T` becomes a live count from `count_to` or `count_from`), `.on_tap` (NULL opens the app). Progress is kept in ½° steps.
It is dropped when not updated for `.timeout_s` (600 s by default). Four can run at once.

**States.** Running with progress, running indeterminate, ended.

```c
h = fig_ongoing_start(&APP, &(fig_ongoing_t){ .icon = FIG_ICON_TIMELAPSE, .progress = left / total });
fig_ongoing_update(h, left / total, NULL);
fig_ongoing_end(h);                                            // a stale handle does nothing
```

**Reference.** `apps/pomodoro`, `apps/timer`.

### App icon

**For.** The app's icon: a full-bleed disc with artwork, drawn by the OS in the launcher, notifications, the tile's
title, Settings › Apps, the ongoing chip and an "App shortcut" complication.

**Not for.** Icons inside the app's screens. Use `fig_icon` with an `FIG_ICON_*` glyph at a `FIG_ICON_SIZE_*` size.

**Anatomy.** An SVG of 192 × 192 in `design/round-shell/icons/NAME.svg` (flat, for every panel) and optionally
`NAME.hd.svg` (detailed, for panels 400 px and wider), made into `apps/NAME/NAME_icon.c` by `tools/gen-app-icons.py` at
128, 92, 66, 48 and 36 px. The OS draws the disc analytically at the exact size and resamples the art, so it stays smooth
while it scales. design/round-shell/icons/README.md describes the look.

**States.** `fig_app_icon_dim` multiplies it toward black (the launcher's sphere). Without artwork the OS draws
`.draw_icon`, else `.icon` on a disc of the app's primary.

```c
fig_app_icon(f, a, &APP, cx, cy, 88);
```

**Reference.** Every app in `apps/`. Sample UI, `console playground icons`.
