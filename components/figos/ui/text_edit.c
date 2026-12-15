// Text editing's pure parts (text_edit.h): UTF-8, graphemes, words, delete, diff.
#include "fig_os.h"
#include "fig_text_edit.h"

#include <stddef.h>

static inline bool cont(uint8_t b) { return (b & 0xC0) == 0x80; }

uint32_t fig_utf8_at(const char *s, int n, int i, int *len)
{
    const uint8_t *u = (const uint8_t *)s;
    *len = 1;
    if (i < 0 || i >= n) return 0;
    uint8_t b = u[i];
    if (b < 0x80) return b;
    int k; uint32_t c, min;
    if (b >= 0xC2 && b <= 0xDF) { k = 2; c = b & 0x1F; min = 0x80; }
    else if (b >= 0xE0 && b <= 0xEF) { k = 3; c = b & 0x0F; min = 0x800; }
    else if (b >= 0xF0 && b <= 0xF4) { k = 4; c = b & 0x07; min = 0x10000; }
    else return 0xFFFD;                                    // a continuation byte or C0, C1, F5…FF: malformed, one byte
    if (i + k > n) return 0xFFFD;
    for (int j = 1; j < k; j++) {
        if (!cont(u[i + j])) return 0xFFFD;
        c = (c << 6) | (u[i + j] & 0x3F);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0xFFFD;   // overlong, out of range, a surrogate
    *len = k;
    return c;
}

int fig_utf8_next(const char *s, int n, int i)
{
    if (i < 0) return 0;
    if (i >= n) return n;
    int l;
    fig_utf8_at(s, n, i, &l);
    return i + l;
}

int fig_utf8_prev(const char *s, int n, int i)
{
    if (i > n) i = n;
    if (i <= 0) return 0;
    for (int k = 2; k <= 4 && i - k >= 0; k++) {            // a sequence of k bytes ending at i, read forward
        int l;
        if (cont((uint8_t)s[i - k])) continue;
        fig_utf8_at(s, n, i - k, &l);
        if (l == k) return i - k;
        break;                                             // its lead byte is there and doesn't reach i
    }
    return i - 1;
}

bool fig_utf8_boundary(const char *s, int n, int i)
{
    if (i <= 0 || i >= n) return i == 0 || i == n;
    if (!cont((uint8_t)s[i])) return true;
    for (int j = i - 1; j >= 0 && j >= i - 3; j--) {          // the lead byte before it: does its character reach past i?
        if (cont((uint8_t)s[j])) continue;
        int l;
        fig_utf8_at(s, n, j, &l);
        return j + l <= i;
    }
    return true;                                           // continuation bytes with no lead: each one its own
}

// ----- graphemes -----

static bool extender(uint32_t c)
{
    return (c >= 0x0300 && c <= 0x036F) || (c >= 0x0483 && c <= 0x0489) || (c >= 0x0591 && c <= 0x05BD) ||
           (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) || (c >= 0x0900 && c <= 0x0903) ||
           (c >= 0x093A && c <= 0x094F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           c == 0x200C || c == 0x200D || (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) ||
           (c >= 0xFE20 && c <= 0xFE2F) || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0020 && c <= 0xE007F) ||
           (c >= 0xE0100 && c <= 0xE01EF);
}
static bool regional(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }

int fig_text_grapheme_next(const char *s, int n, int i)
{
    if (i < 0) return 0;
    if (i >= n) return n;
    int l;
    uint32_t c = fig_utf8_at(s, n, i, &l), prev = c;
    int j = i + l;
    if (c == '\r' && j < n && s[j] == '\n') return j + 1;
    if (c == '\n' || c == '\r') return j;
    if (regional(c) && j < n && regional(fig_utf8_at(s, n, j, &l))) { j += l; prev = 0; }   // a flag: two of them
    while (j < n) {
        uint32_t d = fig_utf8_at(s, n, j, &l);
        if (prev == 0x200D && d != '\n' && d != '\r') { j += l; prev = d; continue; }     // what a joiner joins
        if (!extender(d)) break;
        j += l; prev = d;
    }
    return j;
}

/// Where graphemes can be counted from, at or before i: just after the line break before it (or the start).
static int para_start(const char *s, int i)
{
    while (i > 0 && s[i - 1] != '\n') i--;
    return i;
}

int fig_text_grapheme_prev(const char *s, int n, int i)
{
    if (i > n) i = n;
    if (i <= 0) return 0;
    if (s[i - 1] == '\n') return (i >= 2 && s[i - 2] == '\r') ? i - 2 : i - 1;
    int j = para_start(s, i - 1), last = j;
    while (j < i) { last = j; j = fig_text_grapheme_next(s, n, j); }
    return last;
}

int fig_text_snap(const char *s, int n, int i)
{
    if (i <= 0) return 0;
    if (i >= n) return n;
    int j = para_start(s, i), last = j;
    while (j <= i) { last = j; if (j >= n) break; j = fig_text_grapheme_next(s, n, j); }
    return last;
}

// ----- words -----

bool fig_text_word_cp(uint32_t c)
{
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '\'' || c == '-';
    if (c == 0x2019 || c == 0x2011) return true;                                          // ’ and the no-break hyphen
    if (extender(c)) return true;                                                         // marks belong to their letter
    if (c <= 0xBF) return c == 0xAA || c == 0xB2 || c == 0xB3 || c == 0xB5 || c == 0xB9 || c == 0xBA;
    if (c == 0xD7 || c == 0xF7 || c == 0xFFFD) return false;
    if (c >= 0x2000 && c <= 0x2BFF) return false;                                         // punctuation, currency, symbols, arrows
    if (c >= 0x3000 && c <= 0x303F) return false;                                         // CJK punctuation
    if ((c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20) ||
        (c >= 0xFF3B && c <= 0xFF40) || (c >= 0xFF5B && c <= 0xFF65)) return false;      // full-width punctuation
    if (c >= 0x1F000 && c <= 0x1FAFF) return false;                                       // emoji
    if (c >= 0xE000 && c <= 0xF8FF) return false;                                         // private use
    return true;
}
static bool joiner(uint32_t c) { return c == '\'' || c == '-' || c == 0x2019 || c == 0x2011; }

static uint32_t cp_before(const char *s, int n, int i, int *at)
{
    *at = fig_utf8_prev(s, n, i);
    int l;
    return fig_utf8_at(s, n, *at, &l);
}

bool fig_text_word_at(const char *s, int n, int i, int *a, int *b)
{
    if (!s || n <= 0) return false;
    if (i < 0) i = 0;
    if (i > n) i = n;
    i = fig_text_snap(s, n, i);
    int l, p;
    int start;
    if (i < n && fig_text_word_cp(fig_utf8_at(s, n, i, &l))) start = i;
    else if (i > 0 && fig_text_word_cp(cp_before(s, n, i, &p))) start = p;
    else return false;
    int x = start, y = start;
    while (x > 0) { uint32_t c = cp_before(s, n, x, &p); if (!fig_text_word_cp(c)) break; x = p; }
    while (y < n) { uint32_t c = fig_utf8_at(s, n, y, &l); if (!fig_text_word_cp(c)) break; y += l; }
    // apostrophes and hyphens at its ends are quotes and dashes, not the word ('hello' → hello), unless that's all it is
    int x2 = x, y2 = y;
    while (x2 < y2 && joiner(fig_utf8_at(s, n, x2, &l))) x2 += l;
    while (y2 > x2 && joiner(cp_before(s, n, y2, &p))) y2 = p;
    if (x2 < y2) { x = x2; y = y2; }
    *a = fig_text_snap(s, n, x);
    *b = y;
    return true;
}

int fig_text_delete_back_from(const char *s, int n, int caret)
{
    if (caret > n) caret = n;
    if (caret <= 0) return 0;
    caret = fig_text_snap(s, n, caret);
    int a = caret, p;
    while (a > 0 && s[a - 1] == ' ') a--;
    if (a > 0) {
        uint32_t c = cp_before(s, n, a, &p);
        if (c != '\n' && !fig_text_word_cp(c)) a = fig_text_grapheme_prev(s, n, a);   // a punctuation mark on its own
        else while (a > 0 && fig_text_word_cp(cp_before(s, n, a, &p))) a = fig_text_grapheme_prev(s, n, a);
    }
    if (a == caret && a > 0) a = fig_text_grapheme_prev(s, n, a);                     // a line break
    return a;
}

void fig_text_diff(const char *old, int on, const char *cur, int cn, int *a, int *del, int *ins)
{
    int m = on < cn ? on : cn, p = 0;
    while (p < m && old[p] == cur[p]) p++;
    while (p > 0 && !(fig_utf8_boundary(old, on, p) && fig_utf8_boundary(cur, cn, p))) p--;
    int q = 0;                                             // the common suffix, not overlapping the prefix
    while (q < m - p && old[on - 1 - q] == cur[cn - 1 - q]) q++;
    while (q > 0 && !(fig_utf8_boundary(old, on, on - q) && fig_utf8_boundary(cur, cn, cn - q))) q--;
    *a = p;
    *del = on - q - p;
    *ins = cn - q - p;
}
