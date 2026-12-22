// The text view (textview.h, API 1.14). design/round-shell/notes.md; the prototype's numbers (prototype/notes.js TV,
// TOOL, handlePos, placeLoupe, lineXf) are used as they are.
#include "fig_os.h"
#include "textview.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fig_perm.h"
#include "figos.h"
#include "shapes.h"
#include "fig_list_detail.h"
#include "fig_text_edit.h"
#include "widgets.h"

static const char *TAG = "textview";

#define C 233.0f
#define R 233.0f
#define PI_F FIG_PI
// the layout (prototype TV)
#define TOP 76.0f                        // the first line's top
#define TITLE_MAX 90                     // bytes: a longer first paragraph is body text, not a title
#define COL 64.0f                        // the body's column, x 64…402
#define COLW 338.0f
#define LH_READ 42.0f                    // bodyLarge's line pitch reading …
#define LH_EDIT 50.0f                    // … and editing (a fingertip lands between lines)
#define TLH 42.0f                        // the title's
#define META_GAP 46.0f                   // under the title: the meta line
#define PARA_GAP 10.0f
#define BOTTOM_PAD 250.0f                // room under the last line, so it can scroll above the tools
#define HEADER_PAD 96.0f                 // … with a header (reading only, no tools): just clear of the glass's curve
#define MAXL 1600                        // lines
// gestures
#define SLOP 16.0f
#define HOLD_S 0.4
#define DTAP_S 0.3
#define DTAP_PX 36.0f
#define MIC_HOLD_S 0.16
#define DEL_REPEAT_AFTER 0.45
#define DEL_REPEAT 0.3
#define HANDLE_R 17.0f
#define HANDLE_TARGET 48.0f              // 96 px targets
#define LOUPE_W 212.0f
#define LOUPE_H 72.0f
#define LOUPE_Z 1.6f
#define EDGE_SCROLL 340.0f
// the tools (prototype TOOL)
// undo and delete: 64 px buttons on the glass's bottom curve beside the mic, concentric with the glass (centres at radius
// 197, 4 px inside it), FIG_SPACE_S clear of the EdgeButton's side (its bowl reaches x 107…358): one toolbar with the
// mic (80 px buttons floating over its shoulders crowded the text)
#define TOOL_R 32.0f
#define TOOL_UX (233.0f - 170.0f)
#define TOOL_DX (233.0f + 170.0f)
#define TOOL_Y (233.0f + 100.0f)
#define MIC_H 112.0f                     // the mic: EdgeButton Small
#define FADE_Y0 236.0f                   // the text fades to black behind the tools
#define FADE_Y1 290.0f
#define UNDO_MAX 32
#define PILL_PAD 12.0f

typedef struct { int32_t s, e; float x, w; uint8_t title, para_end; } line_t;
typedef struct { int at, del_n, ins_n, caret, sa, sb; char del[]; } undo_t;
enum { M_NONE, M_WAIT, M_HANDLE, M_LP, M_TOOL, M_SCROLL, M_OS, M_DISMISS };
enum { K_NONE, K_CARET, K_START, K_END, K_LP };
enum { T_NONE, T_UNDO, T_MIC, T_DEL, T_X };

struct fig_tv_priv {
    const fig_app_t *app;
    char *text; int len;                 // PSRAM, FIG_TEXT_MAX + 1
    line_t *L; float *ly; int nl;        // the lines and their tops at scroll 0
    float height, metaY;
    char *tmp;                           // a line, NUL-terminated, for a text layer
    int caret, sa, sb;                   // the cursor (−1: none); the selection sa < sb (sa == sb: none)
    fig_spring_t lh, to, tools, handlesA, la, lx, lyS;
    float scroll, vel, scrollShow;
    bool autoScroll, toolsOn;
    double now, blink0;
    int lastState;
    // the finger
    struct { bool down; int mode, tool; float x0, y0, x, y, lastY, v, s0, ys; double t0, lastT, toolT, rep; bool micStarted; } P;
    struct { int kind; float ox, oy; int anchorA, anchorB, lastIdx; bool back, moved, lpMoved; int edge; } D;
    double lastTapT; float lastTapX, lastTapY;
    float fx, fy;                        // the loupe's focus (the text point it magnifies)
    // dictation
    struct { uint32_t id; int a, b; bool listening, tapMode; char label[48]; float w; bool armed; double t0; } pend;
    bool micTap;
    struct { int a, b; double t; } flash;
    undo_t *u[UNDO_MAX]; int nu;
    const fig_text_style_t *body, *title, *meta;
    bool title_first;                    // tv->title_first_line as laid out
    float header;                        // tv->header_h as laid out
};

static fig_textview_t *focus;            // the one drawn last (scenario words)
static void cmd_text(const char *a, const char *rest);
fig_textview_t *fig__textview_focus(void) { return focus; }

static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static float c01(float v) { return clampf(v, 0, 1); }

// ----- layout -----

static float pill_w(const struct fig_tv_priv *p)
{
    if (!p->pend.id) return 0;
    return p->pend.w;
}

/// The advance of bytes s…e of the text on a line in style st, the pill included when it sits inside (s ≤ pb < e).
static float adv(const struct fig_tv_priv *p, const fig_text_style_t *st, int s, int e)
{
    if (e <= s) return 0;
    float w = fig_text_width_n(st, p->text + s, e - s);
    if (p->pend.id && p->pend.b >= s && p->pend.b < e) w += pill_w(p);
    return w;
}
static float title_avail(float y)
{
    // the title follows the glass only above the middle: a title line further down gets the body's column (a long
    // first paragraph laid out as a title fell to the chord near the bottom, one word a line; 2026-10-20)
    if (y + TLH > C) return COLW;
    float dy = fmaxf(fabsf(y - C), fabsf(y + TLH - C));
    float half = fminf(COLW / 2 + 10, sqrtf(fmaxf(0, R * R - dy * dy)) - 28);
    return 2 * fmaxf(60, half);
}

static void add_line(struct fig_tv_priv *p, int s, int e, bool title, bool para_end)
{
    if (p->nl >= MAXL) return;
    line_t *l = &p->L[p->nl++];
    const fig_text_style_t *st = title ? p->title : p->body;
    int k = e;
    while (k > s && p->text[k - 1] == ' ') k--;                     // its visible width: no trailing spaces
    l->s = s; l->e = e; l->title = title; l->para_end = para_end;
    l->w = adv(p, st, s, k);
    if (p->pend.id && ((p->pend.b >= k && p->pend.b < e) || (p->pend.b == e && para_end))) l->w += pill_w(p);
    l->x = title ? C - l->w / 2 : COL;
}

static float bottom_pad(const struct fig_tv_priv *p) { return p->header > 0 ? HEADER_PAD : BOTTOM_PAD; }

/// The tops of the lines (scroll 0) for the line pitch now; the meta line's y; the text's height.
static void place_lines(struct fig_tv_priv *p)
{
    float y = TOP + p->header, lh = p->lh.value;
    bool hadTitle = false;
    p->metaY = y;
    for (int i = 0; i < p->nl; i++) {
        line_t *l = &p->L[i];
        p->ly[i] = y;
        y += l->title ? TLH : lh;
        if (l->title) { hadTitle = true; p->metaY = y; }
        if (l->para_end) y += l->title ? META_GAP : PARA_GAP;
    }
    if (!hadTitle) p->metaY = -1;
    p->height = y + bottom_pad(p);
}

/// One paragraph s…e, wrapped from y (title: to the glass's chord at each line's resting y; body: the column).
static float wrap_para(struct fig_tv_priv *p, int s, int e, bool title, float y)
{
    const fig_text_style_t *st = title ? p->title : p->body;
    float lh = title ? TLH : p->lh.value;
    const char *t = p->text;
    if (s == e) { add_line(p, s, e, title, true); return y + lh; }
    int ls = s;
    while (ls < e && p->nl < MAXL) {
        float avail = title ? title_avail(y) : COLW;
        float lw = 0;
        int k = ls, end = -1;
        while (k < e) {
            int ws = k, we = k;                                       // a word, then the spaces after it
            while (we < e && t[we] != ' ') we = fig_text_grapheme_next(t, e, we);
            int se = we;
            while (se < e && t[se] == ' ') se++;
            float ww = adv(p, st, ws, we);
            if (p->pend.id && p->pend.b == we) ww += pill_w(p);           // the pill right after the word goes with it
            if (lw + ww > avail && k > ls) { end = ws; break; }       // the word goes to the next line
            if (ww > avail && k == ls) {                              // longer than a line: broken between characters
                int c = ws, last = ws;
                while (c < we) {
                    int nc = fig_text_grapheme_next(t, e, c);
                    if (adv(p, st, ws, nc) > avail && c > ws) break;
                    last = c = nc;
                }
                end = last > ws ? last : fig_text_grapheme_next(t, e, ws);
                break;
            }
            lw += ww + (se > we ? fig_text_width_n(st, t + we, se - we) : 0) + (p->pend.id && p->pend.b > we && p->pend.b < se ? pill_w(p) : 0);
            k = se;
        }
        if (end < 0) end = e;
        add_line(p, ls, end, title, end >= e);
        y += lh;
        ls = end;
    }
    return y + (title ? META_GAP : PARA_GAP);
}

/// The lines again, from the paragraph that holds byte `from` down (0: all of them).
static void relayout_from(struct fig_tv_priv *p, int from)
{
    if (from < 0) from = 0;
    if (from > p->len) from = p->len;
    while (from > 0 && p->text[from - 1] != '\n') from--;
    int keep = 0;
    while (keep < p->nl && p->L[keep].s < from) keep++;
    // a line kept must end its paragraph before `from` (or the paragraph is re-wrapped whole)
    while (keep > 0 && !(p->L[keep - 1].para_end && p->L[keep - 1].e < from)) {
        keep--;
        from = p->L[keep].s;
        while (from > 0 && p->text[from - 1] != '\n') from--;
        while (keep > 0 && p->L[keep - 1].s >= from) keep--;
    }
    p->nl = keep;
    place_lines(p);
    float y = keep ? p->height - bottom_pad(p) : TOP + p->header;
    int s = from;
    for (;;) {
        int e = s;
        while (e < p->len && p->text[e] != '\n') e++;
        bool title = s == 0 && p->title_first && e - s <= TITLE_MAX;   // (the first paragraph, if it's title-sized)
        y = wrap_para(p, s, e, title, y);
        if (e >= p->len || p->nl >= MAXL) break;
        s = e + 1;
    }
    place_lines(p);
}

// ----- geometry: one set of functions for drawing and for touch -----

static float line_h(const struct fig_tv_priv *p, const line_t *l) { return l->title ? TLH : p->lh.value; }
static float max_scroll(const struct fig_tv_priv *p) { return fmaxf(0, p->height - FIG_REF_H); }

static float chord_scale(float top, float h, float half)
{
    float dy = fmaxf(fabsf(top - C), fabsf(top + h - C));
    float ch = sqrtf(fmaxf(0, R * R - dy * dy)) - 10;
    return clampf(ch / half, 0.5f, 1);
}

typedef struct { float s, cy, top, a; } lxf_t;
/// A line's chord-mode transform where it is now: shrunk toward the centre and faded where the glass would cut it;
/// near the top every line fades as it leaves.
static lxf_t line_xf(const struct fig_tv_priv *p, int i)
{
    const line_t *l = &p->L[i];
    float lh = line_h(p, l), top = p->ly[i] - p->scroll;
    float need = fmaxf(fmaxf(C - l->x, l->x + l->w - C), 40) + 8;
    float s = chord_scale(top, lh, need);
    float edge = c01((top + lh * 0.5f - 14) / 56);
    lxf_t f = { s, top + lh / 2, top, fminf(edge, s >= 1 ? 1 : c01((s - 0.55f) / 0.4f)) };
    return f;
}
static float xf_x(const lxf_t *f, float x) { return C + (x - C) * f->s; }
static float xf_y(const lxf_t *f, float y) { return f->cy + (y - f->cy) * f->s; }

/// The line that holds byte i: s ≤ i < e, or i == e at its paragraph's end.
static int line_of(const struct fig_tv_priv *p, int i)
{
    int lo = 0, hi = p->nl - 1;
    if (hi < 0) return -1;
    while (lo < hi) {                                     // the last line whose start ≤ i
        int m = (lo + hi + 1) / 2;
        if (p->L[m].s <= i) lo = m; else hi = m - 1;
    }
    // (an empty paragraph's line has s == e: a line ending at i that isn't its paragraph's end hands i to the next)
    if (i == p->L[lo].e && !p->L[lo].para_end && lo + 1 < p->nl) lo++;
    return lo;
}

/// x of byte i on its line, in the line's own coordinates (before its transform).
static float x_at(const struct fig_tv_priv *p, const line_t *l, int i)
{
    const fig_text_style_t *st = l->title ? p->title : p->body;
    if (i < l->s) i = l->s;
    if (i > l->e) i = l->e;
    return l->x + adv(p, st, l->s, i);
}

typedef struct { float x, y, h; int line; lxf_t f; } caret_t;
/// Byte i's caret on screen: the top of its bar, its height.
static caret_t caret_at(const struct fig_tv_priv *p, int i)
{
    caret_t c = { 0 };
    int li = line_of(p, i);
    c.line = li;
    if (li < 0) { c.x = COL; c.y = TOP; c.h = LH_READ; return c; }
    const line_t *l = &p->L[li];
    c.f = line_xf(p, li);
    c.x = xf_x(&c.f, x_at(p, l, i));
    c.y = xf_y(&c.f, c.f.top);
    c.h = line_h(p, l) * c.f.s;
    return c;
}

/// A point on screen → the nearest byte offset on a grapheme boundary (the line's inverse transform, then by advance).
static int hit_index(const struct fig_tv_priv *p, float x, float y)
{
    if (p->nl <= 0) return 0;
    int li = 0;
    for (int i = 0; i < p->nl; i++) {
        lxf_t f = line_xf(p, i);
        float top = f.cy - line_h(p, &p->L[i]) * f.s / 2;
        if (y >= top - 2) li = i; else break;
    }
    const line_t *l = &p->L[li];
    lxf_t f = line_xf(p, li);
    float lx = C + (x - C) / f.s;
    int last = l->e;
    if (!l->para_end) while (last > l->s && p->text[last - 1] == ' ') last--;   // not after the space that wraps it
    int best = l->s; float bd = 1e9f;
    for (int i = l->s; ; i = fig_text_grapheme_next(p->text, p->len, i)) {
        if (i > last) break;
        float d = fabsf(x_at(p, l, i) - lx);
        if (d < bd) { bd = d; best = i; }
        if (i >= last) break;
    }
    return best;
}

// ----- editing: one function for every change -----

static void undo_free(undo_t *u) { if (u) heap_caps_free(u); }
static void undo_clear(struct fig_tv_priv *p) { for (int i = 0; i < p->nu; i++) undo_free(p->u[i]); p->nu = 0; }

/// Replace del bytes at `at` with n bytes of ins (all checked); an undo step unless record is false; on_change.
static bool apply(fig_textview_t *tv, int at, int del, const char *ins, int n, bool record)
{
    struct fig_tv_priv *p = tv->p;
    if (at < 0 || del < 0 || n < 0 || at > p->len || del > p->len - at) return false;
    if (!fig_utf8_boundary(p->text, p->len, at) || !fig_utf8_boundary(p->text, p->len, at + del)) return false;
    if (p->len - del + n > FIG_TEXT_MAX) return false;
    if (record) {
        undo_t *u = heap_caps_malloc(sizeof(undo_t) + (size_t)del, MALLOC_CAP_SPIRAM);
        if (!u) return false;
        *u = (undo_t){ .at = at, .del_n = del, .ins_n = n, .caret = p->caret, .sa = p->sa, .sb = p->sb };
        memcpy(u->del, p->text + at, (size_t)del);
        if (p->nu == UNDO_MAX) { undo_free(p->u[0]); memmove(p->u, p->u + 1, sizeof p->u[0] * (UNDO_MAX - 1)); p->nu--; }
        p->u[p->nu++] = u;
    }
    memmove(p->text + at + n, p->text + at + del, (size_t)(p->len - at - del));
    if (n) memcpy(p->text + at, ins, (size_t)n);
    p->len += n - del;
    p->text[p->len] = 0;
    // a pill elsewhere moves with the text; one whose words this change touches goes
    if (p->pend.id) {
        if (at + del <= p->pend.a) { p->pend.a += n - del; p->pend.b += n - del; }
        else if (at >= p->pend.b) { }
        else { ESP_LOGI(TAG, "a change over the dictation's words: its pill goes"); p->pend.id = 0; }
    }
    p->flash.t = 0;
    relayout_from(p, at);
    if (tv->on_change) { fig_text_op_t op = { at, del, ins, n }; tv->on_change(tv, &op); }
    return true;
}

static void keep_visible(fig_textview_t *tv);

static void set_caret(struct fig_tv_priv *p, int i)
{
    p->caret = fig_text_snap(p->text, p->len, i);
    p->sa = p->sb = 0;
    p->blink0 = p->now;
}

bool fig_textview_insert(fig_textview_t *tv, const char *s, int n)
{
    if (!tv || !tv->p || !s || n < 0) return false;
    struct fig_tv_priv *p = tv->p;
    int a = p->sb > p->sa ? p->sa : p->caret, b = p->sb > p->sa ? p->sb : p->caret;
    if (a < 0) return false;
    if (!apply(tv, a, b - a, s, n, true)) return false;
    set_caret(p, a + n);
    keep_visible(tv);
    return true;
}

bool fig_textview_delete_back(fig_textview_t *tv)
{
    if (!tv || !tv->p) return false;
    struct fig_tv_priv *p = tv->p;
    if (p->sb > p->sa) { int a = p->sa, b = p->sb; if (!apply(tv, a, b - a, "", 0, true)) return false; set_caret(p, a); keep_visible(tv); return true; }
    if (p->caret <= 0) return false;
    int a = fig_text_delete_back_from(p->text, p->len, p->caret);
    if (a >= p->caret) return false;
    int c = p->caret;
    if (!apply(tv, a, c - a, "", 0, true)) return false;
    set_caret(p, a);
    keep_visible(tv);
    return true;
}

bool fig_textview_undo(fig_textview_t *tv)
{
    if (!tv || !tv->p || !tv->p->nu) return false;
    struct fig_tv_priv *p = tv->p;
    undo_t *u = p->u[--p->nu];
    bool ok = apply(tv, u->at, u->ins_n, u->del, u->del_n, false);
    if (ok) {
        p->caret = u->caret; p->sa = u->sa; p->sb = u->sb;
        if (p->caret > p->len) p->caret = p->len;
        if (p->sb > p->len) p->sa = p->sb = 0;
        if (p->caret < 0 && p->sb <= p->sa) p->caret = u->at + u->del_n;   // (never left with no cursor)
        p->blink0 = p->now;
        keep_visible(tv);
    }
    undo_free(u);
    return ok;
}

int fig_textview_undo_depth(const fig_textview_t *tv) { return tv && tv->p ? tv->p->nu : 0; }

static void select_range(fig_textview_t *tv, int a, int b)
{
    struct fig_tv_priv *p = tv->p;
    a = fig_text_snap(p->text, p->len, a); b = fig_text_snap(p->text, p->len, b);
    if (b < a) { int t = a; a = b; b = t; }
    if (a == b) { set_caret(p, a); return; }
    p->sa = a; p->sb = b; p->caret = -1;
    p->toolsOn = true;
    fig_spring_to(&p->handlesA, 1);
    keep_visible(tv);
}

/// The cursor stays above the tools (its line ending by y 220, its handle by 290) and below y 96.
static void keep_visible(fig_textview_t *tv)
{
    struct fig_tv_priv *p = tv->p;
    int i = p->sb > p->sa ? p->sb : p->caret;
    if (i < 0) return;
    int li = line_of(p, i);
    if (li < 0) return;
    float lh = line_h(p, &p->L[li]), top = p->ly[li] - p->scroll, to = NAN;
    if (top + lh > FADE_Y0) to = p->ly[li] + lh - 220;
    else if (top < 96) to = p->ly[li] - 120;
    if (isnan(to)) return;
    fig_spring_snap(&p->to, p->scroll);
    fig_spring_to(&p->to, clampf(to, 0, max_scroll(p)));
    p->autoScroll = true;
    p->vel = 0;
}

// ----- drawing -----

/// The line's transform as an fig_xf_t inside the screen's f (for fig_layer, fig_rrect in the line's own coordinates).
static fig_xf_t line_g(const fig_xf_t *f, const lxf_t *lf)
{
    fig_xf_t g = { lf->s, 0, (lf->cy - C) * (1 - lf->s) };
    return fig_xf_in(f, g);
}

static const fig_text_layer_t *layer_of(struct fig_tv_priv *p, const fig_text_style_t *st, int s, int e)
{
    if (e <= s) return NULL;
    int n = e - s;
    if (n > 1023) n = 1023;
    while (n > 0 && !fig_utf8_boundary(p->text + s, e - s, n)) n--;
    memcpy(p->tmp, p->text + s, (size_t)n);
    p->tmp[n] = 0;
    return fig_text_layer(st, p->tmp, 0, 1, FIG_TEXT_LEFT);
}

static float pill_level(void) { float lv = fig_mic_level(); return lv < 0 ? 0 : lv; }

/// The pill's box in the line's coordinates (x0, top, w, h); false when there's none on this line.
static bool pill_box(const struct fig_tv_priv *p, int li, float *x, float *y, float *w, float *h)
{
    if (!p->pend.id || li < 0 || line_of(p, p->pend.b) != li) return false;
    const line_t *l = &p->L[li];
    *x = x_at(p, l, p->pend.b) + 6; *w = pill_w(p) - 12;
    *y = p->ly[li] - p->scroll + 4; *h = line_h(p, l) - 8;
    return true;
}

static void draw_line(struct fig_tv_priv *p, int i, const fig_xf_t *f, float a)
{
    const line_t *l = &p->L[i];
    lxf_t lf = line_xf(p, i);
    float al = a * lf.a, lh = line_h(p, l);
    if (al <= 0.01f) return;
    fig_xf_t g = line_g(f, &lf);
    const fig_theme_t *th = fig_theme();
    const fig_text_style_t *st = l->title ? p->title : p->body;
    float top = lf.top, base = top + (lh - st->line) / 2;
    // the selection (primary 34 %), or the words a dictation will replace (tertiary 22 %); what dictation put in (tint)
    int ha = -1, hb = -1; fig_color_t hc = th->primary; float hk = 0.34f;
    bool dim = p->pend.id && p->pend.b > p->pend.a;
    if (p->sb > p->sa) { ha = p->sa; hb = p->sb; }
    else if (dim) { ha = p->pend.a; hb = p->pend.b; hc = th->tertiary; hk = 0.22f; }
    int vis = l->e;
    if (!l->para_end) while (vis > l->s && p->text[vis - 1] == ' ') vis--;
    if (ha >= 0 && hb > l->s && ha < l->e) {
        int s0 = ha > l->s ? ha : l->s, s1 = hb < vis ? hb : vis;
        if (hb > vis && !l->para_end) s1 = l->e;                       // a selection across the wrap: to the line's end
        float x0 = x_at(p, l, s0), x1 = x_at(p, l, s1);
        if (s1 >= l->e && !l->para_end) x1 = fmaxf(x1, x_at(p, l, vis));
        if (x1 > x0) fig_rrect(&g, x0 - 2, top + 3, x1 - x0 + 4, lh - 4, 6, hc, al * hk);
    }
    if (p->flash.t > 0 && p->now - p->flash.t < 1.6 && p->flash.b > l->s && p->flash.a < l->e) {
        int s0 = p->flash.a > l->s ? p->flash.a : l->s, s1 = p->flash.b < vis ? p->flash.b : vis;
        float x0 = x_at(p, l, s0), x1 = x_at(p, l, s1);
        float k = 1 - (float)(p->now - p->flash.t) / 1.6f;
        if (x1 > x0) fig_rrect(&g, x0 - 2, top + 3, x1 - x0 + 4, lh - 4, 6, th->tertiary, al * 0.3f * k);
    }
    // the text, in runs: plain, the words being replaced (dimmed, struck through), the pill in its place
    int cuts[4] = { l->s, l->s, l->e, l->e };
    if (dim) { cuts[1] = p->pend.a > l->s ? (p->pend.a < l->e ? p->pend.a : l->e) : l->s; cuts[2] = p->pend.b > l->s ? (p->pend.b < l->e ? p->pend.b : l->e) : l->s; }
    else if (p->pend.id && p->pend.b > l->s && p->pend.b < l->e) { cuts[1] = cuts[2] = p->pend.b; }
    for (int r = 0; r < 3; r++) {
        int s0 = cuts[r], s1 = cuts[r + 1];
        if (s1 <= s0) continue;
        bool d = dim && r == 1;
        const fig_text_layer_t *tl = layer_of(p, st, s0, s1);
        float x = x_at(p, l, s0) + (p->pend.id && s0 == p->pend.b ? pill_w(p) : 0);   // (after the pill)
        if (tl) fig_layer(tl, &g, x, base, d ? th->onSurfaceVariant : th->onSurface, al * (d ? 0.45f : 1));
        if (d) {
            int k = s1;
            while (k > s0 && p->text[k - 1] == ' ') k--;
            float w = x_at(p, l, k) - x;
            if (w > 0) fig_rrect(&g, x, base + fig_text_baseline(st) - fig_text_cap_height(st) * 0.42f, w, 2, 1, th->onSurfaceVariant, al * 0.6f);
        }
    }
    float px, py, pw, ph;
    if (pill_box(p, i, &px, &py, &pw, &ph)) fig_rrect(&g, px, py, pw, ph, ph / 2, th->primaryContainer, al);
}

/// The pill's moving content: the level (listening), three dots, or its label.
static void draw_pill_content(struct fig_tv_priv *p, const fig_xf_t *f, float a)
{
    if (!p->pend.id) return;
    int li = line_of(p, p->pend.b);
    float px, py, pw, ph;
    if (!pill_box(p, li, &px, &py, &pw, &ph)) return;
    lxf_t lf = line_xf(p, li);
    float al = a * lf.a;
    if (al <= 0.01f) return;
    fig_xf_t g = line_g(f, &lf);
    const fig_theme_t *th = fig_theme();
    float cx = px + pw / 2, cy = py + ph / 2;
    if (p->pend.listening) {
        float lv = pill_level();
        for (int k = 0; k < 7; k++) {
            float wob = 0.55f + 0.45f * sinf((float)p->now * 9 + k * 1.7f);
            float hh = 6 + lv * wob * (ph - 14);
            fig_rrect(&g, cx - 36 + k * 12 - 2, cy - hh / 2, 4, hh, 2, th->onPrimaryContainer, al);
        }
    } else if (p->pend.label[0]) {
        const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_LABEL_SMALL, p->pend.label, 0, 1, FIG_TEXT_LEFT);
        if (tl) fig_layer(tl, &g, cx - tl->box_w / 2, cy - tl->box_h / 2, th->onPrimaryContainer, al);
    } else {
        for (int k = 0; k < 3; k++) {
            float s = sinf((float)p->now * 6 - k * 0.9f);
            fig_circle(&g, cx + (k - 1) * 16, cy, 4, th->onPrimaryContainer, al * (0.35f + 0.65f * (s > 0 ? s : 0)));
        }
    }
}

/// The handle: a Material teardrop, a circle with one quarter squared off, its corner on the text position (tip).
/// caret: pointing up (turned 45°); start: up-right (90°); end: up-left (0°).
static void teardrop(const fig_xf_t *f, float tx, float ty, int kind, fig_color_t c, float a)
{
    float ang = kind == K_CARET ? PI_F / 4 : kind == K_START ? PI_F / 2 : 0, ca = cosf(ang), sa = sinf(ang), r = HANDLE_R;
    float xy[2 * 22];
    int k = 0;
    float px[22], py[22];
    px[k] = 0; py[k] = 0; k++;
    for (int i = 0; i <= 18; i++) {                                    // the arc from the top (−90°) round to 180°
        float t = -PI_F / 2 + (1.5f * PI_F) * i / 18;
        px[k] = r + r * cosf(t); py[k] = r + r * sinf(t); k++;
    }
    for (int i = 0; i < k; i++) {
        float x = tx + px[i] * ca - py[i] * sa, y = ty + px[i] * sa + py[i] * ca;
        xy[2 * i] = FIG_X(f, x); xy[2 * i + 1] = FIG_Y(f, y);
    }
    fig_gfx_fill_poly(xy, k, c, a);
}

typedef struct { float x, y, tx, ty; } hpos_t;   // the ball (the 96 px target's centre) and the tip
static hpos_t handle_pos(const struct fig_tv_priv *p, int kind)
{
    hpos_t h;
    if (kind == K_CARET) {
        caret_t c = caret_at(p, p->caret < 0 ? 0 : p->caret);
        h.tx = c.x; h.ty = c.y + c.h + 2; h.x = c.x; h.y = h.ty + 24;
        return h;
    }
    caret_t c = caret_at(p, kind == K_START ? p->sa : p->sb);
    h.tx = c.x; h.ty = c.y + c.h;
    h.x = kind == K_START ? fmaxf(60, c.x - 12) : c.x + 12;
    h.y = c.y + c.h + 14;
    return h;
}

static bool dictating(const struct fig_tv_priv *p) { return p->pend.id != 0; }
static bool dragging(const struct fig_tv_priv *p) { return p->D.kind != K_NONE && p->D.moved; }
static bool editing(const fig_textview_t *tv) { return tv->editable && (tv->p->caret >= 0 || tv->p->sb > tv->p->sa); }

/// The cursor blinks (it's the moving part) only when nothing else about it moves.
static bool caret_blinks(const fig_textview_t *tv)
{
    const struct fig_tv_priv *p = tv->p;
    return tv->editable && p->caret >= 0 && p->sb <= p->sa && !dictating(p) && p->D.kind == K_NONE && p->la.value < 0.01f &&
           !fig_spring_moving(&p->la) && !p->autoScroll && !fig_spring_moving(&p->lh) && !fig_spring_moving(&p->tools) && p->vel == 0 &&
           p->P.mode != M_SCROLL;
}

static void caret_rect(const struct fig_tv_priv *p, float *x, float *y, float *w, float *h)
{
    caret_t c = caret_at(p, p->caret);
    *x = c.x - 1.5f; *y = c.y + 4; *w = 3; *h = c.h - 6;
}

static void draw_caret(fig_textview_t *tv, const fig_xf_t *f, float a)
{
    struct fig_tv_priv *p = tv->p;
    float x, y, w, h;
    caret_rect(p, &x, &y, &w, &h);
    if (y < -40 || y > FIG_REF_H) return;
    fig_rrect(f, x, y, w, h, 1.5f, fig_theme()->primary, a * (p->tools.value > 0.5f || p->D.kind ? 1 : 0.8f));
}

static void draw_loupe(fig_textview_t *tv, const fig_xf_t *f, float a)
{
    struct fig_tv_priv *p = tv->p;
    float la = p->la.value;
    if (la < 0.01f) return;
    const fig_theme_t *th = fig_theme();
    float lx = p->lx.value, ly = p->lyS.value, k = 0.85f + 0.15f * fminf(1, la), w = LOUPE_W * k, h = LOUPE_H * k;
    float al = a * c01(la);
    fig_rrect(f, lx - w / 2 - 2, ly - h / 2 - 2, w + 4, h + 4, h / 2 + 2, th->outlineVariant, al);
    fig_rrect(f, lx - w / 2, ly - h / 2, w, h, h / 2, fig_rgb(0, 0, 0), al);   // (opaque: the text under it doesn't show)
    if (la < 0.3f) return;
    float z = LOUPE_Z * k, clipL = lx - w / 2 + 14, clipR = lx + w / 2 - 14, cy0 = ly - h / 2 + 3, cy1 = ly + h / 2 - 3;
    int oy0, oy1;
    gfx_cov_clip_get(&oy0, &oy1);
    int ny0 = (int)FIG_Y(f, cy0), ny1 = (int)ceilf(FIG_Y(f, cy1));
    gfx_cov_clip(ny0 > oy0 ? ny0 : oy0, ny1 < oy1 ? ny1 : oy1);
    float sh = h / z / 2 + 30;
    for (int i = 0; i < p->nl; i++) {
        lxf_t lf = line_xf(p, i);
        const line_t *l = &p->L[i];
        float lh = line_h(p, l);
        if (lf.cy + lh * lf.s / 2 < p->fy - sh || lf.cy - lh * lf.s / 2 > p->fy + sh) continue;
        const fig_text_style_t *st = l->title ? p->title : p->body;
        // screen X of line-local x, then magnified about the focus into the loupe
        #define MX(xx) (lx + (xf_x(&lf, (xx)) - p->fx) * z)
        #define MY(yy) (ly + (xf_y(&lf, (yy)) - p->fy) * z)
        float top = lf.top, base = top + (lh - st->line) / 2;
        // the selection, cut to the loupe
        if (p->sb > p->sa && p->sb > l->s && p->sa < l->e) {
            int s0 = p->sa > l->s ? p->sa : l->s, s1 = p->sb < l->e ? p->sb : l->e;
            float x0 = fmaxf(MX(x_at(p, l, s0)) - 3, lx - w / 2 + 8), x1 = fminf(MX(x_at(p, l, s1)) + 3, lx + w / 2 - 8);
            float y0 = fmaxf(MY(top + 3), cy0), y1 = fminf(MY(top + lh - 1), cy1);
            if (x1 > x0 && y1 > y0) fig_rrect(f, x0, y0, x1 - x0, y1 - y0, 6, th->primary, al * 0.34f);
        }
        // whole graphemes inside the loupe's width
        int i0 = -1, i1 = -1;
        for (int c = l->s; c < l->e; ) {
            int nc = fig_text_grapheme_next(p->text, p->len, c);
            float xa = MX(x_at(p, l, c)), xb = MX(x_at(p, l, nc));
            if (xa >= clipL && xb <= clipR) { if (i0 < 0) i0 = c; i1 = nc; }
            else if (i0 >= 0) break;
            c = nc;
        }
        if (i0 >= 0 && i1 > i0) {
            fig_text_style_t big = fig_text_scaled(st, z * lf.s);
            const fig_text_layer_t *tl = layer_of(p, &big, i0, i1);
            float bx = MX(x_at(p, l, i0)), by = MY(base) + (st->line * z * lf.s - big.line) / 2;
            if (tl) fig_layer(tl, f, bx, by, th->onSurface, al);
        }
        if (tv->editable && p->caret >= 0 && p->sb <= p->sa && line_of(p, p->caret) == i) {   // the cursor in it too
            float cx = MX(x_at(p, l, p->caret));
            if (cx > lx - w / 2 + 6 && cx < lx + w / 2 - 6)
                fig_rrect(f, cx - 2, fmaxf(MY(top + 4), cy0), 4, fminf(MY(top + lh - 2), cy1) - fmaxf(MY(top + 4), cy0), 2, th->primary, al);
        }
        #undef MX
        #undef MY
    }
    gfx_cov_clip(oy0, oy1);
}

static void draw_tools(fig_textview_t *tv, const fig_xf_t *f, float a)
{
    struct fig_tv_priv *p = tv->p;
    float v = p->tools.value;
    if (v < 0.01f) return;
    const fig_theme_t *th = fig_theme();
    fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, 0, (1 - v) * 110 });
    float al = a * c01(v);
    bool listening = p->pend.id && p->pend.listening;
    int pr = p->P.down && p->P.mode == M_TOOL ? p->P.tool : T_NONE;
    if (!listening) {
        bool can = p->nu > 0;
        fig_circle(&g, TOOL_UX, TOOL_Y, TOOL_R, th->surfaceContainerHigh, al * (can ? 1 : 0.55f));
        if (pr == T_UNDO) fig_circle(&g, TOOL_UX, TOOL_Y, TOOL_R, th->onSurface, al * FIG_STATE_PRESSED);
        fig_icon(&g, FIG_ICON_UNDO, TOOL_UX, TOOL_Y, 30, th->onSurface, al * (can ? 1 : FIG_STATE_DISABLED));
        bool del = p->sb > p->sa || p->caret > 0;
        fig_circle(&g, TOOL_DX, TOOL_Y, TOOL_R, th->surfaceContainerHigh, al);
        if (pr == T_DEL) fig_circle(&g, TOOL_DX, TOOL_Y, TOOL_R, th->onSurface, al * FIG_STATE_PRESSED);
        fig_icon(&g, FIG_ICON_BACKSPACE, TOOL_DX, TOOL_Y, 28, th->onSurface, al * (del ? 1 : FIG_STATE_DISABLED));
    } else {                                                           // while it listens: × to drop it, where undo was
        bool arm = p->pend.armed || pr == T_X;
        fig_circle(&g, TOOL_UX, TOOL_Y, TOOL_R + (arm ? 6 : 0), arm ? th->error : th->surfaceContainerHigh, al);
        fig_icon(&g, FIG_ICON_CLOSE, TOOL_UX, TOOL_Y, 28, arm ? th->onError : th->onSurface, al);
    }
    fig_edge_button(&g, al, MIC_H, FIG_ICON_MIC, NULL, false, pr == T_MIC || listening);
}

void fig_textview_draw(fig_textview_t *tv, const fig_xf_t *f, float a)
{
    if (!tv || !tv->p || a <= 0.004f) return;
    struct fig_tv_priv *p = tv->p;
    focus = tv;
    const fig_theme_t *th = fig_theme();
    if (tv->draw_header && p->header > 0 && p->scroll < TOP + p->header) tv->draw_header(tv, f, a, TOP - p->scroll);
    // the meta line under the title (not part of the text)
    if (tv->meta && tv->meta[0] && p->metaY > 0) {
        float my = p->metaY - p->scroll + 4;
        const fig_text_layer_t *tl = fig_text_layer(p->meta, tv->meta, 0, 1, FIG_TEXT_LEFT);
        if (tl && my > -40 && my < FIG_REF_H) {
            float s = chord_scale(my, tl->box_h, tl->box_w / 2 + 8), edge = c01((my + tl->box_h * 0.5f - 14) / 56);
            lxf_t lf = { s, my + tl->box_h / 2, my, fminf(edge, s >= 1 ? 1 : c01((s - 0.55f) / 0.4f)) };
            fig_xf_t g = line_g(f, &lf);
            fig_layer(tl, &g, C - tl->box_w / 2, my, th->onSurfaceVariant, a * lf.a);
        }
    }
    for (int i = 0; i < p->nl; i++) {
        float top = p->ly[i] - p->scroll;
        if (top > FIG_REF_H || top + line_h(p, &p->L[i]) < 0) continue;
        draw_line(p, i, f, a);
    }
    if (tv->editable && !dictating(p)) {
        float ha = a * p->handlesA.value * (p->D.kind ? 1 : 0.7f);
        if (p->caret >= 0 && p->sb <= p->sa) {
            if (!caret_blinks(tv)) draw_caret(tv, f, a);
            hpos_t h = handle_pos(p, K_CARET);
            if (ha > 0.01f && h.y < FIG_REF_H - 10 && h.ty > 0) teardrop(f, h.tx, h.ty, K_CARET, th->primary, ha);
        }
        if (p->sb > p->sa && ha > 0.01f) {
            for (int k = K_START; k <= K_END; k++) {
                hpos_t h = handle_pos(p, k);
                if (h.ty <= 0 || h.ty >= FIG_REF_H - 10) continue;
                caret_t c = caret_at(p, k == K_START ? p->sa : p->sb);
                fig_rrect(f, c.x - 1.5f, c.y + 3, 3, c.h - 4, 1.5f, th->primary, ha);
                teardrop(f, h.tx, h.ty, k, th->primary, ha);
            }
        }
    }
    float ms = max_scroll(p);
    if (ms > 0 && p->scrollShow > 0.01f) fig_scroll_indicator(f, a * c01(p->scrollShow), c01(p->scroll / ms), fminf(1, FIG_REF_H / p->height));
    // behind the tools the text fades to black, so they never sit on readable words
    float v = p->tools.value;
    if (v > 0.01f) {
        float o = (1 - v) * 110;
        int y0 = (int)gfx_px(FIG_Y(f, FADE_Y0 + o)), y1 = (int)gfx_px(FIG_Y(f, FADE_Y1 + o));   // (panel rows)
        for (int y = y0 < 0 ? 0 : y0; y < FIG_H; y++) {
            float k = y >= y1 ? 0 : 1 - (float)(y - y0) / (float)(y1 - y0 > 0 ? y1 - y0 : 1);
            k = 1 - (1 - k) * c01(v) * a;
            gfx_scale_row(y, 0, FIG_W, (int)(k * 256));
        }
    }
    draw_tools(tv, f, a);
    draw_loupe(tv, f, a);
}

void fig_textview_draw_moving(fig_textview_t *tv, const fig_xf_t *f, float a)
{
    if (!tv || !tv->p) return;
    struct fig_tv_priv *p = tv->p;
    if (caret_blinks(tv) && fmod(p->now - p->blink0, 1.0) < 0.55) draw_caret(tv, f, a);
    if (p->pend.id) draw_pill_content(p, f, a);
}

bool fig_textview_moving_box(fig_textview_t *tv, int box[4])
{
    if (!tv || !tv->p) return false;
    struct fig_tv_priv *p = tv->p;
    float x, y, w, h;
    if (caret_blinks(tv)) caret_rect(p, &x, &y, &w, &h);
    else if (p->pend.id) {
        int li = line_of(p, p->pend.b);
        if (!pill_box(p, li, &x, &y, &w, &h)) return false;
        lxf_t lf = line_xf(p, li);
        float x0 = xf_x(&lf, x), y0 = xf_y(&lf, y);
        x = x0; y = y0; w *= lf.s; h *= lf.s;
    } else return false;
    box[0] = (int)floorf(x) - 3; box[1] = (int)floorf(y) - 3; box[2] = (int)ceilf(x + w) + 3; box[3] = (int)ceilf(y + h) + 3;
    if (box[1] < 0) box[1] = 0;
    if (box[3] > FIG_REF_H) box[3] = FIG_REF_H;
    return box[1] < box[3];
}

// ----- the loupe -----

/// Focus on the text point (px, py); the loupe clear of the finger (above it; below it near the top), its corners 16 px
/// inside the glass.
static void place_loupe(struct fig_tv_priv *p, float px, float py, float fingerY)
{
    p->fx = px; p->fy = py;
    float y = fminf(py, fingerY) - 96;
    if (y < 86) y = fmaxf(py, fingerY) + 108;
    float q = R * R - (fabsf(y - C) + LOUPE_H / 2) * (fabsf(y - C) + LOUPE_H / 2);
    float half = fmaxf(0, sqrtf(fmaxf(0, q)) - LOUPE_W / 2 - 16);
    float x = clampf(px, C - half, C + half);
    if (p->la.target < 0.5f) { fig_spring_snap(&p->lx, x); fig_spring_snap(&p->lyS, y); }
    fig_spring_to(&p->lx, x); fig_spring_to(&p->lyS, y);
    fig_spring_to(&p->la, 1);
}

// ----- the finger -----

/// The nearer edge of the word under a tap (a fingertip covers 3–4 letters; letter precision is the handle's).
static int snap_to_word_edge(const struct fig_tv_priv *p, int i, float x)
{
    int a, b;
    if (!fig_text_word_at(p->text, p->len, i, &a, &b) || i <= a || i >= b) return i;
    float xa = caret_at(p, a).x, xb = caret_at(p, b).x;
    return fabsf(x - xa) <= fabsf(x - xb) ? a : b;
}

static void state_changed(fig_textview_t *tv)
{
    int s = fig_textview_state(tv);
    if (s == tv->p->lastState) return;
    tv->p->lastState = s;
    if (tv->on_state) tv->on_state(tv, s);
}

/// (x, y) on the selection's text (any of its lines' highlighted part, with 12 px to spare).
static bool on_selection(const struct fig_tv_priv *p, float x, float y)
{
    if (p->sb <= p->sa) return false;
    int i = hit_index(p, x, y);
    caret_t c = caret_at(p, i);
    return i >= p->sa && i <= p->sb && fabsf(y - (c.y + c.h / 2)) < c.h / 2 + 12;
}

/// (x, y) on a line of text (its height, from the column's left to 40 px past its end), not the margins or below it.
static bool on_text(const struct fig_tv_priv *p, float x, float y)
{
    for (int i = 0; i < p->nl; i++) {
        lxf_t f = line_xf(p, i);
        const line_t *l = &p->L[i];
        float h = line_h(p, l) * f.s, top = f.cy - h / 2;
        if (y < top || y >= top + h) continue;
        float x0 = xf_x(&f, l->title ? l->x : COL) - 24, x1 = xf_x(&f, l->x + l->w) + 40;
        return x >= x0 && x <= x1;
    }
    return false;
}

static void tap_text(fig_textview_t *tv, float x, float y)
{
    struct fig_tv_priv *p = tv->p;
    if (!tv->editable) { if (tv->on_readonly_tap) tv->on_readonly_tap(tv); return; }
    bool dbl = p->now - p->lastTapT < DTAP_S && hypotf(x - p->lastTapX, y - p->lastTapY) < DTAP_PX;
    p->lastTapT = p->now; p->lastTapX = x; p->lastTapY = y;
    if (editing(tv) && !on_text(p, x, y)) { fig_textview_end_editing(tv); return; }   // a tap off the text: editing ends
    int i = hit_index(p, x, y);
    if (dbl) {
        int a, b;
        if (fig_text_word_at(p->text, p->len, i, &a, &b)) { fig_sfx(FIG_SFX_CLICK); select_range(tv, a, b); p->lastTapT = 0; return; }
    }
    // a tap on the selection, or on the cursor, brings the tools back
    if (p->sb > p->sa && i >= p->sa && i <= p->sb) { p->toolsOn = true; return; }
    if (p->caret >= 0 && p->sb <= p->sa && !p->toolsOn &&
        (i == p->caret || fig_text_grapheme_next(p->text, p->len, p->caret) == i || fig_text_grapheme_prev(p->text, p->len, p->caret) == i)) {
        p->toolsOn = true; return;
    }
    set_caret(p, snap_to_word_edge(p, i, x));
    p->toolsOn = true;
    fig_spring_to(&p->handlesA, 1);
    keep_visible(tv);
}

/// A handle moved: the text point it stands for (the finger minus the grab offset). Extending snaps to whole words;
/// once it comes back it goes letter by letter (Android's rule).
static void handle_move(fig_textview_t *tv, float x, float y)
{
    struct fig_tv_priv *p = tv->p;
    if (p->D.kind == K_NONE) return;
    int i = hit_index(p, x - p->D.ox, y - p->D.oy);
    if (p->D.kind == K_CARET) { p->caret = i; p->blink0 = p->now; }
    else {
        int prev = p->D.lastIdx < 0 ? i : p->D.lastIdx;
        bool out = p->D.kind == K_START ? i < prev : p->D.kind == K_END ? i > prev : abs(i - p->D.anchorA) > abs(prev - p->D.anchorA);
        if (p->D.lastIdx >= 0 && i != prev && !out) p->D.back = true;
        if (!p->D.back) {
            int a, b;
            if (fig_text_word_at(p->text, p->len, i, &a, &b) && i > a && i < b)
                i = (p->D.kind == K_START || (p->D.kind == K_LP && i < p->D.anchorA)) ? a : b;
        }
        p->D.lastIdx = i;
        if (p->D.kind == K_LP) {
            int a0 = p->D.anchorA, a1 = p->D.anchorB;
            if (i < a0) { p->sa = i; p->sb = a1; } else { p->sa = a0; p->sb = i > a1 ? i : a1; }
        } else if (p->D.kind == K_START) {
            int anchor = p->sb;
            if (i >= anchor) { p->D.kind = K_END; p->sa = anchor; p->sb = i > anchor ? i : fig_text_grapheme_next(p->text, p->len, anchor); }
            else p->sa = i;
        } else {
            int anchor = p->sa;
            if (i <= anchor) { p->D.kind = K_START; p->sb = anchor; p->sa = i < anchor ? i : fig_text_grapheme_prev(p->text, p->len, anchor); }
            else p->sb = i;
        }
        if (p->sb <= p->sa) { int c = p->sa; p->sa = p->sb = 0; p->caret = c; p->D.kind = K_CARET; }
        else p->caret = -1;
    }
    int at = p->D.kind == K_CARET ? p->caret : p->D.kind == K_START ? p->sa : p->sb;
    caret_t c = caret_at(p, at);
    place_loupe(p, c.x, c.y + c.h / 2, y);
    p->D.edge = y < 96 ? -1 : y > 372 ? 1 : 0;                       // near the top or the bottom: the text scrolls under it
}

static bool tools_wanted(const fig_textview_t *tv)
{
    const struct fig_tv_priv *p = tv->p;
    return editing(tv) && (p->toolsOn || (p->pend.id && p->pend.listening)) && !(dragging(p) && p->D.kind != K_NONE);
}

static int tool_hit(const struct fig_tv_priv *p, float x, float y)
{
    if (p->tools.value < 0.5f) return T_NONE;
    if (hypotf(x - TOOL_UX, y - TOOL_Y) < 48) return p->pend.id && p->pend.listening ? T_X : T_UNDO;
    if (hypotf(x - TOOL_DX, y - TOOL_Y) < 48 && !(p->pend.id && p->pend.listening)) return T_DEL;
    if (fig_edge_button_hit(MIC_H, x, y)) return T_MIC;
    return T_NONE;
}

static void mic_event(fig_textview_t *tv, int ev)
{
    if (tv->on_mic) tv->on_mic(tv, ev);
}

static void finger_down(fig_textview_t *tv, float x, float y, double t)
{
    struct fig_tv_priv *p = tv->p;
    p->vel = 0; p->autoScroll = false;
    memset(&p->P, 0, sizeof p->P);
    p->P.down = true; p->P.mode = M_WAIT; p->P.x0 = p->P.x = x; p->P.y0 = p->P.y = y; p->P.t0 = p->P.lastT = p->now; p->P.lastY = y;
    (void)t;
    // the handles first (they sit over the text), never over the tools
    if (tv->editable && p->handlesA.value > 0.5f && !dictating(p)) {
        int cand[2], nc = 0;
        if (p->sb > p->sa) { cand[nc++] = K_START; cand[nc++] = K_END; } else if (p->caret >= 0) cand[nc++] = K_CARET;
        int best = K_NONE; float bd = HANDLE_TARGET;
        for (int k = 0; k < nc; k++) {
            hpos_t h = handle_pos(p, cand[k]);
            float d = hypotf(x - h.x, y - h.y);
            if (d < bd && !(p->tools.value > 0.5f && y > 292)) { bd = d; best = cand[k]; }
        }
        if (best != K_NONE) {
            caret_t c = caret_at(p, best == K_CARET ? p->caret : best == K_START ? p->sa : p->sb);
            p->P.mode = M_HANDLE;
            p->D = (typeof(p->D)){ .kind = best, .ox = x - c.x, .oy = y - (c.y + c.h / 2), .lastIdx = -1 };
            return;
        }
    }
    int th = tools_wanted(tv) || (p->pend.id && p->pend.listening) ? tool_hit(p, x, y) : T_NONE;
    if (th != T_NONE) { p->P.mode = M_TOOL; p->P.tool = th; p->P.toolT = p->now; fig_sfx(FIG_SFX_CLICK); }
}

static void finger_move(fig_textview_t *tv, float x, float y)
{
    struct fig_tv_priv *p = tv->p;
    float dx = x - p->P.x0, dy = y - p->P.y0, dt = (float)fmax(1e-3, p->now - p->P.lastT);
    p->P.v = 0.5f * p->P.v + 0.5f * (y - p->P.lastY) / dt;
    p->P.lastY = y; p->P.lastT = p->now; p->P.x = x; p->P.y = y;
    switch (p->P.mode) {
    case M_HANDLE:
        if (!p->D.moved) { if (hypotf(dx, dy) < 6) return; p->D.moved = true; }
        handle_move(tv, x, y);
        return;
    case M_LP:                                                         // holding on: moving extends it (a still finger doesn't,
        if (!p->D.lpMoved && hypotf(dx, dy) < 6) return;              //   even as the text settles under it)
        p->D.lpMoved = true;
        handle_move(tv, x, y);
        return;
    case M_TOOL:
        if (p->P.tool == T_MIC && p->pend.id && p->pend.listening && !p->pend.tapMode)
            p->pend.armed = hypotf(x - TOOL_UX, y - TOOL_Y) < 56 || dx < -80;    // slide onto × (or 80 px left): dropped
        return;
    case M_WAIT:
        if (hypotf(dx, dy) <= SLOP) return;
        // editing, a swipe right from anywhere but the text being edited ends the editing first (a second one goes back);
        // a stroke that starts on a handle or the selection is an edit gesture (those were taken at the press)
        if (editing(tv) && dx > 0 && fabsf(dx) > 1.4f * fabsf(dy) && !on_selection(p, p->P.x0, p->P.y0)) { p->P.mode = M_DISMISS; return; }
        if (fig_nav_gesture(p->P.x0, p->P.y0, dx, dy)) { p->P.mode = M_OS; return; }   // back, the top: the OS's
        p->P.mode = M_SCROLL;
        p->P.s0 = p->scroll; p->P.ys = y;
        p->toolsOn = false;                                            // press and move: the tools go (the cursor stays)
        p->scrollShow = 1;
        return;
    case M_SCROLL:
        p->scroll = clampf(p->P.s0 - (y - p->P.ys), 0, max_scroll(p));
        p->scrollShow = 1;
        return;
    default: return;
    }
}

static void finger_up(fig_textview_t *tv)
{
    struct fig_tv_priv *p = tv->p;
    int mode = p->P.mode;
    p->P.down = false;
    switch (mode) {
    case M_HANDLE:
        if (!p->D.moved) { p->D.kind = K_NONE; p->toolsOn = true; p->blink0 = p->now; return; }   // a tap on it: the tools
        // fall through
    case M_LP:
        p->D.kind = K_NONE; fig_spring_to(&p->la, 0); p->toolsOn = true; p->blink0 = p->now; keep_visible(tv);
        return;
    case M_TOOL: {
        int tool = p->P.tool;
        if (tool == T_MIC) {
            if (p->pend.id && p->pend.listening && !p->pend.tapMode) mic_event(tv, p->pend.armed ? FIG_TV_MIC_CANCEL : FIG_TV_MIC_STOP);
            else if (p->pend.id && p->pend.listening && p->pend.tapMode) { if (p->now - p->pend.t0 > 0.3) mic_event(tv, FIG_TV_MIC_STOP); }
            else if (!p->P.micStarted && !p->pend.id) { p->micTap = true; mic_event(tv, FIG_TV_MIC_START); p->micTap = false; }   // a tap: until the next
        } else if (tool == T_X) mic_event(tv, FIG_TV_MIC_CANCEL);
        else if (tool == T_UNDO) fig_textview_undo(tv);
        else if (tool == T_DEL && p->now - p->P.toolT < DEL_REPEAT_AFTER) fig_textview_delete_back(tv);
        if (p->pend.id) p->pend.armed = false;
        return;
    }
    case M_SCROLL: p->vel = -p->P.v; return;
    case M_DISMISS: if (p->P.x - p->P.x0 > 48) { fig_sfx(FIG_SFX_CLICK); fig_textview_end_editing(tv); } return;
    case M_WAIT: tap_text(tv, p->P.x0, p->P.y0); return;
    default: return;
    }
}

void fig_textview_touch(fig_textview_t *tv, bool on, float x, float y, double t)
{
    if (!tv || !tv->p) return;
    struct fig_tv_priv *p = tv->p;
    if (on && !p->P.down) { finger_down(tv, x, y, t); return; }
    if (!p->P.down) return;
    if (on) { finger_move(tv, x, y); return; }
    if (fig_nav_raw_cancel()) {                                            // the OS took the gesture: nothing of ours happens
        p->P.down = false;
        if (p->D.kind != K_NONE) { p->D.kind = K_NONE; fig_spring_to(&p->la, 0); }
        return;
    }
    finger_up(tv);
}

uint8_t fig_textview_swipe(const fig_textview_t *tv) { return tv && tv->p && editing(tv) ? FIG_SWIPE_CONTENT : FIG_SWIPE_BACK; }

// ----- the frame -----

static bool rotary(void *ctl, int d)
{
    struct fig_tv_priv *p = ((fig_textview_t *)ctl)->p;
    float from = p->autoScroll ? p->to.target : p->scroll, to = clampf(from + d * 1.5f * LH_READ, 0, max_scroll(p));
    if (to == from) return false;
    if (!p->autoScroll) fig_spring_snap(&p->to, p->scroll);
    fig_spring_to(&p->to, to);
    p->autoScroll = true; p->vel = 0; p->scrollShow = 1;
    return true;
}

void fig_textview_step(fig_textview_t *tv, float dt)
{
    if (!tv || !tv->p) return;
    struct fig_tv_priv *p = tv->p;
    p->now = fig_now();
    if (!editing(tv) && !p->P.down) fig_rotary_offer(tv, rotary);
    if (tv->title_first_line != p->title_first) { p->title_first = tv->title_first_line; relayout_from(p, 0); }
    if (!tv->editable && (p->caret >= 0 || p->sb > p->sa)) { p->caret = -1; p->sa = p->sb = 0; }
    // hold: the word under the finger, and moving on extends it
    if (p->P.down && p->P.mode == M_WAIT && p->now - p->P.t0 > HOLD_S) {
        if (tv->editable && !dictating(p)) {
            int i = hit_index(p, p->P.x0, p->P.y0), a = i, b = i;
            if (!fig_text_word_at(p->text, p->len, i, &a, &b)) { a = b = i; }
            fig_sfx(FIG_SFX_CLICK);
            if (b > a) { p->sa = a; p->sb = b; p->caret = -1; p->toolsOn = true; fig_spring_to(&p->handlesA, 1); }   // (no scroll under the finger)
            else set_caret(p, a);
            p->P.mode = M_LP;
            p->D = (typeof(p->D)){ .kind = b > a ? K_LP : K_CARET, .anchorA = a, .anchorB = b, .lastIdx = -1, .moved = true };
            caret_t c = caret_at(p, b);
            place_loupe(p, c.x, c.y + c.h / 2, p->P.y0);
        } else if (!tv->editable) { p->P.mode = M_NONE; if (tv->on_readonly_tap) tv->on_readonly_tap(tv); }
    }
    // the mic held: it listens from 160 ms (a shorter press is a tap: listening until the next tap)
    if (p->P.down && p->P.mode == M_TOOL && p->P.tool == T_MIC && !p->P.micStarted && !p->pend.id && p->now - p->P.toolT > MIC_HOLD_S) {
        p->P.micStarted = true; p->micTap = false;
        mic_event(tv, FIG_TV_MIC_START);
    }
    // delete held: again every 300 ms after 450 ms
    if (p->P.down && p->P.mode == M_TOOL && p->P.tool == T_DEL && p->now - p->P.toolT > DEL_REPEAT_AFTER) {
        if (p->P.rep == 0 || p->now - p->P.rep > DEL_REPEAT) { p->P.rep = p->now; fig_textview_delete_back(tv); }
    }
    if (p->D.kind != K_NONE && p->D.edge && p->P.down) {
        p->scroll = clampf(p->scroll + p->D.edge * EDGE_SCROLL * dt, 0, max_scroll(p));
        handle_move(tv, p->P.x, p->P.y);
    }
    if (!p->P.down && p->vel != 0) {                                    // the fling
        p->scroll += p->vel * dt;
        p->vel *= expf(-dt * 4.2f);
        if (fabsf(p->vel) < 8) p->vel = 0;
        if (p->scroll < 0 || p->scroll > max_scroll(p)) { p->scroll = clampf(p->scroll, 0, max_scroll(p)); p->vel = 0; }
        p->scrollShow = 1;
    }
    if (p->autoScroll) { fig_spring_step(&p->to, dt); p->scroll = p->to.value; if (!fig_spring_moving(&p->to)) p->autoScroll = false; }
    if (!(p->P.down && p->P.mode == M_SCROLL) && p->vel == 0) p->scrollShow = fmaxf(0, p->scrollShow - dt * 1.5f);
    fig_spring_to(&p->tools, tools_wanted(tv) ? 1 : 0);
    fig_spring_to(&p->lh, editing(tv) ? LH_EDIT : LH_READ);
    if (fig_spring_step(&p->lh, dt) || fig_spring_moving(&p->lh)) {
        place_lines(p);
        if (p->D.kind == K_NONE && !p->P.down) keep_visible(tv);
        p->scroll = clampf(p->scroll, 0, max_scroll(p));
    }
    if (!editing(tv)) fig_spring_to(&p->handlesA, 0);
    fig_spring_step(&p->tools, dt); fig_spring_step(&p->handlesA, dt);
    fig_spring_step(&p->la, dt); fig_spring_step(&p->lx, dt); fig_spring_step(&p->lyS, dt);
    state_changed(tv);
}

// ----- the app's calls -----

fig_textview_t *fig_textview_alloc(const fig_app_t *app)
{
    fig_textview_t *tv = heap_caps_calloc(1, sizeof *tv, MALLOC_CAP_SPIRAM);
    struct fig_tv_priv *p = heap_caps_calloc(1, sizeof *p, MALLOC_CAP_SPIRAM);
    if (!tv || !p) { heap_caps_free(tv); heap_caps_free(p); return NULL; }
    p->text = heap_caps_malloc(FIG_TEXT_MAX + 1, MALLOC_CAP_SPIRAM);
    p->L = heap_caps_malloc(sizeof *p->L * MAXL, MALLOC_CAP_SPIRAM);
    p->ly = heap_caps_malloc(sizeof *p->ly * MAXL, MALLOC_CAP_SPIRAM);
    p->tmp = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM);
    if (!p->text || !p->L || !p->ly || !p->tmp) {
        heap_caps_free(p->text); heap_caps_free(p->L); heap_caps_free(p->ly); heap_caps_free(p->tmp); heap_caps_free(p); heap_caps_free(tv);
        return NULL;
    }
    tv->p = p;
    static bool registered;
    if (!registered) { registered = true; fig_console_add("text", cmd_text); }
    p->app = app;
    p->body = &FIG_TYPE_BODY_LARGE; p->title = &FIG_TYPE_TITLE_MEDIUM; p->meta = &FIG_TYPE_BODY_SMALL;
    p->text[0] = 0;
    p->caret = -1; p->lastState = FIG_TV_IDLE;
    fig_spring_init(&p->lh, LH_READ, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.05f);
    fig_spring_init(&p->to, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.3f);
    fig_spring_init(&p->tools, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.004f);
    fig_spring_init(&p->handlesA, 0, FIG_SPRING_WEAR_DEFAULT_EFFECTS, 0.004f);
    fig_spring_init(&p->la, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.004f);
    fig_spring_init(&p->lx, C, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.2f);
    fig_spring_init(&p->lyS, C, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.2f);
    relayout_from(p, 0);
    return tv;
}

void fig_textview_free(fig_textview_t *tv)
{
    if (!tv) return;
    if (focus == tv) focus = NULL;
    struct fig_tv_priv *p = tv->p;
    if (p) {
        undo_clear(p);
        heap_caps_free(p->text); heap_caps_free(p->L); heap_caps_free(p->ly); heap_caps_free(p->tmp); heap_caps_free(p);
    }
    heap_caps_free(tv);
}

bool fig_textview_set(fig_textview_t *tv, const char *s, int n)
{
    if (!tv || !tv->p) return false;
    struct fig_tv_priv *p = tv->p;
    if (!s || n < 0) n = 0;
    bool cut = n > FIG_TEXT_MAX;
    if (cut) { n = FIG_TEXT_MAX; while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }   // (s[n] exists: n < the given n)
    if (n) memcpy(p->text, s, (size_t)n);
    p->len = n;
    p->text[n] = 0;
    undo_clear(p);
    p->caret = -1; p->sa = p->sb = 0;
    p->pend.id = 0; p->flash.t = 0;
    p->scroll = 0; p->vel = 0; p->autoScroll = false; p->toolsOn = false;
    memset(&p->P, 0, sizeof p->P); p->D.kind = K_NONE;
    fig_spring_snap(&p->lh, LH_READ); fig_spring_snap(&p->tools, 0); fig_spring_snap(&p->handlesA, 0); fig_spring_snap(&p->la, 0);
    p->title_first = tv->title_first_line; p->header = tv->header_h;
    relayout_from(p, 0);
    p->lastState = FIG_TV_IDLE;
    return !cut;
}

const char *fig_textview_text(const fig_textview_t *tv, int *n)
{
    if (!tv || !tv->p) { if (n) *n = 0; return ""; }
    if (n) *n = tv->p->len;
    return tv->p->text;
}

int fig_textview_state(const fig_textview_t *tv)
{
    if (!tv || !tv->p) return FIG_TV_IDLE;
    return tv->p->sb > tv->p->sa ? FIG_TV_SELECTION : tv->p->caret >= 0 ? FIG_TV_CURSOR : FIG_TV_IDLE;
}

void fig_textview_range(const fig_textview_t *tv, int *a, int *b)
{
    if (!tv || !tv->p) { *a = *b = -1; return; }
    const struct fig_tv_priv *p = tv->p;
    if (p->sb > p->sa) { *a = p->sa; *b = p->sb; } else { *a = *b = p->caret; }
}

void fig_textview_caret(fig_textview_t *tv, int at)
{
    if (!tv || !tv->p || !tv->editable) return;
    struct fig_tv_priv *p = tv->p;
    set_caret(p, at < 0 ? 0 : at > p->len ? p->len : at);
    p->toolsOn = true;
    fig_spring_to(&p->handlesA, 1);
    keep_visible(tv);
}

void fig_textview_select(fig_textview_t *tv, int a, int b)
{
    if (!tv || !tv->p || !tv->editable) return;
    struct fig_tv_priv *p = tv->p;
    a = a < 0 ? 0 : a > p->len ? p->len : a;
    b = b < 0 ? 0 : b > p->len ? p->len : b;
    select_range(tv, a, b);
}

bool fig_textview_editing(const fig_textview_t *tv) { return tv && tv->p && editing(tv); }

bool fig_textview_end_editing(fig_textview_t *tv)
{
    if (!tv || !tv->p || !editing(tv)) return false;
    struct fig_tv_priv *p = tv->p;
    if (p->pend.id && p->pend.listening && tv->on_mic) tv->on_mic(tv, FIG_TV_MIC_CANCEL);   // (a dictation still listening: dropped)
    fig_textview_put_away(tv);
    p->autoScroll = false;
    return true;
}

void fig_textview_put_away(fig_textview_t *tv)
{
    if (!tv || !tv->p) return;
    struct fig_tv_priv *p = tv->p;
    p->caret = -1; p->sa = p->sb = 0; p->toolsOn = false; p->D.kind = K_NONE;
    fig_spring_to(&p->la, 0);
}

// ----- dictation -----

static void pill_size(struct fig_tv_priv *p)
{
    float w = 112;
    if (!p->pend.listening && p->pend.label[0]) {
        const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_LABEL_SMALL, p->pend.label, 0, 1, FIG_TEXT_LEFT);
        if (tl) w = fminf(COLW - 20, tl->box_w + 2 * PILL_PAD + 12);
    }
    if (w != p->pend.w) { p->pend.w = w; relayout_from(p, p->pend.a); }
}

bool fig_textview_pending(fig_textview_t *tv, uint32_t id)
{
    if (!tv || !tv->p || !id) return false;
    struct fig_tv_priv *p = tv->p;
    int a = p->sb > p->sa ? p->sa : p->caret, b = p->sb > p->sa ? p->sb : p->caret;
    if (a < 0) return false;
    p->pend.id = id; p->pend.a = a; p->pend.b = b; p->pend.listening = true; p->pend.tapMode = p->micTap;
    p->pend.label[0] = 0; p->pend.armed = false; p->pend.t0 = p->now = fig_now(); p->pend.w = 0;
    fig_spring_to(&p->handlesA, 0);
    pill_size(p);
    relayout_from(p, a);
    return true;
}

void fig_textview_pending_wait(fig_textview_t *tv, uint32_t id, const char *label)
{
    if (!tv || !tv->p || !id || tv->p->pend.id != id) return;
    struct fig_tv_priv *p = tv->p;
    p->pend.listening = false; p->pend.armed = false;
    snprintf(p->pend.label, sizeof p->pend.label, "%s", label ? label : "");
    pill_size(p);
}

bool fig_textview_resolve(fig_textview_t *tv, uint32_t id, const char *s, int n)
{
    if (!tv || !tv->p || !id || tv->p->pend.id != id || !s || n < 0) return false;
    struct fig_tv_priv *p = tv->p;
    int a = p->pend.a, b = p->pend.b;
    p->pend.id = 0;                                                     // (the layout without the pill)
    relayout_from(p, a);
    while (n > 0 && (s[0] == ' ')) { s++; n--; }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\n')) n--;
    if (n == 0) { fig_spring_to(&p->handlesA, 1); return true; }
    // a space before the words when the one before them needs it, after them when a word follows
    char *buf = heap_caps_malloc((size_t)n + 3, MALLOC_CAP_SPIRAM);
    if (!buf) return false;
    int k = 0, l;
    uint32_t before = a > 0 ? fig_utf8_at(p->text, p->len, fig_utf8_prev(p->text, p->len, a), &l) : '\n';
    uint32_t after = b < p->len ? fig_utf8_at(p->text, p->len, b, &l) : '\n';
    bool lead = a > 0 && before != ' ' && before != '\n' && before != '(' && before != '\t';
    if (lead) buf[k++] = ' ';
    memcpy(buf + k, s, (size_t)n); k += n;
    if (after != '\n' && after != ' ' && fig_text_word_cp(after) && after != '\'' && after != '-') buf[k++] = ' ';
    bool ok = apply(tv, a, b - a, buf, k, true);
    heap_caps_free(buf);
    if (!ok) return false;
    int s0 = a + (lead ? 1 : 0);
    p->flash.a = s0; p->flash.b = s0 + n; p->flash.t = p->now > 0 ? p->now : fig_now();
    set_caret(p, s0 + n);
    p->toolsOn = true;
    fig_spring_to(&p->handlesA, 1);
    keep_visible(tv);
    return true;
}

void fig_textview_unpend(fig_textview_t *tv, uint32_t id)
{
    if (!tv || !tv->p || !id || tv->p->pend.id != id) return;
    struct fig_tv_priv *p = tv->p;
    int a = p->pend.a;
    p->pend.id = 0;
    relayout_from(p, a);
    fig_spring_to(&p->handlesA, 1);
}

uint32_t fig_textview_pending_id(const fig_textview_t *tv, bool *listening)
{
    if (!tv || !tv->p) { if (listening) *listening = false; return 0; }
    if (listening) *listening = tv->p->pend.id && tv->p->pend.listening;
    return tv->p->pend.id;
}

void fig_textview_context(const fig_textview_t *tv, char *before, int nb, char *after, int na)
{
    if (nb < 1 || na < 1) return;
    before[0] = after[0] = 0;
    if (!tv || !tv->p) return;
    const struct fig_tv_priv *p = tv->p;
    int a = p->pend.id ? p->pend.a : p->sb > p->sa ? p->sa : p->caret, b = p->pend.id ? p->pend.b : p->sb > p->sa ? p->sb : p->caret;
    if (a < 0) a = b = 0;
    int s = a - (nb - 1);
    if (s < 0) s = 0;
    while (s < a && !fig_utf8_boundary(p->text, p->len, s)) s++;
    memcpy(before, p->text + s, (size_t)(a - s)); before[a - s] = 0;
    int e = b + (na - 1);
    if (e > p->len) e = p->len;
    while (e > b && !fig_utf8_boundary(p->text, p->len, e)) e--;
    memcpy(after, p->text + b, (size_t)(e - b)); after[e - b] = 0;
}

// ----- scenario words -----

bool fig_textview_point(fig_textview_t *tv, const char *what, float *x, float *y)
{
    if (!tv || !tv->p || !what || !*what) return false;
    struct fig_tv_priv *p = tv->p;
    char *end;
    long at = strtol(what, &end, 10);
    if (*end == 0) {
        caret_t c = caret_at(p, fig_text_snap(p->text, p->len, (int)at));
        *x = c.x; *y = c.y + c.h / 2;
        return true;
    }
    char w[64];                                                        // WORD#N: its Nth occurrence
    snprintf(w, sizeof w, "%s", what);
    int nth = 1;
    char *hash = strrchr(w, '#');
    if (hash && hash[1]) { nth = atoi(hash + 1); *hash = 0; }
    const char *hit = p->text;
    for (int k = 0; hit && k < nth; k++) { hit = strstr(k ? hit + 1 : hit, w); }
    if (!hit || !w[0]) return false;
    int a = (int)(hit - p->text), b = a + (int)strlen(w);
    caret_t ca = caret_at(p, a), cb = caret_at(p, b);
    if (ca.line != cb.line) cb = caret_at(p, fig_text_grapheme_next(p->text, p->len, a));
    *x = (ca.x + cb.x) / 2; *y = ca.y + ca.h / 2;
    return true;
}

bool fig_textview_handle_point(fig_textview_t *tv, const char *which, float *x, float *y)
{
    if (!tv || !tv->p || !which) return false;
    struct fig_tv_priv *p = tv->p;
    int k = !strcmp(which, "caret") ? K_CARET : !strcmp(which, "start") ? K_START : !strcmp(which, "end") ? K_END : K_NONE;
    if (k == K_NONE || (k == K_CARET && p->caret < 0) || (k != K_CARET && p->sb <= p->sa)) return false;
    hpos_t h = handle_pos(p, k);
    *x = h.x; *y = h.y;
    return true;
}

// the board's console: `text where WORD|AT`, `text handle caret|start|end` print the point (then `in tap X Y`); the
// simulator's scenario words `text tap|hold|handle …` drive it (tools/host/src/host.c)
static void cmd_text(const char *a, const char *rest)
{
    char line[96];
    snprintf(line, sizeof line, "%s%s%s", a ? a : "", rest && *rest ? " " : "", rest ? rest : "");
    char w0[16] = "", w1[64] = "";
    sscanf(line, "%15s %63s", w0, w1);
    fig_textview_t *tv = focus;
    float x, y;
    bool ok = tv && (!strcmp(w0, "handle") ? fig_textview_handle_point(tv, w1, &x, &y) : fig_textview_point(tv, w1, &x, &y));
    if (ok) printf("@OK text %.0f %.0f\n", x, y);
    else printf("@ERR text where WORD|AT | text handle caret|start|end (none on screen)\n");
}
