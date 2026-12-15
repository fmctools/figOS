// Helpers for the Link tests: hex, JSON files, failures.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static inline size_t fig_hex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (; s && s[0] && s[1] && n < cap; s += 2) { unsigned b; sscanf(s, "%2x", &b); out[n++] = (uint8_t)b; }
    return n;
}
static inline void tohex(const uint8_t *b, size_t n, char *out) { for (size_t i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", b[i]); out[2 * n] = 0; }
static inline const char *jstr(const cJSON *o, const char *k) { const cJSON *j = cJSON_GetObjectItem(o, k); return cJSON_IsString(j) ? j->valuestring : ""; }
static inline int fail(const char *what, const char *why) { printf("FAIL %s: %s\n", what, why); return 1; }
static inline cJSON *load_json(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1); fread(b, 1, n, f); b[n] = 0; fclose(f);
    cJSON *j = cJSON_Parse(b);
    free(b);
    if (!j) { fprintf(stderr, "%s: not JSON\n", path); exit(2); }
    return j;
}
