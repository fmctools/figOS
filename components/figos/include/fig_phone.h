// The paired phone (`fig_has(FIG_HW_PHONE)`: a watch whose system talks to a phone app, the CMF Watch Pro 2 and
// Nothing X): whether it's connected, the music it plays, and the weather it last sent. Its notifications already come
// as figOS's own. Nothing here needs a permission: the user chose what their phone shares.
//
//   fig_media_t m; if (fig_media_get(&m) && m.available) … m.title, m.playing …
//   tap:  fig_media_cmd(m.playing ? FIG_MEDIA_PAUSE : FIG_MEDIA_PLAY);
//   fig_weather_t w; if (fig_weather_get(&w)) … w.temp_c, w.city …
//
// Cheap to call every frame (each is read from the system at most once a second). Scenarios and the board's console
// play them: `console watch phone on|off`, `console watch media playing|paused TITLE|ARTIST`, `console watch media off`,
// `console watch weather TEMP CODE CITY`, `console watch weather off`.
#pragma once
#include <stdbool.h>
#include <time.h>
#include <stdint.h>

// CMF Watch Pro 2 stock notification source IDs. Used to attach matching app artwork to bridged notifications.
enum {
    FIG_PHONE_APP_MESSAGES = 0x00,
    FIG_PHONE_APP_WHATSAPP = 0x08,
    FIG_PHONE_APP_TELEGRAM = 0x0C,
    FIG_PHONE_APP_MESSENGER = 0x0D,
    FIG_PHONE_APP_FACEBOOK = 0x11,
    FIG_PHONE_APP_INSTAGRAM = 0x12,
    FIG_PHONE_APP_DISCORD = 0x15,
    FIG_PHONE_APP_GMAIL = 0x1B,
    FIG_PHONE_APP_OUTLOOK = 0x1D,
    FIG_PHONE_APP_PHONE = 0xFD,
};
struct fig_app;
/// Notification app attribution for a CMF stock source ID; unknown IDs use the generic Other apps identity.
/// These descriptors are for notification attribution, not launcher registration.

/// The phone is connected now.
bool fig_phone_linked(void);

typedef struct {
    bool available;                      // the phone plays something (or paused it) that can be controlled
    bool playing;
    char title[64], artist[64];          // UTF-8, "" when it didn't say
} fig_media_t;
typedef enum { FIG_MEDIA_PLAY = 1, FIG_MEDIA_PAUSE, FIG_MEDIA_PREVIOUS, FIG_MEDIA_NEXT, FIG_MEDIA_VOLUME_UP,
               FIG_MEDIA_VOLUME_DOWN } fig_media_cmd_t;

/// What the phone plays; false: no phone or no media.
bool fig_media_get(fig_media_t *out);
/// Sends a command to the phone's player. FIG_OK; FIG_ERR_OFFLINE (no phone, or nothing to control);
/// FIG_ERR_UNSUPPORTED (no phone on this device).
int fig_media_cmd(fig_media_cmd_t cmd);

#define FIG_WEATHER_HOURS 24
#define FIG_WEATHER_DAYS 7
#define FIG_WEATHER_NONE (-999)          // a temperature not given
/// The phone's last forecast, in °C (Fahrenheit is the app's to convert, from its own setting). A condition `code` is
/// the phone app's own (1…26; 0: none): show it as an icon of your own or not at all, never as text.
typedef struct {
    char city[33];                       // UTF-8
    int temp_c, code;                    // now
    int first_hour;                      // the local hour of hour[0]
    struct { int temp_c, code; } hour[FIG_WEATHER_HOURS];             // hour[i]: (first_hour + i) % 24
    struct { int lo_c, hi_c, code; } day[FIG_WEATHER_DAYS];          // day[0]: today
    time_t sunrise, sunset;              // UTC (0: not given)
    time_t received;                     // UTC: when the phone sent it (0: unknown); it's dropped at midnight
} fig_weather_t;

/// The forecast; false: none (no phone, or none sent since midnight).
bool fig_weather_get(fig_weather_t *out);
