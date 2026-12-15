// The log ring: every log line, redacted, in a 64 KB ring in PSRAM, readable from the console
// (`logs`) and over figOS Link (a paired host's `sys/logs` request: link/SPEC.md §5.7); the last 1.5 KB also in RTC
// memory, so the lines before a panic or a watchdog reset are there at the next boot. Redaction happens as a line is
// taken: a value after pass, password, psk, token, secret, key, auth or bearer (a quoted one whole, to its closing
// quote), and any run of 24 or more base64/hex characters, become "[redacted]"; a line that can't be redacted (no
// memory) is dropped, never kept as it was. The USB console still prints the raw line: it's the developer's own cable.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOGRING_SIZE (64 * 1024)

/// Hooks ESP-IDF's log output (esp_log_set_vprintf) and adds the previous boot's last lines (RTC) to the ring.
void logring_init(void);
/// A line in (the hook's, and the tests'); it's redacted first.
void logring_add(const char *line, size_t n);
/// A secret's value (the Wi-Fi password, a hub token: the settings console_secret names), redacted wherever it
/// appears; kept in PSRAM (the last 16, of 6–95 bytes). settings_init registers the console_secret settings' values
/// (before Wi-Fi, Link or an app can log), settings_set a new value of one before it's written, console_secret the
/// value a key has when it's named.
void logring_secret_value(const char *v);
void logring_secret_setting(const char *key, const char *value);
void logring_secret_settings(void);
/// The ring, the RTC tail and the secrets' values gone (a factory reset's end: nothing of before is exported again).
void logring_wipe(void);
/// Redacts a line in place (NUL-terminated); returns its new length.
size_t logring_redact(char *s);
/// Reads from the byte cursor `from` (0: the oldest kept): up to cap bytes into out; *next is the cursor after them,
/// *total the cursor of the newest byte. Returns the bytes read.
int logring_read(uint32_t from, char *out, int cap, uint32_t *next, uint32_t *total);
/// Lines skipped (a task with too little stack to format them, or two at once).
uint32_t logring_skipped(void);
