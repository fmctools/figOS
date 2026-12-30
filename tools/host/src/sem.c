// The semantics tree (host_sem.h): the toolkit's hooks record what each frame drew, in screen pixels. A frame's nodes
// are collected between host_gfx_begin and host_gfx_end (the probe pass, which only hashes, records nothing); a skipped
// frame keeps the last tree, since the panel keeps the last frame.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "fig_nav.h"
#include "gfx.h"
#include "host_sem.h"

// The recorder's own time on the Mac (the frame task's CPU clock): host.c takes it out of the frame's drawing time, so
// the cost model prices the firmware's drawing, not the harness's bookkeeping
#include <time.h>
double host_sem_us;
static int semDepth;
static double semT0;
double host_thread_us(void);                     // src/thread_clock.c: the clock host.c's draw timing reads
static double cpu_us(void) { return host_thread_us(); }
#define SEM_IN() do { if (!semDepth++) semT0 = cpu_us(); } while (0)
#define SEM_OUT() do { if (!--semDepth) host_sem_us += cpu_us() - semT0; } while (0)

/// The recorder's time from code outside this file (a list's end, scrolled on a copy: list.c)
void host_sem_time(bool in) { if (in) SEM_IN(); else SEM_OUT(); }

#define MAXN 768
static sem_node_t build[MAXN], tree[MAXN];
static int nbuild, ntree;
static bool building;
static int part;

// what is drawn outside a screen's own drawing (nav.c draws the screens) is the OS's over them: dialogs, notifications,
// the gesture tour, the blind
void host_sem_frame_begin(void) { nbuild = 0; building = true; part = SEM_PART_OVERLAY; }
void host_sem_frame_keep(void) { building = false; }     // a frame of a ring alone (os.c): the tree stays the last whole one's
void host_sem_frame_end(void)
{
    if (!building) return;
    memcpy(tree, build, sizeof(sem_node_t) * (size_t)nbuild);
    ntree = nbuild;
    building = false;
}
int host_sem_count(void) { return ntree; }
const sem_node_t *host_sem_at(int i) { return i >= 0 && i < ntree ? &tree[i] : NULL; }

static bool live(void) { return building && !gfx_probing(); }
static sem_node_t *add(sem_kind_t k, const char *label, float x0, float y0, float x1, float y1, float a)
{
    if (!live() || nbuild == MAXN) return NULL;
    sem_node_t *n = &build[nbuild++];
    memset(n, 0, sizeof *n);
    n->kind = k; n->part = (sem_part_t)part;
    snprintf(n->label, sizeof n->label, "%s", label ? label : "");
    n->x0 = x0; n->y0 = y0; n->x1 = x1; n->y1 = y1; n->a = a;
    const fig_screen_t *s = fig_nav_current();
    n->screen = s ? s->name : "?";
    extern bool fig__in_list;
    n->inlist = fig__in_list;
    return n;
}

static void host_sem_arc_body(int kind, const char *label, float cx, float cy, float r_in, float r_out, float a0, float a1, float a)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i <= 16; i++) {
        float t = (a0 + (a1 - a0) * i / 16) * 3.14159265f / 180;
        for (int e = 0; e < 2; e++) {
            float rr = e ? r_in : r_out, x = cx + rr * cosf(t), y = cy + rr * sinf(t);
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    add((sem_kind_t)kind, label, x0, y0, x1, y1, a);
}

int host_sem_part(int p) { int was = part; part = p; return was; }

void host_sem_ink(float x0, float y0, float x1, float y1, float a);

// ----- text -----

// fig_text_layer's strings (the layer itself keeps only the coverage): the latest string per layer pointer
#define NAMES 128
static struct { const fig_text_layer_t *l; char s[64]; } names[NAMES];
static int nnames;
const fig_text_layer_t *fig__text_layer_impl(const fig_text_style_t *st, const char *s, float wrap_w, int max_lines, fig_text_align_t align);
/// text.c's fig_text_layer (renamed by the Makefile), with the string noted for the layer it returns
const fig_text_layer_t *fig_text_layer(const fig_text_style_t *st, const char *s, float wrap_w, int max_lines, fig_text_align_t align)
{
    const fig_text_layer_t *l = fig__text_layer_impl(st, s, wrap_w, max_lines, align);
    host_sem_layer_name(l, s);
    return l;
}
static void layer_name_body(const fig_text_layer_t *l, const char *s);
void host_sem_layer_name(const fig_text_layer_t *l, const char *s) { SEM_IN(); layer_name_body(l, s); SEM_OUT(); }
static void layer_name_body(const fig_text_layer_t *l, const char *s)
{
    if (!l) return;
    for (int i = 0; i < NAMES; i++) if (names[i].l == l) { snprintf(names[i].s, sizeof names[i].s, "%s", s ? s : ""); return; }
    int k = nnames++ % NAMES;
    names[k].l = l;
    snprintf(names[k].s, sizeof names[k].s, "%s", s ? s : "");
}
static const char *layer_name(const fig_text_layer_t *l)
{
    for (int i = 0; i < NAMES; i++) if (names[i].l == l) return names[i].s;
    return "";
}

// The tree is in the 466 reference space at every panel size (the toolkit draws there; the drawing calls map it to the
// panel: multi-size.md §7): the glass is the circle of r 233 about (233, 233).
static bool outside_glass(float x, float y)
{
    float r = FIG_REF_C, dx = x - r, dy = y - r;
    return dx * dx + dy * dy > r * r;
}

/// A text layer drawn with its box's top-left at (x, y), scaled by k: the box of its ink (coverage over a quarter) and
/// how many of those pixels fall outside the glass (cut by it).
static void host_sem_text_layer_body(const fig_text_layer_t *l, float x, float y, float k, float a)
{
    if (!live() || !l || !l->cov || a <= 0.004f) return;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    int out = 0, ink = 0;
    for (int j = 0; j < l->h; j++)
        for (int i = 0; i < l->w; i++) {
            if (l->cov[j * l->w + i] < 64) continue;
            float px = x + (l->ox + i + 0.5f) * k, py = y + (l->oy + j + 0.5f) * k;
            if (px < x0) x0 = px;
            if (px > x1) x1 = px;
            if (py < y0) y0 = py;
            if (py > y1) y1 = py;
            if (outside_glass(px, py)) out++;
            ink++;
        }
    if (x1 < x0) return;                       // (spaces: no ink)
    sem_node_t *n = add(SEM_TEXT, layer_name(l), x0, y0, x1, y1, a);
    if (n) { n->out = (int)(out * k * k + 0.5f); n->ink = (int)(ink * k * k + 0.5f); }
    host_sem_ink(x0, y0, x1, y1, a);
}

/// Curved text (TimeText, the top bar's labels, statuses): its band from angle a0 to a1 (degrees, 0 at 3 o'clock,
/// clockwise) at radius r, px tall.
static void host_sem_curved_body(const char *s, float cx, float cy, float r, float px, float a0, float a1, float a)
{
    if (!live() || !s || !*s || a <= 0.004f) return;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i <= 16; i++) {
        float t = (a0 + (a1 - a0) * i / 16) * 3.14159265f / 180;
        for (int e = 0; e < 2; e++) {
            float rr = r - e * px, x = cx + rr * cosf(t), y = cy + rr * sinf(t);
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    sem_node_t *n = add(SEM_TEXT, s, x0, y0, x1, y1, a);
    if (n) memcpy(n->arc, (float[6]){ cx, cy, r - px, r, fminf(a0, a1), fmaxf(a0, a1) }, sizeof n->arc);
}

// ----- targets, the top bar -----

static void host_sem_target_body(const char *label, float x0, float y0, float x1, float y1) { add(SEM_TARGET, label, x0, y0, x1, y1, 1); }
void host_sem_bar(const char *label, float x0, float y0, float x1, float y1, float a) { add(SEM_BAR, label, x0, y0, x1, y1, a); }

// ----- boxes a callback draws in, and drawing that leaves them -----

#define BOXES 8
static struct { char name[48]; float x0, y0, x1, y1; bool told; } box[BOXES];
static int nbox;
void host_sem_box_push(const char *name, float x0, float y0, float x1, float y1)
{
    if (nbox < BOXES) {
        snprintf(box[nbox].name, sizeof box[nbox].name, "%s", name);
        box[nbox].x0 = x0; box[nbox].y0 = y0; box[nbox].x1 = x1; box[nbox].y1 = y1; box[nbox].told = false;
        add(SEM_BOX, name, x0, y0, x1, y1, 1);
    }
    nbox++;
}
void host_sem_box_pop(void) { if (nbox > 0) nbox--; }
#define SPILL_SLACK 2.0f                       // antialiasing reaches a pixel or so past a shape's edge
static void host_sem_ink_body(float x0, float y0, float x1, float y1, float a)
{
    if (!live() || nbox <= 0 || nbox > BOXES || a <= 0.004f) return;
    int b = nbox - 1;
    float past = fmaxf(fmaxf(box[b].x0 - x0, x1 - box[b].x1), fmaxf(box[b].y0 - y0, y1 - box[b].y1));
    if (past <= SPILL_SLACK || box[b].told) return;
    box[b].told = true;                        // once per box a frame
    sem_node_t *n = add(SEM_SPILL, box[b].name, x0, y0, x1, y1, a);
    if (n) { n->out = (int)ceilf(past); snprintf(n->box, sizeof n->box, "%s", box[b].name); }
}

void host_sem_listend(const char *label, float s, float x0, float y0, float x1, float y1, bool hits, float r)
{
    sem_node_t *n = add(SEM_LISTEND, label, x0, y0, x1, y1, 1);
    if (n) { n->s = s; n->ok = hits; n->out = (int)(r + 0.5f); }   // (out: its corners' radius; 0: no container)
}


// ----- the layout checks -----
//
// Run on the tree of a screen at rest (host.c decides when). Each finds one kind of mistake a designer would see on
// the glass and the pictures alone didn't flag:
//   glass-clip       text whose glyphs fall outside the glass (cut by its edge): more than 8 px of ink outside
//   small-target     a touch target under 96 px (48 dp) across, either way
//   top-bar-overlap  a screen's own text or target (outside a list) under the top bar's slots or TimeText
//   text-overlap     two texts of the screen whose ink overlaps by over a quarter of the smaller (both over half alpha)
//   list-end         a list's last row, scrolled to the end, not at full size, cut by the glass, or not hit by a tap
//                    on its middle (the footer or the edge over it)
//   outside-box      a callback drawing past the box the OS gave it (a list row, a hero, a tile's main slot)
static float inter(const sem_node_t *a, const sem_node_t *b)
{
    float w = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0), h = fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0);
    return w > 0 && h > 0 ? w * h : 0;
}
/// Two curved texts round one centre (a dial's numerals): apart when their bands or their angles are, whatever their boxes do.
static bool arcs_apart(const sem_node_t *a, const sem_node_t *b)
{
    const float *A = a->arc, *B = b->arc;
    if (A[3] <= 0 || B[3] <= 0 || fabsf(A[0] - B[0]) > 1 || fabsf(A[1] - B[1]) > 1) return false;
    float mid = remainderf((A[4] + A[5]) / 2 - (B[4] + B[5]) / 2, 360);
    float touch = 0.25f * fminf(A[3] - A[2], B[3] - B[2]);        // (a band is the font's size: a quarter of it is no ink)
    return A[2] + touch >= B[3] || B[2] + touch >= A[3] || fabsf(mid) >= (A[5] - A[4] + B[5] - B[4]) / 2;
}
static float area(const sem_node_t *a) { return fmaxf(0, a->x1 - a->x0) * fmaxf(0, a->y1 - a->y0); }
static sem_problem_t *problem(sem_problem_t *out, int *n, int cap, const char *check, const sem_node_t *a, const sem_node_t *b)
{
    if (*n >= cap) return NULL;
    sem_problem_t *p = &out[(*n)++];
    memset(p, 0, sizeof *p);
    p->check = check;
    // reported once a run by check, screen and label (overlapping text once per screen: a changing number is one problem)
    snprintf(p->key, sizeof p->key, "%s|%s|%s", check, a->screen, strcmp(check, "text-overlap") ? a->label : "");
    p->screen = a->screen;
    snprintf(p->label, sizeof p->label, "%s", a->label);
    p->box[0][0] = a->x0; p->box[0][1] = a->y0; p->box[0][2] = a->x1; p->box[0][3] = a->y1; p->nbox = 1;
    if (b) { p->box[1][0] = b->x0; p->box[1][1] = b->y0; p->box[1][2] = b->x1; p->box[1][3] = b->y1; p->nbox = 2; }
    return p;
}

int host_sem_check(sem_problem_t *out, int cap, float min_target)
{
    int n = 0;
    for (int i = 0; i < ntree; i++) {
        const sem_node_t *a = &tree[i];
        sem_problem_t *p;
        switch (a->kind) {
        case SEM_TEXT:
            if (a->part == SEM_PART_OVERLAY || a->a < 0.5f) break;
            if (!a->inlist && a->out > 8 && a->out * 4 < a->ink * 3 && (p = problem(out, &n, cap, "glass-clip", a, NULL)))
                snprintf(p->msg, sizeof p->msg, "screen \"%s\": text \"%s\" is cut by the glass (%d px of it outside the circle)", a->screen, a->label, a->out);
            if (a->part != SEM_PART_SCREEN) break;
            for (int j = i + 1; j < ntree; j++) {
                const sem_node_t *b = &tree[j];
                if (b->kind != SEM_TEXT || b->part != SEM_PART_SCREEN || b->a < 0.5f) continue;
                float o = inter(a, b), m = fminf(area(a), area(b));
                if (m > 0 && o > 0.25f * m && !arcs_apart(a, b) && (p = problem(out, &n, cap, "text-overlap", a, b)))
                    snprintf(p->msg, sizeof p->msg, "screen \"%s\": texts \"%s\" and \"%s\" overlap (%.0f%% of the smaller)", a->screen, a->label, b->label, 100 * o / m);
            }
            /* fall through: text under the top bar */
        case SEM_TARGET:
            if (a->kind == SEM_TARGET && a->part == SEM_PART_SCREEN && !a->inlist && strncmp(a->label, "row ", 4)) {
                float w = a->x1 - a->x0, h = a->y1 - a->y0;
                if ((w < min_target - 0.5f || h < min_target - 0.5f) && (p = problem(out, &n, cap, "small-target", a, NULL)))
                    snprintf(p->msg, sizeof p->msg, "screen \"%s\": the touch target \"%s\" is %.0f × %.0f px of the 466 layout; at least %.0f (48 dp on this display) each way", a->screen, a->label, w, h, min_target);
            }
            if (a->part != SEM_PART_SCREEN || a->inlist || !strncmp(a->label, "row ", 4) || a->a < 0.5f) break;   // (a list's rows scroll under the bar)
            for (int j = 0; j < ntree; j++) {
                const sem_node_t *b = &tree[j];
                if (b->kind != SEM_BAR || b->a < 0.5f) continue;
                if (inter(a, b) > 16 && (p = problem(out, &n, cap, "top-bar-overlap", a, b)))
                    snprintf(p->msg, sizeof p->msg, "screen \"%s\": %s \"%s\" is under the top bar's %s (content starts below it: y ≥ 62 under TimeText)",
                             a->screen, a->kind == SEM_TEXT ? "text" : "the target", a->label, b->label);
            }
            break;
        case SEM_LISTEND: {
            float r = FIG_REF_C, cx = r, cy = r;             // (the tree is in the 466 reference space at every size)
            float dx = fmaxf(fabsf(a->x0 - cx), fabsf(a->x1 - cx)), dy = fmaxf(fabsf(a->y0 - cy), fabsf(a->y1 - cy));
            float h = a->y1 - a->y0, rr = fminf(h / 2, (float)a->out);         // its container's corners (0: no container)
            float ex = dx - rr, ey = dy - rr, cut = a->out > 0 ? sqrtf(ex * ex + ey * ey) + rr - r : 0;   // (text alone: not judged by its box)
            const char *why = a->s < 0.99f ? "not at full size" : cut > 1 ? "cut by the glass" : !a->ok ? "a tap on its middle doesn't hit it" : NULL;
            if (why && (p = problem(out, &n, cap, "list-end", a, NULL)))
                snprintf(p->msg, sizeof p->msg, "screen \"%s\": the list's last row at the end of the list is %s (scale %.2f, %.0f px past the glass)", a->screen, why, a->s, cut > 0 ? cut : 0);
            break;
        }
        case SEM_SPILL:
            if ((p = problem(out, &n, cap, "outside-box", a, NULL))) {
                for (int j = 0; j < ntree; j++)
                    if (tree[j].kind == SEM_BOX && !strcmp(tree[j].label, a->box)) { p->box[1][0] = tree[j].x0; p->box[1][1] = tree[j].y0; p->box[1][2] = tree[j].x1; p->box[1][3] = tree[j].y1; p->nbox = 2; break; }
                snprintf(p->msg, sizeof p->msg, "screen \"%s\": drawing %d px outside its box (%s)", a->screen, a->out, a->box);
            }
            break;
        default: break;
        }
    }
    return n;
}

void host_sem_text_layer(const fig_text_layer_t *l, float x, float y, float k, float a) { SEM_IN(); host_sem_text_layer_body(l, x, y, k, a); SEM_OUT(); }

void host_sem_curved(const char *s, float cx, float cy, float r, float px, float a0, float a1, float a) { SEM_IN(); host_sem_curved_body(s, cx, cy, r, px, a0, a1, a); SEM_OUT(); }

void host_sem_ink(float x0, float y0, float x1, float y1, float a) { SEM_IN(); host_sem_ink_body(x0, y0, x1, y1, a); SEM_OUT(); }

void host_sem_arc(int kind, const char *label, float cx, float cy, float r_in, float r_out, float a0, float a1, float a) { SEM_IN(); host_sem_arc_body(kind, label, cx, cy, r_in, r_out, a0, a1, a); SEM_OUT(); }

static bool targetsMuted;
void host_sem_mute_targets(bool on) { targetsMuted = on; }
void host_sem_target(const char *label, float x0, float y0, float x1, float y1) { if (targetsMuted) return; SEM_IN(); host_sem_target_body(label, x0, y0, x1, y1); SEM_OUT(); }
