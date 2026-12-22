// Permissions and the microphone. An app asks once; the system asks the user
// with a dialog in the app's colours, remembers the answer (in the system's secret store, which apps can't write) and
// lets the user change it in Settings › Apps › the app. Three permissions: the microphone, health data (heart rate and
// the health records: fig_health.h) and location (the GPS: fig_gps.h). Health and location are asked for by their own
// start calls; the mic by the app (below).
//
//   if (fig_permission(&APP, FIG_PERM_MIC) != FIG_PERM_ALLOWED) fig_permission_request(&APP, FIG_PERM_MIC, answered, NULL);
//   else if (fig_mic_start(&APP)) { … hold to talk … }   pcm = fig_mic_stop(&APP, &n);
//
// The mic records only for an app allowed it, and only while one of its screens is on top with the screen on: when
// it isn't (another screen, the face, a lock, the launcher), the system stops the recording and throws it away. While
// it records, the system shows the live-mic indicator at the top of the screen over everything.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct fig_app;

#define FIG_MIC_RATE 16000                  // samples a second, mono, 16 bits

typedef enum {
    FIG_PERM_MIC = 0,
    FIG_PERM_HEALTH,                    // heart rate and the health records (fig_health.h)
    FIG_PERM_LOCATION,                  // the GPS (fig_gps.h)
    FIG_PERM_KINDS
} fig_perm_kind_t;
typedef enum { FIG_PERM_ASK = 0, FIG_PERM_ALLOWED, FIG_PERM_DENIED } fig_perm_t;

/// What the user said (ASK: not asked yet). Health data is ALLOWED without asking for a built-in app whose .needs has
/// FIG_HW_HEART or FIG_HW_HEALTH, until the user turns it off in Settings.
fig_perm_t fig_permission(const struct fig_app *app, fig_perm_kind_t kind);
/// Asks the user when it's ASK (a system dialog: "Allow Notes to use the microphone?"), else answers at once with what
/// they said. answer(allowed, ctx) runs on the frame loop; a dialog swiped away answers false and asks again next time.
void fig_permission_request(const struct fig_app *app, fig_perm_kind_t kind, void (*answer)(bool allowed, void *ctx), void *ctx);

/// Starts recording (16 kHz mono, at most 30 s) for app: false when it isn't allowed, none of its screens is on top,
/// the screen is locked, or the mic is busy.
bool fig_mic_start(const struct fig_app *app);
/// Stops; the samples (PSRAM, valid until the next start) and how many. NULL (and *n 0) when app wasn't recording or
/// the system stopped it.
const int16_t *fig_mic_stop(const struct fig_app *app, size_t *n);
/// The mic records now (for any app); its level 0…1.
bool fig_mic_live(void);
float fig_mic_level(void);
/// Seconds recorded so far (0 when not recording).
float fig_mic_seconds(void);
/// The recording fig_mic_stop last returned has speech in it (voice activity: about 200 ms of frames 12 dB
/// over the clip's own floor). A clip without it is silence, a tap or the room: drop it, whatever its length.
bool fig_mic_speech(void);

