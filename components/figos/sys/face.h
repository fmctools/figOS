// (the OS's own side of fig_face.h)
#pragma once
#include "fig_face.h"

/// The progress of the app's ongoing activity (0…1, −1 indeterminate or none): the launcher's ring.
float fig_ongoing_progress(const struct fig_app *app, bool *has);
// ----- the OS's (home.c, os.c) -----
/// The face drawn through f at alpha a (the home pager's page).
void fig__face_draw(const fig_xf_t *f, float a);
/// The ring of the face that shows at rest (fig_face_ring, fig_app_t.face_moving), when a frame may redraw it alone; and that
/// frame's drawing: with the flag set the face draws only its ring.
bool fig__face_ring(int *r, int box[4]);
extern bool fig__face_ring_only;
void fig__face_step(float dt, bool visible);
/// A tap on the face (screen px); true when something took it.
bool fig__face_tap(float x, float y);
void fig__face_press(float x, float y, bool down);
/// A drag on the face while the picker or the editor is up (else false: the pager's).
bool fig__face_drag(int phase, int axis, float dx, float dy, float v);
/// The picker / editor is up (the face's horizontal swipes are theirs, its EdgeButton is "Edit").
bool fig__face_editing(void);
/// Long press: the picker. Leaves the picker or the editor (the top button, home).
void fig__face_picker(void);
void fig__face_leave(void);
/// The picker from anywhere (Settings › Face, the power menu): home, then the picker, also when an app is the face.
void fig__face_change(void);
/// The tile of an app without one of its own that gives the faces a value (fig_app_t.complications): the first, large, in
/// a ring when it has a range. In the app's theme, inside a tile's main slot.
void fig__comp_tile(const fig_app_t *app, const fig_xf_t *f, float a);
/// The face's name (the app's when an app is the face).
const char *fig__face_name(void);
/// The screen woke: the wake motion.
void fig__face_wake(void);
const char *fig__face_edge(int *icon, bool *tonal);
void fig__face_edge_tap(void);
/// The seed of the colour the face has now (an app's: its palette's, else the app's): the system's screens take it.
uint32_t fig__face_seed(void);
/// The knob in the face's editor: 1 taken, 0 an end, −1 not its.
int fig__face_rotary(int detents);
/// An installed app was removed: its face's slots and their choices go.
void fig__face_forget(const fig_app_t *app);
/// The picker's picture of an app's face is out of date (an update of the app): made again when the picker shows next.
void fig__face_picture_drop(const fig_app_t *app);
/// All of them back to the heap (11–56 KB each), unless the picker shows.
void fig__face_pictures_free(void);
/// The slots' choices read again from the settings.
void fig__face_reload(void);
/// A product's default provider for a slot ("md", "b": a face's code and a slot's id), tried before the OS's
/// defaults; NULL: none. The OS's definition is weak and returns NULL: a product defines its own to replace it.
const char *fig__face_product_default(const char *face, const char *slot);
