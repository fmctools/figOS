// Sample UI (the id stays playground): every component figOS ships, each live, in one app (design/round-shell/circular/
// circular.md; the prototype's 'playground'). Four discs: Circular (the eight circular controls, each a live page),
// Sliders (the pill family), Layers (the EdgeButton and its stacked form, list rows, sections and a footer, the top bar
// and its blind, a tool blind, the slide-up sheet, the dialogs, a notification, the talk bar, Link's status), Basics
// (colour, type, motion, curved text, app icons, the text view read and edited, the indicators, the classic controls).
// Each pushes its list, each row its page; a swipe right comes back.
//
// Its colours are the Clock's (Timer's seed 0xFACD35, the neutral scheme: dark grey containers, a cream primary), and
// no colour fields (2026-11-03: the vivid Orange scheme's tonal containers read brown everywhere).
// The seed picker went: every other shipped seed has a brown or olive container somewhere (primaryContainer for Orange,
// Coral, Red and Amber; the pill's rest for Sky, Violet and the greys).
#include "playground.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "playground";
#define C 233.0f
#define PI_F 3.14159265f
#define D2R (PI_F / 180)

static fig_color_t mix(fig_color_t a, fig_color_t b, float k) { return (fig_color_t){ a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k }; }
/// Text with its middle at y, as the prototype sets it (the baseline at y + 0.35 em), left from x.
static void text_l(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, fig_color_t c, float a)
{
    fig_text(st, s, f, x, y + st->size * 0.35f - fig_text_baseline(st), c, a);
}
/// The same, cut with an ellipsis at max_w (a row's text on a small panel, where the type is a step larger).
static void text_fit(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, float max_w, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_width(st, s) > max_w ? fig_text_layer(st, s, max_w, 1, FIG_TEXT_LEFT) : NULL;
    if (l) fig_layer(l, f, x, y + st->size * 0.35f - fig_text_baseline(st), c, a);
    else text_l(st, s, f, x, y, c, a);
}
static void text_r(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, fig_color_t c, float a)
{
    text_l(st, s, f, x - fig_text_width(st, s), y, c, a);
}

// ===== glyphs: each control drawn small (the prototype's G) =====
enum { G_NONE, G_DOT, G_CAROUSEL, G_WHEELS, G_MODE, G_THERMO, G_RING, G_SLICES, G_PAD, G_ICON, G_SWATCH };
static void ring_line(const fig_xf_t *f, float x, float y, float r, float w, fig_color_t c, float a)
{
    fig_gfx_arc(FIG_X(f, x), FIG_Y(f, y), r * f->k, w * f->k, 0, 2 * PI_F, c, a);   // figos-lint: allow (through FIG_X/FIG_Y and f->k)
}
static void poly(const fig_xf_t *f, float *xy, int n, fig_color_t c, float a)
{
    for (int i = 0; i < n; i++) { xy[2 * i] = FIG_X(f, xy[2 * i]); xy[2 * i + 1] = FIG_Y(f, xy[2 * i + 1]); }
    fig_gfx_fill_poly(xy, n, c, a);                                                      // figos-lint: allow (through FIG_X/FIG_Y)
}
static void glyph(const fig_xf_t *f, float a, int g, int arg, float x, float y)
{
    const fig_theme_t *th = fig_theme();
    float xy[2 * 64];
    switch (g) {
    case G_DOT: ring_line(f, x, y, 15, 2, th->outlineVariant, a); fig_circle(f, x + 10.6f, y - 10.6f, 5, th->primary, a); break;
    case G_CAROUSEL:
        fig_circle(f, x - 16, y, 7, th->surfaceContainerHigh, a); fig_circle(f, x + 16, y, 7, th->surfaceContainerHigh, a);
        fig_circle(f, x, y, 11, th->primary, a); break;
    case G_WHEELS: {
        fig_circle(f, x, y, 20, th->surfaceContainerHigh, a);
        int n = 0;                                    // the gap between the two wheels, inside the circle
        for (int i = 0; i <= 16; i++) { float yy = -20 + 40.0f * i / 16, hw = fminf(34 - sqrtf(900 - yy * yy), sqrtf(fmaxf(0, 400 - yy * yy))); xy[2 * n] = x - hw; xy[2 * n + 1] = y + yy; n++; }
        for (int i = 16; i >= 0; i--) { float yy = -20 + 40.0f * i / 16, hw = fminf(34 - sqrtf(900 - yy * yy), sqrtf(fmaxf(0, 400 - yy * yy))); xy[2 * n] = x + hw; xy[2 * n + 1] = y + yy; n++; }
        poly(f, xy, n, th->surfaceContainer, a);
        fig_circ_text(&FIG_TYPE_BODY_EXTRA_SMALL, "9:50", f, x, y, 0.7f, th->onSurface, a);
        break;
    }
    case G_MODE:
        for (int k = -1; k <= 1; k += 2) fig_circle(f, x + 17 * sinf(k * 40 * D2R), y + 12 - 17 * cosf(k * 40 * D2R), 4.5f, th->surfaceContainerHigh, a);
        fig_rrect(f, x - 9, y - 11, 18, 10, FIG_RADIUS_FULL(10), th->primary, a); break;
    case G_THERMO: {
        int n = 0; const float A = 17, B = 6.5f;
        for (int i = 0; i <= 24; i++) { float t = PI_F * i / 24, xx = -A * cosf(t); xy[2 * n] = x + xx; xy[2 * n + 1] = y + 7 - B * powf(fmaxf(0, 1 - powf(fabsf(xx / A), 2.2f)), 1 / 2.2f); n++; }
        for (int i = 1; i < 24; i++) { float t = PI_F * i / 24, xx = A * cosf(t), notch = fabsf(xx) < 0.55f * A ? powf(cosf(xx / (0.55f * A) * PI_F / 2), 2) : 0;
                                       xy[2 * n] = x + xx; xy[2 * n + 1] = y + 7 + B * powf(fmaxf(0, 1 - powf(fabsf(xx / A), 2.2f)), 1 / 2.2f) - 1.3f * notch; n++; }
        poly(f, xy, n, th->toneKnob, a);
        for (int k = -3; k <= 3; k++) fig_rrect(f, x + k * 4 - 0.6f, y - 9, 1.2f, k % 3 ? 4 : 6, 0, th->toneTick, a);
        fig_rrect(f, x - 1, y - 13, 2, 6, FIG_RADIUS_FULL(2), th->vivid, a);
        break;
    }
    case G_RING:
        ring_line(f, x, y, 14, 8, th->pillRest, a);
        fig_gfx_arc(FIG_X(f, x), FIG_Y(f, y), 14 * f->k, 8 * f->k, -PI_F / 2, (220 - 90) * D2R, th->primary, a);   // figos-lint: allow (through FIG_X/FIG_Y and f->k)
        break;
    case G_SLICES: {
        static const float R[6] = { 17, 11, 14, 8, 16, 12 };
        for (int k = 0; k < 6; k++) {
            int n = 0; float a0 = k * 60 + 4;
            xy[0] = x; xy[1] = y; n = 1;
            for (int i = 0; i <= 8; i++) { float an = (a0 + 52.0f * i / 8) * D2R; xy[2 * n] = x + R[k] * sinf(an); xy[2 * n + 1] = y - R[k] * cosf(an); n++; }
            poly(f, xy, n, th->primary, a);
        }
        break;
    }
    case G_PAD:
        fig_circle(f, x, y, 18, th->toneField, a);
        fig_rrect(f, x - 14, y - 0.75f, 28, 1.5f, 0, th->vivid, a); fig_rrect(f, x - 0.75f, y - 14, 1.5f, 28, 0, th->vivid, a);
        fig_circle(f, x - 7, y + 7, 4, th->vivid, a); break;
    case G_ICON: fig_icon(f, arg, x, y, 30, th->onSurface, a); break;
    case G_SWATCH: {
        const fig_color_t *c = (const fig_color_t *)((const char *)th + arg);
        fig_circle(f, x, y, 18, *c, a); ring_line(f, x, y, 18, 1, th->outlineVariant, a); break;
    }
    }
}

// ===== the eight controls, each a live page (the prototype's values) =====
static const fig_screen_t *control_page(int k);

// ----- lists: rows scale with the glass's chord near the top and bottom (fig_list) -----
typedef struct { const char *label, *sub, *right; int glyph, arg; const fig_text_style_t *role; int act; } prow_t;
typedef struct page { const char *title; const prow_t *rows; int n; int row_h; fig_list_t *L; } page_t;
enum { ACT_NONE, ACT_CONTROL, ACT_SLIDER, ACT_LAYER, ACT_BASIC, ACT_LOG };

static void list_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    const page_t *p = L->ctx;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_circ_text(&FIG_TYPE_TITLE_MEDIUM, p->title, f, w / 2, h / 2, 1, th->onSurface, a); return; }
    const prow_t *q = &p->rows[i - 1];
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    if (q->glyph) glyph(f, a, q->glyph, q->arg, 50, h / 2);
    float tx = q->glyph ? 96 : 36;
    if (q->sub) {
        text_fit(&FIG_TYPE_LABEL_SMALL, q->label, f, tx, h / 2 - 14, w - tx - 10, th->onSurface, a);
        text_fit(&FIG_TYPE_BODY_EXTRA_SMALL, q->sub, f, tx, h / 2 + 18, w - tx - 10, th->onSurfaceVariant, a);
    } else text_l(q->role ? q->role : &FIG_TYPE_LABEL_SMALL, q->label, f, tx, h / 2, th->onSurface, a);
    if (q->right) text_r(&FIG_TYPE_BODY_EXTRA_SMALL, q->right, f, w - 36, h / 2, th->onSurfaceVariant, a);
}
static page_t *cur_page(void) { return (page_t *)fig_nav_current()->ctx; }
static void list_enter(void)
{
    page_t *p = cur_page();
    if (!p->L) p->L = fig_list_alloc();
    if (!p->L) return;
    fig_list_t *L = p->L;
    L->ctx = p; L->draw = list_item; L->n = p->n + 1;
    L->h[0] = 84; L->w[0] = 320; L->r0[0] = 0;
    for (int i = 0; i < p->n; i++) {
        int h = p->rows[i].role == &FIG_TYPE_NUMERAL_LARGE ? 112 : p->row_h;
        L->h[i + 1] = (int16_t)h; L->w[i + 1] = 414; L->r0[i + 1] = (int16_t)(h / 2);
    }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void list_step(float dt) { page_t *p = cur_page(); if (p->L) fig_list_step(p->L, dt); }
static void list_draw(const fig_xf_t *f, float a) { page_t *p = cur_page(); if (p->L) fig_list_draw(p->L, f, a); }
static void list_press(float x, float y, bool d) { page_t *p = cur_page(); if (p->L) { fig_list_press(p->L, x, y, d); if (p->L->pressed == 0) p->L->pressed = -1; } }
static bool list_drag(int ph, int ax, float dx, float dy, float v) { page_t *p = cur_page(); return p->L && fig_list_drag(p->L, ph, ax, dy); }
static void act(const prow_t *q);
static void list_tap(float x, float y)
{
    page_t *p = cur_page();
    int i = p->L ? fig_list_hit(p->L, x, y) : -1;
    if (i >= 1) act(&p->rows[i - 1]);
}
#define LIST_SCREEN(NAME, PAGE) static const fig_screen_t NAME = { .name = "playground: list", .app = &PLAYGROUND_APP, .enter = list_enter, \
    .step = list_step, .draw = list_draw, .press = list_press, .tap = list_tap, .drag = list_drag, .ctx = (void *)&PAGE }

static const prow_t CIRC_ROWS[] = {
    { "Dot dial", "One value round a ring", NULL, G_DOT, 0, NULL, ACT_CONTROL }, { "Carousel", "One of many, sideways", NULL, G_CAROUSEL, 1, NULL, ACT_CONTROL },
    { "Twin wheels", "Two lists of numbers", NULL, G_WHEELS, 2, NULL, ACT_CONTROL }, { "Mode dial", "One of 3 to 12 items", NULL, G_MODE, 3, NULL, ACT_CONTROL },
    { "Thermostat", "Fine steps, the last value", NULL, G_THERMO, 4, NULL, ACT_CONTROL }, { "Completing ring", "A level, 2 to 4 kinds", NULL, G_RING, 5, NULL, ACT_CONTROL },
    { "Slice chart", "One value per slice", NULL, G_SLICES, 6, NULL, ACT_CONTROL }, { "Cross pad", "Two values, one dot", NULL, G_PAD, 7, NULL, ACT_CONTROL },
};
static page_t CIRC = { "Circular", CIRC_ROWS, 8, 88 };
static const prow_t SLIDER_ROWS[] = {
    { "Disc", "A whole page", NULL, G_ICON, FIG_ICON_VOLUME, NULL, ACT_SLIDER }, { "Two halves", "Two on a page", NULL, G_ICON, FIG_ICON_LIGHT_MODE, NULL, ACT_SLIDER },
    { "Row (M)", "In a list", NULL, G_ICON, FIG_ICON_LIGHT_MODE, NULL, ACT_SLIDER }, { "Inline (S)", "Beside content", NULL, G_ICON, FIG_ICON_VOLUME, NULL, ACT_SLIDER },
    { "Rim slider", "Along the rim", NULL, G_ICON, FIG_ICON_TIMELAPSE, NULL, ACT_SLIDER }, { "Split card", "Card over black", NULL, G_ICON, FIG_ICON_GRID, NULL, ACT_SLIDER },
};
static page_t SLIDERS = { "Sliders", SLIDER_ROWS, 6, 88 };
enum { L_EDGE, L_EDGE_STACKED, L_ROWS, L_SECTIONS, L_BAR, L_TOOL, L_SHEET, L_ALERT, L_ALERT_OWN, L_CONFIRM, L_NOTIFY, L_TALK, L_LINK, L_N };
static const prow_t LAYER_ROWS[L_N] = {
    [L_EDGE] = { "EdgeButton", "The bottom action", NULL, G_ICON, FIG_ICON_CHECK, NULL, ACT_LAYER },
    [L_EDGE_STACKED] = { "EdgeButton, stacked", "Its label over its icon", NULL, G_ICON, FIG_ICON_GRID, NULL, ACT_LAYER },
    [L_ROWS] = { "List rows", "Radio, switch, check, action", NULL, G_ICON, FIG_ICON_LIST, NULL, ACT_LAYER },
    [L_SECTIONS] = { "List sections", "Subheaders and a footer", NULL, G_ICON, FIG_ICON_LIST, NULL, ACT_LAYER },
    [L_BAR] = { "Top bar", "One capsule, its blind", NULL, G_ICON, FIG_ICON_EXPAND_MORE, NULL, ACT_LAYER },
    [L_TOOL] = { "Tool blind", "One live tool in the blind", NULL, G_ICON, FIG_ICON_ADD, NULL, ACT_LAYER },
    [L_SHEET] = { "Slide-up sheet", "A list over the screen", NULL, G_ICON, FIG_ICON_EXPAND_MORE, NULL, ACT_LAYER },
    [L_ALERT] = { "AlertDialog", "Title, text, two buttons", NULL, G_ICON, FIG_ICON_INFO, NULL, ACT_LAYER },
    [L_ALERT_OWN] = { "Dialog, own buttons", "Its content, then Cancel", NULL, G_ICON, FIG_ICON_POWER, NULL, ACT_LAYER },
    [L_CONFIRM] = { "Confirmation", "Done, 4 s", NULL, G_ICON, FIG_ICON_CHECK, NULL, ACT_LAYER },
    [L_NOTIFY] = { "Notification", "A card from the top", NULL, G_ICON, FIG_ICON_NOTIFICATIONS, NULL, ACT_LAYER },
    [L_TALK] = { "Talk bar", "Cancel, voice, send", NULL, G_ICON, FIG_ICON_MIC, NULL, ACT_LAYER },
    [L_LINK] = { "Link status", "This app's connection", NULL, G_ICON, FIG_ICON_LAPTOP, NULL, ACT_LAYER },
};
static page_t LAYERS = { "Layers", LAYER_ROWS, L_N, 88 };
enum { B_COLOUR, B_TYPE, B_MOTION, B_CURVED, B_ICONS, B_TEXT, B_EDIT, B_IND, B_STEPPER, B_SMALL, B_N };
static const prow_t BASIC_ROWS[B_N] = {
    [B_COLOUR] = { "Colour", "The roles", NULL, G_SWATCH, offsetof(fig_theme_t, primary), NULL, ACT_BASIC },
    [B_TYPE] = { "Type", "The roles", NULL, G_ICON, FIG_ICON_EDIT, NULL, ACT_BASIC },
    [B_MOTION] = { "Motion", "The three springs", NULL, G_ICON, FIG_ICON_BOLT, NULL, ACT_BASIC },
    [B_CURVED] = { "Curved text", "Along the top and bottom", NULL, G_ICON, FIG_ICON_REFRESH, NULL, ACT_BASIC },
    [B_ICONS] = { "App icons", "Every app's", NULL, G_ICON, FIG_ICON_APPS, NULL, ACT_BASIC },
    [B_TEXT] = { "Text view", "Read only", NULL, G_ICON, FIG_ICON_INFO, NULL, ACT_BASIC },
    [B_EDIT] = { "Text edit", "Cursor, handles, loupe", NULL, G_ICON, FIG_ICON_KEYBOARD, NULL, ACT_BASIC },
    [B_IND] = { "Indicators", "Page, level, scroll", NULL, G_ICON, FIG_ICON_TIMELAPSE, NULL, ACT_BASIC },
    [B_STEPPER] = { "Stepper", "Plus and minus", NULL, G_ICON, FIG_ICON_ADD, NULL, ACT_BASIC },
    [B_SMALL] = { "Small controls", "Slider, switch, compact", NULL, G_ICON, FIG_ICON_VOLUME, NULL, ACT_BASIC },
};
static page_t BASICS = { "Basics", BASIC_ROWS, B_N, 88 };
#define SW(n) { #n, NULL, NULL, G_SWATCH, offsetof(fig_theme_t, n), &FIG_TYPE_BODY_SMALL, ACT_LOG }
static const prow_t COLOUR_ROWS[] = { SW(primary), SW(onPrimary), SW(primaryContainer), SW(onPrimaryContainer), SW(surfaceContainerLow),
    SW(surfaceContainer), SW(surfaceContainerHigh), SW(onSurface), SW(onSurfaceVariant), SW(outline), SW(outlineVariant), SW(pillRest), SW(error) };
static page_t COLOUR = { "Colour", COLOUR_ROWS, 13, 72 };
static const prow_t TYPE_ROWS[] = {
    { "42", NULL, "Numeral L", G_NONE, 0, &FIG_TYPE_NUMERAL_LARGE, ACT_LOG }, { "Title", NULL, "Title L", G_NONE, 0, &FIG_TYPE_TITLE_LARGE, ACT_LOG },
    { "Title", NULL, "Title M", G_NONE, 0, &FIG_TYPE_TITLE_MEDIUM, ACT_LOG }, { "Label", NULL, "Label M", G_NONE, 0, &FIG_TYPE_LABEL_MEDIUM, ACT_LOG },
    { "Body text", NULL, "Body S", G_NONE, 0, &FIG_TYPE_BODY_SMALL, ACT_LOG }, { "Caption", NULL, "Body XS", G_NONE, 0, &FIG_TYPE_BODY_EXTRA_SMALL, ACT_LOG },
};
static page_t TYPE = { "Type", TYPE_ROWS, 6, 88 };
LIST_SCREEN(CIRC_S, CIRC); LIST_SCREEN(SLIDERS_S, SLIDERS); LIST_SCREEN(LAYERS_S, LAYERS); LIST_SCREEN(BASICS_S, BASICS);
LIST_SCREEN(COLOUR_S, COLOUR); LIST_SCREEN(TYPE_S, TYPE);

// ===== the root: four discs =====
static const struct { const char *label; int glyph, arg; const fig_screen_t *to; } DISCS[] = {
    { "Circular", G_DOT, 0, &CIRC_S }, { "Sliders", G_ICON, FIG_ICON_VOLUME, &SLIDERS_S }, { "Layers", G_ICON, FIG_ICON_CHECK, &LAYERS_S },
    { "Basics", G_SWATCH, offsetof(fig_theme_t, primary), &BASICS_S } };
static int pressedDisc = -1;
static fig_spring_t pr;
static void disc_pos(int i, float *x, float *y) { *x = C + (i % 2 ? 80 : -80); *y = C + 6 + (i < 2 ? -80 : 80); }
static int disc_at(float x, float y) { for (int i = 0; i < 4; i++) { float dx, dy; disc_pos(i, &dx, &dy); if (hypotf(x - dx, y - dy) < 76) return i; } return -1; }
static void root_enter(void) { fig_spring_init(&pr, 0, FIG_SPRING_WEAR_FAST_EFFECTS, 0.005f); pressedDisc = -1; }
static void root_step(float dt) { fig_spring_step(&pr, dt); }
static void root_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    for (int i = 0; i < 4; i++) {
        float x, y; disc_pos(i, &x, &y);
        float k = pressedDisc == i ? 1 - 0.04f * pr.value : 1;
        fig_circle(f, x, y, 72 * k, th->surfaceContainer, a);
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1.5f, (x - C) * (1 - 1.5f), (y - 16 - C) * (1 - 1.5f) });   // the glyph 1.5× about its place
        glyph(&g, a, DISCS[i].glyph, DISCS[i].arg, x, y - 16);
        fig_circ_text(&FIG_TYPE_BODY_SMALL, DISCS[i].label, f, x, y + 34, 1, th->onSurface, a);
    }
}
static void root_press(float x, float y, bool d) { pressedDisc = d ? disc_at(x, y) : -1; fig_spring_to(&pr, d && pressedDisc >= 0 ? 1 : 0); }
static void root_tap(float x, float y)
{
    int i = disc_at(x, y);
    pressedDisc = -1; fig_spring_to(&pr, 0);
    if (i < 0) return;
    fig_sfx(FIG_SFX_CLICK);
    float dx, dy; disc_pos(i, &dx, &dy);
    fig_nav_push(DISCS[i].to, FIG_ENTER_PUSH);
}
static const fig_screen_t ROOT = { .name = "playground", .app = &PLAYGROUND_APP, .enter = root_enter, .step = root_step, .draw = root_draw,
                                   .press = root_press, .tap = root_tap };

// ===== the circular controls' pages =====
static const fig_mode_item_t MODES[] = { { FIG_ICON_SUNNY, "Morning", "Kitchen on, blinds open" }, { FIG_ICON_LAPTOP, "Work", "Desk lamp on, 4000 K" },
    { FIG_ICON_COFFEE, "Dinner", "Dining room at 40 %" }, { FIG_ICON_MUSIC_NOTE, "Music", "Living room speakers on" },
    { FIG_ICON_CLEAR_NIGHT, "Night", "All lights off but the hall" }, { FIG_ICON_LOCK, "Away", "Lights off, doors locked" } };
static const int PMIN[] = { 4, 7, 10, 12, 18, 20, 45, 0 };
static const char *const PNAME[] = { "Tea", "Egg", "Pasta", "Pizza", "Rice", "Nap", "Bread", "Custom" };
static void draw_preset(const fig_xf_t *f, float a, int i, float x, float y, float r, float lit, void *ctx)
{
    const fig_theme_t *th = fig_theme();
    static fig_text_style_t nc; static bool made;
    if (!made) { nc = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 84 * 0.9f / 96); made = true; }
    float k = r / 110, al = a * (0.6f + 0.4f * lit);
    fig_circle(f, x, y, r, mix(th->surfaceContainerLow, th->surfaceContainer, lit), a);
    fig_color_t ink = mix(th->onSurfaceVariant, th->onSurface, lit);
    if (PMIN[i]) { char s[8]; snprintf(s, sizeof s, "%d", PMIN[i]); fig_circ_text(&nc, s, f, x, y - 6 * k, k, ink, al); fig_circ_text(&FIG_TYPE_BODY_SMALL, "min", f, x, y + 44 * k, k, th->onSurfaceVariant, al); }
    else { fig_icon(f, FIG_ICON_ADD, x, y - 4 * k, FIG_ICON_SIZE_XL * k, ink, al); fig_circ_text(&FIG_TYPE_BODY_SMALL, "Set", f, x, y + 46 * k, k, th->onSurfaceVariant, al); }
}
static const char *preset_name(int i, void *ctx) { return PNAME[i]; }
static void picked(int i, float x, float y, float r, void *ctx) { ESP_LOGI(TAG, "Picked %s", PNAME[i]); }
static void dot_text(float deg, bool held, char *v, int nv, char *s, int ns, void *ctx) { snprintf(v, nv, "%d", (int)roundf(deg / 6)); snprintf(s, ns, "Minutes"); }
static void ring_pct(float v, char *o, int n) { snprintf(o, n, "%d%%", (int)roundf(v * 100)); }
static void ring_k(float v, char *o, int n) { snprintf(o, n, "%d K", (int)roundf((2700 + (6500 - 2700) * v) / 100) * 100); }

static struct {
    float dot, thermo, thermoWas, ringB, ringW, slice[6], px, py;
    int car, wh, wm, mode, ringCur;
    fig_dot_dial_t D; fig_carousel_t K; fig_wheels_t W; fig_mode_dial_t M; fig_thermo_t T; fig_ring_t R; fig_slices_t S; fig_pad_t P;
} cs = { .dot = 150, .thermo = 21, .thermoWas = 19.5f, .ringB = 0.62f, .ringW = 0.35f, .slice = { 0.8f, 0.65f, 0.2f, 0.35f, 0.3f, 0.5f },
         .px = -0.42f, .py = 0.5f, .car = 2, .wh = 9, .wm = 50, .mode = 2 };
static const fig_ring_param_t RING_P[] = { { "Brightness", &cs.ringB, ring_pct }, { "Warmth", &cs.ringW, ring_k } };
static const fig_slice_t SLICES[] = { { "Sleep", &cs.slice[0] }, { "Work", &cs.slice[1] }, { "Move", &cs.slice[2] }, { "Read", &cs.slice[3] },
                                      { "Friends", &cs.slice[4] }, { "Rest", &cs.slice[5] } };
static int ck(void) { return (int)(intptr_t)fig_nav_current()->ctx; }
static void c_enter(void)
{
    switch (ck()) {
    case 0: cs.D = (fig_dot_dial_t){ .value = &cs.dot, .a0 = 0, .a1 = 330, .steps = 6, .text = dot_text }; fig_dot_dial_init(&cs.D); break;
    case 1: cs.K = (fig_carousel_t){ .n = 8, .value = &cs.car, .draw_item = draw_preset, .name = preset_name, .picked = picked }; fig_carousel_init(&cs.K); break;
    case 2: cs.W = (fig_wheels_t){ .w = { { .n = 24, .cyclic = true, .value = &cs.wh }, { .n = 60, .cyclic = true, .value = &cs.wm } } }; fig_wheels_init(&cs.W); break;
    case 3: cs.M = (fig_mode_dial_t){ .items = MODES, .n = 6, .value = &cs.mode }; fig_mode_dial_init(&cs.M); break;
    case 4: cs.T = (fig_thermo_t){ .value = &cs.thermo, .previous = &cs.thermoWas }; fig_thermo_init(&cs.T); break;
    case 5: cs.R = (fig_ring_t){ .params = RING_P, .n = 2, .cur = &cs.ringCur }; fig_ring_init(&cs.R); break;
    case 6: cs.S = (fig_slices_t){ .items = SLICES, .n = 6 }; fig_slices_init(&cs.S); break;
    case 7: cs.P = (fig_pad_t){ .x = &cs.px, .y = &cs.py, .r = 178, .labels = { "Bright", "Warm", "Dim", "Cool" }, .magnet = true }; fig_pad_init(&cs.P); break;
    }
}
static void c_step(float dt)
{
    switch (ck()) {
    case 0: fig_dot_dial_step(&cs.D, dt); break; case 1: fig_carousel_step(&cs.K, dt); break; case 2: fig_wheels_step(&cs.W, dt); break;
    case 3: fig_mode_dial_step(&cs.M, dt); break; case 4: fig_thermo_step(&cs.T, dt); break; case 5: fig_ring_step(&cs.R, dt); break;
    case 6: fig_slices_step(&cs.S, dt); break; case 7: fig_pad_step(&cs.P, dt); break;
    }
}
static void c_draw(const fig_xf_t *f, float a) { }
static void c_moving(const fig_xf_t *f, float a)
{
    switch (ck()) {
    case 0: fig_dot_dial_draw(f, a, &cs.D); break; case 1: fig_carousel_draw(f, a, &cs.K); break; case 2: fig_wheels_draw(f, a, &cs.W); break;
    case 3: fig_mode_dial_draw(f, a, &cs.M); break; case 4: fig_thermo_draw(f, a, &cs.T); break; case 5: fig_ring_draw(f, a, &cs.R); break;
    case 6: fig_slices_draw(f, a, &cs.S); break; case 7: fig_pad_draw(f, a, &cs.P); break;
    }
}
static bool c_box(int b[4])
{
    switch (ck()) {
    case 0: return fig_dot_dial_moving_box(&cs.D, b); case 1: return fig_carousel_moving_box(&cs.K, b); case 2: return fig_wheels_moving_box(&cs.W, b);
    case 3: return fig_mode_dial_moving_box(&cs.M, b); case 4: return fig_thermo_moving_box(&cs.T, b); case 5: return fig_ring_moving_box(&cs.R, b);
    case 6: return fig_slices_moving_box(&cs.S, b); case 7: return fig_pad_moving_box(&cs.P, b);
    }
    return false;
}
static void c_press(float x, float y, bool d)
{
    switch (ck()) {
    case 0: fig_dot_dial_press(&cs.D, x, y, d); break; case 1: fig_carousel_press(&cs.K, x, y, d); break; case 2: fig_wheels_press(&cs.W, x, y, d); break;
    case 3: fig_mode_dial_press(&cs.M, x, y, d); break; case 4: fig_thermo_press(&cs.T, x, y, d); break; case 5: fig_ring_press(&cs.R, x, y, d); break;
    case 6: fig_slices_press(&cs.S, x, y, d); break; case 7: fig_pad_press(&cs.P, x, y, d); break;
    }
}
static void c_tap(float x, float y)
{
    switch (ck()) {
    case 0: fig_dot_dial_tap(&cs.D, x, y); break; case 1: fig_carousel_tap(&cs.K, x, y); break; case 2: fig_wheels_tap(&cs.W, x, y); break;
    case 3: fig_mode_dial_tap(&cs.M, x, y); break; case 4: fig_thermo_tap(&cs.T, x, y); break; case 5: fig_ring_tap(&cs.R, x, y); break;
    case 6: fig_slices_tap(&cs.S, x, y); break; case 7: fig_pad_tap(&cs.P, x, y); break;
    }
}
static bool c_drag(int p, int ax, float dx, float dy, float v)
{
    switch (ck()) {
    case 0: return fig_dot_dial_drag(&cs.D, p, ax, dx, dy, v); case 1: return fig_carousel_drag(&cs.K, p, ax, dx, dy, v);
    case 2: return fig_wheels_drag(&cs.W, p, ax, dx, dy, v); case 3: return fig_mode_dial_drag(&cs.M, p, ax, dx, dy, v);
    case 4: return fig_thermo_drag(&cs.T, p, ax, dx, dy, v); case 5: return fig_ring_drag(&cs.R, p, ax, dx, dy, v);
    case 6: return fig_slices_drag(&cs.S, p, ax, dx, dy, v); case 7: return fig_pad_drag(&cs.P, p, ax, dx, dy, v);
    }
    return false;
}
static bool c_claim(float x, float y)
{
    // (the nav calls .swipe_claim with this screen current)
    switch (ck()) {
    case 0: return fig_dot_dial_claim(&cs.D, x, y); case 1: return fig_carousel_claim(&cs.K, x, y); case 3: return fig_mode_dial_claim(&cs.M, x, y);
    case 4: return fig_thermo_claim(&cs.T, x, y); case 5: return fig_ring_claim(&cs.R, x, y); case 6: return fig_slices_claim(&cs.S, x, y);
    case 7: return fig_pad_claim(&cs.P, x, y);
    }
    return false;
}
#define CONTROL(K, NAME, FIELD) { .name = "playground: " NAME, .app = &PLAYGROUND_APP, .enter = c_enter, .step = c_step, .draw = c_draw, \
    .draw_moving = c_moving, .moving_box = c_box, .press = c_press, .tap = c_tap, .drag = c_drag, .swipe_claim = c_claim, .ctx = (void *)K, .field = FIELD }
static const fig_screen_t CONTROLS[8] = { CONTROL(0, "dot dial", 0), CONTROL(1, "carousel", 0), CONTROL(2, "twin wheels", 0),
    CONTROL(3, "mode dial", 0), CONTROL(4, "thermostat", 0), CONTROL(5, "completing ring", 0), CONTROL(6, "slice chart", 0),
    CONTROL(7, "cross pad", 0) };
static const fig_screen_t *control_page(int k) { return &CONTROLS[k]; }

// ===== the sliders' pages (fig_pill.h) =====
static float sv[8] = { 0.62f, 0.42f, 0.76f, 5 / 7.0f, 0.34f, 0.68f, 0.24f, 0.36f };
static fig_pill_t PL[4];
static fig_rim_slider_t RIM;
static const float EIGHT[8] = { 0, 1 / 7.f, 2 / 7.f, 3 / 7.f, 4 / 7.f, 5 / 7.f, 6 / 7.f, 1 };
static void pct(float v, char *o, int n) { snprintf(o, n, "%d", (int)(v * 100 + 0.5f)); }
static void off_pct(float v, char *o, int n) { if (v <= 0.002f) snprintf(o, n, "Off"); else pct(v, o, n); }
static void row_fmt(float v, char *o, int n) { snprintf(o, n, "%d", (int)(v * 7 + 1.5f)); }
static int npl;
static void card(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 171, 72, 124, 124, FIG_RADIUS_S, th->surfaceContainerHigh, a);
    fig_icon(f, FIG_ICON_MUSIC_NOTE, C, 134, FIG_ICON_SIZE_XL, th->primary, a);
    fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Card", f, C, 232, th->onSurface, a);
}
static const fig_split_t SPLIT = { .edge = 276, .from = FIG_SPLIT_TOP, .draw_card = card };
static int sk(void) { return (int)(intptr_t)fig_nav_current()->ctx; }
static void s_enter(void)
{
    npl = 0;
    switch (sk()) {
    case 0: PL[0] = (fig_pill_t){ .size = FIG_PILL_DISC, .value = &sv[0], .icon = FIG_ICON_VOLUME, .icon_off = FIG_ICON_VOLUME_OFF, .format = off_pct }; npl = 1; break;
    case 1: PL[0] = (fig_pill_t){ .size = FIG_PILL_HALF_L, .tone = FIG_PILL_TONE_QUIET, .value = &sv[1], .icon = FIG_ICON_VOLUME, .icon_off = FIG_ICON_VOLUME_OFF, .format = off_pct };
            PL[1] = (fig_pill_t){ .size = FIG_PILL_HALF_R, .tone = FIG_PILL_TONE_NEUTRAL, .value = &sv[2], .icon = FIG_ICON_LIGHT_MODE, .format = pct }; npl = 2; break;
    case 2: PL[0] = (fig_pill_t){ .axis = FIG_PILL_H, .size = FIG_PILL_M, .x = 26, .y = 180, .value = &sv[3], .stops = EIGHT, .n = 8, .no_fold = true,
                                  .icon = FIG_ICON_LIGHT_MODE, .format = row_fmt, .nub = 112 }; npl = 1; break;
    case 3: PL[0] = (fig_pill_t){ .size = FIG_PILL_S, .x = 64, .y = 82, .value = &sv[4], .icon = FIG_ICON_VOLUME, .format = pct };
            PL[1] = (fig_pill_t){ .size = FIG_PILL_M, .x = 144, .y = 56, .value = &sv[5], .icon = FIG_ICON_LIGHT_MODE, .format = pct };
            PL[2] = (fig_pill_t){ .size = FIG_PILL_L, .x = 261, .y = 50, .value = &sv[6], .icon = FIG_ICON_VOLUME, .format = pct }; npl = 3; break;
    case 4: case 5: RIM = (fig_rim_slider_t){ .r = 216, .width = 10, .a0 = 238, .a1 = 122, .dot = 11, .gap = 6, .value = &sv[7] }; fig_rim_slider_init(&RIM); break;
    }
    for (int i = 0; i < npl; i++) fig_pill_init(&PL[i]);
}
static void s_step(float dt) { for (int i = 0; i < npl; i++) fig_pill_step(&PL[i], dt); if (sk() >= 4) fig_rim_slider_step(&RIM, dt); }
static void s_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (sk() == 2) fig_text_mid(&FIG_TYPE_TITLE_LARGE, "Brightness", f, C, 110, th->onSurface, a);
    if (sk() == 4) fig_text_mid(&FIG_TYPE_TITLE_LARGE, "Seek", f, C, C, th->onSurface, a);
    if (sk() == 5) {
        fig_split(f, a, &SPLIT);
        static const int IC[3] = { FIG_ICON_SKIP_PREVIOUS, FIG_ICON_PAUSE, FIG_ICON_SKIP_NEXT };
        for (int i = 0; i < 3; i++) { float x = C + (i - 1) * 96; fig_rrect(f, x - 44, 290, 88, 72, 28, th->surfaceContainerHigh, a); fig_icon(f, IC[i], x, 326, 40, th->onSurface, a); }
    }
}
static void s_moving(const fig_xf_t *f, float a) { for (int i = 0; i < npl; i++) fig_pill_draw(f, a, &PL[i]); if (sk() >= 4) fig_rim_slider_draw(f, a, &RIM); }
static bool s_box(int b[4])
{
    bool on = false; int q[4];
    for (int i = 0; i < npl + (sk() >= 4); i++) {
        bool m = i < npl ? fig_pill_moving_box(&PL[i], q) : fig_rim_slider_moving_box(&RIM, q);
        if (!m) continue;
        if (!on) memcpy(b, q, sizeof q);
        else { if (q[0] < b[0]) b[0] = q[0]; if (q[1] < b[1]) b[1] = q[1]; if (q[2] > b[2]) b[2] = q[2]; if (q[3] > b[3]) b[3] = q[3]; }
        on = true;
    }
    return on;
}
static void s_press(float x, float y, bool d) { for (int i = 0; i < npl; i++) fig_pill_press(&PL[i], x, y, d); if (sk() >= 4) fig_rim_slider_press(&RIM, x, y, d); }
static void s_tap(float x, float y) { for (int i = 0; i < npl; i++) if (fig_pill_tap(&PL[i], x, y)) return; if (sk() >= 4) fig_rim_slider_tap(&RIM, x, y); }
static bool s_drag(int p, int ax, float dx, float dy, float v)
{
    bool t = false;
    for (int i = 0; i < npl; i++) t |= fig_pill_drag(&PL[i], p, ax, dx, dy, v);
    if (sk() >= 4) t |= fig_rim_slider_drag(&RIM, p, ax, dx, dy, v);
    return t;
}
static bool s_claim(float x, float y) { if (sk() == 2) return fig_pill_swipe_claim(&PL[0], x, y); if (sk() >= 4) return fig_rim_slider_hit(&RIM, x, y); return false; }
#define SLIDER(K, NAME) { .name = "playground: " NAME, .app = &PLAYGROUND_APP, .enter = s_enter, .step = s_step, .draw = s_draw, .draw_moving = s_moving, \
    .moving_box = s_box, .press = s_press, .tap = s_tap, .drag = s_drag, .swipe_claim = s_claim, .ctx = (void *)K }
static const fig_screen_t SLIDER_S[6] = { SLIDER(0, "disc"), SLIDER(1, "halves"), SLIDER(2, "row"), SLIDER(3, "inline"), SLIDER(4, "rim"), SLIDER(5, "split") };

// ===== the layers' pages =====
static int lchoice = 1, lspeed = 1; static bool lswitch = true;
static const char *const LCHOICES[] = { "Small", "Medium", "Large" };
static const char *const LSPEEDS[] = { "Slow", "Normal", "Fast" };
static int lsp_count(void) { return 3; }
static void lsp_item(int i, fig_menu_item_t *o) { o->label = LSPEEDS[i]; o->checked = i == lspeed; }
static void lsp_pick(int i) { lspeed = i; }
static const fig_menu_t LSPEED = { .app = &PLAYGROUND_APP, .title = "Speed", .count = lsp_count, .item = lsp_item, .pick = lsp_pick };
// Settings: a switch, a submenu, an action, a fact
static int lset_count(void) { return 4; }
static void lset_item(int i, fig_menu_item_t *o)
{
    if (i == 0) { o->label = "A switch"; o->kind = FIG_MENU_SWITCH; o->on = lswitch; }
    else if (i == 1) { o->label = "Speed"; o->sub = LSPEEDS[lspeed]; o->kind = FIG_MENU_SUBMENU; o->submenu = &LSPEED; }
    else if (i == 2) { o->label = "An action"; o->kind = FIG_MENU_ACTION; }
    else { o->label = "A fact: rows are one target each"; o->kind = FIG_MENU_INFO; o->apart = true; }
}
static void lset_pick(int i) { if (i == 0) lswitch = !lswitch; else if (i == 2) ESP_LOGI(TAG, "An action"); }
static const fig_menu_t LSET = { .app = &PLAYGROUND_APP, .title = "Settings", .count = lset_count, .item = lset_item, .pick = lset_pick };
static int lch_count(void) { return 3; }
static void lch_item(int i, fig_menu_item_t *o) { o->label = LCHOICES[i]; o->checked = i == lchoice; }
static void lch_pick(int i) { lchoice = i; }
static const fig_menu_t LCH = { .app = &PLAYGROUND_APP, .title = "Size", .count = lch_count, .item = lch_item, .pick = lch_pick, .settings_menu = &LSET };
static fig_top_bar_t lbar;
static const fig_top_bar_t *lbar_now(void) { lbar = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .label = LCHOICES[lchoice], .menu = &LCH } } }; return &lbar; }
static int lk(void) { return (int)(intptr_t)fig_nav_current()->ctx; }
static void l_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    const char *s = lk() == 0 ? "The screen's bottom action" : lk() == 2 ? "Its blind holds the choices, then Settings" : "";
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, s, 300, 3, FIG_TEXT_CENTER), f, C - 150, 190, th->onSurfaceVariant, a);
}
static const char *l_edge(int *icon, bool *tonal) { if (lk() != 0) return NULL; *icon = FIG_ICON_CHECK; return "Done"; }
static void l_edge_tap(void) { fig_confirm_show(true, "Done", &PLAYGROUND_APP); }
static const fig_screen_t EDGE_S = { .name = "playground: edge", .app = &PLAYGROUND_APP, .draw = l_draw, .edge_action = l_edge, .edge_tap = l_edge_tap, .ctx = (void *)0 };
static const fig_screen_t BAR_S = { .name = "playground: top bar", .app = &PLAYGROUND_APP, .draw = l_draw, .top_bar = lbar_now, .ctx = (void *)2 };
// list rows: radio, switch, action (each row one target)
static fig_list_t *LR; static int lradio; static bool lsw = true, lck = true;
#define NLR 7
static fig_button_t lrb[NLR - 1];
static void lr_build(void)
{
    for (int i = 0; i < 3; i++) lrb[i] = (fig_button_t){ .icon = -1, .label = LCHOICES[i], .kind = i == lradio ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
                                                         .trailing = i == lradio ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF };
    lrb[3] = (fig_button_t){ .icon = FIG_ICON_WIFI, .label = "A switch", .kind = FIG_BTN_CONTAINER, .trailing = lsw ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    lrb[4] = (fig_button_t){ .icon = FIG_ICON_CHECK, .label = "A check", .kind = FIG_BTN_CONTAINER, .trailing = lck ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE };
    lrb[5] = (fig_button_t){ .icon = FIG_ICON_REFRESH, .label = "An action", .sub = "Logs a line", .kind = FIG_BTN_FILLED };
}
static void lr_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "List rows", w / 2, 32); return; }
    fig_button_draw(f, a, &lrb[i - 1], 0, 0, w, h, r, 1, pressed);
}
static void lr_enter(void)
{
    if (!LR) LR = fig_list_alloc();
    if (!LR) return;
    lr_build();
    LR->n = NLR; LR->draw = lr_item; LR->h[0] = 92; LR->w[0] = 320; LR->r0[0] = 0;
    for (int i = 1; i < NLR; i++) { LR->h[i] = (int16_t)fig_button_height(&lrb[i - 1], 414); LR->w[i] = 414; LR->r0[i] = 52; }
    fig_list_reset(LR, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void lr_step(float dt) { if (LR) fig_list_step(LR, dt); }
static void lr_draw(const fig_xf_t *f, float a) { if (LR) fig_list_draw(LR, f, a); }
static void lr_press(float x, float y, bool d) { if (LR) { fig_list_press(LR, x, y, d); if (LR->pressed == 0) LR->pressed = -1; } }
static void lr_tap(float x, float y)
{
    int i = LR ? fig_list_hit(LR, x, y) : -1;
    if (i < 1) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i <= 3) lradio = i - 1; else if (i == 4) lsw = !lsw; else if (i == 5) lck = !lck; else ESP_LOGI(TAG, "An action");
    lr_build();
}
static bool lr_drag(int p, int ax, float dx, float dy, float v) { return LR && fig_list_drag(LR, p, ax, dy); }
static const fig_screen_t LR_S = { .name = "playground: list rows", .app = &PLAYGROUND_APP, .enter = lr_enter, .step = lr_step, .draw = lr_draw,
                                   .press = lr_press, .tap = lr_tap, .drag = lr_drag };
static void alert_close(void *ctx) { fig_alert_close(); }
static void alert_yes(void *ctx) { fig_confirm_show(true, "Done", &PLAYGROUND_APP); }

// ===== Basics: motion — Wear's three expressive spatial springs side by side =====
static fig_spring_t mo[3];
static void mo_enter(void)
{
    fig_spring_init(&mo[0], 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.001f);
    fig_spring_init(&mo[1], 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);
    fig_spring_init(&mo[2], 0, FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL, 0.001f);
}
static void mo_step(float dt) { for (int i = 0; i < 3; i++) fig_spring_step(&mo[i], dt); }
static void mo_still(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_circ_text(&FIG_TYPE_TITLE_MEDIUM, "Motion", f, C, 96, 1, th->onSurface, a);
    static const char *const N[3] = { "Fast", "Default", "Slow" };
    for (int i = 0; i < 3; i++) { float y = 170 + i * 72; fig_rrect(f, 110, y - 2, 246, 4, FIG_RADIUS_FULL(4), th->surfaceContainerHigh, a); fig_circ_text(&FIG_TYPE_BODY_EXTRA_SMALL, N[i], f, C, y + 34, 1, th->onSurfaceVariant, a); }
    fig_circ_text(&FIG_TYPE_BODY_SMALL, "Tap to run", f, C, 400, 1, th->onSurfaceVariant, a);
}
static void mo_moving(const fig_xf_t *f, float a) { const fig_theme_t *th = fig_theme(); for (int i = 0; i < 3; i++) fig_circle(f, 122 + (344 - 122) * mo[i].value, 170 + i * 72, 18, th->primary, a); }
static bool mo_box(int b[4]) { for (int i = 0; i < 3; i++) if (fig_spring_moving(&mo[i])) { b[0] = 96; b[1] = 140; b[2] = 370; b[3] = 330; return true; } return false; }
static void mo_tap(float x, float y) { float t = mo[0].target > 0.5f ? 0 : 1; for (int i = 0; i < 3; i++) fig_spring_to(&mo[i], t); fig_sfx(FIG_SFX_CLICK); }
static const fig_screen_t MOTION_S = { .name = "playground: motion", .app = &PLAYGROUND_APP, .enter = mo_enter, .step = mo_step, .draw = mo_still,
                                       .draw_moving = mo_moving, .moving_box = mo_box, .tap = mo_tap };

// ===== Layers: the EdgeButton stacked (the launcher's "List view": its label over its icon, Medium) =====
static bool stPressed;
static void st_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, "The launcher's List view and Grid view", 300, 3, FIG_TEXT_CENTER), f, C - 150, 170, th->onSurfaceVariant, a);
    fig_edge_button_stacked(f, a, FIG_EDGE_M, FIG_ICON_LIST, "List view", false, stPressed);
}
static void st_press(float x, float y, bool d) { stPressed = d && fig_edge_button_hit(FIG_EDGE_M, x, y); }
static void st_tap(float x, float y) { stPressed = false; if (fig_edge_button_hit(FIG_EDGE_M, x, y)) { fig_sfx(FIG_SFX_CLICK); fig_confirm_show(true, "List view", &PLAYGROUND_APP); } }
static const fig_screen_t STACKED_S = { .name = "playground: edge stacked", .app = &PLAYGROUND_APP, .draw = st_draw, .press = st_press, .tap = st_tap };

// ===== Layers: list sections (ListSubHeader, rows with secondary labels, an avatar, the footer EdgeButton) =====
static fig_list_t *SL;
#define NSEC 8
static bool secOn[NSEC];
static fig_button_t sec_button(int i)
{
    switch (i) {
    case 2: return (fig_button_t){ .icon = FIG_ICON_SUNNY, .label = "Morning", .sub = "07:00, every day", .kind = FIG_BTN_CONTAINER };
    case 3: return (fig_button_t){ .icon = FIG_ICON_COFFEE, .label = "Coffee", .sub = "Needs you", .sub_role = 1, .kind = FIG_BTN_CONTAINER };
    case 5: return (fig_button_t){ .icon = FIG_ICON_LAPTOP, .label = "Studio Mac", .sub = "Not connected", .sub_role = 2, .kind = FIG_BTN_CONTAINER };
    case 6: return (fig_button_t){ .icon = FIG_ICON_MUSIC_NOTE, .label = "Music", .kind = FIG_BTN_CONTAINER, .trailing = secOn[6] ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE };
    default: return (fig_button_t){ .icon = FIG_ICON_TIMER, .label = "Tonal", .kind = FIG_BTN_TONAL };
    }
}
static void sec_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "Sections", w / 2, 32); return; }
    if (i == 1) { fig_list_subheader(f, a, "Today", 28, 20); return; }
    if (i == 4) { fig_list_subheader(f, a, "Earlier", 28, 20); return; }
    fig_button_t b = sec_button(i);
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void sec_enter(void)
{
    if (!SL) SL = fig_list_alloc();
    if (!SL) return;
    SL->n = NSEC; SL->draw = sec_item; SL->h[0] = 92; SL->w[0] = 320; SL->r0[0] = 0;
    for (int i = 1; i < NSEC; i++) {
        if (i == 1 || i == 4) { SL->h[i] = 64; SL->w[i] = 414; SL->r0[i] = 0; continue; }
        fig_button_t b = sec_button(i);
        SL->h[i] = (int16_t)fig_button_height(&b, 414); SL->w[i] = 414; SL->r0[i] = 52;
    }
    fig_list_footer(SL, FIG_ICON_ADD, "Add", false);
    fig_list_reset(SL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void sec_step(float dt) { if (SL) fig_list_step(SL, dt); }
static void sec_draw(const fig_xf_t *f, float a) { if (SL) fig_list_draw(SL, f, a); }
static void sec_press(float x, float y, bool d) { if (SL) { fig_list_press(SL, x, y, d); if (SL->pressed == 0 || SL->pressed == 1 || SL->pressed == 4) SL->pressed = -1; } }
static void sec_tap(float x, float y)
{
    int i = SL ? fig_list_hit(SL, x, y) : -1;
    if (i == FIG_LIST_FOOTER) { fig_sfx(FIG_SFX_CLICK); fig_confirm_show(true, "Added", &PLAYGROUND_APP); return; }
    if (i < 2 || i == 4) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i == 6) secOn[6] = !secOn[6];
    ESP_LOGI(TAG, "Row %d", i);
}
static bool sec_drag(int p, int ax, float dx, float dy, float v) { return SL && fig_list_drag(SL, p, ax, dy); }
static const fig_screen_t SEC_S = { .name = "playground: sections", .app = &PLAYGROUND_APP, .enter = sec_enter, .step = sec_step, .draw = sec_draw,
                                    .press = sec_press, .tap = sec_tap, .drag = sec_drag };

// ===== Layers: a tool blind (Notes' Quick note is one): one live tool in place of rows =====
static int taps;
static bool toolDown;
static void tool_opened(void) { ESP_LOGI(TAG, "Tool blind open"); }
static void tool_closed(void) { ESP_LOGI(TAG, "Tool blind closed: %d", taps); }
static void tool_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    char s[12]; snprintf(s, sizeof s, "%d", taps);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, s, f, C, 150, th->onSurface, a);
    fig_circle(f, C, 238, 40, th->primary, a);
    if (toolDown) fig_circle(f, C, 238, 40, th->onPrimary, a * FIG_STATE_PRESSED);
    fig_icon(f, FIG_ICON_ADD, C, 238, FIG_ICON_SIZE_M, th->onPrimary, a);
}
static bool tool_btn(float x, float y) { return hypotf(x - C, y - 238) < 48; }
static void tool_press(float x, float y, bool d) { toolDown = d && tool_btn(x, y); }
static void tool_tap(float x, float y) { toolDown = false; if (tool_btn(x, y)) { taps++; fig_sfx(FIG_SFX_CLICK); } }
static const fig_blind_tool_t TOOL = { .height = 330, .opened = tool_opened, .closed = tool_closed, .draw = tool_draw, .press = tool_press, .tap = tool_tap };
static const fig_menu_t TOOL_M = { .app = &PLAYGROUND_APP, .title = "Count", .tool = &TOOL };
static fig_top_bar_t tbar;
static const fig_top_bar_t *tbar_now(void) { tbar = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_ADD, .label = "Count", .menu = &TOOL_M } } }; return &tbar; }
static void tool_page(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    char s[40]; snprintf(s, sizeof s, "Counted %d", taps);
    fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, s, f, C, C, th->onSurface, a);
}
static const fig_screen_t TOOL_S = { .name = "playground: tool blind", .app = &PLAYGROUND_APP, .draw = tool_page, .top_bar = tbar_now };

// ===== Layers: the slide-up sheet (fig_sheet.h): its handle on the host, a list that rises over it =====
extern const fig_screen_t SHEET_S;
static void sh_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, "A swipe up, or a tap on the handle, brings the sheet", 300, 3, FIG_TEXT_CENTER), f, C - 150, 180, th->onSurfaceVariant, a);
    fig_sheet_handle(f, a);
}
static void sh_tap(float x, float y) { if (fig_sheet_handle_hit(x, y)) fig_sheet_open(&SHEET_S); }
static bool sh_drag(int p, int ax, float dx, float dy, float v) { return fig_sheet_host_drag(&SHEET_S, p, ax, dx, dy); }
static const fig_screen_t SHEET_HOST_S = { .name = "playground: sheet host", .app = &PLAYGROUND_APP, .draw = sh_draw, .tap = sh_tap, .drag = sh_drag };
static fig_list_t *SHL;
static const char *const SHROWS[] = { "First", "Second", "Third", "Fourth", "Fifth" };
static void shl_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "A sheet", w / 2, 32); return; }
    fig_button_t b = { .icon = FIG_ICON_CHECK, .label = SHROWS[i - 1], .kind = FIG_BTN_CONTAINER };
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void shl_enter(void)
{
    if (!SHL) SHL = fig_list_alloc();
    if (!SHL) return;
    SHL->n = 6; SHL->draw = shl_item; SHL->h[0] = 92; SHL->w[0] = 320; SHL->r0[0] = 0;
    for (int i = 1; i < 6; i++) { fig_button_t b = { .icon = FIG_ICON_CHECK, .label = SHROWS[i - 1] }; SHL->h[i] = (int16_t)fig_button_height(&b, 414); SHL->w[i] = 414; SHL->r0[i] = 52; }
    SHL->clip_top = FIG_SHEET_CLIP;
    fig_list_reset(SHL, FIG_SHEET_CLIP - 40, FIG_LIST_PAD_BOTTOM, false);
}
static void shl_step(float dt) { if (SHL) fig_list_step(SHL, dt); }
static void shl_draw(const fig_xf_t *f, float a) { if (SHL) fig_list_draw(SHL, f, a); fig_sheet_top_handle(f, a); }
static void shl_press(float x, float y, bool d) { fig_sheet_press(x, y, d); if (SHL) { fig_list_press(SHL, x, y, d); if (SHL->pressed == 0) SHL->pressed = -1; } }
static void shl_tap(float x, float y)
{
    if (fig_sheet_tap(&SHEET_S, x, y)) return;
    int i = SHL ? fig_list_hit(SHL, x, y) : -1;
    if (i < 1) return;
    fig_sfx(FIG_SFX_CLICK);
    ESP_LOGI(TAG, "Sheet: %s", SHROWS[i - 1]);
    fig_nav_back();
}
static bool shl_drag(int p, int ax, float dx, float dy, float v) { return SHL && fig_sheet_drag(&SHEET_S, SHL, p, ax, dy); }
const fig_screen_t SHEET_S = { .name = "playground: sheet", .app = &PLAYGROUND_APP, .enter = shl_enter, .step = shl_step, .draw = shl_draw,
                               .press = shl_press, .tap = shl_tap, .drag = shl_drag };

// ===== Layers: an AlertDialog with its own buttons (the power menu's form): its content block, Cancel as the EdgeButton =====
#define OB 3
#define OB_X 63
#define OB_W 340
#define OB_H 76
static float ob_y(int i) { return 64 + i * (OB_H + 8); }
static int ob_at(float x, float y) { for (int i = 0; i < OB; i++) if (x >= OB_X && x < OB_X + OB_W && y >= ob_y(i) && y < ob_y(i) + OB_H) return i; return -1; }
static const char *const OBL[OB] = { "Small", "Medium", "Large" };
static void own_content(const fig_xf_t *f, float a, float top, float scroll, void *ctx)
{
    float px, py;
    int down = fig_alert_pressed(&px, &py) ? ob_at(px, py) : -1;
    for (int i = 0; i < OB; i++) {
        fig_button_t b = { .icon = -1, .label = OBL[i], .kind = i == lchoice ? FIG_BTN_FILLED : FIG_BTN_TONAL };
        fig_button_draw(f, a, &b, OB_X, ob_y(i), OB_W, OB_H, OB_H / 2, 1, down == i);
    }
}
static void own_tap(float x, float y, void *ctx)
{
    int i = ob_at(x, y);
    if (i < 0) return;
    fig_sfx(FIG_SFX_CLICK);
    lchoice = i;
    fig_confirm_show(true, OBL[i], &PLAYGROUND_APP);
}
static void own_alert_open(void)
{
    fig_alert_open(&(fig_alert_t){ .app = &PLAYGROUND_APP, .icon = -1, .content_h = OB * OB_H + (OB - 1) * 8, .draw_content = own_content,
                                   .dismiss_only = true, .on_content_tap = own_tap });
}

// ===== Layers: the talk bar: a finger held below it talks; slide toward × to drop, toward ✓ to send =====
static fig_talkbar_t TB;
static void tb_step(float dt) { fig_talkbar_step(&TB, dt); }
static void tb_still(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!TB.talking) fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Hold to talk", f, C, 300, th->onSurfaceVariant, a);
}
static void tb_moving(const fig_xf_t *f, float a)
{
    double t = fig_now();
    float voice = TB.talking ? 0.45f + 0.35f * sinf((float)(t - 2 * (int)(t / 2)) * 3.1416f * 3) : 0;
    fig_talkbar_draw(&TB, f, a, fig_theme(), voice, t);
}
static bool tb_box(int b[4])
{
    if (!fig_talkbar_visible(&TB)) return false;
    b[0] = 60; b[1] = 60; b[2] = 406; b[3] = 190;
    return true;
}
// the finger down starts it; it ends when the finger lifts: the tap (no move), or the drag's end (the press itself ends
// at the slop, when the finger starts to slide)
static void tb_finish(void)
{
    if (!TB.talking) return;
    bool drop = fig_talkbar_cancel_armed(&TB);
    fig_talkbar_end(&TB);
    fig_sfx(drop ? FIG_SFX_FAILURE : FIG_SFX_SUCCESS);
    ESP_LOGI(TAG, "Talk bar: %s", drop ? "dropped" : "sent");
}
static void tb_press(float x, float y, bool d) { if (d && y > 200 && !TB.talking) { fig_talkbar_begin(&TB); fig_sfx(FIG_SFX_START); } }
static void tb_tap(float x, float y) { tb_finish(); }
static bool tb_drag(int p, int ax, float dx, float dy, float v)
{
    if (!TB.talking) return false;
    fig_talkbar_slide(&TB, dx);
    if (p == FIG_DRAG_END) tb_finish();
    return true;
}
static bool tb_claim(float x, float y) { return TB.talking; }
static const fig_screen_t TALK_S = { .name = "playground: talk bar", .app = &PLAYGROUND_APP, .step = tb_step, .draw = tb_still, .draw_moving = tb_moving,
                                     .moving_box = tb_box, .press = tb_press, .tap = tb_tap, .drag = tb_drag, .swipe_claim = tb_claim };

// ===== Layers: Link's status (fig_link_status.h), this app's own, as a whole screen with its fix as the EdgeButton =====
static fig_link_status_t lst;
static void ls_draw(const fig_xf_t *f, float a) { fig_link_status(&PLAYGROUND_APP, 0, &lst); fig_link_status_draw(f, a, &lst, 120); }
static const char *ls_edge(int *icon, bool *tonal) { fig_link_status(&PLAYGROUND_APP, 0, &lst); *icon = -1; return lst.action; }
static void ls_edge_tap(void) { fig_link_status_act(&PLAYGROUND_APP, &lst, NULL, NULL); }
static void ls_moving(const fig_xf_t *f, float a) { fig_link_status_moving(f, a, &lst, 120); }   // (connecting: the loading indicator)
static bool ls_box(int b[4]) { return fig_link_status_box(&lst, 120, b); }
static const fig_screen_t LINK_S = { .name = "playground: link status", .app = &PLAYGROUND_APP, .draw = ls_draw, .draw_moving = ls_moving,
                                     .moving_box = ls_box, .edge_action = ls_edge, .edge_tap = ls_edge_tap };

// ===== Basics: curved text (fig_curved_text.h), along the top and the bottom =====
static void ct_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_curved_style_t t = fig_curved_top(&FIG_TYPE_ARC_MEDIUM), b = fig_curved_bottom(&FIG_TYPE_ARC_MEDIUM_BOTTOM);
    fig_curved_style_t *st[2] = { &t, &b };
    for (int i = 0; i < 2; i++) { st[i]->cx = FIG_X(f, C); st[i]->cy = FIG_Y(f, C); st[i]->radius *= f->k; st[i]->px *= f->k; }
    fig_curved_draw(&t, "Along the top", th->onSurface, a);
    fig_curved_draw(&b, "and the bottom", th->onSurfaceVariant, a);
    fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Curved text", f, C, C, th->onSurface, a);
}
static const fig_screen_t CURVED_S = { .name = "playground: curved text", .app = &PLAYGROUND_APP, .draw = ct_draw };

// ===== Basics: every app's icon (fig_app_icon.h), three to a row =====
static void ic_draw(const fig_xf_t *f, float a)
{
    int n = fig_app_count();
    if (n > 9) n = 9;
    int rows = (n + 2) / 3;
    for (int i = 0; i < n; i++) {
        int r = i / 3, c = i % 3, inRow = r == rows - 1 ? n - r * 3 : 3;
        float x = C + (c - (inRow - 1) / 2.0f) * 104, y = C + (r - (rows - 1) / 2.0f) * 104;
        fig_app_icon(f, a, fig_app_at(i), x, y, 88);
    }
}
static const fig_screen_t ICONS_S = { .name = "playground: app icons", .app = &PLAYGROUND_APP, .draw = ic_draw };

// ===== Basics: the text view (fig_textview.h), read only, or edited (cursor, handles, the loupe, undo and delete) =====
static fig_textview_t *TV;
static bool tvEdit;
static const char TEXT[] = "A text view\nLines wrap at spaces in a fixed column, and near the glass they shrink and fade; they never "
                           "reflow as the text scrolls.\nA tap puts the cursor at the nearer edge of a word. A double tap or a hold "
                           "selects the word, with a handle at each end and the loupe over the finger while a handle moves.\nUndo "
                           "and delete come with a cursor or a selection.";
static void tv_enter(void)
{
    if (!TV) TV = fig_textview_alloc(&PLAYGROUND_APP);
    if (!TV) return;
    TV->title_first_line = true;
    TV->meta = tvEdit ? "Editable" : "Read only";
    fig_textview_set(TV, TEXT, (int)sizeof TEXT - 1);
    TV->editable = tvEdit;
}
static fig_screen_t TEXT_S;
static void tv_raw(bool on, float x, float y, double t) { if (TV) fig_textview_touch(TV, on, x, y, t); }
static void tv_step(float dt) { if (!TV) return; fig_textview_step(TV, dt); TEXT_S.swipe = fig_textview_swipe(TV); }
static void tv_draw(const fig_xf_t *f, float a) { if (TV) fig_textview_draw(TV, f, a); }
static void tv_moving(const fig_xf_t *f, float a) { if (TV) fig_textview_draw_moving(TV, f, a); }
static bool tv_box(int b[4]) { return TV && fig_textview_moving_box(TV, b); }
static bool tv_top(void) { return TV && fig_textview_end_editing(TV); }
static fig_screen_t TEXT_S = { .name = "playground: text view", .app = &PLAYGROUND_APP, .enter = tv_enter, .step = tv_step, .draw = tv_draw, .raw = tv_raw,
                               .draw_moving = tv_moving, .moving_box = tv_box, .top_press = tv_top };

// ===== Basics: the indicators: pages (swipe sideways), the level indicator on the left, the scroll indicator on the right =====
static fig_spring_t inP;
static int inPage;
static float inAt, inX0;
static bool inDrag;
static void in_enter(void) { inPage = 0; inDrag = false; fig_spring_init(&inP, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f); }
static void in_step(float dt) { fig_spring_step(&inP, dt); }
static void in_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    static const char *const T[3] = { "Page indicator", "Level indicator", "Scroll indicator" };
    for (int i = 0; i < 3; i++) {
        float off = (i - inP.value) * FIG_REF_W;
        if (fabsf(off) >= FIG_REF_W) continue;
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, off, 0 });
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, T[i], &g, C, C - 20, th->onSurface, a);
        char s[16]; snprintf(s, sizeof s, "Page %d of 3", i + 1);
        fig_text_mid(&FIG_TYPE_BODY_SMALL, s, &g, C, C + 24, th->onSurfaceVariant, a);
    }
    fig_level_indicator(f, a, 0.3f + 0.3f * inP.value);
    fig_scroll_indicator(f, a, inP.value / 2, 0.4f);
    fig_page_indicator(f, a, 3, inP.value);
}
static void in_press(float x, float y, bool d) { if (d) inX0 = x; }
static bool in_drag(int p, int ax, float dx, float dy, float v)
{
    if (p == FIG_DRAG_BEGIN) {
        if (ax != 0) return false;
        if (inPage == 0 && dx > 0) { fig_nav_grab(FIG_GRAB_BACK, NULL, inX0, C); return false; }
        inDrag = true; inAt = inP.value;
    }
    if (!inDrag) return false;
    float q = inAt - dx / FIG_REF_W;
    inP.value = q < 0 ? q * 0.3f : q > 2 ? 2 + (q - 2) * 0.3f : q;
    if (p == FIG_DRAG_END) {
        inDrag = false;
        int from = (int)roundf(inAt), to = v < -500 ? from + 1 : v > 500 ? from - 1 : (int)roundf(inP.value);
        to = to < 0 ? 0 : to > 2 ? 2 : to;
        if (to != inPage) fig_sfx(FIG_SFX_CLICK);
        inPage = to;
        fig_spring_init(&inP, inP.value, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f);
        fig_spring_to(&inP, (float)to);
    }
    return true;
}
static const fig_screen_t IND_S = { .name = "playground: indicators", .app = &PLAYGROUND_APP, .enter = in_enter, .step = in_step, .draw = in_draw,
                                    .press = in_press, .drag = in_drag, .swipe = FIG_SWIPE_CONTENT };

// ===== Basics: the stepper (+ over the value, − under it), 0…10; the knob steps it too, and either fills the gauge on the
// lights (fig_rotary_level: the same light for a tap as for a turn) =====
static int stepV = 7, stepPressed;
static bool sp_turn(void *ctl, int d)
{
    int v = stepV + fig_rotary_for(d, 10);
    v = v < 0 ? 0 : v > 10 ? 10 : v;
    fig_rotary_level(v / 10.0f);
    if (v == stepV) return false;
    stepV = v; fig_sfx(FIG_SFX_CLICK);
    return true;
}
static void sp_step(float dt) { fig_rotary_offer(&stepV, sp_turn); }
static void sp_draw(const fig_xf_t *f, float a) { char s[8]; snprintf(s, sizeof s, "%d", stepV); fig_stepper(f, a, s, "Volume", FIG_ICON_VOLUME, stepPressed); }
static void sp_press(float x, float y, bool d) { stepPressed = d ? fig_stepper_hit(x, y) : 0; }
static void sp_tap(float x, float y)
{
    int h = fig_stepper_hit(x, y);
    stepPressed = 0;
    if (!h) return;
    int v = stepV + h;
    if (v < 0 || v > 10) return;
    stepV = v; fig_sfx(FIG_SFX_CLICK);
    fig_rotary_level(stepV / 10.0f);
}
static const fig_screen_t STEP_S = { .name = "playground: stepper", .app = &PLAYGROUND_APP, .step = sp_step, .draw = sp_draw, .press = sp_press,
                                     .tap = sp_tap };

// ===== Basics: the small controls: the segmented slider, the switch, the compact buttons =====
static int slV = 5, slPressed, cbPressed;
static bool swOn = true;
static fig_spring_t swK;
#define SL_TOP 110.0f
#define SW_X 201.0f
#define SW_Y 242.0f
#define CB_Y 318.0f
static void sm_enter(void) { fig_spring_init(&swK, swOn, FIG_SPRING_WEAR_FAST_EFFECTS, 0.005f); }
// the segmented slider (0…8) takes the knob, and a tap or a turn fills the gauge on the lights; the switch and the
// buttons light nothing (a press is not a value)
static bool sl_turn(void *ctl, int d)
{
    int v = slV + fig_rotary_for(d, 8);
    v = v < 0 ? 0 : v > 8 ? 8 : v;
    fig_rotary_level(v / 8.0f);
    if (v == slV) return false;
    slV = v; fig_sfx(FIG_SFX_CLICK);
    return true;
}
static void sm_step(float dt) { fig_rotary_offer(&slV, sl_turn); fig_spring_step(&swK, dt); }
static float cb_w(const char *s, int icon, bool outlined) { fig_xf_t z = FIG_XF_ID; return fig_compact_button(&z, 0, 0, 0, icon, s, outlined, false); }
static void cb_x(float *x0, float *x1, float *w0, float *w1)
{
    *w0 = cb_w("Add", FIG_ICON_ADD, true); *w1 = cb_w("Done", FIG_ICON_CHECK, false);
    float total = *w0 + FIG_SPACE_S + *w1;
    *x0 = C - total / 2; *x1 = *x0 + *w0 + FIG_SPACE_S;
}
static int cb_at(float x, float y)
{
    float x0, x1, w0, w1; cb_x(&x0, &x1, &w0, &w1);
    if (y < CB_Y - 24 || y > CB_Y + 88) return 0;
    if (x >= x0 && x < x0 + w0) return 1;
    if (x >= x1 && x < x1 + w1) return 2;
    return 0;
}
static bool sw_at(float x, float y) { return x > SW_X - 40 && x < SW_X + 104 && y > SW_Y - 24 && y < SW_Y + 72; }
static void sm_draw(const fig_xf_t *f, float a)
{
    fig_slider(f, a, SL_TOP, slV, 8, slPressed);
    fig_switch(f, a, SW_X, SW_Y, swK.value);
    float x0, x1, w0, w1; cb_x(&x0, &x1, &w0, &w1);
    fig_compact_button(f, a, x0, CB_Y, FIG_ICON_ADD, "Add", true, cbPressed == 1);
    fig_compact_button(f, a, x1, CB_Y, FIG_ICON_CHECK, "Done", false, cbPressed == 2);
}
static void sm_press(float x, float y, bool d) { slPressed = d ? fig_slider_hit(SL_TOP, x, y) : 0; cbPressed = d ? cb_at(x, y) : 0; }
static void sm_tap(float x, float y)
{
    int h = fig_slider_hit(SL_TOP, x, y);
    slPressed = cbPressed = 0;
    if (h) { int v = slV + h; if (v >= 0 && v <= 8) { slV = v; fig_sfx(FIG_SFX_CLICK); fig_rotary_level(slV / 8.0f); } return; }
    if (sw_at(x, y)) { swOn = !swOn; fig_spring_to(&swK, swOn); fig_sfx(FIG_SFX_CLICK); return; }
    int c = cb_at(x, y);
    if (c) { fig_sfx(FIG_SFX_CLICK); ESP_LOGI(TAG, "%s", c == 1 ? "Add" : "Done"); }
}
static const fig_screen_t SMALL_S = { .name = "playground: small controls", .app = &PLAYGROUND_APP, .enter = sm_enter, .step = sm_step, .draw = sm_draw,
                                      .press = sm_press, .tap = sm_tap };

// ===== rows' actions =====
static void act(const prow_t *q)
{
    fig_sfx(FIG_SFX_CLICK);
    int i;
    switch (q->act) {
    case ACT_CONTROL: fig_nav_push(control_page(q->arg), FIG_ENTER_PUSH); break;
    case ACT_SLIDER: i = (int)(q - SLIDER_ROWS); fig_nav_push(&SLIDER_S[i], FIG_ENTER_PUSH); break;
    case ACT_LAYER:
        switch ((int)(q - LAYER_ROWS)) {
        case L_EDGE: fig_nav_push(&EDGE_S, FIG_ENTER_PUSH); break;
        case L_EDGE_STACKED: fig_nav_push(&STACKED_S, FIG_ENTER_PUSH); break;
        case L_ROWS: fig_nav_push(&LR_S, FIG_ENTER_PUSH); break;
        case L_SECTIONS: fig_nav_push(&SEC_S, FIG_ENTER_PUSH); break;
        case L_BAR: fig_nav_push(&BAR_S, FIG_ENTER_PUSH); break;
        case L_TOOL: fig_nav_push(&TOOL_S, FIG_ENTER_PUSH); break;
        case L_SHEET: fig_nav_push(&SHEET_HOST_S, FIG_ENTER_PUSH); break;
        case L_ALERT:
            fig_alert_open(&(fig_alert_t){ .app = &PLAYGROUND_APP, .icon = FIG_ICON_INFO, .title = "An AlertDialog", .text = "A title, a line of text, and two buttons.",
                                           .on_confirm = alert_yes, .on_dismiss = alert_close });
            break;
        case L_ALERT_OWN: own_alert_open(); break;
        case L_CONFIRM: fig_confirm_show(true, "Done", &PLAYGROUND_APP); break;
        case L_NOTIFY: fig_notify(&PLAYGROUND_APP, "Sample UI", "A notification, with its app's icon", NULL, NULL); break;
        case L_TALK: fig_nav_push(&TALK_S, FIG_ENTER_PUSH); break;
        case L_LINK: fig_nav_push(&LINK_S, FIG_ENTER_PUSH); break;
        }
        break;
    case ACT_BASIC:
        switch ((int)(q - BASIC_ROWS)) {
        case B_COLOUR: fig_nav_push(&COLOUR_S, FIG_ENTER_PUSH); break;
        case B_TYPE: fig_nav_push(&TYPE_S, FIG_ENTER_PUSH); break;
        case B_MOTION: fig_nav_push(&MOTION_S, FIG_ENTER_PUSH); break;
        case B_CURVED: fig_nav_push(&CURVED_S, FIG_ENTER_PUSH); break;
        case B_ICONS: fig_nav_push(&ICONS_S, FIG_ENTER_PUSH); break;
        case B_TEXT: tvEdit = false; fig_nav_push(&TEXT_S, FIG_ENTER_PUSH); break;
        case B_EDIT: tvEdit = true; fig_nav_push(&TEXT_S, FIG_ENTER_PUSH); break;
        case B_IND: fig_nav_push(&IND_S, FIG_ENTER_PUSH); break;
        case B_STEPPER: fig_nav_push(&STEP_S, FIG_ENTER_PUSH); break;
        case B_SMALL: fig_nav_push(&SMALL_S, FIG_ENTER_PUSH); break;
        }
        break;
    case ACT_LOG: ESP_LOGI(TAG, "%s", q->right ? q->right : q->label); break;
    }
}

static void on_open(void) { if (fig_nav_has(&ROOT)) fig_nav_jump(NULL); fig_nav_push(&ROOT, FIG_ENTER_PUSH); }
static const fig_screen_t *volatile want;
static volatile bool wantEdit;
static void on_frame(float dt)
{
    (void)dt;
    const fig_screen_t *s = want;
    if (!s || fig_nav_moving()) return;
    want = NULL;
    tvEdit = wantEdit;
    fig_nav_jump(&ROOT);
    fig_nav_push(s, FIG_ENTER_PUSH);
}
// the console (the scenarios' and the board's): playground PAGE, a page pushed over the root at once (circular, sliders,
// layers, basics, or a row's page: dot carousel wheels mode thermo ring slices pad disc halves row inline rim split edge
// stacked rows sections bar tool sheet talk link colour type motion curved icons text edit indicators stepper small)
static void cmd(const char *a, const char *rest)
{
    (void)rest;
    if (!a) return;
    static const char *const N[] = { "circular", "sliders", "layers", "basics", "dot", "carousel", "wheels", "mode", "thermo", "ring", "slices", "pad",
        "disc", "halves", "row", "inline", "rim", "split", "edge", "stacked", "rows", "sections", "bar", "tool", "sheet", "talk", "link",
        "colour", "type", "motion", "curved", "icons", "text", "edit", "indicators", "stepper", "small" };
    const fig_screen_t *S[] = { &CIRC_S, &SLIDERS_S, &LAYERS_S, &BASICS_S, &CONTROLS[0], &CONTROLS[1], &CONTROLS[2], &CONTROLS[3], &CONTROLS[4],
        &CONTROLS[5], &CONTROLS[6], &CONTROLS[7], &SLIDER_S[0], &SLIDER_S[1], &SLIDER_S[2], &SLIDER_S[3], &SLIDER_S[4], &SLIDER_S[5], &EDGE_S,
        &STACKED_S, &LR_S, &SEC_S, &BAR_S, &TOOL_S, &SHEET_HOST_S, &TALK_S, &LINK_S, &COLOUR_S, &TYPE_S, &MOTION_S, &CURVED_S, &ICONS_S,
        &TEXT_S, &TEXT_S, &IND_S, &STEP_S, &SMALL_S };
    for (int i = 0; i < (int)(sizeof N / sizeof N[0]); i++)
        if (!strcmp(a, N[i])) {
            // (the console runs on its own task: the stack changes on the frame loop, in on_frame)
            wantEdit = !strcmp(a, "edit");
            want = S[i];
            printf("@OK playground %s\n", a);   // figos-lint: allow (the board console's reply)
            return;
        }
    printf("@ERR playground %s\n", a);   // figos-lint: allow (the board console's reply)
}
static void on_start(void) { fig_console_add("playground", cmd); }
extern const fig_app_icon_t PLAYGROUND_ICON;   // playground_icon.c (tools/gen-app-icons.py, design/round-shell/icons/playground.svg)
const fig_app_t PLAYGROUND_APP = { .icon_image = &PLAYGROUND_ICON,
    .id = "playground", .name = "Sample UI", .icon = FIG_ICON_GRID, .seed = 0xFACD35,   // Timer's colours (TIMER_APP)
    .on_start = on_start, .on_open = on_open, .on_frame = on_frame,
};
