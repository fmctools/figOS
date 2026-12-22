// The phone's apps, for their notifications (phone_apps.c, made by phone_apps.py). They aren't registered: they have no
// screens, only a name, a colour and an icon, so a tap on one's notification shows its text (sys/notify.c).
#pragma once
#include <stdint.h>
#include "figos.h"

/// The app of the stock's app type (its message list entry's byte 1); one it doesn't name: "Notification", a bell.
const fig_app_t *phone_app(uint8_t type);
/// The stock's types whose bundle ids firmware/pack.py gave to other apps; 0xFF ends it.
extern const uint8_t PHONE_TYPES_TAKEN[];
