// The slide-up sheet (an OS component; design/round-shell/nav-model.md §3): a screen
// of the app that rises from the bottom over one of its screens and follows the finger. The host screen shows a handle
// (a short pill at the bottom edge); a swipe up anywhere on the host, or a tap on the handle, raises the sheet; in the
// sheet, a pull down at the top of its list puts it away (a left-to-right swipe too: the OS's back), as does the bottom
// button's press (the launcher).
//
//   host screen:  draw: fig_sheet_handle(f, a)        tap: if (fig_sheet_handle_hit(x, y)) fig_sheet_open(&SHEET)
//                 drag: return fig_sheet_host_drag(&SHEET, phase, axis, dx, dy)   (a raw screen: fig_sheet_pull)
//   the sheet:    a fig_screen_t with a list (ui/list.h), .drag: return fig_sheet_drag(&SHEET, L, phase, axis, dy)
#pragma once
#include <stdbool.h>
#include "fig_list.h"
#include "fig_nav.h"

/// The handle at the bottom edge (56 × 8 px at y 436, onSurfaceVariant at 70 %).
void fig_sheet_handle(const fig_xf_t *f, float a);
/// A point on the handle (its touch target is 136 × 61 px).
bool fig_sheet_handle_hit(float x, float y);
/// Raises the sheet (a tap on the handle), with the click.
void fig_sheet_open(const fig_screen_t *sheet);
/// A swipe up that began at (x0, y0) on the host: the sheet follows the finger from there.
void fig_sheet_pull(const fig_screen_t *sheet, float x0, float y0);
/// For the host's .drag: a vertical drag upward raises the sheet; returns what .drag should (false: nav has it).
bool fig_sheet_host_drag(const fig_screen_t *sheet, int phase, int axis, float dx, float dy);
/// For the sheet's .drag: at the top of its list a pull down puts it away; a pull down that began on its top handle
/// puts it away from any scroll position (it follows the finger: past half way or a fling it goes, else it springs
/// back); otherwise the list scrolls.
bool fig_sheet_drag(const fig_screen_t *sheet, fig_list_t *L, int phase, int axis, float dy);

// ----- the open sheet's top handle under the OS's band, 56 × 8 px at y 82; its target
// y 66…140, |x − 233| < 150. Drag it down from any scroll position (fig_sheet_drag), or tap it (fig_sheet_tap): the
// sheet goes back down. The sheet clips its list under it (fig_list_t.clip_top = FIG_SHEET_CLIP). -----
#define FIG_SHEET_CLIP 118.0f
void fig_sheet_top_handle(const fig_xf_t *f, float a);
bool fig_sheet_top_hit(float x, float y);
/// The sheet's .press: where a finger went down (a drag from the top handle is the handle's).
void fig_sheet_press(float x, float y, bool down);
/// The sheet's .tap: a tap on the top handle puts it away (true: taken, with the click).
bool fig_sheet_tap(const fig_screen_t *sheet, float x, float y);
