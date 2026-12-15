// See logring.h.
#include "fig_os.h"
#include "logring.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "console.h"
#include "esp_heap_caps.h"
#include "settings.h"

#ifndef HOST
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

static char *ring;                        // PSRAM, LOGRING_SIZE
static uint32_t head;                     // bytes ever written (the cursor of the next byte)
static atomic_flag busy = ATOMIC_FLAG_INIT;
static uint32_t skipped;

// the last lines, in RTC memory (kept by a panic or a watchdog reset)
#define TAIL 1536
#define TAIL_MAGIC 0x4C415446u            // "FTAL"
typedef struct { uint32_t magic; uint32_t at; char b[TAIL]; } tail_t;
#ifndef HOST
static RTC_NOINIT_ATTR tail_t tailMem;    // RTC slow memory, not internal RAM
#define tail tailMem
#else
static tail_t *tailHost;                  // (the harness: no RTC memory; kept off the static RAM count)
static tail_t *tail_host(void) { if (!tailHost) tailHost = calloc(1, sizeof(tail_t)); return tailHost; }
#define tail (*tail_host())
#endif

static bool secret_word(const char *s, size_t *len)
{
    static const char *const W[] = { "password", "passwd", "pass", "psk", "token", "secret", "bearer", "authorization", "auth", "key", NULL };
    for (int i = 0; W[i]; i++) {
        size_t n = strlen(W[i]);
        if (!strncasecmp(s, W[i], n)) { *len = n; return true; }
    }
    return false;
}
#define NSECRETS 16
static char *secrets[NSECRETS];           // PSRAM; the oldest replaced when full (a value changed: both kept a while)
static int secretNext;
void logring_secret_value(const char *v)
{
    size_t n = v ? strlen(v) : 0;
    if (n < 6 || n > 95) return;
    for (int i = 0; i < NSECRETS; i++) if (secrets[i] && !strcmp(secrets[i], v)) return;
    char *c = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
    if (!c) return;
    memcpy(c, v, n + 1);
    int k = secretNext++ % NSECRETS;
    if (secrets[k]) { memset(secrets[k], 0, strlen(secrets[k])); heap_caps_free(secrets[k]); }
    secrets[k] = c;
}
static bool is_secret_key(const char *key)
{
    for (int i = 0; i < console_secret_count(); i++) if (console_secret_at(i) && !strcmp(console_secret_at(i), key)) return true;
    return false;
}
void logring_secret_setting(const char *key, const char *value) { if (key && is_secret_key(key)) logring_secret_value(value); }
void logring_secret_settings(void)
{
    for (int i = 0; i < console_secret_count(); i++) {
        char v[100];
        if (console_secret_at(i) && settings_get(console_secret_at(i), v, sizeof v)) logring_secret_value(v);
        memset(v, 0, sizeof v);
    }
}

static bool b64(char c) { return isalnum((unsigned char)c) || c == '+' || c == '/' || c == '=' || c == '_' || c == '-'; }

size_t logring_redact(char *s)
{
    static const char R[] = "[redacted]";
    enum { OUTN = 512 };
    static char *out;                     // PSRAM (one caller at a time: under `busy`)
    if (!out && !(out = heap_caps_malloc(OUTN, MALLOC_CAP_SPIRAM))) { s[0] = 0; return 0; }   // can't redact: the line goes
    size_t o = 0, i = 0, n = strlen(s);
    while (i < n && o < OUTN - sizeof R - 1) {
        size_t wl;
        // a known secret's value, anywhere
        bool hit = false;
        for (int k = 0; k < NSECRETS; k++) {
            if (!secrets[k]) continue;
            size_t sl = strlen(secrets[k]);
            if (!strncmp(s + i, secrets[k], sl)) { memcpy(out + o, R, sizeof R - 1); o += sizeof R - 1; i += sl; hit = true; break; }
        }
        if (hit) continue;
        // a secret's name (at a word's start), then a separator, then its value
        if ((i == 0 || !isalnum((unsigned char)s[i - 1])) && secret_word(s + i, &wl)) {
            size_t j = i + wl;
            while (j < n && isalpha((unsigned char)s[j])) j++;              // passphrase, tokens, keys
            size_t k = j;
            if (k < n && (s[k] == '"' || s[k] == '\'') && i > 0 && s[i - 1] == s[k]) k++;   // a quoted name's closing quote
            while (k < n && (s[k] == ' ' || s[k] == '=' || s[k] == ':')) k++;
            size_t wl2;
            if (k > j && k < n && secret_word(s + k, &wl2)) {   // "Authorization: Bearer x": the word after is the value
                if (o + (k - i) >= OUTN - sizeof R - 1) break;
                memcpy(out + o, s + i, k - i); o += k - i; i = k; continue;
            }
            if (k > j && k < n && (s[k] == '"' || s[k] == '\'')) {
                // a quoted value: all of it, to its closing quote (escapes skipped), or to the line's end
                char q = s[k];
                size_t v = k + 1;
                while (v < n && s[v] != q && s[v] != '\n') v += (s[v] == '\\' && v + 1 < n) ? 2 : 1;
                if (v > n) v = n;
                size_t m = k + 1 - i;
                if (o + m >= OUTN - sizeof R - 1) break;
                memcpy(out + o, s + i, m); o += m;
                memcpy(out + o, R, sizeof R - 1); o += sizeof R - 1;
                i = v;                                                      // (the closing quote is kept, as text)
                continue;
            }
            if (k > j && k < n && s[k] != '(' && s[k] != '\n') {
                size_t v = k;
                while (v < n && s[v] != ' ' && s[v] != '"' && s[v] != '\'' && s[v] != ',' && s[v] != ';' && s[v] != '\n' && s[v] != ')') v++;
                bool keep = (v - k) == 3 && !strncmp(s + k, "set", 3);   // the console's "(set)" stays readable
                if (!keep && v > k) {
                    size_t m = k - i;
                    if (o + m >= OUTN - sizeof R - 1) break;
                    memcpy(out + o, s + i, m); o += m;
                    memcpy(out + o, R, sizeof R - 1); o += sizeof R - 1;
                    i = v;
                    continue;
                }
            }
        }
        // a long run of base64 / hex: a key, a token, a hash
        if (b64(s[i]) && (i == 0 || !b64(s[i - 1]))) {
            size_t j = i;
            while (j < n && b64(s[j])) j++;
            if (j - i >= 24) { memcpy(out + o, R, sizeof R - 1); o += sizeof R - 1; i = j; continue; }   // (o < OUTN − |R| − 1: the loop's bound)
        }
        out[o++] = s[i++];
    }
    if (o > 510) o = 510;                 // (the callers' buffers are 512)
    out[o] = 0;
    memcpy(s, out, o + 1);   // (s is at most 511 + NUL: the callers' buffers are 512)
    return o;
}

static void put(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ring[head % LOGRING_SIZE] = s[i];
        head++;
        tail.b[tail.at % TAIL] = s[i];
        tail.at++;
    }
}

void logring_add(const char *line, size_t n)
{
    if (!ring) return;
    static char *buf;                     // PSRAM (under `busy`)
    if (!buf && !(buf = heap_caps_malloc(512, MALLOC_CAP_SPIRAM))) return;
    size_t k = 0;
    for (size_t i = 0; i < n && k < 512 - 2; i++) {
        if (line[i] == 0x1b) { while (i < n && line[i] != 'm') i++; continue; }   // colour codes
        if (line[i] == '\r') continue;
        buf[k++] = line[i];
    }
    buf[k] = 0;
    bool had = k > 0;
    k = logring_redact(buf);
    if (!k) { if (had) skipped++; return; }               // redaction couldn't run: the line isn't kept
    if (buf[k - 1] != '\n') { buf[k++] = '\n'; buf[k] = 0; }
    put(buf, k);
}

#ifndef HOST
static vprintf_like_t orig;
static char *scratch;                     // PSRAM: the line being formatted

static int hook(const char *fmt, va_list ap)
{
    va_list c;
    va_copy(c, ap);
    int r = orig(fmt, ap);
    // formatting needs stack: a task with less than 2 KB left is skipped (counted), never overflowed
    StackType_t *base = pxTaskGetStackStart(NULL);
    char here;
    bool room = base && (size_t)(&here - (char *)base) > 2048;
    if (room && ring && !atomic_flag_test_and_set(&busy)) {
        int n = vsnprintf(scratch, 480, fmt, c);
        if (n > 0) logring_add(scratch, n < 480 ? (size_t)n : 479);
        atomic_flag_clear(&busy);
    } else skipped++;
    va_end(c);
    return r;
}
#endif

static void cmd_logs(const char *a, const char *b)
{
    if (!ring) { printf("@ERR logs: no ring\n"); return; }
    int want = a ? atoi(a) : 40;
    if (want <= 0) want = 40;
    // the last `want` lines: walk back from the head
    uint32_t oldest = head > LOGRING_SIZE ? head - LOGRING_SIZE : 0, at = head;
    int lines = 0;
    while (at > oldest && lines <= want) { at--; if (ring[at % LOGRING_SIZE] == '\n') lines++; }
    if (lines > want) at++;
    printf("@LOGS from %lu to %lu (%lu skipped)\n", (unsigned long)at, (unsigned long)head, (unsigned long)skipped);
    char line[520];
    int k = 0;
    for (; at < head; at++) {
        char ch = ring[at % LOGRING_SIZE];
        if (ch == '\n' || k == (int)sizeof line - 1) { line[k] = 0; printf("@LOG %s\n", line); k = 0; continue; }
        line[k++] = ch;
    }
    if (k) { line[k] = 0; printf("@LOG %s\n", line); }
}

void logring_init(void)
{
    if (ring) return;
    ring = heap_caps_malloc(LOGRING_SIZE, MALLOC_CAP_SPIRAM);
    if (!ring) return;
    if (tail.magic == TAIL_MAGIC && tail.at) {              // the previous boot's last lines
        static const char H[] = "--- the previous boot's last lines ---\n";
        uint32_t n = tail.at < TAIL ? tail.at : TAIL, from = tail.at - n;
        char *copy = heap_caps_malloc(TAIL, MALLOC_CAP_SPIRAM);
        if (copy) {
            for (uint32_t i = 0; i < n; i++) copy[i] = tail.b[(from + i) % TAIL];
            uint32_t s = 0;
            if (n == TAIL) while (s < n && copy[s] != '\n') s++;   // from the first whole line
            for (uint32_t i = 0; i < sizeof H - 1; i++) { ring[head % LOGRING_SIZE] = H[i]; head++; }
            for (uint32_t i = s + (s < n); i < n; i++) { ring[head % LOGRING_SIZE] = copy[i]; head++; }
            static const char E[] = "--- this boot ---\n";
            for (uint32_t i = 0; i < sizeof E - 1; i++) { ring[head % LOGRING_SIZE] = E[i]; head++; }
            heap_caps_free(copy);
        }
    }
    tail.magic = TAIL_MAGIC; tail.at = 0;
#ifndef HOST
    scratch = heap_caps_malloc(480, MALLOC_CAP_SPIRAM);
    if (scratch) orig = esp_log_set_vprintf(hook);
#endif
    fig_console_add("logs", cmd_logs);
}

int logring_read(uint32_t from, char *out, int cap, uint32_t *next, uint32_t *total)
{
    if (!ring) { if (next) *next = 0; if (total) *total = 0; return 0; }
    uint32_t oldest = head > LOGRING_SIZE ? head - LOGRING_SIZE : 0;
    if (from < oldest) from = oldest;
    int n = 0;
    while (from < head && n < cap) out[n++] = ring[from++ % LOGRING_SIZE];
    if (next) *next = from;
    if (total) *total = head;
    return n;
}

uint32_t logring_skipped(void) { return skipped; }

void logring_wipe(void)
{
    while (atomic_flag_test_and_set(&busy)) {}
    if (ring) memset(ring, 0, LOGRING_SIZE);
    head = 0;
    memset(&tail, 0, sizeof tail);                         // (its magic too: the next boot finds no tail)
    for (int i = 0; i < NSECRETS; i++) if (secrets[i]) { memset(secrets[i], 0, strlen(secrets[i])); heap_caps_free(secrets[i]); secrets[i] = NULL; }
    atomic_flag_clear(&busy);
}
