// The top bar is the row of things an app puts on the top arc of its screen, where TimeText is. It takes no
// rows from the content. Two axes: vertical is the top bar's layer (its blind comes down and goes back up); horizontal is
// the navigation stack (pages pushed from the content, back by swiping right). The top bar never pushes a page.
//
// Up to three slots, packed left to right in the app's order, FIG_SPACE_L apart along the band (outer edge 4 px in from
// the glass, 44 px thick): one blind button, a status, the clock.
//
//   FIG_SLOT_BLIND      the blind button: the capsule (surfaceContainerHigh) with an icon or avatar and a label, no
//                       chevron (the capsule is the affordance). A tap, or a pull down from it, brings its blind (.menu)
//                       down out of it. An app has one: its label is the current choice ("Studio Mac", "San Francisco") or
//                       the app's state when there is nothing to choose ("No Mac", "figOS"); its blind holds every
//                       choice and, last and set apart, Settings (fig_menu_t.settings_menu, a submenu).
//   FIG_SLOT_STATUS     plain curved text in onSurfaceVariant (tertiary: needs you; error: a fault): no capsule, no icon,
//                       not a target ("Offline"). An app that wants an icon there wants the blind button.
//   FIG_SLOT_TIME       TimeText. Without it the screen has no clock; with it, the first other slot is centred on
//                       12 o'clock and TimeText sits beside it (after it in the list: to its right).
//
// Without TimeText the group is centred on 12 o'clock. Buttons stay within ±56° of 12 o'clock, TimeText within ±62°; a
// label sweeps at most 62°, and gives way (an ellipsis) when the bar would run past those limits. The blind button's
// target is its band grown inward to 96 px from the glass and to ≥ 96 px along the rim.
//
// The blind (menu.h): as tall as its rows (FIG_BLIND_FIT), the whole screen when they need more, or a cap; at every
// height it keeps its handle at the bottom, and its list stops above it. It goes back up with a swipe up from the handle
// (or from anywhere when its list has no further to scroll that way), back, a tap below it, or the top button: never
// sideways. Its rows act in place (choices, switches), fold it and run (actions), or open a submenu that replaces the
// rows within the same blind, with a "‹ Back" row (FIG_MENU_SUBMENU; Settings: fig_menu_t.settings_menu).
//
// Inside an app the pull down from the top is the app's (nav-model §1.2): from the blind button, its blind; from
// elsewhere in the top band (not on a status), that blind too; otherwise the screen's own drag. Quick settings come down
// over an app's screen only when the app opts in (fig_app_t.quick_settings) and the screen has no blind.
//
// Built from state each call (fig_screen_t.top_bar). Errors logged when a bar is built (figos check fails): two blind
// buttons, a blind with fewer than two rows, a status with an icon or a target, the top bar never pushes a page.
//
//   static const fig_top_bar_t *bar(void)
//   {
//       static fig_top_bar_t b;
//       b = (fig_top_bar_t){ .n = 2, .slot = {
//           { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_LOCATION, .label = place, .menu = &PLACES },   // places + Settings
//           { .kind = FIG_SLOT_TIME } } };
//       return &b;
//   }
//   static const fig_screen_t MAIN = { …, .top_bar = bar };
//
// The OS draws it through the screen's transform (fading with .hidden), presses it, opens it and places TimeText. A
// .raw screen gets the drawing, TimeText and the pulls, and does its own taps: fig_top_bar_hit, fig_top_bar_open,
// fig_top_bar_pressed.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_nav.h"

enum { FIG_SLOT_NONE = 0, FIG_SLOT_STATUS, FIG_SLOT_BLIND, FIG_SLOT_TIME };
enum { FIG_TONE_NORMAL = 0, FIG_TONE_NEEDS_YOU = 1, FIG_TONE_ERROR = 2 };
enum { FIG_BLIND_FIT = 0, FIG_BLIND_FULL = -1 };            // or a positive y (px): an explicit cap
#define FIG_BLIND_FIT_CAP 372
#define FIG_TOP_BAR_MAX 3

struct fig_menu;
struct fig_screen;

typedef struct {
    uint8_t kind;                        // FIG_SLOT_*
    uint8_t tone;                        // a status's ink: FIG_TONE_*
    int icon;                            // FIG_ICON_* or −1 … (a blind button's; a status has none)
    void (*draw_avatar)(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx);   // … or an avatar (32 px)
    void *ctx;
    const char *label;                   // curved along the rim; NULL: the icon alone (a 44 px circle for a button)
    const char *a11y;                    // what an icon-only button or a status is or does ("More", "Mac")
    int count;                           // a badge after the label (buttons only; 0: none)
    // BLIND
    const struct fig_menu *menu;         // its rows (the items, the current one checked, Settings as the last row)
    int16_t height;                      // FIG_BLIND_FIT (0), FIG_BLIND_FULL, or a cap (y px)
} fig_slot_t;

typedef struct fig_top_bar {
    uint8_t n;                           // 1…3
    fig_slot_t slot[FIG_TOP_BAR_MAX];    // left to right, packed; with a FIG_SLOT_TIME the first other one is centred
    float hidden;                        // 0 shown … 1 gone (Timer's Alarm page keeps its capsule hidden); TimeText comes back with it
} fig_top_bar_t;

/// Draws it (TimeText excepted: the OS draws the clock), through f at a; pressed_slot: the slot a finger is on (−1).
void fig_top_bar(const fig_xf_t *f, float a, const fig_top_bar_t *b, int pressed_slot);
/// The blind button whose target holds (x, y) (screen px, at rest), else −1 (statuses and TimeText: −1).
int fig_top_bar_hit(const fig_top_bar_t *b, float x, float y);
/// Opens slot i's blind, grown out of it (a .raw screen's tap).
void fig_top_bar_open(const fig_top_bar_t *b, int slot);
/// A .raw screen's press on slot i (the OS draws its pressed state); −1: none.
void fig_top_bar_pressed(int slot);
/// Slot i's tips after layout (degrees: 0 at 3 o'clock, −90 at 12, clockwise).
void fig_top_bar_slot_span(const fig_top_bar_t *b, int slot, float *t0, float *t1);
/// Its blind slots (the pull from the band needs exactly one).
int fig_top_bar_blinds(const fig_top_bar_t *b);

