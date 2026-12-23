// `figos-host textview-test`: the text view's pure parts (text_edit.h) and its editing (textview.h: offsets, bounds,
// undo, dictation) checked without drawing, and a text layer made when the heap is short. Part of make test.
#include <stdio.h>
#include <string.h>

#include "fig_os.h"
#include "textview.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define S(x) x, (int)strlen(x)

static void utf8(void)
{
    const char *s = "a\xC3\xA9" "b";                        // a é b
    CHECK(fig_utf8_next(S(s), 0) == 1);
    CHECK(fig_utf8_next(S(s), 1) == 3);
    CHECK(fig_utf8_prev(S(s), 3) == 1);
    CHECK(!fig_utf8_boundary(S(s), 2));
    CHECK(fig_utf8_boundary(S(s), 3));
    int l;
    CHECK(fig_utf8_at(S(s), 1, &l) == 0xE9 && l == 2);
    const char *bad = "a\x80\xC3" "b\xF0\x9F\x98";          // a stray continuation, a cut lead, a cut emoji
    int n = (int)strlen(bad);
    CHECK(fig_utf8_next(bad, n, 1) == 2);
    CHECK(fig_utf8_next(bad, n, 2) == 3);
    CHECK(fig_utf8_prev(bad, n, 2) == 1);
    CHECK(fig_utf8_next(bad, n, 4) == 5);                    // F0 9F 98 cut off: one byte each
    CHECK(fig_utf8_prev(bad, n, n) == n - 1);
    for (int i = 0; i <= n; i++) CHECK(fig_utf8_next(bad, n, fig_utf8_prev(bad, n, i)) >= i || i == 0);
    CHECK(fig_utf8_at("\xC0\xAF", 2, 0, &l) == 0xFFFD && l == 1);   // overlong
    const char *eu = "\xE2\x82\xAC", *em = "\xF0\x9F\x98\x80";        // €, 😀: never a boundary inside
    CHECK(!fig_utf8_boundary(eu, 3, 1) && !fig_utf8_boundary(eu, 3, 2));
    CHECK(!fig_utf8_boundary(em, 4, 1) && !fig_utf8_boundary(em, 4, 2) && !fig_utf8_boundary(em, 4, 3));
    for (int i = 1; i <= n; i++) CHECK(fig_utf8_boundary(bad, n, i) == (fig_utf8_next(bad, n, fig_utf8_prev(bad, n, i)) == i));
    CHECK(fig_utf8_at("\xED\xA0\x80", 3, 0, &l) == 0xFFFD && l == 1);   // a surrogate
}

static void graphemes(void)
{
    const char *e = "e\xCC\x81x";                            // e + combining acute, x
    CHECK(fig_text_grapheme_next(S(e), 0) == 3);
    CHECK(fig_text_grapheme_prev(S(e), 3) == 0);
    CHECK(fig_text_snap(S(e), 2) == 0);
    const char *fam = "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7!";   // 👩‍👧!
    CHECK(fig_text_grapheme_next(S(fam), 0) == 11);
    const char *flags = "\xF0\x9F\x87\xA7\xF0\x9F\x87\xB7\xF0\x9F\x87\xB2\xF0\x9F\x87\xBD";   // 🇧🇷🇲🇽
    CHECK(fig_text_grapheme_next(S(flags), 0) == 8);
    CHECK(fig_text_grapheme_next(S(flags), 8) == 16);
    CHECK(fig_text_grapheme_prev(S(flags), 16) == 8);
    const char *nl = "ab\ncd";
    CHECK(fig_text_grapheme_prev(S(nl), 3) == 2);
    CHECK(fig_text_grapheme_next(S(nl), 2) == 3);
}

static void words(void)
{
    const char *s = "Call the dentist's office, before noon.";
    int a, b;
    CHECK(fig_text_word_at(S(s), 10, &a, &b) && a == 9 && b == 18);   // dentist's
    CHECK(fig_text_word_at(S(s), 4, &a, &b) && a == 0 && b == 4);     // at the end of "Call"
    CHECK(fig_text_word_at(S(s), 25, &a, &b) && a == 19 && b == 25);  // "office" from its end (at the comma)
    CHECK(!fig_text_word_at(S(s), 26, &a, &b));                // between the comma and a space: none
    CHECK(!fig_text_word_at(" , ", 3, 1, &a, &b));
    const char *q = "say 'hello' now";
    CHECK(fig_text_word_at(S(q), 6, &a, &b) && a == 5 && b == 10);    // the quotes aren't the word
    const char *u = "S\xC3\xA3o Paulo";                       // São
    CHECK(fig_text_word_at(S(u), 2, &a, &b) && a == 0 && b == 4);
    // delete before the cursor
    const char *d = "one two.  three";
    CHECK(fig_text_delete_back_from(S(d), 15) == 10);         // "three"
    CHECK(fig_text_delete_back_from(S(d), 10) == 7);          // the spaces and the full stop alone
    CHECK(fig_text_delete_back_from(S(d), 7) == 4);           // "two"
    CHECK(fig_text_delete_back_from(S(d), 0) == 0);
    const char *br = "ab\ncd";
    CHECK(fig_text_delete_back_from(S(br), 3) == 2);          // a line break alone
    CHECK(fig_text_delete_back_from("a\xC3\xA9", 3, 3) == 0); // the word, whole characters
}

static void diff(void)
{
    int a, d, i;
    fig_text_diff(S("hello world"), S("hello brave world"), &a, &d, &i);
    CHECK(a == 6 && d == 0 && i == 6);
    fig_text_diff(S("caf\xC3\xA9"), S("caf\xC3\xA8"), &a, &d, &i);   // é → è: the whole character, never half
    CHECK(a == 3 && d == 2 && i == 2);
    fig_text_diff(S("x\xF0\x9F\x98\x80y"), S("x\xF0\x9F\x98\x83y"), &a, &d, &i);   // 😀 → 😃: the whole emoji
    CHECK(a == 1 && d == 4 && i == 4);
    fig_text_diff(S("same"), S("same"), &a, &d, &i);
    CHECK(d == 0 && i == 0);
    fig_text_diff(S("aaa"), S("aa"), &a, &d, &i);
    CHECK(d == 1 && i == 0 && a + d <= 3);
}

static int changes;
static fig_text_op_t lastOp;
static char lastIns[64];
static void changed(fig_textview_t *tv, const fig_text_op_t *op)
{
    (void)tv; changes++; lastOp = *op;
    snprintf(lastIns, sizeof lastIns, "%.*s", op->n, op->ins);
    lastOp.ins = lastIns;
}

static bool text_is(fig_textview_t *tv, const char *want)
{
    int n;
    const char *t = fig_textview_text(tv, &n);
    if (n != (int)strlen(want) || memcmp(t, want, (size_t)n)) { fprintf(stderr, "  text is \"%s\", want \"%s\"\n", t, want); return false; }
    return true;
}

static int at(fig_textview_t *tv, const char *w) { int n; const char *t = fig_textview_text(tv, &n); const char *h = strstr(t, w); return h ? (int)(h - t) : -1; }
static void view(void)
{
    fig_textview_t *tv = fig_textview_alloc(NULL);
    CHECK(tv != NULL);
    if (!tv) return;
    tv->editable = true; tv->title_first_line = true; tv->on_change = changed;
    CHECK(fig_textview_set(tv, S("Dentist\nCall before noon and move it.")));
    fig_textview_step(tv, 1 / 60.0f);
    CHECK(fig_textview_state(tv) == FIG_TV_IDLE);
    fig_textview_caret(tv, at(tv, "noon"));
    CHECK(fig_textview_state(tv) == FIG_TV_CURSOR);
    int noon = at(tv, "noon") + 4;
    fig_textview_caret(tv, noon);                            // after "noon"
    CHECK(fig_textview_insert(tv, S(" today")));
    CHECK(text_is(tv, "Dentist\nCall before noon today and move it."));
    CHECK(lastOp.at == noon && lastOp.del == 0 && lastOp.n == 6);
    CHECK(fig_textview_delete_back(tv));                     // "today" (and not the space before it)
    CHECK(text_is(tv, "Dentist\nCall before noon  and move it."));
    CHECK(fig_textview_undo(tv));
    CHECK(text_is(tv, "Dentist\nCall before noon today and move it."));
    CHECK(fig_textview_undo(tv));
    CHECK(text_is(tv, "Dentist\nCall before noon and move it."));
    CHECK(!fig_textview_undo(tv));
    // a selection replaced by dictation, with spaces fixed around it
    int n0 = at(tv, "noon");
    fig_textview_select(tv, n0, n0 + 4);                     // "noon"
    int a, b; fig_textview_range(tv, &a, &b);
    CHECK(a == n0 && b == n0 + 4 && fig_textview_state(tv) == FIG_TV_SELECTION);
    CHECK(fig_textview_pending(tv, 7));
    char before[16], after[16];
    fig_textview_context(tv, before, sizeof before, after, sizeof after);
    CHECK(strlen(before) == 15 && !strcmp(before, "st\nCall before ") && !strcmp(after, " and move it."));
    fig_textview_pending_wait(tv, 7, NULL);
    CHECK(!fig_textview_resolve(tv, 8, S("x")));             // another id: nothing
    CHECK(fig_textview_resolve(tv, 7, S("  Thursday at 5 ")));
    CHECK(text_is(tv, "Dentist\nCall before Thursday at 5 and move it."));
    fig_textview_range(tv, &a, &b);
    CHECK(a == at(tv, " and") && b == a);                    // the cursor after the words
    CHECK(fig_textview_undo(tv));
    CHECK(text_is(tv, "Dentist\nCall before noon and move it."));
    // at a cursor with no space around: one each side
    fig_textview_caret(tv, at(tv, "Call") + 4);              // after "Call"
    CHECK(fig_textview_pending(tv, 9));
    CHECK(fig_textview_resolve(tv, 9, S("me")));
    CHECK(text_is(tv, "Dentist\nCall me before noon and move it."));
    // a change before the pill moves it; one over its words removes it
    fig_textview_select(tv, at(tv, "move"), at(tv, "move") + 4);
    CHECK(fig_textview_pending(tv, 11));
    fig_textview_caret(tv, at(tv, "Call"));
    CHECK(fig_textview_insert(tv, S("Now ")));
    bool listening;
    CHECK(fig_textview_pending_id(tv, &listening) == 11 && listening);
    CHECK(fig_textview_resolve(tv, 11, S("shift")));
    CHECK(text_is(tv, "Dentist\nNow Call me before noon and shift it."));
    // bounds: a text at the limit takes nothing more; a cut text ends on a whole character
    static char big[FIG_TEXT_MAX + 8];
    memset(big, 'a', sizeof big);
    big[FIG_TEXT_MAX - 1] = (char)0xC3; big[FIG_TEXT_MAX] = (char)0xA9;   // é across the limit
    CHECK(!fig_textview_set(tv, big, FIG_TEXT_MAX + 4));
    int n; const char *t = fig_textview_text(tv, &n);
    CHECK(n == FIG_TEXT_MAX - 1 && (unsigned char)t[n - 1] == 'a');
    fig_textview_caret(tv, n);
    CHECK(fig_textview_insert(tv, S("b")));
    CHECK(!fig_textview_insert(tv, S("c")));                 // full
    // undo is 32 deep
    CHECK(fig_textview_set(tv, S("x")));
    for (int i = 0; i < 40; i++) { fig_textview_caret(tv, 1 + i); fig_textview_insert(tv, S("y")); }
    CHECK(fig_textview_undo_depth(tv) == 32);
    for (int i = 0; i < 32; i++) fig_textview_undo(tv);
    CHECK(fig_textview_text(tv, &n) && n == 9);              // the 8 oldest stay
    // read only: no cursor
    tv->editable = false;
    fig_textview_step(tv, 1 / 60.0f);
    fig_textview_caret(tv, 0);
    CHECK(fig_textview_state(tv) == FIG_TV_IDLE);
    fig_textview_free(tv);
}

// a text layer the heap has no block for (the watch's heap): an older layer goes and it's made, not left undrawn
static void no_memory(void)
{
    extern void host_alloc_fail(int pool, int n);
    CHECK(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, "an older text", 0, 1, FIG_TEXT_LEFT) != NULL);
    host_alloc_fail(1, 1);
    CHECK(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, "no block for this one", 0, 1, FIG_TEXT_LEFT) != NULL);
}

int textview_test(void)
{
    utf8(); graphemes(); words(); diff(); view(); no_memory();
    printf("textview: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
