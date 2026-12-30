// The UI toolkit's components, drawn immediate-mode through a transform (nav.h fig_xf_t) at an alpha, in the theme of the
// screen being drawn (fig_theme()). Sizes are Wear's (androidx wear compose material3) at 2 px a dp.
#pragma once
#include <stdbool.h>
#include "fig_nav.h"
#include "fig_text.h"

// ----- drawing helpers -----

/// A text layer with its box's top-left at (x, y).
void fig_layer(const fig_text_layer_t *l, const fig_xf_t *f, float x, float y, fig_color_t c, float a);
/// One line: left at x (returns its width), or centred on cx.
float fig_text(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float top, fig_color_t c, float a);
float fig_text_c(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float top, fig_color_t c, float a);
/// The first of roles (largest first) whose text fits a w × h container keeping pad_x clear left and right and pad_y
/// above and below (width by advance, height by cap height: digits and capitals); the last role when none fits.
/// pad_x, pad_y: FIG_PAD_* / FIG_SPACE_* tokens.
const fig_text_style_t *fig_text_fit(const fig_text_style_t *const *roles, int n, const char *s, float w, float h, float pad_x,
                                 float pad_y);
/// One line centred in a container whose middle is (cx, cy), optically: its cap height centred, not its line box (a
/// line box's ascent and descent would leave a digit sitting high).
void fig_text_mid(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float cy, fig_color_t c, float a);
/// A short text on the circle r round (cx, cy): its middle at `deg` (0 to the right, clockwise), its caps centred on r.
/// Upright on both halves, as a dial's numerals: the lower half's have their feet outward.
void fig_text_arc(const fig_text_style_t *t, const char *s, const fig_xf_t *f, float cx, float cy, float r, float deg, fig_color_t c, float a);
void fig_rrect(const fig_xf_t *f, float x, float y, float w, float h, float r, fig_color_t c, float a);
void fig_circle(const fig_xf_t *f, float cx, float cy, float r, fig_color_t c, float a);
void fig_icon(const fig_xf_t *f, int id, float cx, float cy, float size, fig_color_t c, float a);
/// A divider: a FIG_STROKE_HAIRLINE line w px long from (x, y), outlineVariant at 60 % (between a reading and a forecast).
void fig_divider(const fig_xf_t *f, float a, float x, float y, float w);

// ----- TimeText (TimeText.kt): the time on the top arc (arcMedium, timeText), 70° at most, led by a short status in
// primary. lead may hold alternatives split by '\n' ("Needs you\n1 new"): the first that fits 70° with the time; none
// fits: no lead. Never cut. A new lead fades in over 250 ms (EasingStandard). -----
void fig_time_text(const fig_xf_t *f, float a, const char *lead);
/// TimeText beside a top rim button: its left end at from (degrees, on its own baseline circle), blended with
/// its centred place by beside (1 beside … 0 centred); from NaN: centred. The lead is dropped when it doesn't fit up to
/// 12° above 3 o'clock.
void fig_time_text_at(const fig_xf_t *f, float a, const char *lead, float from, float beside);

// ----- Button (Button.kt): a stadium row, 52 dp min height, 14 dp sides, an icon or avatar, a label (labelMedium,
// 3 lines) and a secondary label (labelSmall, 2 lines), a trailing check, switch or nothing -----
enum { FIG_BTN_CONTAINER, FIG_BTN_TONAL, FIG_BTN_FILLED,
       FIG_BTN_PLAIN };   // no container: a fact laid out as a row, not a target (a blind's FIG_MENU_INFO)
enum { FIG_TRAIL_NONE, FIG_TRAIL_CHECK, FIG_TRAIL_SWITCH_OFF, FIG_TRAIL_SWITCH_ON,
       FIG_TRAIL_RADIO_OFF, FIG_TRAIL_RADIO_ON,     // Wear's RadioButton: the row is the target, never the circle alone
       FIG_TRAIL_EXPAND };                          // ▾ (the toolkit's; blinds draw no chevrons)
typedef struct {
    int icon;                            // FIG_ICON_* (52 px), or −1
    void (*draw_avatar)(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx);   // or a 72 px avatar
    void *ctx;
    const char *label, *sub;
    int sub_role;                        // 0 onSurfaceVariant, 1 tertiary, 2 error
    int kind, trailing;
} fig_button_t;
/// Its height for a width (the text wraps).
float fig_button_height(const fig_button_t *b, float w);
/// Drawn in its box (x, y, w, h) with corner radius r (lists re-outline corners as items shrink), its text scaled by k.
void fig_button_draw(const fig_xf_t *f, float a, const fig_button_t *b, float x, float y, float w, float h, float r, float k, bool pressed);

// ----- ListHeader (titleMedium, centred) and ListSubHeader (titleSmall, left) -----
/// Fades what's already drawn to black toward a screen edge: black from the edge to y_black, clear at y_clear
/// (y_clear > y_black: the top edge; y_clear < y_black: the bottom edge). For something floating over content that
/// scrolls under it (the top bar has one of its own; apps/notes' toast).
void fig_scrim(const fig_xf_t *f, float a, float y_black, float y_clear);

void fig_list_header(const fig_xf_t *f, float a, const char *s, float cx, float top);
void fig_list_subheader(const fig_xf_t *f, float a, const char *s, float x, float top);

// ----- indicators -----
/// ScrollIndicator: 50 dp at 3 o'clock, 6 dp wide, 2 dp in; pos and size 0…1 of the track.
void fig_scroll_indicator(const fig_xf_t *f, float a, float pos, float size);
/// HorizontalPageIndicator: n dots at 6 o'clock, the selected one at pos (fractional while paging).
void fig_page_indicator(const fig_xf_t *f, float a, int n, float pos);
/// The same along the top of the glass, for a screen whose bottom is an EdgeButton.
void fig_page_indicator_top(const fig_xf_t *f, float a, int n, float pos);
/// LevelIndicator (the volume): 72° on the left edge, 6 dp, filled from the bottom to frac.
void fig_level_indicator(const fig_xf_t *f, float a, float frac);

// ----- controls -----
/// SwitchButton's control (32 × 24 dp) with its top-left at (x, y): on (0…1, animated).
void fig_switch(const fig_xf_t *f, float a, float x, float y, float on);
/// Slider (Slider.kt, segmented): a 414 × 104 px pill at top y, − and + at its ends, n segments, value of them filled.
/// pressed: −1 / +1 for the end being pressed.
void fig_slider(const fig_xf_t *f, float a, float top, int value, int n, int pressed);
/// Its − (−1), + (+1) or neither (0) under a point.
int fig_slider_hit(float top, float x, float y);
/// Stepper: + at y 52, − at y 318 (120 × 96 px), the value between them, a label with an icon over it.
void fig_stepper(const fig_xf_t *f, float a, const char *value, const char *label, int icon, int pressed);
int fig_stepper_hit(float x, float y);
/// An EdgeButton (EdgeButton.kt) h px tall at the bottom edge, with an icon and/or a label (labelMedium, centred).
void fig_edge_button(const fig_xf_t *f, float a, float h, int icon, const char *label, bool tonal, bool pressed);
bool fig_edge_button_hit(float h, float x, float y);
/// The EdgeButton's content rules (Wear's EdgeButton): an icon alone (64 px), or a short label alone (labelMedium, one
/// line), or the icon (48 px), FIG_SPACE_S and the label only when the three fit the content window (Compose's: the
/// bowl's side padding + 20 dp, inset by its corner radius; 189 px for Small). When the pair doesn't fit the OS drops the
/// icon; a label that doesn't fit alone is cut with an ellipsis and logged as an error (so figos check fails).
#define FIG_EDGE_ICON FIG_ICON_SIZE_L
#define FIG_EDGE_ICON_ALONE FIG_ICON_SIZE_XL
typedef struct { int icon; float icon_size, label_w, w, window; bool fits; } fig_edge_content_t;
/// The content window's width for a button h px tall (measured at Small at least).
float fig_edge_content_width(float h);
/// What fig_edge_button shows for that icon and label: icon −1 when it's dropped; fits false when the label is too long.
void fig_edge_layout(float h, int icon, const char *label, fig_edge_content_t *out);
/// The same EdgeButton with its label above its icon (the launcher's "List view" / "Grid view"), filled in
/// primary (or tonal). h shrinks it as it's revealed (0…140 for Medium); the content fades in over h 60…120.
void fig_edge_button_stacked(const fig_xf_t *f, float a, float h, int icon, const char *label, bool tonal, bool pressed);
#define FIG_EDGE_M 140.0f                       // EdgeButton Medium (70 dp)
/// A CompactButton (32 dp), outlined or tonal, its left at x and top at y: returns its width.
float fig_compact_button(const fig_xf_t *f, float a, float x, float y, int icon, const char *label, bool outlined, bool pressed);
