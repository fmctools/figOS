// Text editing's pure parts, under the text view (textview.h): UTF-8 boundaries, graphemes, words and what
// delete takes. No drawing and no state: tested alone on the host (tools/host/src/text_edit_test.c).
//
// Offsets are bytes into a UTF-8 string of n bytes (not NUL-terminated). Every function keeps them in 0…n and never
// returns one inside a character. A malformed byte counts as a character of its own (so a broken string still edits).
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// The code point at byte i (i < n) and its length in bytes (1 for a malformed byte); 0xFFFD for one.
uint32_t fig_utf8_at(const char *s, int n, int i, int *len);
/// The next / previous code point boundary after / before i (n / 0 at the ends).
int fig_utf8_next(const char *s, int n, int i);
int fig_utf8_prev(const char *s, int n, int i);
/// i on a code point boundary (0 and n are).
bool fig_utf8_boundary(const char *s, int n, int i);

/// Graphemes, as the eye sees characters: a code point and what extends it (combining marks, variation selectors,
/// emoji modifiers and tags, a zero-width joiner and what it joins). A small table, no ICU.
int fig_text_grapheme_next(const char *s, int n, int i);
int fig_text_grapheme_prev(const char *s, int n, int i);
/// i clamped to 0…n and moved back to the grapheme boundary at or before it.
int fig_text_snap(const char *s, int n, int i);

/// A word's characters: letters and digits (any script), the apostrophes ' and ’, the hyphen.
bool fig_text_word_cp(uint32_t c);
/// The word at i: the one i is inside or at the start of, else the one ending at i. False: none there (i between two
/// non-word characters). *a…*b is its byte range.
bool fig_text_word_at(const char *s, int n, int i, int *a, int *b);
/// Where a delete before the caret starts: the spaces before it and the word before them; a punctuation mark alone; a
/// line break alone. caret itself when there's nothing before it.
int fig_text_delete_back_from(const char *s, int n, int caret);
/// The common prefix and suffix of two texts, on grapheme-safe (code point) boundaries: a…a+del of `old` became
/// a…a+ins of `cur` (the one op that turns old into cur; del = ins = 0 when they are equal).
void fig_text_diff(const char *old, int on, const char *cur, int cn, int *a, int *del, int *ins);
