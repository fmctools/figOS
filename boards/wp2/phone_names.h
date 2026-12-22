#pragma once
#include <stdbool.h>
#include <stddef.h>

/// The app's name from its bundle id, cut to cap - 1 bytes; "" when the id says none.
void phone_name(const char *id, char *out, size_t cap);
