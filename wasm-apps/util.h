// What this folder's apps share: strings without printf, settings as numbers, a spring.
#pragma once
#include <math.h>
#include <string.h>
#include "figos_app.h"

#define LEN(s) ((int)strlen(s))
/// Appends s (and v) at n in b; the new length.
static inline int put(char *b, int n, const char *s) { int l = LEN(s); memcpy(b + n, s, (size_t)l); return n + l; }
static inline int putn(char *b, int n, int v) { return n + fig_itoa(v, b + n); }
static inline int put2(char *b, int n, int v) { b[n] = (char)('0' + v / 10 % 10); b[n + 1] = (char)('0' + v % 10); return n + 2; }

static inline int load_int(const char *key, int def, int lo, int hi)
{
    char b[16];
    int n = fig_setting_get(key, LEN(key), b, sizeof b), v = 0, i = 0;
    if (n < 1 || n > (int)sizeof b) return def;
    int neg = b[0] == '-';
    for (i = neg; i < n && b[i] >= '0' && b[i] <= '9' && v < 100000000; i++) v = v * 10 + b[i] - '0';
    v = neg ? -v : v;
    return v < lo ? lo : v > hi ? hi : v;
}
static inline void save_int(const char *key, int v) { char b[16]; fig_setting_set(key, LEN(key), b, fig_itoa(v, b)); }

typedef struct { float v, to, sp; } spring_t;
static inline void spring(spring_t *s, float dt, float k, float damp)
{
    if (s->v == s->to && !s->sp) return;
    if (dt > 0.05f) dt = 0.05f;
    float c = 2 * damp * sqrtf(k), h = dt / 4;
    for (int i = 0; i < 4; i++) { s->sp += (k * (s->to - s->v) - c * s->sp) * h; s->v += s->sp * h; }
    if (fabsf(s->to - s->v) < 0.0007f && fabsf(s->sp) < 0.02f) { s->v = s->to; s->sp = 0; }
}
