// Dialogs over the screens (Wear's Dialog.kt motion): an AlertDialog with the confirm/dismiss pair pinned to the
// bottom, and a ConfirmationDialog after an answer. Opening: the dialog scales 1.25 → 1 (spring 1125, 1) and fades in
// (3150, 1) with its own black, the screens behind shrink to 0.85; closing reverses (alpha 1400). Swiping it right
// (BasicSwipeToDismissBox) shrinks it into a circle while the screens behind come back; past half the width or a fling
// it goes, and on_swiped says so (nothing answered).
#pragma once
#include <stdbool.h>
#include "fig_nav.h"

struct fig_app;

typedef struct {
    const struct fig_app *app;           // whose colours (NULL: the system's)
    // the icon: an OS icon in primary, or the app's own drawing in a 58 px box (draw_icon), or none (0, FIG_ICON_NONE)
    int icon;
    void (*draw_icon)(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx);
    // the standard content: a title (titleMedium, 3 lines) and a text (bodyMedium) …
    const char *title, *text;
    // … or the app's own block, x 39…427, content_h tall (it fits a 184 px slot), drawn at top with the scroll offset;
    // with scroll_max > 0 a vertical drag scrolls it (scroll_view: how much of it shows, for the indicator)
    float content_h;
    void (*draw_content)(const fig_xf_t *f, float a, float top, float scroll, void *ctx);
    float scroll_max, scroll_view;
    void (*on_confirm)(void *ctx), (*on_dismiss)(void *ctx), (*on_swiped)(void *ctx);
    void *ctx;
    bool dismiss_only;                   // no confirm button: the dismiss alone, as a "Cancel" EdgeButton (the content has its own)
    /// A tap inside the content block (screen px, the dialog at rest); the alert stays open unless it closes it.
    void (*on_content_tap)(float x, float y, void *ctx);
} fig_alert_t;

/// Opens it. The description and its title and text are copied (any buffer will do). After on_confirm or on_dismiss
/// returns, the alert closes by itself unless the callback opened another alert or a ConfirmationDialog.
void fig_alert_open(const fig_alert_t *a);
/// Closes it with the out motion (no callback).
void fig_alert_close(void);
/// Closes it at once without an answer (its on_swiped runs, as if swiped away): something else takes the screen.
void fig_alert_put_away(void);
/// It's open or opening.
bool fig_alert_up(void);
/// Its ctx while it's up (to check which request it shows).
void *fig_alert_ctx(void);
/// A ConfirmationDialog ("Allowed" ✓ in primaryDim, or a failure ✕ in errorDim), 4 s or a tap; it replaces the alert.
void fig_confirm_show(bool success, const char *text, const struct fig_app *app);
bool fig_confirm_up(void);
void fig_confirm_close(void);
/// Where a finger is down on the alert's content block (for its own pressed states): false when none.
bool fig_alert_pressed(float *x, float *y);
/// Every dialog gone at once.
void fig_dialogs_close_now(void);
/// A dialog shows or moves.
bool fig_dialog_any(void);

// for the OS's frame loop
void fig_dialog_step(float dt);
/// The transform and alpha the screens behind get, and TimeText's alpha over them.
void fig_dialog_parent(fig_xf_t *f, float *a, float *time_a);
void fig_dialog_draw(void);
/// The touch while a dialog shows: true when it took it.
bool fig_dialog_touch(bool on, float x, float y, double t);
/// A finger on a dialog is forgotten (the screen locked): no tap fires.
void fig_dialog_touch_cancel(void);
/// The bottom button (back) while a dialog shows: true when it took it.
bool fig_dialog_back(void);
