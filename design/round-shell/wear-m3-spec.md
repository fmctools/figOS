# Wear OS Material 3 Expressive values and the figOS tokens

figOS looks and moves like Wear OS 6 on a round 466 × 466 px panel. This document is the token reference: it lists the
Wear OS Material 3 Expressive values figOS takes, and maps each one to the token an app uses in
`components/figos/include/fig_theme.h` (colour, spacing, corner radius, stroke width, icon size, state layers, touch
target), `fig_list.h` (list geometry), `fig_text.h` (type), `fig_spring.h` (motion) and `fig_audio.h` (sound). Apps use the tokens and never the raw numbers (AGENTS.md, "Rules and tokens at a glance", 1). Every role and token named
here exists in those headers, and every token in `fig_theme.h` and `fig_text.h` is listed here. The Wear values come
from the AndroidX source (`androidx-main`) unless a line names another source; tags such as `[W:Button.kt]` point to the
Sources table at the end. A value marked "no primary source" was not confirmed in Google's code or documentation.

---

## 0. Units

- figOS uses **1 dp = 2 px**, so the 466 px panel is a 233 dp canvas. Every dp value becomes an even pixel count.
- 1 sp = 2 px at font scale 1.0 (`tools/fonts/build-fonts.py`, `PX_PER_SP = 2`).
- Wear's design canvas is 192 dp at the smallest. 225 dp is the breakpoint between small (192 to 224 dp) and large (225 dp
  and up) screens [S8]; in code a large screen is `screenWidthDp >= 225` [S3]. At 233 dp figOS takes the large-screen
  defaults: scroll indicator 6 dp, progress stroke 12 dp, the large list transform.
- Google says to design first for a small round screen of 204 to 216 dp and to check dense layouts at 192 dp with large
  fonts [S15].
- The 48 dp minimum touch target [W:InteractiveComponentSize.kt] is 96 px. figOS checks it on every screen
  (AGENTS.md, Rules, 5: the layout checks). Rows are 52 dp (104 px) where a component allows it.
- Compute percentage margins from 466 px directly.
- The panel is about 377 ppi, so 1 px ≈ 0.067 mm and 1 dp ≈ 0.135 mm. A board with a smaller panel draws the same 466 px
  reference coordinates scaled (design/os/multi-size.md).

---

## 1. Layout on round screens

### 1.1 Screen padding
- Wear's `ScreenScaffold` pads content 5.2 % of the width at the sides and 10 % of the height at top and bottom, each
  rounded up to a whole dp, with a general edge padding of 2 dp [W:Padding.kt]. On 466 px that is 26 px and 48 px.
- The first list item keeps 23 % of the height above it when it is a Button or Card, and 13 % when it is a ListHeader or
  CompactButton [W:Padding.kt, W:Button.kt, W:ListHeader.kt].
- The space between an EdgeButton and list content is 16 dp (`EdgeButtonSpacing`), at least 3 dp [W:ScreenScaffold.kt].
- Google's guidance is to express margins as percentages. A screen that does not scroll has top, middle and bottom
  sections; the top and bottom are inset and the middle uses the full width [S16].
- figOS tokens for space inside and between elements (`fig_theme.h`, Material 3's 4 dp scale):

| Token | px | dp |
| --- | --- | --- |
| `FIG_SPACE_XXS` | 4 | 2 |
| `FIG_SPACE_XS` | 8 | 4 |
| `FIG_SPACE_S` | 12 | 6 |
| `FIG_SPACE_M` | 16 | 8 |
| `FIG_SPACE_L` | 24 | 12 |
| `FIG_SPACE_XL` | 32 | 16 |
| `FIG_SPACE_XXL` | 48 | 24 |
| `FIG_PAD_CHIP` | 8 (`FIG_SPACE_XS`) | small containers (a badge, a chip): label to edge |
| `FIG_PAD_BUTTON` | 16 (`FIG_SPACE_M`) | buttons and cards |
| `FIG_PAD_SCREEN` | 24 (`FIG_SPACE_L`) | content to the screen's safe edge |

- A container's content keeps at least its `FIG_PAD_*` from every edge. Spacing literals are not allowed in apps.

### 1.2 Tiles (ProtoLayout M3 `primaryLayout`)
- Header: 3 dp top margin, 6 dp bottom margin (4 dp on small screens), side margins 14.5 % of the width, header icon
  24 dp [P:PrimaryLayout.kt].
- Main slot side margins depend on the layout: 3, 5.2, 7.1, 8.3, 10, 12, 14, 15.5 or 16.64 % of the width. With an
  EdgeButton the bottom margin is 10 to 19.6 % [P:PrimaryLayoutMargins.kt]. With a title and an EdgeButton the default
  side margin is 7.1 %; without a title it is 12 %.
- The bottom slot has a 4 dp top margin when it is an EdgeButton. Otherwise it has a 6 dp top margin, a 5.2 % bottom
  margin and 26 % side margins. A footer label has 16.64 % side margins [P:PrimaryLayout.kt].
- figOS draws this layout around an app's tile: the title slot under TimeText and the bottom EdgeButton (Small). The app
  draws the main slot, y 110 to 340 (`fig_tile_t`, AGENTS.md "Tiles").

### 1.3 Lists: TransformingLazyColumn
Items shrink and fade as they approach the top and bottom edges [S7]. The defaults come from
`ResponsiveTransformationSpec` [W:lazy/ResponsiveTransformationSpec.kt]:

| Parameter | small (192 dp) | large (240 dp) |
|---|---|---|
| minElementHeightFraction | 0.2 | 0.15 |
| maxElementHeightFraction | 0.6 | 0.45 |
| minTransitionAreaHeightFraction | 0.35 | 0.4 |
| maxTransitionAreaHeightFraction | 0.55 | 0.6 |
| easing | cubic-bezier(0.3, 0, 0.7, 1) | same |
| container alpha at the edge | 0.5 | 0.5 |
| content alpha at the edge | 0.5 | 0.5 |
| scale at the edge | 0.7 | 0.6 |

- The spec is interpolated linearly between the two presets by screen size. Reduce-motion turns it off.
- An item's height, as a fraction of the viewport, sets the depth of its transition area. Inside it the scale and both
  alphas move from their edge values to 1, shaped by the easing [W:lazy/TransformationSpec.kt].
- The item's height is multiplied by the scale; the container is scaled about its centre and moved up by
  h·(1 − scale)/2; its shape is outlined again at the new height, so a pill keeps its corner radius as it shrinks
  [W:lazy/BackgroundPainter.kt].
- At 233 dp the interpolation is 0.85 of the way from small to large: a scale of about 0.615 at the edge.
- In figOS the list is `fig_list_t` (`fig_list.h`), with buttons 414 px wide and corner radius 52.

### 1.4 ScalingLazyColumn and rotary input
- Rotary input works by default in `ScalingLazyColumn`, `TransformingLazyColumn` and `Picker` inside
  `AppScaffold`/`ScreenScaffold`. Snap is `ScalingLazyColumnDefaults.snapFlingBehavior` [S12].
- AlertDialog uses `scalingParams(minTransitionArea = 0.2f)` and a list spec with `minTransitionAreaHeightFraction = 0.14f`
  [W:AlertDialog.kt].
- In figOS, lists and every toolkit control take the knob without app code (`fig_hw.h`, `fig_rotary_offer`; §6).

### 1.5 EdgeButton
The EdgeButton has a flat top and a bottom that follows the round display [S7]. Geometry [W:EdgeButton.kt]:
- Heights: ExtraSmall 46 dp, Small 56 dp, Medium 70 dp, Large 96 dp. Icon sizes 24, 32, 32, 36 dp.
- Vertical padding 3 dp above and below. Content padding 6 dp at the top and 8 dp at the bottom.
- Shape: half a rounded rectangle on top of half an ellipse. The ellipse is 58 dp tall at ExtraSmall and grows 1.42 dp per
  extra dp of height. Its sides sit 20 dp in from the screen edge.
- While a list scrolls into it the button shrinks. The container fades out between 30 and 4 dp of height and the content
  between 38 and 30 dp.
- The label is `labelMedium`.
- figOS: `FIG_EDGE_ACTION_H` (112 px, Small) for a screen's `.edge_action`, `FIG_EDGE_M` (140 px, Medium) for the stacked
  form, `FIG_EDGE_ICON` (48 px) beside a label and `FIG_EDGE_ICON_ALONE` (64 px) alone (`fig_widgets.h`, `fig_nav.h`).

### 1.6 TimeText
- Text follows the top arc. The default sweep cap is 70°, the angular padding 4 dp [W:TimeText.kt].
- Style `arcMedium` in `onBackground` at HCT tone 80 [W:TimeText.kt].
- Arc text tracks differently on top and bottom arcs (arcMedium: 0.6 sp on top, 1.4 sp at the bottom).
- figOS: `FIG_TYPE_ARC_MEDIUM` in the role `timeText` (#C6C6C6, the same in every scheme). An app shows TimeText only
  when it is time-related (design/round-shell/top-bar-pattern.md).

### 1.7 Scroll indicator [W:ScrollIndicator.kt]
- Thumb 30 to 70 % of the track; it shrinks 10 % during overscroll.
- Width 6 dp on large screens and 5 dp on small ones, gap 3 dp, edge padding 2 dp, track 50 dp.
- Position animation: tween(500 ms, cubic-bezier(0, 0, 0, 1)).
- figOS: `fig_scroll_indicator` (`fig_widgets.h`); lists draw their own.

### 1.8 Page indicator [W:PageIndicator.kt]
- Dot 6 dp, spacing 4 dp, background radius 3 dp. End dots shrink to 0.66. At most 6 show.
- A horizontal pager's indicator sits at 6 o'clock, a vertical pager's at 3 o'clock.
- figOS: `fig_page_indicator`.

### 1.9 Moving between screens
- Wear OS 6 (API 36) navigates with `PredictiveBackNavHost`, which `SwipeDismissableNavHost` calls when the SDK is newer
  than Vanilla Ice Cream [N:SwipeDismissableNavHost.kt l.138].
- Push: the incoming screen slides in from +W/2 (spring 300 / 0.8), scales from 0.8 to 1 (500 / 1) and fades in
  (1500 / 1); the outgoing screen scales to 0.85 (150 / 1), slides to −W/2 (200 / 0.8) and fades to 0.6 (1400 / 1).
- Back is linear in the gesture's progress p: the outgoing screen moves to x = p·W and scales from 1 to 0.8; the incoming
  screen moves from −W/2 to 0, scales from 0.8 to 1 and fades from 0.5 to 1. Release springs with no bounce at medium
  stiffness [N:PredictiveBackNavHost.kt l.299-319].
- Dialogs keep `SwipeToDismissBox` [F:BasicSwipeToDismissBox.kt l.185-245, 637-642]: a swipe right dismisses past 50 % of the
  width; the dialog scales from 1 to 0.7 with its right edge pinned, clipped to a circle, under a background scrim of
  min(p/2, 0.3); once decided it slides off; the screen underneath has a scrim of 0.5·(1 − p); release is tween(200 ms,
  LinearOutSlowIn). Its left-edge zone inside horizontal scrollers is 30 dp.
- figOS implements these in `nav.c` (`fig_nav.h`). Its left edge band for back is 32 px.

---

## 2. Components

Colour names are the roles in §4. Wear values are from source.

### 2.1 Buttons
| Component | Height | Shape | Padding, icon | Type | Colours | Source |
|---|---|---|---|---|---|---|
| Button (filled) | 52 dp | 26 dp (pill) | 14 dp horizontal, 6 dp vertical; icon 26 dp (large 32, extra-large 36; start padding 12/8 dp); icon to label 6 dp | `labelMedium`; secondary `labelSmall` at 80 % | `primary` / `onPrimary`; variant `primaryContainer` / `onPrimaryContainer` | W:tokens/FilledButtonTokens.kt |
| FilledTonal, Outlined | 52 dp | 26 dp | same | same | tonal `surfaceContainer`; outlined transparent with an `outline` border | W:tokens/FilledTonalButtonTokens.kt, OutlinedButtonTokens.kt |
| ChildButton | 52 dp | 26 dp | icon 24 dp (large 32) | `labelMedium` / `labelSmall` | no container; icon `primary`, label `onSurface`, secondary `onSurfaceVariant` | W:tokens/ChildButtonTokens.kt |
| CompactButton | 48 dp token with 8 dp tap padding, about 32 dp visible | 18 dp | 12 dp horizontal; icon 20 dp; icon-only width 52 dp, icon 24 dp | `labelSmall` | as Button | W:tokens/CompactButtonTokens.kt |
| IconButton | 32 / 48 / 52 / 60 dp | full; morphs to 8 dp on press | icon 24 / 26 / 32 dp | | content `primary` | W:tokens/IconButtonTokens.kt |
| TextButton | 48 / 52 / 60 dp | full; morphs to 8 dp on press | | `labelMedium` | `onSurface` | W:tokens/TextButtonTokens.kt |
| EdgeButton | 46 / 56 / 70 / 96 dp | §1.5 | | `labelMedium` | as Button | W:EdgeButton.kt |
| ButtonGroup | | | the pressed button grows 24 dp; spacing 4 dp; full-width padding 5.2 % | | | W:ButtonGroup.kt |

- Disabled: container `onSurface` at 12 %, content `onSurface` at 38 % [W:tokens/FilledButtonTokens.kt]. figOS:
  `FIG_STATE_DISABLED` (0.38) for the content.
- Pressed: the content colour over the container at 10 %. figOS: `FIG_STATE_PRESSED` (0.10), as
  `fig_rrect(…, on, a * FIG_STATE_PRESSED)`.
- Press uses the fast spatial spring made faster (`faster(200)`); release uses the slow spatial spring
  [W:IconButton.kt, W:TextButton.kt]. figOS: `fig_spring_faster(FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 200)`.
- figOS: `fig_button_t` with `FIG_BTN_FILLED`, `FIG_BTN_TONAL`, `FIG_BTN_CONTAINER`; `fig_compact_button`.

### 2.2 Cards [W:tokens/CardTokens.kt]
- Corner 26 dp, minimum height 64 dp, padding 12 dp, container `surfaceContainer`.
- Title `titleMedium` in `onSurface`, content `bodyLarge` in `onSurfaceVariant`, subtitle `labelMedium` in `tertiary`, time
  `bodyMedium` in `onSurfaceVariant`.
- AppCard: app image 18 dp, app name `titleSmall`, spacers 2, 4 and 6 dp, image bottom padding 12 dp.

### 2.3 ListHeader [W:tokens/ListHeaderTokens.kt]
- Height 48 dp, `titleMedium`, `onBackground`. Padding 16 dp top, 12 dp bottom (8 dp for a sub-header), 14 dp at the
  sides.
- figOS: `fig_list_header`, `fig_list_subheader`.

### 2.4 Toggle rows
| Item | Spec | Source |
|---|---|---|
| Row | min height 52 dp; padding 14 dp horizontal, 8 dp vertical; corner 26 dp; label `labelMedium`, secondary `labelSmall`; control spacing 6 dp | W:SwitchButton.kt, CheckboxButton.kt, RadioButton.kt |
| Colours | unchecked `surfaceContainer` / `onSurface`; checked `primaryContainer` / `onPrimaryContainer` | W:tokens/SwitchButtonTokens.kt |
| Switch | 32 × 24 dp; track border 2 dp; thumb radius 6 dp off, 9 dp on; on: track `primary`, thumb `primaryContainer`; off: track `surfaceContainer` with an `outline` border and thumb | W:SwitchButton.kt |
| Checkbox | 24 dp area, 18 dp box, 2 dp stroke, 2 dp corner | W:CheckboxButton.kt |
| Radio | 24 dp | W:RadioButton.kt |

- figOS: `fig_switch`; list rows with `FIG_TRAIL_*`. A whole row is one target.

### 2.5 Slider and Stepper
- Slider [W:Slider.kt]: height 52 dp; −/+ controls 48 dp with 24 dp icons; bar 12 dp, the unselected part 4 dp; container
  `surfaceContainer`, selected bar `primary`, separators `primaryContainer`.
- Stepper [W:Stepper.kt]: buttons 60 × 48 dp with 24 dp icons; vertical weights 0.35 / 0.30 / 0.35; spacing 8 dp.
- figOS: `fig_slider`, `fig_stepper` (`fig_widgets.h`). A new slider is the pill (`fig_pill.h`, design/round-shell/slider.md),
  whose fill is `primary` / `onPrimary` and whose rest is `pillRest` / `onPillRest`.

### 2.6 Progress indicators
- CircularProgressIndicator: stroke 12 dp on large screens (8 dp small), starting at 12 o'clock; indeterminate 24 dp
  diameter, 3 dp stroke [W:CircularProgressIndicator.kt].
- ArcProgressIndicator: sweep 65° to 115°, stroke 6 dp, diameter 81.24 % of the screen, cycle 2000 ms [W:ArcProgressIndicator.kt].
- LevelIndicator: sweep 72°, stroke 6 dp [W:LevelIndicator.kt]. figOS: `fig_level_indicator`.
- An unfilled track in figOS is the role `track` (#303030).

### 2.7 Dialogs
- Base [W:Dialog.kt]: the screen behind scales to 0.85; the dialog scales from 1.25 to 1; alpha on the effects springs
  made 50 % faster; no system dim or blur.
- AlertDialog [W:AlertDialog.kt]:
  - Title `titleMedium`, at most 3 lines, side padding 12 % of the width. Message `bodyMedium`, side padding 4.16 %.
  - Icon top padding 1.2 % of the height. Without an EdgeButton the bottom padding is 36.46 %.
  - Confirm and dismiss sit side by side: confirm 63 × 54 dp, dismiss 60 dp in a 61 dp box, gap 3 % of the width.
  - Fixed layout: padding 10 % at top and bottom (1.2 % at the top with an icon) and 5.2 % at the sides; icon, title and
    text centred in the space above; the button row (a 12 dp spacer and 61 dp) pinned to the bottom padding. At 233 dp:
    text block y 24 to 132 dp, button row y 148 to 209 dp, dismiss at (54, 149) dp, confirm at (121, 151.5) dp.
  - Spacing: icon to title 4 dp, title to message 4 dp, before an EdgeButton 4 dp (16 dp with no text), above the button
    pair 12 dp.
  - figOS: `fig_alert_open` (`fig_dialog.h`), drawn in `ui/dialog.c` from these values.
- ConfirmationDialog [W:ConfirmationDialog.kt]: 4000 ms; icon 52 dp (small 36 dp); success morphs on spring(0.55, 800)
  with the icon starting at −45°; failure wobbles through −8, −15 and 0 px. figOS: `fig_confirm_show`, with
  `FIG_SFX_SUCCESS` or `FIG_SFX_FAILURE`.

### 2.8 Picker and TimePicker
- Picker fades the top and bottom thirds (`gradientRatio` 0.33) [W:Picker.kt].
- TimePicker digits `numeralMedium` on large screens, labels `titleLarge`; selected digits `onBackground`, unselected
  `secondaryDim`; the confirm button `primaryDim` / `onPrimary` [W:tokens/TimePickerTokens.kt].
- figOS sets times on the twin wheels (`fig_wheels_t`, design/round-shell/circular/circular.md §3).

### 2.9 Placeholder [W:Placeholder.kt]
- Shimmer sweep 800 ms, then a 2000 ms gap; wipe-off 300 ms; the placeholder fill is a colour at 10 % alpha.

---

## 3. Typography

### 3.1 Type roles (`fig_text.h`)
The roles are generated from `tools/fonts/build-fonts.py` (`ROLES`), which copies Wear's type scale
[W:tokens/TypeScaleTokens.kt]. Each role is a static instance of Google Sans Flex with every axis pinned: ROND 100,
slnt 0, opsz equal to the size in sp. Numeral roles use tabular figures. A `fig_text_style_t` holds the font, the size,
the line height and the tracking, in px.

| Token | Wear role | Size sp | Line sp | wght | wdth | Tracking sp | Size px | Line px |
|---|---|---|---|---|---|---|---|---|
| `FIG_TYPE_ARC_LARGE` / `_BOTTOM` | arcLarge | 18 | 22 | 599 | 100 | top 0.4 / bottom 1.6 | 36 | 44 |
| `FIG_TYPE_ARC_MEDIUM` / `_BOTTOM` | arcMedium | 15 | 18 | 599 | 100 | 0.6 / 1.4 | 30 | 36 |
| `FIG_TYPE_ARC_SMALL` / `_BOTTOM` | arcSmall | 14 | 16 | 560 | 100 | 0.6 / 1.4 | 28 | 32 |
| `FIG_TYPE_DISPLAY_LARGE` | displayLarge | 40 | 44 | 500 | 110 | 0.2 | 80 | 88 |
| `FIG_TYPE_DISPLAY_MEDIUM` | displayMedium | 30 | 34 | 520 | 110 | 0.2 | 60 | 68 |
| `FIG_TYPE_DISPLAY_SMALL` | displaySmall | 24 | 26 | 550 | 110 | 0.2 | 48 | 52 |
| `FIG_TYPE_TITLE_LARGE` | titleLarge | 18 | 20 | 500 | 110 | 0.2 | 36 | 40 |
| `FIG_TYPE_TITLE_MEDIUM` | titleMedium | 16 | 18 | 550 | 110 | 0.4 | 32 | 36 |
| `FIG_TYPE_TITLE_SMALL` | titleSmall | 14 | 16 | 550 | 110 | 0.4 | 28 | 32 |
| `FIG_TYPE_LABEL_LARGE` | labelLarge | 20 | 22 | 500 | 110 | 0.4 | 40 | 44 |
| `FIG_TYPE_LABEL_MEDIUM` | labelMedium | 15 | 18 | 500 | 110 | 0.4 | 30 | 36 |
| `FIG_TYPE_LABEL_SMALL` | labelSmall | 13 | 16 | 500 | 110 | 0.4 | 26 | 32 |
| `FIG_TYPE_BODY_LARGE` / `_PROMINENT` | bodyLarge | 16 | 18 | 450 / 650 | 110 | 0.4 | 32 | 36 |
| `FIG_TYPE_BODY_MEDIUM` / `_PROMINENT` | bodyMedium | 14 | 16 | 450 / 650 | 110 | 0.4 | 28 | 32 |
| `FIG_TYPE_BODY_SMALL` / `_PROMINENT` | bodySmall | 12 | 14 | 500 / 700 | 110 | 0.4 | 24 | 28 |
| `FIG_TYPE_BODY_EXTRA_SMALL` / `_PROMINENT` | bodyExtraSmall | 10 | 12 | 500 / 700 | 104 | 0.2 | 20 | 24 |
| `FIG_TYPE_NUMERAL_EXTRA_LARGE` / `_PROMINENT` | numeralExtraLarge | 60 | 60 | 560 / 760 | 110 | 0 | 120 | 120 |
| `FIG_TYPE_NUMERAL_LARGE` / `_PROMINENT` | numeralLarge | 50 | 50 | 580 / 780 | 110 | 0 | 100 | 100 |
| `FIG_TYPE_NUMERAL_MEDIUM` / `_PROMINENT` | numeralMedium | 40 | 40 | 580 / 780 | 100 | 0 | 80 | 80 |
| `FIG_TYPE_NUMERAL_SMALL` / `_PROMINENT` | numeralSmall | 30 | 30 | 550 / 750 | 100 | 0 | 60 | 60 |
| `FIG_TYPE_NUMERAL_EXTRA_SMALL` / `_PROMINENT` | numeralExtraSmall | 24 | 24 | 550 / 750 | 100 | 0 | 48 | 48 |

figOS adds roles that Wear does not have:

| Token | Use | Size px | wght | wdth | Notes |
|---|---|---|---|---|---|
| `FIG_TYPE_NUMERAL_DISPLAY` | the circular controls' large numerals | 96 | 580 | 100 | proportional figures, opsz 96 (its px size), scaled with `fig_text_scaled` |
| `FIG_TYPE_FACE_MODULAR` | the Modular face's time | 134 | 540 | 100 | tracking −0.5 sp, ROND 0 |
| `FIG_TYPE_FACE_BOLD` | the Bold face's time | 172 | 760 | 100 | tracking −2 sp, ROND 100 |
| `FIG_TYPE_FACE_COMPANION` | the Companion face's time | 118 | 520 | 100 | tracking −0.5 sp, ROND 50 |
| `FIG_TYPE_FACE_CARD` | the Card face's time | 104 | 520 | 100 | tracking −0.5 sp, ROND 0 |

- The full names of the paired tokens are `FIG_TYPE_ARC_LARGE_BOTTOM`, `FIG_TYPE_ARC_MEDIUM_BOTTOM`,
  `FIG_TYPE_ARC_SMALL_BOTTOM`, `FIG_TYPE_BODY_LARGE_PROMINENT`, `FIG_TYPE_BODY_MEDIUM_PROMINENT`,
  `FIG_TYPE_BODY_SMALL_PROMINENT`, `FIG_TYPE_BODY_EXTRA_SMALL_PROMINENT`, `FIG_TYPE_NUMERAL_EXTRA_LARGE_PROMINENT`,
  `FIG_TYPE_NUMERAL_LARGE_PROMINENT`, `FIG_TYPE_NUMERAL_MEDIUM_PROMINENT`, `FIG_TYPE_NUMERAL_SMALL_PROMINENT` and
  `FIG_TYPE_NUMERAL_EXTRA_SMALL_PROMINENT`.
- The face roles hold only digits, the colon, the hyphen and the space, so each costs a few KB of flash.
- Use the arc roles for curved text: the plain token on the top arc and the `_BOTTOM` token on the bottom arc.
- Buttons use `FIG_TYPE_LABEL_MEDIUM` and `FIG_TYPE_LABEL_SMALL`. Large numbers use `FIG_TYPE_NUMERAL_LARGE`.
- Wrapped and aligned text uses `fig_text_align_t`: `FIG_TEXT_LEFT`, `FIG_TEXT_CENTER`, `FIG_TEXT_RIGHT`.
- Sizes are em sizes, as Android's sp. The baseline is placed as Compose places it (`LineHeightStyle.Alignment.Proportional`).
  Tracking is Android's letterSpacing, half before and half after each character.

### 3.2 Fonts
- **Google Sans Flex** (OFL, Google Fonts), `GoogleSansFlex[ROND,opsz,slnt,wdth,wght].ttf`, with axes ROND 0 to 100,
  opsz 1 to 144, slnt −10 to 0, wdth 25 to 151, wght 1 to 1000 [S13]. Its ranges cover every Wear token (wdth 100 to 110,
  wght 450 to 780). The build pins it at a commit of google/fonts and checks its hash.
- ROND 100 is a figOS choice. Wear OS 6 brought more rounded fonts [S18]; which font and ROND value the Pixel Watch system
  UI uses has no primary source.
- The Wear Compose library itself names Roboto Flex (`TypefaceTokens.Brand` and `.Plain` are `DeviceFontFamilyName("roboto-flex")`)
  [W:tokens/TypefaceTokens.kt].
- **Monaspace Neon** (OFL) is the code face (`fig_text_mono`) and the fallback for characters Google Sans Flex lacks, such
  as ✓.

---

## 4. Colour

### 4.1 The model
- Wear uses only a dark theme on black [S9]. Colour pairs keep at least 3:1 contrast [S10].
- Each Wear watch face defines seed colours; an algorithm builds tonal palettes and places tones into roles [S9].
- figOS gives each app one seed (`fig_app_t.seed`) and a fixed scheme for it (`fig_theme_for_seed`). The scheme is
  material-color-utilities 0.4.0, `DynamicScheme(TONAL_SPOT, dark, contrast 0, platform 'watch', spec 2025)`, with
  primary at the seed's hue and chroma 12, secondary and the neutrals at the seed's hue and chroma 4, tertiary at the hue
  of #FFB020 and chroma 36, and error at hue 25, chroma 84. errorDim is errorContainer's hue and chroma at tone 68. The
  schemes are generated off the device and shipped as tables (`core/theme.c`).
- A screen gets its app's scheme through `fig_theme()` (`fig_nav.h`), called inside a draw callback.
- The background is black. Draw nothing for it.
- Only an app's own art carries strong colour. The roles are muted on purpose.

### 4.2 Shipped seeds
- The schemes exist for these seeds: 0x8858F8 (the system's by default: it takes the watch face's colour), 0xD97757, 0xF3AE07, 0x9BC2E5, 0xFACD35, 0xE52B3F, 0xFA674F,
  0x8AD7A7, 0xFFB0CF, and two greys (0xF4F4F6, 0xFFFFFF).
- Any other seed gets the shipped scheme nearest in hue. A grey seed gets the greyest.
- In a warm seed's scheme (red, orange or yellow) the roles `primaryContainer`, `surfaceContainerLow`, `surfaceContainer`,
  `surfaceContainerHigh`, `onSurface`, `onSurfaceVariant`, `outline`, `outlineVariant` and `secondaryDim` are plain grey.
  At those dark tones a warm hue reads as brown on the panel.
- `FIG_SEED_VIVID` (`.seed = 0xFA674F | FIG_SEED_VIVID`) selects the seed's vivid scheme: Material's TonalSpot (dark,
  watch), whose containers carry the seed's hue. The OS's chrome over the app's screens (EdgeButton, top bar, blind,
  dialogs) takes it too. No shipped app uses it.

### 4.3 Roles (`fig_theme_t`)

| Role | Meaning (Wear [S10]) | Use in figOS |
| --- | --- | --- |
| `primary` | the most important actions | filled buttons, the pill's fill, a ring's fill, the selected item |
| `onPrimary` | content on `primary` | |
| `primaryDim` | distinct from primary, not urgent | a dialog's confirm button |
| `primaryContainer` | selected or ongoing states | a checked row, a tonal fill |
| `onPrimaryContainer` | content on `primaryContainer` | |
| `secondaryDim` | unselected picker digits | |
| `tertiary` | badges and special accents | a status that needs the user ("Time not set") |
| `onTertiary` | content on `tertiary` | a badge's count |
| `surfaceContainerLow` | expanded or non-interactive cards | |
| `surfaceContainer` | the default container | |
| `surfaceContainerHigh` | high-emphasis containers | the top bar's capsule |
| `onSurface` | text and icons on surfaces | |
| `onSurfaceVariant` | secondary text | a top bar status |
| `outline` | borders | an outlined button |
| `outlineVariant` | hairlines | |
| `error` | remove or dismiss actions | a low battery |
| `onError` | content on `error` | |
| `errorContainer` | an error's container | |
| `onErrorContainer` | content on `errorContainer` | |
| `errorDim` | high-priority errors, stop buttons | |
| `onBackground` | text on the black background | |
| `seed` | the seed itself; not a role | an avatar's fill |
| `timeText` | TimeText (#C6C6C6, onBackground at tone 80, every scheme) | |
| `track` | an unfilled track (#303030, every scheme) | indicators |
| `pillRest`, `onPillRest` | the pill slider's rest and its content | `surfaceContainerHigh` and `onSurface` in the neutral schemes; in a vivid scheme HCT (seed hue + 180, chroma 14, tone 22) with content (chroma 10, tone 82) |

Semantic roles, the same in every scheme (HCT on dark: the colour at tone 80, content on it at 20, its container at 30,
content on the container at 90). Use them when the colour means something, never as decoration.

| Roles | Hue, chroma | Meaning |
| --- | --- | --- |
| `success`, `onSuccess`, `successContainer`, `onSuccessContainer` | 145, 40 | level, done, connected |
| `warning`, `onWarning`, `warningContainer`, `onWarningContainer` | 80, 52 | low, soon |
| `info`, `onInfo`, `infoContainer`, `onInfoContainer` | 250, 36 | a neutral notice |

The day's activity, the same in every scheme, at full strength: `ringMove` (#FF1254, calories), `ringExercise` (#92E82A),
`ringStand` (#1EEAEF). A ring's track is its colour dimmed to `FIG_RING_TRACK`. Only for these three counts.

The seed's flat tones, for controls drawn as flat shapes on black (the circular controls). Each is HCT of the seed's hue at
a fixed chroma and tone. In the neutral schemes the first five keep a third of their chroma, and in a warm seed's
neutral scheme they are grey.

| Role | Tone | Chroma | Use |
| --- | --- | --- | --- |
| `toneField` | 11 | 4 | a field-like background |
| `toneBand` | 14 | 10 | the thermostat's ruler band |
| `toneKnob` | 22 | 14 | the thermostat's knob |
| `toneKnobHi` | 28 | 16 | a knob while held; the mode dial's items |
| `toneGhost` | 23 | 14 | a value ghosted behind the current one |
| `toneTick` | 62 | 10 | fine ticks |
| `vivid` | 64 | 72 | the seed at full strength: one mark or indicator |

### 4.4 Colour fields (`fig_field_t`)
- A screen whose look depends on one flat colour sets `fig_screen_t.field` to a `FIG_FIELD_*` id. The OS fills the glass
  with it under `.draw` and draws the top bar's capsule in the field's `bar` and `barInk`.
- `fig_field(id)` returns the field's colours, resolved over the theme of the screen being drawn. Call it inside a draw
  callback. `fig_field(FIG_FIELD_NONE)` is black with the theme's roles and the seed's tones.
- Ids: `FIG_FIELD_NONE` (black, the default), `FIG_FIELD_HEAT` (a flat yellow), `FIG_FIELD_DOT` (a flat orange round a black
  disc), `FIG_FIELD_RING` (a warm grey), `FIG_FIELD_PAD` (a cream page), `FIG_FIELD_LIGHT` (a light page), and
  `FIG_FIELD_COUNT`. design/round-shell/circular/circular.md lists each field's colours and the control it was made for.
- Fields of `fig_field_t`: `field` (the glass), `band`, `lower` (a band across the field and the field below it), `knob`,
  `knobHi`, `ghost`, `tick`, `vivid`, `disc` (a disc set in the field), `boxFill` (a box cut through the page), the theme's
  roles as they read on the field (`primary`, `onPrimary`, `onSurface`, `onSurfaceVariant`, `outlineVariant`,
  `surfaceContainerLow`, `pillRest`, `onPillRest`), and `bar`, `barInk`, `status` (the top bar's capsule, its ink, and a
  line of status under a control).
- A light field costs AMOLED power that black does not. Use one only where the screen's look depends on it.

### 4.5 The panel
The panel takes 16-bit colour, and the frame is dithered to RGB565 on the way out. The vivid schemes, the seed tones
and the colour fields are sent as the input whose dithered mean is closest to their value, and a value within 3 levels of
a level the panel shows without dither is sent as that level, so a flat area has no grain (`fig__panel_true`, `theme.c`).
`figos check` fails a flat grey that carries a tint (AGENTS.md, Rules, 4: the colour checks).

---

## 5. Shape, motion and sound

### 5.1 Corner radii [W:tokens/ShapeTokens.kt]
figOS has tokens for the radii its toolkit draws (`fig_theme.h`). ExtraSmall and ExtraLarge have none: nothing in
the toolkit uses them.

| Wear token | dp | px | figOS token | Used by |
| --- | --- | --- | --- | --- |
| ExtraSmall | 4 | 8 | | bundled cards |
| Small | 8 | 16 | `FIG_RADIUS_S` | pressed IconButton, TextButton; a pressed quick-settings tile |
| Medium | 18 | 36 | `FIG_RADIUS_M` | CompactButton; a figOS card, a dialog's square button |
| Large | 26 | 52 | `FIG_RADIUS_L` | Button, Card, Slider, toggle rows, list buttons (a list item's `r0`) |
| ExtraLarge | 36 | 72 | | |
| Full | 50 % | | `FIG_RADIUS_FULL(h)` | IconButton, TextButton; any stadium or circle |

### 5.2 Shape morphing
- Containers round or sharpen their corners for button states and lists [S6]. Buttons may change shape and size, for
  example between play and pause [S7].
- Compose interpolates the corner size between two shapes (`AnimatedRoundedCornerShape`) or morphs two `RoundedPolygon`
  shapes (`AnimatedMorphShape`) [W:AnimatedCornerShape.kt].
- ButtonGroup grows the pressed button by 24 dp and its neighbours give up the space [W:ButtonGroup.kt].

### 5.3 Springs (`fig_spring.h`)
Spatial springs move position, size and shape and may overshoot. Effects springs change colour and alpha and never
overshoot. Wear's default scheme is standard; expressive is recommended for prominent elements [W:MotionScheme.kt].
figOS solves each spring in closed form per step, so it lands in the same place whatever the frame times were.

| Token | Stiffness | Damping | Use |
| --- | --- | --- | --- |
| `FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL` | 350 | 0.75 | most moves; a control springing to its detent |
| `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL` | 800 | 0.70 | small, quick moves; a pop |
| `FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL` | 200 | 0.80 | long moves |
| `FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL` | 500 | 1.0 | moves with no overshoot (a zoom) |
| `FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL` | 1400 | 1.0 | |
| `FIG_SPRING_WEAR_STANDARD_SLOW_SPATIAL` | 260 | 1.0 | |
| `FIG_SPRING_WEAR_DEFAULT_EFFECTS` | 500 | 1.0 | fades and colour |
| `FIG_SPRING_WEAR_FAST_EFFECTS` | 1400 | 1.0 | press highlights |
| `FIG_SPRING_WEAR_SLOW_EFFECTS` | 260 | 1.0 | slow fades; the face's digit roll |
| `FIG_SPRING_M3_EXPRESSIVE_DEFAULT_SPATIAL` | 380 | 0.8 | phone Material 3, reference only [S2] |
| `FIG_SPRING_M3_EXPRESSIVE_FAST_SPATIAL` | 800 | 0.6 | reference only |
| `FIG_SPRING_M3_EXPRESSIVE_SLOW_SPATIAL` | 200 | 0.8 | reference only |
| `FIG_SPRING_M3_EXPRESSIVE_DEFAULT_EFFECTS` | 1600 | 1.0 | reference only |
| `FIG_SPRING_M3_EXPRESSIVE_FAST_EFFECTS` | 3800 | 1.0 | reference only |
| `FIG_SPRING_M3_EXPRESSIVE_SLOW_EFFECTS` | 800 | 1.0 | reference only |

- Compose's spring constants are there too: `FIG_SPRING_STIFFNESS_HIGH` (10000), `_MEDIUM` (1500), `_MEDIUM_LOW` (400),
  `_LOW` (200), `_VERY_LOW` (50); `FIG_SPRING_DAMPING_HIGH_BOUNCY` (0.2), `_MEDIUM_BOUNCY` (0.5), `_LOW_BOUNCY` (0.75),
  `_NO_BOUNCY` (1.0).
- `fig_spring_faster(spec, k)` adds stiffness the way Wear's buttons do (`faster(200)`).
- Apps use the `FIG_SPRING_WEAR_*` specs; the lint warns on a literal spec.
- A critically damped spring at stiffness 500 settles in about 0.21 s, at 1400 in about 0.12 s and at 260 in about 0.29 s
  (4.6/√k). `fig_spring_settle_seconds` computes it for any spec.
- Wear's durations, for reference [W:tokens/MotionTokens.kt]: short 50 to 200 ms, medium 250 to 400 ms, long 450 to
  600 ms, extra long 700 to 1000 ms, in 50 ms steps within each group. Easings: Standard (0.2, 0, 0, 1), StandardAccelerate
  (0.3, 0, 1, 1), StandardDecelerate (0, 0, 0, 1), EmphasizedAccelerate (0.3, 0, 0.8, 0.15), EmphasizedDecelerate (0.05,
  0.7, 0.1, 1).

### 5.4 Haptics and sound (`fig_audio.h`)
The boards have no vibration motor. figOS plays a sound where Wear plays a haptic.

| Interaction | Wear haptic | figOS |
| --- | --- | --- |
| Switch, checkbox | ToggleOn / ToggleOff | `FIG_SFX_CLICK` |
| Radio | ContextClick | `FIG_SFX_CLICK` |
| Slider, stepper step; a control's detent | SegmentFrequentTick | `FIG_SFX_CLICK`, at most one every 40 ms in the circular controls |
| Success | Confirm | `FIG_SFX_SUCCESS` |
| Failure | Reject | `FIG_SFX_FAILURE` |
| Start of a task | | `FIG_SFX_START` |
| Armed (the talk bar's cancel is under the finger) | | `FIG_SFX_ARMED`, a 20 ms tick at 1800 Hz |
| A notification | | `FIG_SFX_NOTIFY` |
| An alarm | | `FIG_SFX_ALARM`, louder each time with `fig_sfx_gain` |

Sources for the haptics: W:SwitchButton.kt, CheckboxButton.kt, RadioButton.kt, Slider.kt, Stepper.kt,
ConfirmationDialog.kt. On a board with no speaker the sounds are silent and the LEDs and the screen are the feedback.

---

## 6. Gestures and navigation

| Wear behaviour | Source | figOS |
| --- | --- | --- |
| Back is a swipe right | §1.9 | back from the left edge band (32 px in from the round edge) always, and from anywhere under `FIG_SWIPE_BACK` (design/round-shell/nav-model.md §1) |
| Vertical lists with edge scaling | §1.3 | `fig_list_t` |
| Horizontal pagers with a curved indicator at 6 o'clock | §1.8 | Timer's pages, the home pages |
| Long press | W:Button.kt | 0.5 s on the face opens the picker; the top button's hold is 360 ms; the bottom button's hold (500 ms) opens the power menu |
| Rotary input from a crown or bezel; lists, Picker and TLC take it by default; custom controls take it with focus | S12 | the knob on boards that have one (`FIG_HW_KNOB`, `fig_hw.h`): lists and every toolkit control take it; an app's own control offers itself with `fig_rotary_offer` and takes focus with `fig_rotary_focus`; a short range takes one step a click (`fig_rotary_for`) |

- The main board has no knob. A touch bezel (a circular drag in the outer ring treated as rotary input) is a rotary source
  Google lists [S12]; figOS does not implement one (design/os/multi-size.md §3.5).
- The buttons' roles are figOS's own (nav-model.md §1.1). The Pixel Watch's crown and side-button roles have no primary
  source here and are not copied.

---

## 7. What figOS changes for the ESP32-S3

The board has no GPU. figOS keeps every token above and changes how some effects are drawn.

### 7.1 Kept exactly
- The black background, the colour roles and their tones, the type sizes, line heights and weights, the corner radii.
- Percentage margins, EdgeButton geometry, the TimeText cap, the scroll and page indicators.
- 52 dp rows and the 48 dp minimum target.
- The spring specs, solved in closed form (`fig_spring.h`).

### 7.2 Drawn differently
| Wear feature | Cost on the ESP32-S3 | figOS |
| --- | --- | --- |
| Variable fonts at run time | rasterising variable outlines is slow | one static instance per role made at build time; glyphs rasterised once per size, glyph and ¼ px position into a PSRAM cache; whole strings cached as layers (`fig_text.h`) |
| Blur and scrims | no GPU | solid scrims: the screen behind a blind is dimmed to 35 % |
| Full-screen translucent fills held across frames | each costs a full frame | not allowed; `figos check` fails a run that holds one (AGENTS.md, Rules, 8: no translucent full-screen fills) |
| Something small that moves every frame | a full frame each time | `.draw_moving` with `.moving_box`: the OS redraws and sends only that box |
| An unchanged frame | a full send | the OS draws a probe frame that only hashes and skips it when it matches the panel |

### 7.3 Frame budget
The board's cost model, the refresh rate and the budgets every scenario is checked against are in
design/os/performance.md and AGENTS.md (Rules, 9 and 10: smooth and idle). A screen standing still sends nothing.

### 7.4 Pixel table (2 px a dp; percentages of 466 px)
| Item | dp or % | px |
|---|---|---|
| Canvas | 233 dp | 466 |
| Side content padding | 5.2 % | 24 (Compose rounds up to 13 dp: 26) |
| Top and bottom content padding | 10 % | 47 (Compose: 24 dp, 48) |
| First item top padding, Button or Card | 23 % | 107 |
| First item top padding, ListHeader | 13 % | 61 |
| Edge padding | 2 dp | 4 |
| Minimum touch target | 48 dp | 96 |
| Button, toggle row, slider height | 52 dp | 104 |
| Button corner | 26 dp | 52 |
| Button padding, horizontal and vertical | 14 / 6 dp | 28 / 12 |
| Button icon, default, large, extra large | 26 / 32 / 36 dp | 52 / 64 / 72 |
| CompactButton visible, corner | about 32 / 18 dp | about 64 / 36 |
| IconButton XS, S, default, L | 32 / 48 / 52 / 60 dp | 64 / 96 / 104 / 120 |
| EdgeButton XS, S, M, L | 46 / 56 / 70 / 96 dp | 92 / 112 / 140 / 192 |
| EdgeButton side gap to the edge | 20 dp | 40 |
| EdgeButton to list spacing | 16 dp | 32 |
| Card padding, minimum height, corner | 12 / 64 / 26 dp | 24 / 128 / 52 |
| ListHeader height, top, bottom, side | 48 / 16 / 12 / 14 dp | 96 / 32 / 24 / 28 |
| Switch track, thumb radius off and on | 32 × 24 / 6 / 9 dp | 64 × 48 / 12 / 18 |
| Checkbox box, stroke | 18 / 2 dp | 36 / 4 |
| Slider bar selected, unselected | 12 / 4 dp | 24 / 8 |
| Stepper button | 60 × 48 dp | 120 × 96 |
| Circular progress stroke, large and small | 12 / 8 dp | 24 / 16 |
| Arc and level indicator stroke | 6 dp | 12 |
| Scroll indicator width, gap | 6 / 3 dp | 12 / 6 |
| Page dot, spacing | 6 / 4 dp | 12 / 8 |
| Confirmation icon, small | 52 / 36 dp | 104 / 72 |
| AlertDialog title side padding | 12 % | 56 |
| Corners XS, S, M, L, XL | 4 / 8 / 18 / 26 / 36 dp | 8 / 16 / 36 / 52 / 72 |

### 7.5 Shape and size tokens
The tokens below hold the values the figOS toolkit draws with. Each matches a row of §7.4 or a value the toolkit
already used. The `bin/figos` lint warns when an app writes a number in their place.

| Token | px | Wear value (§7.4) or toolkit use | Header |
| --- | --- | --- | --- |
| `FIG_STROKE_HAIRLINE` | 2 | a divider; the dot dial's guide while dragging | `fig_theme.h` |
| `FIG_STROKE_MARK` | 4 | Checkbox stroke (2 dp); ticks, the ring round a launcher icon | `fig_theme.h` |
| `FIG_STROKE_TRACK` | 8 | Slider bar, unselected (4 dp); a complication's range ring, a countdown at the rim | `fig_theme.h` |
| `FIG_STROKE_INDICATOR` | 12 | arc and level indicator stroke, scroll indicator width (6 dp) | `fig_theme.h` |
| `FIG_STROKE_RING` | 16 | circular progress stroke, small (8 dp) | `fig_theme.h` |
| `FIG_STROKE_RING_L` | 24 | circular progress stroke, large (12 dp) | `fig_theme.h` |
| `FIG_ICON_SIZE_S` | 24 | the switch's check, a complication's icon | `fig_theme.h` |
| `FIG_ICON_SIZE_M` | 36 | a status line's icon, a round button's glyph | `fig_theme.h` |
| `FIG_ICON_SIZE_L` | 48 | a dialog's icon, the EdgeButton's icon beside a label (`FIG_EDGE_ICON`) | `fig_theme.h` |
| `FIG_ICON_SIZE_XL` | 64 | Button icon, large (32 dp); the EdgeButton's icon alone (`FIG_EDGE_ICON_ALONE`) | `fig_theme.h` |
| `FIG_STATE_PRESSED` | 0.10 | the pressed state layer's alpha | `fig_theme.h` |
| `FIG_STATE_DISABLED` | 0.38 | disabled content's alpha (§2.1) | `fig_theme.h` |
| `FIG_TARGET_MIN` | 96 | minimum touch target (48 dp) | `fig_theme.h` |
| `FIG_ROW_W` | 414 | a list row's width (466 less 26 px each side) | `fig_list.h` |
| `FIG_LIST_HEADER_W`, `FIG_LIST_HEADER_H` | 320, 92 | the ListHeader item | `fig_list.h` |
| `FIG_LIST_PAD_TOP`, `FIG_LIST_PAD_BOTTOM` | 62, 48 | `fig_list_reset`'s pads: below TimeText; the bottom padding (24 dp) | `fig_list.h` |

`fig_divider(f, a, x, y, w)` (`fig_widgets.h`) draws a `FIG_STROKE_HAIRLINE` line in `outlineVariant` at 60 %.
`fig_color_mix(a, b, t)` and `fig_color_dim(c, k)` (`fig_gfx.h`) blend two roles and take a role toward black.
`FIG_PI` and `FIG_REF_C` (233, the middle of the glass) are in `fig_gfx.h`.

---

## Sources
| Tag | URL |
|---|---|
| W:… | Wear Compose Material3, androidx-main: https://github.com/androidx/androidx/tree/androidx-main/wear/compose/compose-material3/src/main/java/androidx/wear/compose/material3 (the file path follows `W:`) |
| F:… | Wear Compose Foundation: https://github.com/androidx/androidx/tree/androidx-main/wear/compose/compose-foundation/src/main/java/androidx/wear/compose/foundation |
| N:… | Wear Compose Navigation: https://github.com/androidx/androidx/tree/androidx-main/wear/compose/compose-navigation |
| P:… | ProtoLayout Material3 (tiles): https://github.com/androidx/androidx/tree/androidx-main/wear/protolayout/protolayout-material3/src/main/java/androidx/wear/protolayout/material3 |
| S2 | Phone M3 Expressive motion tokens: https://github.com/androidx/androidx/blob/androidx-main/compose/material3/material3/src/commonMain/kotlin/androidx/compose/material3/tokens/ExpressiveMotionTokens.kt |
| S3 | The 225 dp constant: https://github.com/androidx/androidx/blob/androidx-main/wear/compose/compose-material-core/src/main/java/androidx/wear/compose/materialcore/Resources.kt |
| S6 | M3 Expressive design language (Wear): https://developer.android.com/design/ui/wear/guides/get-started/design-language |
| S7 | Android Developers Blog, "Introducing Material 3 Expressive for Wear OS", 2025-08-25: https://android-developers.googleblog.com/2025/08/introducing-material-3-expressive-for-wear-os.html |
| S8 | Screen sizes: https://developer.android.com/design/ui/wear/guides/foundations/screen-sizes |
| S9 | Colour system: https://developer.android.com/design/ui/wear/guides/styles/color/system |
| S10 | Colour roles and tokens: https://developer.android.com/design/ui/wear/guides/styles/color/roles-tokens |
| S12 | Rotary input (Compose): https://developer.android.com/training/wearables/compose/rotary-input |
| S13 | Google Sans Flex metadata (OFL, axes): https://github.com/google/fonts/blob/main/ofl/googlesansflex/METADATA.pb |
| S15 | Adaptive design: https://developer.android.com/design/ui/wear/guides/foundations/adaptive-design |
| S16 | Design quality tiers (percentage margins): https://developer.android.com/design/ui/wear/guides/foundations/quality-tiers |
| S18 | Wear OS 6 coverage (rounded fonts): https://techcrunch.com/2025/05/20/google-releases-wear-os-6-with-material-expressive-design-refresh |
