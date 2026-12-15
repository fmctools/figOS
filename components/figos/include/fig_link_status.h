// The OS's view of a Link app's connection one
// look for every app, so "Notes Host isn't running on MacBook Pro" reads the same in Notes and Controller.
//
//   fig_link_status_t st;
//   if (fig_link_status(&APP, 0, &st) != FIG_LINK_ST_CONNECTED) fig_link_status_draw(f, a, &st, 120);   // a whole screen
//   …with .draw_moving calling fig_link_status_moving(f, a, &st, 120) and .moving_box fig_link_status_box(&st, 120, b):
//   while it connects, the loading indicator in the disc (without them, the disc is empty then)
//   …or in a list: a row of fig_link_status_card_h(&st, 414) px drawn by fig_link_status_card, the whole row its target
//   the fix: the screen's EdgeButton labelled st.action (NULL: none), whose tap is fig_link_status_act(&APP, &st, …)
//
// apps/controller (a whole screen per state) and apps/notes (a card at the top of the list) are the examples.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "fig_link.h"
#include "fig_nav.h"

struct fig_app;

/// Its icon: FIG_ICON_LAPTOP, FIG_ICON_LOCK, FIG_ICON_WIFI_OFF, FIG_ICON_CLEAR_NIGHT (asleep), FIG_ICON_WIFI (another Wi-Fi) or FIG_ICON_LAPTOP_OFF.
int fig_link_status_icon(const fig_link_status_t *st);
/// True when it's something the user can fix (drawn on the warning colours): not connected, connecting, pairing or allowing.
bool fig_link_status_problem(const fig_link_status_t *st);
/// As a screen's content: its icon in a disc centred at (233, cy) (120 leaves room for an
/// EdgeButton), the title (three lines at most) and the body under it. While busy it leaves the disc empty: the loading
/// indicator there is the screen's moving part (fig_link_status_moving, below).
void fig_link_status_draw(const fig_xf_t *f, float a, const fig_link_status_t *st, float cy);
/// True while it waits on its own (connecting, or waking the Mac): the disc is the loading indicator then
/// (fig_loading.h, contained), which moves. A screen that shows it gives the OS that part as its moving one:
///   .draw_moving: fig_link_status_moving(f, a, &st, 120)   .moving_box: return fig_link_status_box(&st, 120, b);
bool fig_link_status_busy(const fig_link_status_t *st);
void fig_link_status_moving(const fig_xf_t *f, float a, const fig_link_status_t *st, float cy);
bool fig_link_status_box(const fig_link_status_t *st, float cy, int box[4]);
/// As a list row w px wide (414): its height, and drawn in the row's coordinates (0, 0)…(w, h); the whole row is one
/// target, its tap fig_link_status_act. A line under the body says what a tap does ("Tap to try again").
int fig_link_status_card_h(const fig_link_status_t *st, int w);
void fig_link_status_card(const fig_xf_t *f, float a, const fig_link_status_t *st, float w, float h, float r, bool pressed);
/// Its action: Retry tries again now; Wake tries to wake the Mac (30 s of Wake-on-LAN, DNS-SD and dials); Pair and
/// Allow open Settings › Connected devices (answer as fig_link_request_permission's; NULL is fine).
void fig_link_status_act(const struct fig_app *app, const fig_link_status_t *st, void (*answer)(bool allowed, void *ctx), void *ctx);
/// Changes whenever what it shows would (rebuild rows when it does).
uint32_t fig_link_status_sig(const fig_link_status_t *st);
