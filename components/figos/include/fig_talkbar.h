// The talk bar (an OS component; design/round-shell/nav-model.md §3): a bar at the top of the screen while the user
// talks: × on the left (cancel), 11 bars moving with the voice, ✓ on the right (send). A touch talk slides the finger
// toward one of them: the one it heads for grows (20 %) and, past 0.75 of the way, is armed (× turns errorContainer)
// with FIG_SFX_ARMED. A top-button talk: a tap on × cancels.
//
//   static fig_talkbar_t bar;                 fig_talkbar_begin(&bar) when the talk starts, fig_talkbar_end when it stops
//   step: fig_talkbar_step(&bar, dt)          draw: fig_talkbar_draw(&bar, f, a, fig_theme(), voice 0…1, seconds)
//   a touch talk's finger: fig_talkbar_slide(&bar, dx); on release, fig_talkbar_cancel_armed(&bar) says it was on ×
#pragma once
#include <stdbool.h>
#include "fig_nav.h"
#include "fig_spring.h"
#include "fig_theme.h"

typedef struct {
    fig_spring_t slide;                // −1…1: the slide toward × or ✓
    fig_spring_t alpha;                // the bar's
    bool talking, ready;
    int armedWas;
    float grace;                   // > 0: the talk ended and waits to send (1 + progress 0…1); ✓ fills, "Sending…"
} fig_talkbar_t;

void fig_talkbar_begin(fig_talkbar_t *b);
void fig_talkbar_end(fig_talkbar_t *b);
void fig_talkbar_step(fig_talkbar_t *b, float dt);
/// The finger dx px from where it went down.
void fig_talkbar_slide(fig_talkbar_t *b, float dx);
/// The slide is on × (letting go cancels).
bool fig_talkbar_cancel_armed(const fig_talkbar_t *b);
/// A tap while it shows: true on ×.
bool fig_talkbar_hit_cancel(const fig_talkbar_t *b, float x, float y);
/// The talk is over and sends after a grace: p 0…1 of it (a ring fills round ✓, the bars rest; say "Sending…" in your
/// own label).
void fig_talkbar_grace(fig_talkbar_t *b, float p);
/// A tap on ✓ while it shows.
bool fig_talkbar_hit_send(const fig_talkbar_t *b, float x, float y);
/// It shows (or fades).
bool fig_talkbar_visible(const fig_talkbar_t *b);
/// Draws it through f at alpha a, in th's colours; voice 0…1 sets the bars' height, t (s) moves them.
void fig_talkbar_draw(fig_talkbar_t *b, const fig_xf_t *f, float a, const fig_theme_t *th, float voice, double t);
