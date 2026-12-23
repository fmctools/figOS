// (the OS's side of notifications: figos.h has fig_notify for apps)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

struct fig_app;

// Internal OS controls for per-app notification-source grants (not part of the app-facing SDK).
uint32_t fig_notification_access(const struct fig_app *app);
void fig_notification_access_set(const struct fig_app *app, uint32_t allowed_sources);
void fig_notification_access_forget(const struct fig_app *app);

void fig_notify_step(float dt);
void fig_notify_draw(void);
/// The touch: true when the card took it.
bool fig_notify_touch(bool on, float x, float y);
bool fig_notify_showing(void);
/// A finger on the card is forgotten (the screen locked): no tap fires.
void fig_notify_touch_cancel(void);

// ----- the kept notifications (the list left of the watch face) -----
#define FIG_NOTES_MAX 20
typedef struct {
    const struct fig_app *app;
    char title[64], text[184];        // (all the CMF watch keeps of a phone's message: 59 and 181 bytes)
    uint32_t id;                     // unique for the run
    double t;                        // fig_now() when it came
    time_t wall;                     // the wall clock then (≤ 1700000000: not set)
} fig_note_t;
int fig_notes_count(void);
/// Kept in the list only, no card or sound (a board's notifications from before figOS started); wall: when it came.
/// The newest one's time as the phone gave it (a board's, right after fig_notify).
void fig_note_set_time(time_t wall);
void fig_note_keep(const struct fig_app *app, const char *title, const char *text, time_t wall);
/// Newest first.
const fig_note_t *fig_note_at(int i);
/// Its index now, −1 when it's gone.
int fig_note_find(uint32_t id);
/// Changes whenever the list does.
uint32_t fig_notes_version(void);
/// Notifications that came since the list was last seen (the face's dot).
int fig_notes_unread(void);
void fig_notes_seen(void);
/// Opened: its app's tap, then it's removed; without one (a phone's message) its whole text on a screen of its own, and
/// it stays in the list / dismissed / all cleared.
void fig_note_open(int i);
void fig_note_dismiss(int i);
void fig_notes_clear(void);
/// When it came: "10:07" with the wall clock set, else "now", "5 min", "2 h".
void fig_note_when(const fig_note_t *n, char *out, int len);
