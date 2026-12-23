// The watch faces and their complications. Apps provide typed data; the face
// draws it in its own style, in the slots the user filled (long-press the face: the picker; Edit: the slots).
//
//   an app:   const fig_comp_provider_t *const NAME_COMPS[] = { &NAME_LEFT, NULL };   fig_app_t .complications = NAME_COMPS
//             when its data changes: fig_comp_changed("name.left")
//             a running task: h = fig_ongoing_start(&NAME_APP, &(fig_ongoing_t){ ... }), fig_ongoing_end(h)
//             a live element on the Companion face: fig_app_t .hero = &NAME_HERO
//
// The four faces (Modular, the default; Bold; Companion, offered only when an app has a hero; Card), the renderers
// (content always fits its slot: the size steps down, then an ellipsis; providers shorten numbers: 99+, 12.3k, 1h15),
// the digit roll on the minute, the wake motion, the picker and the slot editor are face.c's. A face with no seconds
// sends nothing between minutes: only the digit roll, a countdown's slot (once a second), the ongoing ring and the hero
// while it animates change the frame.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "fig_nav.h"

struct fig_app;

typedef enum {
    FIG_COMP_EMPTY,          // nothing: the slot disappears and the row closes up. With text (and an icon) set, a slot
                             //   the user chose shows them ("0:00"); only a default slot disappears
    FIG_COMP_NO_DATA,        // the provider can't say now: "--" (its icon or image, dimmed, as a placeholder)
    FIG_COMP_SHORT_TEXT,     // ≤ 7 visible characters, an optional icon or image, an optional title
    FIG_COMP_RANGED_VALUE,   // a value between min and max, its text, an icon
    FIG_COMP_SMALL_IMAGE,    // an image (full-bleed in a circle)
    FIG_COMP_LONG_TEXT,      // a line of text with an optional image (never in a circle)
    FIG_COMP_TYPES
} fig_comp_type_t;
#define FIG_COMP_T(t) (1u << (t))

enum { FIG_TINT_NORMAL, FIG_TINT_ERROR, FIG_TINT_QUIET, FIG_TINT_ATTENTION };   // ATTENTION: tertiary (a hero's caption)

typedef struct fig_comp_data {
    fig_comp_type_t type;
    char text[12];           // SHORT_TEXT / RANGED_VALUE: ≤ 7 visible characters ("99+", "1h15", "82%"); the provider
                             // shortens. Empty with count_to / count_from set: the face writes the time (m:ss, 1h15)
    char title[12];          // optional second line (SHORT_TEXT in a circle)
    char long_text[48];      // LONG_TEXT
    int icon;                // FIG_ICON_* or −1
    /// SMALL_IMAGE, or SHORT_TEXT's / LONG_TEXT's / NO_DATA's image: drawn inside the circle (cx, cy) of diameter d,
    /// with image_ctx (a copy, so the face can keep the data).
    void (*draw_image)(const fig_xf_t *f, float a, float cx, float cy, float d, const void *ctx);
    uint8_t image_ctx[16];
    float value, min, max;   // RANGED_VALUE
    double count_to;         // a countdown's end (fig_now() s; times here are never 0, which means "none"): the face works out the text and the value each second
    double count_from;       //   or a count-up's start (a stopwatch); no provider call (Wear's dynamic values)
    double valid_from, valid_until;   // fig_now() s (Wear's TimeRange): outside it the face shows NO_DATA (with the
                             //   icon / image as the placeholder), never an old value; 0: always
    void (*on_tap)(const void *ctx);   // the tap is in the data (Wear's tapAction): it opens what the value shows;
    uint8_t tap_ctx[32];               //   NULL: the provider's on_tap
    uint8_t tint;            // FIG_TINT_*: normal, error (low battery), quiet (a zero that isn't news)
    char desc[40];           // spoken / logged ("Battery 82%")
} fig_comp_data_t;

typedef struct fig_comp_provider {
    const char *id;          // "timer.left" (the app's id, '.', a name): what the settings keep
    const char *name;        // "Time left" (the provider list; its app's name under it)
    uint32_t types;          // FIG_COMP_T(...) | ...: what it can give
    /// Fill out for that type (out arrives zeroed, icon −1); false: NO_DATA.
    bool (*get)(fig_comp_type_t type, fig_comp_data_t *out);
    /// A tap on its slot when the data has no on_tap; NULL: the app's on_open, grown out of the slot.
    void (*on_tap)(void);
} fig_comp_provider_t;

/// A live element of the app's own on a custom face (Companion): a clipped box with a caption line under it.
typedef struct fig_face_hero {
    /// Draws inside (x, y, w, h) only (the OS clips shapes and text to it, through f).
    void (*draw)(const fig_xf_t *f, float a, float x, float y, float w, float h);
    /// One line under it ("2 need you", "Mac not reachable"), *tint FIG_TINT_*; NULL or "": none.
    const char *(*caption)(int *tint);
    /// True while it needs frames (else the face draws it once and sends nothing more).
    bool (*animating)(void);
    void (*on_tap)(void);    // NULL: the app's on_open
} fig_face_hero_t;

/// A slot on a face an app draws (fig_app_t.face_draw; only while it draws): i 0…2, a circle d across at (cx, cy), filled
/// with what the user picked for it (hold the face, Edit), else the provider `def` ("sys.battery"; NULL: none). The OS
/// draws the value (the accent on the disc's colour, a ring round it; a ranged value as a ring of ticks; a black disc: no
/// disc or ring, and a plain arc), opens it on a tap and keeps the choice. It may move between frames (with a hand). True: something shows there. d 0: only that answer, to
/// lay the face out first; while the slots are edited it's true, so each has its place. Not in face_aod: false.
bool fig_face_slot(const fig_xf_t *f, float a, int i, float cx, float cy, float d, const char *def, fig_color_t accent, fig_color_t disc, fig_color_t ring);
/// The palettes of a face an app draws (face_draw and face_aod; call it first, every time): a colour each, 1…8, that stands
/// for it in the editor's row of dots. Returns the one the user picked (0 until they do); the OS keeps it.
int fig_face_palette(const fig_color_t *colors, int n);
/// A ring that turns round a face an app draws, smoothly: draw it in fig_app_t.face_moving (called after face_draw, over it),
/// and say here, in face_draw, every time, what face_moving keeps to: outside the circle r round the middle, and the box
/// (reference px; w 0: none), where face_draw draws nothing. While the rest stands still a frame may be face_moving alone.
void fig_face_ring(float r, float x, float y, float w, float h);

/// A duration as a complication writes it into text (12 bytes): m:ss under an hour, 1h15 from an hour.
void fig_comp_time(char *text12, int seconds);
/// The data changed: faces showing it ask again on the next frame. NULL: every provider.
void fig_comp_changed(const char *provider_id);

// ----- ongoing activity: a running task the OS shows on every face at 6 o'clock (a chip with a ring) -----
typedef struct {
    int icon;                                   // FIG_ICON_*, or −1 and draw_icon
    void (*draw_icon)(const fig_xf_t *f, float a, float cx, float cy, float size);
    float progress;                             // 0…1, < 0: indeterminate (a turning arc)
    const char *status;                         // "Focus · 12 min left"; "%T" is replaced by a live count from
                                                //   count_to / count_from (copied)
    void (*on_tap)(void);                       // NULL: the app's on_open
    const char *same_as;                        // the provider id that shows the same thing (or NULL: any of the app's)
    double count_to, count_from;
    uint16_t timeout_s;                         // dropped when not updated for this long (0: 600 s)
} fig_ongoing_t;
/// Returns a handle (≥ 0; −1 when four are running already). Not shown on a face that already shows that app in a slot
/// or as its hero; the most recent one that isn't, is.
int fig_ongoing_start(const struct fig_app *app, const fig_ongoing_t *o);
void fig_ongoing_update(int handle, float progress, const char *status);
void fig_ongoing_end(int handle);

