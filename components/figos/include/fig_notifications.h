// Notification-source access for apps. Apps declare the sources they want in fig_app_t.notification_sources
// (native) or FIG_NOTIFY_SOURCES("...") (WebAssembly). The user grants all, selected sources, or none in
// Settings > Apps > <app> > Notifications. Access controls tap routing; notifications still arrive and are shown.
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct fig_app;

typedef enum {
    FIG_NOTIFY_SOURCE_MESSAGES  = 1u << 0,
    FIG_NOTIFY_SOURCE_WHATSAPP  = 1u << 1,
    FIG_NOTIFY_SOURCE_TELEGRAM  = 1u << 2,
    FIG_NOTIFY_SOURCE_MESSENGER = 1u << 3,
    FIG_NOTIFY_SOURCE_FACEBOOK  = 1u << 4,
    FIG_NOTIFY_SOURCE_INSTAGRAM = 1u << 5,
    FIG_NOTIFY_SOURCE_DISCORD   = 1u << 6,
    FIG_NOTIFY_SOURCE_GMAIL     = 1u << 7,
    FIG_NOTIFY_SOURCE_OUTLOOK   = 1u << 8,
    FIG_NOTIFY_SOURCE_PHONE     = 1u << 9,
    FIG_NOTIFY_SOURCE_OTHER     = 1u << 10,
    FIG_NOTIFY_SOURCE_ALL       = (1u << 11) - 1u
} fig_notification_source_t;

typedef struct {
    uint32_t source;                 // one FIG_NOTIFY_SOURCE_* bit
    const char *source_name;         // e.g. "WhatsApp"
    const char *title;               // notification title (often sender)
    const char *text;                // notification body
    uint32_t id;                     // which notification this is: unique while the watch runs (0: not kept)
    uint32_t time;                   // when the phone got it, UTC seconds (0: not known)
} fig_notification_t;

/// Names are stable lower-case manifest tokens, or display names when returned by source_name().
uint32_t fig_notification_source_from_name(const char *name);
uint32_t fig_notification_source_at(unsigned index);
const char *fig_notification_source_name(uint32_t source);

/// The sources this app currently has permission to handle (always a subset of its requested mask).
uint32_t fig_notification_access(const struct fig_app *app);
