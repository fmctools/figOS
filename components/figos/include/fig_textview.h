// The text view shows text you read and edit on the round glass, a toolkit component like the list. The app owns
// the text's meaning (where it's kept, how it syncs); the OS lays it out, draws it and reads every gesture on it.
// design/round-shell/notes.md describes it; apps/notes uses it.
//
//   fig_textview_t *tv = fig_textview_alloc(&APP);          // PSRAM; text ≤ FIG_TEXT_MAX bytes of UTF-8
//   fig_textview_set(tv, text, len);
//   tv->editable = true;  tv->title_first_line = true;  tv->meta = "Mon 10:02";
//   tv->on_change = changed;  tv->on_mic = mic;  tv->on_state = state;
//   screen: .raw = r (fig_textview_touch), .step (fig_textview_step), .draw (fig_textview_draw), .draw_moving +
//           .moving_box (fig_textview_draw_moving / _moving_box: the blinking cursor, the dictation pill), .swipe kept as
//           fig_textview_swipe(tv) (make the screen a non-const fig_screen_t); the top button: fig_textview_end_editing
// - Never a trap: while editing, a swipe right from anywhere (not on a handle or the selection) ends the editing, and a
//   second one leaves (the OS's back); a tap off the text ends it; the left edge band is always the OS's back.
//
// What it does (each rule from the spec):
// - Layout: UTF-8, wrapped greedily at spaces (a word longer than the column breaks between characters). The first
//   paragraph (title_first_line) in titleMedium, centred and wrapped to the glass's chord at its resting y; .meta under
//   it; the rest in bodyLarge in a fixed column, x 64…402. Lines near the glass shrink toward the centre and fade (the
//   chord rule per line); they never reflow as the text scrolls, so words don't move under the finger. Lines are 42 px
//   apart, 50 while editing (a spring). A change re-wraps from its paragraph down.
// - Hit testing: one function maps a point to a byte offset (the line's inverse transform, then the nearest grapheme
//   boundary by advance) and an offset to its caret: drawing and touch use the same numbers.
// - Tap: the cursor at the nearer edge of the word (a fingertip covers 3–4 letters; the handle is for letters). Double-tap
//   (300 ms, 36 px) or hold (400 ms): the word selected; holding on, moving extends it. The cursor: 3 px, primary,
//   blinking 1.0 s (0.55 on), steady while dragged. The selection: primary at 34 %, each line's part, 6 px corners.
// - Handles: Material teardrops (r 17) under the line, 96 px targets, the grab offset kept (the handle stands for the
//   cursor, not the fingertip); idle at 70 %, full while dragged. Extending snaps to whole words; coming back goes letter
//   by letter. Near the top or the bottom (y < 96, > 372) a dragged handle scrolls the text (340 px/s).
// - The loupe: 212 × 72, 1.6×, above the finger (below it within 86 px of the top), its corners 16 px inside the glass,
//   once a handle has moved 6 px. It redraws the lines through its own transform (no framebuffer read).
// - The edit tools: undo · the mic (an EdgeButton) · delete, only with a cursor or a selection, hidden by any scroll (a tap
//   on the cursor or the selection brings them back), the text faded to black behind them (y 236…290). Undo and delete
//   are 64 px buttons on the glass's bottom curve beside the mic, concentric with the glass, one toolbar with it. Delete acts on
//   release (held: every 300 ms after 450 ms): the selection, or the word before the cursor (a punctuation mark alone, a
//   line break alone). Undo: the last change, 32 deep. The mic is the app's (on_mic): held, it talks until let go
//   (slide onto × or 80 px left to drop it); tapped, until tapped again. While it listens × replaces undo.
// - Auto-scroll keeps the cursor's line ending by y 220 (its handle clear of the tools) and below y 96.
// - Dictation: fig_textview_pending puts a pill where the words will go (after the selection, whose words dim and are
//   struck through), the level while the mic is live, three dots (or a label: "Waiting for your Mac") after;
//   fig_textview_resolve puts the words in (a space before and after where the words around need one), tinted 1.6 s, the
//   cursor after them, as one undo step. Changes elsewhere move it with them.
// - The knob scrolls it, a line and a half a detent, while there is no cursor or selection.
// - Read only (editable false): no cursor, no tools; a tap calls on_readonly_tap.
// - Scenario words (host and board console): `text tap WORD|AT`, `text hold WORD|AT`, `text handle start|end|caret DX DY`,
//   `text where WORD|AT` (prints the point). WORD: the first occurrence (its middle; WORD#2 the second); AT: a byte offset.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_nav.h"

#define FIG_TEXT_MAX 16384               // bytes of UTF-8 a text view holds

struct fig_app;
typedef struct fig_textview fig_textview_t;

/// A change: `del` bytes at `at` (offsets in the text before it) replaced by `n` bytes of `ins`.
typedef struct { int at, del; const char *ins; int n; } fig_text_op_t;

enum { FIG_TV_IDLE = 0, FIG_TV_CURSOR, FIG_TV_SELECTION };             // fig_textview_state
enum { FIG_TV_MIC_START = 0, FIG_TV_MIC_STOP, FIG_TV_MIC_CANCEL };     // on_mic: start listening, done (put it in), drop it

struct fig_textview {
    // ----- the app's -----
    bool editable;                       // false: read only (no cursor, no tools; a tap calls on_readonly_tap)
    bool title_first_line;               // the first paragraph is the title (titleMedium, centred, wrapped to the chord)
    const char *meta;                    // a line under the title ("Mon 10:02", "Sat · Made on the Mac"); NULL: none
    void (*on_change)(fig_textview_t *tv, const fig_text_op_t *op);   // after each change (an edit, undo, dictation)
    void (*on_state)(fig_textview_t *tv, int state);                   // a cursor or a selection came or went
    void (*on_mic)(fig_textview_t *tv, int ev);                         // FIG_TV_MIC_*: the mic tool
    void (*on_readonly_tap)(fig_textview_t *tv);
    void *ctx;
    /// Room for a header of the app's above the text (px; 0: none; set before fig_textview_set), drawn by draw_header
    /// with its top at y, which scrolls with the text. A view with one is for reading: no room for the tools under it.
    float header_h;
    void (*draw_header)(struct fig_textview *tv, const fig_xf_t *f, float a, float y);
    // ----- the view's own -----
    struct fig_tv_priv *p;
};

/// A text view for app (its colours), in PSRAM; NULL when there's no memory.
fig_textview_t *fig_textview_alloc(const struct fig_app *app);
void fig_textview_free(fig_textview_t *tv);
/// The text replaced (n bytes; cut at FIG_TEXT_MAX on a character): no cursor, no selection, the undo stack emptied, the
/// view at its top. False when it was cut.
bool fig_textview_set(fig_textview_t *tv, const char *s, int n);
/// The text now (NUL-terminated; valid until the next change) and its length.
const char *fig_textview_text(const fig_textview_t *tv, int *n);

void fig_textview_step(fig_textview_t *tv, float dt);
void fig_textview_draw(fig_textview_t *tv, const fig_xf_t *f, float a);
/// The cursor while it blinks, the pill's level or dots: the screen's .draw_moving and .moving_box.
void fig_textview_draw_moving(fig_textview_t *tv, const fig_xf_t *f, float a);
bool fig_textview_moving_box(fig_textview_t *tv, int box[4]);
/// Every touch sample (the screen's .raw).
void fig_textview_touch(fig_textview_t *tv, bool on, float x, float y, double t);
/// FIG_SWIPE_CONTENT while there is a cursor or a selection (only the left edge band goes back), else FIG_SWIPE_BACK.
uint8_t fig_textview_swipe(const fig_textview_t *tv);

/// At the cursor, or over the selection: one undo step. False when it wouldn't fit (nothing changes).
bool fig_textview_insert(fig_textview_t *tv, const char *s, int n);
/// The delete tool's: the selection, or what's before the cursor.
bool fig_textview_delete_back(fig_textview_t *tv);
bool fig_textview_undo(fig_textview_t *tv);
int fig_textview_undo_depth(const fig_textview_t *tv);

/// The state: FIG_TV_IDLE, _CURSOR, _SELECTION; the cursor (−1: none) and the selection (a == b: none).
int fig_textview_state(const fig_textview_t *tv);
void fig_textview_range(const fig_textview_t *tv, int *a, int *b);
/// Put the cursor at byte `at` (a script, or the app opening at the end); a selection a…b; none (leaving).
void fig_textview_caret(fig_textview_t *tv, int at);
void fig_textview_select(fig_textview_t *tv, int a, int b);
void fig_textview_put_away(fig_textview_t *tv);
/// A cursor or a selection is shown (the view is being edited).
bool fig_textview_editing(const fig_textview_t *tv);
/// Editing ends: the cursor, the selection and the tools go, the text stays (a dictation still listening is dropped).
/// False when it wasn't being edited. A swipe right (from anywhere but the selection), a tap off the text do it; the
/// app's top button should too (then, not editing, the top button does what it always does).
bool fig_textview_end_editing(fig_textview_t *tv);

/// Dictation's pill at the cursor (or after the selection, whose words it will replace): listening (the mic's level).
/// One at a time; id names it. False: no cursor or selection (nothing done).
bool fig_textview_pending(fig_textview_t *tv, uint32_t id);
/// The mic stopped: three dots while the words come, or a label ("Waiting for your Mac"; NULL: the dots).
void fig_textview_pending_wait(fig_textview_t *tv, uint32_t id, const char *label);
/// The words in, over what it replaces (one undo step, on_change). False: no such pill (it went: nothing changes).
bool fig_textview_resolve(fig_textview_t *tv, uint32_t id, const char *s, int n);
/// The pill goes, nothing put in.
void fig_textview_unpend(fig_textview_t *tv, uint32_t id);
/// The pill's id (0: none) and whether it's still listening.
uint32_t fig_textview_pending_id(const fig_textview_t *tv, bool *listening);
/// The words around the pill (the host cleans the dictation to fit between them): up to nb bytes before it and na
/// after it (never splitting a character), copied with their NULs.
void fig_textview_context(const fig_textview_t *tv, char *before, int nb, char *after, int na);

/// The point of a scenario word ("noon": the first occurrence's middle; "Friday#2": the second's; "120": byte 120's caret) on
/// screen. False: not there.
bool fig_textview_point(fig_textview_t *tv, const char *what, float *x, float *y);
/// A handle's ball (the target a finger grabs): "caret", "start", "end".
bool fig_textview_handle_point(fig_textview_t *tv, const char *which, float *x, float *y);
